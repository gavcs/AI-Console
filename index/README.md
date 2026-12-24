# QwO's plugin index

`plugins.json` is the index QwO looks in by default (**Settings → Plugins →
Browse plugins…**), at
`https://raw.githubusercontent.com/gavcs/QwO/main/index/plugins.json`.

Each plugin lists its versions; each version says where to download its
archive and the archive's SHA-256. QwO installs a download only if its SHA-256
is the one listed, and only after its install page, like any plugin. A plugin
being listed means its listed versions were reviewed before they were added;
QwO trusts an index no further than that.

## Listing a plugin, or a new version

Open a pull request that adds it to `plugins.json`:

```json
{"id": "owner.name", "name": "…", "description": "…", "author": "…", "license": "MIT",
 "source": "https://github.com/owner/repo", "reviewed": "YYYY-MM-DD",
 "versions": [{"version": "1.2.0", "api": "0.2", "app": ">=0.1.0",
               "url": "https://github.com/owner/repo/archive/refs/tags/v1.2.0.tar.gz",
               "sha256": "…", "size": 12345}]}
```

- `url`: an archive that doesn't change: a tag's archive (as above) or a
  release's asset. Its top folder (or the archive itself) holds `plugin.json`.
- `sha256` and `size`: of that archive (`shasum -a 256`, `stat -f %z`).
- Newest version first is tidy, but QwO sorts them.
- Check the plugin first: `python3 -m aiconsole_plugin check <folder>` (with
  QwO's `sdk/python` on `PYTHONPATH`), and `--probes` for a sandbox.

Anyone can run an index of their own: QwO takes any number (Browse plugins…
→ Indexes…), https or a file on the Mac.
