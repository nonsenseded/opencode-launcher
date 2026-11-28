# Settings Reference

Settings live in `settings.ini` **next to the executable**. Keeping the file
beside the launcher is what makes the install portable: copy the whole folder and
your choices, configs and history come with it.

> Close the launcher before editing the file by hand. The UI writes the same keys
> while it runs and can overwrite your changes.

## Example

```ini
[general]
app=desktop
exePath=C:\Users\me\AppData\Local\Programs\ai.opencode.desktop\OpenCode.exe
cliPath=C:\Users\me\AppData\Roaming\npm\node_modules\@opencode\cli\bin\opencode.exe
route=wireguard-ipv6
verbose=true

[wireguard]
select=random
; randomize=2001:db8::/32        ; optional manual fallback
; randomize=PASTE_YOUR_ROUTED_PREFIX ; placeholder written when no block was found

[wireguard.blocks]
config1.conf=2001:db8::/32
config2.conf=2001:db8:1::/48

[byop]
proxy=
list=https://raw.githubusercontent.com/proxifly/free-proxy-list/main/proxies/all/data.txt
```

## `[general]`

| Key | Values | Who writes it | Meaning |
| --- | --- | --- | --- |
| `app` | `desktop` (default), `cli` | UI + every successful launch | Which OpenCode front end to start. A stale `cli` falls back to Desktop when the CLI is missing or a desktop is already running. |
| `exePath` | absolute path | UI | Cached desktop executable. |
| `cliPath` | absolute path | UI | Cached CLI executable. |
| `route` | `wireguard-ipv6` (default), `wireguard-ipv4`, `cloudflare-ipv6`, `cloudflare-ipv4`, `byop` | UI | Route used on the next **Start**. Legacy `wireguard`, `cloudflare`, `warp` are understood. |
| `verbose` | `true` (default), `false` | UI / manual | Verbose diagnostics in the log. |
| `no_proxy` | comma-separated hosts | manual | Extra hosts bypassed by the child app, in addition to auto-detected LAN hosts. See [Local Network](Local-Network.md). |

These diagnostic keys are **file-only** (the UI does not write them):

| Key | Values | Meaning |
| --- | --- | --- |
| `log_level` | `trace`, `debug`, `info`, `warn`, `error`, `fatal`, `off` | Minimum level written to the log file. |
| `panel_log_level` | same levels | Minimum level shown in the activity panel. |
| `log_format` | `structured` (default), `legacy` | Log line format. |
| `leak_check` | `true`, `false` | Also look for leaks during the egress check. |

See [Logging](Logging.md) and `docs/logging.md` in the repository for the full
schema and sample lines.

## `[wireguard]`

| Key | Meaning |
| --- | --- |
| `select` | `random` (default) or a file name in the `wireguard` folder, e.g. `config2.conf`. Written by the Config picker. |
| `config` | Optional **absolute** config path override. Bypasses random selection. |
| `randomize` | Optional routed prefix used as a fallback when a config has no detected block. A value containing `PASTE_` is a placeholder and is ignored. |

The environment variable `OPENCODE_WIREGUARD_CONFIG` is an alternative override
and also bypasses random selection.

## `[wireguard.blocks]`

One entry per config file name, keyed by the file name:

```ini
[wireguard.blocks]
config1.conf=2001:db8::/32
config2.conf=2001:db8:1::/48
```

Written automatically from `PostUp`/`PostDown`, the `# opencode-block` directive,
or the block supplied during import. See
[WireGuard → Routed blocks](WireGuard.md#routed-blocks).

> **Heavily recommended:** these prefixes should be **wider than `/64` for IPv6**
> — **`/56` or broader is highly recommended** (`/48` or `/32` is even better) —
> and **wider than `/32` for IPv4**. The IP rotating mechanism re-rolls the
> address inside the prefix; a narrower block leaves no room to rotate.

## `[byop]`

| Key | Meaning |
| --- | --- |
| `proxy` | Explicit upstream, e.g. `http://user:pass@host:8080`, `socks5://host:1080`. When set, the list is not used. |
| `list` | URL of a proxy list used when `proxy` is empty. The default is the proxifly free-proxy list. |

See [Bring Your Own Proxy](Bring-Your-Own-Proxy.md).

## Legacy and ignored keys

* `unique`, `unique64` — ignored. Address rotation is always on when a
  rotatable block exists.
* `route=wireguard`, `cloudflare`, `warp` — accepted and mapped to the current
  names.
* `randomize=PASTE_YOUR_ROUTED_PREFIX` — placeholder, not a real block.

## Reset to defaults

Close the launcher, rename `settings.ini` to `settings.ini.bak` and start it
again. The launcher will recreate the file with Desktop as the default app and
WireGuard IPv6 as the default route. Logs, WireGuard configs and address history
are untouched.

## See also

* [Files and Folders](Files-and-Folders.md)
* [App Modes](App-Modes.md)
* [Local Network](Local-Network.md)
