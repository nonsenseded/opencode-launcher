# OpenCode Launcher

A Windows launcher for **OpenCode**, with a mode switch between the **desktop
app** (Electron) and the **terminal CLI**. It starts the selected app behind a
local proxy and gives you five routes, a live **Change IP** button that never
restarts the app, and a scrollable activity log that is also written to disk.

The **desktop app** is the fork. Its **original source is the OpenCode CLI
launcher** by **harmonyxbt** (`opencode-by-harmonyxbt-source`); the intermediate
desktop port (`opencode-by-harmonyxbt-desktop-source`) is the direct base of
this launcher. The original tunnel plumbing and panel layout come from that
work; see [Original source](#original-source).

```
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

The toolbar is owner-drawn in the same dark style as the panel. The route and
WireGuard config pickers are custom painted popups and the activity console
uses a custom slim scrollbar, all matched to the panel instead of the native
Windows theme.

## What is different from the original launcher

| Original | OpenCode Launcher |
| --- | --- |
| Restart button (closed and relaunched the app) | **Change IP**: re-rolls only the tunnel/relay on the same local port, so the app keeps running |
| WireGuard preferred, WARP fallback | **Five selectable routes**: Cloudflare IPv4, Cloudflare IPv6, WireGuard IPv4, WireGuard IPv6, bring your own proxy |
| Activity log painted as plain text | Same painted console with a themed slim scrollbar, wheel/drag scrolling, and follow-bottom; full log at `log\latest.log` |
| One random address per launch | **Unique address always on** for WireGuard, reset per UTC day; no toggle to forget |
| `route=wireguard` / `cloudflare` | `route=wireguard-ipv6`, `wireguard-ipv4`, `cloudflare-ipv4`, `cloudflare-ipv6`, `byop` |
| Desktop app only | **App mode toggle**: `App: Desktop` or `App: CLI`; the CLI opens in the Windows default terminal |

## App mode: desktop or CLI

The rightmost toolbar button switches between the two OpenCode front ends:

* **`App: Desktop`** launches `OpenCode.exe` with its own window and the
  Chromium proxy switches (the default).
* **`App: CLI`** launches `opencode.exe` in a **new console**, which Windows
  opens in the default terminal (Windows Terminal on Windows 11). The terminal
  inherits the proxy environment, so the CLI uses the same tunnel.

The mode can only be changed while idle; the button is disabled during setup or
while the app is running. The choice is saved as `[general] app=desktop|cli`
and restored on the next launch, together with the cached
`[general] cliPath`. A successful launch writes the mode that actually ran, so
reopening the launcher shows the same app even if the mode button was never
touched. `desktop` is the default when the key is missing, and the launcher also
falls back to Desktop when the saved CLI is not installed or a desktop instance
is already running. Desktop-only checks (already-running app, PAC server) are
skipped in CLI mode.

## Original source

This fork would not exist without the original project:

* **Original source (the CLI app):** `opencode-by-harmonyxbt-source` by
  **harmonyxbt** (window name **OpencodeLimitless**). This is the upstream
  project the desktop app was forked from.
* **Intermediate desktop fork:** `opencode-by-harmonyxbt-desktop-source`
  (window name **OpencodeLimitless Desktop**), the direct base of this
  launcher.

The WireGuard config normalisation, userspace `wireproxy` integration, WARP
fallback, service-version alignment, and the general launcher panel layout are
derived from that work. This fork adds the route picker, desktop/CLI mode
switch, Change IP with automatic rotation, BYOP relay, family-aware WireGuard
support, unique-address bookkeeping, and the dark UI updates.

## Routes

| Route | How it works | Public IP family |
| --- | --- | --- |
| Cloudflare IPv4 | Cloudflare WARP (MASQUE) on `127.0.0.1:40000` | IPv4 |
| Cloudflare IPv6 | Cloudflare WARP (MASQUE) on `127.0.0.1:40000` | IPv6 |
| WireGuard IPv4 | userspace `wireproxy.exe` | IPv4 |
| WireGuard IPv6 | userspace `wireproxy.exe` | IPv6 |
| Bring your own proxy | local relay in front of an external HTTP/SOCKS4/SOCKS5 proxy | whichever the upstream provides |

The IPv4/IPv6 choice also sets `NODE_OPTIONS=--dns-result-order=ipv4first` or
`ipv6first` for the app and decides which public IP is verified and displayed.
It does **not** disable IPv6, so an IPv6-only WireGuard tunnel keeps working.

If WireGuard cannot be established, the launcher falls back to Cloudflare WARP
using the same address family.

## Multiple WireGuard configs

Put any number of `.conf` files in the `wireguard` folder next to the
executable:

```text
wireguard\
  config1.conf
  config2.conf
  config3.conf
  config4.conf
  ...
```

The folder is the primary source and takes precedence over the legacy single
`wireguard.conf` file. If the folder is empty, the old single-file locations
(`wireguard.conf`, `wg.conf`) are still used, so existing installs keep
working.

**Config** on the toolbar selects how a config is chosen:

* **Random** (default) — every **Start** picks one usable `.conf` at random,
  and **Change IP** prefers a different one when the folder has more than one.
* **A specific file** — the launcher always uses that file, shown on the
  button and saved as `select=<file>` in `settings.ini`.

While OpenCode is running, **Config** stays enabled as long as the active
route is WireGuard: choosing a file applies it to the live tunnel immediately,
without restarting the app (see
[Switch WireGuard config without restarting the app](#switch-wireguard-config-without-restarting-the-app)).

The picker is a themed popup like the route picker; the list is read from the
folder each time it opens, so new files appear without restarting. Each entry
shows its detected routed block (for example `2001:db8::/32`) in a
dimmed column to the right of the file name. Files that still contain a
`PASTE_...` placeholder are marked `(template)` and skipped by random selection
while a real config exists.

### Import a provider config

The bottom row of the Config menu is **+ Import config...**. It opens the
provider-aware import dialog. The menu still opens when the folder is empty, so
the importer is always reachable.

Choose a provider:

* **UnioHost** — paste the whole config, or use **...** to load a `.conf`.
  UnioHost advertises its routed block in a comment or `PostUp`, so the block
  field can stay empty and is detected automatically.
* **Route64** — paste the whole config and the dedicated `/56` block the
  provider gave you. Route64 configs only carry a `/64` Address, so the block
  is not in the config itself.
* **Custom** — paste the whole config and the routed block above it. **...**
  loads a config file into the paste box; for Custom the loaded file name is
  also used as the default config name.

The file name defaults to `config1.conf`, `config2.conf`, ... where `N` is the
next free number, regardless of the selected provider. Edit it in the dialog before
importing. The importer writes the config into the `wireguard` folder, asking
before overwriting an existing file, saves the block to `[wireguard.blocks]`,
and selects the imported config.

The block is detected in this order:

1. an explicit `# opencode-block = <prefix>` line;
2. a `PostUp`/`PostDown` route (the same parser used at runtime);
3. a provider comment on a line that mentions IPv6, the provider name, a
   routed block, a subnet or a pool — for example UnioHost's
   `#   IPv6 : 2001:db8::/32`;
4. a broad scan of the whole config text, including comments, bare lines,
   unknown keys and `PreUp`/`PreDown`/`PostUp`/`PostDown` scripts. Known
   WireGuard values such as `AllowedIPs`, `DNS`, keys and `Endpoint` are
   skipped; `Address` is scanned but its `/64` and `/128` entries are rejected
   as non-rotatable, as are default routes (`::/0`, `::/1`, `8000::/1`,
   `0.0.0.0/0`);
5. if nothing is found, the importer asks for the block. Leave it empty to
   import anyway: the launcher then uses the config's own `Address` entries
   as-is and keeps unique-address rotation off for that config.

A manually entered or weakly detected block is written into the copied config as
`# opencode-block = ...` when the runtime parser would not otherwise find it,
and is also stored in `settings.ini`, so it survives a settings reset.

Each config can route a different prefix. The launcher reads the routed block
from that config's own `PostUp`/`PostDown` route commands, for example:

```ini
PostUp = ip -6 route add unreachable 2001:db8::/32
```

The runtime `PostUp`/`PostDown` parser requires the prefix to contain one of the
config's Interface `Address` entries, so a default route or an unrelated network
in `PostUp` is ignored. Only `route add/replace/change/del` commands are
inspected, so `ip addr change ...` and firewall rules are not mistaken for a
routed pool. The widest matching prefix wins (a `/56` wins over a `/64` or
`/128` host route). The detected block is saved to `settings.ini`:

```ini
[wireguard.blocks]
config1.conf=2001:db8::/32
config2.conf=2001:db8:1::/48
config3.conf=2001:db8:2::/48
config4.conf=2001:db8:3::/48
```

so `config1.conf` and `config2.conf` rotate inside their own routed prefix
instead of a shared `[wireguard] randomize` value. `randomize` remains a
fallback for configs that do not carry a block. The same applies when a provider
gives each config a dedicated block: it is stored even though the Interface
`Address` is only a `/64` and lies outside that prefix.

If a provider uses a route command the parser does not understand, add an
explicit directive to that config:

```ini
# opencode-block = 2001:db8::/32
```

`opencode-pool`, `routed-block` and `wireguard-block` are accepted as aliases.

An Interface `Address` is **only a hint**. It proves which address the peer
assigned, not that the provider routes the whole prefix. When no
`PostUp`/`PostDown` block or directive is found, the launcher warns in the log,
leaves the config address as-is, and writes a placeholder to `settings.ini`:

```ini
[wireguard]
randomize=PASTE_YOUR_ROUTED_PREFIX
```

Replace the placeholder with the prefix your provider actually routes (for
example `2001:db8::/32`), or add the `# opencode-block` line above.
The placeholder is removed automatically once every config has a real block.
With a single config the detected block is also mirrored to `randomize` for
compatibility with the old layout.

`OPENCODE_WIREGUARD_CONFIG` and an absolute `[wireguard] config` path are
explicit overrides; when either is set, random selection is bypassed.

## Change IP without restarting the app

The app is launched once with the local proxy on a fixed port (the Chromium
switch for desktop, the environment block for CLI). **Change IP** keeps that
port and replaces only what listens behind it:

| Active route | What Change IP does |
| --- | --- |
| WireGuard IPv4/IPv6 | stops wireproxy and starts a new one on the same local port; in random mode it also switches to another config when one is available; the address is re-rolled inside the routed block |
| Cloudflare IPv4/IPv6 | renews the WARP identity on port 40000 |
| Bring your own proxy | swaps the upstream behind the local relay (the relay keeps its port) |

While an app is running, the launcher performs this **automatically every 10
minutes**. It is the same rebuild as pressing **Change IP** — the app is never
restarted — and a manual **Change IP** restarts the 10-minute window. The
schedule pauses while a setup run, Stop, or an open route/config menu is in
progress.

When the config has no rotatable block (or the block is a single `/64`) and
random mode has only one usable config, the address stays the same, so the log
and status describe the action as a **Reconnect** rather than a new IP. The
button itself is still **Change IP**.

The panel's **PUBLIC IP** value is refreshed after the swap. If the swap fails,
press **Start** to rebuild the connection.

### Switch WireGuard config without restarting the app

The same mechanism works for the config picker. On a WireGuard route, **Config**
is not disabled once the app is up; picking a file (or **Random**)
rebuilds only `wireproxy` on the existing local ports and leaves OpenCode
untouched:

* the app keeps its local proxy on the same port and the PAC server keeps
  running, so it never notices the swap;
* the status shows **Applying WireGuard config...** while the new tunnel is set
  up, then **Running.**; the chosen file is saved to `settings.ini` as usual;
* **Random** deliberately excludes the config that was active before the switch,
  so it really rotates instead of re-picking the same file;
* if the new config cannot start, the launcher reports
  `WireGuard config change failed and the tunnel is down.` and asks you to pick
  another config, or press **Stop** and then **Start**.

Route changes still wait for a Stop, because a different provider cannot reuse
the running tunnel's shape.

## Local network traffic (LAN hosts, MCP servers)

Every route is a local egress proxy, and the launcher passes it to the app as
`HTTP_PROXY`/`HTTPS_PROXY`/`ALL_PROXY`. Without a bypass, a request to a LAN
address such as `10.1.1.108` is handed to the tunnel instead of the host and
comes back as `405` or `403` (in the log:
`Error POSTing to endpoint: wireproxy: HTTP/1.1 405 Method Not Allowed`).

The launcher therefore detects the machine's own IPv4 subnets at every launch
and adds their hosts to the child app's `NO_PROXY`, so LAN services (an MCP
server on a VM, a NAS, a dev box) are reached directly. No configuration is
needed; it follows whatever network the machine is on, including VPN and
VMware adapters.

Why the hosts are enumerated instead of using a CIDR: clients match `NO_PROXY`
by host name only. `10.1.1.0/24`, `10.1.1.0` and `10.1.1.*` are all ignored,
while `10.1.1.108` matches. Each subnet is therefore expanded into concrete
hosts (up to 254 per adapter, so a `/16` is covered at its local `/24`).

For hosts outside those subnets, add them to `[general] no_proxy`:

```ini
[general]
no_proxy=172.16.5.20,nas.example.lan
```

The value is read at launch, so restart the launcher and press **Start** again
after editing it.

## Desktop updates and single instance

The desktop app updates itself in place: it quits with exit code `0`, installs
the staged build, and starts a new process with the same command line. The
launcher treats that as a restart rather than a close. It adopts the new
process and keeps the tunnel and the PAC server running, so the updated app
comes back already proxied. Only when no instance appears within 15 seconds
does it report `OpenCode exited`.

The launcher also allows one instance per Windows session. Starting a second
copy — including one from a different folder — brings the running window to the
front instead of creating a second tunnel. Two instances would each own a
tunnel and a PAC server, and closing either one would kill the proxy the other
was using.

## Unique IPv6 `/64` or unique IPv4 address

WireGuard rotates its address on every start and every **Change IP** whenever
the active config provides a routable block; there is no toggle. The rules are:

* **WireGuard IPv6:** the address is generated inside the config's routed block,
  which must be **wider than `/64`** — for example a `/56` from
  `PostUp`/`PostDown`, an `# opencode-block` directive, a saved
  `[wireguard.blocks]` entry, or `[wireguard] randomize`. The generated `/64` is
  tracked so two runs in the same UTC day do not share it.
* **WireGuard IPv4:** the complete IPv4 address is generated inside a routed
  subnet from `PostUp`/`PostDown` (for example `10.0.0.0/24`), an
  `# opencode-block` directive, a saved block, or `[wireguard] randomize`. An
  Interface Address alone is not used.
* **Cloudflare WARP and BYOP:** these routes manage their own addressing and are
  not affected.

When the active config has no rotatable block (or IPv6 only offers a single
`/64`), the launcher passes the selected family's Interface `Address` entries
through **exactly as written** (entries for the other family are dropped as
usual). It does not randomise host bits, and logs a warning so the missing block
is visible.

When a block is available:

1. a random address inside the block is generated,
2. for IPv6 its `/64` is compared with the blocks already used today (UTC),
3. for IPv4 the complete address is compared with the addresses already used
   today (UTC),
4. the new key is recorded.

State is kept next to the launcher so the portable folder carries its own
history:

```text
wireguard-used-64.txt
wireguard-used-ip.txt
```

On the first start after upgrading, existing files from the old
`%LOCALAPPDATA%\OpenCodeLauncher` folder are imported once.

Entries from previous UTC days are dropped when the file is read, so both sets
reset at 00:00 UTC. If every address in the block has already been used today,
the launcher reuses one instead of failing, and says so in the log.

## Activity log

Every line is timestamped, secrets are redacted (`PrivateKey`, `PresharedKey`,
passwords, `user:pass@` in proxy URLs), and the text is:

* painted directly on the panel console, exactly like the original launcher,
* appended immediately to `log\latest.log` next to the executable.

On startup the previous session's log is renamed to
`log\YYYY-MM-DD_HH-MM-SS.log` (using its last-write time), then a fresh
`latest.log` is created. Archives are never deleted, so the folder becomes a
session history. The console scrolls with the mouse wheel or by dragging the
slim themed scrollbar, and it follows new lines only while you are already at
the bottom. Scrolling up leaves the view where it is, so new lines do not move
what you are reading. The console is painted text, not a text field: use
`log\latest.log` when you need to copy or search the full log.

Verbose logging is on by default. It records every decision and state change:
the launcher's own command line, PID, elevation state and working directory;
every panel status transition and busy toggle; every external command line
(`warp-cli`, `sc.exe`, `tar.exe`, Tailscale, the elevated MSI installer) with
its PID, exit code, elapsed time, timeout and output size; settings and
detected paths; route/config selection and fallback; transport cleanup;
WireGuard config normalisation plus the generated wireproxy config (secrets
redacted); chosen local ports; the wireproxy command, working directory,
creation flags, job assignment and handshake polls; public-IP and proxy-egress
requests; BYOP list/testing/relay lifecycle; PAC requests and responses; the
full desktop command line, environment summary and job assignment; UI button
actions; and the full shutdown cleanup. Private keys, passwords and proxy
credentials are still redacted. Set `verbose=false` under `[general]` to keep
only the short user-facing summary.

Verbose lines are prefixed for scanning: `>` for a step, `+` for success, `!`
for a warning and `x` for a failure. Status transitions appear as
`> Status: ...`; external commands appear as
`> Exec (hidden, timeout N ms): ...` followed by the PID, exit code, elapsed
time and captured output size. The generated WireGuard config is printed with
`PrivateKey`/`PresharedKey` replaced by `***`.

## Build

```bat
build.bat
```

Requires Visual Studio with **Desktop development with C++**.

1. If `bin\wireproxy\wireproxy.exe` already exists it is used as-is (no Go
   needed).
2. Otherwise `wireproxy.exe` is built from `third_party\wireproxy`, or from
   `..\opencode-by-harmonyxbt-source\third_party\wireproxy` when this folder has
   no local copy, downloading a pinned Go toolchain once if needed.
3. MSBuild embeds it into the launcher.

Output:

```text
bin\x64\Release\OpenCodeLauncher.exe
```

The executable is self-contained: no console font, no separate `wireproxy.exe`
in the release folder, no npm/Node requirement.

## Runtime files

Next to the executable:

| File | Purpose |
| --- | --- |
| `wireguard\*.conf` | One or more WireGuard configs; random selection or the Config picker chooses one |
| `wireguard.conf` | Legacy single config, used only when the `wireguard` folder has no `.conf` files |
| `settings.ini` | Saved app mode, `exePath`/`cliPath`, `route`, `verbose`, `select`, per-config routed blocks, BYOP settings |
| `log\latest.log` | Full activity log for the current session |
| `log\YYYY-MM-DD_HH-MM-SS.log` | Archived log from an earlier session |
| `wireguard-used-64.txt` | IPv6 /64 blocks already used today (UTC) |
| `wireguard-used-ip.txt` | IPv4 addresses already used today (UTC) |
| `runtime\wireproxy.conf` | Generated WireGuard proxy config for the current run |
| `runtime\wireproxy.exe` | Extracted from the embedded resource while running |

The `runtime` files are removed when the launcher closes normally. The
used-address files live next to the executable, so copying the whole folder
carries the history with it.

## settings.ini

```ini
[general]
app=desktop
exePath=C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe
cliPath=C:\Users\me\AppData\Local\Microsoft\WinGet\Packages\Anomaly.OpenCode_...\opencode.exe
route=wireguard-ipv6
verbose=true

[wireguard]
select=random
; randomize=2001:db8::/32   ; optional manual fallback
; randomize=PASTE_YOUR_ROUTED_PREFIX ; written when no block was detected

[wireguard.blocks]
config1.conf=2001:db8::/32
config2.conf=2001:db8:1::/48
config3.conf=2001:db8:2::/48
config4.conf=2001:db8:3::/48

[byop]
proxy=
list=https://raw.githubusercontent.com/proxifly/free-proxy-list/main/proxies/all/data.txt
```

`app` accepts `desktop` (default) or `cli`. It is written when the toolbar
button changes mode and again after a successful launch, so it always matches
the app that actually ran. `cliPath` caches the last detected CLI executable.

`select` accepts `random` (default) or a file name in the `wireguard` folder,
such as `config2.conf`. It is written automatically when you pick a config in
the UI.

`[wireguard.blocks]` is written automatically from each config's
`PostUp`/`PostDown` route, `# opencode-block` directive, or the dedicated block
supplied during import. It is keyed by the config file name and keeps one routed
prefix per config. If a config has no detected block and no block was supplied
during import, the launcher logs a warning, uses the config's own `Address`
entries as-is, and writes the `randomize=PASTE_YOUR_ROUTED_PREFIX` placeholder
under `[wireguard]`. Unique-address rotation stays off until a block is added.

`route` accepts `cloudflare-ipv4`, `cloudflare-ipv6`, `wireguard-ipv4`,
`wireguard-ipv6` and `byop`. The legacy values `wireguard`, `cloudflare` and
`warp` are still understood.

`verbose` accepts `true`/`false` (default `true`). When enabled, the activity
log explains every setup step, command, decision, and cleanup action.

Four optional keys tune diagnostics and are only read from the file (the UI does
not write them):

* `log_level` — `trace`, `debug`, `info`, `warn`, `error`, `fatal` or `off` for
  the log file;
* `panel_log_level` — minimum level shown in the activity panel;
* `log_format` — `structured` (default) or `legacy`;
* `leak_check` — `true` makes the egress check also look for leaks.

See [docs/logging.md](docs/logging.md) for the full schema and samples.

There is no uniqueness toggle: when a rotatable block exists it is always used.
The legacy `unique`/`unique64` keys are ignored and no longer written.

`randomize` is an optional manual fallback for configs without a detected
block. A value containing `PASTE_` is a placeholder and is ignored.

`exePath` and `cliPath` cache the last detected desktop/CLI executables; both
are saved with the next settings update for the selected mode.

### Bring your own proxy

* With `[byop] proxy=` set (for example `socks5://user:pass@host:1080`), that
  upstream is used and verified.
* With `proxy` empty, the list at `[byop] list` is downloaded, shuffled, and up
  to 160 candidates are tested in parallel; the first that accepts a `CONNECT`
  tunnel wins. Each handshake is bounded (socket timeouts plus a 30-second probe
  cap), so a silent proxy cannot leave the launcher stuck on `Setting up...`.
* Supported schemes: `http`, `https` (treated as a plain HTTP `CONNECT` proxy),
  `socks5` (with optional username/password) and `socks4`.

After the relay starts, the launcher verifies real HTTPS egress **through the
relay** (the direct fallback is disabled for BYOP). If the chosen upstream only
accepts `CONNECT` but carries no traffic, one alternate upstream is tried. Setup
then fails with a clear log line instead of launching OpenCode into a
permanently stuck `Initializing` window. **Change IP** verifies the replacement
upstream the same way.

The local relay keeps its port for the whole session, which is what makes
**Change IP** possible without restarting the app.

### Rotating inside a routed block

The routed block is detected from the active config in this order:

1. an explicit `# opencode-block = <prefix>` directive;
2. a route prefix in `PostUp`/`PostDown` such as:

   ```ini
   PostUp = ip -6 route add unreachable 2001:db8::/32
   ```

   The prefix must contain one of the config's Interface `Address` entries;
   unrelated routes and default routes are ignored;
3. a saved `[wireguard.blocks]` entry from an earlier run;
4. the legacy `[wireguard] randomize` value.

An Interface `Address` is only a hint and never enables rotation by itself.
That lets each config rotate inside its own provider-advertised prefix without
assuming that the whole address prefix is routed. For IPv6 the prefix is
usually a `/56`; for IPv4 it is a subnet such as `10.0.0.0/24`.

If none of those sources exists, the launcher warns in the log, uses the config
address as-is, and adds the `randomize=PASTE_YOUR_ROUTED_PREFIX` placeholder to
`settings.ini` so you can supply the prefix manually.

For IPv6 the generated address is placed first in the `Address` list, which
makes it the source address for all tunnel traffic. Every other `Address` entry
is left untouched, so a transport address such as
`2001:db8:119::2/64` keeps working.

For IPv4 the generated address replaces the config address inside the same
subnet and is placed first for the same reason.

A native `wg-quick` config works unchanged: `PostUp`/`PostDown` lines are
passed through and ignored by the userspace proxy (the launcher only reads
their routed prefixes for unique-address rotation).

Because the userspace proxy resolves hostnames inside the tunnel, a config with
no DNS line would have no resolver. In that case the launcher adds
`2606:4700:4700::1111` for an IPv6 route or `1.1.1.1` for an IPv4 route. A DNS
line already in the config is kept as-is (other-family entries are dropped).

## Launching the app

`Start` runs the pipeline, then launches whichever app the toolbar's
**`App: Desktop` / `App: CLI`** button selects.

### Desktop

```text
OpenCode.exe --proxy-server="http://127.0.0.1:<port>"
             --proxy-bypass-list="127.0.0.1;localhost;[::1];::1;0.0.0.0;*.local"
```

### CLI

```text
opencode.exe
```

The CLI is started in a **new console** (`CREATE_NEW_CONSOLE`) from
`%USERPROFILE%`, which Windows opens in the default terminal. If the detected
candidate is the npm `opencode.cmd` shim, it is run through
`cmd.exe /d /s /c` so a terminal still opens. The CLI is placed in a job object,
so **Stop** and closing the launcher end the CLI process tree and its terminal.

Both modes receive the same child environment block:

```text
HTTP_PROXY  = http://127.0.0.1:<port>
HTTPS_PROXY = http://127.0.0.1:<port>
ALL_PROXY   = http://127.0.0.1:<port>
NO_PROXY / no_proxy = localhost,127.0.0.1,0.0.0.0,::1,[::1],*.local
OPENCODE_LAUNCHER_ROUTE = wireguard-ipv6 | wireguard-ipv4 | cloudflare-ipv6 | cloudflare-ipv4 | byop
```

For the desktop, the Chromium switch covers the renderer, the updater and all
web content; the environment block covers the Node main process and the bundled
`opencode-cli.exe` it spawns. Loopback stays direct because the renderer needs
its local WebSocket to the OpenCode service.

A desktop app that is already running cannot be retro-proxied, so the launcher
refuses to start (instead of leaking direct traffic). Close `OpenCode.exe` first.

### If the app is missing

The launcher asks before installing anything:

> **OpenCode Desktop** (or **OpenCode CLI**) was not found on this PC.
>
> **Yes:** download and install it automatically now.
> **No:** cancel this launch so you can install it manually.

* **Yes (desktop):** installs `Anomaly.OpenCode.Desktop` with
  `winget --silent`, re-detects `OpenCode.exe`, and continues the same run.
* **Yes (CLI):** installs `Anomaly.OpenCode` with winget. If winget is missing
  or fails, it falls back to `npm i -g @opencode/cli@latest` when npm is
  available.
* **No:** the launch is cancelled, the tunnel is torn down, and the log records
  `x Launch failed: no OpenCode Desktop executable found.` or
  `x Launch failed: no OpenCode CLI executable found.`

The portable winget CLI package creates no Links shim; it is extracted under
`%LOCALAPPDATA%\Microsoft\WinGet\Packages\Anomaly.OpenCode_*`, which the
launcher scans directly as well.

## Finding OpenCode.exe

Search order:

1. `[general] exePath` in `settings.ini`
2. `%LOCALAPPDATA%\Programs\ai.opencode.desktop\OpenCode.exe`
3. other `%LOCALAPPDATA%\Programs\*\OpenCode.exe` folders
4. `%ProgramFiles%\ai.opencode.desktop\OpenCode.exe` and one level down
5. `%ProgramFiles(x86)%\ai.opencode.desktop\OpenCode.exe`

## Finding the OpenCode CLI

Search order:

1. `opencode.exe` on `PATH`
2. `%LOCALAPPDATA%\Microsoft\WinGet\Links\opencode.exe`
3. `%APPDATA%\npm\node_modules\@opencode\cli\bin\opencode.exe`
4. `%LOCALAPPDATA%\Microsoft\WinGet\Packages\Anomaly.OpenCode_*\opencode.exe`
5. the desktop app's bundled `resources\opencode-cli.exe`
6. `opencode.exe` or `opencode-cli.exe` beside the launcher
7. the npm shim `%APPDATA%\npm\opencode.cmd`

## Closing

Closing the launcher (after the confirmation prompt when the app or setup is
running) stops the selected app — the desktop window or the CLI process tree and
its terminal — kills the wireproxy child process, stops the BYOP relay, deletes
the generated `runtime` files, and disconnects WARP if the launcher connected it.

---

Original launcher by **harmonyxbt**
(`opencode-by-harmonyxbt-desktop-source` / `opencode-by-harmonyxbt-source`).
