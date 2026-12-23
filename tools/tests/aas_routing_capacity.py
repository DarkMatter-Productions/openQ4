"""Compile the production AAS cache and routing functions against a two-area world."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def definition(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2] + "\n"


def main():
    header = (ROOT / "src/aas/AASFile.h").read_text()
    local = (ROOT / "src/game/ai/AAS_local.h").read_text()
    routing = (ROOT / "src/game/ai/AAS_routing.cpp").read_text()
    source = r"""
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <vector>
#undef INT_MAX
#define ID_INLINE inline
using byte = unsigned char;
struct idVec3 { float x=0, y=0, z=0; };
idVec3 vec3_origin;
namespace idMath { constexpr int INT_MAX = 2147483647; }
enum { MA_AAS, AREA_REACHABLE_WALK=1, AREA_REACHABLE_FLY=2, AREA_LEDGE=4, TFL_FLY=8,
       LEDGE_TRAVELTIME_PANALTY=100 };
void *Mem_ClearedAlloc(size_t n, int) { return calloc(n+1, 1); }
void *Mem_Alloc(size_t n, int) { return malloc(n+1); }
void Mem_Free(void *p) { free(p); }
struct Game { void Error(const char *, ...) { throw 1; } } gameLocal;
"""
    source += re.search(r"^#define MAX_REACH_PER_AREA.*", header, re.M)[0] + "\n"
    source += definition(header, "class idReachability {") + ";\n"
    source += definition(local, "class idRoutingCache {") + ";\n"
    source += definition(local, "class idRoutingUpdate {") + ";\n"
    source += r"""
struct aasArea_t {
    idReachability *reach=nullptr, *rev_reach=nullptr;
    int flags=AREA_REACHABLE_WALK, cluster=1, travelFlags=0;
    idVec3 center;
};
struct World {
    aasArea_t areas[2];
    int numReachableAreas=2;
    int GetNumAreas() { return 2; }
    aasArea_t &GetArea(int i) { assert(i==0 || i==1); return areas[i]; }
    World &GetCluster(int) { return *this; }
    void SetPortalMaxTravelTime(int,int) { abort(); }
};
class idAASLocal {
    World world;
    World *file=&world;
    idRoutingUpdate updates[2]{};
    idRoutingUpdate *areaUpdate=updates;
    int ClusterAreaNum(int, int n) const { return n; }
    int AreaTravelTime(int, idVec3, idVec3) const { abort(); }
    void CalculateAreaTravelTimes();
    void UpdateAreaRoutingCache(idRoutingCache *) const;
    idReachability *GetAreaReachability(int, int) const;
"""
    source += local[local.rindex("\n", 0, local.index("// travel times through the areas")):local.index("mutable idRoutingCache *", local.index("numAreaTravelTimes"))]
    source += r"""
public:
    void run(int count) {
        std::vector<idReachability> links(count);
        for (int i=0; i<count; ++i) {
            idReachability &link=links[i];
            link.fromAreaNum=0;
            link.toAreaNum=1;
            link.travelTime=i==count-1 ? 1 : 7;
            link.next=link.rev_next=i+1<count ? &links[i+1] : nullptr;
        }
        world.areas[0].reach=world.areas[1].rev_reach=links.data();
        try { CalculateAreaTravelTimes(); }
        catch (int) {
            assert(count==65536);
            free(areaReachOffset);
            free(areaReachCount);
            return;
        }
        assert(count<=65535);
        idRoutingCache cache(2);
        cache.cluster=cache.areaNum=cache.startTravelTime=1;
        cache.travelFlags=-1;
        UpdateAreaRoutingCache(&cache);
        assert(cache.reachabilities[0]==count-1);
        assert(GetAreaReachability(0,cache.reachabilities[0])==&links.back());
        assert(GetAreaReachability(0,count)==nullptr);
        free(areaReachTable);
        free(areaReachOffset);
        free(areaReachCount);
        free(areaTravelTimes);
    }
};
int main() {
    for (int dest : {32767,32768,54796}) {
        idReachability link;
        link.toAreaNum=link.fromAreaNum=dest;
        assert(link.toAreaNum==dest && link.fromAreaNum==dest);
    }
    for (int n : {257,65535,65536}) idAASLocal().run(n);
}
"""
    for signature in ("static ID_INLINE unsigned short SaturatingTravelTime(",
                      "idRoutingCache::idRoutingCache( int", "idRoutingCache::~idRoutingCache( void",
                      "void idAASLocal::CalculateAreaTravelTimes(", "void idAASLocal::UpdateAreaRoutingCache(",
                      "idReachability *idAASLocal::GetAreaReachability("):
        source += definition(routing, signature)
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp") as folder:
        cpp = Path(folder) / "routing.cpp"
        exe = cpp.with_suffix(".exe")
        cpp.write_text(source)
        subprocess.run([shutil.which("clang++") or "c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("AAS production routing boundaries passed")


if __name__ == "__main__":
    main()
