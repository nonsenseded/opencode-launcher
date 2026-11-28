# Local Network

Every route is a local egress proxy. The launcher passes it to OpenCode as
`HTTP_PROXY`, `HTTPS_PROXY` and `ALL_PROXY`, so all web traffic from the app goes
through the tunnel by default.

That is usually what you want — except for LAN services.

## Why LAN services break without a bypass

A request to something like `http://192.168.1.50:8080` is sent to the tunnel
instead of directly to your network. The tunnel has no route to that address, so
the request comes back as `405` or `403`. In the log it looks like:

```text
Error POSTing to endpoint: wireproxy: HTTP/1.1 405 Method Not Allowed
```

This commonly affects:

* an MCP server running on another machine or VM;
* a NAS or local web interface;
* a dev server on your own LAN.

## What the launcher does automatically

At each **Start**, the launcher detects the machine's own IPv4 subnets and adds
their hosts to the child app's `NO_PROXY`. LAN services are then reached
directly, with no configuration. It follows whatever network you are on,
including VPN and VMware adapters.

Loopback (`127.0.0.1`, `localhost`, `::1`, `0.0.0.0`) and `*.local` are always
direct, because the desktop renderer needs its local WebSocket to the OpenCode
service.

### Why hosts, not CIDR?

The Node HTTP client does not match CIDR ranges in `NO_PROXY`. These are
ignored:

```text
192.168.1.0/24
192.168.1.0
192.168.1.*
```

while a concrete host such as `192.168.1.50` matches. The launcher therefore
expands each detected subnet into individual hosts (up to 254 per adapter), and
covers a `/16` at its local `/24`.

## Hosts outside your own subnets

Add them under `[general] no_proxy`:

```ini
[general]
no_proxy=172.16.5.20,nas.example.lan
```

Comma-separated host names or IPs. The value is read at launch, so:

1. close the launcher;
2. edit `settings.ini`;
3. reopen the launcher and press **Start** again.

## Common patterns

| Need | Config |
| --- | --- |
| MCP server on `192.168.1.50` | Detected automatically if it is on your LAN |
| Host on a different subnet | `no_proxy=<ip-or-host>` |
| Host name that resolves locally | `no_proxy=nas.example.lan` |
| Localhost service | Already bypassed; nothing to do |

If a LAN request still fails, turn on verbose logging and check the
`BuildEnvBlock` line in `log\latest.log` to see the exact `NO_PROXY` value passed
to the app.

## See also

* [Settings Reference](Settings-Reference.md#general)
* [Logging](Logging.md)
* [Troubleshooting](Troubleshooting.md)
