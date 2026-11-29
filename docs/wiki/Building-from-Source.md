# Building from Source

## Requirements

* **Visual Studio 2022 or newer** with the **Desktop development with C++**
  workload and the Windows SDK.
* A checkout **with submodules initialised**: `third_party\wireproxy` is an
  upstream git submodule pinned to v1.1.3. Clone with
  `git clone --recurse-submodules`, or run
  `git submodule update --init --recursive` after cloning.
* If `bin\wireproxy\wireproxy.exe` already exists, Go is not needed at all — the
  binary is reused. Otherwise `build.bat` downloads a pinned Go toolchain once
  and builds wireproxy from the submodule source. No binary is tracked in git.

## Build

From a command prompt in the repository folder:

```bat
build.bat
```

The script:

1. initialises the wireproxy submodule if needed, then uses
   `bin\wireproxy\wireproxy.exe` if present or builds it from
   `third_party\wireproxy` with `-mod=vendor`;
2. forces the resource compiler to re-run so the current wireproxy binary is
   embedded;
3. builds the launcher in Release x64;
4. selects the VS 2022 toolset (`v143`) automatically when MSBuild comes from a
   Visual Studio 2022 install, otherwise uses the installed default (e.g. `v145`).

Output:

```text
bin\x64\Release\OpenCodeLauncher.exe
```

The executable is self-contained: no separate `wireproxy.exe`, no Node.js and no
npm required to run it.

## Verify

```bat
bin\x64\Release\OpenCodeLauncher.exe --self-test
```

All 23 logging checks should pass. Release assets include the SHA256 of the
published executable if you want to compare builds.

## Project layout

| Path | Purpose |
| --- | --- |
| `src\main.cpp` | Orchestrator that includes the 23 functional `src\*.inc` fragments (see `src\README.md`) |
| `src\*.inc` | Functional fragments: core, logging, network, WireGuard, BYOP, app, settings, UI |
| `src\resources.rc` | Embedded wireproxy binary, import dialog, version info |
| `src\resource_ids.h` | Dialog/control IDs shared between `src\main.cpp` / `src\*.inc` and `src\resources.rc` |
| `src\OpenCodeLauncher.manifest` | Windows compatibility manifest |
| `OpenCodeLauncher.vcxproj` | Release/Debug x64 project |
| `build.bat` | Build entry point; handles wireproxy |
| `bin\wireproxy\wireproxy.exe` | Built locally by `build.bat`, then embedded; not tracked in git |
| `third_party\wireproxy\` | Upstream git submodule pinned to wireproxy v1.1.3 (source, LICENSE, Go vendor tree) |
| `docs\logging.md` | Logging schema and samples |

To bump the version, update the four version fields in `src\resources.rc` and the
`assemblyIdentity` version in `src\OpenCodeLauncher.manifest`.

## Wireproxy

The launcher embeds **[windtf/wireproxy](https://github.com/windtf/wireproxy)**
v1.1.3, a userspace WireGuard proxy for Go. `third_party\wireproxy` is a git
submodule pointing at that upstream repository, pinned to tag `v1.1.3`
(commit `31a9a34`) with its original LICENSE. `build.bat` resolves the Go
modules into a local `vendor` tree on the first build (network needed once).

No prebuilt wireproxy binary is tracked in the repository. `build.bat` compiles
it from the submodule and embeds the result at build time. See
[Credits and Disclaimer](Credits-and-Disclaimer.md) for licensing notes.

## Notes

* The distributed executable is **not signed**. Building your own copy removes
  the SmartScreen warning for that specific binary.
* The source ZIP attached to each release is generated from the exact tagged
  commit (`git archive`). It contains the submodule gitlink, not the wireproxy
  files themselves — run `git submodule update --init --recursive` after
  extracting to fetch the pinned upstream source.
* Debug builds write logs next to the executable like Release builds; set
  `LAUNCHER_LOG_DIR` to redirect them during development.

## See also

* [Files and Folders](Files-and-Folders.md)
* [Logging](Logging.md)
