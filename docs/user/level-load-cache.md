# Level-load cache

> This guide matches the current development tree (0.16.0 candidate). In openQ4 0.15.0 the level-load cache was experimental and off by default. See [release status](release-status.md) for what each download includes.

The level-load cache makes maps load faster after your first visit. On the first
visit, openQ4 notes which files the map uses and writes one ready-processed
per-map bundle (`.oqcb`) containing its models, map geometry, collision data and
animations in your cache folder. On later visits, openQ4 mounts that bundle and
reads the map's files ahead of time to skip work it has already done.

It is **on by default** (`com_levelLoadModernization 1`). Upgrading from 0.15.0
enables it once automatically unless you start openQ4 with an explicit
`+set com_levelLoadModernization 0` override.

## Turning it on and off

To return to classic uncached loading, enter this in the console (or pass
`+set com_levelLoadModernization 0` on the command line) before loading a map:

```text
com_levelLoadModernization 0
```

In that mode no level-load cache file is read or written, whatever the other
settings below say. Enter `com_levelLoadModernization 1` to turn it back on:

- The first visit to each map loads from the game files as usual and writes its
  per-map bundle in the background once the load finishes.
- Later visits reuse the bundle only when everything that affects loading still
  matches: the same map, game mode, installed packages and mods, and the same
  load-related settings. Otherwise openQ4 quietly builds fresh copies.

## Safety and compatibility

Your installed Quake 4 and mod files always come first: openQ4 checks each file
through the normal game search rules before it uses a prepared copy, and the
normal loading code still validates and uses the result.

Every cache file and bundle entry is checked in full before it is used. A stale, truncated, corrupt, or mismatched cache is ignored, the bad file is removed where appropriate, and openQ4 loads the original instead.

Cache files are disposable. They do not replace any game assets and do not
affect joining pure servers (servers that require matching game files). On pure
servers, openQ4 never reads or writes generated level-load caches. Never copy
cache files into Quake 4's PK4 packages.

## Where the files are

By default, generated caches live in openQ4's cache folder (`fs_cachepath`),
inside the active game folder, normally `<fs_cachepath>/baseoq4/`:

```text
generated/bundles/         one per-map .oqcb bundle (models, map geometry, collision, animations)
generated/manifests/       which files each map uses (.oqpm)
```

When bundle mode is turned off (`com_levelLoadCacheBundle 0`) or
`com_levelLoadCache 0` is used for standalone animations, openQ4 falls back to
individual files:

```text
generated/models/          processed models (under fs_cachepath)
generated/worlds/          processed map geometry (under fs_cachepath)
generated/collision/       processed collision data (under fs_cachepath)
generated/animations/      processed MD5 animations (under fs_savepath)
```

So loose animation cache files, when bundle mode is off, live in `<fs_savepath>/baseoq4/generated/animations/`.

Bundle and manifest file names are hashes rather than readable names; loose
animation files keep the animation's path and end in `.banim`. Animation cache
payloads are portable: x64 and ARM64 builds use the same format. There is no
need to copy cache files between installations; a different set of packages or
settings simply builds new ones.

## Settings

Defaults:

```text
com_levelLoadModernization 1
com_levelLoadCache 1
com_levelLoadCacheBundle 1
com_levelLoadCacheWrite 1
com_levelLoadPreload 1
com_levelLoadCacheReport 0
g_useGeneratedAnimCache 1
g_writeGeneratedAnimCache 1
```

`com_levelLoadModernization` is the master switch; the others only take effect
while it is `1`. Change them before loading a map:

| Setting | What it does |
| --- | --- |
| `com_levelLoadModernization` | Master switch. `1` (default) turns on every cache part that is set to `1` below; `0` restores classic uncached loading. |
| `com_levelLoadCache` | `0` ignores the saved file lists and the per-map bundle, model, map geometry and collision caches. |
| `com_levelLoadCacheBundle` | `1` (default) consolidates each map's generated models, world, collision and animations into one `.oqcb` bundle; `0` falls back to individual cache files. |
| `com_levelLoadCacheWrite` | `0` stops new cache files and bundles being written; existing valid ones are still read. |
| `com_levelLoadPreload` | `0` stops openQ4 reading a map's files ahead of time, while still using valid bundles and generated caches. |
| `com_levelLoadCacheReport` | `1` writes per-map cache hits, misses, bytes and memory use to the log. |
| `g_useGeneratedAnimCache` | `0` ignores cached animations (both inside `.oqcb` bundles and loose `.banim` files). |
| `g_writeGeneratedAnimCache` | `0` stops new cached animations being written. |

Advanced limits on how much openQ4 reads ahead are also available:
`com_levelLoadPreloadMaxEntries`, `com_levelLoadPreloadMaxFileMB`,
`com_levelLoadPreloadMaxStagingMB`, `com_levelLoadPreloadMaxDecodeMB`,
`com_levelLoadPreloadReadChunkKB` and `com_levelLoadPreloadDecodeChunkKB`. The
defaults are deliberately modest and you should not need to change them;
raising them can increase memory use while a map loads.

## Troubleshooting

**Start the cache afresh.** Use **Settings → Game Options → General → Folders & Storage → Clear Cache**, or run `clearCache` in the console. You can also close openQ4 and delete the `generated/` folders listed above; openQ4 rebuilds what it needs from the installed game files.

**Never delete Quake 4's own files.** Only the `generated/` folders in your cache
or save folder are cache. Leave the game's `.proc`, `.cm`, model, image, sound
and animation files alone.

**A map fails to load.** Set `com_levelLoadModernization 0` and try again. If
it still fails, the cache is not the cause. When you report the problem, include
your `fs_savepath` and `fs_cachepath` and a console log: start openQ4 with
`+set logFile 2 +set logFileName logs/openq4.log`, and the log is written to
`<fs_savepath>/baseoq4/logs/openq4.log`.

**Modders editing loose files.** openQ4 recognises a changed loose file by its
path, size and date. A tool that rewrites a file but keeps both its size and its
date can slip past that check, so run `clearCache` or set `com_levelLoadCache 0`
while testing such edits. Files inside PK4s are tied to the package's checksum
and are not affected.

Developers: the cache's full design is in
[level-load cache modernization](../dev/loading-cache-modernization.md).
