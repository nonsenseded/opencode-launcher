# Logging

Every action is written twice: to the **ACTIVITY** panel and to
`log\latest.log` next to the executable. Both use the same text, so the panel is
for watching and the file is for searching and sharing.

## Verbosity

`verbose=true` is the default under `[general]`. It records:

* panel status transitions and busy changes;
* settings and detected app paths;
* route and config selection, fallbacks and cleanup;
* every external command (`warp-cli`, `sc.exe`, `tar.exe`, installers) with PID,
  exit code, elapsed time, timeout and captured output size;
* WireGuard config normalisation and the generated wireproxy config (secrets
  redacted);
* chosen local ports, wireproxy command and handshake polls;
* public-IP and egress requests;
* BYOP list testing, relay lifecycle and egress verification;
* PAC requests; the desktop command line, environment summary and job
  assignment;
* UI button actions and shutdown cleanup.

Set `[general] verbose=false` for only the short user-facing summary.

For finer control, these file-only keys are available:

```ini
[general]
log_level=debug          ; trace|debug|info|warn|error|fatal|off (file)
panel_log_level=info     ; minimum level shown in the panel
log_format=structured    ; structured (default) | legacy
leak_check=false         ; true adds leak detection to the egress check
```

## Markers and levels

Levels are `TRACE`, `DEBUG`, `INFO`, `WARN`, `ERROR`, `FATAL` and `OFF`.

| Marker | Level | Meaning |
| --- | --- | --- |
| `>` | INFO | A step is starting / status change |
| `+` | INFO | Step succeeded |
| `!` | WARN | Warning |
| `x` | ERROR | Failure |
| `~` | DEBUG | Detail line |

Example:

```text
2026-11-28T08:17:43.423+07:00 [INFO ] + [s=dff446] [pipeline.SetupByop] [run=r1] BYOP egress: 198.51.100.7 · Example City, XX
```

Lines carry a session id (`s=...`), thread id, module and (during a run) a run id
and operation scope, so one session can be followed end to end.

## Redaction

The launcher replaces sensitive values with `***`:

* WireGuard `PrivateKey` and `PresharedKey`;
* passwords and tokens in URLs;
* `user:pass@` credentials in proxy URLs.

Public keys are left intact because they are safe and useful for debugging.

## Files and rotation

* `log\latest.log` — current session.
* `log\YYYY-MM-DD_HH-MM-SS.log` — previous session's log, archived at startup.
* `log\launcher-*.log` — created when `latest.log` reaches 10 MB. The five newest
  rotation archives are kept; the per-session archives are not pruned.

If the log cannot be opened (for example, permissions), the launcher falls back
to the panel and retries every 30 seconds.

## Full developer reference

The repository contains `docs\logging.md`, with the complete key schema,
function-to-line map, sample sessions and the self-test contract:

[docs/logging.md (GitLab)](https://gitlab.com/boredcommunity/opencode-launcher/-/blob/main/docs/logging.md) · [docs/logging.md (GitHub)](https://github.com/nonsenseded/opencode-launcher/blob/main/docs/logging.md)

## Self-test

```bat
OpenCodeLauncher.exe --self-test
```

Checks redaction, level parsing, line markers, timestamp shape, file creation,
rotation and five-file pruning, and the unwritable-log fallback. It uses a temp
directory and prints one `PASS`/`FAIL` line per check, ending with
`RESULT: all logging self-tests passed`.

## See also

* [Files and Folders](Files-and-Folders.md)
* [Troubleshooting](Troubleshooting.md)
