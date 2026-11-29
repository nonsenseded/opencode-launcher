# Troubleshooting

Start with the **STATUS** line and the **ACTIVITY** panel. Almost every failure
also writes a detailed line to `log\latest.log`; secrets are redacted, so the log
is safe to inspect.

## Common symptoms

| Symptom | Cause | Fix |
| --- | --- | --- |
| Windows says "Windows protected your PC" | The executable is not code-signed | **More info → Run anyway**, or build it yourself from source. |
| Antivirus blocks the launcher | Tunnel/proxy behaviour looks suspicious | Verify the source, then add an exclusion for the launcher folder. |
| `OpenCode Desktop is not installed` | Desktop executable not found | Accept the winget install prompt, install it manually from `https://opencode.ai/download`, or set `exePath`. |
| `OpenCode CLI is not installed` | CLI not found | Accept the winget install prompt; winget falls back to `npm i -g @opencode/cli@latest`. |
| Launcher refuses to start: desktop already running | A running desktop instance cannot be retro-proxied | Close `OpenCode.exe`, then press **Start**. |
| Starting a second launcher only focuses the first | Single instance per Windows session, by design | Use the existing window. |
| BYOP stuck on `Setting up...` | Older builds could wait forever on a silent proxy | This build bounds handshakes and caps probing at 30 s. Update, then check the log for the precise upstream failure. |
| `The configured upstream did not accept a CONNECT tunnel.` | Proxy is dead, refuses CONNECT, or credentials are wrong | Check host/port/auth; test with `curl -x http://host:port https://api.ipify.org`. |
| `None of the tested proxies accepted a CONNECT tunnel.` | The public list had no usable proxy | Try again, supply `[byop] proxy=...`, or use another route. |
| `The BYOP relay could not reach the internet.` | Upstream accepts CONNECT but carries no traffic | Choose a different upstream. The launcher already tries one alternate. |
| WireGuard handshake timeout | Provider endpoint blocked, UDP filtered, or bad keys | Try another config, check the endpoint with your provider, or use Cloudflare/BYOP. |
| `No routed IPv6 block advertised in ...` | Config has no rotatable prefix | Add `PostUp` route, `# opencode-block = <prefix>`, or fill `[wireguard] randomize`. See [WireGuard](WireGuard.md#routed-blocks). |
| `randomize=PASTE_YOUR_ROUTED_PREFIX` in settings | Placeholder, ignored | Replace it with your provider's routed prefix or add the directive. |
| **Change IP** reports `Reconnect` | No rotatable block, or only one config | Expected. Add a wider block / more configs for real rotation. |
| `WireGuard config change failed and the tunnel is down.` | New config could not start | Pick another config, or **Stop** then **Start**. |
| LAN or MCP endpoint returns `405` / `403` | Request went through the tunnel | Confirm the host is in the auto-detected `NO_PROXY`; otherwise add `[general] no_proxy=host`. See [Local Network](Local-Network.md). |
| CLI console opens then closes immediately | CLI exited | Check the terminal output; reinstall the CLI via winget/npm. |
| `OpenCode exited` after a desktop self-update | The replacement process did not appear within 15 s | Press **Start** again; the tunnel will be rebuilt. |
| Cloudflare setup never finishes | WARP unavailable or blocked on this network | Try another route; check `warp-cli` lines in the log. |
| `Activity log is not writable (error 5)` | Log folder permissions or an antivirus lock | Restore write access to the launcher folder. The launcher keeps logging to the panel and retries. |
| Settings look wrong after editing by hand | Launcher overwrote them while running | Close the launcher, edit `settings.ini`, then reopen. |

## Understanding status markers

Verbose log lines use prefixes:

| Marker | Meaning |
| --- | --- |
| `>` | A step is starting |
| `+` | Step succeeded |
| `!` | Warning |
| `x` | Failure |
| `~` | Debug / trace detail |

Status changes appear as `Status: ...`. See [Logging](Logging.md).

## Reset without losing configs

1. Close the launcher.
2. Rename `settings.ini` to `settings.ini.bak`.
3. Reopen and press **Start**.

WireGuard configs, `wireguard-used-*.txt` and logs are untouched. To fully reset
address history, delete the two `wireguard-used-*.txt` files while the launcher
is closed.

## Built-in self-test

The executable includes offline checks for log parsing, redaction, rotation and
fallback:

```bat
OpenCodeLauncher.exe --self-test
```

It writes only to a temp directory and prints `RESULT: all logging self-tests
passed` when healthy.

## Reporting a problem

Include:

1. the launcher version (from the log header or file properties);
2. the selected route and app mode;
3. the tail of `log\latest.log` around the failure;
4. what you expected and what happened.

Do **not** share your WireGuard configs: they contain private keys. The log
redacts keys and proxy credentials, but check it before posting.

> Reminder: this project is heavily vibecoded. Expect rough edges, and prefer
> building from source or reviewing the relevant `src\*.inc` fragment before
> relying on it in a critical workflow.
