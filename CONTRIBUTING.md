# Contributing

Issues and pull requests are welcome.

## The one rule

**Nothing from the game goes in the repository.** No game files (`game/`,
`.POD`, `.EXE`), no lifted C (`src/recomp/gen/`), no catalog or seed
dumps (`work/`), no disassembly listings, nothing generated from the game's
binaries. The tool ships; its output is made on each person's machine from
their own copy. `.gitignore` covers the usual paths; check `git status` before
you commit anyway. Screenshots of the game running are fine.

## Where a fix belongs

- A bug in the lifter, the catalog or the native bridge belongs in
  [pcrecomp](https://github.com/sp00nznet/pcrecomp), on a branch with its own
  PR.
- A host-side shim or hook for this game goes in `src/runtime/host.c` (Windows) or `src/linux/main.c` (Linux), with a
  comment that says what it fixes and why.
- A wall you got past goes in `docs/bringup.md`: what it looked like, what it
  was, what moved it.

## Where your code comes from

Contributions must be original or MIT-compatible. Don't port code from GPL
projects (Wine, DOSBox, emulators).
