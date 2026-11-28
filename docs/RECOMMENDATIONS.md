# Recommendations before going public

These are suggestions for the maintainer, not requirements. The launcher works
as-is; these items would make a public release easier to trust and maintain.

1. **Add CI with a Windows runner.** Run `build.bat /nopause` followed by
   `OpenCodeLauncher.exe --self-test` on merge requests and on tags. Cache
   `tools\go` and the wireproxy `vendor` tree so builds stay fast. The build has
   already been verified manually from a plain clone, a submodule clone, and a
   source archive.

2. **Publish a checksum file with every release.** The notes already carry the
   SHA-256 of `OpenCodeLauncher.exe`; also attach a `SHA256SUMS.txt` (and, if
   you can, a detached signature or an OV code-signing certificate). That would
   let users drop the "unsigned executable" warning in the README.

3. **Add `CHANGELOG.md`, `SECURITY.md` and `CONTRIBUTING.md`.** Release notes
   currently live only on the GitLab release page. A changelog in the repo, a
   private disclosure contact for proxy/key-handling bugs, and short
   contribution rules make public bug reports easier to triage.

4. **Write a short threat model.** This app handles proxy credentials and
   WireGuard private keys and launches external programs. A `docs/THREAT_MODEL.md`
   explaining what is trusted (official OpenCode, warp-cli, wireproxy) and what
   is not (public proxy lists) would set expectations honestly.

5. **Automate dependency updates.** Enable a bot for the `windtf/wireproxy`
   submodule and its Go modules, but keep the pinned Go SHA-256 check in
   `build.bat` and review updates manually — the toolchain is downloaded at
   build time.

6. **Aim for reproducible builds.** MSVC embeds timestamps/PDB paths, so two
   builds of the same commit produce different hashes. Consider `/brepro`,
   stable resource timestamps, and documenting the exact VS version if you want
   users to be able to reproduce the release hash byte-for-byte.

7. **Grow tests beyond `--self-test`.** The 23 offline checks cover log parsing,
   redaction and rotation. Add unit tests for settings/WireGuard block parsing
   and a smoke test that starts wireproxy on a loopback port; network routes
   can stay manual.

8. **Keep the single source of truth for docs.** Documentation now lives in
   `docs/wiki/` in this repo; the GitLab wiki is only a pointer. Edit docs in
   merge requests alongside code so they cannot drift. A simple link-check in CI
   would catch renamed pages.

9. **Keep the legal lines visible.** MIT license in `LICENSE`, attribution to
   **0xharmony** for the handed-over source, "not affiliated with OpenCode",
   "no OpenCode code here", and "only third-party repo is wireproxy" are now in
   README, `THIRD_PARTY_NOTICES.md` and `docs/wiki/Credits-and-Disclaimer.md`.
   Repeat them on the public project description and any future release notes.
