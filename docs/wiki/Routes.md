# Routes

Every route is a local proxy. OpenCode always talks to `127.0.0.1:<port>` and the
launcher decides what listens behind that port.

| Route | What is behind the port | Public IP family |
| --- | --- | --- |
| Cloudflare IPv4 | Cloudflare WARP (MASQUE) on `127.0.0.1:40000` | IPv4 |
| Cloudflare IPv6 | Cloudflare WARP (MASQUE) on `127.0.0.1:40000` | IPv6 |
| WireGuard IPv4 | userspace `wireproxy` with your config | IPv4 |
| WireGuard IPv6 | userspace `wireproxy` with your config | IPv6 |
| Bring your own proxy | local relay in front of an HTTP/SOCKS4/SOCKS5 upstream | whatever the upstream provides |

Pick a route with the **Route** button. The choice is saved as `[general] route`
in `settings.ini` and used on the next **Start**.

> A route change needs **Stop** first. A different provider cannot reuse the
> running tunnel's shape. WireGuard *config* changes can be applied live — see
> [Change IP](Change-IP.md#switch-wireguard-config-without-restarting-the-app).

## What the IPv4/IPv6 choice does

The family is not just a label:

* the launcher verifies and displays a public IP of that family;
* the child app gets `NODE_OPTIONS=--dns-result-order=ipv4first` or
  `ipv6first`, so Node prefers that family;
* WireGuard is normalised for that family (the other family's `Address`,
  `AllowedIPs` and `DNS` entries are dropped).

It does **not** disable IPv6 at the OS level, and it does not prevent an
IPv6-only WireGuard tunnel from carrying IPv4 traffic inside the tunnel.

## Cloudflare (WARP)

* Zero configuration: the launcher installs Cloudflare WARP if it is missing,
  sets the tunnel protocol to MASQUE, enables proxy mode on port `40000`, and
  connects.
* **Change IP** renews the WARP identity on the same port.
* If the launcher connected WARP, closing the launcher disconnects it again.
* WARP can be blocked or rate-limited on some networks, and it may not give you a
  different address every time. If it is unreliable for you, use WireGuard or
  BYOP.

## WireGuard

The intended route when you have a provider config. The launcher runs the
userspace `wireproxy` client, so no TUN driver, service or admin rights are
needed.

* Put one or more `.conf` files in the `wireguard` folder.
* Random selection is the default; **Config** can pin a file.
* IPv6 addresses can be rotated inside your provider's routed block.
* If no config exists or the tunnel cannot be established, the launcher falls
  back to Cloudflare WARP for the same family.

> **Rotation tip:** keep routed prefixes IPv6 **wider than `/64`** — **`/56` or
> broader is highly recommended** (`/48` or `/32` is even better) — and IPv4
> **wider than `/32`**. The IP rotating mechanism needs address space inside the
> prefix to work with.

Everything about configs, importing, routed blocks and unique addressing is on
the **[WireGuard](WireGuard.md)** page.

## Bring your own proxy (BYOP)

Use your own HTTP/HTTPS/SOCKS proxy, or let the launcher test a public proxy
list.

* The upstream can be IPv4 or IPv6.
* **Change IP** swaps the upstream behind the same local relay port.
* Setup verifies real HTTPS egress through the relay before launching the app,
  so a dead proxy fails with a clear message instead of a stuck OpenCode window.

Full details: **[Bring Your Own Proxy](Bring-Your-Own-Proxy.md)**.

## Which route should I use?

| Situation | Recommendation |
| --- | --- |
| You have a WireGuard provider config | **WireGuard IPv6** (or IPv4) |
| You want zero setup | **Cloudflare IPv6** |
| Cloudflare is blocked or slow | WireGuard, or BYOP with your own VPS |
| You have a VPS with a proxy | **Bring your own proxy** with an explicit upstream |
| You need a different address often | WireGuard with a routed block, or BYOP |

Public/free proxy lists are fine for testing, but the proxy operator can see
your traffic metadata. Prefer your own server for anything sensitive.

## What happens on failure

* **WireGuard fails** → fall back to WARP for the same family.
* **WARP fails** → setup stops with a clear log line; try another route.
* **BYOP upstream fails** → one alternate upstream is tried, then setup stops.
* **Change IP fails** → the tunnel may be down; press **Start** to rebuild.

See [Troubleshooting](Troubleshooting.md).
