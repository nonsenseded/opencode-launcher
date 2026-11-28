# Bring Your Own Proxy

**BYOP** puts a small local relay in front of an HTTP or SOCKS proxy that you
provide. OpenCode still talks to `127.0.0.1:<port>`; the relay forwards to the
upstream. That fixed local port is what makes **Change IP** possible without
restarting the app.

## Configure an upstream

The simplest setup is one explicit proxy in `settings.ini`:

```ini
[general]
route=byop

[byop]
proxy=http://user:pass@proxy.example.com:8080
```

Supported schemes:

| Scheme | Notes |
| --- | --- |
| `http://` | HTTP `CONNECT` proxy; optional `user:pass@` |
| `https://` | Also treated as a plain HTTP `CONNECT` proxy |
| `socks5://` | SOCKS5; optional `user:pass@` |
| `socks4://` | SOCKS4 |

If you edit `settings.ini` directly, close the launcher first and press **Start**
again after saving.

## Let the launcher pick a proxy

Leave `proxy` empty and the launcher uses the list at `[byop] list`:

```ini
[byop]
proxy=
list=https://raw.githubusercontent.com/proxifly/free-proxy-list/main/proxies/all/data.txt
```

The list is downloaded, shuffled, and up to 160 candidates are tested in
parallel. The first one that accepts a `CONNECT` tunnel wins.

Handshakes are bounded: per-socket timeouts plus a hard 30-second cap for the
whole probe. A silent or dead proxy therefore fails quickly instead of leaving
the launcher stuck on **Setting up...**.

> Free public proxies are unreliable and their operators can see your traffic
> metadata. They are fine for testing; use a proxy you control for anything
> sensitive.

## What setup verifies

1. The upstream is tested with a real `CONNECT` handshake.
2. The local relay starts on a free loopback port.
3. The launcher performs an HTTPS public-IP lookup **through the relay**, with
   the direct fallback disabled.

Only after that does OpenCode launch, so a proxy that accepts connections but
cannot carry traffic does not produce a stuck `Initializing` window. If the first
upstream fails the egress check, one alternate upstream is tried. If that also
fails, setup stops with a clear log line and the tunnel is torn down.

Typical successful log lines:

```text
+ BYOP upstream: http://192.0.2.10:8889
+ BYOP relay listening on 127.0.0.1:59488
+ BYOP egress: 198.51.100.7 · Example City, XX
Status: Running.
```

Typical failure:

```text
x The configured upstream did not accept a CONNECT tunnel.
Status: Setup stopped: no working upstream proxy was found.
```

## Change IP with BYOP

**Change IP** picks a different upstream from the list (or re-tests the explicit
one), moves it behind the existing local relay, and verifies egress through the
relay again. Two attempts are made before giving up. The app is never restarted.

If no replacement can carry traffic, the launcher logs
`No BYOP upstream could carry traffic through the relay.` You can keep using
the current connection or press **Stop** and **Start** to rebuild it.

With an explicit `proxy=`, there is no alternate to rotate to; the launcher
re-tests the same upstream. Use a list or change the proxy URL for real rotation.

## Privacy notes

* Proxy credentials are redacted in the activity log.
* The upstream sees the host names you connect to unless you are using an
  end-to-end encrypted protocol inside the tunnel.
* BYOP egress verification contacts a public IP-info service over HTTPS.
* `NO_PROXY` still applies to LAN hosts — see [Local Network](Local-Network.md).

## See also

* [Routes](Routes.md)
* [Change IP](Change-IP.md)
* [Settings Reference](Settings-Reference.md#byop)
* [Troubleshooting](Troubleshooting.md)
