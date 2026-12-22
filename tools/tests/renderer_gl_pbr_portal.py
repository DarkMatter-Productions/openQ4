"""Run GL environment-grid selection with a weapon crossing ahead of its camera."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def main():
    source = (ROOT / "src/renderer/draw_common.cpp").read_text(encoding="utf-8")
    start = source.index("const LightGrid *RB_PrepareEnvironmentLightGrid(")
    function = source[start:source.index("\n}", start)+2]
    fixture = r"""
#include <cassert>
#include <cstddef>
struct LightGrid {};
struct drawSurf_t {};
struct rbLightGridPortalBlend_t { const LightGrid *neighborLightGrid; };
struct View { int renderWorld=1; } view;
struct Backend { View *viewDef=&view; } backEnd;
LightGrid areas[2];
int camera, surface;
bool openDoor;
bool RB_SurfaceHasLightGrid(const drawSurf_t *, const LightGrid *&) { return false; }
bool RB_SurfaceHasViewWeaponLightGrid(const drawSurf_t *, const LightGrid *&grid) {
    grid=&areas[camera];
    return true;
}
bool RB_SurfaceHasLightGridPortalBlend(const drawSurf_t *, rbLightGridPortalBlend_t &blend) {
    blend.neighborLightGrid=openDoor ? &areas[1-surface] : nullptr;
    return openDoor;
}
bool RB_PrepareLightGridImages(const LightGrid *, int) { return true; }
""" + function + r"""
int main() {
    drawSurf_t weapon;
    for (camera=0; camera<2; ++camera) {
        for (int door=0; door<2; ++door) {
            openDoor=door!=0;
            for (surface=0; surface<2; ++surface) {
                rbLightGridPortalBlend_t blend{};
                const LightGrid *grid=RB_PrepareEnvironmentLightGrid(&weapon,blend);
                assert(grid==&areas[camera]);
                if (!openDoor || surface!=camera) {
                    assert(blend.neighborLightGrid==nullptr);
                } else {
                    assert(blend.neighborLightGrid==&areas[1-camera]);
                }
            }
        }
    }
}
"""
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp") as folder:
        cpp = Path(folder) / "portal.cpp"
        exe = cpp.with_suffix(".exe")
        cpp.write_text(fixture)
        subprocess.run([shutil.which("clang++") or "c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PBR weapon grid selection passed in both directions with open and closed portals")


if __name__ == "__main__":
    main()
