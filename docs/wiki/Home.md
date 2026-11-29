# OpenCode Launcher

A portable Windows launcher for **OpenCode**. It starts either the **desktop app**
or the **terminal CLI** behind a local proxy, gives you five routes to choose
from, and lets you change the public IP — manually or every 10 minutes — without
restarting the app.

[![visitors](https://hits.sh/gitlab.com/boredcommunity/opencode-launcher.svg?view=today-total&label=visitors&color=2563eb)](https://gitlab.com/boredcommunity/opencode-launcher)

> **Warning: this project is heavily vibecoded.**
> It was built with AI assistance, has no formal test suite beyond the built-in
> `--self-test`, and is not code-signed. Treat it as a power-user tool: read the
> source before trusting it with credentials, keep backups of your WireGuard
> configs, and don't rely on it for anything critical.

> **These docs live in the repository** at `docs/wiki/`. Edit them there — both
> the GitLab and GitHub wikis mirror these pages, so code and documentation stay
> in one place.

> **IP rotation needs room.** When you add a routed block / `opencode-block`
> prefix, use IPv6 prefixes **wider than `/64`** — **`/56` or broader is highly
> recommended** (`/48` or `/32` is even better) — and IPv4 prefixes **wider than
> `/32`** (for example `/24` or `/16`). Narrower prefixes leave no address space
> for **Change IP** or the 10-minute rotation.

## Why use it

* **Desktop or CLI** — one toolbar button switches between `OpenCode.exe` and
  `opencode.exe`. The choice is remembered across restarts.
* **Five routes** — Cloudflare WARP IPv4/IPv6, your own WireGuard IPv4/IPv6, or
  bring your own HTTP/SOCKS proxy (BYOP).
* **Change IP** — rebuilds only the tunnel or relay behind the same local port,
  so OpenCode keeps running with its session intact.
* **Automatic rotation** — the same rebuild runs every 10 minutes while an app
  is up, and a manual **Change IP** resets the timer.
* **Portable** — the executable, settings, configs, logs and used-address
  history all live in one folder. Copy the folder, keep your setup.
* **Readable activity log** — a themed panel plus `log\latest.log`, with private
  keys, passwords and proxy credentials redacted.
* **Clean stop** — Stop, closing the launcher, or OpenCode exiting itself kills
  the full OpenCode process tree and stops the background service, so nothing is
  left running. The log lists every child with its start command line and says
  whether each termination was verified.

## Quick start

1. Download `OpenCodeLauncher.exe` from the
   [latest release](https://gitlab.com/boredcommunity/opencode-launcher/-/releases).
2. Put it in its own folder (for example `C:\OpenCodeLauncher\`) and run it.
   Avoid `Program Files`, because the launcher writes settings and logs next to
   the executable.
3. Choose a **Route** and an **App** mode, then press **Start**. If OpenCode is
   not installed, the launcher offers to install it with `winget`.

More detail: **[Getting Started](Getting-Started.md)**.

## Documentation

| Page | What it covers |
| --- | --- |
| [Getting Started](Getting-Started.md) | Requirements, download, first run, everyday use |
| [App Modes](App-Modes.md) | Desktop vs CLI, installation prompts, persistence |
| [Routes](Routes.md) | The five routes and how the IPv4/IPv6 choice works |
| [WireGuard](WireGuard.md) | Config folders, importing, routed blocks, unique addressing |
| [Bring Your Own Proxy](Bring-Your-Own-Proxy.md) | Explicit proxies, proxy lists, verification |
| [Change IP](Change-IP.md) | Manual changes, automatic rotation, live config switching |
| [Local Network](Local-Network.md) | LAN hosts, MCP servers, `NO_PROXY` |
| [Settings Reference](Settings-Reference.md) | Every `settings.ini` key |
| [Files and Folders](Files-and-Folders.md) | Runtime files, logs, portability |
| [Troubleshooting](Troubleshooting.md) | Common problems and fixes |
| [Logging](Logging.md) | Verbose logs, levels, markers, reporting bugs |
| [Building from Source](Building-from-Source.md) | Visual Studio build, wireproxy |
| [Credits and Disclaimer](Credits-and-Disclaimer.md) | Upstream project, licensing, warnings |

## At a glance

| Item | Value |
| --- | --- |
| Platform | Windows 10 / 11, x64 |
| App support | OpenCode Desktop (Electron) and OpenCode CLI |
| Default route | WireGuard IPv6 |
| Default app mode | Desktop |
| Install required | None — single portable executable |
| Admin | Not required for normal use; installers may prompt |

---

The original source came from **0xharmony**, a friend of the maintainer, who
handed it over; this launcher is the modified fork. See
[Credits and Disclaimer](Credits-and-Disclaimer.md).

This is an independent launcher: it is **not affiliated with, endorsed by, or
supported by OpenCode**. It contains **no OpenCode source code** — it only
launches the official app, which is installed separately. The only third-party
repository used is [wireproxy](https://github.com/windtf/wireproxy). MIT
licensed — free to use, modify and fork.
