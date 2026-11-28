# Credits and Disclaimer

## Upstream & attribution

The original source was written by **0xharmony**, a friend of the maintainer,
who handed it over. The maintainer then modified it into the launcher you have
today:

* `opencode-by-harmonyxbt-source` — the original CLI launcher (legacy repository
  name, window name **OpencodeLimitless**).
* `opencode-by-harmonyxbt-desktop-source` — the intermediate desktop port
  (window name **OpencodeLimitless Desktop**) and the direct base.

The WireGuard config normalisation, userspace wireproxy integration, WARP
fallback, service-version alignment and the general launcher panel layout came
from that source. This fork adds the route picker, desktop/CLI mode switch,
Change IP with automatic rotation, the BYOP relay, family-aware WireGuard
support, unique address bookkeeping, and the dark UI updates.

Credit for the original source goes to **0xharmony**; every later change is by
this project's maintainer. 0xharmony does not endorse or maintain this fork.

## Third-party components

| Component | Source | Licence |
| --- | --- | --- |
| [wireproxy](https://github.com/windtf/wireproxy) v1.1.3 | windtf/wireproxy | Permissive; original LICENSE included in `third_party\wireproxy\LICENSE` |
| Cloudflare WARP | Cloudflare | Used through its official `warp-cli` |
| OpenCode Desktop / CLI | Anomaly | Installed separately with winget/npm |

The wireproxy source is an upstream git submodule at `third_party\wireproxy`,
pinned to tag `v1.1.3`. No prebuilt binary is tracked; `build.bat` compiles it
from that source. Its LICENSE requires that the copyright notice and permission
notice appear in all copies; they are included.

**The only third-party repository used by this project is
[windtf/wireproxy](https://github.com/windtf/wireproxy).** OpenCode Desktop/CLI
and Cloudflare WARP are separate official programs that you install yourself;
their code is not vendored here. **This repository and this executable contain
no OpenCode code at all** — this project is only a launcher.

## Disclaimer

> **This project is heavily vibecoded.** It was assembled with AI assistance,
> reviewed unevenly, has no formal test suite beyond the built-in
> `--self-test`, and ships as an unsigned executable.

* Provided **as is**, without warranty of any kind.
* **Not affiliated with, endorsed by, or supported by OpenCode, Anomaly,
  Cloudflare, 0xharmony, or any official app.** This is an independent launcher
  that only starts the official OpenCode app; it is not OpenCode itself.
* It starts tunnels and proxies and launches other applications. Read the
  source and understand the routes before using it with sensitive accounts.
* Keep your WireGuard configs private: they contain private keys.
* For IP rotation, use routed blocks **wider than `/64` (IPv6)** and **wider than
  `/32` (IPv4)** — narrower prefixes give Change IP no room to rotate.
* This launcher is **MIT licensed** (see `LICENSE` at the repository root):
  free to use, modify and fork. Third-party components keep their own licences.

If you only want the official, supported experience, install OpenCode directly
from `https://opencode.ai/download`.
