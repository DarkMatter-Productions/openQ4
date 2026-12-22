"""Generate a sealed test map or measure the two independently emitted seam edges.

Run with --write <profile>/baseoq4/maps/seams.map, run dmap seams in the
client, then pass the resulting seams.proc to this script. No retail map needed.
"""
import argparse
import math
from pathlib import Path
import re

SLOPES = (0.005, 0.0099, 0.0101)
OFFSETS = (-4096, 0, 4096, 32768)


def brush(bounds, slope=0):
    x, y, z, end_x, end_y, end_z = bounds
    planes = [(1, 0, 0, -end_x), (-1, 0, 0, x), (0, 1, 0, -end_y),
              (0, -1, 0, y), (0, 0, 1, -end_z), (0, 0, -1, z)]
    if slope:
        length = math.hypot(slope, 1)
        planes.append((slope/length, 0, 1/length, -(end_z+slope*(x+80))/length))
    sides = ['( %s ) ( ( 0.015625 0 0 ) ( 0 0.015625 0 ) ) "_default" 0 0 0'
             % ' '.join(map(str, plane)) for plane in planes]
    return '{\nbrushDef3\n{\n' + '\n'.join(sides) + '\n}\n}\n'


def generate():
    data = 'Version 2\n{\n"classname" "worldspawn"\n'
    for x in OFFSETS:
        for bounds in [(-192,-384,-16,192,384,0), (-192,-384,192,192,384,208),
                       (-192,-384,0,-176,384,192), (176,-384,0,192,384,192),
                       (-176,-384,0,176,-368,192), (-176,368,0,176,384,192)]:
            a,b,c,d,e,f = bounds
            data += brush((a+x,b,c,d+x,e,f))
        for i,slope in enumerate(SLOPES):
            y = (i-1)*200
            data += brush((x-80,y-60,0,x+80,y+60,32), slope)
    data += '}\n'
    for i,x in enumerate(OFFSETS):
        data += ('{\n"classname" "info_player_start"\n"name" "start%d"\n'
                 '"origin" "%d 0 4"\n}\n') % (i,x-128)
    return data


def measure(path):
    vertices = []
    for row in re.findall(r'\(\s*([-+eE.\d\s]+)\)', path.read_text()):
        v = tuple(map(float,row.split()))
        if len(v)==8 and v[7]>0.99:
            vertices.append(v)
    for x in OFFSETS:
        for i,slope in enumerate(SLOPES):
            gaps, errors = [], []
            for y in ((i-1)*200-60, (i-1)*200+60):
                near = [v for v in vertices if abs(v[0]-x)<16 and abs(v[1]-y)<1 and abs(v[2]-32)<1]
                endpoints = []
                for nx in (0,slope):
                    matches = [v[:3] for v in near if abs(v[5]-nx)<0.0001]
                    if not matches:
                        raise AssertionError((x,y,nx,"missing emitted endpoint",near))
                    endpoints.append(min(matches,key=lambda p: abs(p[0]-x)))
                gaps.append(math.dist(*endpoints))
                errors.extend(math.dist(p,(x,y,32)) for p in endpoints)
            print(x,slope,"max seam gap",max(gaps),"max ideal displacement",max(errors))
            if max(gaps)>0.001:
                raise AssertionError((x,slope,gaps))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write",action="store_true")
    parser.add_argument("path",type=Path)
    args = parser.parse_args()
    if args.write:
        if args.path.suffix != ".map":
            parser.error("expected a .map output")
        args.path.write_text(generate())
    else:
        measure(args.path)
