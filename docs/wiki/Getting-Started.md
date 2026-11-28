# Getting Started

## Requirements

* **Windows 10 or Windows 11, 64-bit.** Windows 11 is recommended because the
  CLI opens in Windows Terminal.
* **OpenCode Desktop or OpenCode CLI.** If neither is installed, the launcher
  can install one for you with `winget` (the CLI also falls back to `npm`).
* **A writable folder** for the launcher. It writes `settings.ini`, logs and
  temporary files next to the executable, so avoid `C:\Program Files`.
* No runtime, no Node.js and no separate `wireproxy.exe` are needed. Everything
  is embedded in the single executable.

## 1. Download and place the launcher

Get `OpenCodeLauncher.exe` from the
[latest release](https://gitlab.com/boredcommunity/opencode-launcher/-/releases).
The source ZIP on the same release matches the tagged source; see
[Building from Source](Building-from-Source.md).

Create a dedicated folder and put the executable inside it:

```text
C:\OpenCodeLauncher\
  OpenCodeLauncher.exe
```

Windows may show **"Windows protected your PC"** because the executable is not
code-signed. Choose **More info → Run anyway**. Some antivirus products also
flag tunnel/proxy launchers; add an exclusion only if you trust the build (or
build it yourself).

> Do not run the launcher from a read-only location. Settings, WireGuard configs,
> logs and the used-address history are all stored beside the executable.

## 2. First launch

The window has three areas:

```text
+------------------------------------------------------------------+
|  >_  OpenCode Launcher                                           |
|      Five routes: Cloudflare, WireGuard, BYOP                    |
|  ----------------------------------------------------------------|
|  STATUS        Ready. Press Start to launch OpenCode Desktop.    |
|  ROUTE         Not connected                                     |
|  PUBLIC IP     Waiting for the tunnel...                         |
|  APP           C:\Users\me\...\ai.opencode.desktop\OpenCode.exe   |
|                                                                  |
|  ACTIVITY                                                        |
|  2026-11-26 12:00:00.123  > OpenCode Launcher - preparing...     |
|  ...                                                             |
+------------------------------------------------------------------+
| [Start] [Change IP] [Stop] [Route: WireGuard IPv6] [Config: Random] [App: Desktop] |
+------------------------------------------------------------------+
```

* **STATUS** — what the launcher is doing.
* **ROUTE** — the route that is actually up, or `Not connected`.
* **PUBLIC IP** — the egress address reported through the tunnel/relay.
* **APP** — the detected OpenCode executable for the selected mode.
* **ACTIVITY** — coloured activity log. It is also written to `log\latest.log`.

## 3. Pick a route

Press **Route** and choose one:

| Route | Good for |
| --- | --- |
| **WireGuard IPv6 / IPv4** | Your own provider config; the most stable and private option |
| **Cloudflare IPv6 / IPv4** | Zero setup; uses Cloudflare WARP |
| **Bring your own proxy** | Your own HTTP/SOCKS proxy, or a proxy list |

The default is **WireGuard IPv6**. If no WireGuard config exists, the launcher
warns and falls back to Cloudflare WARP for the same address family, so the
first run can work with no configuration at all.

Details: [Routes](Routes.md) · [WireGuard](WireGuard.md) ·
[Bring Your Own Proxy](Bring-Your-Own-Proxy.md)

## 4. Pick the app mode

Press **App** to switch between:

* **`App: Desktop`** — the OpenCode desktop app (default).
* **`App: CLI`** — the terminal CLI in a new console window.

The mode can only be changed while idle. It is saved to `settings.ini` and
restored on the next launch. See [App Modes](App-Modes.md).

## 5. Press Start

The launcher will:

1. detect the selected app;
2. bring up the route (WireGuard, WARP or the BYOP relay);
3. verify egress and read the public IP;
4. launch OpenCode with the proxy already configured.

Typical status flow:

```text
Preparing...
Setting up the tunnel...
Connected through the tunnel.
Reading the public IP...
Running.
```

OpenCode opens already proxied. You can confirm the address in the **PUBLIC IP**
field and in your browser through OpenCode.

### If OpenCode is missing

The launcher asks before installing anything:

> **OpenCode Desktop** (or **OpenCode CLI**) was not found on this PC.
>
> **Yes:** download and install it automatically now.
> **No:** cancel this launch so you can install it manually.

* **Desktop** installs `Anomaly.OpenCode.Desktop` with `winget --silent`, then
  re-detects `OpenCode.exe` and continues.
* **CLI** installs `Anomaly.OpenCode` with winget; if winget is unavailable it
  falls back to `npm i -g @opencode/cli@latest`.
* **No** tears the tunnel down and logs
  `Launch failed: no OpenCode Desktop executable found.` (or CLI).

## Everyday use

### Change IP

Press **Change IP** at any time while OpenCode is running. Only the tunnel or
relay behind the existing local port is rebuilt; the app is not restarted.

While an app is running the launcher does the same thing **automatically every
10 minutes**. A manual change resets that timer. See [Change IP](Change-IP.md).

### Stop

**Stop** tears down the tunnel and closes the OpenCode process tree (the desktop
window, or the CLI and its terminal). Press **Start** to launch again.

### Close the launcher

Closing the window asks for confirmation while the app or setup is running. It
then closes OpenCode, stops `wireproxy`, stops the BYOP relay, disconnects WARP
if the launcher connected it, and removes the generated `runtime` files.

Only one launcher instance runs per Windows session. Starting a second copy
brings the existing window to the front instead of opening another tunnel.

## Keep it portable

Everything that matters lives in the launcher folder:

```text
OpenCodeLauncher.exe
settings.ini
wireguard\
log\
wireguard-used-64.txt
wireguard-used-ip.txt
```

To move your setup, close the launcher and copy the whole folder. The address
history travels with it; see [Files and Folders](Files-and-Folders.md).

## First-run checklist

* [ ] The launcher sits in its own writable folder.
* [ ] A route is selected (default: WireGuard IPv6).
* [ ] For WireGuard: at least one `.conf` in `wireguard\`, or let WARP fall back.
* [ ] The app mode is the one you want (Desktop or CLI).
* [ ] `Start` reaches **Running.** and **PUBLIC IP** shows an address.
* [ ] OpenCode works through the proxy.

If something fails, start with [Troubleshooting](Troubleshooting.md) and read
`log\latest.log`.
