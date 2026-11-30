# 0069 — `-Os` is a size tier, not a second name for `-O2`

**Status:** accepted 2026-11-30.
**Date:** 2026-11-30.
**Decision:** `D-057` (and the `-Os` clause of `D-052`).
**Relates to:** `D-049` (optimisation contract), `D-052` (default level),
[ADR 0049](0049-register-allocation-wiring.md), [ADR 0060](0060-o1-default.md),
`plan.md` §8.8, [docs/optimize.md](../optimize.md).

## Context

`plan.md` §8.8 and `D-052` said that `-O2` and `-Os` take the same path in v1:
the `-O1` pipeline, `inline_small_functions`, promotion of named locals, and a
second text-pipeline fixed point kept only when it made the text smaller. The
last sentence said outright that "`-Os` takes the same path as `-O2` in v1; the
size-oriented divergence is not implemented".

That is a flag accepted and not honoured. `-O2` and `-Os` produced
byte-identical objects, `krc_optimization_levels` only checked that `-Os` was
accepted and deterministic, and the compiler had exactly one inlining policy:
a callee with one call site and at most twelve IR instructions is inlined, and a
body used at several call sites is never duplicated. Neither half of that is a
size policy — the twelve-instruction cap is a heuristic for the call-site win,
and refusing every second call site leaves the bytes on the table when a
three-instruction body is called from three places.

This ADR settles the `-Os` side of the optimisation contract. It does not
change `-O0`, `-O1` or `-O2`; `-O2`'s emitted text must be byte-for-byte what it
was before this decision.

## Decision

1. **`-Os` is a distinct size tier in v1.** It shares the `-O1`/`-O2` IR passes
   and the shared text pipeline, and adds:

   - **A size-oriented inlining policy** (`InlinePolicy::Size`). A
     single-call-site leaf is still inlined — whether or not the budget can price
     its instructions, because one call site cannot grow the text — and the `-Os`
     body cap is 64 IR instructions rather than `-O2`'s 12: with one call site the
     body only relocates while the CALL, the callee's frame and its `.cpp_except`
     descriptor disappear, so the text cannot grow. A body used at several call
     sites is inlined only under a strict no-growth budget:

     ```
     (call_sites - 1) * body_cost <= call_sites + 6
     ```

     where `body_cost` charges every IR instruction the largest machine
     expansion the backends produce for it (a three-operand integer operation is
     charged two operand loads, the operation and a result store) and the
     constant 6 is the minimum prologue/epilogue instruction count every backend
     emits for a function. The budget refuses: recursion, an address-taken
     callee, a callee named by a global initializer, more than eight call sites,
     any instruction whose lowering has an unbounded expansion (a call-shaped
     helper, `select`, an aggregate or intrinsic copy), and any instruction on a
     64-bit integer type. A body that does not fit is not inlined.

   - **A KR32 size peephole** (`coalesce_producer_moves`). The emitter computes
     every value in a scratch register (`R12`–`R15`) and copies it to an
     argument/return register with a `MOV`. `-Os` rewrites the producer to write
     the destination directly and drops the copy, using the shared text CFG's
     liveness: the copy's source must be dead after it, its destination must be
     untouched between the producer and the copy, and the producer must be a
     three-operand integer operation. The `-O1` copy coalescer refuses this
     across a branch-target label; the size pass accepts it only when liveness
     proves the scratch register dead on the other side.

   - **A KR16 size peephole** (`forward_kr16_store_loads`). On the 64 KiB target
     `-Os` removes a `LD Rd,[SP+k]` (or `LDB`) that reads back the value the
     immediately preceding `ST [SP+k],Rd` (or `STB`) of the same width wrote,
     when only `.Ldbg` line labels or the IR-entry `.entry` label — which no
     branch can target — sit between them.

   KR216 and KR232 run `-O2`'s pipeline unchanged. Their addressing makes a
   larger caller frame widen an address encoding, so relocating a body into the
   caller can cost bytes even at one call site; a fixture sweep found two files
   on each target where the IR inlining policy grows `.text`
   (`aggregate_arguments.cpp` +39 and `longlong_arith.c` +31 on KR216;
   `aggregate_arguments.cpp` +1 and `copy_constructor_only.cpp` +15 on KR232).
   Until the budget models frame size, the size policy is a KR32/KR16 decision
   and `-Os` on KR216/KR232 emits the same text as `-O2`.

2. **The no-growth contract is measured, not asserted.** For the fixtures in
   `tests/fixtures/c/os_size.c` and `os_size.cpp`, `-Os` `.text` must be
   strictly smaller than `-O2`'s and the program must still run; on any other
   measured fixture it must not be larger. `-Os` output is byte-identical across
   two runs. The tests are `krc_os_size_{c,cpp,kr16,kr216,kr232}`,
   `krc_link/run_os_size_*`, `krc_determinism_os_object`, and the extended
   `krc_optimization_levels`.

3. **`-O2`, `-O1` and `-O0` are unchanged.** The inliner keeps its old policy
   for them, the two new peepholes run only at `-Os`, and the shared text-CFG
   analyzer's historical reading is preserved for the existing dead-move pass.

## Measured effect

Text bytes are the sum of the KRO object's `text` sections, from
`krc -c --emit-object` (with `--emit-object` and `--target` as needed), at the
revision this ADR accompanies.

| Set | `-O1` | `-O2` | `-Os` | `-Os` vs `-O2` |
|---|---:|---:|---:|---:|
| KR32 corpus, 22 executable files | 37,996 | 33,764 | 33,640 | −124 (−0.37%) |
| `targets/kr32/runtime/libc.c` | 89,916 | 82,644 | 82,412 | −232 (−0.28%) |
| `targets/kr16/runtime/libc.c` | 17,834 | 17,146 | 15,738 | −1,408 (−8.21%) |
| `targets/kr216/runtime/libc.c` | 31,808 | 31,788 | 31,788 | 0 |
| `targets/kr232/runtime/libc_full.c` | 86,638 | 86,495 | 86,495 | 0 |
| `tests/fixtures/c/os_size.c` | 572 | 448 | 292 | −156 (−34.8%) |
| `tests/fixtures/c/os_size.cpp` | 760 | 640 | 492 | −148 (−23.1%) |

No measured file grew. The corpus delta comes from the KR32 peephole; the KR16
runtime delta is the store/load forwarding; the two fixtures exercise both the
peephole and the inlining policy. KR216 and KR232 are unchanged by design: the
size policy is disabled there because IR inlining can widen an address encoding
when the caller's frame grows, which the fixture sweep measured as growth on two
files per target.

## Consequences

- `-Os` is a real tier: a build with the flag is smaller than `-O2` on the
  corpora above, and the difference has a test that fails if it disappears.
- The size policy is a budget, not a proof: the cost model is a set of upper
  bounds, and the six-instruction frame floor is a lower bound. A backend change
  that makes an IR instruction expand further than its charge, or a prologue
  shorter than six instructions, invalidates the no-growth claim. The budget
  constants are recorded in `src/ir/inline.cpp` for that reason.
- The thresholds are untuned. The single-call-site body cap (64), the call-site
  count cap (8) and the frame floor (6) were chosen to be conservative; a
  measurement over the runtime and corpus shows no growth, but no attempt was
  made to find the smallest text these knobs allow.
- The budget prices instructions, not frame growth. That is why one call site is
  accepted even when the body cannot be priced at all (a 64-bit operation is the
  case that first went wrong: refusing it made `longlong_arith.c` 340 bytes
  larger at `-Os` than at `-O2`), and why the whole policy is off on the two
  targets whose addressing widens with the frame. A sweep over every fixture that
  compiles as one unit is the regression net for both facts: on KR32 180 files
  are smaller and 393 equal, on KR16 463 are smaller and 38 equal, and on KR232
  and KR216 all are equal; no file grows.
- The two peepholes are not run at `-O2`. They remove bytes at `-O2` too, but
  turning them on there changes `-O2`'s emitted text, which this decision
  deliberately leaves untouched until that change is measured on its own.
- KR216 and KR232 get no size-only text pass and no size inlining. Their
  pipelines already forward some frame traffic at every level, and a size policy
  for them needs a frame-size-aware budget: enabling the current one grows text
  on two fixture files per target. `-Os` therefore emits `-O2`'s text there, and
  two test rows pin that (`krc_os_size_kr216`, `krc_os_size_kr232` assert "not
  larger", which for them means equal).
- The inliner's cloned instructions keep empty IR names, so `--dump-ir` prints
  an inlined result and its uses as `add i32 1, 1` / `%`. That is pre-existing
  (single-call-site inlining did the same), not introduced here; it is a dump
  defect, not a codegen one.

## Alternatives considered

- **Keep `-Os` as an alias for `-O2`** (the previous contract). Rejected: the
  flag is documented, and a documented level that does nothing is a promise
  with no gate — the same defect `docs/optimize.md` F3 recorded for `-O1`.
- **Make `-Os` skip inlining.** Rejected: a single-call-site inline removes a
  call frame, so dropping it grows text. The size tier has to keep the shrinking
  inlines and reject only the growing ones.
- **Turn the peepholes on at both `-O2` and `-Os`.** Deferred rather than
  rejected: it changes `-O2`'s text, and this round's contract says `-O2` does
  not move. Once measured on its own it is the natural next step.
- **Choose the inlining decision by assembling both variants and comparing the
  byte size.** Rejected for v1: it needs a second full emit per callee inside
  the IR pipeline, which the driver cannot express today, and it would make
  `-Os` compile time grow with the number of call sites.
- **Run the same size inlining on KR216 and KR232.** Rejected by measurement: a
  fixture sweep gives two files per target that grow
  (`aggregate_arguments.cpp`, `longlong_arith.c` on KR216;
  `aggregate_arguments.cpp`, `copy_constructor_only.cpp` on KR232), because a
  larger caller frame can push an address out of its short encoding. The policy
  stays a KR32/KR16 decision until the budget prices the frame.
- **Make the size policy a pass of its own over the emitted text.** Rejected:
  inlining at the text level needs the callee's slot layout and register
  assignment, which is exactly the machine-IR problem `ADR 0051` is about.
