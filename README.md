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

## Quick start

1. Download `OpenCodeLauncher.exe` from the
   [latest release](https://gitlab.com/boredcommunity/opencode-launcher/-/releases)
   and put it in its own folder (not `Program Files`).
2. Run it, pick a **Route** and an **App** mode, then press **Start**. If OpenCode
   is missing, the launcher offers to install it with `winget`.
3. Press **Change IP** whenever you want a new address. Closing the launcher
   stops the app and the tunnel.

## Documentation

Everything else is in the **[wiki](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis)**:

| Page | Contents |
| --- | --- |
| [Getting Started](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Getting-Started) | Requirements, first run, everyday use |
| [App Modes](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/App-Modes) | Desktop vs CLI, install prompts, persistence |
| [Routes](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Routes) | The five routes and address-family behaviour |
| [WireGuard](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/WireGuard) | Configs, importing, routed blocks, unique IPs |
| [Bring Your Own Proxy](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Bring-Your-Own-Proxy) | Explicit proxies, lists, egress verification |
| [Change IP](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Change-IP) | Manual and automatic rotation, live config switching |
| [Local Network](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Local-Network) | LAN hosts, MCP servers, `NO_PROXY` |
| [Settings Reference](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Settings-Reference) | Every `settings.ini` key |
| [Files and Folders](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Files-and-Folders) | Runtime files, log rotation, portability |
| [Troubleshooting](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Troubleshooting) | Common problems and fixes |
| [Logging](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Logging) | Verbosity, markers, bug reports |
| [Building from Source](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Building-from-Source) | Visual Studio build, wireproxy git submodule |
| [Credits and Disclaimer](https://gitlab.com/boredcommunity/opencode-launcher/-/wikis/Credits-and-Disclaimer) | Attribution and warnings |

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

The desktop app is the fork. Its original source is the **OpenCode CLI launcher
by harmonyxbt** (`opencode-by-harmonyxbt-source`); the intermediate desktop port
(`opencode-by-harmonyxbt-desktop-source`) is the direct base. This fork adds the
route picker, desktop/CLI mode switch, Change IP with automatic rotation, the
BYOP relay and the dark UI.

No top-level licence is included; treat this as a personal fork and check the
rights of each upstream component before redistributing.

Contributors (including AI agents): see [AGENTS.md](AGENTS.md) for the code map,
build commands and invariants.
