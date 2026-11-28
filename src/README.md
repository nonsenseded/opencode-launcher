# Source layout

`main.cpp` is intentionally a small orchestrator. It keeps the Win32/CRT
includes, `resource_ids.h`, and the `#pragma comment(lib, ...)` lines, then
includes the functional fragments in the exact order they appeared in the
original 12,044-line file.

Fragments use the `.inc` extension because they are **part of one translation
unit**, not independently compiled objects. That preserves the original
file-static linkage, declaration order and global initialisation order exactly,
while giving each functional area its own readable file. Do **not** add them to
`OpenCodeLauncher.vcxproj` as `ClCompile` items.

| Group | Files | What lives here |
| --- | --- | --- |
| `core/` | `shared_state.inc`, `helpers.inc`, `process.inc`, `entry_point.inc` | Globals, small helpers, subprocess execution, `wWinMain` |
| `logging/` | `logging.inc`, `log_writer.inc`, `log_levels.inc`, `self_test.inc` | Log API, writer/rotation/fallback, levels and markers, offline `--self-test` |
| `network/` | `tool_discovery.inc`, `warp.inc`, `setup.inc` | winget/npm discovery, WARP download/install/verification, route setup |
| `wireguard/` | `wireguard.inc`, `used_addresses.inc`, `routed_blocks.inc` | wireproxy control, unique-address tracking, routed-block parsing/settings |
| `byop/` | `byop.inc` | Local relay, upstream probing and verification |
| `app/` | `launch.inc`, `desktop.inc`, `service.inc`, `heartbeat.inc`, `pipeline.inc` | Launch flow, desktop process, v2 service, heartbeat, pipeline |
| `settings/` | `settings.inc` | `settings.ini` load/save and app-mode persistence |
| `ui/` | `ui_helpers.inc`, `window_proc.inc` | Painting, menus, dialogs and `WndProc` |

When changing behaviour, edit the fragment in the table above. Keep the include
order in `main.cpp` unchanged: definitions in earlier fragments are used by
later ones. Verify any change with `build.bat /nopause` and
`OpenCodeLauncher.exe --self-test`.
