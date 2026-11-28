# WireGuard

The launcher runs the userspace **[wireproxy](https://github.com/windtf/wireproxy)**
client (version `v1.1.3`, included as a git submodule at
`third_party\wireproxy`). No TUN driver, WireGuard service or admin rights are
required.

## Config folder

Put one or more `.conf` files next to the executable:

```text
OpenCodeLauncher.exe
wireguard\
  config1.conf
  config2.conf
  config3.conf
  ...
```

The `wireguard` folder is the primary source and takes precedence over the
legacy single-file locations. If the folder has no `.conf` files, the launcher
still reads:

* `wireguard.conf`
* `wg.conf`

so existing installs keep working. Native `wg-quick` configs work unchanged.

## Choosing a config

**Config** on the toolbar controls selection:

* **Random** (default) — each **Start** picks a usable `.conf` at random, and
  **Change IP** prefers a different file when more than one is available.
* **A specific file** — always use that file. The button shows the name and
  `settings.ini` stores `select=<file>`.

The picker is rebuilt from the folder every time it opens, so new files appear
without restarting. Each row shows the detected routed block in a dimmed column.
A file that still contains a `PASTE_...` placeholder is marked **(template)** and
is skipped by random selection while a real config exists.

While OpenCode is running on a WireGuard route, **Config** stays enabled:
picking a file rebuilds only `wireproxy` on the same local ports, and OpenCode
does not notice. See
[Switch WireGuard config without restarting the app](#switch-wireguard-config-without-restarting-the-app).

## Import a provider config

**Config → + Import config...** opens the provider-aware dialog. It is reachable
even when the folder is empty.

| Provider | What to paste | Block field |
| --- | --- | --- |
| **UnioHost** | The whole config | Usually leave empty; the block is detected from comments or `PostUp` |
| **Route64** | The whole config **and** the dedicated `/56` block | Required: Route64 configs only carry a `/64` Address |
| **Custom** | The whole config and the routed block | Optional, but recommended |

**...** loads a `.conf` into the paste box. For Custom, the loaded file name is
also used as the default config name.

The file name defaults to `config1.conf`, `config2.conf`, ... (next free number)
for every provider. Edit it before importing. The importer:

1. writes the config into the `wireguard` folder, asking before overwriting;
2. saves the block under `[wireguard.blocks]`;
3. selects the imported config.

### How the block is detected

1. an explicit `# opencode-block = <prefix>` line;
2. a `PostUp`/`PostDown` route (the same parser used at runtime);
3. a provider comment on a line that mentions IPv6, the provider name, a routed
   block, a subnet or a pool — for example
   `#   IPv6 : 2001:db8::/32`;
4. a broad scan of the whole text, including comments, bare lines, unknown keys
   and `PreUp`/`PreDown`/`PostUp`/`PostDown` scripts. Known WireGuard values
   (`AllowedIPs`, `DNS`, keys, `Endpoint`) are skipped. `Address` is scanned, but
   its `/64` and `/128` entries are rejected as non-rotatable, as are default
   routes;
5. if nothing is found, the dialog asks for the block. Leave it empty to import
   anyway — the launcher then uses the config's own `Address` entries as-is and
   keeps rotation off for that config.

A manually entered or weakly detected block is written into the copied config as
`# opencode-block = ...` when the runtime parser would not otherwise find it,
and is also stored in `settings.ini` so it survives a settings reset.

## Routed blocks

A routed block is the prefix your provider actually routes to you. It enables
address rotation. At runtime the launcher checks, in order:

> **Heavily recommended:** use IPv6 routed blocks **wider than `/64`** — a
> **`/56` or broader prefix is highly recommended** (`/48` or `/32` is even
> better) — and IPv4 blocks **wider than `/32`** (e.g. `/24`, `/16`). The
> rotation mechanism re-rolls the address inside that prefix; `/64`-narrow IPv6
> or `/32` IPv4 entries leave it no room to change IPs. This applies to
> `opencode-block`, `PostUp` routes and any prefixes you add.

1. an explicit directive in the config:

   ```ini
   # opencode-block = 2001:db8::/32
   ```

   Aliases: `opencode-pool`, `routed-block`, `wireguard-block`.

2. a route prefix in `PostUp`/`PostDown`:

   ```ini
   PostUp = ip -6 route add unreachable 2001:db8::/32
   ```

   Rules:
   * only `route add/replace/change/del` commands are inspected, so
     `ip addr change ...` and firewall rules are not mistaken for a pool;
   * the prefix must contain one of the config's Interface `Address` entries;
   * default routes and unrelated networks are ignored;
   * the widest matching prefix wins (a `/56` beats a `/64` or `/128`).

3. a saved `[wireguard.blocks]` entry from an earlier run;
4. the legacy `[wireguard] randomize` value.

An Interface `Address` is **only a hint**. It proves the address assigned by the
peer, not that the whole prefix is routed. It never enables rotation by itself.

If no block is found, the launcher:

* warns in the log;
* uses the config's own `Address` entries as-is (no host-bit randomisation);
* writes a placeholder to `settings.ini`:

  ```ini
  [wireguard]
  randomize=PASTE_YOUR_ROUTED_PREFIX
  ```

Replace the placeholder with the real prefix, or add the directive above. The
placeholder is removed automatically once every config has a real block.

Each config can use a different prefix:

```ini
[wireguard.blocks]
config1.conf=2001:db8::/32
config2.conf=2001:db8:1::/48
config3.conf=2001:db8:2::/48
```

## Unique addressing

Rotation is **always on** when a rotatable block exists. There is no toggle, and
the legacy `unique`/`unique64` keys are ignored.

| Route | Rule |
| --- | --- |
| WireGuard IPv6 | The address is generated inside a block **wider than `/64`**; the generated `/64` is tracked per UTC day |
| WireGuard IPv4 | The full address is generated inside a routed subnet (for example `10.0.0.0/24`); the address is tracked per UTC day |
| Cloudflare WARP | Manages its own addressing |
| BYOP | The upstream manages its own addressing |

When a block is available:

1. a random address inside the block is generated;
2. for IPv6 its `/64` is compared with blocks already used today (UTC);
3. for IPv4 the complete address is compared with addresses used today;
4. the new key is recorded.

History lives next to the executable:

```text
wireguard-used-64.txt
wireguard-used-ip.txt
```

Entries from previous UTC days are dropped when the file is read, so both sets
reset at 00:00 UTC. If every address in a block has been used today, the launcher
reuses one instead of failing and says so in the log.

On the first start after upgrading, files from the old
`%LOCALAPPDATA%\OpenCodeLauncher` folder are imported once.

With a single config, the detected block is also mirrored to
`[wireguard] randomize` for compatibility with the old layout.

### How the generated address is applied

* **IPv6:** the generated address is placed **first** in the Interface `Address`
  list, which makes it the source address for tunnel traffic. Every other
  `Address` entry is left untouched, so a transport address such as
  `2001:db8:119::2/64` keeps working.
* **IPv4:** the generated address replaces the config address inside the same
  subnet and is placed first for the same reason.

## Config normalisation

* The launcher keeps the selected family and drops the other family's `Address`,
  `AllowedIPs` and `DNS` entries, so an IPv6-only tunnel can still carry IPv4
  inside `::/0`.
* If the config has no DNS line, the userspace proxy would have no resolver. The
  launcher adds `2606:4700:4700::1111` for an IPv6 route or `1.1.1.1` for an IPv4
  route. An existing DNS line is kept as-is.
* `PostUp`/`PostDown` lines are passed through and ignored by the userspace
  proxy; the launcher only reads their routed prefixes.
* Private keys and pre-shared keys are redacted in the activity log.

## Overrides

These bypass random selection:

* the environment variable `OPENCODE_WIREGUARD_CONFIG` (absolute path);
* an absolute `[wireguard] config` path in `settings.ini`.

## Switch WireGuard config without restarting the app

On a WireGuard route, **Config** remains enabled while OpenCode is running:

* picking a file (or **Random**) rebuilds only `wireproxy` on the existing local
  ports;
* the app keeps its local proxy and the PAC server keeps running;
* status shows **Applying WireGuard config...** and then **Running.**;
* the chosen file is saved to `settings.ini`;
* **Random** deliberately excludes the config that was active before the switch,
  so it really rotates;
* if the new config cannot start, the launcher reports
  `WireGuard config change failed and the tunnel is down.` Pick another config,
  or press **Stop** and then **Start**.

## See also

* [Routes](Routes.md)
* [Change IP](Change-IP.md)
* [Troubleshooting](Troubleshooting.md)
* [Settings Reference](Settings-Reference.md)
