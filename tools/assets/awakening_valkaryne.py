#!/usr/bin/env python3
"""Build original alloy layers for the Awakening Guardian (numpy, Pillow, OpenCV).

No input artwork. Coordinates are UV landmarks in texels on the five-surface
alpha mesh. The material adds the player's own paint and specular detail at
load time. Avoid drawing on the face, lights, flexible tubing and visor.
"""
from pathlib import Path

import cv2
import numpy as np
from PIL import Image


OUTPUT = Path(__file__).resolve().parents[2] / "content/baseoq4/pak3/models/openq4/awakening/valkaryne"
STEEL = (80, 90, 97)
SLATE = (45, 55, 62)
BONE = (134, 126, 109)
BRASS = (143, 86, 37)
RED = (99, 35, 25)
SEAM = (13, 15, 19)


class Alloy:
    def __init__(self, size=512):
        self.size = size
        self.colour = np.full((size, size, 3), (23, 27, 30), np.uint8)
        self.rng = np.random.default_rng(904)

    def panel(self, colour, points, trim=SEAM, width=3):
        path = np.array(points, np.int32)
        cv2.fillPoly(self.colour, [path], colour)
        if width:
            cv2.polylines(self.colour, [path], True, trim, width, cv2.LINE_AA)

    def line(self, colour, points, width=2):
        cv2.polylines(self.colour, [np.array(points, np.int32)], False, colour, width, cv2.LINE_AA)

    def port(self, x, y, radius, trim=BRASS):
        for scale, colour in ((1.0, SEAM), (.91, trim), (.79, STEEL), (.68, SEAM), (.57, (0, 0, 0))):
            cv2.circle(self.colour, (x, y), round(scale * radius), colour, -1, cv2.LINE_AA)

    def save(self, surface):
        # Worn bevels, stippled oxide in the recesses and fine draw marks.
        n = self.size

        def noise(scale):
            field = self.rng.standard_normal((n // scale, n // scale), dtype=np.float32)
            return cv2.resize(field, (n, n), interpolation=cv2.INTER_CUBIC)

        metal = self.colour.astype(np.float32)
        edge = cv2.Canny(self.colour, 35, 90)
        distance = cv2.distanceTransform(255 - edge, cv2.DIST_L2, 5)
        fine = noise(1)
        grain = noise(3)
        pits = noise(12)
        patina = noise(48)
        wear = np.clip(0.6 + 0.3 * grain + 0.2 * fine + 0.25 * pits - 0.28 * distance, 0, 1)
        grime = np.maximum(0, 1 - distance / 8)
        brushed = cv2.blur(fine, (12, 1))
        tone = 0.94 + .074 * patina + .052 * pits + .04 * grain + .056 * fine + .10 * brushed - .34 * grime
        metal *= tone[:, :, None]
        metal += wear[:, :, None] * np.array([106, 104, 93])
        metal += (np.maximum(0, grain + pits - 1.1) * grime)[:, :, None] * np.array([26, 10, 2])
        Image.fromarray(np.clip(metal, 0, 255).astype(np.uint8)).save(
            OUTPUT / f"{surface}_alloy.jpg", quality=94, subsampling=0)


def body():
    a = Alloy(1024)
    # Tall central crest and split temple blades, mirrored around the brow.
    a.panel(SLATE, [(452, 161), (511, 81), (546, 15), (583, 81), (642, 161),
                    (606, 258), (574, 282), (546, 243), (516, 282), (486, 258)])
    for sign in (-1, 1):
        def side(points):
            return [(546 + sign * x, y) for x, y in points]

        a.panel(BONE, side([(0, 28), (31, 95), (86, 156), (71, 174), (35, 154), (0, 135)]))
        a.line(BRASS, side([(4, 52), (23, 107), (58, 144)]), 3)
        a.panel(STEEL, side([(0, 253), (42, 224), (64, 251), (66, 292), (35, 310)]))
        a.panel(STEEL, side([(178, 67), (186, 196), (173, 340), (104, 352),
                             (98, 239), (135, 160)]))
        a.panel(RED, side([(176, 96), (170, 216), (132, 257), (111, 231)]), BRASS, 2)
        for x, y in [(190, 89), (220, 104)]:
            a.panel(BONE, side([(x, y), (x + 25, y - 17), (x + 12, 224), (x - 6, 214)]))
        a.port(546 + sign * 137, 288, 33)
        a.line(SEAM, side([(84, 343), (31, 487)]), 44)
        a.panel(SLATE, side([(0, 510), (76, 512), (146, 652), (89, 744), (0, 713)]))
        a.line(BRASS, side([(14, 539), (57, 548), (94, 612)]), 3)
    a.port(546, 224, 33)
    # Leave the original face entirely clear.
    a.panel((0, 0, 0), [(488, 288), (546, 253), (607, 288), (584, 377), (507, 377)], width=0)
    for x, y, r in [(546, 638, 84), (688, 554, 47), (691, 822, 47), (775, 490, 34), (797, 654, 32)]:
        a.port(x, y, r)
    # Insets on both pairs of hinged chest shutters. Each side shares UVs.
    a.panel(SLATE, [(832, 205), (882, 86), (916, 75), (1014, 85), (986, 160),
                    (923, 155), (861, 224)], STEEL, 3)
    a.line(BRASS, [(854, 191), (895, 101), (936, 92), (991, 99)], 3)
    a.line(RED, [(874, 179), (917, 131), (965, 128)], 11)
    a.port(920, 103, 12)
    a.panel(SLATE, [(329, 873), (396, 824), (471, 832), (462, 887), (344, 896)], STEEL, 3)
    a.line(BRASS, [(346, 875), (399, 837), (450, 843)], 3)
    a.port(439, 863, 12)
    # Belt and ribbed vanes on the back.
    a.panel(STEEL, [(8, 280), (331, 257), (330, 386), (280, 481), (190, 477),
                    (174, 450), (143, 482), (56, 482), (12, 407)])
    for x, y in [(104, 376), (254, 366)]:
        a.port(x, y, 48)
        a.line(SEAM, [(x - 6, y + 46), (x - 4, 441)], 6)
    for s in (-1, 1):
        a.panel(RED, [(180, 482), (180 + 76*s, 592), (180 + 150*s, 819),
                      (180 + 109*s, 892), (180 + 53*s, 714), (180, 637)])
        a.panel(SLATE, [(180 + s*x, y) for x, y in [(79, 610), (172, 791), (145, 846), (87, 787)]])
        for i in range(3):
            a.line(BRASS, [(180 + 94*s, 667 + i*28), (180 + 155*s, 708 + i*28)], 2)
    a.line(STEEL, [(33, 91), (116, 51), (157, 63)], 28)
    a.save("body")


def legs():
    a = Alloy()
    # Telescoping greaves. Keep the wide centre plate dark between the
    # lighter caps. The paired notches point down to the stabbing tip.
    a.panel(BONE, [(110, 14), (166, 80), (126, 117), (98, 117), (58, 80)])
    a.panel(STEEL, [(58, 81), (94, 117), (125, 117), (166, 81), (194, 117),
                    (137, 164), (88, 164), (30, 117)])
    a.panel(SLATE, [(29, 116), (88, 166), (139, 166), (194, 116), (230, 179),
                    (209, 214), (159, 267), (61, 267), (1, 196)])
    for s in (-1, 1):
        def side(points):
            return [(112 + s * x, y) for x, y in points]

        a.panel(RED, side([(2, 181), (44, 157), (33, 184), (2, 225)]), BRASS, 2)
        a.line(BONE, side([(4, 237), (30, 206)]))
        a.panel(STEEL, side([(104, 203), (79, 211), (54, 263), (17, 265), (17, 322),
                             (51, 336), (92, 310)]))
        a.port(112 + s * 85, 231, 11)
    a.panel(RED, [(67, 337), (113, 346), (158, 337), (151, 418), (74, 418)])
    a.panel(STEEL, [(73, 420), (150, 420), (111, 501)], BRASS)
    a.panel(SLATE, [(213, 311), (300, 297), (421, 376), (414, 429), (296, 492), (206, 476),
                    (240, 408)])
    a.line(BONE, [(267, 307), (306, 374), (309, 416), (274, 482)], 13)
    a.line(BRASS, [(284, 311), (319, 376), (322, 418), (291, 482)], 2)
    a.panel(STEEL, [(324, 338), (393, 373), (372, 399), (391, 424),
                    (318, 458), (333, 417), (333, 377)], SEAM, 2)
    a.line(RED, [(340, 360), (359, 398), (340, 438)], 8)
    a.port(349, 398, 10)
    for y in (369, 426):
        for x in (225, 281):
            a.port(x, y, 5)
    for x, y in [(288, 171), (363, 263)]:
        a.port(x, y, 20)
    a.save("leg")


def guns():
    a = Alloy()
    for y in (14, 126):
        for x in (13, 126):
            a.panel(STEEL, [(x, y), (x+65, y), (x+65, y+86), (x, y+86)])
            a.line(RED, [(x+3, y+61), (x+62, y+61)], 15)
            a.line(BRASS, [(x+3, y+72), (x+62, y+72)])
            for dx in (6, 59):
                a.port(x+dx, y+81, 4)
    a.panel(BONE, [(230, 26), (355, 26), (352, 70), (301, 122), (216, 116)])
    a.panel(BONE, [(372, 71), (419, 18), (495, 27), (493, 111), (372, 110)])
    a.panel(RED, [(89, 298), (181, 252), (202, 321), (187, 383), (99, 349)], STEEL, 5)
    for x in (272, 422):
        a.panel(SLATE, [(x-65, 305), (x, 257), (x+64, 305), (x+56, 370),
                        (x+8, 402), (x-57, 373)], BONE, 5)
        a.port(x, 338, 43)
    for x in (298, 399):
        a.port(x, 451, 24, STEEL)
    a.save("lowerarm")


def claws():
    a = Alloy()
    a.panel(STEEL, [(4, 42), (36, 10), (125, 31), (72, 101), (32, 223), (1, 225)])
    a.panel(RED, [(44, 200), (70, 101), (123, 39), (154, 110), (86, 131),
                  (66, 214)], BRASS, 2)
    a.panel(BONE, [(194, 246), (257, 225), (271, 206), (325, 217), (278, 338), (209, 299)])
    a.panel(STEEL, [(378, 144), (495, 157), (511, 302), (437, 332), (376, 310)])
    a.panel(BONE, [(73, 393), (111, 334), (142, 406), (208, 493), (91, 429)])
    a.line(RED, [(83, 397), (117, 413), (165, 462)], 5)
    a.line(BRASS, [(232, 365), (391, 364), (439, 394)], 5)
    for x, y, r in [(39, 87, 23), (355, 73, 48), (348, 169, 22), (406, 195, 24),
                    (177, 384, 28), (44, 469, 26)]:
        a.port(x, y, r)
    a.save("upperarm")


def sockets():
    """Small inset power cells. Leave a blackened socket when the fuse blows."""
    y, x = np.mgrid[-64:64, -64:64] + .5
    r = np.hypot(x, y)
    angle = np.arctan2(y, x)
    noise = np.random.default_rng(614).normal(0, 1, r.shape)
    glint = np.cos(angle + 2.2)
    for state, light in (("node", (255, 171, 42)), ("node_hot", (255, 40, 12)),
                         ("node_burnt", (64, 18, 6))):
        rgba = np.zeros((128, 128, 4))
        rgb = rgba[:, :, :3]
        halo = np.exp(-np.maximum(0, r-27) / 13)
        rgb[:] = light
        rgba[:, :, 3] = np.where(r < 42, 255, 144 * halo)
        rgb[r < 42] = (10, 12, 16)
        rim = (r < 39) & (r > 31)
        rgb[rim] = (105, 106, 103) + (83 * glint[rim] + 10 * noise[rim])[:, None]
        rgb[rim & (np.cos(6 * angle) > .86)] *= .27
        rgb[r < 29] = light
        rgb[(r > 20) & (r < 26)] *= .23
        rgb[r < 14] += (85, 82, 92)
        if state != "node":
            fissure = np.abs(np.sin(3 * angle + .04 * r + .22 * np.sin(r * .55))) < .19
            rgb[fissure & (r < 30)] *= .07
        if state == "node_burnt":
            rgb[r < 25] = np.array([17, 12, 12]) + 6 * noise[r < 25, None]
            rgb[rim] *= .48
            rgba[r >= 42, 3] = 0
        Image.fromarray(np.clip(rgba, 0, 255).astype(np.uint8)).save(OUTPUT / (state + ".tga"))


if __name__ == "__main__":
    OUTPUT.mkdir(parents=True, exist_ok=True)
    body()
    legs()
    guns()
    claws()
    sockets()
