# Widescreen startup movies

Development builds after 0.15.0 can play the id Software, Raven Software
and Bethesda movies in 1080p with their Quake 4 soundtracks. You can also
choose the original Activision ending.

## Turn on the movies

Launch openQ4 with `+set com_skipLogoVideos 0`. Press **Esc** to skip the
current movie. To go straight to the menu again, use `+set com_skipLogoVideos 1`.

openQ4 plays the retail version of any clip you haven't remastered yet.
If you join a pure multiplayer server after watching the widescreen movies,
the game may restart to load the server's approved files.

## Build the 1080p versions

The movies come from your own copy of Quake 4. The tool reads the original
PK4s and leaves them untouched. Allow about 160 MB for the four movies.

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

## What changes on screen

The tool restores the compressed source footage and reframes the 4:3 shots
for 16:9. It follows the action, cropping some of the top and bottom where
there's room and pulling back to keep the logos in view. Some of the original
compression remains visible. On other screen shapes, openQ4 adds black bars
to preserve the picture's proportions.

Each AVI contains 1920 × 1080 Motion JPEG at 30 frames per second and
44.1 kHz stereo PCM. If a frame takes too long to draw, openQ4 can jump
straight to the frame that matches the sound. You only need FFmpeg to build
the movies. The game uses its own JPEG decoder and sound mixer for playback.
