#!/usr/bin/env python3
"""Build personal 1080p startup movies from a Quake 4 installation."""

from __future__ import annotations

import argparse
from functools import lru_cache
import math
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

import cv2 as cv
import numpy as np


ROOT = Path(__file__).resolve().parents[2]
FPS, RATE = 30, 44100
WIDTH, HEIGHT = 1920, 1080
# Source pack numbers matter. Later versions of atvi_logo.roq contain only black.
# Output stem, video pack, video stem, sound pack, sound stem, original frame count.
MOVIES = (
    ("idlogo", 12, "idlogo", 10, "id_logo", 376),
    ("raven_logo", 12, "raven_logo_320k", 10, "raven_logo", 505),
    ("bethsoft_logo", 25, "bethsoft_logo", 25, "bethsoft_logo", 150),
    ("atvi_logo", 12, "atvi_logo", 10, "atvi_logo", 312),
)


def ease(frame, start, end):
    t = max(0, min(1, (frame - start) / (end - start)))
    return t * t * (3 - 2 * t)


def framing(name, frame):
    """Visible source height and optical centre in the 512-line, 4:3 masters."""
    if name == "idlogo":
        # Follow the stamp down the sphere, then pull back through the flare.
        reveal = ease(frame, 292, 306)
        return 384 + 128 * reveal, 256 + 51 * ease(frame, 225, 279) * (1 - reveal)
    if name == "raven_logo":
        # Follow the pupil. Widen on white before the badge comes to rest,
        # then close in as it dissolves. The final wordmark has its own shot.
        if frame >= 410:
            return 452, 256
        badge = ease(frame, 244, 264) - ease(frame, 321, 358)
        return 384 + 124 * badge, 256 + 64 * (ease(frame, 48, 76) - ease(frame, 76, 94))
    return 384, 256


@lru_cache(maxsize=1)
def stamp_track():
    """Read the same camera track the client uses for retail playback."""
    path = ROOT / "src/framework/StartupLogoTrack.inc"
    rows = [np.fromstring(line.strip("{ },\t"), sep=",") for line in path.read_text().splitlines()
            if line.startswith("{")]
    return np.column_stack((np.stack(rows), np.ones(len(rows)))).reshape(-1, 3, 3)


def extend_stamp(image, wide, frame):
    # Borrow the curved metal from an earlier view of the same shot. Only
    # the overlap is feathered. Preserve the hot stamp as it crosses the edge.
    track = stamp_track()
    transform = track[min(frame - 293, len(track) - 1)].copy()
    pad = 88
    transform[:, 2] -= pad * transform[:, 0]
    plate = cv.warpPerspective(wide, transform, (512 + 2 * pad, 512),
                               flags=cv.INTER_CUBIC | cv.WARP_INVERSE_MAP)
    plate = cv.convertScaleAbs(plate, alpha=np.clip((341 - frame) / 24, 0, 1))
    for src, dest in ((image, plate), (image[:, ::-1], plate[:, ::-1])):
        strip = src[:, :55]
        hot = np.clip((strip[:, :, 2].astype(np.float32) - strip[:, :, 0] - 50) / 95, 0, 1)
        u = np.minimum(1, np.arange(55, dtype=np.float32) / (55 - 45 * hot))
        weight = (u * u * (3 - 2 * u))[:, :, None]
        overlap = dest[:, pad:pad + 55]
        overlap[:] = np.rint(strip * weight + overlap * (1 - weight))
    plate[:, pad + 55:-pad - 55] = image[:, 55:-55]
    return plate


def reframe(image, name, frame, wide=None):
    if name == "bethsoft_logo":
        # This master is already 16:9. Repair the grey top and left scanlines.
        image[0] = image[1]
        image[:, 0] = image[:, 1]
        return cv.resize(image, (WIDTH, HEIGHT), interpolation=cv.INTER_CUBIC)
    height, centre = framing(name, frame)
    if name == "idlogo" and frame >= 293:
        image = extend_stamp(image, wide, frame)
    # 512 square samples originally filled a 4:3 screen. One source pixel
    # is 4/3 as wide as it is tall. Retain fractional motion through each zoom.
    scale = HEIGHT / height
    sx = scale * 4 / 3
    transform = np.array([[sx, 0, (WIDTH - 1) / 2 - (image.shape[1] - 1) * .5 * sx],
                          [0, scale, (HEIGHT - 1) / 2 - (centre - .5) * scale]])
    return cv.warpAffine(image, transform, (WIDTH, HEIGHT), flags=cv.INTER_CUBIC,
                         borderMode=cv.BORDER_REPLICATE)


def ink_edges(grey, strength, white=255):
    # Smooth the stair steps before steepening the contour. Working relative
    # to the card's current white level also preserves the fade to black.
    if not strength or white < 8:
        return grey
    t = np.minimum(1, np.arange(256) / white)
    smooth = t * t * (3 - 2 * t)
    smooth = smooth * smooth * (3 - 2 * smooth)
    curve = np.rint((1 - strength) * np.arange(256) + strength * white * smooth)
    return cv.LUT(cv.GaussianBlur(grey, (9, 9), 1.55), curve.astype(np.uint8))


def smooth_contours(y):
    """Reduce stair steps on the metalwork, feathers and iris in the RoQs."""
    # The dominant gradient over a few blocks gives the local edge normal.
    # Sample along the tangent, with less weight at corners and in texture.
    source = cv.GaussianBlur(y, (5, 5), .85)
    dx = cv.Sobel(source, cv.CV_32F, 1, 0, scale=.125)
    dy = cv.Sobel(source, cv.CV_32F, 0, 1, scale=.125)

    def local(a):
        return cv.GaussianBlur(a, (11, 11), 1.8)

    a = local(dx * dx - dy * dy)
    b = local(2 * dx * dy)
    energy = local(dx * dx + dy * dy)
    nx, ny = cv.polarToCart(None, cv.phase(a, b) * .5)
    u = np.arange(y.shape[1], dtype=np.float32)
    v = np.arange(y.shape[0], dtype=np.float32)[:, None]

    def pair(distance):
        left = cv.remap(y, u - distance * ny, v + distance * nx, cv.INTER_CUBIC, borderMode=cv.BORDER_REFLECT)
        right = cv.remap(y, u + distance * ny, v - distance * nx, cv.INTER_CUBIC, borderMode=cv.BORDER_REFLECT)
        return left.astype(np.float32) + right

    weight = .78 * cv.magnitude(a, b) / (energy + 8)
    along = pair(1) * .36 + pair(1.9) * .14
    return cv.convertScaleAbs(y * (1 - weight) + along * weight)


def restore(image, name, frame, wide=None):
    # RoQ groups colour in small blocks. Filter colour more than brightness,
    # keeping the etched metal and fine feather detail out of the smoothing pass.
    y, cr, cb = cv.split(cv.cvtColor(image, cv.COLOR_BGR2YCrCb))
    if name == "idlogo" or (name == "raven_logo" and frame < 410):
        y = smooth_contours(cv.bilateralFilter(y, 5, 10, 1.4))
    else:
        y = cv.bilateralFilter(y, 5, 8, 1.3)
    cr = cv.bilateralFilter(cr, 5, 16, 1.6)
    cb = cv.bilateralFilter(cb, 5, 16, 1.6)
    # Limit the edge boost to the source neighbourhood to avoid halos.
    detail = cv.addWeighted(y, 1.48, cv.GaussianBlur(y, (5, 5), .95), -.48, 0)
    y = np.clip(detail, cv.erode(y, None), cv.dilate(y, None))
    if name == "bethsoft_logo":
        grey = ink_edges(reframe(y, name, frame), ease(frame, 104, 120))
        return cv.cvtColor(grey, cv.COLOR_GRAY2BGR)
    if name == "raven_logo" and 249 <= frame <= 355:
        strength = ease(frame, 249, 263) - ease(frame, 322, 355)
        grey = ink_edges(reframe(y, name, frame), strength)
        return cv.cvtColor(grey, cv.COLOR_GRAY2BGR)
    if name == "raven_logo" and frame >= 437:
        grey = ink_edges(reframe(y, name, frame), .93 * ease(frame, 437, 467))
        return cv.cvtColor(grey, cv.COLOR_GRAY2BGR)
    if name == "atvi_logo" and frame >= 208:
        # Remove the last chroma fringe after the blue streaks die away.
        grey = ink_edges(reframe(y, name, frame), ease(frame, 208, 227), int(np.percentile(y, 97)))
        return cv.cvtColor(grey, cv.COLOR_GRAY2BGR)
    return reframe(cv.cvtColor(cv.merge((y, cr, cb)), cv.COLOR_YCrCb2BGR), name, frame, wide)


def bethesda_detail(original, reference, index):
    # BFG's opening 150 frames carry the same animation in 1280x360
    # anamorphic video. Keep Q4's timing, luminance and stereo mix. Only
    # borrow spatial detail, and reject a different cut before publishing.
    ok, image = reference.read()
    if not ok or image.shape[:2] != (360, 1280):
        raise ValueError("Expected DOOM 3 BFG Edition's original loadvideo.bik")
    grey = cv.cvtColor(image, cv.COLOR_BGR2GRAY)
    low = cv.resize(grey, (512, 288), interpolation=cv.INTER_AREA)
    delta = cv.cvtColor(original, cv.COLOR_BGR2GRAY).astype(np.float32) - low
    if np.mean(abs(delta)) > 7:
        raise ValueError(f"Bethesda reference does not match frame {index}")
    correction = cv.resize(cv.GaussianBlur(delta, (9, 9), 2), (1280, 360))
    restored = np.clip(grey + correction, 0, 255).astype(np.uint8)
    return cv.cvtColor(restored, cv.COLOR_GRAY2BGR)


def soundtrack(ffmpeg, ogg, name, frames):
    raw = subprocess.check_output([ffmpeg, "-v", "error", "-i", ogg, "-ac", "2",
                                   "-ar", str(RATE), "-f", "f32le", "-"])
    samples = np.frombuffer(raw, dtype="<f4").reshape(-1, 2)
    # Reserve a little headroom for overs in the Vorbis decode. One gain for
    # both channels and the whole movie preserves the mix and stereo image.
    gain = min(1., .97 / max(.01, float(np.max(np.abs(samples)))))
    pcm = samples * gain
    if name == "atvi_logo":
        # This track ends abruptly with a small amount of signal left.
        pcm[-882:] *= np.linspace(1, 0, 882)[:, None]
    per_frame = RATE // FPS
    frames = max(frames, math.ceil(len(samples) / per_frame))
    padded = np.zeros((frames * per_frame, 2), dtype="<i2")
    padded[:len(pcm)] = np.rint(pcm * 32767)
    return padded, frames


def extract(base, pack, member, dest):
    archive = base / f"pak{pack:03}.pk4"
    with zipfile.ZipFile(archive) as pk4:
        data = pk4.read(member)
    path = dest / Path(member).name
    path.write_bytes(data)
    return path


def build(ffmpeg, base, output, movie, work, bfg):
    name, video_pack, source, sound_pack, audio, count = movie
    roq = extract(base, video_pack, f"video/{source}.roq", work)
    ogg = extract(base, sound_pack, f"sound/cinematics/bumpers/{audio}.ogg", work)
    pcm, total = soundtrack(ffmpeg, ogg, name, count)
    sound = work / "sound.raw"
    pcm.tofile(sound)
    print(f"{name}   {total} frames   {total / FPS:.2f} s", flush=True)
    capture = cv.VideoCapture(str(roq), cv.CAP_FFMPEG)
    wide = None
    reference = cv.VideoCapture(str(bfg), cv.CAP_FFMPEG) if bfg and name == "bethsoft_logo" else None
    # Replace an earlier build only when both decoding and muxing succeeded.
    with tempfile.TemporaryDirectory(dir=output) as staging:
        target = Path(staging) / (name + ".avi")
        command = [ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "bgr24",
                   "-s", f"{WIDTH}x{HEIGHT}", "-r", str(FPS), "-i", "-",
                   "-f", "s16le", "-ar", str(RATE), "-ac", "2", "-i", sound,
                   "-map", "0:v", "-map", "1:a", "-c:v", "mjpeg", "-q:v", "2",
                   "-pix_fmt", "yuvj444p", "-c:a", "copy", target]
        try:
            with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
                for index in range(total):
                    if index < count:
                        ok, image = capture.read()
                        if not ok:
                            raise ValueError(f"Could not decode {roq.name} frame {index}")
                        if reference is not None:
                            image = bethesda_detail(image, reference, index)
                        if name == "idlogo" and index == 288:
                            wide = image
                        picture = restore(image, name, index, wide)
                    frame = picture
                    if name == "raven_logo" and index >= count:
                        # The last two seconds of room tone outlive the RoQ.
                        frame = cv.convertScaleAbs(picture, alpha=1 - ease(index, count, total - 4))
                    encoder.stdin.write(memoryview(frame))
                encoder.stdin.close()
                if encoder.wait():
                    raise RuntimeError(f"Could not encode {target.name}")
        finally:
            capture.release()
            if reference is not None:
                reference.release()
        target.replace(output / target.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("q4base", type=Path, help="retail q4base directory containing pak012.pk4")
    parser.add_argument("--output", type=Path, default=ROOT / ".home/baseoq4/video/remastered")
    parser.add_argument("--ffmpeg", default=shutil.which("ffmpeg"))
    parser.add_argument("--only", choices=[movie[0] for movie in MOVIES])
    parser.add_argument("--bfg", type=Path, help="optional DOOM 3 BFG Edition base/video/loadvideo.bik for Bethesda detail")
    args = parser.parse_args()
    if not args.ffmpeg:
        import imageio_ffmpeg
        args.ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
    cv.setNumThreads(4)
    args.output.mkdir(parents=True, exist_ok=True)
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp") as work:
        for movie in MOVIES:
            if movie[0] == "bethsoft_logo" and not args.only and not (args.q4base / "pak025.pk4").is_file():
                print("No pak025.pk4 found. Skipping Bethesda. Use com_originalPublisherLogo 1 for Activision.")
                continue
            if not args.only or args.only == movie[0]:
                build(args.ffmpeg, args.q4base, args.output, movie, Path(work), args.bfg)
    print(f"Movies saved in {args.output.resolve()}")


if __name__ == "__main__":
    main()
