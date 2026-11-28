# AGENTS.md — working on OpenCode Launcher

Guidance for AI agents (and humans) modifying this repository. The public-facing
docs live in the **GitHub wiki**, not in this file tree; this file is for
contributors changing the code.

## What this project is

A single-file Win32 C++ launcher for OpenCode Desktop and the OpenCode CLI. It
starts the chosen app behind a local HTTP proxy using one of five routes
(Cloudflare WARP v4/v6, WireGuard v4/v6, bring-your-own-proxy), rebuilds the
tunnel on the same local port for **Change IP**, and logs everything to both a
painted panel and `log\latest.log`.

The desktop app is a fork; the original source is harmonyxbt's OpenCode **CLI**
launcher. The project is heavily vibecoded, unsigned and has no formal test
suite beyond the built-in `--self-test`. Keep changes small and verifiable.

## Layout

| Path | Purpose |
| --- | --- |
| `src\main.cpp` | ~12k lines: UI, routes, relay, settings, logging. Almost all changes land here. |
| `src\resources.rc` | Embedded wireproxy binary, import dialog, version info (currently 1.0.1.0). |
| `src\resource_ids.h` | Dialog/control IDs shared with `main.cpp`. |
| `src\OpenCodeLauncher.manifest` | Compatibility manifest; keep its version in sync with `resources.rc`. |
| `OpenCodeLauncher.vcxproj` | Release/Debug x64 project. |
| `build.bat` | Build entry point: submodule init, Go toolchain, wireproxy build, MSBuild. |
| `third_party\wireproxy\` | **Git submodule**, pinned to upstream windtf/wireproxy v1.1.3 (`31a9a34`). Never vendor its files as plain copies. |
| `bin\wireproxy\wireproxy.exe` | Built locally by `build.bat`, embedded at build time. **Not tracked.** |
| `docs\logging.md` | Developer logging schema and samples (in-tree). |
| `README.md` | Short overview + links to the wiki. Do not move long docs back here. |
| `THIRD_PARTY_NOTICES.md` | Upstream wireproxy attribution and licence text. |

The wiki is a **separate git repository**
(`https://github.com/nonsenseded/opencode-launcher.wiki.git`, pages as `*.md`,
plus `_Sidebar.md` / `_Footer.md`). Wiki contents are not part of `main`.

## Build and verify

```bat
git submodule update --init --recursive
build.bat /nopause
bin\x64\Release\OpenCodeLauncher.exe --self-test
```

* Requires Visual Studio 2022+ with Desktop development with C++.
* `build.bat` downloads a pinned Go toolchain into `tools\` if needed, runs
  `go mod vendor` on the first build (network needed once), compiles wireproxy
  from the submodule into `bin\wireproxy\wireproxy.exe`, then embeds it.
* `--self-test` must print `RESULT: all logging self-tests passed` (23 checks).
  It only writes to `LAUNCHER_LOG_DIR` / a temp directory.
* MSBuild may fail with `LNK1101: incorrect MSPDB140.DLL version` when run in a
  restricted sandbox; retry outside the sandbox rather than changing the build.
* Clear `HTTP_PROXY` / `HTTPS_PROXY` / `ALL_PROXY` and set `NO_PROXY=*` for
  `git` / `gh` network commands in this environment.

## Code map

| Area | Functions to start with |
| --- | --- |
| Startup / single instance | `wWinMain`, `WndProc` |
| Settings | `LoadSettings`, `SaveSettings`, `ReconcileSavedAppMode` |
| Launch pipeline | `RunPipeline`, `EnsureOpenCode`, `LaunchDesktopApp`, `LaunchCliApp`, `BuildEnvBlock` |
| WireGuard | `SetupWireGuard`, `StartWireGuardProxyOnce`, `ReadWireGuardConfigBlocks`, `PickWidestBlock`, `WarnMissingWireGuardBlock` |
| WARP | `EnsureWarp`, `ConnectWarp`, `DisconnectWarp` |
| BYOP | `PickByopUpstream`, `ConnectViaUpstream`, `StartByopRelay`, `HandleByopClient`, `SetupByop`, `ChangeByopUpstream` |
| Egress / IP | `FetchPublicIpInfo`, `FetchPublicIpAuto`, `SetSocketIoTimeout` |
| Change IP | `RequestChangeIp`, `MaybeAutoRotate`, `ChangeIpNow` |
| App detection | `DetectOpenCodeDesktop`, `DetectOpenCodeCli`, `FindRunningDesktopApp` |
| Logging / self-test | `LogAt`, `EmitLog`, `EmitVerbose`, `RotateLogLocked`, `RunLoggingSelfTest` |

## Invariants — do not break these

1. **Mode persistence.** A successful launch writes `[general] app=desktop|cli`.
   Desktop is the default; a stale `cli` falls back when the CLI is missing or a
   desktop instance is already running.
2. **Single instance per session.** A second launcher focuses the existing window.
3. **Change IP never restarts the app.** Only the tunnel/relay behind the fixed
   local port is rebuilt. Auto-rotation uses the same path every 10 minutes.
4. **BYOP egress is verified through the relay** with `allowDirect=false`; one
   alternate upstream is tried before failing. Never restore a direct fallback
   or let a silent proxy hang setup — handshake socket timeouts, the 15 s client
   header timeout and the 30 s probe cap must stay.
5. **The desktop cannot be retro-proxied.** Refuse to start if an unrelated
   desktop instance is already running.
6. **Secrets stay redacted** in logs (`PrivateKey`, `PresharedKey`, passwords,
   `user:pass@` URLs). Keep the redaction self-tests passing.
7. **Documentation examples are neutral**: `2001:db8::/32` for IPv6,
   `192.0.2.x` / `198.51.100.x` for IPv4, and `config1.conf`, `config2.conf`, ...
   for config names. Never copy real provider addresses or local IPs into docs,
   templates or sample logs.
8. **No binaries, keys or local state in git.** `settings.ini`, `log\`,
   `runtime\`, `wireguard\`, `wireguard-used-*.txt`, `tools\`,
   `bin\wireproxy\wireproxy.exe` are all ignored on purpose.
9. **The repo is private.** Do not change visibility without asking; GitHub Free
   hides the wiki on private repos, so the Wiki tab disappears but the wiki git
   repo and its pages remain intact.

## Style

* Unicode Win32 API (`*W`), `std::wstring` / `std::wstring_view`, wide literals.
* Shared state uses `std::atomic` plus explicit mutexes; preserve that pattern.
* User-visible lines go through `EmitLog` / `EmitVerbose`; developer diagnostics
  use `LOG_DEBUG` / `LOG_INFO` / `LOG_WARN` / `LOG_ERROR`.
* `SaveSettings` is forward-declared above `RunPipeline` — keep that if you move
  the function.
* Prefer editing the wiki repository for user documentation; keep `README.md`
  short.

## Release checklist

1. Bump version in `src\resources.rc` (four fields) and
   `src\OpenCodeLauncher.manifest`.
2. `build.bat /nopause` → `bin\x64\Release\OpenCodeLauncher.exe`.
3. `--self-test` passes.
4. Tag the commit and attach the exe plus `git archive` source ZIP to a GitHub
   release; record the SHA256 in the release notes.
5. `git archive` stores the submodule as a gitlink only — the source ZIP needs
   `git submodule update --init --recursive` after extraction. Say so in notes.

## Validation checklist for changes

* [ ] Release build succeeds with no new warnings.
* [ ] `--self-test` passes all checks.
* [ ] No real IPs, credentials, local paths or private keys in changed text.
* [ ] Docs updated in the wiki if behaviour changed.
* [ ] Version bumped if the binary changed and a release is intended.
