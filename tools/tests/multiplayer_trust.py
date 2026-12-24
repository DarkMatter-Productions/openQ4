#!/usr/bin/env python3
"""Exercise settings persistence, connection lifetime and multiplayer content policy offline."""

from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def method(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def before(text, first, second):
    assert text.index(first) < text.index(second), (first, second)


def source_checks():
    cvars = read("src/framework/CVarSystem.cpp")
    setter = method(cvars, "bool idCVarSystemLocal::SetCVarsFromDictByFlags(")
    before(setter, "ValidValue(", "InternalServerSetString(")
    if "void idCVarSystemLocal::WriteFlaggedVariablesFiltered(" in cvars:
        writer = method(cvars, "void idCVarSystemLocal::WriteFlaggedVariablesFiltered(")
        before(writer, "cvar->ArchiveValue()", "oq4config::WriteSetting(")
    server = read("src/framework/async/AsyncServer.cpp")
    send = method(server, "void idAsyncServer::SendReliableMessage(")
    assert "DropClient(" not in send
    before(send, "ClearReliableMessages()", "dropPending =")
    drain = method(server, "void idAsyncServer::RunFrame(")
    before(drain, "dropPending = false", "DropClient( slot,")
    for name in ("ClearClient", "InitClient", "DropClient"):
        assert "dropPending = false" in method(server, f"void idAsyncServer::{name}(")

    client = read("src/framework/async/AsyncClient.cpp")
    for name in ("Clear", "DisconnectFromServer", "Shutdown", "ProcessConnectResponseMessage"):
        assert "ForgetJoinPassword();" in method(client, f"void idAsyncClient::{name}(")
    assert 'SetCVarString( "password", retpass' not in client
    fs = read("src/framework/FileSystem.cpp")
    assert "FSFLAG_COMMAND_SOURCE" in method(fs, "idFile *FS_OpenCommandFile(")
    assert "!search->pack->trustedCommands" in fs
    assert "pack->trustedCommands = true;" in method(fs, "bool idFileSystemLocal::ValidateOpenQ4Paks(")
    execute = method(read("src/framework/CmdSystem.cpp"), "void idCmdSystemLocal::Exec_f(")
    before(execute, "FS_OpenCommandFile(", "file->Read(")
    assert "fileSystem->ReadFile(" not in execute
    gui = read("src/ui/GuiScript.cpp")
    before(method(gui, "void Script_ConsoleCmd("), "FS_AllowGuiCommands(", "BufferCommandText(")
    assert "FS_AllowGuiCommands( src->GetFileName()" in gui
    for path in ("src/renderer/RendererGLModule.cpp", "src/sys/win32/win_qgl.cpp"):
        assert 'LoadLibraryExW( L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32 )' in read(path)
    capture = read("src/framework/VideoCapture.cpp")
    assert "com_videoFFmpeg.GetString()" not in capture
    assert capture.count("VideoEncoder_FindFFmpeg( Com_LaunchFFmpeg()") == 2
    program = method(read("src/framework/VideoEncoder.cpp"), "static bool VideoEncoder_IsProgram(")
    before(program, "GetDriveTypeW", "GetFileAttributesW")
    assert 'L"ffmpeg.exe"' in program and '!= "ffmpeg"' in program
    game = "src/game/"
    network = read(game + "Game_network.cpp")
    for kind in ("ClientReadSnapshot", "ClientReadServerDemoBaseline"):
        snapshot = method(network, f"bool idGameLocal::{kind}(")
        before(snapshot, "SnapshotClassMatchesSlot(", "SpawnEntityDef( args")
    saved = method(network, "void idGameLocal::ReadNetworkInfo(")
    before(saved, "SnapshotClassMatchesSlot(", "SpawnEntityDef( args")
    deletion = network.split("case GAME_RELIABLE_MESSAGE_DELETE_ENT: {", 1)[1].split("break;\n\t\t}", 1)[0]
    before(deletion, "GetRemainingReadBits()", "msg.ReadBits(")
    before(deletion, "ENTITYNUM_WORLD", "delete entPtr")
    player = read(game + "Player.cpp")
    weapon = method(player, "void idPlayer::ReadFromSnapshot(")
    for model in ("rvViewWeapon", "idAnimatedEntity"):
        before(weapon, f"IsType( {model}::GetClassType()", "weaponWorldModel.SetSpawnId(")
    mp = read(game + "MultiplayerGame.cpp")
    instance = method(mp, "void idMultiplayerGame::ClientSetInstance(")
    before(instance, "populateIndex >= ENTITYNUM_MAX_NORMAL", "InstanceClear()")
    teleporter = method(read(game + "Misc.cpp"), "bool idPlayerStart::ClientReceiveEvent(")
    assert teleporter.count("entityNumber >= ENTITYNUM_WORLD") == 2
    assert teleporter.count("msg.GetRemainingReadBits()") == 2
    assert "voteData.m_map = votedMap->token;" in mp
    assert "ServerStartVote( clientNum, voteIndex, votedMap->token );" in mp
    assert 'SetCVarString( "si_map", entry->token )' in read(game + "mp/MatchCommands.cpp")


SUPPORT = r"""
#include "src/framework/ConfigSafety.h"
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define ID_DEDICATED 1
#define ID_TYPEINFO 1
#define ID_ALLOW_CHEATS 0
enum { CVAR_ARCHIVE=1, CVAR_PRIVATE=2, CVAR_CASE_SENSITIVE=4, CVAR_CHEAT=8, CVAR_INIT=16, CVAR_ROM=32 };
struct idStr : std::string {
    using std::string::string;
    using std::string::operator=;
    int Cmp(const char *s) const { return compare(s); }
    int Icmp(const char *s) const { return compare(s); }
    void Clear() { clear(); }
    operator const char *() const { return c_str(); }
    static void Copynz(char *dst, const char *src, size_t n) { std::snprintf(dst, n, "%s", src); }
};
struct idFile {
    std::string bytes;
    void Printf(const char *format, ...) {
        char text[512];
        va_list args;
        va_start(args,format);
        std::vsnprintf(text,sizeof(text),format,args);
        va_end(args);
        bytes += text;
    }
};
namespace openq4 {
    namespace CVarAssignmentCapture { void Record(const char *) {} }
    void NativeInputBeforeInputBlockerChange() {}
}
namespace idCrypto { void SecureZero(void *ptr,size_t size) { std::memset(ptr,0,size); } }
namespace idAsyncNetwork { bool AreCheatsEnabled() { return false; } }
struct Session { bool IsMultiplayer() const { return false; } } *session = nullptr;
struct Console { void Printf(const char*, ...) {} } console, *common = &console;
void CVar_AssignString(idStr &out,const char *s,bool) { out = s; }
struct idInternalCVar {
    idStr nameString="choice", valueString="local", resetString="default", localValue;
    const char *value = valueString.c_str();
    int flags = CVAR_ARCHIVE;
    bool remoteOverride = false;
    int GetFlags() const { return flags; }
    const char *GetName() const { return nameString.c_str(); }
    const char *GetString() const { return valueString.c_str(); }
    void UpdateValue() {}
    void SetModified() {}
    void Set(const char *, bool, bool);
    @ARCHIVE@
};
struct Variables : std::vector<idInternalCVar *> { int Num() const { return (int)size(); } };
struct idCVarSystemLocal {
    Variables cvars;
    int modified=0;
    std::string supplied;
    void SetModifiedFlags(int bits) { modified |= bits; }
    const char *GetCVarString(const char *) { return supplied.c_str(); }
    void SetCVarString(const char *, const char *s) { supplied=s; }
    void WriteFlaggedVariables(int, const char *, idFile *) const;
} registry, *cvarSystem=&registry;
@SET@
@WRITE@
struct Endpoint { int host,port; };
bool AsyncClient_SameEndpoint(Endpoint a, Endpoint b) { return a.host==b.host && a.port==b.port; }
struct Packet {
    std::string text;
    void WriteString(const char *s, int) { text=s; }
};
struct idAsyncClient {
    char joinPassword[32]={};
    Endpoint joinPasswordAddress={}, serverAddress={1,100};
    void ForgetJoinPassword();
    std::string attempt() {
        Packet msg;
        @PASSWORD@
        return msg.text;
    }
};
@FORGET@


constexpr int MAX_ASYNC_CLIENTS=3, SCS_ZOMBIE=1;
struct Slot { bool dropPending; int clientState; };
struct Server {
    Slot clients[MAX_ASYNC_CLIENTS]={{true,2},{true,SCS_ZOMBIE},{false,2}};
    int drops=0;
    void DropClient(int slot, const char *) {
        assert(slot==0 && !clients[slot].dropPending);
        ++drops;
    }
    void drain() {
        @DRAIN@
    }
};

constexpr int MAX_CLIENTS=2, GENTITYNUM_BITS=2, DECL_ENTITYDEF=1;
inline int UnpackEntitySpawnId(int id) { return id >> GENTITYNUM_BITS; }
constexpr int MAX_INSTANCES=2, ENTITYNUM_WORLD=3, ENTITYNUM_MAX_NORMAL=3;
struct idBitMsg {
    int bits, index, first=0;
    bool invalid=false;
    mutable int reads=0;
    int GetRemainingReadBits() const { return bits; }
    bool IsReadOverflowed() const { return invalid; }
    int ReadBits(int) const { ++reads; return index; }
    float ReadFloat() const { ++reads; return 0; }
    int ReadByte() const { ++reads; return first; }
    int ReadShort() const { ++reads; return 7; }
    int ReadLong() const { return ++reads==3 ? index : 42; }
};
struct idTypeInfo {
    int kind;
    bool IsType(int type) const { return kind==type; }
};
struct idEntity : idTypeInfo {
    int entityDefNumber;
    bool ClientReceiveEvent(int, int, const idBitMsg &) { return false; }
};
struct idPlayer : idEntity {
    int instance=0;
    static int GetClassType() { return 1; }
    int GetInstance() const { return instance; }
    void SetInstance(int i) { instance=i; }
    void SetArena(int) {}
    void ClientInstanceJoin() {}
    void ClientInstanceLeave() {}
};
struct rvInstance {
    int selected=-1, populated=0;
    void SetSpawnInstanceID(int i) { selected=i; }
    void PopulateFromMessage(int count,int start,int checksum) {
        assert(count==7 && start==2 && checksum==42);
        ++populated;
    }
};
struct idDeclEntityDef {
    struct Dict { const char *name; const char *GetString(const char *) const { return name; } } dict;
    int GetType() const { return DECL_ENTITYDEF; }
};
struct Decls {
    idDeclEntityDef defs[3]={{{"actor"}},{{"player"}},{{"unknown"}}};
    const idDeclEntityDef *DeclByIndex(int,int n,bool) { return n>=0 && n<3 ? &defs[n] : nullptr; }
} decls, *declManager=&decls;
namespace idClass {
    const idTypeInfo *GetClass(const char *s) {
        static const idTypeInfo actor{0}, player{1};
        if (std::strcmp(s,"actor")==0) return &actor;
        if (std::strcmp(s,"player")==0) return &player;
        return nullptr;
    }
}
struct Game {
    int spawnIds[4]={1,1,1,1}, firstFreeIndex=0, clears=0;
    idEntity *entities[4]={};
    idPlayer player{{{1},1}};
    rvInstance base;
    idPlayer *GetLocalPlayer() { return &player; }
    rvInstance *GetInstance(int) { return &base; }
    void InstanceClear() { ++clears; }
    void Warning(const char *, ...) {}
} gameLocal;
template<class type> struct idEntityPtr { int spawnId=0; bool SetSpawnId(int); };
#define ID_INLINE inline
template<class type>
@SPAWN@
@CLASS@

struct idMultiplayerGame { void ClientSetInstance(const idBitMsg &); };
@INSTANCE@
struct idVec3 { idVec3(float,float,float) {} };
enum { EVENT_TELEPORTPLAYER, EVENT_TELEPORTITEM };
struct idPlayerStart : idEntity {
    int teleports=0;
    bool ClientReceiveEvent(int,int,const idBitMsg &);
    void Event_TeleportEntity(idEntity *,bool,idVec3 = {0,0,0}) { ++teleports; }
};
@TELEPORT@

void checkMessages() {
    idMultiplayerGame match;
    gameLocal.entities[0]=&gameLocal.player;
    const idBitMsg incomplete{87,2,1};
    match.ClientSetInstance(incomplete);
    assert(!incomplete.reads);
    match.ClientSetInstance({88,1,1});
    match.ClientSetInstance({88,3,1});
    match.ClientSetInstance({88,2,2});
    match.ClientSetInstance({88,2,1,true});
    assert(!gameLocal.clears && gameLocal.base.selected==-1 && !gameLocal.base.populated);
    match.ClientSetInstance({88,2,1});
    assert(gameLocal.clears==1 && gameLocal.base.selected==1 && gameLocal.base.populated==1);
    idPlayerStart start{};
    const idBitMsg empty{0,0};
    assert(!start.ClientReceiveEvent(EVENT_TELEPORTPLAYER,0,empty));
    assert(!start.ClientReceiveEvent(EVENT_TELEPORTITEM,0,empty));
    assert(!empty.reads);
    assert(!start.ClientReceiveEvent(EVENT_TELEPORTPLAYER,0,{97,0}));
    assert(!start.ClientReceiveEvent(EVENT_TELEPORTITEM,0,{2,ENTITYNUM_WORLD}));
    assert(!start.teleports);
    assert(start.ClientReceiveEvent(EVENT_TELEPORTPLAYER,0,{98,0}));
    assert(start.teleports==1);
}

void checkEntities() {
    idEntity player{{1},1}, actor{{0},0};
    assert(SnapshotClassMatchesSlot(0,1,nullptr,1));
    assert(SnapshotClassMatchesSlot(2,0,nullptr,1));
    assert(!SnapshotClassMatchesSlot(0,0,nullptr,1));
    assert(!SnapshotClassMatchesSlot(2,1,nullptr,1));
    assert(!SnapshotClassMatchesSlot(0,0,&actor,1));
    assert(!SnapshotClassMatchesSlot(2,2,nullptr,1));
    assert(!SnapshotClassMatchesSlot(0,3,nullptr,1));
    assert(SnapshotClassMatchesSlot(0,1,&actor,2));
    idEntityPtr<idPlayer> ref;
    gameLocal.entities[0]=&player;
    gameLocal.entities[2]=&actor;
    assert(ref.SetSpawnId(4));
    assert(!ref.SetSpawnId(6) && ref.spawnId==4);
    assert(!ref.SetSpawnId(5) && ref.spawnId==4);
    assert(!ref.SetSpawnId(8) && ref.spawnId==4);
}

int main() {
    Server server;
    server.drain();
    server.drain();
    assert(server.drops==1 && !server.clients[1].dropPending);
    checkMessages();
    checkEntities();
    idInternalCVar setting;
    registry.cvars.push_back(&setting);
    const auto save = [&] {
        idFile file;
        registry.WriteFlaggedVariables(CVAR_ARCHIVE,"seta",&file);
        return file.bytes;
    };
    const auto original=save();
    assert(original=="seta choice \"local\"\n");
    for (const char *bad : {"a\rb","a\nb","a\"b","a\tb","a\x7f"}) {
        setting.Set(bad,true,true);
        assert(setting.valueString=="local" && save()==original);
        setting.Set(bad,true,false);
        assert(save().empty());
        setting.Set("local",true,false);
    }
    registry.modified=0;
    setting.Set("temporary",true,true);
    setting.Set("updated",true,true);
    assert(setting.valueString=="updated" && !(registry.modified&CVAR_ARCHIVE));
    assert(save()==original);
    setting.Set("user path\\file;keep",true,false);
    assert(save()=="seta choice \"user path\\file;keep\"\n" && (registry.modified&CVAR_ARCHIVE));
    setting.nameString="invalid name";
    assert(save().empty());
    setting.nameString="choice";
    setting.flags |= CVAR_PRIVATE;
    assert(save().empty());
    idAsyncClient client;
    registry.supplied="test";
    assert(client.attempt()=="test" && registry.supplied.empty());
    assert(client.attempt()=="test");
    ++client.serverAddress.port;
    assert(client.attempt().empty());
    registry.supplied="next";
    assert(client.attempt()=="next");
    ++client.serverAddress.host;
    assert(client.attempt().empty());
    registry.supplied="retry";
    assert(client.attempt()=="retry");
    client.ForgetJoinPassword();
    assert(client.attempt().empty());
}
"""


def exercise():
    cvars = read("src/framework/CVarSystem.cpp")
    client = read("src/framework/async/AsyncClient.cpp")
    setup = method(client, "void idAsyncClient::SetupConnection(")
    end = "msg.WriteString( joinPassword, -1 );"
    source = SUPPORT.replace("@SET@", method(cvars, "void idInternalCVar::Set("))
    source = source.replace("@ARCHIVE@", next(line.strip() for line in cvars.splitlines() if "ArchiveValue() const" in line))
    source = source.replace("@WRITE@", method(cvars, "void idCVarSystemLocal::WriteFlaggedVariables("))
    source = source.replace("@FORGET@", method(client, "void idAsyncClient::ForgetJoinPassword("))
    source = source.replace("@PASSWORD@", setup[setup.index("const char *provided"):setup.index(end)+len(end)])
    server = read("src/framework/async/AsyncServer.cpp")
    frame = method(server, "void idAsyncServer::RunFrame(")
    first = frame.rindex("for ( int slot =", 0, frame.index("dropPending"))
    source = source.replace("@DRAIN@", frame[first:frame.index("CheckClientTimeouts();", first)])
    game = "src/game/"
    source = source.replace("@CLASS@", method(read(game+"Game_network.cpp"), "static bool SnapshotClassMatchesSlot("))
    source = source.replace("@SPAWN@", method(read(game+"Game_local.h"), "ID_INLINE bool idEntityPtr<type>::SetSpawnId("))
    source = source.replace("@INSTANCE@", method(read(game+"MultiplayerGame.cpp"), "void idMultiplayerGame::ClientSetInstance("))
    source = source.replace("@TELEPORT@", method(read(game+"Misc.cpp"), "bool idPlayerStart::ClientReceiveEvent("))
    compiler = next((shutil.which(name) for name in ("clang++", "g++", "c++") if shutil.which(name)), None)
    if not compiler:
        raise RuntimeError("A C++17 compiler is required")
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="trust-") as folder:
        cpp = Path(folder) / "settings.cpp"
        binary = cpp.with_suffix(".exe")
        cpp.write_text(source, encoding="utf-8")
        env = dict(os.environ, TMPDIR=folder, TMP=folder, TEMP=folder)
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-I", str(ROOT), str(cpp), "-o", str(binary)],
                       env=env, check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == "__main__":
    source_checks()
    exercise()
    print("multiplayer_trust: ok")
