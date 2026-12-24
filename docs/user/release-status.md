# Latest release and matching documentation

[Download the latest stable release](https://github.com/openQ4/openQ4/releases/latest). **0.16.0, the Horde Edition**, includes important multiplayer security fixes. Update players and servers together before playing online. See the [release notes](../dev/releases/v0.16.0.md) for changes since 0.15.0.

**0.14.0 (tag `v0.14.000`) was withdrawn because it was broken.** Don't install it. Its tag and [historical notes](../dev/releases/v0.14.000.md) remain only so old builds can be reproduced. Everything it introduced is in 0.14.1 and later, with fixes.

## Installing or upgrading to 0.16.0

Download the complete package for your system from the [0.16.0 release page](https://github.com/openQ4/openQ4/releases/tag/v0.16.0):

- **Windows x64:** installer or ZIP. **Windows ARM64** (experimental): installer or ZIP.
- **Linux x64:** AppImage or archive; the archive also holds the Steam Deck launcher. **Linux ARM64** (preview): AppImage or archive.
- **macOS** (preview, Apple Silicon): two unsigned archives, OpenGL and Metal bridge.
- **Android** (experimental): an ARM64 APK.

### Upgrade checklist

- **Keep your Quake 4 installation.** openQ4 still needs the original game data. The [getting started guide](getting-started.md) covers installation and game detection.
- **Updating from 0.15.0 on Windows or Linux?** Choose **Updates** on the title screen if you use the Windows ZIP, the default Windows installer folder or the Linux archive. For other packages, download the new version and install it in a fresh folder.
- **Keep your saves and bindings.** They carry over. If a server changed your settings unexpectedly, back up `openQ4Config.cfg` outside the game folder before starting 0.16.0. The game will create a clean configuration.
- **Match client and server versions.** 0.16.0 uses protocol 2.43. It cannot join 0.15.0 servers, which use 2.42. You can still watch demos from 0.15.0 and 0.14.1.

## Returning to an older release

The [release archive](https://github.com/openQ4/openQ4/releases) keeps previous versions for reference. Older versions lack the multiplayer fixes in 0.16.0. Use a separate folder for each version and back up your saves before going back. The [0.15.0 guides](https://github.com/openQ4/openQ4/tree/v0.15.0/docs/user) describe the previous release.

## Guides for the available release

These guides match 0.16.0.

- [Horde](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/horde.md)
- [Getting started and system requirements](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/getting-started.md)
- [Multiplayer guide](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/multiplayer.md)
- [Client settings](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/client-settings.md)
- [Display and renderer settings](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/display-settings.md)
- [Controls](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/input-settings.md)
- [Virtual reality](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/vr.md)
- [Campaigns and The Awakening](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/campaigns.md)
- [Steam Deck](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/steam-deck.md)
- [Android setup](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/android-setup.md)
- [Server setup](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/user/server-setup.md)
- [Save compatibility policy](https://github.com/openQ4/openQ4/blob/v0.16.0/docs/dev/savegame-compatibility-policy.md)
- [0.16.0 release notes](../dev/releases/v0.16.0.md)

## The guides in this folder

Guides on the main branch follow development. See the [roadmap](../dev/roadmap.md) for planned work and the [development change record](../dev/releases/unreleased.md) for changes since the last release.
