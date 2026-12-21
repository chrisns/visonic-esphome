# Contributing

Thank you for looking. Issues and pull requests are welcome. This is alarm firmware, so I
ask for more care than usual.

## Before you start

- Open an issue first for anything bigger than a small fix, so that I can agree the
  approach. Changes to what the firmware sends to the panel or the cloud need a reason and a
  test.
- Scope: Visonic PowerMaster panels, with the board as the PowerLink master. The
  PowerMaster-30 is tested live; the -10 and -33 are untested; the -360 and -360R are
  unverified and probably cannot work (see the scope page). PowerMax panels are out of scope.

## Building and testing

The native test suites need a C++20 compiler (Homebrew LLVM on macOS) and Python 3:

```sh
make test     # the portable core, every native configuration
make ha6      # the Home Assistant surface
```

The head of the `Makefile` lists what else there is (ESPHome builds, the QEMU emulator run, the
mock panel and mock cloud). Nothing in the test suites talks to a real panel, the vendor's
cloud or a real Home Assistant: every socket is on 127.0.0.1.

A pull request should keep `make test` and `make ha6` passing, and add a test for the
behaviour it changes.

## Keeping private data out

Panel captures and logs carry the panel id, the codes and your home's zone names.

- Never commit a capture, a live log, a `secrets.yaml` or a firmware image. `.gitignore`
  covers the usual names.
- Fixtures use invented values only (panel id `1A2B3C`, invented zone names).
- `tools/leak_check.py` is a pre-commit guard. Put the values that identify your own panel in
  `~/.config/visonic-esphome/denylist` (one per line) and install the hooks:

  ```sh
  tools/leak_check.py --print-hook pre-commit > .git/hooks/pre-commit
  tools/leak_check.py --print-hook commit-msg > .git/hooks/commit-msg
  chmod +x .git/hooks/pre-commit .git/hooks/commit-msg
  ```

  Without a denylist it still refuses secrets files, keys and captures by name.

## Style

- C++20 with no exceptions, no RTTI and no heap in the core (`components/visonic_core`).
  The core must stay free of ESPHome includes.
- Comments say why, in plain British English.
- Code derived from pyvisonic or the visonic integration says so in its header.
