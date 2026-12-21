#!/usr/bin/env python3
"""Generate the Awakening Tank's armour maps with NumPy, OpenCV and Pillow.

Run directly to rebuild the pak3 sources. No input artwork. Coordinates are
texels at the resolution of the original tangent-space bake. Body, launcher
and breastplate share the same sheet, including several mirrored islands.
"""
from pathlib import Path

import cv2
import numpy as np
from PIL import Image


OUTPUT = Path(__file__).resolve().parents[2] / "content/baseoq4/pak3/models/openq4/awakening/tank"
# Paint at twice the mesh bake resolution for the small shoulder and
# launcher islands. Specular and height finish at the bake resolution.
SCALE = 2
SIZE = 1024 * SCALE
# Diffuse RGB, specular intensity and relative height. The original normal
# map supplies the shape of the castings, rivets, face and conduits.
OLIVE = (63, 61, 37, 13, 133)
DRAB = (41, 42, 29, 11, 125)
KHAKI = (78, 69, 43, 18, 136)
OXIDE = (101, 23, 15, 17, 132)
OCHRE = (155, 103, 32, 13, 130)
BONE = (145, 137, 109, 17, 133)
STEEL = (66, 70, 75, 38, 135)
RIM = (102, 99, 89, 51, 145)
BRONZE = (96, 63, 32, 33, 139)
IRON = (35, 38, 42, 25, 119)
GUN = (22, 24, 28, 14, 111)
GAP = (9, 10, 12, 10, 78)
RUBBER = (21, 18, 18, 21, 114)
TISSUE = (0, 0, 0, 7, 128)
PALETTE = [OLIVE, DRAB, KHAKI, OXIDE, OCHRE, BONE, STEEL, RIM, BRONZE, IRON, GUN, GAP, RUBBER, TISSUE]


class Armour:
    def __init__(self):
        self.paint = np.full((SIZE, SIZE), PALETTE.index(IRON), np.uint8)
        self.lights = np.zeros((1024, 1024, 3), np.uint8)

    def panel(self, metal, *points, seam=0):
        path = np.array(points, np.int32)*SCALE
        cv2.fillPoly(self.paint, [path], PALETTE.index(metal))
        if seam:
            cv2.polylines(self.paint, [path], True, PALETTE.index(GAP), seam*SCALE)

    def stripe(self, metal, width, *points):
        cv2.polylines(self.paint, [np.array(points, np.int32)*SCALE], False, PALETTE.index(metal), width*SCALE)

    def disc(self, x, y, radius, metal):
        cv2.circle(self.paint, (x*SCALE, y*SCALE), radius*SCALE, PALETTE.index(metal), -1)

    def bolt(self, x, y, size=5):
        self.disc(x, y, size, GAP)
        self.disc(x, y, size - 1, STEEL)
        self.disc(x, y, size // 2, GUN)

    def hub(self, x, y, radius):
        for scale, metal in [(1, GAP), (.94, STEEL), (.84, IRON), (.72, GAP), (.63, BRONZE), (.5, GUN)]:
            self.disc(x, y, round(radius * scale), metal)
        r = round(radius * .32)
        self.stripe(STEEL, 3, (x - r, y + r), (x + r, y - r))

    def lamp(self, x, y, r):
        self.disc(x, y, r + 3, GAP)
        self.disc(x, y, r, OXIDE)
        cv2.circle(self.lights, (x, y), r, (219, 37, 6), -1)
        cv2.circle(self.lights, (x, y), r // 2, (255, 147, 47), -1)


def launcher(a):
    # Four recessed rocket tubes. The noses are separate geometry sharing
    # one circle at the right edge of the sheet.
    a.panel(DRAB, (0, 0), (447, 0), (396, 107), (45, 107))
    for x in (22, 300):
        a.panel(OLIVE, (x, 6), (x+114, 6), (x+91, 54), (x+26, 54), seam=2)
        a.stripe(IRON, 9, (x+32, 68), (x+87, 68))
        for i in range(5):
            a.stripe(GAP, 4, (x+37+10*i, 63), (x+33+10*i, 73))
    a.panel(IRON, (168, 0), (276, 0), (276, 105), (168, 105), seam=3)
    for x in (171, 273):
        a.stripe(STEEL, 3, (x, 6), (x, 99))
    for y in (6, 96):
        a.stripe(STEEL, 3, (171, y), (273, y))
        a.stripe(GAP, 5, (206, y), (238, y))
        for x in range(210, 239, 6):
            a.stripe(BRONZE, 1, (x, y-2), (x-2, y+2))
    a.stripe(GUN, 2, (222, 0), (222, 104))
    a.stripe(GUN, 2, (169, 51), (272, 51))
    for x in (196, 249):
        for y in (32, 71):
            for r, metal in [(19, GUN), (17, STEEL), (15, BRONZE), (13, GAP)]:
                a.disc(x, y, r, metal)
    for x in (176, 268):
        for y in (11, 93):
            a.bolt(x, y)
    a.hub(222, 51, 17)
    a.lamp(222, 51, 5)
    a.disc(998, 248, 25, GUN)
    a.disc(998, 248, 22, OXIDE)
    a.panel(OLIVE, (0, 111), (215, 111), (215, 224), (117, 224), (112, 197), (0, 197))
    a.panel(GUN, (128, 122), (185, 122), (198, 136), (198, 206), (128, 206), seam=2)
    for y in range(134, 200, 10):
        a.stripe(STEEL, 3, (137, y), (189, y))
    a.panel(DRAB, (326, 110), (471, 110), (455, 227), (350, 227))
    a.panel(GUN, (358, 159), (438, 159), (438, 225), (358, 225), seam=2)
    for y in range(170, 206, 10):
        a.stripe(IRON, 4, (381, y), (419, y))
    # The long front inset beneath the tubes held a checker texture.
    a.panel(STEEL, (427, 75), (460, 53), (560, 66), (560, 101), (461, 118), (427, 99))
    a.panel(GUN, (434, 79), (464, 64), (551, 73), (551, 94), (464, 106), (434, 94), seam=2)
    for i in range(5):
        x = 448 + i*20
        a.panel(OCHRE, (x, 96-i), (x+12, 73+i), (x+22, 73+i), (x+10, 96-i))
    a.bolt(442, 86, 4)
    a.bolt(544, 84, 4)
    a.panel(DRAB, (0, 795), (251, 795), (268, 1024), (0, 1024))
    a.panel(OLIVE, (53, 863), (189, 863), (189, 961), (53, 961), seam=3)
    a.panel(GUN, (72, 880), (169, 880), (169, 943), (72, 943), seam=2)
    for y in range(888, 941, 9):
        a.stripe(STEEL, 3, (78, y), (163, y))
    for x in (25, 217):
        a.stripe(IRON, 13, (x, 874), (x, 952))
        for y in (882, 942):
            a.bolt(x, y)
    a.hub(680, 88, 49)


def hull(a):
    # Follow the radial seams of the breastplate out to the shoulder socket.
    a.panel(OLIVE, (578, 405), (625, 266), (687, 254), (743, 181), (802, 158),
            (911, 218), (959, 217), (1008, 363), (984, 528), (657, 524), (572, 479))
    a.panel(DRAB, (632, 262), (710, 261), (754, 212), (841, 248),
            (797, 286), (678, 314), (622, 308))
    a.panel(KHAKI, (607, 346), (690, 303), (768, 288), (742, 362), (700, 379), (607, 378))
    a.panel(DRAB, (586, 421), (683, 452), (781, 469), (779, 492), (670, 486), (580, 445))
    for line in [
        [(627, 302), (672, 310), (725, 293), (770, 287)],
        [(613, 342), (667, 324), (717, 319), (750, 326)],
        [(616, 375), (669, 384), (704, 373), (744, 382)],
        [(602, 407), (679, 432), (702, 431), (778, 439), (858, 430), (929, 436)],
        [(606, 445), (690, 471), (774, 491), (863, 488), (936, 489)],
        [(773, 405), (784, 490)], [(874, 390), (864, 487)],
        [(869, 287), (919, 307), (939, 386)], [(889, 341), (943, 363)],
    ]:
        a.stripe(GUN, 2, *line)
    a.stripe(IRON, 16, (921, 228), (966, 364), (949, 498))
    a.stripe(BRONZE, 4, (951, 224), (989, 366), (970, 498))
    for y in (301, 348, 395, 442):
        a.stripe(GAP, 9, (967, y), (983, y+2))
        cv2.line(a.lights, (970, y), (980, y+1), (171, 55, 12), 3)
    a.hub(820, 330, 63)
    a.hub(592, 381, 38)
    for x, y in [(644, 287), (681, 298), (739, 306), (722, 361), (667, 371),
                 (657, 414), (761, 424), (840, 416), (899, 405), (820, 462), (720, 466)]:
        a.bolt(x, y, 4)
    # Mirrored braces over the chest window, warm machined outer rim
    # with a recessed, enamelled centre.
    for points, start, end in [
        ([(336, 634), (415, 610), (478, 677), (435, 690)], (362, 632), (432, 667)),
        ([(345, 696), (377, 659), (515, 749), (408, 782)], (375, 695), (459, 746)),
    ]:
        a.panel(STEEL, *points, seam=2)
        a.stripe(GUN, 13, start, end)
        a.stripe(BRONZE, 6, start, end)
        a.bolt(*start)
    a.stripe(RIM, 6, (380, 723), (412, 762))
    a.stripe(RIM, 5, (383, 620), (415, 614))
    a.panel(STEEL, (298, 430), (332, 387), (405, 428), (565, 404), (574, 505), (367, 497))
    a.stripe(GUN, 12, (333, 441), (406, 469), (567, 445))
    for x, y in [(346, 427), (363, 439), (383, 446)]:
        a.disc(x, y, 8, GUN)
    a.panel(RUBBER, (755, 4), (913, 4), (914, 139), (886, 139), (910, 218), (845, 259),
            (803, 155), (757, 125))
    for x, y in [(783, 34), (823, 48), (870, 70), (806, 137), (829, 175), (848, 219)]:
        a.stripe(IRON, 6, (x-10, y+12), (x+15, y-14))


def weapons(a):
    # Shoulder over the rotary cannon. The two horizontal seams continue
    # around the outer face. The yellow stencil is an identification mark.
    a.panel(OLIVE, (247, 849), (319, 841), (402, 777), (487, 777), (487, 994),
            (394, 988), (327, 936), (247, 940))
    a.panel(DRAB, (329, 870), (400, 816), (485, 819), (485, 862), (417, 864),
            (381, 893), (346, 896), (329, 906), seam=2)
    a.stripe(GUN, 3, (329, 916), (367, 903), (393, 903), (417, 886), (482, 886))
    a.stripe(KHAKI, 7, (330, 925), (381, 912), (400, 911), (421, 895), (481, 895))
    a.panel(IRON, (401, 921), (477, 922), (482, 963), (419, 958), seam=2)
    a.hub(444, 954, 32)
    a.hub(289, 906, 25)
    for x, y in [(344, 879), (394, 855), (414, 829), (420, 909), (472, 910)]:
        a.bolt(x, y, 4)
    a.panel(OXIDE, (352, 868), (389, 855), (382, 887))
    a.stripe(BONE, 1, (352, 868), (389, 855), (382, 887), (352, 868))
    a.stripe(BONE, 2, (368, 868), (378, 864), (376, 875))
    for i in range(3):
        x = 429 + i*15
        a.stripe(OCHRE, 6, (x, 851), (x+9, 830))
    # Segment the left arm shroud around the ribbed spine of the drum.
    a.panel(DRAB, (0, 605), (173, 581), (330, 604), (342, 691), (320, 794), (18, 794))
    for y in (635, 663, 690, 718, 747, 776):
        a.stripe(GUN, 2, (6, y+5), (55, y+2), (96, y-8))
        a.stripe(GUN, 2, (245, y-8), (290, y), (336, y))
    a.panel(IRON, (125, 589), (214, 589), (250, 734), (175, 749), (97, 735), seam=3)
    for i in range(6):
        y = 610 + 21*i
        a.stripe(STEEL, 5, (131-4*i, y+5), (173, y+10), (208+4*i, y+5))
        a.stripe(GUN, 4, (131-4*i, y), (173, y+5), (208+4*i, y))
        a.stripe(BRONZE, 10, (167, y+5), (177, y+5))
    for x, y in [(54, 757), (265, 662), (272, 696), (297, 757)]:
        a.bolt(x, y, 9)
    a.stripe(GUN, 12, (23, 785), (98, 773), (249, 773), (319, 785))
    for x in range(43, 313, 20):
        a.stripe(STEEL, 4, (x, 776), (x+9, 776))
    # The barrel ends need black bores even under the player's light.
    a.disc(529, 134, 30, STEEL)
    a.disc(529, 134, 27, GUN)
    for i in range(6):
        angle = i*np.pi/3
        x, y = round(529+17*np.cos(angle)), round(134+17*np.sin(angle))
        a.disc(x, y, 7, IRON)
        a.disc(x, y, 6, GAP)
    a.bolt(529, 134, 6)
    for x in range(8, 170, 20):
        a.stripe(GUN, 11, (x, 346), (x, 414))
        a.stripe(STEEL, 3, (x+4, 346), (x+4, 414))
    # Railgun housing, coil vents and a dark, heat-stained muzzle.
    a.panel(OLIVE, (420, 542), (544, 493), (674, 494), (649, 625),
            (512, 684), (449, 601))
    a.panel(GUN, (479, 600), (622, 527), (647, 614), (513, 682), seam=2)
    a.panel(IRON, (524, 589), (584, 557), (605, 628), (557, 647), seam=2)
    for i in range(4):
        x = 543 + 10*i
        y = 555 - 5*i
        a.stripe(GAP, 6, (x, y), (x+9, y+25))
        cv2.line(a.lights, (x, y+3), (x+8, y+23), (32, 119, 168), 3)
    a.hub(470, 601, 22)
    a.panel(IRON, (512, 685), (649, 617), (672, 686), (548, 741), seam=2)
    a.stripe(BRONZE, 8, (528, 692), (651, 632))
    a.stripe(GUN, 14, (542, 721), (665, 666))
    a.panel(GAP, (565, 711), (593, 697), (607, 713), (579, 729), seam=1)
    cv2.line(a.lights, (575, 714), (594, 705), (24, 100, 184), 3)


def legs(a):
    # Overlapping thigh lames, dark flex joint, steel pins. Both legs
    # use the same UVs, the thigh runs from the knee up towards the hip.
    a.panel(OLIVE, (0, 429), (118, 412), (222, 418), (384, 497), (355, 597),
            (215, 570), (44, 591), (0, 504))
    for y in (0, 24, 48, 72):
        a.stripe(GUN, 3, (1, 453+y), (52, 450+y), (80, 439+y), (133, 435+y),
                 (213, 440+y), (266, 462+y), (310, 495+y), (370, 527+y))
    a.stripe(STEEL, 7, (75, 421), (94, 514))
    a.stripe(STEEL, 7, (215, 418), (185, 517))
    for i in range(4):
        a.bolt(78+5*i, 428+24*i, 4)
        a.bolt(212-8*i, 429+24*i, 4)
    a.stripe(RUBBER, 31, (42, 579), (111, 560), (163, 560), (247, 565), (306, 587))
    a.stripe(GUN, 8, (39, 568), (101, 548), (173, 548), (250, 554), (314, 580))
    a.stripe(STEEL, 5, (34, 556), (96, 537), (172, 536), (251, 544), (317, 567))
    a.hub(490, 250, 36)
    a.panel(GUN, (917, 0), (1024, 0), (1024, 219), (917, 219))
    for x in range(924, 1024, 16):
        a.stripe(IRON, 5, (x, 0), (x, 218))
    # Shin and the armoured front of the knee.
    a.panel(DRAB, (553, 762), (653, 700), (729, 663), (997, 713), (1024, 871),
            (984, 991), (851, 960), (671, 960), (612, 912))
    a.panel(OLIVE, (674, 641), (719, 541), (766, 568), (790, 670), (780, 728),
            (815, 767), (768, 805), (717, 805), (683, 719))
    a.panel(IRON, (672, 643), (777, 635), (792, 678), (745, 695), (677, 694), seam=2)
    a.stripe(OXIDE, 9, (681, 657), (780, 650))
    a.panel(KHAKI, (704, 712), (766, 699), (779, 767), (760, 788), (725, 787), seam=3)
    a.stripe(GUN, 4, (716, 727), (743, 740), (765, 722))
    for x, y in [(719, 720), (762, 715), (735, 775), (755, 775)]:
        a.bolt(x, y, 4)
    for x, y in [(645, 851), (858, 828)]:
        a.hub(x, y, 42)
    a.panel(GUN, (860, 939), (913, 841), (956, 842), (992, 997), seam=3)
    for y in range(870, 952, 13):
        a.stripe(IRON, 6, (915, y), (954, y))
    for x in (501, 528, 555, 582):
        a.stripe(GUN, 4, (541, 929), (x, 881))
    a.hub(545, 930, 20)
    a.panel(OLIVE, (0, 200), (111, 200), (111, 295), (0, 295))
    a.stripe(STEEL, 9, (1, 222), (106, 222))
    a.panel(DRAB, (20, 232), (90, 232), (82, 269), (28, 269), seam=2)
    for y in (241, 251, 261):
        a.stripe(GUN, 4, (34, y), (52, y+3), (75, y))
    for x in (19, 91):
        a.bolt(x, 272)
    a.panel(IRON, (881, 714), (948, 719), (961, 773), (920, 788), (882, 771), seam=2)
    for y in (728, 739, 750, 761):
        a.stripe(GAP, 4, (892, y), (939, y+3))
    # Belt clasp and two halves of the pelvic shell.
    a.panel(IRON, (772, 541), (902, 523), (1024, 616), (1024, 703), (901, 679), (796, 617))
    a.stripe(STEEL, 8, (801, 588), (848, 643), (963, 663), (994, 640))
    for x in range(817, 857, 11):
        a.stripe(GAP, 5, (x, 559), (x+12, 581))


def weather(a):
    # Keep the original tissue at runtime, including the neck hoses and
    # the four throbbing blue contacts beneath the chest.
    a.panel(TISSUE, (197, 279), (248, 227), (313, 218), (362, 227), (410, 283),
            (260, 422), (235, 413), (242, 383), (198, 398))
    a.panel(TISSUE, (293, 383), (336, 367), (418, 295), (462, 315), (445, 355),
            (465, 390), (541, 391), (525, 418), (389, 456), (318, 433))
    a.panel(TISSUE, (450, 350), (475, 326), (509, 348), (510, 401), (469, 403))
    organic = a.paint == PALETTE.index(TISSUE)
    mask = cv2.resize((~organic).astype(np.uint8)*255, (512, 512), interpolation=cv2.INTER_AREA)
    save("mask", mask, 99)

    rng = np.random.default_rng(204)
    shape = a.paint.shape

    def field(span):
        noise = rng.standard_normal((SIZE//span, SIZE//span), dtype=np.float32)
        return cv2.resize(noise, shape, interpolation=cv2.INTER_CUBIC)

    fine, grain, pits, stain, patina = (field(span) for span in (1, 4, 13, 46, 124))
    # Group hairline scuffs like a glancing scrape. Leave the rubber,
    # painted recesses and living tissue alone.
    scuffs = np.zeros(shape, np.uint8)
    for _ in range(1250):
        origin = rng.integers(0, SIZE, size=2)
        step = rng.normal(0, 24, size=2)
        for _ in range(rng.integers(2, 6)):
            start = origin + rng.integers(-7, 8, size=2)
            end = np.rint(start + step*rng.uniform(.35, 1.7) + rng.normal(0, 3, 2)).astype(np.int32)
            cv2.line(scuffs, start, end, int(rng.integers(55, 240)), 1, cv2.LINE_AA)

    channels = np.asarray(PALETTE, np.float32)[a.paint]
    colour, gloss, relief = channels[:, :, :3], channels[:, :, 3], channels[:, :, 4]
    distance = cv2.distanceTransform(255 - cv2.Canny(relief.astype(np.uint8), 16, 25), cv2.DIST_L2, 5)
    near = np.maximum(0, 1-distance/15)
    hard = a.paint < PALETTE.index(GAP)
    chips = np.clip(.41 + .33*grain + .26*pits + .22*fine - .19*distance, 0, 1)
    cuts = np.clip(scuffs/255 * (.65 + .24*grain + .19*fine), 0, 1)
    # All four warheads share one island. Keep the enamel free of repeated
    # scratches that would identify the same scuff on every nose.
    wear = hard * np.maximum(chips, cuts)
    wear[a.paint == PALETTE.index(OXIDE)] *= .18
    rust = np.clip(.38*grain + .32*stain + .28*fine + .36*pits + .43*near - 1.12, 0, .7)*hard
    shade = .98 + .085*patina + .072*stain + .065*pits + .074*grain + .091*fine - .24*near
    colour *= shade[:, :, None]
    colour += (wear[:, :, None] * ([137, 136, 127] - colour))
    colour += (rust[:, :, None] * ([113, 49, 20] - colour))
    gloss = gloss*(shade-.48*rust) + wear*49
    relief = cv2.GaussianBlur(relief, (9, 9), 1.7) + hard*(fine*3 + grain*2 - 11*cuts - 9*rust)
    colour[organic] = 0
    relief[organic] = 128
    save("armour_d", colour, 93)
    save("armour_s", cv2.resize(gloss, (1024, 1024), interpolation=cv2.INTER_AREA), 94)
    save("armour_h", cv2.resize(relief, (1024, 1024), interpolation=cv2.INTER_AREA), 96)
    # Faint spill from the recessed lamps on the bezels, chin and waist.
    # Keep the edit local so unlit armour still falls into shadow.
    lamps = a.lights.astype(np.float32)
    y, x = np.ogrid[:1024, :1024]
    for cx, cy, radius, colour in [(222, 51, 20, (22, 6, 1)), (219, 358, 44, (16, 5, 2)),
                                   (607, 382, 59, (21, 6, 2)), (395, 450, 57, (2, 7, 12)),
                                   (563, 560, 36, (2, 6, 12))]:
        falloff = np.exp(-((x-cx)**2 + (y-cy)**2) / radius**2)
        lamps += falloff[:, :, None] * colour
    lamps += cv2.GaussianBlur(lamps, (25, 25), 4)*.64
    save("lamps", cv2.resize(lamps, (512, 512), interpolation=cv2.INTER_AREA), 98)


def window():
    # A lamp behind smoked glass, with a broken bezel and three louvres.
    y, x = np.mgrid[-64:64, -64:64]
    r = np.hypot(x, y)
    light = np.exp(-(r/32)**2)*.36
    light += .65*np.exp(-((r-44)/2.3)**2)*(np.abs(x*y) > 260)
    for v in (-14, 0, 14):
        light += np.clip(1-abs(y-v)/6, 0, 1)*np.clip((28-r)/4, 0, 1)
    save("window", light[:, :, None]*[240, 55, 9], 98)


def save(name, pixels, quality):
    # The game's jpeg-6 decoder requires colour JPEGs even for scalar maps.
    Image.fromarray(np.clip(pixels, 0, 255).astype(np.uint8)).convert("RGB").save(
        OUTPUT / f"{name}.jpg", quality=quality, subsampling=0)


if __name__ == "__main__":
    OUTPUT.mkdir(parents=True, exist_ok=True)
    armour = Armour()
    launcher(armour)
    hull(armour)
    weapons(armour)
    legs(armour)
    weather(armour)
    window()
