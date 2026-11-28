# OpenCode Launcher

A portable Windows launcher for **OpenCode Desktop** and the **OpenCode CLI**.
It starts the app behind a local proxy, offers five routes — Cloudflare WARP
IPv4/IPv6, WireGuard IPv4/IPv6 and bring-your-own-proxy — and rebuilds the tunnel
on the same local port so **Change IP** never restarts your session. Activity is
shown in a themed panel and written to `log\latest.log`.

[![visitors](https://hits.sh/gitlab.com/boredcommunity/opencode-launcher.svg?view=today-total&label=visitors&color=2563eb)](https://gitlab.com/boredcommunity/opencode-launcher)

> **Warning: this project is heavily vibecoded.** It was built with AI
> assistance, is not code-signed, and has no test suite beyond the built-in
> `--self-test`. Treat it as a power-user tool: read the source, keep backups of
> your WireGuard configs, and use it at your own risk.

## Mirrors

This project is mirrored on **both** platforms, so if one is down you can still
get the source and releases from the other. Both receive the same commits at the
same time:

- **GitLab (primary):** <https://gitlab.com/boredcommunity/opencode-launcher>
- **GitHub (mirror):** <https://github.com/nonsenseded/opencode-launcher>

## TL;DR

* **App:** Portable single-exe Windows x64 Win32 C++17 dark-UI launcher (no installer, no kernel driver) for the official **OpenCode Desktop** and **OpenCode CLI** (auto-installs via `winget`/`npm` if missing).
* **Routes:** Exposes one local HTTP proxy (`127.0.0.1`, LAN/`NO_PROXY` bypass, PAC server for Desktop) over **5 routes** — **WireGuard IPv6/IPv4** (embedded userspace [`wireproxy`](https://github.com/windtf/wireproxy) v1.1.3), **Cloudflare WARP IPv6/IPv4** (`warp-cli`), or **BYOP** (in-process HTTP/HTTPS/SOCKS4/SOCKS5 relay + list prober).
* **Change IP:** Rebuilds only the tunnel/relay behind the same port (manual or every 10 min) so OpenCode never restarts. Give WireGuard routed blocks IPv6 > `/64` — **`/56` or broader is highly recommended** (`/48`/`/32` is even better) — and IPv4 > `/32` (daily unique-IP tracking avoids repeats).
* **State & logs:** Portable folder (`settings.ini`, `wireguard\`, `runtime\`, `log\latest.log`). Async rotating logger with secret redaction, 15 s heartbeat, crash handlers, and `--self-test` (23 checks).
* **Code & docs:** [`src/main.cpp`](src/main.cpp) (169 lines) includes **23 `.inc` fragments** in 8 groups (`core`, `logging`, `network`, `wireguard`, `byop`, `app`, `settings`, `ui`) as one translation unit ([`src/README.md`](src/README.md), [`AGENTS.md`](AGENTS.md)). Docs live in [`docs/wiki/`](docs/wiki/Home.md) (14 pages), [`docs/logging.md`](docs/logging.md), and [`docs/RECOMMENDATIONS.md`](docs/RECOMMENDATIONS.md).
* **Build:** `build.bat` (VS C++17 / MSBuild) builds `third_party/wireproxy` (auto-downloading pinned Go if needed) and embeds it into `bin\x64\Release\OpenCodeLauncher.exe`.
* **License & credits:** MIT. Fork of **0xharmony**'s source. **Not affiliated with OpenCode**, contains **no OpenCode code** (only third-party repo: `wireproxy`). Heavily vibecoded, unsigned alpha.

## Download

**[Download the latest release →](https://gitlab.com/boredcommunity/opencode-launcher/-/releases)**

Open the release page and download `OpenCodeLauncher.exe` (Windows x64,
portable, no installer). This is an initial alpha release — expect bugs.

## Features

* **Desktop or CLI** — one button switches front ends; the last launched mode is
  remembered. Desktop is the default.
* **Five routes** — Cloudflare WARP, your own WireGuard config, or your own
  HTTP/SOCKS proxy.
* **Change IP** — re-rolls the tunnel/relay behind the same port. Runs
  automatically every 10 minutes while the app is up.
* **Portable** — settings, configs, logs and address history live in one folder.
* **Readable logs** — status, decisions and commands with secrets redacted.
* **Clean stop** — Stop, closing the launcher, or OpenCode exiting itself kills
  the full OpenCode process tree and stops the background service, so nothing is
  left running. The log lists every child with its start command line and says
  whether each termination was verified.

## Quick start

1. Download `OpenCodeLauncher.exe` from the
   [latest release](https://gitlab.com/boredcommunity/opencode-launcher/-/releases)
   and put it in its own folder (not `Program Files`).
2. Run it, pick a **Route** and an **App** mode, then press **Start**. If OpenCode
   is missing, the launcher offers to install it with `winget`.
3. Press **Change IP** whenever you want a new address. Closing the launcher
   stops the app and the tunnel.

## Documentation

The full documentation lives in the repo at **[`docs/wiki/`](docs/wiki/Home.md)**,
so code and docs can be edited together.

| Page | Contents |
| --- | --- |
| [Home](docs/wiki/Home.md) | Overview and at a glance |
| [Getting Started](docs/wiki/Getting-Started.md) | Requirements, first run, everyday use |
| [App Modes](docs/wiki/App-Modes.md) | Desktop vs CLI, install prompts, persistence |
| [Routes](docs/wiki/Routes.md) | The five routes and address-family behaviour |
| [WireGuard](docs/wiki/WireGuard.md) | Configs, importing, routed blocks, unique IPs |
| [Bring Your Own Proxy](docs/wiki/Bring-Your-Own-Proxy.md) | Explicit proxies, lists, egress verification |
| [Change IP](docs/wiki/Change-IP.md) | Manual and automatic rotation, live config switching |
| [Local Network](docs/wiki/Local-Network.md) | LAN hosts, MCP servers, `NO_PROXY` |
| [Settings Reference](docs/wiki/Settings-Reference.md) | Every `settings.ini` key |
| [Files and Folders](docs/wiki/Files-and-Folders.md) | Runtime files, log rotation, portability |
| [Troubleshooting](docs/wiki/Troubleshooting.md) | Common problems and fixes |
| [Logging](docs/wiki/Logging.md) | Verbosity, markers, bug reports |
| [Building from Source](docs/wiki/Building-from-Source.md) | Visual Studio build, wireproxy git submodule |
| [Credits and Disclaimer](docs/wiki/Credits-and-Disclaimer.md) | Attribution and warnings |

> **IP rotation note:** give routed blocks IPv6 prefixes **wider than `/64`** —
> a **`/56` or broader prefix is highly recommended** (`/48` or `/32` is even
> better) — and IPv4 prefixes **wider than `/32`**. The rotating mechanism
> re-rolls the address inside the prefix and needs room to work.

Developer log reference: [docs/logging.md](docs/logging.md).

## Build

```bat
build.bat
```

Requires Visual Studio 2022+ with **Desktop development with C++**. Clone with
`git clone --recurse-submodules`, or run
`git submodule update --init --recursive` afterwards; `third_party\wireproxy` is
an upstream git submodule. `build.bat` compiles wireproxy v1.1.3 from it,
downloading a pinned Go toolchain and Go modules once if needed, then embeds the
result.
Output: `bin\x64\Release\OpenCodeLauncher.exe`.

Verify with `OpenCodeLauncher.exe --self-test`.

## Open source components

The launcher embeds the userspace WireGuard client
**[windtf/wireproxy](https://github.com/windtf/wireproxy)** (v1.1.3), included as
a git submodule pinned to the upstream tag. No prebuilt binary is tracked;
`build.bat` builds it from upstream source. See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Credits

The original source was written by **0xharmony**, a friend of the maintainer,
who handed it over; this launcher is the modified fork. The legacy repository
names were `opencode-by-harmonyxbt-source` and
`opencode-by-harmonyxbt-desktop-source`. This fork adds the route picker,
desktop/CLI mode switch, Change IP with automatic rotation, the BYOP relay and
the dark UI.

**This is an independent launcher. It is not affiliated with, endorsed by, or
supported by OpenCode.** It contains **no OpenCode code at all**: it launches the
official app (installed separately), and the only third-party repository it uses
is [wireproxy](https://github.com/windtf/wireproxy).

## License

[MIT](LICENSE) — free to use, modify and fork. Third-party components keep their
own licences; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

**Contact:** **nekoiiraa@gmail.com** — I'm always happy to receive email from
anyone about bugs, ideas, forks or anything else.

Contributors (including AI agents): see [AGENTS.md](AGENTS.md) for the code map,
build commands and invariants. Before making the project public, see
[docs/RECOMMENDATIONS.md](docs/RECOMMENDATIONS.md).
