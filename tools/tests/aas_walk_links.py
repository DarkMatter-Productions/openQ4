"""Exercise the actual AAS step candidate loop with signed, overlapping edges."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def main():
    reach = (ROOT / "src/tools/compilers/aas/AASReach.cpp").read_text()
    start = reach.index("bool idAASReach::Reachability_Step_Barrier_WaterJump_WalkOffLedge(")
    locals_ = reach[reach.index("int i,", start):reach.index("idReachability_Walk *", start)]
    init = reach[reach.index("floor_foundReach = false;", start):reach.index("water_bestArea2FloorEdgeNum = 0;", start)]
    loop = reach[reach.index("for ( k = 0; k < floorFace1->numEdges;", start):reach.index("// NOTE: swim reachabilities", start)]
    loop = loop[:loop.rindex("}")]
    source = r"""
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
struct idVec3 {
    float x,y,z;
    float &operator[](int i) { assert(i==2); return z; }
    idVec3 operator+(idVec3 b) const { return {x+b.x,y+b.y,z+b.z}; }
    idVec3 operator-(idVec3 b) const { return {x-b.x,y-b.y,z-b.z}; }
    float operator*(idVec3 b) const { return x*b.x+y*b.y+z*b.z; }
    idVec3 operator*(float s) const { return {x*s,y*s,z*s}; }
    idVec3 Cross(idVec3 b) const { return {y*b.z-z*b.y,z*b.x-x*b.z,x*b.y-y*b.x}; }
    float Length() const { return sqrtf(*this * *this); }
    void Normalize() { *this=*this*(1/Length()); }
};
enum { FACE_FLOOR=1 };
struct idPlane {};
struct aasArea_t { int firstFace=0, numFaces=1; };
struct aasFace_t { int flags, firstEdge, numEdges; };
struct aasEdge_t { int vertexNum[2]; };
struct World {
    struct Settings { idVec3 invGravityDir{0,0,1}; } settings;
    aasEdge_t edges[4]{{},{0,1},{2,3},{4,5}};
    int edgeIndex[3];
    idVec3 vertices[6]{{0,42,0},{20,42,1},{0,42,7},{20,42,8},{0,42,2},{20,42,3}};
    int faceIndex[1]{1};
    aasFace_t faces[2]{{FACE_FLOOR,0,1},{FACE_FLOOR,1,2}};
};
void test(int first, int second, bool water, int faceSide) {
    World world;
    World *file=&world;
    aasArea_t target;
    file->edgeIndex[0]=first;
    file->edgeIndex[1]=second*2;
    file->edgeIndex[2]=second*3;
""" + locals_ + init + r"""
    faceSide1=faceSide;
    floorFace1=&file->faces[0];
    area2=&target;
    if (water) floorFace1->flags=0;
""" + loop + r"""
    if (water) {
        assert(water_foundReach && !floor_foundReach && water_bestDist==2);
        assert((water_bestNormal.y<0)==((first<0)==bool(faceSide)));
    } else if (first==second) {
        assert(!floor_foundReach);
    } else {
        assert(floor_foundReach && floor_bestDist==2 && floor_bestArea2FloorEdgeNum==3);
    }
}
int main() {
    for (int a : {-1,1}) for (int b : {-1,1}) {
        test(a,b,false,0);
        test(a,b,true,0);
        test(a,b,true,1);
    }
}
"""
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp") as folder:
        cpp = Path(folder) / "walk.cpp"
        exe = cpp.with_suffix(".exe")
        cpp.write_text(source)
        subprocess.run([shutil.which("clang++") or "c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("AAS step ranking, floor winding and water controls passed")


if __name__ == "__main__":
    main()
