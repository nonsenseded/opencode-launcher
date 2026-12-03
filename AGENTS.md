# AGENTS.md — OpenCode Launcher Developer & AI Agent Guide

Comprehensive technical reference for AI agents and human contributors working
on **OpenCode Launcher** (`boredcommunity/opencode-launcher`, hosted on GitLab).

> **Where docs live:** User-facing documentation lives in **`docs/wiki/` in this
> repository**, next to the code. The GitLab wiki is only a pointer. Keep
> `README.md` short and its link table in sync, and put contributor/architecture
> guidance here (and logging schema details in `docs/logging.md`).

---

## 1. Project Overview & Provenance

**OpenCode Launcher** is a portable, single-executable Win32 C++17 GUI launcher
for **OpenCode Desktop** (Electron) and the **OpenCode CLI** (`opencode.exe` /
`opencode.cmd`).

Its core design goals are:

1. **Five selectable proxy routes** exposed to the launched app as a single
   fixed local HTTP proxy (`127.0.0.1:<port>`):
   - **WireGuard IPv6** / **WireGuard IPv4** — userspace `wireproxy.exe`
     (embedded as a Win32 `RCDATA` resource, never installs a kernel driver or
     modifies Windows routes).
   - **Cloudflare IPv6** / **Cloudflare IPv4** — official `warp-cli` in local
     `mode proxy` on `127.0.0.1:40000` (MASQUE protocol).
   - **Bring Your Own Proxy (BYOP)** — in-process local TCP HTTP proxy relay
     forwarding to an explicit upstream or a probed proxy list (`http`, `https`,
     `socks4`, `socks5`).
2. **Zero-restart IP rotation ("Change IP"):** Rebuilds only the tunnel/relay
   behind the same local port (`g_routeProxy`), so OpenCode keeps running
   uninterrupted. Repeats automatically every 10 minutes (`kAutoRotateIntervalMs`).
3. **Desktop + CLI support:** One toolbar toggle switches front ends. The last
   app that actually launched is persisted in `settings.ini`. Missing apps offer
   automatic `winget` installation (plus `npm` fallback for CLI).
4. **Portable single-folder state:** `settings.ini`, `wireguard\`, `runtime\`,
   `log\`, and UTC-day used-address history files live next to the executable.
5. **High-signal structured logging:** Async single-writer file logger with
   secret redaction, rotation, fallback, heartbeat snapshots, crash handlers,
   and an offline `--self-test` suite (23 checks).

### Attribution & Risk Posture

- **Provenance:** The original source was written by **0xharmony**, a friend of
  the maintainer, who handed it over; this launcher is the modified fork. Legacy
  repo names are `opencode-by-harmonyxbt-source` and
  `opencode-by-harmonyxbt-desktop-source` (the direct base). Never misattribute
  the desktop app as the original, and do not imply 0xharmony maintains or
  endorses it.
- **No OpenCode code:** This repository and the built executable contain no
  OpenCode source. It is an independent launcher for the official app, which is
  installed separately. **Not affiliated with, endorsed by, or supported by
  OpenCode.**
- **Third-party:** The only third-party repository used is `windtf/wireproxy`
  (v1.1.3, git submodule). See `THIRD_PARTY_NOTICES.md`.
- **License:** This launcher is **MIT** (`LICENSE`) — free to use, modify and
  fork. Third-party components keep their own licences.
- **Quality posture:** Heavily vibecoded, unsigned binary, no automated test
  suite beyond `--self-test`. Make small, targeted, auditable changes and always
  verify with a clean Release build + `--self-test` (plus manual or VM testing
  for networking/UI changes).

---

## 2. Repository Layout

The repository tracks these entries on `main`:

| Path | Tracked | Purpose |
| --- | --- | --- |
| `src\main.cpp` | Yes | ~169-line orchestrator: Win32/CRT includes, resource IDs, lib pragmas, then the functional fragments in their original order. Keep the include order unchanged. |
| `src\*.inc` | Yes | 23 functional fragments in `core\`, `logging\`, `network\`, `wireguard\`, `byop\`, `app\`, `settings\`, `ui\`. Part of the single translation unit, not separately compiled. See `src\README.md`. |
| `src\resources.rc` | Yes | Embeds `../bin/wireproxy/wireproxy.exe` as `IDR_WIREPROXY` (`RCDATA` 102), defines modal dialog `IDD_IMPORT_CONFIG`, and holds `VERSIONINFO` (currently `0.1.5.0`). |
| `src\resource_ids.h` | Yes | Shared dialog/control IDs (`IDD_IMPORT_CONFIG`, `IDC_IMPORT_*`) used by `main.cpp` and `resources.rc`. |
| `src\OpenCodeLauncher.manifest` | Yes | Win32 manifest: `version="0.1.5.0"` (keep in sync with `resources.rc`), Common Controls v6, OS compatibility GUIDs, `PerMonitorV2` DPI awareness. |
| `OpenCodeLauncher.vcxproj` | Yes | MSBuild `Debug\|x64` and `Release\|x64` C++17 project (`/W4`, `/SDL`, `/MT`, `/utf-8`, default toolset `v145`). |
| `build.bat` | Yes | End-to-end build script: submodule init → Go toolchain → `wireproxy.exe` build → stale `.res` cleanup → MSBuild `Release\|x64`. |
| `third_party\wireproxy\` | Submodule | Git submodule pinned to upstream `windtf/wireproxy` tag `v1.1.3` (`31a9a34`). **Never copy or vendor its source files directly into `main`.** |
| `docs\logging.md` | Yes | Developer logging schema, level precedence, sample logs, and self-test overview. |
| `docs\wiki\` | Yes | 14 user-facing Markdown pages; single source of truth for documentation. Edit here, not in the GitLab wiki. |
| `docs\RECOMMENDATIONS.md` | Yes | Maintainer suggestions for going public; not a user manual. |
| `LICENSE` | Yes | MIT license for this launcher; keep third-party licences in `THIRD_PARTY_NOTICES.md`. |
| `README.md` | Yes | Concise landing page + visitor badge + warning + quick start + `docs/wiki` link table. Do not move long documentation back here. |
| `THIRD_PARTY_NOTICES.md` | Yes | Upstream `windtf/wireproxy` license text and component credits. |
| `AGENTS.md` | Yes | This file. |
| `.gitmodules` | Yes | Points `third_party/wireproxy` to `https://github.com/windtf/wireproxy.git`. |
| `.gitignore` | Yes | Blocks build outputs, local toolchains, embedded wireproxy binary, and all local runtime/secret files. |

### Explicitly Ignored Paths (Never Force-Add)

- **Build artifacts:** `/obj/`, `/bin/x64/`, `/bin/wireproxy/wireproxy.exe`, `*.pdb`, `.vs/`, `*.user`, `*.suo`, `*.bak`
- **Local tool downloads:** `/tools/` (auto-downloaded Go toolchain), `third_party/**/.git/`
- **Runtime state & secrets:** `/runtime/`, `/log/`, `/wireguard/`, `wireguard.conf`, `wg.conf`, `wireguard-used-64.txt`, `wireguard-used-ip.txt`, `*.ini`, `*.log`

### Documentation in the repository

- User docs: `docs\wiki\` — 14 Markdown pages (`Home.md` plus 13 topic pages).
  This is the single source of truth; the GitLab wiki holds only a pointer page.
  Relative links between pages use the `Page.md` filename form.
- Developer docs: `docs\logging.md` (log schema) and
  `docs\RECOMMENDATIONS.md` (pre-public suggestions). This file is the agent and
  contributor guide.
- Keep `README.md`'s documentation link table in sync when pages are added or
  renamed. See Section 12 for the editing workflow.

---

## 3. Build, Run & Verification

### Standard Build & Self-Test Commands

```bat
git submodule update --init --recursive
build.bat /nopause
bin\x64\Release\OpenCodeLauncher.exe --self-test
```

Expected self-test output ends with:

```text
RESULT: all logging self-tests passed
```

(Exit code `0`, 23 passing checks. Uses `LAUNCHER_LOG_DIR` pointing to a temp
folder under `%TEMP%\opencode-launcher-selftest-<pid>` and cleans it up before
exiting.)

### What `build.bat` Does Internally

1. **Submodule check (`[1/3]`):** If `third_party\wireproxy\go.mod` is missing,
   runs `git submodule update --init --recursive third_party\wireproxy`.
2. **WireProxy reuse or build (`[1/3]`):**
   - If `bin\wireproxy\wireproxy.exe` already exists, reuses it. Delete that
     file to force a rebuild of wireproxy.
   - Otherwise locates `go` on `PATH` or `tools\go\bin\go.exe`. If missing,
     downloads Go `1.27.4` (`windows-amd64.zip`) into `tools\go` and verifies
     its pinned SHA-256 checksum.
   - If `third_party\wireproxy\vendor` does not exist, runs `go mod vendor`
     (requires network access once).
   - Builds statically with `CGO_ENABLED=0`, `-mod=vendor -trimpath`,
     `-ldflags "-s -w -X main.version=<tag>"` into `bin\wireproxy\wireproxy.exe`.
3. **MSBuild discovery & compilation (`[2/3]`):**
   - Locates `MSBuild.exe` via `vswhere.exe` (with hardcoded fallbacks for VS 18
     and VS 2022 editions).
   - Deletes `obj\x64\Release\resources.res` before building so the resource
     compiler always re-embeds the current `bin\wireproxy\wireproxy.exe`.
   - Automatically appends `/p:PlatformToolset=v143` when MSBuild is under
     `\2022\`; `OpenCodeLauncher.vcxproj` defaults to `v145` (VS 18).
   - Compiles `OpenCodeLauncher.vcxproj` (`Release|x64`, `/W4`, `/SDL`,
     `/std:c++17`, `/MT`, `/utf-8`, `/GL`, `/OPT:REF`, `/OPT:ICF`).
4. **Output (`[3/3]`):** `bin\x64\Release\OpenCodeLauncher.exe`. Nothing is
   copied outside the repo.

### Compiler / Linker Configuration (`OpenCodeLauncher.vcxproj`)

- **Language:** C++17 (`stdcpp17`), Unicode (`UNICODE;_UNICODE`), `/utf-8`.
- **Warnings:** Level 4 (`/W4`) + SDL checks (`/SDL`). Keep the build at **0
  warnings**.
- **Runtime:** Static CRT (`MultiThreaded` in Release, `MultiThreadedDebug` in
  Debug) so the executable needs no VC++ redistributable.
- **Subsystem:** Windows (`wWinMain`).
- **Linked libs** (in `.vcxproj` + `#pragma comment(lib, ...)` in `main.cpp`):
  `winhttp`, `ole32`, `shell32`, `comctl32`, `dwmapi`, `uuid`, `uxtheme`,
  `advapi32`, `bcrypt`, `comdlg32`, `ws2_32`, `iphlpapi`, `psapi`, `version`.

### Environment Gotchas

- **`LNK1101: incorrect MSPDB140.DLL version`:** Can occur when running MSBuild
  inside a restricted sandbox. Retry outside the sandbox before modifying build
  or project settings.
- **Proxy environment variables with `git` / `gh`:** Clear `HTTP_PROXY`,
  `HTTPS_PROXY`, `ALL_PROXY` and set `NO_PROXY=*` when invoking `git` or `gh`
  network commands if running inside a proxied OpenCode session.
- **Live launcher binary swap:** If the user is running OpenCode Desktop
  *launched by* `OpenCodeLauncher.exe`, killing that launcher will terminate
  their OpenCode Desktop session (and this agent session) via the Job Object.
  To update an installed binary in place, rename the running `.exe` to a
  timestamped `.bak.exe` and copy the new `.exe` beside it.

---

## 4. `src\main.cpp` Section & Code Map

The line ranges below refer to the historical monolithic `src\main.cpp`. The
code is now split into 23 functional `.inc` fragments included by a thin
`src\main.cpp`; see `src\README.md` for the current file map. The responsibilities
and key symbols below are still accurate.

| Section | Lines | Responsibilities | Key Symbols |
| --- | --- | --- | --- |
| Headers & Shared State | `1–322` | Includes, `#pragma comment(lib)`, control IDs, `WM_APP_*`, `RouteMode`, globals, mutexes, atomics | `RouteMode`, `WireGuardConfigEntry`, `kAutoRotateIntervalMs`, `kWireProxyDownloadUrl`, `kDefaultByopList` |
| Logging Core | `323–543` | Levels, `LogRecord`, `RedactSecrets`, previous-session log archiving | `LogLevel`, `RedactSecrets`, `ArchivePreviousLogLocked` |
| Async Log Writer & Rotation | `544–1165` | Bounded queue, writer thread, 10 MB rotation, 5-archive prune, 30 s fallback retry, `LogAt`, `Emit*` macros | `LogWriterLoop`, `RotateLogLocked`, `PruneRotatedLogs`, `TryOpenLogFile`, `LogAt`, `EmitLog`, `EmitVerbose`, `LOG_*`, `EmitBusy`, `EmitStatus`, `EmitIp` |
| Log Levels, Scopes & Crash Handlers | `1166–1541` | CLI/env/INI resolution, correlation scopes, phase timers, session summary, crash handlers | `ParseLoggingArgs`, `ResolveLogging`, `LogModuleScope` (`LOG_MODULE`), `LogOperationScope` (`LOG_OP`), `LogBeginRun`, `LogEndRun`, `LogPhaseMark`, `LogFinalSummary`, `LogUnhandledExceptionFilter`, `LogTerminateHandler`, `LogShutdown` |
| Logging Self-Test | `1542–1699` | Offline `--self-test` suite (23 checks) | `RunLoggingSelfTest` |
| Small Helpers | `1700–1960` | Env, elevation, file/path/string I/O, UTF-8/UTF-16, portable dirs, legacy block-state migration, UTC date/time | `GetEnv`, `ExeDirectory`, `ReadTextFile`, `WriteTextFile`, `WireGuardStateDir`, `MigrateLegacyBlockState`, `BlockStateFile`, `UtcDateString` |
| Process Execution | `1961–2116` | Hidden subprocess execution with captured stdout/stderr and timeout | `RunCommand`, `EmitCommandOutput` |
| Tool Discovery | `2117–2320` | Locating OpenCode Desktop, OpenCode CLI, `npm`, and `warp-cli` | `DetectOpenCodeDesktop`, `DetectOpenCodeCli`, `DetectNpm`, `DetectWarp` |
| WARP Download & Trace | `2321–2551` | WinHTTP file download, elevated MSI install, `cdn-cgi/trace` parser | `WinHttpDownload`, `InstallMsiElevated`, `FetchTrace`, `TraceValue` |
| Setup & Install Steps | `2552–2905` | Interactive install prompt, `winget`/npm installation, WARP renewal | `InstallPackageWithWinget`, `AskAutomaticInstall`, `EnsureOpenCode`, `EnsureOpenCodeCli`, `EnsureWarp`, `RunWarpCli`, `RenewWarp` |
| WireGuard Parsing & Randomization | `2906–3112` | CIDR parsing & prefix matching for IPv6/IPv4 | `RandomizeIpv6Address`, `ParseIpv6Prefix`, `Ipv6InPrefix`, `ParseIpv4Prefix`, `Ipv4InPrefix` |
| Used-Address Tracking & Config Normalization | `3113–4404` | UTC-day uniqueness files, randomized address generation, family filtering, `wireguard\*.conf` discovery/selection, block parsing (`# opencode-block`, `PostUp`/`PostDown`, comments) | `LoadUsedBlocksToday`, `GenerateRandomizedAddress`, `NormalizeWireGuardConfig`, `ListWireGuardConfigs`, `ResolveWireGuardConfig`, `SelectWireGuardConfigForRun`, `ReadWireGuardConfigBlocks`, `PickBestRouteBlock`, `PickWidestBlock` |
| WireGuard Routed-Block Settings & wireproxy Lifecycle | `4405–6165` | 5-tier block lookup, `[wireguard.blocks]` persistence, templates, session header, embedded resource extraction, Tailscale IPv6 endpoint rewrite, `wireproxy` spawn & `/metrics` polling, public IP & egress checks | `FindWireGuardBlockForConfig`, `PersistWireGuardBlock`, `WarnMissingWireGuardBlock`, `EnsureWireGuardConfigTemplate`, `LogSessionHeader`, `EnsureWireProxy`, `StopWireGuardProxy`, `RewriteEndpointToTailscaleIpv6`, `PipeReaderLoop`, `StartWireGuardProxyOnce`, `StartWireGuardProxy`, `FetchPublicIpInfo`, `FetchPublicIpAuto`, `VerifyProxyEgress`, `SetupWireGuard` |
| Bring Your Own Proxy (BYOP) | `6166–7149` | Proxy URL parsing, bounded socket helpers, SOCKS5/SOCKS4/HTTP CONNECT upstream dialer, local relay accept/client/relay loops, parallel proxy list probing, egress-verified setup & swap | `ParseProxyUrl`, `SetSocketIoTimeout`, `ConnectTcp`, `ConnectViaUpstream`, `RelayLoop`, `HandleByopClient`, `ByopAcceptLoop`, `StartByopRelay`, `StopByopRelay`, `PickByopUpstream`, `SetupByop`, `ChangeByopUpstream` |
| Launching OpenCode (Env & LAN Bypass) | `7150–7399` | LAN subnet host expansion and child environment block construction | `DetectLocalSubnetHosts`, `BuildEnvBlock` |
| OpenCode Desktop Process Control | `7400–7585` | Stopping managed app, enumerating/matching running Desktop instances | `StopDesktopApp`, `FindRunningDesktopApp`, `FindDesktopMainProcess` |
| Shared v2 Service, PAC Server & App Launch | `7586–8230` | `service.json` version sync, local HTTP PAC server, Desktop/CLI `CreateProcessW`, Desktop update-restart adoption | `QueryLiveServiceVersion`, `SyncDesktopServiceVersion`, `RestoreDesktopCliVersion`, `StartPacServer`, `StopPacServer`, `LaunchDesktopApp`, `LaunchCliApp`, `AdoptRestartedDesktop`, `CheckDesktopAppState` |
| Heartbeat | `8231–8344` | 15-second process/tunnel/PAC/log health snapshot | `ProcessStatText`, `LogHeartbeatTick` |
| Pipeline | `8345–8598` | Main Start orchestration and tunnel teardown on app launch failure | `AbortPipelineAfterAppFailure`, `RunPipeline` |
| Settings | `8599–8798` | `settings.ini` read/write and startup app-mode reconciliation | `SettingsFile`, `SaveSettings`, `LoadSettings`, `ReconcileSavedAppMode` |
| UI Helpers, Menus & Import Dialog | `8799–11218` | DPI scaling, fonts, panel & log painting, scroll/drag, toolbar layout, Change IP / live config switch, custom Route & Config popups, Import Provider Config dialog | `PaintPanel`, `PaintLogView`, `LayoutChildren`, `UpdateUiState`, `StartWorker`, `ChangeIpNow`, `ApplyWireGuardConfigNow`, `RequestChangeIp`, `MaybeAutoRotate`, `RouteMenuProc`, `ConfigMenuProc`, `ImportConfigDlgProc`, `ImportWireGuardConfig` |
| Window Procedure | `11219–11809` | Owner-drawn buttons, dark mode, double-buffered backbuffer, `WndProc` (messages, timer, close prompt, cleanup) | `PaintLauncherButton`, `EnableDarkModeForProcess`, `ApplyDarkControlTheme`, `WndProc` |
| Entry Point | `11810–12044` | Process initialization, single-instance mutex, window creation, message loop, final teardown | `wWinMain` |

---

## 5. Architecture & Key Flows

### 5.1 Startup & Shutdown Lifecycle (`wWinMain` & `WndProc`)

**Startup sequence (`wWinMain`):**
1. `EnableDarkModeForProcess()` (undocumented `uxtheme.dll` ordinals 135/136).
2. Install crash handlers (`LogUnhandledExceptionFilter`, `LogTerminateHandler`).
3. `ParseLoggingArgs()`. If `--self-test` was passed, run `RunLoggingSelfTest()`
   and exit immediately without touching UI, Winsock, or user logs.
4. Enable `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` and `InitCommonControlsEx`
   (ComCtl v6 for dark native controls in the Import dialog).
5. `WSAStartup(2, 2)` and `CoInitializeEx(COINIT_APARTMENTTHREADED)`.
6. Single-instance mutex `Local\OpenCodeLauncher.SingleInstance`: if already
   present, restore & foreground `FindWindowW(L"OpenCodeLauncherWindow", nullptr)`
   and exit cleanly (closing mutex, COM, Winsock).
7. `LoadSettings()` → `ResolveLogging()` (starts async log writer thread) →
   `MigrateLegacyBlockState()` → `ReconcileSavedAppMode()`.
8. Local-only app detection populates `g_openCodePath` or `g_cliPath` so the UI
   panel shows the real path before the first Start.
9. `EnsureWireGuardConfigTemplate()` creates `wireguard\` (and a starter
   template + `README.txt` if no `.conf` exists).
10. Create main window (`WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN`, centered on
    work area, `HWND_NOTOPMOST`), apply `DWMWA_USE_IMMERSIVE_DARK_MODE`, start
    1-second `WM_TIMER` (`id = 1`), log startup summary + `LogSessionHeader()`.

**Shutdown sequence (`WM_CLOSE` → `WM_DESTROY` → post-loop):**
- `WM_CLOSE`: if `g_busy || g_appRunning`, prompts with `MessageBoxW`
  (`MB_DEFBUTTON2`, default No). Declining keeps the launcher open.
- `WM_DESTROY`: kills timer 1 → logs `cleanup` phase → `StopDesktopApp(false)` →
  `StopWireGuardProxy()` → `StopByopRelay()` → deletes generated
  `runtime\wireproxy.conf` and extracted `runtime\wireproxy.exe` → if
  `g_warpManaged.exchange(false)`, calls `DisconnectWarp()` → verifies no owned
  process/socket remains (logs `LOG_ERROR` if anything leaked) →
  `LogFinalSummary` → `g_closing = true` → `LogShutdown()` → frees backbuffer →
  `PostQuitMessage(0)`.
- Post-loop in `wWinMain` defensively repeats `StopDesktopApp`,
  `StopWireGuardProxy`, `StopByopRelay`, frees GDI handles, flushes log if not
  already shut down, closes `singleInstance`, calls `CoUninitialize()` and
  `WSACleanup()`.

### 5.2 Launch Pipeline (`RunPipeline`)

Runs on a detached worker thread spawned by `StartWorker` (guarded by atomic
`g_busy` CAS):

1. **Pre-network duplicate check (Desktop mode only):** Calls
   `DetectOpenCodeDesktop()` + `FindRunningDesktopApp()`. If an existing Desktop
   instance is running, aborts immediately before touching any tunnel (an
   already-running Electron app cannot be retro-proxied).
2. **Clear previous transports:** Stops `wireproxy`, stops BYOP relay,
   disconnects managed WARP if `g_warpManaged`, sets `g_routeMode = kRouteNone`.
3. **Establish selected route:**
   - **WireGuard (`kRouteWireGuardV4` / `kRouteWireGuardV6`):** Selects config
     (`SelectWireGuardConfigForRun`) and runs `SetupWireGuard(proxy, ipv4)`. If
     it fails, **automatically falls back to Cloudflare WARP** of the same
     address family (`kRouteWarpV4` / `kRouteWarpV6`).
   - **Cloudflare WARP (`kRouteWarpV4` / `kRouteWarpV6`):** Runs `EnsureWarp()`
     + `RenewWarp()`, sets `g_routeProxy = "127.0.0.1:40000"`, `g_warpManaged = true`.
   - **BYOP (`kRouteByop`):** Runs `SetupByop(proxy)`. **Never falls back** to
     WARP or direct traffic; fails cleanly if no upstream carries HTTPS traffic
     through the relay.
4. **Public IP banner:** Queries `FetchPublicIpAuto(ip, false)` (BYOP) or
   `FetchPublicIpInfo(RouteIsIpv4(active), ip)` (WireGuard/WARP) and posts
   `WM_APP_IP`.
5. **Locate / install & launch app:**
   - **CLI mode:** `EnsureOpenCodeCli()` → `LaunchCliApp(cli)`.
   - **Desktop mode:** `EnsureOpenCode()` → second `FindRunningDesktopApp()`
     guard → `LaunchDesktopApp(oc)`.
   - **On launch success:** Marks `run` phase, sets status `Running.`, calls
     `SaveSettings()` (persisting the mode that *actually* launched), and
     `StartWorker` sets `g_lastAddressChangeTick = GetTickCount64()` to start
     the 10-minute auto-rotate timer.
   - **On locate/launch failure:** Calls `AbortPipelineAfterAppFailure()` to
     tear down the tunnel immediately so no orphaned proxy idles.

### 5.3 Desktop vs. CLI Mechanics

| Aspect | OpenCode Desktop (`g_cliMode == false`) | OpenCode CLI (`g_cliMode == true`) |
| --- | --- | --- |
| Detection (`Detect*`) | `g_openCodePath` → `%LOCALAPPDATA%\Programs\{ai.opencode.desktop,opencode,OpenCode}` → `%ProgramFiles%`/`(x86)` → single-level scan of `%LOCALAPPDATA%\Programs\*` and `ProgramFiles\*` for `OpenCode.exe` | `PATH\opencode.exe` → WinGet `Links\opencode.exe` → `%APPDATA%\npm\node_modules\@opencode\cli\bin\opencode.exe` → WinGet `Packages\Anomaly.OpenCode_*\opencode.exe` → Desktop's `resources\opencode-cli.exe` → `<exeDir>\opencode[-cli].exe` → `%APPDATA%\npm\opencode.cmd` |
| Auto-install | `winget` (`Anomaly.OpenCode.Desktop`, silent) | `winget` (`Anomaly.OpenCode`) → fallback `npm install -g @opencode/cli@latest` |
| Proxy injection | Local PAC HTTP server + `--proxy-pac-url="http://127.0.0.1:<pacPort>/proxy.pac"` (fallback `--proxy-server="http://<proxy>"`) **AND** child env block | Child env block only (`HTTP_PROXY`/`HTTPS_PROXY`/`ALL_PROXY`/`NO_PROXY`/`no_proxy`) |
| Spawn flags & CWD | `CREATE_UNICODE_ENVIRONMENT`, CWD = Desktop exe dir | `CREATE_NEW_CONSOLE \| CREATE_UNICODE_ENVIRONMENT`, CWD = `%USERPROFILE%`; `.cmd`/`.bat` wrapped via `%ComSpec% /d /s /c` |
| Job Object | `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` | `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` |
| Service version sync | `SyncDesktopServiceVersion` aligns `resources\opencode-cli.version` with live `%USERPROFILE%\.local\state\opencode\service.json` (restored after 15 s or exit) | N/A |
| Self-update restart | 15-second grace window (`g_appRestartDeadline`) where `AdoptRestartedDesktop` adopts a newly spawned `OpenCode.exe` PID without tearing down tunnel/PAC | None; process exit immediately ends the run |
| Already-running check | Refuses to start if another `OpenCode.exe` is running | Allowed |

**Why the PAC server exists (`StartPacServer`):** OpenCode Desktop forces
`--proxy-bypass-list=<-loopback>` internally, overriding CLI bypass switches and
sending renderer-to-local-service loopback calls into the proxy (breaking UI
with `"Can't reach this server"`). Serving a tiny PAC script over loopback tells
Chromium to return `DIRECT` for `127.0.0.1`, `localhost`, `::1`, `[::1]`,
`0.0.0.0`, plain hostnames, `127.*`, and `*.local`, and `PROXY <g_routeProxy>`
for everything else.

### 5.4 WireGuard Route Details

- **Config discovery (`ListWireGuardConfigs`, `ResolveWireGuardConfig`):**
  1. `OPENCODE_WIREGUARD_CONFIG` env var overrides everything.
  2. `[wireguard] config` in `settings.ini` (legacy single-file override).
  3. `<exeDir>\wireguard\*.conf` (entries containing `PASTE_` are marked
     `usable = false` and skipped by random selection).
  4. Legacy fallback `<exeDir>\wireguard.conf` or `wg.conf`.
  - `[wireguard] select=random` picks a usable config via `BCryptGenRandom` and
    avoids repeating `g_wireGuardActiveConfig` when ≥2 usable configs exist.
- **5-tier routed-block precedence (`FindWireGuardBlockForConfig`):**
  1. `# opencode-block = <cidr>` directive inside the `.conf` file.
  2. `PostUp`/`PostDown` route prefix that contains an `[Interface] Address`.
  3. `[wireguard.blocks]` entry (`<filename>=<cidr>`) saved in `settings.ini`.
  4. Legacy `[wireguard] randomize=<cidr>` (ignored if `PASTE_*` placeholder).
  5. `[Interface] Address` hint — **diagnostics only, never enables rotation**
     (an interface address prefix does not prove the provider routes the block).
- **Rotatability & UTC-day uniqueness:**
  - Rotatable requires prefix `< 64` for IPv6 or `< 32` for IPv4.
  - Uniqueness is **always on** (no toggle; legacy `unique` key is ignored).
  - Used IPv6 `/64` keys are stored in `<exeDir>\wireguard-used-64.txt`; IPv4
    addresses in `<exeDir>\wireguard-used-ip.txt`. Entries from prior UTC dates
    are pruned at 00:00 UTC. Legacy files in `%LOCALAPPDATA%\OpenCodeLauncher`
    are copied once at startup by `MigrateLegacyBlockState()`.
- **Config normalization (`NormalizeWireGuardConfig`):** Strips the opposite
  address family from `Address`, `DNS`, and `AllowedIPs`, injects the freshly
  generated source address if rotating, and appends `[http]\r\nBindAddress =
  127.0.0.1:<proxyPort>` when writing `runtime\wireproxy.conf`.
- **wireproxy binary acquisition (`EnsureWireProxy`):**
  1. Existing `wireproxy.exe` beside exe or in `runtime\`.
  2. Preferred: extract embedded `IDR_WIREPROXY` resource to
     `runtime\wireproxy.exe` (deleted on launcher exit).
  3. Fallback: download pinned v1.1.3 tarball from GitHub, verify SHA-256
     (`kWireProxyDownloadHash`), extract with `tar.exe`.
- **Handshake & Tailscale fallback (`StartWireGuardProxy`):**
  - Spawns `wireproxy.exe -c <conf> -s -i 127.0.0.1:<healthPort>` suspended,
    attaches stdout/stderr pipes (`PipeReaderLoop` keeps a 50-line tail for
    crash/timeout dumps) and a kill-on-close Job Object, then resumes.
  - Polls `http://127.0.0.1:<healthPort>/metrics` up to 75 times × 200 ms (15 s)
    for `last_handshake_time_sec > 0`.
  - If the peer endpoint is a Tailscale IPv4 (`100.64.0.0/10`) and the first
    attempt fails, queries `tailscale status --json`, rewrites `Endpoint` to the
    peer's `fd7a:...` IPv6 address (`RewriteEndpointToTailscaleIpv6`), and
    retries once.
  - Egress check (`VerifyProxyEgress` against `api.ipify.org` /
    `api6.ipify.org`, 2 attempts) is a **warning only** for WireGuard (handshake
    already proves the tunnel; optional leak check runs when
    `[general] leak_check=true`).
- **Live config switch (`ApplyWireGuardConfigNow`):** Selecting a config from
  the **Config** popup while a WireGuard tunnel is active calls
  `RebuildWireGuardTunnel` on the existing `g_wireProxyPort` and
  `g_wireProxyHealthPort` without restarting OpenCode.

### 5.5 Cloudflare WARP Route Details

- Fixed local proxy: `127.0.0.1:40000`.
- `EnsureWarp()` locates `warp-cli.exe` or downloads `Cloudflare_WARP.msi` and
  runs an elevated MSI install (`InstallMsiElevated`).
- `RenewWarp()`: ensures `CloudflareWARP` service is `RUNNING` → `disconnect` →
  `registration delete` → `registration new` (retries once after 5 s) →
  `tunnel protocol set MASQUE` → `mode proxy` → `proxy port 40000` → `connect`
  (polls `status` up to 25 × 1 s) → verifies `cdn-cgi/trace` returns `warp=on`
  through `127.0.0.1:40000` (up to 8 × 1 s).
- `g_warpManaged` tracks whether the launcher started WARP so closing the
  launcher disconnects only sessions it owns.

### 5.6 Bring Your Own Proxy (BYOP) Details

- **Local relay (`StartByopRelay`):** Binds `127.0.0.1:0` (ephemeral port saved
  in `g_byopPort` / `g_routeProxy`). `ByopAcceptLoop` spawns a detached
  `HandleByopClient` thread per connection.
- **Client handling (`HandleByopClient`):**
  - Enforces a **15-second socket I/O timeout** while reading the client HTTP
    request header (`RecvUntil(..., "\r\n\r\n", 65536)`), then clears timeout to
    `0` for the long-lived relay phase.
  - Supports both `CONNECT host:port` (HTTPS/WebSocket) and plain-HTTP absolute
    URI requests (rewritten to origin-form, stripping `Proxy-Connection` and
    `Proxy-Authorization`).
  - Returns `502 Bad Gateway` if upstream dialing fails.
- **Upstream protocols (`ConnectViaUpstream`):**
  - `http://` and `https://` (both dialed via HTTP `CONNECT` with optional Basic
    `Proxy-Authorization`).
  - `socks5://` (with optional RFC 1929 username/password auth; IPv4, IPv6, or
    domain target).
  - `socks4://` (with SOCKS4a domain extension).
  - Every TCP connect and handshake read/write is bounded by `timeoutMs` via
    non-blocking `select` + `SetSocketIoTimeout`, then cleared to `0` once the
    tunnel is established.
- **Upstream selection (`PickByopUpstream`):**
  - If `[byop] proxy` is set: tests only that upstream with `VerifyUpstream`
    (`CONNECT api.ipify.org:443`, 4 s timeout).
  - Otherwise downloads `[byop] list` (or `kDefaultByopList`), parses
    `scheme://...` lines, shuffles with `BCryptGenRandom`, caps at **160**
    candidates, excludes current upstream when rotating, and probes with **16
    parallel worker threads** under a hard **30-second deadline**.
- **Mandatory egress verification (`SetupByop`, `ChangeByopUpstream`):**
  - After starting the relay (or swapping `g_byopCurrent`), verifies real HTTPS
    egress through the relay via `FetchPublicIpAuto(ip, /*allowDirect=*/false)`.
  - Tries **one alternate upstream** on failure before aborting. Never falls
    back to direct internet.
- **Zero-restart upstream swap:** `SetByopCurrent` atomically increments
  `g_byopGeneration`. Active `RelayLoop` instances check `g_byopGeneration` on
  every 1-second `select` tick and close cleanly so OpenCode reconnects through
  the new upstream on the same local relay port.

### 5.7 Local Network Bypass & Child Environment (`BuildEnvBlock`)

- `DetectLocalSubnetHosts()` enumerates active (`IfOperStatusUp`) IPv4 adapters
  via `GetAdaptersAddresses`:
  - Two passes: adapters with a default gateway first, then remaining adapters
    (host-only VM nets, VPNs).
  - Skips `127.0.0.0/8` and APIPA `169.254.0.0/16`.
  - Narrows prefixes wider than `/24` to the `/24` containing the adapter IP
    (at most 254 hosts per adapter) and caps total expanded hosts at **1024**.
  - Why concrete IPs instead of CIDRs: Node's `undici` matches `NO_PROXY` by
    hostname only and ignores `192.168.1.0/24` / `192.168.1.*`.
- Sets in child environment:
  - `HTTP_PROXY`, `HTTPS_PROXY`, `ALL_PROXY` = `http://<g_routeProxy>`
  - `NO_PROXY`, `no_proxy` = `localhost,127.0.0.1,0.0.0.0,::1,[::1],*.local` +
    expanded LAN hosts + `[general] no_proxy`
  - `OPENCODE_LAUNCHER_ROUTE` and legacy `OPENCODE_LIMITLESS_ROUTE` =
    `wireguard-ipv4|wireguard-ipv6|cloudflare-ipv4|cloudflare-ipv6|byop`
  - `NODE_OPTIONS` appends `--dns-result-order=ipv4first` or `ipv6first` (if not
    already specified)
  - `PATH` appends `%APPDATA%\npm`, `%ProgramFiles%\nodejs`, and (for CLI) the
    CLI executable's parent directory.

### 5.8 Change IP & 10-Minute Auto-Rotation

- **Manual:** Toolbar **Change IP** → `OnChangeIp` → `RequestChangeIp(hwnd, false)`.
- **Automatic:** `WM_TIMER` (1 s) calls `MaybeAutoRotate(hwnd)`: fires
  `RequestChangeIp(hwnd, true)` when `g_appRunning && !g_busy && !g_routeMenu &&
  !g_configMenu` and `GetTickCount64() - g_lastAddressChangeTick >= 600,000 ms`.
- Every manual or automatic trigger resets `g_lastAddressChangeTick`.
- **`ChangeIpNow()`** runs on a detached thread:
  - WireGuard: `RebuildWireGuardTunnel(route)` on the existing `g_wireProxyPort`
    / `g_wireProxyHealthPort` (picks a different config in `random` mode if ≥2
    usable configs exist, and generates a fresh unused address inside the routed
    block).
  - WARP: `RenewWarp()` on port `40000`.
  - BYOP: `ChangeByopUpstream()` (up to 2 egress-verified swaps).
  - If the rebuild fails, probes whether the previous tunnel is still reachable
    and reports accordingly. **Never restarts OpenCode.**

---

## 6. Threading, Synchronization & Custom Messages

### Threads

| Thread | Lifecycle | Notes |
| --- | --- | --- |
| Main UI thread | `wWinMain` message loop | Owns all `HWND`s, GDI objects, painting, `WM_TIMER` (1 s), menus, dialogs. **Never perform blocking network/subprocess I/O here.** |
| Pipeline / Change IP / Config-Switch worker | Detached `std::thread` per action | Mutually exclusive via atomic CAS on `g_busy`. Communicates with UI only via `EmitBusy`, `EmitStatus`, `EmitIp`, `EmitLog`, `RefreshWireGuardUi`. |
| Log writer thread | Started in `ResolveLogging()`, joined in `LogShutdown()` | Sole owner of `g_logFile` disk writes, rotation, pruning, and 30 s fallback retry. |
| `wireproxy` pipe readers (×2) | Detached `PipeReaderLoop` per spawn | Drains stdout/stderr until child exits, closes read pipe. |
| BYOP accept + client threads | `g_byopThread` (joined in `StopByopRelay`) + detached `HandleByopClient` per socket | Client threads exit on EOF, error, 15 s header timeout, `g_byopStop`, or `g_byopGeneration` mismatch. |
| PAC server thread | `g_pacThread` (joined in `StopPacServer`) | Serves `/proxy.pac` over `127.0.0.1:<g_pacPort>` while Desktop is running. |
| Service-version restore thread | Detached `std::thread` in `LaunchDesktopApp` | Sleeps 15 s after Desktop launch, then calls `RestoreDesktopCliVersion(exe)`. |

### Mutexes & Key Atomics

| Sync Primitive | Protects |
| --- | --- |
| `g_settingsMutex` (`std::recursive_mutex`) | All `GetPrivateProfileStringW` / `WritePrivateProfileStringW` access to `settings.ini` (shared by UI thread & setup worker). |
| `g_routeMutex` | `g_routeProxy` (`"127.0.0.1:<port>"`). |
| `g_wireGuardConfigMutex` | `g_wireGuardSelection`, `g_wireGuardActiveConfig`. |
| `g_blockMutex` | Used-address file load/save (`wireguard-used-64.txt` / `wireguard-used-ip.txt`). |
| `g_byopMutex` | `g_byopCurrent`. |
| `g_appStateMutex` | `g_openCodePath`, `g_cliPath`, `g_appPath`. |
| `g_logMutex` | `g_logLines` (panel buffer) + `g_logEmitted`. |
| `g_logQueueMutex` + `g_logQueueCv` | Async `g_logQueue` between producers and `LogWriterLoop`. |
| `g_logRunMutex` / `g_logPhaseMutex` | `g_logRunId` / `g_logPhaseMs` phase timing map. |
| `g_wireProxyOutputMutex` | `g_wireProxyOutputTail` (last 50 lines). |
| Key `std::atomic` flags | `g_busy`, `g_closing`, `g_appRunning`, `g_cliMode`, `g_routeMode`, `g_selectedRoute`, `g_verbose`, `g_wireProxyRunning`, `g_warpManaged`, `g_byopStop`, `g_byopRunning`, `g_byopGeneration`, `g_pacStop`, `g_lastAddressChangeTick`, `g_logShutdown`. |

> **Lock rule:** Never hold a mutex across a network call, `Sleep`, subprocess
> execution, `SendMessageW`, or `MessageBoxW`. Copy strings out under a short
> `std::lock_guard`, then release.

### Custom Win32 Messages (`WM_APP_*`)

| Message | Payload | Ownership / Action |
| --- | --- | --- |
| `WM_APP_BUSY` (`WM_APP + 2`) | `wParam = 0\|1` | Updates `g_busy` and calls `UpdateUiState(hwnd)`. |
| `WM_APP_STATUS` (`WM_APP + 5`) | `lParam = new std::wstring*` | `WndProc` copies to `g_statusText`, **`delete`s pointer**, updates `g_status`, repaints panel. Sender deletes if `PostMessageW` fails. |
| `WM_APP_IP` (`WM_APP + 7`) | `lParam = new std::wstring*` | `WndProc` copies to `g_ipText`, **`delete`s pointer**, repaints panel. |
| `WM_APP_LOG` (`WM_APP + 8`) | none | Calls `OnLogAppended()` to update scroll & repaint log view. |
| `WM_APP_REFRESH` (`WM_APP + 9`) | none | Calls `UpdateRouteButtonText()`. |

---

## 7. Configuration, CLI Flags, Env Vars & Portable Layout

### `settings.ini` Schema

| Section | Key | Default | Notes |
| --- | --- | --- | --- |
| `[general]` | `app` | `desktop` | `desktop` or `cli`. Saved on toggle and after successful launch. Reconciled at startup (`ReconcileSavedAppMode`). |
| `[general]` | `route` | `wireguard-ipv6` | `wireguard-ipv4`, `wireguard-ipv6`, `cloudflare-ipv4`, `cloudflare-ipv6`, `byop` (also accepts aliases `wireguard`/`wg`, `cloudflare`/`warp`). |
| `[general]` | `verbose` | `true` | `false`/`0`/`off`/`no` disables `EmitVerbose` lines and drops default file log level from `TRACE` to `DEBUG`. |
| `[general]` | `log_level` | *(unset)* | `trace\|debug\|info\|warn\|warning\|error\|fatal\|off\|none`. |
| `[general]` | `panel_log_level` | `info` | Minimum level rendered in the UI panel. |
| `[general]` | `log_format` | `structured` | `structured` (ISO 8601 + metadata) or `legacy`. |
| `[general]` | `leak_check` | *(unset)* | Set `true` to compare direct vs proxied IP in `VerifyProxyEgress`. |
| `[general]` | `no_proxy` | *(empty)* | Extra comma-separated hosts appended to `NO_PROXY` / `no_proxy`. |
| `[general]` | `exePath` | *(auto)* | Explicit path to `OpenCode.exe`. |
| `[general]` | `cliPath` | *(auto)* | Detected/saved path to OpenCode CLI. |
| `[wireguard]` | `select` | `random` | `random` or a filename in `wireguard\` (e.g. `config2.conf`). |
| `[wireguard]` | `config` | *(empty)* | Legacy explicit path to a single `.conf` file. |
| `[wireguard]` | `randomize` | *(empty)* | Legacy global routed CIDR block; `PASTE_*` values are treated as placeholders and ignored. |
| `[wireguard.blocks]` | `<filename.conf>` | *(auto)* | Per-config saved routed CIDR block (e.g. `config1.conf=2001:db8::/32`). |
| `[byop]` | `proxy` | *(empty)* | Explicit upstream URL (`http://`, `https://`, `socks4://`, `socks5://`, optional `user:pass@`). Skips proxy list when set. |
| `[byop]` | `list` | *(built-in)* | URL to newline-delimited proxy list; defaults to `kDefaultByopList`. |

### Command-Line Flags (`ParseLoggingArgs`)

- `--log-level=<level>` or `--log-level <level>`
- `--panel-log-level=<level>` or `--panel-log-level <level>`
- `--log-format=structured|legacy` or `--log-format <fmt>`
- `--self-test` — runs `RunLoggingSelfTest()` and exits with `0`/`1`.

### Environment Variables Read by the Launcher

| Variable | Effect |
| --- | --- |
| `OPENCODE_WIREGUARD_CONFIG` | Overrides WireGuard `.conf` path for the run. |
| `LAUNCHER_LOG_LEVEL` | File log level override (below CLI flag, above `settings.ini`). |
| `LAUNCHER_LOG_DIR` | Redirects log folder (used by `--self-test`). |
| `LAUNCHER_LOG_ROTATE_BYTES` | Overrides 10 MB rotation threshold (minimum 1024 bytes; used by `--self-test`). |
| `XDG_STATE_HOME` | Overrides `%USERPROFILE%\.local\state` when locating `opencode\service.json`. |

### Portable Runtime Folder Structure

```text
<LauncherDir>\
├── OpenCodeLauncher.exe
├── settings.ini
├── wireguard-used-64.txt        # UTC-day used IPv6 /64 keys
├── wireguard-used-ip.txt        # UTC-day used IPv4 addresses
├── wireguard\
│   ├── README.txt               # Created on first run
│   ├── config1.conf             # User/imported WireGuard configs
│   └── ...
├── runtime\                     # Ephemeral; cleaned on close
│   ├── wireproxy.exe            # Extracted from IDR_WIREPROXY while running
│   └── wireproxy.conf           # Generated normalized config + [http] bind
└── log\
    ├── latest.log               # Active session log
    ├── YYYY-MM-DD_HH-MM-SS.log  # Previous session archive
    └── launcher-*.log           # Size-rotated archives (max 5 kept)
```

---

## 8. Logging System & `--self-test`

See `docs/logging.md` for full schemas and sample outputs. Key rules for code
changes:

- **Two logging APIs:**
  - User-facing activity lines: `EmitLog(L"...")` and `EmitVerbose(L"...")`.
    These preserve legacy marker formatting (`>`, `+`, `!`, `x`, `|`, `[`, `-`)
    in the UI panel and derive their severity via `LevelForMarker()`.
  - Developer diagnostics: `LOG_TRACE`, `LOG_DEBUG`, `LOG_INFO`, `LOG_WARN`,
    `LOG_ERROR`, `LOG_FATAL` (structured file log; hidden from default `INFO`
    panel when below `INFO`).
- **Scope macros:** Use `LOG_MODULE(L"name")` and `LOG_OP(L"OpName")` to tag
  `[module.func]` and `[op=op-N]` with elapsed ms in structured logs.
- **Secret redaction (`RedactSecrets`):** Runs automatically on every line
  before queuing. Redacts `scheme://user:pass@host` → `scheme://***@host` and
  values for `PrivateKey`, `PresharedKey`, `password`/`Password`/`passwd`,
  `token`/`Token`, `secret`/`Secret`, `Proxy-Authorization`. Deliberately
  preserves `PublicKey`.
- **Non-blocking async writer:** Producers push to `g_logQueue` (cap `8192`;
  overflows drop and increment `g_logDropped`) and return immediately.
  `LogWriterLoop` drains batches, writes/flushes once per batch, rotates at
  10 MB (keeping 5 `launcher-*.log` archives), and falls back to panel-only with
  30-second retries if disk is unwritable.
- **`--self-test` (23 checks):** Tests `RedactSecrets` (4), `ParseLogLevelText`
  (6), marker mapping & legacy parsing (8), ISO 8601 timestamp shape (1),
  file open + rotation + 5-archive prune (3), and unwritable-file fallback (1).
  Add new self-test assertions here whenever changing logging or redaction.

---

## 9. UI & Resource Architecture

- **Main window (`OpenCodeLauncherWindow`):** Dark-themed (`RGB(15, 15, 15)`
  background, `RGB(42, 42, 42)` border), double-buffered (`AcquireBackBuffer`),
  PerMonitorV2 DPI scaled (`Scale()`, `WM_DPICHANGED`, min size `820×320`
  logical px).
- **Custom-painted activity console:** Drawn directly onto the panel in
  `PaintLogView` (no `EDIT` control). Keeps up to `4000` lines in `g_logLines`
  with auto-follow-bottom, mouse wheel, and custom scrollbar hover/drag.
- **Toolbar controls** (`LayoutChildren` / `UpdateUiState`):
  - `ID_START` (`1002`), `ID_CHANGE_IP` (`1003`), `ID_STOP` (`1004`),
    `ID_ROUTE` (`1005`), `ID_CONFIG` (`1006`), `ID_APP_MODE` (`1007`), plus
    right-aligned `STATIC` status label `g_status`.
  - All buttons use `BS_OWNERDRAW` + `ButtonSubclassProc` + `PaintLauncherButton`.
  - **Enable rules:** While `g_appRunning`: Start, Route, and App Mode are
    disabled; Change IP and Stop are enabled; **Config stays enabled** when the
    active route is WireGuard (enabling live config switching).
- **Custom popup menus:** `RouteMenuProc` and `ConfigMenuProc` paint dark
  borderless popups instead of native `TrackPopupMenu`. Always call
  `CloseRouteMenu()` / `CloseConfigMenu()` on resize, DPI change, close, or
  destroy.
- **Import provider config dialog (`IDD_IMPORT_CONFIG`, `ImportConfigDlgProc`):**
  - Defined in `src\resources.rc` using IDs from `src\resource_ids.h`.
  - Supports `UnioHost`, `Route64`, and `Custom` providers.
  - All providers generate uniform numbered names (`config1.conf`,
    `config2.conf`, ...); provider choice affects hint text and block detection.
  - If a valid routed block is detected/supplied and not already advertised at
    runtime, prepends `# opencode-block = <cidr>` to the saved file and calls
    `PersistWireGuardBlock`.

---

## 10. Non-Negotiable Invariants

Do **not** break any of these:

1. **App mode persistence:** A successful launch writes `[general] app=desktop|cli`.
   Desktop is the default. `ReconcileSavedAppMode()` flips a stale `app=cli`
   back to Desktop if Desktop is already running or the CLI is not installed.
2. **Single launcher instance per desktop session:** Enforced via
   `Local\OpenCodeLauncher.SingleInstance`; a second launch restores and focuses
   the existing window and exits cleanly.
3. **Change IP never restarts OpenCode:** Only the local tunnel/relay behind the
   fixed `g_routeProxy` port is rebuilt. Automatic 10-minute rotation uses the
   same `RequestChangeIp` → `ChangeIpNow` path.
4. **BYOP never hangs and never falls back to direct:** Keep `SetSocketIoTimeout`
   on every connect/handshake, the 15 s client header timeout in
   `HandleByopClient`, the 30 s probe deadline in `PickByopUpstream`, and
   `FetchPublicIpAuto(..., /*allowDirect=*/false)` with one alternate upstream
   retry in `SetupByop` and `ChangeByopUpstream`.
5. **Never retro-proxy a running Desktop:** Keep the pre-network and pre-launch
   `FindRunningDesktopApp` guards. Keep the local PAC server so Chromium keeps
   loopback `DIRECT` despite Desktop's `--proxy-bypass-list=<-loopback>`.
6. **Clean process & file teardown:** Both `wireproxy` and OpenCode run inside
   `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` Job Objects. `WM_DESTROY` must stop the
   app, stop `wireproxy`/BYOP/PAC, delete `runtime\wireproxy.conf` and extracted
   `runtime\wireproxy.exe`, and disconnect WARP only when `g_warpManaged` is
   true. The app stop path also walks and terminates the full OpenCode process
   tree and stops the `service.json` background service, because a detached
   service can escape the job object. It must log the whole tree with each
   child's command line, verify every termination, and report survivors.
7. **Secrets stay redacted in logs:** `PrivateKey`, `PresharedKey`, passwords,
   tokens, `Proxy-Authorization`, and `user:pass@` URLs must never reach the
   panel or disk unredacted. Keep all `--self-test` checks passing.
8. **Neutral examples everywhere:** Use RFC 3849 (`2001:db8::/32`) for IPv6,
   RFC 5737 (`192.0.2.x`, `198.51.100.x`, `203.0.113.x`) or generic RFC 1918
   (`192.168.1.x`) for IPv4, `config1.conf` / `config2.conf` for filenames, and
   `C:\OpenCodeLauncher\` for sample paths. Never commit real provider IPs,
   local host/VM IPs, personal usernames, or keys in code, templates, or docs.
9. **No tracked binaries, keys, or copied wireproxy source:**
   `third_party\wireproxy` stays a git submodule pinned to upstream;
   `bin\wireproxy\wireproxy.exe` stays untracked and built locally by `build.bat`.
10. **Repository visibility:** The maintainer decides visibility. Both GitLab
    and GitHub are **public** as of the maintainer's explicit instruction; never
    change visibility without a new explicit instruction.
11. **Legal and attribution lines stay intact:** MIT in `LICENSE`, credit to
    **0xharmony** for the handed-over source, "not affiliated with OpenCode",
    "no OpenCode code here", and "only third-party repo is wireproxy" must remain
    in README, `THIRD_PARTY_NOTICES.md` and
    `docs/wiki/Credits-and-Disclaimer.md`.
12. **Rotation needs room:** routed prefixes must stay IPv6 **wider than `/64`**,
    with **`/56` or broader highly recommended** (`/48` or `/32` even better),
    and IPv4 **wider than `/32`**. Never suggest narrower blocks for rotation in
    code, templates, examples or docs.

---

## 11. Coding Conventions & Common Pitfalls

- **Unicode Win32 only:** Use `*W` APIs, `std::wstring`, `L"..."` literals, and
  `WideToUtf8` / `BytesToWide` at socket/file boundaries.
- **UTF-8 source encoding:** `OpenCodeLauncher.vcxproj` compiles with `/utf-8`.
  Preserve UTF-8 encoding when editing any `src\*.inc` fragment (they contain the
  `·` separator in IP display strings).
- **Forward declarations in single-TU fragments:** `SaveSettings()` is
  forward-declared right above `RunPipeline()`, `RestoreDesktopCliVersion()` and
  `StopPacServer()` above `StopDesktopApp()`, and dark-theme button helpers
  above `ImportConfigDlgProc()`. Keep forward declarations intact if reordering
  functions.
- **No compiler warnings at `/W4`:** Cast narrowing conversions explicitly, mark
  intentionally unused parameters `(void)param;`, and avoid signed/unsigned
  mismatch warnings.
- **Updating `src\resources.rc` or `wireproxy`:** `build.bat` deletes
  `obj\x64\Release\resources.res` automatically; if invoking `MSBuild` directly,
  delete `resources.res` or run `/t:Rebuild` so the new binary/dialog/version
  actually embeds.
- **Resource leaks on early exit:** Any new handle (`HANDLE`, `SOCKET`,
  `HINTERNET`, GDI `HFONT`/`HBRUSH`/`HICON`) must be released on all error and
  shutdown paths (check `wWinMain` early exits and `WM_DESTROY`).

---

## 12. Documentation & Release Workflows

### Updating the documentation

Edit the Markdown files in `docs\wiki\` in the same merge request as the code
change. The GitLab wiki is only a pointer and must not be edited separately.
Keep `README.md`'s link table in sync when pages are added or renamed.

### Remotes (push to both)

`origin` fetches from GitLab and has two push URLs: GitLab and GitHub. Always
use `git push origin <ref>` so both repositories stay in sync. The separate
`github` remote exists only for one-off maintenance (for example deleting an old
tag). Both repositories are **public** per the maintainer's explicit
instruction; do not change visibility without a new explicit instruction.

### Release Checklist

1. Bump the version in **both** places:
   - `src\resources.rc`: `FILEVERSION`, `PRODUCTVERSION`, `FileVersion`,
     `ProductVersion` (all 4 fields).
   - `src\OpenCodeLauncher.manifest`: `assemblyIdentity version="..."`.
2. Build cleanly from a fresh `wireproxy` if the submodule changed:
   ```bat
   git submodule update --init --recursive
   build.bat /nopause
   ```
3. Run `bin\x64\Release\OpenCodeLauncher.exe --self-test` and verify all 23
   checks pass (exit code 0).
4. Compute SHA-256 of `bin\x64\Release\OpenCodeLauncher.exe` for release notes.
5. Commit, tag (`vX.Y.Z`), and push `main` + tag with `git push origin ...` so
   GitLab and GitHub both receive them.
6. Create the GitLab release for the tag, upload `OpenCodeLauncher.exe` to the
   package registry (generic package `opencode-launcher/<version>`), and add it
   as a release asset link. GitLab generates source archives for the tag; they
   record `third_party/wireproxy` as a gitlink only, but `build.bat` now fetches
   wireproxy v1.1.3 automatically when there is no `.git` directory. State that
   in the release notes.

### Pre-Commit Verification Checklist

- [ ] `build.bat /nopause` succeeds (`Release|x64`, 0 warnings).
- [ ] `bin\x64\Release\OpenCodeLauncher.exe --self-test` passes all 23 checks.
- [ ] `git status` shows no untracked/staged secrets, `.ini`, `.log`, `wireguard\`,
      `tools\`, or `bin\wireproxy\wireproxy.exe`.
- [ ] No real IPs, credentials, private keys, or personal paths in diffs.
- [ ] `src\resources.rc` and `src\OpenCodeLauncher.manifest` versions match (if
      bumped).
- [ ] `docs/wiki/` updated if user-facing behavior or settings changed.
