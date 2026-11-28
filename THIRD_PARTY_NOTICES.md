# Third-party notices

This launcher contains **no OpenCode source code**. It is an independent
launcher that runs the official app and is **not affiliated with, endorsed by, or
supported by OpenCode**. The **only third-party repository** used by this project
is `windtf/wireproxy`; OpenCode and Cloudflare WARP are separate programs that
you install yourself. The original launcher source came from **0xharmony**, who
handed it to the maintainer. The launcher itself is MIT licensed (see `LICENSE`).

## wireproxy v1.1.3

The launcher uses **[windtf/wireproxy](https://github.com/windtf/wireproxy)**,
a userspace WireGuard proxy written in Go, as an upstream **git submodule**.

* Source: `third_party\wireproxy\` — a git submodule pinned to upstream tag
  `v1.1.3` (commit `31a9a34`). `build.bat` generates a local Go `vendor` tree on
  the first build (network required once).
* Initialise with `git submodule update --init --recursive`
* No prebuilt binary is tracked. `build.bat` compiles `bin\wireproxy\wireproxy.exe`
  from the submodule and embeds it into the launcher as a resource.
* Upstream: https://github.com/windtf/wireproxy
* License: permissive, reproduced below and in `third_party\wireproxy\LICENSE`

```text
Copyright (c) 2026 Tsz Fung Wong <im@windtfw.com>

Permission to use, copy, modify, and distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
```

Dependencies bundled inside wireproxy's `vendor` directory keep their own
LICENSE files from the upstream repository.

## Other components

* **OpenCode Desktop / CLI** — the official app, installed separately by
  winget/npm. No code from it is vendored in this repository.
* **Cloudflare WARP** — used through the official `warp-cli`, installed only if
  you choose a Cloudflare route.
* **Original launcher source** — from **0xharmony** (legacy repository names
  `opencode-by-harmonyxbt-source` and `opencode-by-harmonyxbt-desktop-source`),
  handed to the maintainer and modified into this launcher. 0xharmony does not
  maintain or endorse this fork.
