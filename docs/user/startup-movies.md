# Widescreen startup movies

Development builds after 0.15.0 play the id Software, Raven Software and
Bethesda movies in 1080p with their Quake 4 soundtracks. The game reframes
the movies from your Quake 4 installation as they play. You don't need to
download or convert anything.

## Watch or skip the movies

The movies play by default. To skip the current movie, press **Esc**,
**Space** or **Enter**, click the left mouse button, or press the
controller's confirm or back button. Each press advances one clip.

To go straight to the main menu on future launches, turn on **Settings →
Game Options → General → Skip Startup Logos** (`com_skipLogoVideos 1`).
If you upgraded and the game still goes straight to the menu, turn that
setting off (`com_skipLogoVideos 0`). Your choice is saved separately from
**Auto Skip Cinematics**, which controls campaign scenes.

## What changes on screen

The widescreen framing follows the action and pulls back to keep each
logo in view. As the glowing id stamp fills the screen, the curved metal
at the sides comes from a wider view earlier in the same shot. It fades
to black with the rest of the background. Some compression from the
original movies remains visible. On screens wider or narrower than 16:9,
openQ4 adds black bars to preserve the picture's proportions.

## Optional AVI files

For extra smoothing on fine edges or the original Activision ending, you
can build standalone movies. Each AVI includes its stereo soundtrack.
The tool reads the original PK4s and leaves them untouched. Allow about
160 MB for the four movies.

If you already made an `idlogo.avi` with blurred sides, rebuild it with
`--only idlogo` or move it out of the folder. An installed AVI takes
priority over the game's built-in framing.

From the root of the openQ4 source tree, run these commands with Python 3.10
or newer. Replace the example path with your Quake 4 `q4base` folder.

```sh
python -m pip install numpy opencv-python-headless imageio-ffmpeg
python tools/assets/remaster_logos.py "E:/SteamLibrary/steamapps/common/Quake 4/q4base"
```

The default output folder is `.home/baseoq4/video/remastered`, which the
project's VS Code launches use. For a standalone installation, type
`fs_savepath` in the game console to find your save folder. Add
`--output "YOUR_SAVE_FOLDER/baseoq4/video/remastered"` to the second command
or copy the AVI files there. Restart the game to see them.

If you join a pure multiplayer server after watching an AVI, the game
may restart to load the server's approved files.

## Choose your movies

- To play Activision after Raven, launch with `+set com_originalPublisherLogo 1`.
  This requires `atvi_logo.avi`. Use `+set com_originalPublisherLogo 0` to
  return to Bethesda.
- To rebuild just one clip, add `--only idlogo`, `--only raven_logo`,
  `--only bethsoft_logo` or `--only atvi_logo` to the Python command.
- If you own DOOM 3 BFG Edition, you can add
  `--bfg "PATH_TO_BFG/base/video/loadvideo.bik"` for more detail in the
  Bethesda animation. The tool checks each frame against Quake 4's version
  in `pak025.pk4` and keeps the Quake 4 timing and audio.

## Movie format

Each AVI contains 1920 × 1080 Motion JPEG at 30 frames per second and
44.1 kHz stereo PCM. If a frame takes too long to draw, openQ4 can jump
straight to the frame that matches the sound. You only need FFmpeg to build
the movies. The game uses its own JPEG decoder and sound mixer for playback.
