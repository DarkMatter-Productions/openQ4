"""Tooling on the turret's castings. Coordinates are texels in the paint masters.

The same cut lines drive the finish, wear and additional height. Only this
new relief goes into the height maps. The model's normals stay in q4xbase.
"""
from __future__ import annotations

import cv2
import numpy as np
from scipy import ndimage

from details import smooth, srgb


STEEL = (104, 110, 108)
EDGE = (147, 145, 132)
IRON = (53, 58, 60)
GASKET = (24, 24, 23)
BRONZE = (155, 101, 48)
RED = (108, 49, 34)
FIELD = (110, 106, 85)


class Tooling:
    def __init__(self, s, base, spec, painted):
        self.s = s
        self.base = base
        self.spec = spec
        self.painted = painted
        self.height = np.zeros_like(spec)
        self.exposed = np.zeros_like(spec)
        self.seats = np.zeros_like(spec)
        self.light = np.zeros_like(base)
        self.stencil = np.zeros_like(spec, np.uint8)
        self.y, self.x = np.indices(spec.shape, dtype=np.float32)

    def coat(self, mask, colour, gloss, enamel=False):
        self.base[mask] = srgb(colour)
        self.spec[mask] = gloss
        self.painted[mask] = enamel

    def poly(self, *paths):
        mask = np.zeros_like(self.stencil)
        for path in paths:
            cv2.fillPoly(mask, [np.array(path, np.int32)], 1)
        return mask.astype(bool)

    def stamp(self, mask, depth, bevel=1.4):
        self.height += depth * cv2.GaussianBlur(mask.astype(np.float32), (0, 0), bevel)

    def panel(self, mask, colour, enamel=True, width=4):
        """Seat a plate in a dark channel with a burnished inner lip."""
        inside = cv2.distanceTransform(mask.astype(np.uint8), cv2.DIST_L2, 5)
        self.coat(mask, GASKET, 0.10)
        self.coat(inside > width, STEEL, 0.42)
        self.coat(inside > width + 3, colour, 0.19 if enamel else 0.32, enamel)
        self.stamp(mask, -0.24)
        self.stamp(inside > width, 0.40, 2.2)
        self.exposed = np.maximum(self.exposed, 1 - smooth(abs(inside - width - 2), 0.5, 4))
        self.seats = np.maximum(self.seats, smooth(inside, 0, width) * (1 - smooth(inside, width, width + 12)))

    def fasteners(self, centres, radius=8, aspect=1):
        """Countersunk socket screws. Keep the recess dark under specular light."""
        pins = np.ones_like(self.stencil)
        for x, y in centres:
            pins[y, x] = 0
        d = ndimage.distance_transform_edt(pins, sampling=(1, aspect)).astype(np.float32) / radius
        self.coat(d < 1.2, GASKET, 0.09)
        self.coat(d < 0.86, EDGE, 0.55)
        self.coat(d < 0.64, STEEL, 0.4)
        self.coat(d < 0.37, GASKET, 0.08)
        self.stamp(d < 1.15, -0.24, 1)
        self.stamp(d < 0.8, 0.27, 0.8)
        self.stamp(d < 0.36, -0.21, 0.8)
        self.seats = np.maximum(self.seats, smooth(d, 0.85, 1.15) * (1 - smooth(d, 1.15, 2.5)))

    def shield(self):
        # One half wraps from the front centre over the wing and back to
        # the rear centre. The four keepers straddle the horizontal joint.
        x, y = self.x, self.y
        shield = self.s.mask("shield")
        seam = np.interp(x, [15, 206, 482, 518, 761, 946], [710, 708, 704, 705, 706, 709])
        top = np.interp(x, [15, 206, 482, 518, 761, 946], [447, 447, 528, 531, 444, 445])
        self.coat(shield, IRON, 0.32)
        self.coat(shield & ((abs(y - seam) < 5) | (y < top - 3) | (y > 968)), STEEL, 0.45)
        self.coat(shield & (abs(y - seam) < 2), GASKET, 0.08)
        self.stamp(shield & (abs(y - seam) < 3), -0.22)
        lips = np.minimum.reduce([abs(y - top), abs(y - 967), abs(abs(y - seam) - 5),
                                  abs(x - 482), abs(x - 518)])
        self.exposed[shield] = 0.83 * (1 - smooth(lips[shield], 0, 3))
        # Continue the central armour and its split, forked insignia right
        # through the mirrored edge. Never draw a seam down the middle.
        self.panel(self.poly([(0, 458), (176, 458), (198, 480), (198, 641),
                              (170, 669), (127, 669), (102, 694), (0, 694)]), RED)
        self.panel(self.poly([(220, 467), (460, 538), (467, 552), (467, 663),
                              (396, 663), (374, 685), (246, 685), (220, 659)]), RED)
        self.panel(self.poly([(0, 726), (108, 726), (137, 755), (201, 755),
                              (201, 917), (172, 949), (0, 949)]), FIELD)
        self.panel(self.poly([(222, 726), (380, 726), (409, 755), (465, 755),
                              (465, 929), (445, 949), (247, 949), (222, 924)]), FIELD)
        # Interior bracing leaves room for the arm and feed drum.
        self.panel(self.poly([(534, 548), (731, 478), (749, 497), (749, 652),
                              (719, 682), (607, 682), (587, 662), (534, 662)]), RED)
        self.panel(self.poly([(772, 460), (960, 460), (960, 688), (848, 688),
                              (823, 663), (772, 663)]), (81, 43, 33))
        self.panel(self.poly([(534, 753), (595, 753), (621, 727), (718, 727),
                              (749, 758), (749, 912), (718, 944), (534, 944)]), FIELD)
        self.panel(self.poly([(774, 752), (831, 752), (858, 725), (960, 725),
                              (960, 945), (804, 945), (774, 915)]), (66, 71, 69), False)
        # Three pressed flutes echo those on the gun's lower heat shield.
        flutes = self.poly(*[[(u, 772), (u + 23, 772), (u - 10, 868), (u - 33, 868)]
                             for u in (292, 339, 386, 617, 661, 705)])
        self.coat(flutes, (71, 69, 57), 0.12, True)
        self.stamp(flutes, -0.28, 2.5)
        for u, v in [(166, 706), (433, 701), (553, 702), (792, 704)]:
            dx, dy = abs(x - u), abs(y - v)
            keeper = (dx <= 13) & (dy <= 25) & (dx + dy < 35)
            self.coat(keeper, STEEL, 0.48)
            self.coat(keeper & (dy <= 7), BRONZE, 0.55)
            self.coat(keeper & (abs(dy - 8) < 2), GASKET, 0.09)
            self.stamp(keeper & (dy <= 6), 0.19)
        self.fasteners([(166, 490), (166, 625), (251, 510), (432, 563), (250, 652),
                        (169, 788), (169, 899), (256, 759), (433, 789), (433, 916),
                        (563, 571), (718, 523), (717, 644), (564, 786), (564, 916),
                        (712, 907), (810, 791), (811, 895)])
        # The centre fold is at u=15..20 depending on height.
        for path in ([(11, 471), (52, 510), (31, 509), (31, 568), (11, 597)],
                     [(43, 557), (84, 514), (137, 494), (114, 551), (93, 571),
                      (103, 535), (43, 594)],
                     [(11, 611), (109, 565), (87, 602), (46, 617), (11, 681)],
                     [(238, 482), (450, 545), (450, 554), (238, 492)]):
            cv2.fillPoly(self.stencil, [np.array(path, np.int32)], 255, cv2.LINE_AA)

    def receiver(self):
        x, y = self.x, self.y
        gun = self.s.mask("gun")
        # The open breech below the steel bridge, the louvres on the
        # shroud and the ribbed heat sink are separate from its enamel.
        pocket = self.poly([(473, 102), (482, 78), (690, 67), (727, 91),
                            (695, 91), (688, 119), (474, 128)])
        self.coat(pocket, IRON, 0.33)
        self.panel(self.poly([(485, 101), (491, 87), (585, 82), (585, 116), (485, 120)]),
                   (74, 74, 64), False, 3)
        ports = self.poly(*[[(u, 94), (u + 7, 94), (u + 3, 111), (u - 4, 111)]
                            for u in range(503, 574, 13)])
        self.coat(ports, GASKET, 0.08)
        self.stamp(ports, -0.31, 1)
        self.light[ports] = srgb((75, 24, 6))
        self.coat(gun & (x > 744) & (x < 941 - y * 0.41) & (y < 185), (121, 119, 101), 0.23, True)
        slots = (abs((x - 801) % 12.7 - 6.35) < 2.6) & (x > 801) & (x < 864) & (y < 69) & gun
        self.coat(slots, GASKET, 0.10)
        self.coat(gun & (x > 950) & (y < 192), IRON, 0.39)
        self.coat(gun & (x > 93) & (x < 406) & (y > 268 + (x - 93) * 0.09), STEEL, 0.49)
        self.coat(self.poly([(435, 54), (690, 43), (706, 53), (429, 64)]) & gun, RED, 0.18, True)
        # Recessed lens measured at the centre of the concentric steps.
        d = np.hypot(x - 781, y - 131)
        self.coat(d < 20, IRON, 0.36)
        self.coat(d < 16, BRONZE, 0.50)
        self.coat(d < 13, GASKET, 0.12)
        self.coat(d < 10, (67, 11, 5), 0.68)
        lens = 1 - smooth(d, 8, 10)
        self.light += srgb((222, 24, 7)) * (lens + 0.24 * np.exp(-d ** 2 / 320))[..., None]
        self.light += srgb((70, 135, 66)) * np.exp(-d ** 2 / 21)[..., None]
        # The end cap unwraps into a half hexagon. Measure from the barrel
        # axis, not the edge of the strip or the slightly lower flash joint.
        px, py, pz = np.moveaxis(self.s.pos, -1, 0)
        tube = self.s.mask("barrel")
        radius = np.hypot(px + 13.60, pz - 59.47)
        cap = tube & (py < -45.54)
        self.bore = cap & (radius < 0.96)
        self.crown = cap & (abs(radius - 1.12) < 0.16)
        self.stamp(self.bore, -0.44, 1)
        self.stamp(self.crown, 0.13, 0.8)
        self.coat(tube & (abs(py + 41.55) < 0.23), EDGE, 0.55)
        self.coat(tube & (abs(py + 37.0) < 0.5), STEEL, 0.52)
        self.coat(tube & (abs(py + 40.95) < 0.19), GASKET, 0.09)
        self.stamp(tube & (abs(py + 40.95) < 0.19), -0.18)

    def drum(self):
        x, y = self.x, self.y
        rim = self.s.mask("drumrim")
        # Both strips run front to back in U. The first-person view looks
        # along the second strip, across two offset rows of feed dogs.
        u = np.where(x < 393, x - 281, x - 395)
        self.coat(rim, IRON, 0.32)
        self.coat(rim & ((u < 18) | (u > 93)), STEEL, 0.44)
        self.coat(rim & (u >= 38) & (u < 90), RED, 0.21, True)
        self.coat(rim & (abs(u - 70) < 3), GASKET, 0.12)
        self.coat(rim & (abs(u - 28) < 4), BRONZE, 0.48)
        self.exposed[rim] = 1 - smooth(np.minimum(abs(u - 38), abs(u - 90))[rim], 0.3, 3.5)
        self.stamp(rim & (abs(u - 28) < 6), -0.22)
        self.stamp(rim & (abs(u - 28) < 4), 0.30, 0.7)
        pads = np.zeros_like(rim)
        for left, right, rows in ((324, 360, [139, 172, 205, 237, 270, 308, 347, 386, 428]),
                                  (438, 473, [310, 331, 359, 388, 418, 447, 475, 505])):
            for v in rows:
                pads |= (abs(y - v) < 3.5) & (((x >= left) & (x < left + 22)) |
                                              ((x >= right) & (x < right + 15)))
        self.coat(pads & rim, BRONZE, 0.58)
        keys = rim & (x > 395) & (y > 170) & (y < 203) & (abs((x - 407) % 31 - 15) < 3)
        self.coat(keys, EDGE, 0.52)
        self.coat(rim & (x > 395) & (abs(y - 293) < 3), GASKET, 0.11)
        # Both covers have a six-lobed bearing retainer and twelve windows.
        for cx, cy in ((124, 136), (157, 380)):
            d = np.hypot(x - cx, y - cy)
            face = self.s.mask("drum") & (d < 123)
            self.coat(face & (d > 105), RED, 0.21, True)
            self.coat(face & (d < 50), STEEL, 0.43)
            self.coat(face & (d < 42), GASKET, 0.12)
            self.coat(face & (d < 36), (86, 88, 85), 0.38)
            self.coat(face & (d < 25), IRON, 0.31)
            self.stamp(face & (d < 26), -0.22)
            self.fasteners([(cx, cy)], 13)
        self.coat((self.s.island == 1) & (np.hypot(x - 246, y - 246) < 11), BRONZE, 0.46)
        # The hub steps down from the bearing cap to a ribbed casting.
        hub = self.s.island == 0
        z = self.s.pos[..., 2]
        self.coat(hub & (z > 48.8), IRON, 0.39)
        self.coat(hub & (abs(z - 48.6) < 0.2), EDGE, 0.52)
        self.coat(hub & (abs(z - 45.1) < 0.31), IRON, 0.22)
        self.coat(hub & (z < 42.7), (68, 71, 69), 0.36)

    def mount(self):
        x, y = self.x, self.y
        # The front centre line curves across the atlas. Run the cover
        # through that mirrored edge and follow the four mounting bosses.
        self.panel(self.poly([(511, 279), (607, 279), (632, 305), (612, 454),
                              (594, 475), (511, 475)]) & (~self.s.cover | self.s.mask("housing")),
                   (74, 78, 75), False)
        self.coat(self.s.mask("housing") & (y < 234), IRON, 0.34)
        self.coat(self.s.mask("housing") & (np.hypot(x - 786, y - 155) < 72), STEEL, 0.47)
        self.coat(self.s.mask("housing") & (y > 351) & (x > 772 - 0.48 * (y - 351)), IRON, 0.22)
        self.panel(self.poly([(738, 291), (924, 281), (953, 310), (953, 323),
                              (840, 349), (751, 349), (737, 334)]), (96, 44, 31))
        self.fasteners([(761, 314), (912, 308)], 6)
        # Follow the slight rake of the two eight-slot grilles. Recesses
        # have a warm core, cooler edges and a small spill on the lips.
        for i in range(2):
            u = x - (682 + 30 * i) + (y - 320) * (0.064 - i * 0.035)
            v = y - (319 + i)
            row = np.clip(np.round(v / 16.8), 0, 7)
            dy = abs(v - row * 16.8)
            frame = (abs(u) < 13) & (v > -8) & (v < 126)
            self.coat(frame, IRON, 0.30)
            self.coat(frame & (dy < 5), GASKET, 0.08)
            core = (1 - smooth(abs(u), 6, 11)) * (1 - smooth(dy, 1.5, 4.8))
            self.light += srgb((255, 102, 16)) * (core * (0.98 - 0.06 * row))[..., None]
            self.light += srgb((159, 41, 6)) * ndimage.gaussian_filter(core, 4)[..., None]
        # Cylinder transitions, hydraulic ram and gland. Use bind-pose height
        # as the lathed bands bow in the UV layout.
        column = self.s.mask("column")
        z = self.s.pos[..., 2]
        self.coat(column & (z > 25.9) & (z < 33.8), STEEL, 0.53)
        self.coat(column & (z < 21), RED, 0.22, True)
        for level in (20.8, 26.6, 33.1, 36.6, 40.3):
            band = column & (abs(z - level) < 0.26)
            self.coat(band, GASKET, 0.12)
            self.stamp(band, -0.23)
        self.coat(column & (abs(z - 27.2) < 0.23), BRONZE, 0.48)
        # Rear control lever, rubber gaiter and the handle's thumb cap.
        lever = (self.s.island == 10) | (self.s.island == 18)
        self.coat(lever, GASKET, 0.13)
        self.coat(lever & (z > 39.9) & (z < 43.0), (57, 53, 47), 0.20)
        self.coat(lever & (abs(z - 39.9) < 0.18), STEEL, 0.44)
        self.coat(lever & (abs(z - 43.1) < 0.16), BRONZE, 0.48)
        self.coat(lever & (z > 43.4), RED, 0.27, True)
        ribs = lever & (z > 40.1) & (z < 42.9) & (np.cos((z - 40.35) * 11.2) > 0)
        self.stamp(ribs, 0.14)
        # Two pale armour shoes split by a ribbed service bay.
        foot = self.s.mask("base")
        u = (x - 612 + 126) % 252 - 126
        self.coat(foot & (y < 821), IRON, 0.34)
        self.coat(foot & (abs(u) < 59) & (y >= 831) & (y < 988), FIELD, 0.2, True)
        self.coat(foot & (abs(u) >= 69) & (y >= 846) & (y < 928), IRON, 0.32)
        self.coat(foot & (y > 988), GASKET, 0.14)
        # The skirt has just under eight texels per unit around the drum
        # and eighteen down the slope. Compensate so sockets render round.
        self.fasteners([(u + i, v) for u in (612, 864) for i in (-41, 41) for v in (866, 965)],
                       radius=9, aspect=2.3)
        # Radial rim and staggered anti-slip bars stop at the existing
        # fasteners and the housing's contact patch.
        px, py = self.s.pos[..., 0], self.s.pos[..., 1] - 14.1
        radius = np.hypot(px, py)
        deck = self.s.mask("deck")
        self.coat(deck & (radius > 16.7), STEEL, 0.42)
        self.coat(deck & (abs(radius - 16.5) < 0.25), GASKET, 0.1)
        self.stamp(deck & (radius > 16.8), 0.14)
        mat = deck & (radius < 15.6) & (py > -7)
        for bx, by in [(724, 610), (817, 546)]:
            mat &= np.hypot(x - bx, y - by) > 14
        lane = np.floor((py + 7) / 1.5)
        tread = (abs((px + lane * 1.5) % 3 - 1.5) + abs((py + 7) % 1.5 - 0.75) * 2.4 < 1.2) & mat
        self.coat(tread, (68, 71, 69), 0.31)
        self.stamp(tread, 0.15, 0.9)


def lay_out(s, base, spec, painted):
    tooling = Tooling(s, base, spec, painted)
    if s.mid == "01":
        tooling.shield()
        tooling.receiver()
    elif s.mid == "02":
        tooling.drum()
    elif s.mid == "03":
        tooling.mount()
    return tooling
