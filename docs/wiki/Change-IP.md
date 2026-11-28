# Change IP

OpenCode is launched **once** with the local proxy on a fixed port (a Chromium PAC
URL for Desktop, environment variables for CLI). **Change IP** keeps that port
and replaces only what listens behind it, so the app and its session survive.

> **Heavily recommended:** for real rotation, any routed block you add should be
> IPv6 **wider than `/64`** — **`/56` or broader is highly recommended** (`/48`
> or `/32` is even better) — and IPv4 **wider than `/32`** (e.g. `/24`, `/16`).
> The mechanism re-rolls addresses inside the prefix; narrower entries can only
> produce a Reconnect, not a new IP.

## What happens per route

| Active route | What changes |
| --- | --- |
| WireGuard IPv4 / IPv6 | `wireproxy` is stopped and a new one starts on the same local port. In Random mode it also switches to another config when possible, and the address is re-rolled inside the routed block. |
| Cloudflare IPv4 / IPv6 | The WARP identity is renewed on `127.0.0.1:40000`. |
| Bring your own proxy | A different upstream is placed behind the local relay, then verified through the relay. |

After the swap the launcher reads the public IP again and refreshes the **PUBLIC
IP** field.

## Automatic rotation

While an app is running, the launcher performs the same rebuild **every 10
minutes**. This is not a separate mechanism — it is exactly the normal Change IP
path, driven by the 1-second UI timer.

* The window starts after a successful launch.
* A manual **Change IP** resets the 10-minute window.
* The schedule pauses while a setup run, **Stop**, or an open route/config menu
  is in progress.
* Nothing rotates while the app is not running.

The log records both the scheduled start and the trigger:

```text
Auto-rotate: next IP change in 10 minutes.
Auto-rotate: 10-minute interval elapsed; changing the IP...
```

## New IP or Reconnect?

If the active config has no rotatable block (or IPv6 only offers a single `/64`)
and Random mode has only one usable config, the address cannot change. The
launcher still rebuilds the tunnel, but calls it a **Reconnect** in the status
and log. The button is still labelled **Change IP**.

To get real rotation, give WireGuard a wider routed block — see
[WireGuard → Routed blocks](WireGuard.md#routed-blocks) — or use a route that renews
its identity (Cloudflare WARP, BYOP list mode).

## Switch WireGuard config without restarting the app

On a WireGuard route, **Config** stays enabled while OpenCode is running:

* the picker reads the folder again each time it opens;
* picking a file rebuilds only `wireproxy` on the existing local ports;
* the app's proxy and the PAC server keep running, so OpenCode never notices;
* status shows **Applying WireGuard config...** and then **Running.**;
* **Random** deliberately excludes the config that was active before the
  switch, so it really rotates;
* if the new config cannot start, the launcher logs
  `WireGuard config change failed and the tunnel is down.` Pick another config,
  or press **Stop** then **Start**.

Route changes still require a Stop first, because a different provider cannot
reuse the running tunnel's shape.

## If a change fails

* The log records the failure and the route may be down.
* Press **Start** to rebuild the connection and relaunch if needed.
* For BYOP, the replacement upstream is verified through the relay; a dead
  upstream is rejected instead of being reported as a successful change.
* For WireGuard, check that the config is valid and that its provider endpoint
  is reachable.

## See also

* [Routes](Routes.md)
* [WireGuard](WireGuard.md)
* [Bring Your Own Proxy](Bring-Your-Own-Proxy.md)
* [Troubleshooting](Troubleshooting.md)
