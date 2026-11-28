# App Modes

OpenCode ships as two front ends. The rightmost toolbar button selects which one
the launcher starts:

| Button | Starts | Notes |
| --- | --- | --- |
| **App: Desktop** | `OpenCode.exe` | Default. Electron window, PAC + environment proxy |
| **App: CLI** | `opencode.exe` | New console, environment proxy only |

The button is disabled while the launcher is busy or the app is running, because
the proxy shape differs between the two modes.

## Desktop mode

### How it is launched

The launcher discovers the desktop executable, then starts it with:

```text
OpenCode.exe --proxy-pac-url="http://127.0.0.1:<port>/proxy.pac"
```

and the same proxy values in the child environment block. The PAC file sends
loopback and `.local` hosts direct (the renderer needs its local WebSocket to the
OpenCode service) and everything else to the local proxy.

Why both? The Chromium switch covers the renderer, web content and the updater;
the environment block covers the Node.js main process and the bundled
`opencode-cli.exe` it spawns.

### Already-running app

A desktop instance that was started **before** the launcher cannot be
retro-proxied. Instead of letting it leak direct traffic, the launcher refuses
to start and logs a message. Close `OpenCode.exe` and press **Start** again.

A desktop instance launched **by** the launcher is tracked as a child process and
is closed by **Stop** or by closing the launcher.

### Self-updates

OpenCode Desktop updates itself in place: it exits with code `0`, installs the
staged build, and starts a new process with the same command line. The launcher
treats that as a restart, adopts the new process and keeps the tunnel and the PAC
server running, so the updated app comes back already proxied.

If no new instance appears within 15 seconds, the launcher reports
`OpenCode exited` and tears the tunnel down.

### Detection order

1. `[general] exePath` in `settings.ini`
2. `%LOCALAPPDATA%\Programs\ai.opencode.desktop\OpenCode.exe`
3. another `%LOCALAPPDATA%\Programs\*\OpenCode.exe`
4. `%ProgramFiles%\ai.opencode.desktop\OpenCode.exe` (and one level down)
5. `%ProgramFiles(x86)%\ai.opencode.desktop\OpenCode.exe`

If nothing is found, the install prompt offers
`Anomaly.OpenCode.Desktop` via `winget --silent`.

## CLI mode

### How it is launched

The CLI is started in a **new console** (`CREATE_NEW_CONSOLE`) from your user
profile. Windows opens that console in the default terminal — Windows Terminal
on Windows 11.

If the detected candidate is the npm `opencode.cmd` shim, it is run through
`cmd.exe /d /s /c`, so a terminal still opens.

The CLI is placed in a job object. **Stop** and closing the launcher end the
whole CLI process tree and its terminal.

The CLI gets the proxy through `HTTP_PROXY`, `HTTPS_PROXY`, `ALL_PROXY`, `NO_PROXY`
and `OPENCODE_LAUNCHER_ROUTE`. There is no PAC server in CLI mode.

### Detection order

1. `opencode.exe` on `PATH`
2. `%LOCALAPPDATA%\Microsoft\WinGet\Links\opencode.exe`
3. `%APPDATA%\npm\node_modules\@opencode\cli\bin\opencode.exe`
4. `%LOCALAPPDATA%\Microsoft\WinGet\Packages\Anomaly.OpenCode_*\opencode.exe`
5. the desktop app's bundled `resources\opencode-cli.exe`
6. `opencode.exe` or `opencode-cli.exe` beside the launcher
7. the npm shim `%APPDATA%\npm\opencode.cmd`

The portable winget package creates no Links shim, so the launcher scans the
package folder directly as well.

If nothing is found, the install prompt offers `Anomaly.OpenCode` via winget,
falling back to `npm i -g @opencode/cli@latest` when npm is available.

## Which one should I use?

* **Desktop** if you use the graphical app. It receives the most complete proxy
  coverage (renderer, updater, Node main process and the bundled CLI).
* **CLI** if you live in a terminal or want the smallest process footprint. It
  uses the same tunnel, but without a PAC server.

## The mode is remembered

The choice is stored as `[general] app=desktop|cli` in `settings.ini`.

* Toggling the button saves the mode immediately.
* A successful launch saves the mode that actually ran, so reopening the
  launcher shows the same app even if the button was never touched.
* `desktop` is the default when the key is missing.
* If a saved `app=cli` is stale — the CLI is not installed, or a desktop
  instance is already running — the launcher falls back to Desktop and updates
  the file.

You can force a mode by editing `settings.ini`:

```ini
[general]
app=desktop
```

See [Settings Reference](Settings-Reference.md).
