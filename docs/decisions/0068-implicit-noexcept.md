# 0068 — Minimal implicit `noexcept` for destructors and copy/move constructors

- Status: accepted (owner answered 2026-11-29)
- Date: 2026-11-29
- Decision: models the implicit non-throwing exception specification of a
  destructor and of a copy or move constructor, and terminates an exception that
  escapes a call to one
- Supersedes: ADR 0027's "a destructor that itself throws is not terminated"
  consequence, and ADR 0065 errata item 1's `noexcept` limit

## Context

C++17 makes a destructor and a copy or move constructor implicitly
`noexcept(true)` unless they are declared otherwise, and an exception that
escapes a non-throwing function calls `std::terminate`
([except.ctor], [except.spec], [except.terminate]). The compiler modelled neither
half. The front end accepted `noexcept` and dropped it; IRGen protected a
destructor call with the enclosing cleanup pad (ADR 0027's consequence: "a
destructor that itself throws is not terminated as the standard requires"), and
a copy constructor that throws while a by-value parameter is initialised
propagated the new exception. ADR 0065 errata item 1 recorded this as
outstanding, and the by-value handler parameter had already gained a terminating
`catch.copy.pad`.

The owner approved modelling this much of the rule — the implicit specification
and the terminate it implies — and no more: this is not a `noexcept` expression,
operator, or general exception-specification feature.

## Decision

### The model

- A destructor is implicitly non-throwing. A copy constructor and a move
  constructor are implicitly non-throwing. "Copy" is a constructor whose single
  parameter is an lvalue reference to its own class; "move" is the same with an
  rvalue reference. No other function is affected.
- A declaration that says otherwise — `noexcept(false)` — opts out. Bare
  `noexcept` and `noexcept(true)` record the same non-throwing status, so a
  destructor declared `noexcept` behaves as it already did.
- An exception escaping a *direct* call to an implicitly non-throwing function
  terminates: the call becomes an `invoke` whose landing pad calls the existing
  runtime entry `__krc_eh_terminate`, which exits with status 134 on KR32, KR216
  and KR232. There is one such pad per function (`noexcept.pad`), created on
  first use.
- A destructor that throws while the stack is already unwinding terminates
  regardless of its declared specification, which [except.terminate] requires:
  while a cleanup pad's destructors are emitted (`unwinding_cleanup_`), a
  destructor call targets `noexcept.pad` even when the destructor is declared
  `noexcept(false)`.
- The by-value handler parameter keeps its `catch.copy.pad`: that pad must end
  the catch the handler had begun before terminating, which `noexcept.pad` does
  not do. It is the same mechanism, extended rather than duplicated — both pads
  terminate through `__krc_eh_terminate`, and neither resumes.

The rule applies wherever the language's copy constructor actually runs: a
by-value handler parameter, a by-value aggregate argument whose record is
non-trivial for calls (ADR 0066), and an ordinary copy-initialisation. A record
that is trivial for a call is passed by value and no copy constructor runs at
the call site, so the parameter-copy context does not arise there.

### Where the specification comes from

The parser records a non-throwing specification as the AST label `noexcept` on
the function declarator, and an explicit `noexcept(false)` as `noexcept-false`;
the parenthesised content of any other `noexcept(expr)` is accepted and recorded
as `noexcept` without evaluating the expression. IRGen classifies a member
function when it is collected, using its declared name and type (a member whose
name starts with `~` is a destructor) and skips a function whose declarator
carries `noexcept-false`. Synthesized destructor helpers — the member
destructor, the global and function-local-static destructor wrappers, and an
inherited destructor clone — are non-throwing by construction.

### What is not modelled

- **Indirect calls.** A destructor or copy constructor reached through a
  function pointer or a vtable slot is not routed to `noexcept.pad`. The
  observable case is `delete p` through a virtual destructor: it dispatches
  through the deleting-destructor slot and an exception from it propagates. An
  automatic object's cleanup never dispatches virtually — the cleanup pad calls
  the record's static destructor — so unwinding cleanup is covered.
- **`noexcept` on ordinary functions.** A free function or an ordinary member
  declared `noexcept` is accepted, but its exception specification does not make
  its escapes terminate. Only destructors and copy/move constructors get the
  implicit rule and the terminating call.
- **The conditional rule.** The standard derives a destructor's implicit
  specification from its subobjects' destructors. Here every destructor is
  non-throwing unless it says `noexcept(false)`, whatever it owns.
- **`noexcept(expr)` as an operand.** The expression is neither evaluated nor
  usable in a `noexcept` operator; there is no `noexcept` operator at all.
- **Calls inside a function generated inline into another function's body.**
  A lambda body, a synthesized constructor/destructor, and the global
  constructor and destructor wrappers are built while another function's scope
  state is live and do not emit their own pads, so their calls stay plain calls.
  An exception from one of them propagates; if nothing catches it, the unwinder
  still exits 134. Moving that work onto the generated function's own pad would
  need the whole scope state to be per function, which is a separate change.

## Consequences

- A function whose only exception-relevant calls are destructor or copy
  constructor calls now carries a `noexcept.pad`, so it gains a protected region:
  on KR32 a `.cpp_except` descriptor region, and on the invoke-only targets
  (KR216, KR232) a descriptor. That is the cost of the contract, not an
  accident: a terminate needs a landing pad to land in.
- `noexcept_destructor_terminate.cpp` (destructor throws while unwinding, an
  enclosing `catch (...)` must not see it) and `noexcept_copy_terminate.cpp`
  (by-value parameter copy constructor throws, an enclosing `catch (...)` must
  not see it) both require exit 134 on KR32 and KR232; `test_irgen.cpp` pins the
  `noexcept.pad` target, the terminate call, the `noexcept(false)` opt-out, and
  that a copy constructor called to initialise a by-value parameter is an invoke
  into the pad.
- The terminate entry has to resolve for a program that carries a destructor or
  copy constructor call but links no exception library. KR32's `eh.s` and
  KR232's `fileio_full.s` define `__krc_eh_terminate` weakly with the
  uncaught-exception status, and `libc.c`/`libc_full.c` define it strongly, so
  the linker gives a throwing program the real entry and a program that never
  throws still links.
- ADR 0027's consequence "a destructor that itself throws is not terminated as
  the standard requires" no longer holds; that ADR's cleanup chain now routes
  the call to this pad.
- `docs/abi.md` and the user manual describe the terminate contract as part of
  the exception runtime, and each target's exception ABI keeps exit status 134.

## Alternatives considered

- A personality routine that inspects an exception specification: rejected for
  this step. It would need a call-site or function table the targets do not
  carry, and the per-function pad already answers the only question — did the
  exception escape a context the language calls non-throwing.
- Inline the terminate check in the callee (an entry test of the current
  exception): rejected. The callee does not know whether it was entered by a
  normal call or from unwinding, and the throw may be deeper than one frame;
  the landing pad is entered only when unwinding actually reaches the call site.
- Emit a terminating pad per call site: rejected. Every pad is a block and a
  region; one pad per function is enough because the action is identical, which
  is what the catch-copy case already does with one pad per handler.
