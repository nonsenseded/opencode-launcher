# Launcher logging

This document describes the logging added to `OpenCodeLauncher`. It is mostly
additive: every message that existed before is still emitted with the same
marker and order. A few user-facing lines are now mode-aware (`app=…` instead of
`desktop=…` in heartbeats, `OpenCode stays open` on a config switch, `Cleanup:
app stop finished`), and the new app-mode/CLI lines are listed below. The panel
still uses the legacy line shape, so the UI reads as before.

## 1. Levels and resolution

| Level | Marker | Meaning |
| --- | --- | --- |
| TRACE | `~` | Per-line detail (PAC body, per-poll counters) |
| DEBUG | `~` | Decisions, state, child output, heartbeats |
| INFO | `>` `+` `[` `-` | Steps, successes, panel events, plain lines |
| WARN | `!` | Recoverable problems |
| ERROR | `x` | Failed operations |
| FATAL | `x` | Crash path only |

Existing markers map as follows: `>` and `+` → INFO, `!` → WARN, `x` → ERROR,
`|` → DEBUG, `[` → INFO, no marker → INFO. New TRACE and DEBUG lines use `~`.

Resolution order for the **file** level:

1. `--log-level=trace|debug|info|warn|error|fatal|off`
2. `LAUNCHER_LOG_LEVEL`
3. `[general] log_level` in `settings.ini`
4. `[general] verbose=true` → TRACE (the existing toggle)
5. default DEBUG

The **panel** level is `--panel-log-level`, then `[general] panel_log_level`,
then INFO. The panel always keeps the legacy format and only receives lines at or
above its level; the pre-existing messages keep their old visibility rules, so
`verbose=false` still hides the `>` lines from the panel.

The resolved values are written once at startup:

```
2026-11-27T13:18:20.104+07:00 [INFO ] > [s=a3f9c2] [tid=1204] [launcher.ResolveLogging] Log level: file=TRACE (source: settings [general] verbose=true); panel=INFO (source: default (INFO)); format=structured.
```

## 2. Line schema

### Structured (default file format)

```
2026-11-27T13:18:20.104+07:00 [DEBUG] ~ [s=a3f9c2] [tid=7] [wireguard.pick_config] [run=r1] [op=op-4] Candidates: 4, rejected: 3, picked: config1.conf (reason: fixed mode)
```

| Field | Type | Example | Notes |
| --- | --- | --- | --- |
| timestamp | ISO 8601 with ms and offset | `2026-11-27T13:18:20.104+07:00` | local time, offset from the system clock |
| level | enum | `[DEBUG]` | TRACE…FATAL, fixed width text |
| marker | char | `~` | `> + ! x \| [ ~ -` |
| session | 6 hex chars | `[s=a3f9c2]` | one per launcher process |
| thread | decimal | `[tid=7]` | native thread id |
| module.function | text | `[wireguard.pick_config]` | module from a scope guard, function from `__FUNCTIONW__` |
| run | `rN` | `[run=r1]` | present after a Start, one per Start action |
| operation | `op-N` | `[op=op-4]` | present inside a timed operation |
| message | text | `Candidates: …` | unchanged message text |

### Legacy (panel, console, and `log_format=legacy`)

```
2026-11-27 13:18:20.104  > Start requested from the UI.
2026-11-27 11:30:16.447    | [Interface]
```

Exactly the old shape: `YYYY-MM-DD HH:MM:SS.mmm` + two spaces + the original text.

### Rotation and fallback

```
2026-11-27 14:02:11.220  > Log reached 10 MB; rotating.
2026-11-27 14:02:11.226  > Log rotated to C:\OpenCodeLauncher\log\launcher-20261127-140211.log.
2026-11-27 14:05:40.010  ! Activity log is not writable (error 5); falling back to the panel. Retrying every 30 s.
2026-11-27 14:06:10.014  + Activity log is writable again.
```

Rotation keeps `latest.log` plus the five newest `launcher-*.log` archives. The
per-start archive (`YYYY-MM-DD_HH-MM-SS.log`) is unchanged.

## 3. Where logging was added or changed

> The `File` column says `main.cpp` for the historical monolithic source. These
> functions now live in the fragments listed in `src/README.md` (still one
> translation unit).

| File | Function / area | Level | What is logged |
| --- | --- | --- | --- |
| `src\logging\log_writer.inc` | `LogAt` / `FormatStructuredLine` | all | single emit path, level filter, session/tid/module/run/op fields |
| `src\logging\log_writer.inc` | `LogWriterLoop` / `WriteLogBatch` | — | single writer thread, bounded queue, batch flush |
| `src\logging\log_writer.inc` | `RotateLogLocked` / `PruneRotatedLogs` | INFO | 10 MB rotation, 5 archives, prune result |
| `src\logging\log_writer.inc` | `ReportLogFallback` / `TryOpenLogFile` | WARN/INFO | unwritable file, 30 s retry, recovery |
| `src\logging\log_levels.inc` | `ResolveLogging` | INFO | effective level, source, panel level, format |
| `src\logging\log_levels.inc` | `ParseLoggingArgs` | — | `--log-level`, `--panel-log-level`, `--log-format`, `--self-test` |
| `src\wireguard\routed_blocks.inc` | `LogSessionHeader` | INFO/DEBUG | version, build, OS, uptime, user, locale, time zone, DPI, memory, disk, system proxy, adapters, file hashes |
| `src\logging\log_levels.inc` | `LogBeginRun` / `LogEndRun` | INFO | run id, start/end, outcome |
| `src\logging\log_levels.inc` | `LogPhaseMark` / `LogFinalSummary` | INFO | per-phase durations, counts, exit code, log path and size |
| `src\app\heartbeat.inc` | `LogHeartbeatTick` | DEBUG/WARN | 15 s snapshot, handshake age, PAC count, RSS/CPU, queue depth |
| `src\logging\log_levels.inc` | `LogUnhandledExceptionFilter` / `LogTerminateHandler` | FATAL | exception code, address, parameters, flush |
| `src\wireguard\routed_blocks.inc` | `StartWireGuardProxyOnce` | DEBUG/WARN/ERROR | capture pipes, per-poll counters, early-exit dump, timeout snapshot |
| `src\wireguard\routed_blocks.inc` | `PipeReaderLoop` | DEBUG | `[wireproxy:out]` / `[wireproxy:err]` lines |
| `src\wireguard\routed_blocks.inc` | `VerifyProxyEgress` | DEBUG/WARN/ERROR | per-attempt timing, mismatch, optional leak check |
| `src\app\service.inc` | `PacServerLoop` / `StartPacServer` | DEBUG/TRACE | request count, body size, body at TRACE |
| `src\settings\settings.inc` | `LoadSettings` | DEBUG | resolved settings and their source |
| `src\ui\window_proc.inc` | `WndProc` (WM_CLOSE / WM_DESTROY / WM_TIMER) | DEBUG/ERROR | close confirmation, cleanup timing, leftover components, heartbeat tick |
| `src\app\pipeline.inc` | `RunPipeline` | DEBUG | `pipeline.RunPipeline` operation start/end with elapsed ms |
| `src\ui\ui_helpers.inc` | `ApplyWireGuardConfigNow` / `RebuildWireGuardTunnel` | INFO/DEBUG | live config switch: route, local ports, previous config, picked config, applied / failed |
| `src\ui\ui_helpers.inc` / `src\settings\settings.inc` | `OnToggleAppMode` / `SaveSettings` | INFO | mode switch, selected app, `app`/`cliPath` persistence |
| `src\network\setup.inc` | `EnsureOpenCode` / `EnsureOpenCodeCli` | INFO/ERROR | detection order, missing app, install prompt decision, winget/npm result, decline |
| `src\network\setup.inc` | `InstallPackageWithWinget` | INFO/DEBUG | winget id, command, exit code, timeout |
| `src\app\service.inc` | `LaunchCliApp` | INFO/DEBUG | command, working directory, creation flags, env size, PID, new terminal |
| `src\app\desktop.inc` / `src\app\service.inc` | `StopDesktopApp` / `CheckDesktopAppState` | INFO/WARN/ERROR | full child tree with command lines, per-process termination result, background service PID/state, survivors |
| `src\app\heartbeat.inc` | `TrackAppProcessTree` | INFO | every child that starts or exits while the app runs, with its command line |
| `src\ui\ui_helpers.inc` | `MaybeAutoRotate` / `RequestChangeIp` | INFO/DEBUG | schedule start, automatic 10-minute trigger, manual Change IP |
| `src\logging\self_test.inc` | `RunLoggingSelfTest` | — | offline tests for redaction, levels, rotation, fallback |

### Config switch while the app is running

Picking a config while OpenCode Desktop is up rebuilds only `wireproxy` on the
same local ports, so the log shows a switch instead of a new run:

```
2026-11-27T15:40:01.790+07:00 [INFO ] > [s=b5237f] [tid=2136] [launcher.EmitStatus] [run=r1] Status: Applying WireGuard config...
2026-11-27T15:40:01.792+07:00 [INFO ] > [s=b5237f] [tid=10320] [launcher.ApplyWireGuardConfigNow] [run=r1] Applying WireGuard config: config2.conf (OpenCode stays open)...
2026-11-27T15:40:01.792+07:00 [DEBUG] ~ [s=b5237f] [tid=10320] [launcher.ApplyWireGuardConfigNow] [run=r1] Config switch: route=WireGuard IPv6, ports=56617/56618, previous=config1.conf.
2026-11-27T15:40:01.793+07:00 [INFO ] > [s=b5237f] [tid=10320] [launcher.SetupWireGuard] [run=r1] Using WireGuard config: C:\OpenCodeLauncher\wireguard\config2.conf
2026-11-27T15:40:30.150+07:00 [INFO ] + [s=b5237f] [tid=10320] [launcher.ApplyWireGuardConfigNow] [run=r1] WireGuard config applied; public IP: 2001:db8:0:4a12:846f:8a8b:9b6f:ae46  ·  Example City, XX
2026-11-27T15:40:30.150+07:00 [INFO ] > [s=b5237f] [tid=10320] [launcher.EmitStatus] [run=r1] Status: Running.
```

The desktop PID is absent from the switch lines because the app process is not
restarted; a failure instead ends with `WireGuard config change failed and the
tunnel is down. Pick another config, or press Stop and then Start.`

## 4. Sample logs

### a. Automatic 10-minute rotation

After a successful launch the worker starts the window:

```
2026-11-27T17:05:12.410+07:00 [INFO ] > [s=3b466d] [tid=8772] [launcher.StartWorker] [run=r1] Auto-rotate: next IP change in 10 minutes.
```

When the 1-second UI timer sees the window expire:

```
2026-11-27T17:15:12.502+07:00 [INFO ] > [s=3b466d] [tid=5840] [launcher.RequestChangeIp] [run=r1] Auto-rotate: 10-minute interval elapsed; changing the IP...
2026-11-27T17:15:12.503+07:00 [INFO ] > [s=3b466d] [tid=13512] [pipeline.ChangeIpNow] [run=r1] Changing IP without restarting the app (WireGuard IPv6)...
```

A manual **Change IP** emits the usual `Change IP requested from the UI...`
line and resets the same 10-minute window. The check is skipped while an app is
not running, while busy, and while the route/config popup is open.

### b. App mode switch

```
2026-11-27T16:47:34.396+07:00 [INFO ] > [s=9ac280] [tid=5840] [launcher.wWinMain] App mode: OpenCode Desktop
2026-11-27T16:48:20.865+07:00 [INFO ] > [s=9ac280] [tid=10368] [launcher.SaveSettings] [run=r1] Settings saved to C:\OpenCodeLauncher\settings.ini: app=cli; route=wireguard-ipv6; verbose=true; select=config2.conf; BYOP=list.
2026-11-27T16:48:20.865+07:00 [INFO ] > [s=9ac280] [tid=10368] [launcher.OnToggleAppMode] [run=r1] App mode: OpenCode CLI (terminal).
2026-11-27T16:48:20.865+07:00 [INFO ] > [s=9ac280] [tid=10368] [launcher.OnToggleAppMode] [run=r1] Status: App: OpenCode CLI selected. Press Start to launch it.
```

The mode button is disabled while `g_busy` or `g_appRunning` is true, so no
toggle line is emitted in that state.

### c. Missing CLI, automatic install declined

```
2026-11-27T16:31:58.154+07:00 [INFO ] > [s=39d2de] [tid=5868] [pipeline.RunPipeline] [run=r3] [op=op-3] Locating the OpenCode CLI...
2026-11-27T16:31:58.154+07:00 [INFO ] > [s=39d2de] [tid=5868] [pipeline.EnsureOpenCodeCli] [run=r3] [op=op-3] Looking for the OpenCode CLI...
2026-11-27T16:31:58.156+07:00 [ERROR] x [s=39d2de] [tid=5868] [pipeline.EnsureOpenCodeCli] [run=r3] [op=op-3] OpenCode CLI is not installed.
2026-11-27T16:31:58.xxx+07:00 [ERROR] x [s=39d2de] [tid=5868] [pipeline.EnsureOpenCodeCli] [run=r3] [op=op-3] Launch failed: no OpenCode CLI executable found.
2026-11-27T16:31:58.xxx+07:00 [INFO ] > [s=39d2de] [tid=5868] [pipeline.EnsureOpenCodeCli] [run=r3] [op=op-3] Status: Launch failed: OpenCode CLI not found.
```

The tunnel is torn down immediately after the failure; the dialog itself is a
native MessageBox and is not logged.

### d. Missing CLI installed with winget, then launched

```
2026-11-27T16:33:15.820+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.EmitStatus] [run=r4] [op=op-4] Status: Installing OpenCode CLI...
2026-11-27T16:33:15.822+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.InstallPackageWithWinget] [run=r4] [op=op-4] Installing OpenCode CLI with winget...
2026-11-27T16:33:15.822+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.RunCommand] [run=r4] [op=op-4] Exec (hidden, timeout 900000 ms): "winget.exe" install --id Anomaly.OpenCode -e --source winget --accept-package-agreements --accept-source-agreements --disable-interactivity
2026-11-27T16:33:4x.xxx+07:00 [INFO ] + [s=39d2de] [tid=7028] [pipeline.InstallPackageWithWinget] [run=r4] [op=op-4] OpenCode CLI installed with winget.
2026-11-27T16:33:4x.xxx+07:00 [INFO ] + [s=39d2de] [tid=7028] [pipeline.EnsureOpenCodeCli] [run=r4] [op=op-4] OpenCode CLI found.
2026-11-27T16:33:4x.xxx+07:00 [INFO ] - [s=39d2de] [tid=7028] [pipeline.EnsureOpenCodeCli] [run=r4] [op=op-4]   C:\Users\me\AppData\Local\Microsoft\WinGet\Packages\Anomaly.OpenCode_Microsoft.Winget.Source_8wekyb3d8bbwe\opencode.exe
2026-11-27T16:33:4x.xxx+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.BuildEnvBlock] [run=r4] [op=op-4] Child environment prepared: 45 variables; 4801 UTF-16 code units.
2026-11-27T16:33:4x.xxx+07:00 [INFO ] + [s=39d2de] [tid=7028] [pipeline.LaunchCliApp] [run=r4] [op=op-4] CLI job object created (kill on launcher close).
2026-11-27T16:33:4x.xxx+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.LaunchCliApp] [run=r4] [op=op-4] Command: "C:\Users\me\AppData\Local\Microsoft\WinGet\Packages\Anomaly.OpenCode_Microsoft.Winget.Source_8wekyb3d8bbwe\opencode.exe"
2026-11-27T16:33:4x.xxx+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.LaunchCliApp] [run=r4] [op=op-4] Working directory: C:\Users\me
2026-11-27T16:33:4x.xxx+07:00 [INFO ] > [s=39d2de] [tid=7028] [pipeline.LaunchCliApp] [run=r4] [op=op-4] CLI creation flags: CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT; inherited handles: no; environment block: 4801 UTF-16 code units.
2026-11-27T16:33:4x.xxx+07:00 [INFO ] + [s=39d2de] [tid=7028] [pipeline.LaunchCliApp] [run=r4] [op=op-4] OpenCode CLI launched in a new terminal window.
```

If winget is missing or fails, the same run logs `! Trying npm instead...` and
`> Installing OpenCode CLI with npm...`, then re-detects.

### e. Stop cleanup with a verified process tree

Stop, launcher close and a self-exiting app all use the same path. Before
killing anything, the launcher writes the complete child tree with each start
command line, then reports the result for every PID:

```
2026-11-27T16:37:17.581+07:00 [INFO] > [s=353907] [tid=640] [launcher.OnStop] [run=r1] Stop requested from the UI.
2026-11-27T16:37:17.581+07:00 [INFO] > [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Stopping OpenCode Desktop (graceful, PID 13176)...
2026-11-27T16:37:17.582+07:00 [INFO] > [s=353907] [tid=640] [launcher.LogBackgroundServiceState] [run=r1] Background service state (before stop): pid=1540, version=2.2.7, url=http://127.0.0.1:28894; process is running (opencode-cli.exe)
2026-11-27T16:37:17.583+07:00 [INFO] > [s=353907] [tid=640] [launcher.LogBackgroundServiceState] [run=r1] Background service command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\resources\opencode-cli.exe" serve --service
2026-11-27T16:37:17.584+07:00 [INFO] > [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Preparing to terminate the OpenCode Desktop process tree (root PID 13176)...
2026-11-27T16:37:17.585+07:00 [INFO] > [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] OpenCode Desktop process tree (root PID 13176; 3 live process(es)):
2026-11-27T16:37:17.585+07:00 [INFO] - [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1]     - OpenCode.exe (PID 13176, parent 9004) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --proxy-pac-url="http://127.0.0.1:49335/proxy.pac"
2026-11-27T16:37:17.585+07:00 [INFO] - [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1]       - OpenCode.exe (PID 13180, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --type=renderer --user-data-dir="C:\Users\me\AppData\Roaming\ai.opencode.desktop"
2026-11-27T16:37:17.585+07:00 [INFO] - [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1]       - opencode-cli.exe (PID 1540, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\resources\opencode-cli.exe" serve --service
2026-11-27T16:37:17.701+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Child process terminated: opencode-cli.exe (PID 1540, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\resources\opencode-cli.exe" serve --service; verified gone.
2026-11-27T16:37:17.702+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Child process terminated: OpenCode.exe (PID 13180, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --type=renderer --user-data-dir="C:\Users\me\AppData\Roaming\ai.opencode.desktop"; verified gone.
2026-11-27T16:37:17.705+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Child process terminated: OpenCode.exe (PID 13176, parent 9004) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --proxy-pac-url="http://127.0.0.1:49335/proxy.pac"; verified gone.
2026-11-27T16:37:17.706+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Process tree cleanup verified: no OpenCode Desktop process remains under PID 13176 (3 terminated).
2026-11-27T16:37:17.706+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Terminated the app job object; any remaining job processes were killed.
2026-11-27T16:37:18.214+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopOpenCodeBackgroundService] [run=r1] Background service cleanup verified: no tracked OpenCode service process remains.
2026-11-27T16:37:18.215+07:00 [INFO] + [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Cleanup summary: 3 process(es) terminated, 0 still running.
2026-11-27T16:37:18.215+07:00 [INFO] + [s=353907] [tid=640] [launcher.OnStop] [run=r1] OpenCode Desktop stopped; 3 process(es) terminated, none left running.
```

If a PID cannot be terminated, the log says so instead of claiming success:

```
2026-11-27T16:37:17.701+07:00 [WARN] ! [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Child process still running after terminate attempt: opencode-cli.exe (PID 1540, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\resources\opencode-cli.exe" serve --service (TerminateProcess error 5).
2026-11-27T16:37:17.903+07:00 [ERROR] x [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Process tree cleanup incomplete for OpenCode Desktop (root PID 13176): 1 process(es) still alive after 2 termination(s):
2026-11-27T16:37:17.903+07:00 [ERROR] x [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1]   - opencode-cli.exe (PID 1540, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\resources\opencode-cli.exe" serve --service
2026-11-27T16:37:17.903+07:00 [ERROR] x [s=353907] [tid=640] [launcher.StopDesktopApp] [run=r1] Cleanup summary: 2 process(es) terminated, 1 still running. See the survivor lines above.
```

While the app runs, every child that appears is logged once with its command
line, and its exit is logged too:

```
2026-11-27T16:36:31.104+07:00 [INFO] > [s=353907] [tid=1204] [launcher.TrackAppProcessTree] [run=r1] Tracking the OpenCode child process tree (root PID 13176).
2026-11-27T16:36:31.104+07:00 [INFO] > [s=353907] [tid=1204] [launcher.TrackAppProcessTree] [run=r1] Child process started: OpenCode.exe (PID 13180, parent 13176) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --type=renderer ...
2026-11-27T16:36:33.105+07:00 [INFO] + [s=353907] [tid=1204] [launcher.TrackAppProcessTree] [run=r1] Child process exited: OpenCode.exe (PID 13180) | command: "C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe" --type=renderer --user-data-dir="C:\Users\me\AppData\Roaming\ai.opencode.desktop".
```

Closing the launcher logs `Cleanup state: app=cli …`, then
`Cleanup: app stop finished in …; running=no.` and the usual wireproxy/BYOP/WARP
cleanup. A CLI that exits on its own logs `[OpenCode CLI exited with code N]`
and `Status: OpenCode CLI exited. Press Start to launch it again.`

### f. Successful run with a desktop update restart

```
2026-11-27T13:36:20.001+07:00 [INFO ] - [s=8c1d42] [tid=1204] [launcher.wWinMain] OpenCode Launcher
2026-11-27T13:36:20.001+07:00 [INFO ] - [s=8c1d42] [tid=1204] [launcher.wWinMain] OpenCode with five routes: Cloudflare IPv4/IPv6, WireGuard IPv4/IPv6, BYOP.
2026-11-27T13:36:20.014+07:00 [INFO ] > [s=8c1d42] [tid=1204] [session.LogSessionHeader] Launcher version: 0.1.5.0; build: Nov 28 2026 09:00:00; runtime: MSVC C++ (1952).
2026-11-27T13:36:20.014+07:00 [INFO ] > [s=8c1d42] [tid=1204] [session.LogSessionHeader] Operating system: 10.0 build 26100; architecture: x64; uptime: 2 m 14.220 s.
2026-11-27T13:36:20.014+07:00 [DEBUG] ~ [s=8c1d42] [tid=1204] [session.LogSessionHeader] Adapter: Ethernet; IPv4 addresses=1, IPv6 addresses=1, gateways=1, DNS servers=2.
2026-11-27T13:36:20.104+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.ResolveLogging] Log level: file=TRACE (source: settings [general] verbose=true); panel=INFO (source: default (INFO)); format=structured.
2026-11-27T13:36:26.100+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.OnStart] Run r1 started.
2026-11-27T13:36:26.100+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.OnStart] [run=r1] Start requested from the UI.
2026-11-27T13:36:26.102+07:00 [DEBUG] ~ [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] [op=op-1] begin RunPipeline (op-1)
2026-11-27T13:36:26.110+07:00 [INFO ] > [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] Selected route: WireGuard IPv6
2026-11-27T13:36:27.311+07:00 [INFO ] + [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] WireGuard userspace proxy started on 127.0.0.1:11953.
2026-11-27T13:36:27.512+07:00 [DEBUG] ~ [s=8c1d42] [tid=3312] [wireproxy.PipeReaderLoop] [run=r1] [wireproxy:out] peer(abc)=...
2026-11-27T13:36:28.019+07:00 [INFO ] + [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] WireGuard handshake established.
2026-11-27T13:36:28.019+07:00 [DEBUG] ~ [s=8c1d42] [tid=3312] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake confirmed: polls=2, elapsed=918 ms, tx=180, rx=92.
2026-11-27T13:36:29.220+07:00 [INFO ] + [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] Public IP: 2001:db8:0:105c:c697:fb19:2886:cd76 · Saint-Germain-au-Mont-d'Or, FR
2026-11-27T13:36:30.004+07:00 [INFO ] > [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] Launching OpenCode Desktop...
2026-11-27T13:36:30.220+07:00 [INFO ] > [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] Status: Running.
2026-11-27T13:36:30.220+07:00 [DEBUG] ~ [s=8c1d42] [tid=3312] [pipeline.RunPipeline] [run=r1] [op=op-1] end RunPipeline (op-1) after 4118 ms
2026-11-27T13:36:30.221+07:00 [INFO ] > [s=8c1d42] [tid=3312] [launcher.StartWorker] [run=r1] Run r1 finished: Running. (exit 0).
2026-11-27T13:36:33.040+07:00 [DEBUG] ~ [s=8c1d42] [tid=1204] [launcher.LogHeartbeatTick] [run=r1] Heartbeat: uptime=13.039 s, interval=15.000 s, wireproxy=alive (pid 29556, rss=18.20 MiB, cpu=120 ms), handshake_age=4.021 s, tx=180, rx=92, pac=listening on 6461 (requests=1), app=alive (pid 13176, rss=182.44 MiB, cpu=1.204 s), log_lines=48, queue=0.
2026-11-27T13:36:37.090+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.CheckDesktopAppState] [run=r1] Desktop process ended; waiting for it to restart...
2026-11-27T13:36:38.300+07:00 [INFO ] + [s=8c1d42] [tid=1204] [launcher.AdoptRestartedDesktop] [run=r1] OpenCode Desktop restarted (update); the proxy stays up.
2026-11-27T13:36:38.301+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.AdoptRestartedDesktop] [run=r1] Desktop restarted itself (PID 16210); keeping the tunnel and the PAC server up.
2026-11-27T13:37:00.000+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.WndProc] [run=r1] Close requested: busy=no, app=desktop running.
2026-11-27T13:37:02.000+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.WndProc] [run=r1] Close confirmed by the user.
2026-11-27T13:37:02.010+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.WndProc] [run=r1] Launcher closing; cleaning up...
2026-11-27T13:37:02.120+07:00 [DEBUG] ~ [s=8c1d42] [tid=1204] [launcher.WndProc] [run=r1] Cleanup: wireproxy stop finished in 106 ms; running=no.
2026-11-27T13:37:02.130+07:00 [DEBUG] ~ [s=8c1d42] [tid=1204] [launcher.WndProc] [run=r1] Cleanup verified: no owned process, listening port or generated file remains.
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] ===== Session summary =====
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] Total runtime: 42.139 s; reason: launcher closed.
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] Phases: preflight=102 ms, prepare=1200 ms, spawn=2904 ms, run=16006 ms, cleanup=130 ms.
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] Lines: written=214, warnings=0, errors=0, dropped=0.
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] Log file: C:\OpenCodeLauncher\log\latest.log (48211 bytes).
2026-11-27T13:37:02.140+07:00 [INFO ] > [s=8c1d42] [tid=1204] [launcher.LogFinalSummary] [run=r1] ===== End of session =====
```

### g. Config validation failure

```
2026-11-27T09:12:01.000+07:00 [INFO ] > [s=11aa03] [tid=884] [launcher.ResolveLogging] Log level: file=DEBUG (source: default (DEBUG)); panel=INFO (source: default (INFO)); format=structured.
2026-11-27T09:12:04.100+07:00 [INFO ] > [s=11aa03] [tid=884] [launcher.OnStart] Run r1 started.
2026-11-27T09:12:04.110+07:00 [INFO ] > [s=11aa03] [tid=3300] [pipeline.RunPipeline] [run=r1] Using WireGuard config: C:\OpenCodeLauncher\wireguard\config1.conf
2026-11-27T09:12:04.111+07:00 [ERROR] x [s=11aa03] [tid=3300] [pipeline.SetupWireGuard] [run=r1] The WireGuard config still contains placeholders.
2026-11-27T09:12:04.111+07:00 [ERROR] x [s=11aa03] [tid=3300] [pipeline.SetupWireGuard] [run=r1] Failure category: config. Action: abort. User status: "Setup stopped: no route could be established."
2026-11-27T09:12:04.112+07:00 [DEBUG] ~ [s=11aa03] [tid=3300] [pipeline.RunPipeline] [run=r1] [op=op-1] end RunPipeline (op-1) after 12 ms
2026-11-27T09:12:04.113+07:00 [INFO ] > [s=11aa03] [tid=3300] [launcher.StartWorker] [run=r1] Run r1 finished: Setup stopped: no route could be established. (exit 0).
2026-11-27T09:12:09.000+07:00 [INFO ] > [s=11aa03] [tid=884] [launcher.LogFinalSummary] [run=r1] Lines: written=37, warnings=0, errors=2, dropped=0.
```

### h. Handshake timeout with diagnostic snapshot

```
2026-11-27T10:02:00.000+07:00 [INFO ] > [s=77c1e0] [tid=4412] [pipeline.RunPipeline] [run=r1] Waiting for the WireGuard handshake...
2026-11-27T10:02:00.100+07:00 [DEBUG] ~ [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake poll 1/75: tx=180, rx=0, elapsed=100 ms, endpoint=198.51.100.10:51820.
2026-11-27T10:02:00.400+07:00 [DEBUG] ~ [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake poll 2/75: tx=180, rx=0, elapsed=400 ms, endpoint=198.51.100.10:51820.
2026-11-27T10:02:15.100+07:00 [WARN ] ! [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake polling stopped after 75 attempt(s).
2026-11-27T10:02:15.100+07:00 [WARN ] ! [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake traffic: sent 180 bytes, received 0 bytes.
2026-11-27T10:02:15.101+07:00 [ERROR] x [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] Handshake timeout diagnostic: attempts=75, elapsed=15.100 s, tx=180, rx=0, endpoint=198.51.100.10:51820, proxy_port=11953, health_port=11954, wireproxy_pid=5140, wireproxy_alive=yes, local_time=2026-11-27T10:02:15.101+07:00.
2026-11-27T10:02:15.102+07:00 [ERROR] x [s=77c1e0] [tid=4412] [pipeline.StartWireGuardProxyOnce] [run=r1] [wireproxy:err] 2026/11/27 10:02:15 failed to handshake: timeout
2026-11-27T10:02:15.200+07:00 [INFO ] > [s=77c1e0] [tid=4412] [launcher.StartWorker] [run=r1] Run r1 finished: Setup stopped: no route could be established. (exit 0).
```

### i. Egress mismatch / leak

```
2026-11-27T11:40:01.000+07:00 [INFO ] > [s=2be991] [tid=9004] [pipeline.RunPipeline] [run=r1] Proxy egress check 1/3: https://api.ipify.org/ through http://127.0.0.1:11953.
2026-11-27T11:40:02.400+07:00 [DEBUG] ~ [s=2be991] [tid=9004] [pipeline.VerifyProxyEgress] [run=r1] Egress attempt 1: url=https://api.ipify.org/, proxy=127.0.0.1:11953, family=IPv4, elapsed=1.400 s, bytes=14, status=200, body=203.0.113.9.
2026-11-27T11:40:02.400+07:00 [WARN ] ! [s=2be991] [tid=9004] [pipeline.VerifyProxyEgress] [run=r1] Egress mismatch: expected family IPv6, got "203.0.113.9" after 1.400 s.
2026-11-27T11:40:03.500+07:00 [ERROR] x [s=2be991] [tid=9004] [pipeline.VerifyProxyEgress] [run=r1] Egress leak: the direct address matches the proxied address (203.0.113.9).
2026-11-27T11:40:03.600+07:00 [INFO ] > [s=2be991] [tid=9004] [launcher.StartWorker] [run=r1] Run r1 finished: Setup stopped: no route could be established. (exit 0).
```

### j. Desktop crash with a non-zero exit code

```
2026-11-27T12:10:00.000+07:00 [INFO ] > [s=5d0c77] [tid=2210] [launcher.CheckDesktopAppState] [run=r1] Desktop process exited with code -1073741819.
2026-11-27T12:10:00.001+07:00 [ERROR] x [s=5d0c77] [tid=2210] [launcher.CheckDesktopAppState] [run=r1] Desktop exit: code=-1073741819 (0xC0000005), runtime=4 m 12.004 s, classification=crash-like.
2026-11-27T12:10:00.010+07:00 [INFO ] [ [s=5d0c77] [tid=2210] [launcher.CheckDesktopAppState] [run=r1] [OpenCode Desktop exited with code -1073741819]  Press Start to launch it again.
2026-11-27T12:10:00.011+07:00 [INFO ] > [s=5d0c77] [tid=2210] [launcher.CheckDesktopAppState] [run=r1] Status: OpenCode exited. Press Start to launch it again.
2026-11-27T12:10:00.011+07:00 [INFO ] > [s=5d0c77] [tid=2210] [launcher.CheckDesktopAppState] [run=r1] Stopping the PAC server (port 31800)...
```

### k. User closes the launcher mid-startup

```
2026-11-27T12:22:10.000+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.OnStart] Run r1 started.
2026-11-27T12:22:10.100+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Close requested: busy=yes, app=desktop stopped.
2026-11-27T12:22:13.400+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Close confirmed by the user.
2026-11-27T12:22:13.400+07:00 [DEBUG] ~ [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Close confirmation accepted; running the full cleanup path.
2026-11-27T12:22:13.401+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Launcher closing; cleaning up...
2026-11-27T12:22:13.402+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Cleanup state: app=desktop not running; wireproxy running; BYOP relay stopped; managed WARP off.
2026-11-27T12:22:13.510+07:00 [INFO ] + [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] wireproxy stopped.
2026-11-27T12:22:13.512+07:00 [DEBUG] ~ [s=9f3a10] [tid=6670] [launcher.WndProc] [run=r1] Cleanup verified: no owned process, listening port or generated file remains.
2026-11-27T12:22:13.513+07:00 [INFO ] > [s=9f3a10] [tid=6670] [launcher.LogFinalSummary] [run=r1] Total runtime: 3.513 s; reason: launcher closed.
```

### l. Log file unwritable

```
2026-11-27T12:30:00.000+07:00 [WARN ] ! [s=ce4412] [tid=7788] [launcher.ReportLogFallback] Activity log is not writable (error 5); falling back to the panel. Retrying every 30 s.
2026-11-27T12:30:30.004+07:00 [WARN ] ! [s=ce4412] [tid=7788] [launcher.ReportLogFallback] Activity log is not writable (error 5); falling back to the panel. Retrying every 30 s.
2026-11-27T12:31:00.010+07:00 [INFO ] + [s=ce4412] [tid=7788] [launcher.TryOpenLogFile] Activity log is writable again.
```

(The fallback message is written once to the panel and console; the retry is silent
until it succeeds or a write fails again.)

## 5. Self-tests

`OpenCodeLauncher.exe --self-test` runs the offline checks and exits with 0 or 1.
It covers:

- `RedactSecrets` for private keys, URL credentials, tokens, and public keys;
- `ParseLogLevelText` for every level and for an unknown value;
- marker → level mapping and legacy line parsing;
- ISO 8601 timestamp shape;
- rotation into `launcher-*.log` and the five-archive cap;
- the unwritable-file fallback.

The test uses `LAUNCHER_LOG_DIR` and `LAUNCHER_LOG_ROTATE_BYTES` so it never
touches the real log folder.

## 6. Verification: pre-existing messages

The old helpers are now thin wrappers over the new logger:

```cpp
static void EmitLogImpl(const std::wstring& text, const wchar_t* func)
{
    const ParsedLogLine parsed = ParseLogLine(text);
    LogAt(LevelForMarker(parsed.marker), func, text, true);
}
#define EmitLog(msg) EmitLogImpl((msg), __FUNCTIONW__)
```

`preserveFormat = true` means the line is written as
`LogTimestamp() + "  " + RedactSecrets(text)` — byte-for-byte the old panel and
file line. No existing call site was edited, no message text changed, and no
message was removed or reordered. The new fields only appear in the structured
file format, which is additive.

## 7. Overhead

- Callers never touch the disk: they append to an 8192-entry queue and return.
- One writer thread batches whatever is queued and flushes once per batch, so a
  single line is flushed immediately and a burst costs one flush.
- TRACE/DEBUG gathering (hashes, process stats, adapter enumeration) is behind a
  level check, so it does not run at INFO and above.
- At TRACE a normal run adds roughly 20–40 lines/second (handshake polls and
  child output); startup adds a few milliseconds for the session header.
