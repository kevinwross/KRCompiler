# ADR 0074 — Host surfaces for the VM family: displays, krdbg hosting, CLI

Status: accepted (2026-11-30)

## Context

Three host-facing problems were investigated and put to the owner:

1. **Display ownership.** The display device belongs to each VM, not to krdbg:
   kr32 and kr232 own framebuffer/terminal devices, kr216 owns a text display, and
   kr16 owns only a byte console. `krc::display` (ADR 0063) carries the device
   semantics and the XRGB8888 `Surface`, but no window, font or presenter.
   Consequently kr232 and kr216 can only be seen through krdbg; kr32 has its own
   SDL2 front end; kr16 has a debugger UI and no guest display at all.
2. **krdbg hosting.** krdbg links each VM core in-process behind an adapter; the
   debugger hosts the VM, there is no debug protocol, and the documented design
   direction is the reverse ("the same surface can be hosted by KR32, KR16,
   KR216, KR232"). No install/export package, reusable application layer or
   live-machine wrap exists yet.
3. **Command-line surface.** The four VM executables use 49 spellings for about
   26 concepts, four launch grammars, three different `--input` meanings, two
   budget units and four budget-exhausted exit codes; help and docs have drifted.
4. **KR16 display.** KR16 has no display device, a 64 KiB address space and a
   16-bit profile.

## Decision

1. **One shared presenter.** A presenter package is added under KRCompiler
   (`krc::display` layer or a sibling package) with a null backend always, a
   Win32 backend, and SDL2 optional; it renders `TextDisplay` cells and
   `krc::display::Surface` frames and owns a neutral event loop. kr232 consumes
   it first, then kr216; kr32 migrates when convenient; krdbg becomes a consumer
   rather than the only renderer. Each VM keeps ownership of its device model and
   its MMIO/hypercall contract.
2. **krdbg is embedded, not spawned.** The approved direction is a reusable
   `krdbg_app` plus install/export (`krdbg::core`, `::ui`, `::kdbg`,
   `::platform_*`), so a VM can add a `debug` command that links the debugger and
   owns its window. A VM-spawns-`krdbg_demo` child is an explicitly labelled
   interim ("open a debugger on this image", not "attach to the running VM"). A
   socket/pipe protocol is not pursued; it would contradict the per-instruction
   session model and breakpoint ownership and cannot carry `DebugInfo`, frames or
   device state.
3. **A canonical CLI surface with a deprecation window.** `krvm surface 1`
   defines `<vm> vm <image> [options] [-- guest args]`, a common core set, per-VM
   extensions namespaced by target, `-h`/`--version`/`--dump-schema`, strict
   numeric validation, and an opt-in family exit-code policy (124 budget, 125
   host error, 126 trap). The shared parser/table lives in KRCompiler
   (`krc::vmcli`); each VM owns its table and generates help from it; krdbg
   consumes the schema for its launcher. Old spellings remain aliases and are
   removed at the next major release, not immediately; semantics that cannot be
   unified (budget unit and defaults, the three input devices, trace style,
   `--base` loader contracts, memory sizes, exit codes before opt-in) stay
   per-VM and are documented.
4. **KR16 gets a text terminal, not a framebuffer.** A host-rendered text
   terminal is added behind a new syscall/device and the shared presenter; KR16
   remains without a framebuffer. The 16-bit/64 KiB profile does not support a
   VRAM aperture, and a framebuffer on this machine is out of scope until the
   broader KR16 C++/EH decision is taken.

## Consequences

- The presenter adds an optional SDL2 dependency to the host builds of kr216 and
  kr232, which are SDL-free today. The null backend and Win32 backend keep a
  no-SDL build possible; the dependency decision is recorded here so the
  definition-of-done's dependency rule is satisfied deliberately.
- krdbg packaging makes the debugger consumable by the VMs; until the adapter
  move, each VM links the debugger against the sibling source tree.
- The CLI change is host-surface only: no image, object, symbol, ABI or target
  descriptor changes, and the compiler's own driver options are untouched.
- The display work rewrites no device semantics; only presentation and input
  plumbing are added.

## Risks

- **Environment parity:** the krdbg adapter installs its own host services rather
  than the VM's CLI host; a debug session may differ from a plain run for file
  I/O, threads and OS mode. A conformance program must run under both.
- **One UI loop:** the presenters own process-global event queues and `SDL_Quit`;
  a VM linking krdbg must supply the presenter itself or surrender its loop.
- **Re-load vs live machine:** no adapter wraps an existing machine, so an
  embedded debugger still reloads the image. "Attach to a running VM" remains a
  later item, not part of this decision.
- **KR16 terminal device** is a new guest ABI: it needs a spec, runtime wrappers
  and an emulator implementation, and must not imply a framebuffer.

## Implementation order

CLI surface (cheapest, unblocks harness and humans) → shared presenter plus kr232
then kr216 display modes → krdbg `krdbg_app`/package extraction and VM `debug`
commands (kr232 first) → KR16 text terminal. Milestones: no change to the
compiler's gate policy; each phase takes the batch family gate and one BitWhiz
run before publication.

## Follow-ups owned elsewhere

- Restoring hosted Linux CI and scheduling ARM64: options memo prepared, owner
  decision pending.
- KR16 C++/exception scope: scoping memo prepared, owner decision pending.
- Dynamic function-pointer `noexcept` (ADR 0068), benchmark-driven optimiser
  work, and parallel test execution remain items 30–33 and 37 of the active goal.
