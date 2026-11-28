# Third-party notices

## wireproxy v1.1.3

The launcher embeds and vendors **[windtf/wireproxy](https://github.com/windtf/wireproxy)**,
a userspace WireGuard proxy written in Go.

* Source: `third_party\wireproxy\` (unmodified upstream, including its Go
  `vendor` tree so offline builds work)
* Prebuilt binary: `bin\wireproxy\wireproxy.exe` (embedded into the launcher as a
  resource at build time)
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

* **OpenCode Desktop / CLI** — installed separately by winget/npm.
* **Cloudflare WARP** — used through the official `warp-cli`, installed only if
  you choose a Cloudflare route.
* **Original launcher** — `opencode-by-harmonyxbt-source` and
  `opencode-by-harmonyxbt-desktop-source` by harmonyxbt (see README).
