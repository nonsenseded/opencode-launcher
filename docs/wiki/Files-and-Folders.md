# Files and Folders

The launcher keeps everything next to the executable so the install can be moved
as a unit.

| Path | Purpose |
| --- | --- |
| `OpenCodeLauncher.exe` | The launcher. All settings and logs go next to this file. |
| `settings.ini` | App mode, detected paths, route, verbosity, config selection, routed blocks, BYOP settings. |
| `wireguard\*.conf` | Your WireGuard configs. Primary config source. |
| `wireguard.conf` / `wg.conf` | Legacy single-config locations, used only when the folder is empty. |
| `log\latest.log` | Full activity log for the current session. |
| `log\YYYY-MM-DD_HH-MM-SS.log` | Archive of the previous session's log (kept as history). |
| `log\launcher-*.log` | Mid-session rotation archives (see below). |
| `wireguard-used-64.txt` | IPv6 `/64` blocks used today (UTC). |
| `wireguard-used-ip.txt` | IPv4 addresses used today (UTC). |
| `runtime\wireproxy.exe` | Extracted from the embedded resource while WireGuard is running. |
| `runtime\wireproxy.conf` | Generated wireproxy config for the current run. |
| `bin\wireproxy\wireproxy.exe` | Built locally by `build.bat` for embedding; not tracked in git. |
| `third_party\wireproxy\` | Upstream git submodule pinned to wireproxy v1.1.3, including its LICENSE. |

## Log lifecycle

1. On startup, the previous session's `latest.log` is renamed to
   `log\YYYY-MM-DD_HH-MM-SS.log` using its last-write time. A fresh `latest.log`
   is created.
2. If `latest.log` reaches **10 MB** during a session, it is rotated to
   `log\launcher-<timestamp>.log`. The launcher keeps `latest.log` plus the five
   newest `launcher-*.log` files.
3. The per-start archives (`YYYY-MM-DD_HH-MM-SS.log`) are not pruned — they are
   your session history.

The activity panel shows the same lines, but it is painted text, not a text
field. To search, copy or share, use `log\latest.log`.

See [Logging](Logging.md).

## Runtime files

`runtime\wireproxy.exe` and `runtime\wireproxy.conf` are created only while a
WireGuard route is active and are deleted on a normal close. The embedded copy
inside the launcher is the real binary, so there is no separate `wireproxy.exe`
in a release folder.

## Address history

The two `wireguard-used-*.txt` files track unique addresses. Entries from
previous UTC days are ignored, so history resets at 00:00 UTC. They live beside
the executable on purpose: copying the folder carries the history with it.

On first start after upgrading, older files from
`%LOCALAPPDATA%\OpenCodeLauncher` are imported once.

## Moving the install

1. Close the launcher.
2. Copy the **whole folder**, not just the executable.
3. Run `OpenCodeLauncher.exe` from the new location.

If you only copy the executable, you lose your configs, saved app/route/state
and log history. WireGuard configs contain private keys — treat the folder as
sensitive and do not share it wholesale.

## Wireproxy source

The source checkout includes the wireproxy client as a **git submodule** at
`third_party\wireproxy`, pinned to upstream
**[windtf/wireproxy](https://github.com/windtf/wireproxy)** v1.1.3 with its
original LICENSE. Initialise it with `git submodule update --init --recursive`.
No wireproxy binary is stored in the repository; `build.bat` compiles it.

## See also

* [Settings Reference](Settings-Reference.md)
* [Building from Source](Building-from-Source.md)
* [Credits and Disclaimer](Credits-and-Disclaimer.md)
