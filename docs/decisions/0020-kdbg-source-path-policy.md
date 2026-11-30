# 0020 — KDBG source-path policy

**Status:** Accepted

**Date:** 2026-11-11

## Context

KDBG v1 records source paths in its `.kdbg_src` section. The compiler bridge
records the path by which the source was opened, which is usually a host
absolute path. That violates the portable-output rule in `plan.md` D-035 and
makes a debug image depend on the machine that produced it.

KDBG v1 is frozen: its header, section directory, record encoding, and string
table cannot gain a new mandatory field without a version break. The open item
asks for a source-root decision before debug-path work.

## Decision

- KDBG v1 keeps its record layout; there is no new mandatory table.
- `krld --source-root=DIR` rewrites every `Source` path under `DIR` to a
  `/`-separated path relative to `DIR` before encoding KDBG. Paths outside
  `DIR` are copied unchanged.
- Without `--source-root`, `krld` preserves the recorded path. This keeps
  existing images and debugger sessions working.
- The build passes the project root for its KR32 runtime links, so repository
  sources appear as `tests/fixtures/c/hello.c`, `targets/...`, and so on.
- Relative paths are resolved by the debugger against the image or a configured
  source root. A KDBG-side root table and a v1.1 path-remap record are deferred;
  they would require a format version decision.
- `--source-root` is a link-time transformation, not a compiler option, because
  KDBG is owned by `krld` and the linker already owns final addresses.

## Consequences

- Project sources produce deterministic, machine-independent KDBG images when
  the root is supplied.
- External headers outside the root keep their recorded paths; a future root
  table can address those without changing existing v1 images.
- `krc --dump-symbols` shows relative paths for rooted links.
- No KDBG version bump, no new record, and no change to the KRO object format.

## Alternatives considered

- **Add a source-root table to KDBG v1.** Rejected: v1 is frozen and a new
  mandatory section breaks readers that validate the known section set.
- **Normalize in the compiler front end.** Rejected at the time: the linker owns
  debug emission and the same object may be linked with a different root. The
  compile-time amendment below revives the front-end half for the paths the
  compiler itself records; the linker keeps its own rewrite.
- **Store only basenames.** Rejected: collisions between `src/a.c` and
  `tests/a.c` would make the debug source list ambiguous.

## Amendment: compile-time build-root remap (2026-11-30)

The decision above is amended. The final Decision bullet — "`--source-root` is a
link-time transformation, not a compiler option" — no longer holds: an object's
bytes also depend on the absolute root, so the rewrite has to reach the compiler
as well. The KDBG and KRO formats do not change.

### Why the link-time rewrite is not enough

A build that names sources by absolute path records that path in the object's
`.debug_info` bridge. On KR32 and KR16 the bridge is the only place the path
lives, but KR232's assembler hashes the whole assembly text into every
`.L<hex>_` debug label, and its generated assembly carries the path in
`.debug_line` directives; KR216 hashes the translation unit's recorded source
name and its functions' definition files into its label prefix. So the same
source compiled under two absolute roots produces different code bytes before a
linker ever runs, and `krld --source-root` — which rewrites the merged bridge —
cannot repair the object or the hash.

### Decision

- `krc` accepts `--source-root=DIR` (and `--source-root DIR`) at compile time as
  well as link time. At compile time it rewrites every recorded source path that
  is absolute and lexically under `DIR` to the `/`-separated path relative to
  `DIR`, before the debug bridge and the generated assembly are produced. That
  one point feeds the bridge's `S` records, the KR232 `.debug_line` directives
  and therefore the KR232 whole-text hash, the KR216 label hash and the
  recorded `source_name`.
- The rewrite is lexical and exact. It compares path components after removing
  `.` and `..`, never touches the filesystem, the working directory, the
  environment, symlinks or letter case, and returns a relative path or the
  original bytes unchanged. Two hosts that pass their own root therefore record
  the same relative path for the same source.
- At compile time `DIR` must be an absolute path. A non-absolute root is
  refused, and an absolute input that is not under `DIR` is refused rather than
  silently left absolute, because either would produce an object that still
  depends on the build host. A relative input is already portable and is
  copied unchanged.
- Composition with the link-time rewrite, which is retained:
  1. the compile stage applies the rewrite to the paths the compiler records;
  2. the link stage applies the same option to the bridge records it merges,
     but only to records that are still absolute;
  3. so a relative path is never rewritten twice, passing the same root at both
     stages is idempotent, and a link-time root may still normalise absolute
     paths the compile stage left alone (headers outside the compile root, or
     objects compiled without the option).
  The link-time stage keeps its historical acceptance of a relative root; only
  the compile-time stage requires an absolute one.
- `__FILE__` and diagnostics keep the physical path: the option changes the
  paths recorded for the debugger, not a program-observable string and not the
  location a diagnostic quotes.
- Scope: only paths under `DIR` are remapped. Headers reached outside it — the
  staged sysroot in particular — keep their recorded paths; normalising the
  sysroot and the rest of the build tree is a separate, later decision.

### Consequences

- The same source compiled under two absolute roots on one host produces
  byte-identical objects for all four VM targets, and a linked image built from
  them is identical too. Across hosts this removes the recorded-path difference
  for the translation unit and for headers under the same root.
- A build that passes relative paths is unaffected: the option has nothing to
  rewrite, and a build without the option records exactly what it did before.
- Objects whose code comes from headers under another absolute root (the staged
  sysroot, `<tuple>` and friends) remain host-dependent until the sysroot policy
  lands.
- No new object, section, symbol or KDBG field; existing path strings carry
  different bytes. No KDBG version bump and no `.debug_info` record change.

### Alternatives considered

- **A separate `--build-root` or `--remap-path-prefix=FROM=TO` option.**
  Rejected for this step: it is the same transformation the link stage already
  names, and two spellings for one policy invite a build that passes only one of
  them. A general from/to mapper remains a possible later extension.
- **Remap in the driver only.** Rejected: the `krc::toolchain` facade is the
  public build surface, and a host that compiles through it must be able to get
  deterministic objects without shelling out to the driver.
- **Resolve the root with the filesystem (`relative`, canonical paths).**
  Rejected: it would make the recorded bytes depend on the working directory,
  symlinks and case folding, which is exactly the host dependence the option
  exists to remove.
