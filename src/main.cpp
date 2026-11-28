// Simple Denser Peds (SDP) - GTA SA 1.0 US pedestrian spawner
// Target: GTA SA 1.0 US
//
// Why: the game's own spawner has a target (m_NumOther_Peds) that can reach 90,
// but the actual count stays around 20. The limiter is the spawn *rate*, not the cap.
// So we add pedestrians ourselves via CPopulation::AddPed when the target is not met.

#include "plugin.h"

#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "common.h"
#include "CPool.h"
#include "CPed.h"
#include "CCopPed.h"
#include "CFont.h"
#include "CRGBA.h"
#include "ePedType.h"
#include "CPopulation.h"
#include "CStreaming.h"
#include "CWorld.h"
#include "CVector.h"
#include "CCivilianPed.h"
#include "CPedIntelligence.h"
#include "CTaskManager.h"
#include "CTaskComplexWanderStandard.h"
#include "eMoveState.h"
#include "CGangs.h"
#include "CPedGroups.h"
#include "CPedPlacement.h"
#include "CVisibilityPlugins.h"
#include "CColPoint.h"
#include "eSurfaceType.h"
#include "CZoneInfo.h"
#include "CPathFind.h"
#include "CPathNode.h"

#include <vector>
#include <algorithm>
#include <unordered_set>
#include <unordered_map>
#include <vector>

using namespace plugin;

namespace {

// ---- 1.0 US addresses (match plugin-sdk plugin_sa/game_sa/*.cpp) ----
constexpr uintptr_t A_PED_DENSITY         = 0x8D2530;
constexpr uintptr_t A_MAX_PEDS_IN_USE     = 0x8D2538;
constexpr uintptr_t A_PEDS_IN_USE_INT     = 0x8D253C;
constexpr uintptr_t A_TOTAL_PEDS          = 0xC0EC28;
constexpr uintptr_t A_ZONE_MAX_PEDS       = 0xC0E798;
constexpr uintptr_t A_TIME_INDEX          = 0xC0BC74;
constexpr uintptr_t A_ZONE_TYPE           = 0xC0BC6C;
constexpr uintptr_t A_PED_POOL            = 0xB74490;
constexpr uintptr_t A_NUM_PEDS_LOADED     = 0x8E4BB0;
constexpr uintptr_t A_PEDS_LOADED         = 0x8E4C00;
constexpr uintptr_t A_NUM_OTHER_PEDS      = 0xC0BC40;
constexpr uintptr_t A_NUM_COPS_PEDS       = 0xC0BC44;
constexpr uintptr_t A_NUM_GANGS_PEDS      = 0xC0BC48;
constexpr uintptr_t A_NUM_DEALERS_PEDS    = 0xC0E978;
constexpr uintptr_t A_PERC_OTHER          = 0xC0BC4C;
constexpr uintptr_t A_PERC_COPS           = 0xC0BC50;
constexpr uintptr_t A_PERC_GANGS          = 0xC0BC54;
constexpr uintptr_t A_PERC_DEALERS        = 0xC0BC58;
constexpr uintptr_t A_GANG_AREA           = 0xC0BC5C; // bool CPopCycle::m_bCurrentZoneIsGangArea
constexpr uintptr_t A_ZONE_INFO_PTR       = 0xC0BC68; // CZoneInfo* CPopCycle::m_pCurrZoneInfo
constexpr uintptr_t A_PED_Z_OFFSET        = 0x858624; // float, vanilla ped origin offset
constexpr uintptr_t A_ADD_PED             = 0x612710; // CPed* CPopulation::AddPed
constexpr uintptr_t A_ADD_TO_POPULATION   = 0x614720; // bool CPopulation::AddToPopulation(float,float,float,float)

constexpr int POPCYCLE_TABLE_SIZE = 480;
constexpr float PI_F = 3.14159265f;
constexpr int DEBUG_SPAWN_LOGS = 10; // log the first N spawn attempts in detail

template <typename T>
T &At(uintptr_t address) {
    return *reinterpret_cast<T *>(address);
}

struct Config {
    bool hud = true;
    int  logIntervalMs = 1000;
    int  maxPedsOverride = 0;
    bool dumpPopcycle = true;
    bool spawnerEnabled = true;
    int  targetMax = 120;
    int  zoneTarget[20] = {};
    int  perSecond = 12;
    int  boostCalls = 0;
    float minDistance = 20.0f;
    float maxDistance = 45.0f;
    float nodeCacheRadius = 130.0f;
    int   nodeCacheMax = 6000;
    bool wander = true;
    int  warmupMs = 5000;
    bool gangEnable = false;
    float gangShare = 0.25f;
    bool gangUseGamePlacer = false;
    bool gangKeepQuota = true;
    bool debug = false;
    int  fadeMs = 0;
    bool pedSpacingEnable = true;
    float pedSpacing = 1.3f;
    float pedSpacingZ = 2.0f;
    bool countOurPeds = true;
    bool useAddPed = false;
};

Config g_cfg;
std::string g_dir;
FILE *g_log = nullptr;
bool g_started = false;
uint64_t g_lastSample = 0;
uint64_t g_lastTick = 0;
double g_spawnBudget = 0.0;
int g_spawnedTotal = 0;
int g_spawnedThisSecond = 0;
int g_spawnAttempts = 0;
uint64_t g_sessionStart = 0;
uint64_t g_lastRefDump = 0;
char g_hud[256] = { 0 };
char g_hud2[128] = { 0 };
uint32_t g_rng = 0x9E3779B9u;

constexpr int RECENT_SPAWNS = 48;
constexpr uint64_t RECENT_TTL_MS = 4000;
CVector g_recentPos[RECENT_SPAWNS];
uint64_t g_recentTime[RECENT_SPAWNS] = {};
int g_recentIdx = 0;
int g_recentFilled = 0;
int g_failNoModel = 0;
int g_failNotLoaded = 0;
int g_failNoNode = 0;
int g_gangTotal = 0;
int g_candZFail = 0;
int g_candClearFail = 0;
std::unordered_set<CPed *> g_ourPeds;

uint32_t Rng() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

float RndRange(float lo, float hi) {
    return lo + (hi - lo) * (static_cast<float>(Rng() & 0xFFFFFF) / static_cast<float>(0xFFFFFF));
}

std::string ModuleDir() {
    HMODULE mod = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&ModuleDir), &mod);
    char path[MAX_PATH] = { 0 };
    if (!mod || !GetModuleFileNameA(mod, path, MAX_PATH))
        return std::string(".");
    std::string s(path);
    const size_t pos = s.find_last_of("\\/");
    return pos == std::string::npos ? std::string(".") : s.substr(0, pos);
}

std::string IniPath() { return g_dir + "\\SimpleDenserPeds.ini"; }
std::string LogPath() { return g_dir + "\\SimpleDenserPeds.log"; }

void WriteDefaultIni() {
    const std::string path = IniPath();
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return;
    FILE *f = nullptr;
    if (fopen_s(&f, path.c_str(), "w") != 0 || !f)
        return;
    std::fputs(
        "; SimpleDenserPeds.ini - read once at startup\n"
        "\n"
        "[General]\n"
        "; 1 = live counter in the top-left corner\n"
        "Hud=1\n"
        "LogIntervalMs=1000\n"
        "\n"
        "[Spawner]\n"
        "Enable=1\n"
        "; default target for every zone type\n"
        "TargetMax=120\n"
        "; peds created per second while below target\n"
        "PerSecond=12\n"
        "; extra CPopulation::ManagePopulation calls per frame (0 = off): turns the\n"
        "; game's own spawner up instead of adding peds ourselves\n"
        "BoostCalls=0\n"
        "; placement ring, must stay inside the game's own despawn radius\n"
        "; RULE: MaxDistance <= MixSets PedDespawnOffScr (take ~0.8x of it),\n"
        ";       MinDistance >= 20 (below that peds pop in right in front of you).\n"
        "; This plugin never reads the game's spawn/despawn/draw-distance values:\n"
        "; if you change them in MixSets, change these two numbers to match.\n"
        "MinDistance=20\n"
        "MaxDistance=45\n"
        "\n"
        "[Gangs]\n"
        "; 1 = in gang areas, a share of the spawns are gang members\n"
        "Enable=0\n"
        "; share of the target that may be gang members (0.25 = 25%)\n"
        "ShareOfTarget=0.25\n"
        "; 0 = create the gang ped ourselves, 1 = use CPopulation::PlaceGangMembers\n"
        "; (the game's own gang placement: vanilla stats, group and chat behaviour)\n"
        "UseGamePlacer=0\n"
        "; 1 = our gang peds are left out of the population counters, so the game's\n"
        "; own gang groups keep spawning (0 = count them, vanilla gangs stop)\n"
        "KeepVanillaGangQuota=1\n"
        "\n"
        "[Zones]\n"
        "; Per zone-type target. The index is CPopCycle's zone type; the HUD shows\n"
        "; the current one as 'zone=N'. Set -1 to fall back to TargetMax.\n"
        "Zone0=-1\nZone1=-1\nZone2=-1\nZone3=-1\nZone4=-1\n"
        "Zone5=-1\nZone6=-1\nZone7=-1\nZone8=-1\nZone9=-1\n"
        "Zone10=-1\nZone11=-1\nZone12=-1\nZone13=-1\nZone14=-1\n"
        "Zone15=-1\nZone16=-1\nZone17=-1\nZone18=-1\nZone19=-1\n"
        "\n"
        "[Advanced]\n"
        "; 1 = spawned peds walk (needs a path node under their feet)\n"
        "Wander=1\n"
        "; do not spawn during the first N ms of a session\n"
        "WarmupMs=5000\n"
        "; radius used when caching pedestrian path nodes; must cover MaxDistance\n"
        "NodeCacheRadius=130\n"
        "; hard cap on how many nodes are cached (raise for very large radii)\n"
        "NodeCacheMaxNodes=6000\n"
        "; 1 = dumps the 480-entry popcycle cap table into the log at startup\n"
        "DumpPopcycle=1\n"
        "; 0 = never touch CPopulation::MaxNumberOfPedsInUse\n"
        "MaxPedsInUse=0\n"
        "; 1 = register our peds in CPopulation's counters; 0 = leave them unregistered\n"
        "; (unregistered peds stop crowding out the game's own spawner, but may be culled)\n"
        "CountOurPeds=1\n"
        "; 1 = create peds through CPopulation::AddPed (vanilla init) instead of raw new\n"
        "UseAddPed=1\n"
        "; 1 = fade new peds in with the game's own clump-alpha ramp, 0 = off\n"
        "FadeMs=1\n"
        "; 1 = keep a minimum distance to every existing pedestrian, 0 = off\n"
        "PedSpacingEnable=1\n"
        "; minimum distance in metres to any existing ped\n"
        "PedSpacing=1.3\n"
        "; vertical tolerance: peds on another level do not count\n"
        "PedSpacingZ=2.0\n"
        "; 1 = verbose per-spawn diagnostics in the log (noisy)\n"
        "Debug=0\n",
        f);
    std::fclose(f);
}

void LoadIni() {
    WriteDefaultIni();
    const std::string path = IniPath();
    g_cfg.hud = GetPrivateProfileIntA("General", "Hud", 1, path.c_str()) != 0;
    g_cfg.logIntervalMs = GetPrivateProfileIntA("General", "LogIntervalMs", 1000, path.c_str());
    if (g_cfg.logIntervalMs < 100) g_cfg.logIntervalMs = 100;
    g_cfg.spawnerEnabled = GetPrivateProfileIntA("Spawner", "Enable", 1, path.c_str()) != 0;
    g_cfg.targetMax = GetPrivateProfileIntA("Spawner", "TargetMax", 120, path.c_str());
    if (g_cfg.targetMax < 1) g_cfg.targetMax = 1;

    char key[32] = { 0 };
    for (int i = 0; i < 20; i++) {
        std::snprintf(key, sizeof(key), "Zone%d", i);
        g_cfg.zoneTarget[i] = GetPrivateProfileIntA("Zones", key, -1, path.c_str());
    }

    g_cfg.perSecond = GetPrivateProfileIntA("Spawner", "PerSecond", 12, path.c_str());
    g_cfg.boostCalls = GetPrivateProfileIntA("Spawner", "BoostCalls", 0, path.c_str());
    if (g_cfg.boostCalls < 0) g_cfg.boostCalls = 0;
    if (g_cfg.boostCalls > 20) g_cfg.boostCalls = 20;
    if (g_cfg.perSecond < 1) g_cfg.perSecond = 1;
    if (g_cfg.perSecond > 200) g_cfg.perSecond = 200;

    char buf[64] = { 0 };
    GetPrivateProfileStringA("Spawner", "MinDistance", "20", buf, sizeof(buf), path.c_str());
    g_cfg.minDistance = static_cast<float>(atof(buf));
    GetPrivateProfileStringA("Spawner", "MaxDistance", "45", buf, sizeof(buf), path.c_str());
    g_cfg.maxDistance = static_cast<float>(atof(buf));
    if (g_cfg.maxDistance < g_cfg.minDistance + 5.0f)
        g_cfg.maxDistance = g_cfg.minDistance + 5.0f;
    if (g_cfg.maxDistance > 1000.0f)
        g_cfg.maxDistance = 1000.0f;

    char cacheBuf[32] = { 0 };
    GetPrivateProfileStringA("Advanced", "NodeCacheRadius", "130", cacheBuf, sizeof(cacheBuf), path.c_str());
    g_cfg.nodeCacheRadius = static_cast<float>(atof(cacheBuf));
    if (g_cfg.nodeCacheRadius < 50.0f) g_cfg.nodeCacheRadius = 50.0f;
    if (g_cfg.nodeCacheRadius > 1000.0f) g_cfg.nodeCacheRadius = 1000.0f;
    if (g_cfg.nodeCacheRadius < g_cfg.maxDistance + 20.0f)
        g_cfg.nodeCacheRadius = g_cfg.maxDistance + 20.0f;

    g_cfg.nodeCacheMax = GetPrivateProfileIntA("Advanced", "NodeCacheMaxNodes", 6000, path.c_str());
    if (g_cfg.nodeCacheMax < 100) g_cfg.nodeCacheMax = 100;
    if (g_cfg.nodeCacheMax > 50000) g_cfg.nodeCacheMax = 50000;

    g_cfg.wander = GetPrivateProfileIntA("Advanced", "Wander", 1, path.c_str()) != 0;
    g_cfg.warmupMs = GetPrivateProfileIntA("Advanced", "WarmupMs", 5000, path.c_str());
    if (g_cfg.warmupMs < 0) g_cfg.warmupMs = 0;
    g_cfg.dumpPopcycle = GetPrivateProfileIntA("Advanced", "DumpPopcycle", 1, path.c_str()) != 0;
    g_cfg.maxPedsOverride = GetPrivateProfileIntA("Advanced", "MaxPedsInUse", 0, path.c_str());
    g_cfg.debug = GetPrivateProfileIntA("Advanced", "Debug", 0, path.c_str()) != 0;
    g_cfg.fadeMs = GetPrivateProfileIntA("Advanced", "FadeMs", 0, path.c_str());
    g_cfg.pedSpacingEnable = GetPrivateProfileIntA("Advanced", "PedSpacingEnable", 1, path.c_str()) != 0;
    char spacingBuf[32] = { 0 };
    GetPrivateProfileStringA("Advanced", "PedSpacing", "1.3", spacingBuf, sizeof(spacingBuf), path.c_str());
    g_cfg.pedSpacing = static_cast<float>(atof(spacingBuf));
    if (g_cfg.pedSpacing < 0.0f) g_cfg.pedSpacing = 0.0f;
    if (g_cfg.pedSpacing > 10.0f) g_cfg.pedSpacing = 10.0f;
    char spacingZBuf[32] = { 0 };
    GetPrivateProfileStringA("Advanced", "PedSpacingZ", "2.0", spacingZBuf, sizeof(spacingZBuf), path.c_str());
    g_cfg.pedSpacingZ = static_cast<float>(atof(spacingZBuf));
    if (g_cfg.pedSpacingZ < 0.5f) g_cfg.pedSpacingZ = 0.5f;
    if (g_cfg.fadeMs < 0) g_cfg.fadeMs = 0;
    if (g_cfg.fadeMs > 5000) g_cfg.fadeMs = 5000;
    g_cfg.countOurPeds = GetPrivateProfileIntA("Advanced", "CountOurPeds", 1, path.c_str()) != 0;
    g_cfg.useAddPed = GetPrivateProfileIntA("Advanced", "UseAddPed", 0, path.c_str()) != 0;
    g_cfg.gangEnable = GetPrivateProfileIntA("Gangs", "Enable", 0, path.c_str()) != 0;
    char shareBuf[32] = { 0 };
    GetPrivateProfileStringA("Gangs", "ShareOfTarget", "0.25", shareBuf, sizeof(shareBuf), path.c_str());
    g_cfg.gangShare = static_cast<float>(atof(shareBuf));
    if (g_cfg.gangShare < 0.0f) g_cfg.gangShare = 0.0f;
    if (g_cfg.gangShare > 1.0f) g_cfg.gangShare = 1.0f;
    g_cfg.gangUseGamePlacer = GetPrivateProfileIntA("Gangs", "UseGamePlacer", 0, path.c_str()) != 0;
    g_cfg.gangKeepQuota = GetPrivateProfileIntA("Gangs", "KeepVanillaGangQuota", 1, path.c_str()) != 0;
}

void ClearFades();

void Logf(const char *fmt, ...) {
    if (!g_log) {
        if (fopen_s(&g_log, LogPath().c_str(), "a") != 0 || !g_log)
            return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(g_log, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_log, fmt, args);
    va_end(args);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

// Vectored handler: records the faulting address and raw stack so a crash inside
// gta_sa.exe can be attributed even when no dump is produced.
int PedPoolUsed();
int PedPoolSize();

LONG WINAPI CrashLogger(EXCEPTION_POINTERS *ep) {
    static bool inHandler = false;
    if (inHandler)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != 0xC0000005 && ep->ExceptionRecord->ExceptionCode != 0xC00000FD)
        return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionFlags != 0)
        return EXCEPTION_CONTINUE_SEARCH; // skip continuable/first-chance noise

    inHandler = true;
    const auto *rec = ep->ExceptionRecord;
    const CONTEXT *ctx = ep->ContextRecord;
    Logf("[CRASH-9c11] code=%08X addr=%08X", rec->ExceptionCode, static_cast<unsigned int>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress)));
    {
        // Which module owns the fault address? Turns "addr=7150A479" into
        // "SimpleDenserPeds.asi+0x10A479".
        HMODULE h = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(rec->ExceptionAddress), &h) && h) {
            char modPath[MAX_PATH] = { 0 };
            GetModuleFileNameA(h, modPath, MAX_PATH);
            const char *name = std::strrchr(modPath, '\\');
            name = name ? name + 1 : modPath;
            Logf("[CRASH-9c11] fault in %s+0x%X", name,
                 static_cast<unsigned int>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress) - reinterpret_cast<uintptr_t>(h)));
        } else {
            Logf("[CRASH-9c11] fault address not inside any loaded module");
        }
    }
    Logf("[CRASH-9c11] eip=%08X esp=%08X ebp=%08X total=%u pool=%d/%d spawned=%d",
         ctx->Eip, ctx->Esp, ctx->Ebp,
         At<unsigned int>(A_TOTAL_PEDS), PedPoolUsed(), PedPoolSize(), g_spawnedTotal);
    for (int i = 0; i < 24; i++) {
        const DWORD v = ((const DWORD *)ctx->Esp)[i];
        Logf("[CRASH-9c11] stack[%02d]=%08X", i, v);
    }
    inHandler = false;
    return EXCEPTION_CONTINUE_SEARCH;
}

int PedPoolUsed() {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    return pool ? pool->GetNoOfUsedSpaces() : 0;
}

int PedPoolSize() {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    return pool ? pool->m_nSize : 0;
}

void DumpStatic() {
    Logf("MaxNumberOfPedsInUse=%u", At<unsigned int>(A_MAX_PEDS_IN_USE));
    Logf("NumberOfPedsInUseInterior=%u", At<unsigned int>(A_PEDS_IN_USE_INT));
    Logf("PedDensityMultiplier=%.4f", At<float>(A_PED_DENSITY));
    Logf("ms_nTotalPeds=%u", At<unsigned int>(A_TOTAL_PEDS));
    Logf("pedPool used=%d size=%d", PedPoolUsed(), PedPoolSize());
    Logf("ms_numPedsLoaded=%u", At<unsigned int>(A_NUM_PEDS_LOADED));

    char models[256] = { 0 };
    int written = 0;
    for (int i = 0; i < 8; i++) {
        const uint32_t v = At<uint32_t>(A_PEDS_LOADED + i * 4);
        written += std::snprintf(models + written, sizeof(models) - written, "%s%u", i ? "," : "", v);
    }
    Logf("pedsLoaded[8]=%s", models);

    if (!g_cfg.dumpPopcycle)
        return;

    const auto *table = reinterpret_cast<const unsigned char *>(A_ZONE_MAX_PEDS);
    Logf("popcycle m_nMaxNumPeds[480] dump:");
    for (int row = 0; row < POPCYCLE_TABLE_SIZE / 24; row++) {
        char line[512] = { 0 };
        int pos = std::snprintf(line, sizeof(line), "  [%3d] ", row * 24);
        for (int col = 0; col < 24; col++)
            pos += std::snprintf(line + pos, sizeof(line) - pos, "%4u", table[row * 24 + col]);
        Logf("%s", line);
    }
}

void ApplyOverride() {
    if (g_cfg.maxPedsOverride <= 0) {
        Logf("override: disabled (MaxPedsInUse=0)");
        return;
    }
    const unsigned int before = At<unsigned int>(A_MAX_PEDS_IN_USE);
    At<unsigned int>(A_MAX_PEDS_IN_USE) = static_cast<unsigned int>(g_cfg.maxPedsOverride);
    Logf("override: MaxNumberOfPedsInUse %u -> %u", before, At<unsigned int>(A_MAX_PEDS_IN_USE));
}

void BeginSession(const char *reason) {
    Logf("=== session begin (%s) ===", reason);
    DumpStatic();
    ApplyOverride();
    Logf("config: enable=%d wander=%d useAddPed=%d targetMax=%d perSec=%d dist=%.0f..%.0f debug=%d",
         g_cfg.spawnerEnabled ? 1 : 0, g_cfg.wander ? 1 : 0, g_cfg.useAddPed ? 1 : 0,
         g_cfg.targetMax, g_cfg.perSecond,
         g_cfg.minDistance, g_cfg.maxDistance, g_cfg.debug ? 1 : 0);
    Logf("config: pedSpacingEnable=%d pedSpacing=%.2f pedSpacingZ=%.2f fadeMs=%d nodeCacheRadius=%.0f nodeCacheMax=%d",
         g_cfg.pedSpacingEnable ? 1 : 0, g_cfg.pedSpacing, g_cfg.pedSpacingZ, g_cfg.fadeMs,
         g_cfg.nodeCacheRadius, g_cfg.nodeCacheMax);
    Logf("spawner: enable=%d targetMax=%d perSec=%d dist=%.0f..%.0f",
         g_cfg.spawnerEnabled ? 1 : 0, g_cfg.targetMax, g_cfg.perSecond,
         g_cfg.minDistance, g_cfg.maxDistance);
    g_lastSample = 0;
    ClearFades();
    g_lastTick = GetTickCount64();
    g_sessionStart = g_lastTick;
    g_spawnBudget = 0.0;
    g_spawnedTotal = 0;
    g_spawnedThisSecond = 0;
    g_spawnAttempts = 0;
    g_gangTotal = 0;
    g_ourPeds.clear();
    g_recentIdx = 0;
    g_recentFilled = 0;
}

int PickLoadedPedModel() {
    if (At<unsigned int>(A_NUM_PEDS_LOADED) == 0)
        return -1;
    int candidates[8];
    int count = 0;
    for (int i = 0; i < 8; i++) {
        const uint32_t v = At<uint32_t>(A_PEDS_LOADED + i * 4);
        if (v < 400u)
            candidates[count++] = static_cast<int>(v);
    }
    if (count == 0)
        return -1;
    return candidates[Rng() % static_cast<uint32_t>(count)];
}

// --- pedestrian path-node cache -------------------------------------------------
// Peds created off the path network break the wander task (and look wrong).
// We cache nearby ped path nodes and spawn on them instead.
struct NodeCache {
    std::vector<CVector> nodes;
    uint64_t builtAt = 0;
    float centerX = 0.0f;
    float centerY = 0.0f;
    bool valid = false;
};
NodeCache g_nodeCache;
std::vector<CVector> g_carNodes; // car path links near the player (road centres)

// Recently used spawn positions: prevents several peds landing on one node.

bool TooCloseToRecentSpawn(float x, float y) {
    const uint64_t now = GetTickCount64();
    for (int i = 0; i < g_recentFilled; i++) {
        if (now - g_recentTime[i] > RECENT_TTL_MS)
            continue; // entry expired: without this the ring deadlocks when the
                      // player stands still on a small node cluster
        const float dx = g_recentPos[i].x - x;
        const float dy = g_recentPos[i].y - y;
        if (dx * dx + dy * dy < 2.5f * 2.5f)
            return true;
    }
    return false;
}

void RecordSpawnPosition(const CVector &p) {
    g_recentPos[g_recentIdx] = p;
    g_recentTime[g_recentIdx] = GetTickCount64();
    g_recentIdx = (g_recentIdx + 1) % RECENT_SPAWNS;
    if (g_recentFilled < RECENT_SPAWNS)
        g_recentFilled++;
}

void RebuildNodeCache(const CPed *player) {
    const CVector p = player->GetPosition();
    g_nodeCache.nodes.clear();
    g_nodeCache.builtAt = GetTickCount64();
    g_nodeCache.centerX = p.x;
    g_nodeCache.centerY = p.y;

    const float maxD2 = g_cfg.nodeCacheRadius * g_cfg.nodeCacheRadius;
    unsigned int totalAll = 0, totalVeh = 0, totalPed = 0, skippedAreas = 0;
    unsigned int flagRejected = 0;

    for (int area = 0; area < NUM_PATH_MAP_AREAS + NUM_PATH_INTERIOR_AREAS; area++) {
        CPathNode *arr = ThePaths.m_pPathNodes[area];
        const unsigned int allCount = ThePaths.m_dwNumNodes[area];
        const unsigned int vehicleCount = ThePaths.m_dwNumVehicleNodes[area];
        const unsigned int pedCount = ThePaths.m_dwNumPedNodes[area];
        if (!arr || allCount == 0 || allCount > 200000u)
            continue;
        // The per-area node array stores vehicle nodes first, then pedestrian
        // nodes. Only the pedestrian tail may be used for spawning pedestrians.
        if (vehicleCount > allCount || pedCount > allCount ||
            vehicleCount + pedCount != allCount) {
            skippedAreas++;
            continue;
        }
        totalAll += allCount;
        totalVeh += vehicleCount;
        totalPed += pedCount;

        for (unsigned int i = vehicleCount; i < vehicleCount + pedCount; i++) {
            CPathNode &n = arr[i];
            // Nodes the game itself marks as unusable for wandering.
            if (n.SwitchedOff || n.SwitchedOffOriginal || n.DontWanderHere || n.InteriorNode ||
                n.WaterNode || n.RoadBlock) {
                flagRejected++;
                continue;
            }
            const CVector v = n.GetNodeCoors();
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                continue;
            if (std::fabs(v.x) > 3200.0f || std::fabs(v.y) > 3200.0f)
                continue;
            const float dx = v.x - p.x;
            const float dy = v.y - p.y;
            if (dx * dx + dy * dy > maxD2)
                continue;
            g_nodeCache.nodes.push_back(v);
        }
        if (g_nodeCache.nodes.size() > static_cast<size_t>(g_cfg.nodeCacheMax))
            break;
    }

    g_nodeCache.valid = true;
    if (g_cfg.debug) {
        Logf("[DEBUG-7f3a] node cache: %u nodes around %.1f %.1f (all=%u veh=%u ped=%u flagRejected=%u badAreas=%u)",
             static_cast<unsigned>(g_nodeCache.nodes.size()), p.x, p.y,
             totalAll, totalVeh, totalPed, flagRejected, skippedAreas);
        if (!g_nodeCache.nodes.empty()) {
            const CVector &v = g_nodeCache.nodes.front();
            Logf("[DEBUG-7f3a] first node sample: %.1f %.1f %.1f", v.x, v.y, v.z);
        }
    }
}
int g_lastInBand = 0, g_lastZOk = 0, g_lastRecentOk = 0, g_lastGroundOk = 0;
int g_existReject = 0;

// ---- anti-overlap -----------------------------------------------------------
// Positions of every existing pedestrian, rebuilt once per spawn attempt. Doing
// the pool scan inside the per-candidate loop is what made large crowds cost
// frames in an earlier version.
static std::vector<CVector> g_pedSnapshot;

void BuildPedSnapshot(const CPed *player) {
    g_pedSnapshot.clear();
    if (!g_cfg.pedSpacingEnable || g_cfg.pedSpacing <= 0.0f)
        return;
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    if (!pool)
        return;
    g_pedSnapshot.reserve(pool->m_nSize);
    for (int i = 0; i < pool->m_nSize; i++) {
        CPed *other = pool->GetAt(i);
        if (!other || other == player)
            continue;
        g_pedSnapshot.push_back(other->GetPosition());
    }
}

bool TooCloseToExistingPed(const CVector &pos) {
    if (!g_cfg.pedSpacingEnable || g_cfg.pedSpacing <= 0.0f)
        return false;
    const float minD2 = g_cfg.pedSpacing * g_cfg.pedSpacing;
    for (const CVector &q : g_pedSnapshot) {
        const float dx = q.x - pos.x;
        const float dy = q.y - pos.y;
        if (dx * dx + dy * dy >= minD2)
            continue;
        // A ped on a bridge or another floor is not in the way.
        if (std::fabs(q.z - pos.z) > g_cfg.pedSpacingZ)
            continue;
        return true;
    }
    return false;
}

bool FindNodeSpawnPoint(const CPed *player, CVector &out) {
    g_lastInBand = g_lastZOk = g_lastRecentOk = g_lastGroundOk = 0;
    g_candZFail = g_candClearFail = 0;
    g_existReject = 0;
    if (!g_nodeCache.valid || g_nodeCache.nodes.empty())
        return false;
    const CVector p = player->GetPosition();
    // Never reach past the game's own despawn radius (vanilla off-screen 54.5 m).
    // Distance from the player, entirely driven by the ini. The old hard-coded
    // 54 m clamp is gone; NodeCacheRadius has to cover it.
    const float maxD = g_cfg.maxDistance;

    BuildPedSnapshot(player);

    // Step 1: collect every node that passes the cheap spatial filters.
    static std::vector<int> candidates;
    candidates.clear();
    for (int i = 0; i < static_cast<int>(g_nodeCache.nodes.size()); i++) {
        const CVector &v = g_nodeCache.nodes[i];
        const float dx = v.x - p.x;
        const float dy = v.y - p.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < g_cfg.minDistance || dist > maxD)
            continue;
        g_lastInBand++;
        if (std::fabs(v.z - p.z) > 5.0f)
            continue;
        g_lastZOk++;
        if (TooCloseToRecentSpawn(v.x, v.y))
            continue;
        g_lastRecentOk++;
        if (TooCloseToExistingPed(v)) {
            g_existReject++;
            continue;
        }
        candidates.push_back(i);
    }
    if (candidates.empty()) {
        if (g_lastInBand > 0 && g_lastZOk > 0) {
            g_recentFilled = 0;
            g_recentIdx = 0;
        }
        return false;
    }

    // Step 2: random start, but let the game's own placement checks decide.
    const uint32_t start = Rng() % static_cast<uint32_t>(candidates.size());
    const int limit = (std::min)(static_cast<int>(candidates.size()), 30);
    for (int k = 0; k < limit; k++) {
        const CVector &v = g_nodeCache.nodes[candidates[(start + k) % candidates.size()]];
        // Vanilla sequence from CPopulation::AddToPopulation: sample the ground
        // height at (x, y, z + K) and add K to get the ped origin height.
        bool found = false;
        const float kZ = At<float>(A_PED_Z_OFFSET);
        const float groundZ = CWorld::FindGroundZFor3DCoord(v.x, v.y, v.z + kZ, &found, nullptr);
        if (!found) {
            g_candZFail++;
            continue;
        }
        CVector pos(v.x, v.y, groundZ + kZ);
        if (std::fabs(pos.z - p.z) > 5.0f) {
            g_candZFail++;
            continue;
        }
        // Vanilla: refuse spots occupied by vehicles, other peds or objects.
        if (!CPedPlacement::IsPositionClearForPed(&pos, 0.6f, 0, nullptr, 1, 1, 1)) {
            g_candClearFail++;
            continue;
        }
        out = pos;
        g_lastGroundOk = 1;
        return true;
    }
    return false;
}
// ---- fade-in for newly created peds ---------------------------------------
constexpr int MAX_FADES = 96;
struct FadeEntry {
    CPed *ped = nullptr;
    int index = -1;
    uint64_t start = 0;
};
FadeEntry g_fades[MAX_FADES];
int g_fadeNext = 0;

void RegisterFade(CPed *ped) {
    if (!ped || g_cfg.fadeMs <= 0)
        return;
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    if (!pool)
        return;
    const int index = pool->GetIndex(ped);
    if (index < 0)
        return;
    // Never register the same ped twice: re-registering restarts the fade and is
    // what makes a ped look like it fades in over and over.
    for (int i = 0; i < MAX_FADES; i++) {
        if (g_fades[i].ped == ped)
            return;
    }
    if (!ped->m_pRwClump)
        return;
    // Vanilla: a new ped starts at clump alpha 0 and the game's own ped update
    // (0x5E8E49) raises it by 0x10 per frame. We only do the first half.
    CVisibilityPlugins::SetClumpAlpha(ped->m_pRwClump, 0);

    FadeEntry &e = g_fades[g_fadeNext];
    g_fadeNext = (g_fadeNext + 1) % MAX_FADES;
    e.ped = ped;
    e.index = index;
    e.start = GetTickCount64();
}

void UpdateFades(uint64_t now) {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    if (!pool)
        return;
    for (int i = 0; i < MAX_FADES; i++) {
        FadeEntry &e = g_fades[i];
        if (!e.ped)
            continue;
        // The pool slot must still hold the same ped: it may have died or been
        // recycled since we registered it.
        if (pool->GetAt(e.index) != e.ped) {
            e.ped = nullptr;
            continue;
        }
        // Watchdog only: if the engine never ramped the alpha up we force it, so
        // we never leave an invisible pedestrian walking around.
        if (!e.ped->m_pRwClump || CVisibilityPlugins::GetClumpAlpha(e.ped->m_pRwClump) >= 255) {
            e.ped = nullptr;
            continue;
        }
        if (now - e.start < 2000)
            continue;
        CVisibilityPlugins::SetClumpAlpha(e.ped->m_pRwClump, 255);
        if (g_cfg.debug)
            Logf("[DEBUG-7f3a] fade watchdog: forced alpha 255 on ped %p", static_cast<void *>(e.ped));
        e.ped = nullptr;
    }
}

void ClearFades() {
    for (int i = 0; i < MAX_FADES; i++)
        g_fades[i].ped = nullptr;
    g_fadeNext = 0;
}
void SpawnOne() {
    CPlayerPed *player = FindPlayerPed(-1);
    if (!player)
        return;
    int model = -1;
    ePedType type = PED_TYPE_CIVMALE;
    bool isGang = false;

    // Gang members: only in gang areas, weighted by the zone data the game is
    // using right now (so any mod that edits CZoneInfo is respected).
    if (g_cfg.gangEnable && At<bool>(A_GANG_AREA) &&
        (Rng() % 1000u) < static_cast<uint32_t>(g_cfg.gangShare * 1000.0f)) {
        auto *zi = At<CZoneInfo *>(A_ZONE_INFO_PTR);
        if (zi) {
            int total = 0;
            for (int i = 0; i < 10; i++)
                total += static_cast<unsigned char>(zi->m_nGangDensity[i]);
            if (total > 0) {
                int r = static_cast<int>(Rng() % static_cast<uint32_t>(total));
                int gang = 0;
                for (int i = 0; i < 10; i++) {
                    const int density = static_cast<unsigned char>(zi->m_nGangDensity[i]);
                    if (r < density) {
                        gang = i;
                        break;
                    }
                    r -= density;
                }
                const int gangModel = CGangs::ChooseGangPedModel(static_cast<short>(gang));
                if (gangModel >= 0 && CStreaming::HasModelLoaded(gangModel)) {
                    model = gangModel;
                    type = static_cast<ePedType>(PED_TYPE_GANG1 + gang);
                    isGang = true;
                }
            }
        }
    }

    if (!isGang) {
        model = PickLoadedPedModel();
        if (model < 0) {
            g_failNoModel++;
            return;
        }
        // Never create a ped whose model is not streamed in: doing so froze the
        // game inside CPopulation::AddPed on the first attempt.
        if (!CStreaming::HasModelLoaded(model)) {
            g_failNotLoaded++;
            return;
        }
        type = CPopulation::IsFemale(model) ? PED_TYPE_CIVFEMALE : PED_TYPE_CIVMALE;
    }

    CVector pos;
    // Only nodes that passed the vanilla placement checks are used. There is
    // deliberately no "random ground near the player" fallback: spawning off
    // the pedestrian network is what put peds in the middle of roads.
    if (!FindNodeSpawnPoint(player, pos)) {
        g_failNoNode++;
        return;
    }

    if (g_cfg.useAddPed) {
        // Let the game create the ped: this is the function its own population
        // code uses, so the result is a fully initialised pedestrian.
        CPed *added = CPopulation::AddPed(type, static_cast<unsigned int>(model), pos, g_cfg.wander);
        if (!added)
            return;
        // AddPed books the ped into the population counters, including the
        // per-gang counters. Those counters are what the game compares against
        // its own gang quota, so leaving ours in there stops the vanilla gang
        // groups from spawning. Roll the counting back for our gang peds.
        if (isGang && g_cfg.gangKeepQuota)
            CPopulation::UpdatePedCount(added, UPDATE_PED_COUNTER_DECREASE);
        g_ourPeds.insert(added);
        RegisterFade(added);
        RecordSpawnPosition(pos);
        g_spawnedTotal++;
        g_spawnedThisSecond++;
        if (isGang)
            g_gangTotal++;
        return;
    }
    if (isGang && g_cfg.gangUseGamePlacer) {
        // The game's own gang placer: correct stats, group membership and chat.
        CPopulation::PlaceGangMembers(type, 1, pos);
        g_spawnedTotal++;
        g_spawnedThisSecond++;
        g_gangTotal++;
        return;
    }

    const bool verbose = g_cfg.debug && g_spawnAttempts < DEBUG_SPAWN_LOGS;
    const float heading = RndRange(0.0f, 2.0f * PI_F);

    if (verbose)
        Logf("[DEBUG-7f3a] spawn attempt #%d model=%d type=%d pos=%.1f %.1f %.1f",
             g_spawnAttempts, model, static_cast<int>(type), pos.x, pos.y, pos.z);
    g_spawnAttempts++;

    auto *ped = new CCivilianPed(type, static_cast<unsigned int>(model));
    if (!ped) {
        if (verbose) Logf("[DEBUG-7f3a] allocation failed");
        return;
    }
    // Ped stats drive reactions (fleeing gunfire, provoking enemies). The vanilla
    // population code sets them from the ped type; a bare constructor leaves them
    // at defaults and the ped behaves like an automaton.
    ped->SetPedStats(static_cast<ePedStats>(static_cast<int>(type)));
    ped->SetPosition(pos.x, pos.y, pos.z);
    ped->SetHeading(heading);
    ped->m_fHeadingCurrent = heading;
    ped->m_fHeadingGoal = heading;
    CWorld::Add(ped);
    // Register the ped in the population counters the way the game does, so its
    // own manager does not treat our pedestrians as untracked extras.
    if (ped->m_pIntelligence) {
        ped->m_pIntelligence->SetPedDecisionMakerType(eDecisionMakerType::PED_RANDOM1);
        ped->m_pIntelligence->SetPedDecisionMakerTypeInGroup(eDecisionMakerType::PED_RANDOM1);
    }

    // Same rule as the AddPed path: do not let our gang peds eat the vanilla
    // gang quota.
    if (g_cfg.countOurPeds && !(isGang && g_cfg.gangKeepQuota))
        CPopulation::UpdatePedCount(ped, UPDATE_PED_COUNTER_INCREASE);

    // A CCivilianPed created with a gang ped type still gets civilian stats,
    // no weapons and a civilian decision maker, so it just wanders. Give it the
    // gang loadout the game would have given it.
    if (isGang) {
        ped->m_nWeaponAccuracy = 60;
        ped->GiveWeaponWhenJoiningGang();
        if (ped->m_pIntelligence)
            ped->m_pIntelligence->SetPedDecisionMakerType(eDecisionMakerType::PED_RANDOM1);
    }
    if (g_cfg.wander && ped->m_pIntelligence) {
        ped->m_pIntelligence->m_TaskMgr.SetTask(
            new CTaskComplexWanderStandard(PEDMOVE_WALK, static_cast<unsigned char>(Rng() & 7), true), 0, false);
    }
    RecordSpawnPosition(pos);
    g_ourPeds.insert(ped);
    RegisterFade(ped);
    if (verbose)
        Logf("[DEBUG-7f3a] raw ped result ped=%p", static_cast<void *>(ped));

    g_spawnedTotal++;
    g_spawnedThisSecond++;
    if (isGang)
        g_gangTotal++;
}

void TickSpawner() {
    if (!g_cfg.spawnerEnabled)
        return;
    if (!At<CPool<CPed, CCopPed> *>(A_PED_POOL))
        return;

    const float nativeTarget = At<float>(A_NUM_OTHER_PEDS);
    if (nativeTarget < 1.0f)
        return; // interior: leave it to the game

    // Do not fight the game while it is still building its initial population.
    if (GetTickCount64() - g_sessionStart < static_cast<uint64_t>(g_cfg.warmupMs))
        return;

    // Per-zone target (ini [Zones]), falling back to TargetMax.
    const int zoneTypeForTarget = At<int>(A_ZONE_TYPE);
    int target = g_cfg.targetMax;
    if (zoneTypeForTarget >= 0 && zoneTypeForTarget < 20 && g_cfg.zoneTarget[zoneTypeForTarget] > 0)
        target = g_cfg.zoneTarget[zoneTypeForTarget];
    if (PedPoolUsed() >= target) {
        g_spawnBudget = 0.0;
        return;
    }

    const uint64_t now = GetTickCount64();
    const CVector &pp = FindPlayerPed(-1)->GetPosition();
    const float movedX = pp.x - g_nodeCache.centerX;
    const float movedY = pp.y - g_nodeCache.centerY;
    if (!g_nodeCache.valid || now - g_nodeCache.builtAt > 2000 ||
        movedX * movedX + movedY * movedY > 25.0f * 25.0f) {
        RebuildNodeCache(FindPlayerPed(-1));
    }
    const double dt = static_cast<double>(now - g_lastTick) / 1000.0;
    g_lastTick = now;
    if (dt <= 0.0 || dt > 1.0)
        return;

    g_spawnBudget += dt * static_cast<double>(g_cfg.perSecond);
    int budget = static_cast<int>(g_spawnBudget);
    if (budget <= 0)
        return;
    g_spawnBudget -= budget;

    for (int i = 0; i < budget && PedPoolUsed() < target; i++)
        SpawnOne();
}

// Dump one nearby pedestrian that the game created itself: its ped type and
// decision maker are the reference we want to copy.
void DumpReferencePed() {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    CPlayerPed *player = FindPlayerPed(-1);
    if (!pool || !player)
        return;
    const CVector p = player->GetPosition();
    CPed *best = nullptr;
    float bestD = 60.0f * 60.0f;
    for (int i = 0; i < pool->m_nSize; i++) {
        CPed *ped = pool->GetAt(i);
        if (!ped || ped == player || g_ourPeds.count(ped))
            continue;
        const CVector &q = ped->GetPosition();
        const float dx = q.x - p.x;
        const float dy = q.y - p.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestD) {
            bestD = d2;
            best = ped;
        }
    }
    if (best)
        Logf("[DEBUG-7f3a] reference ped: type=%d dm=%d inGroup=%d",
             static_cast<int>(best->m_nPedType),
             best->m_pIntelligence ? static_cast<int>(best->m_pIntelligence->m_nDecisionMakerType) : -1,
             CPedGroups::GetPedsGroup(best) ? 1 : 0);
}
void Sample() {
    const int zoneType = At<int>(A_ZONE_TYPE);
    const int timeIndex = At<int>(A_TIME_INDEX);
    const auto *table = reinterpret_cast<const unsigned char *>(A_ZONE_MAX_PEDS);

    int zoneMax = -1;
    if (zoneType >= 0 && zoneType < 20 && timeIndex >= 0 && timeIndex < 12)
        zoneMax = table[timeIndex * 20 + zoneType];

    Logf("sample total=%u maxInUse=%u density=%.2f zone=%d timeIdx=%d zoneMax=%d pool=%d/%d loaded=%u | target other=%.1f cops=%.1f gangs=%.1f dealers=%.1f | spawned=%d(+%d/s) gangs=%d cand=%d zFail=%d clearFail=%d",
         At<unsigned int>(A_TOTAL_PEDS),
         At<unsigned int>(A_MAX_PEDS_IN_USE),
         At<float>(A_PED_DENSITY),
         zoneType, timeIndex, zoneMax,
         PedPoolUsed(), PedPoolSize(),
         At<unsigned int>(A_NUM_PEDS_LOADED),
         At<float>(A_NUM_OTHER_PEDS),
         At<float>(A_NUM_COPS_PEDS),
         At<float>(A_NUM_GANGS_PEDS),
         At<float>(A_NUM_DEALERS_PEDS),
         g_spawnedTotal, g_spawnedThisSecond, g_gangTotal,
         g_lastRecentOk, g_candZFail, g_candClearFail);
    if (g_cfg.debug && g_spawnedThisSecond == 0 && (g_failNoModel || g_failNotLoaded || g_failNoNode)) {
        char models[128] = { 0 };
        int w = 0;
        for (int i = 0; i < 8; i++)
            w += std::snprintf(models + w, sizeof(models) - w, "%s%u", i ? "," : "", At<uint32_t>(A_PEDS_LOADED + i * 4));
        Logf("[DEBUG-7f3a] stalls: noModel=%d notLoaded=%d noNode=%d nodeStats inBand=%d zOk=%d recentOk=%d loaded=%u peds=[%s]",
             g_failNoModel, g_failNotLoaded, g_failNoNode,
             g_lastInBand, g_lastZOk, g_lastRecentOk,
             At<unsigned int>(A_NUM_PEDS_LOADED), models);
        g_failNoModel = g_failNotLoaded = g_failNoNode = 0;
    }
    g_spawnedThisSecond = 0;
}

void UpdateHud() {
    const int zoneType = At<int>(A_ZONE_TYPE);
    int target = g_cfg.targetMax;
    if (zoneType >= 0 && zoneType < 20 && g_cfg.zoneTarget[zoneType] > 0)
        target = g_cfg.zoneTarget[zoneType];
    std::snprintf(g_hud, sizeof(g_hud), "PEDS %u / %d", At<unsigned int>(A_TOTAL_PEDS), target);
    std::snprintf(g_hud2, sizeof(g_hud2), "zone %d | pool %d/%d | spawned %d",
                  zoneType, PedPoolUsed(), PedPoolSize(), g_spawnedTotal);
}

void ResetFontState() {
    CFont::SetFontStyle(FONT_MENU);
    CFont::SetProportional(false);
    CFont::SetBackground(false, false);
    CFont::SetOrientation(ALIGN_LEFT);
    CFont::SetJustify(false);
    // Rotation is what made the HUD go vertical: the game leaves a slant
    // behind for some of its own HUD text.
    CFont::SetSlantRefPoint(0.0f, 0.0f);
    CFont::SetSlant(0.0f);
    CFont::SetWrapx(10000.0f);
    CFont::SetCentreSize(10000.0f);
    CFont::SetDropShadowPosition(1);
    CFont::SetEdge(1);
}

class SimpleDenserPedsPlugin {
public:
    SimpleDenserPedsPlugin() {
        g_dir = ModuleDir();
        LoadIni();
        AddVectoredExceptionHandler(1, &CrashLogger);


        Events::gameProcessEvent += [] {
            if (!g_started) {
                g_started = true;
                BeginSession("first tick");
            }
            for (int i = 0; i < g_cfg.boostCalls; i++)
                CPopulation::ManagePopulation();
            TickSpawner();
            const uint64_t now = GetTickCount64();
            UpdateFades(now);
            if (g_cfg.debug && now - g_lastRefDump > 10000) {
                g_lastRefDump = now;
                DumpReferencePed();
            }
            if (g_lastSample == 0 || now - g_lastSample >= static_cast<uint64_t>(g_cfg.logIntervalMs)) {
                g_lastSample = now;
                Sample();
            }
            UpdateHud();
        };

        Events::reInitGameEvent += [] { BeginSession("reinit"); };

        Events::drawHudEvent += [] {
            if (!g_cfg.hud || !g_hud[0])
                return;
            ResetFontState();
            CFont::SetColor(CRGBA(255, 255, 0, 255));
            CFont::SetScale(0.42f, 0.85f);
            CFont::PrintString(20.0f, 20.0f, g_hud);
            CFont::PrintString(20.0f, 34.0f, g_hud2);
        };
    }
} g_plugin;

} // namespace
