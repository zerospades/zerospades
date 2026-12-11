#!/usr/bin/env python3
#
# Copyright (c) 2026 Fran6nd, ZeroSpades developers.
#
# This file is part of ZeroSpades, a fork of OpenSpades.
#
# ZeroSpades is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# ZeroSpades is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with ZeroSpades.  If not, see <http://www.gnu.org/licenses/>.

"""
Checks the images the model editor's Render tool makes, by running the game.

The editor lifts a model off its background from two still images of it (see
`SceneDefinition::stillImage` and `LiftSubject`). This opens a model in the
editor through the game's own `--debug-tools` options, has it make an image
with no one at the keyboard, and checks what comes out:

  - the image: with every filter that spreads light across the screen turned
    on, the model is opaque but along its outline, where a pixel is part model
    and part nothing. A filter the still images did not leave out shows as the
    background through the model.

  - the view: the frame of the editor's view drawn just after the image is the
    one drawn just before it. Making the image changes how the renderer is set
    (the fog is put out of the model's reach), and what it does not put back
    shows in the next frame. The model is seen from far for this one, where
    the fog shows on it, and with all that changes from frame to frame by
    itself turned off, so that the two frames are the same to the pixel.

The game opens a window for each, and plays no sound. What it saves for the
checks, under its own Screenshots/, is removed once they have all passed, and
left to look at if one fails. Needs Pillow.

Exits 0 if all checks pass, 1 if any fails, 2 if the game could not be run as
asked.
"""

import argparse
import os
import re
import subprocess
import sys

try:
    from PIL import Image, ImageChops, ImageFilter
except ImportError:
    sys.exit("This needs Pillow: python3 -m pip install Pillow")

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

DEFAULT_BINARIES = (
    "build/bin/ZeroSpades.app/Contents/MacOS/ZeroSpades",
    "build/bin/zerospades",
    "build/bin/ZeroSpades",
    "build/bin/ZeroSpades.exe",
)
DEFAULT_MODEL = "Resources/Models/MapObjects/Intel.kv6"

# What every run is started with: no sound, a window, and screenshots that keep
# every pixel as it was drawn.
BASE_CVARS = ("s_audioDriver=null", "r_fullscreen=0", "cg_screenshotFormat=png")

# The filters that spread light across the screen or carry it from frame to
# frame: all that a still image has to leave out.
SPREADING_CVARS = (
    "r_bloom=1",
    "r_fxaa=1",
    "r_temporalAA=1",
    "r_sharpen=1",
    "r_depthOfField=1",
    "r_lensFlare=1",
    "r_scaleFilter=2",
)

# A view whose frames differ by nothing but what is done to it: no grain that
# is drawn anew each frame, no jitter, and neither an exposure nor a tint that
# goes on settling from one frame to the next.
STEADY_CVARS = ("r_bloom=0", "r_temporalAA=0", "r_hdr=0", "r_colorCorrection=0")

# Far enough for the fog to show on the model (see `EditorCamera`: from here
# on the model is a quarter of the way to where the fog ends).
FAR_DISTANCE = 250

# Seconds given to the game to open the editor, let its view settle and make
# the image, before it quits.
RUN_SECONDS = 6


class RunFailed(Exception):
    pass


# The files the game saved for the checks, removed once they have all passed.
saved = []


def run_game(binary, model, cvars, options):
    """Runs the game on `model` and returns what it logged."""
    command = [binary, "--debug-tools"]
    for cvar in BASE_CVARS + tuple(cvars):
        command += ["--override-cvar", cvar]
    command += list(options)
    command += ["--screenshot-quit", str(RUN_SECONDS), "--open", model]
    try:
        done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=RUN_SECONDS + 60)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise RunFailed("could not run %s: %s" % (binary, error))
    log = done.stdout.decode("utf-8", "replace").replace("\r", "")
    if done.returncode != 0:
        raise RunFailed("the game exited with %d:\n%s" % (done.returncode, log[-2000:]))
    # The screenshot it takes as it quits is nothing the checks look at.
    saved_file(log, "Screenshot taken before quitting")
    return log


def saved_file(log, what):
    """The file the log says was saved as `what`, opened from where the game
    writes its files."""
    match = re.search(re.escape(what) + r": (\S+)", log)
    if not match:
        raise RunFailed("the game did not report \"%s\"; it logged:\n%s" % (what, log[-2000:]))
    name = match.group(1)
    roots = re.findall(r"Directory File System Initialized: (.+) \(Read/Write\)", log)
    for root in roots:
        path = os.path.join(root, name)
        if os.path.exists(path):
            saved.append(path)
            return path
    raise RunFailed("%s is in none of %s" % (name, roots))


def check_image(binary, model):
    """The model is opaque but along its outline, whatever filters are on."""
    log = run_game(binary, model, SPREADING_CVARS, ["--editor-render", "transparent"])
    path = saved_file(log, "Editor render saved")
    alpha = Image.open(path).convert("RGBA").getchannel("A")
    histogram = alpha.histogram()
    nothing, opaque, partial = histogram[0], histogram[255], sum(histogram[1:255])
    if nothing == 0 or opaque == 0:
        return False, "%s: no model told from its background (%d clear, %d opaque pixels)" % (
            path, nothing, opaque)

    # A pixel that is part model and part nothing touches one that is nothing.
    beside_nothing = alpha.point(lambda a: 255 if a == 0 else 0).filter(ImageFilter.MaxFilter(3))
    is_partial = alpha.point(lambda a: 255 if 0 < a < 255 else 0)
    inside = ImageChops.multiply(is_partial, beside_nothing.point(lambda a: 255 - a))
    stray = sum(inside.histogram()[1:])
    detail = "%s: %d opaque pixels, %d partly so, %d of those not on the outline" % (
        path, opaque, partial, stray)
    return stray == 0, detail


def check_view(binary, model):
    """The frame after the image is the frame before it."""
    log = run_game(binary, model, STEADY_CVARS,
                   ["--editor-distance", str(FAR_DISTANCE), "--editor-render", "transparent",
                    "--editor-render-frames"])
    image = Image.open(saved_file(log, "Editor render saved")).convert("RGBA")
    before_path = saved_file(log, "Editor frame before the render saved")
    after_path = saved_file(log, "Editor frame after the render saved")
    before = Image.open(before_path).convert("RGB")
    after = Image.open(after_path).convert("RGB")
    if not (before.size == after.size == image.size):
        raise RunFailed("the frames and the image differ in size")

    # Where the model is, which is where the fog shows, and clear of the status
    # line, which says of the second frame that an image was made.
    box = image.getchannel("A").getbbox()
    if box is None:
        raise RunFailed("the image shows no model")
    difference = ImageChops.difference(before.crop(box), after.crop(box))
    worst = max(high for low, high in difference.getextrema())
    changed = sum(difference.convert("L").point(lambda d: 255 if d else 0).histogram()[1:])
    detail = "%s and %s: over the model %s, %d pixels differ, by up to %d" % (
        os.path.basename(before_path), os.path.basename(after_path), box, changed, worst)
    return changed == 0, detail


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--binary", help="the game (default: the one built under build/bin)")
    parser.add_argument("--model", default=os.path.join(REPO, DEFAULT_MODEL),
                        help="the KV6 model to open (default: %s)" % DEFAULT_MODEL)
    parser.add_argument("--keep", action="store_true",
                        help="keep the images and screenshots the game saved, which are "
                             "removed otherwise once every check has passed")
    args = parser.parse_args()

    binary = args.binary
    if not binary:
        found = [path for path in (os.path.join(REPO, b) for b in DEFAULT_BINARIES)
                 if os.path.isfile(path)]
        if not found:
            sys.exit("No game under build/bin; give one with --binary")
        binary = found[0]
    model = os.path.abspath(args.model)
    if not os.path.isfile(model):
        print("No such model: %s" % model, file=sys.stderr)
        return 2

    checks = (
        ("image: the model is opaque but along its outline", check_image),
        ("view: the frame after the image is the frame before it", check_view),
    )
    failed = False
    for name, check in checks:
        try:
            passed, detail = check(binary, model)
        except RunFailed as error:
            print("ERROR %s\n      %s" % (name, error), file=sys.stderr)
            return 2
        print("%s  %s\n      %s" % ("ok  " if passed else "FAIL", name, detail))
        failed = failed or not passed
    if not failed and not args.keep:
        for path in saved:
            os.remove(path)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
