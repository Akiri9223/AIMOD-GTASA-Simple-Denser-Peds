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
#include "eTaskType.h"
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
    bool gangUseGamePlacer = true;
    int  gangSquadMin = 2;
    int  gangSquadMax = 3;
    bool coupleEnable = true;
    float coupleChance = 35.0f;
    bool gangKeepQuota = true;
    bool debug = false;
    int  fadeMs = 0;
    bool pedSpacingEnable = true;
    float pedSpacing = 1.3f;
    float pedSpacingZ = 2.0f;
    bool countOurPeds = true;
    bool useAddPed = false;
    // 1 = keep the game's own population spawner from creating peds (street,
    // couples, gang groups and attractor/bench peds). Our peds, cops, vehicle
    // occupants and script-spawned peds are unaffected.
    bool disableVanillaPeds = false;
    // Ambient-behaviour diagnostics (read-only): chat tasks / pavement surface /
    // ped-scanner cache. Writes one compact block to the log every DiagIntervalMs.
    bool diag = true;
    int  diagIntervalMs = 5000;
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
uint64_t g_lastDiag = 0;
unsigned int g_lastMaxInUse = 0xFFFFFFFFu;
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
        "; 1 = stop the game's own population spawner from creating peds:\n"
        ";     street peds, couples, gang groups AND attractor (bench/window) peds.\n"
        ";     Our peds, cops, car occupants and script-spawned peds still appear.\n"
        "; 0 = vanilla population keeps running alongside ours (default).\n"
        "DisableVanillaPeds=0\n"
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
        "UseGamePlacer=1\n"
        "; squad size passed to CPopulation::PlaceGangMembers (vanilla range 1..5)\n"
        "SquadMin=2\n"
        "SquadMax=3\n"
        "\n"
        "[Couples]\n"
        "; 1 = some civilian spawns become vanilla couples (PlaceCouple: hand\n"
        ";     holding, walking together, CTaskComplexBeInCouple)\n"
        "Enable=1\n"
        "; percent of civilian spawns that try the couple path (0..100)\n"
        "Chance=35\n"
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
        "; 1 = book our peds into CPopulation's counters (ms_nTotalPeds).\n"
        "; 0 = keep them out. Counting happens inside the CPed constructor, so 0 is\n"
        ";     implemented as an immediate DECREASE after creation. Keeping them out\n"
        ";     leaves the game's AddToPopulation gate open, so the vanilla spawner\n"
        ";     still produces couples / gang groups / bench(attractor) peds.\n"
        "CountOurPeds=0\n"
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
        "Debug=0\n"
        "\n"
        "; --- ambient behaviour diagnostics (chat / chairs) ---\n"
        "; 1 = every DiagIntervalMs, log one compact block: population counters,\n"
        ";     our-ped vs vanilla-ped attributes (ped type, createdBy, population flag,\n"
        ";     contact surface + IsPavement, ped-scanner cache size, active task type),\n"
        ";     and any ped currently running a chat task (ours=1 means spawned by us).\n"
        "Diagnose=1\n"
        "DiagIntervalMs=5000\n",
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
    g_cfg.diag = GetPrivateProfileIntA("Advanced", "Diagnose", 1, path.c_str()) != 0;
    g_cfg.diagIntervalMs = GetPrivateProfileIntA("Advanced", "DiagIntervalMs", 5000, path.c_str());
    if (g_cfg.diagIntervalMs < 1000) g_cfg.diagIntervalMs = 1000;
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
    g_cfg.countOurPeds = GetPrivateProfileIntA("Advanced", "CountOurPeds", 0, path.c_str()) != 0;
    g_cfg.useAddPed = GetPrivateProfileIntA("Advanced", "UseAddPed", 0, path.c_str()) != 0;
    g_cfg.disableVanillaPeds = GetPrivateProfileIntA("Spawner", "DisableVanillaPeds", 0, path.c_str()) != 0;
    g_cfg.gangEnable = GetPrivateProfileIntA("Gangs", "Enable", 0, path.c_str()) != 0;
    char shareBuf[32] = { 0 };
    GetPrivateProfileStringA("Gangs", "ShareOfTarget", "0.25", shareBuf, sizeof(shareBuf), path.c_str());
    g_cfg.gangShare = static_cast<float>(atof(shareBuf));
    if (g_cfg.gangShare < 0.0f) g_cfg.gangShare = 0.0f;
    if (g_cfg.gangShare > 1.0f) g_cfg.gangShare = 1.0f;
    g_cfg.gangUseGamePlacer = GetPrivateProfileIntA("Gangs", "UseGamePlacer", 1, path.c_str()) != 0;
    g_cfg.gangSquadMin = GetPrivateProfileIntA("Gangs", "SquadMin", 2, path.c_str());
    g_cfg.gangSquadMax = GetPrivateProfileIntA("Gangs", "SquadMax", 3, path.c_str());
    g_cfg.coupleEnable = GetPrivateProfileIntA("Couples", "Enable", 1, path.c_str()) != 0;
    char coupleBuf[32] = { 0 };
    GetPrivateProfileStringA("Couples", "Chance", "35", coupleBuf, sizeof(coupleBuf), path.c_str());
    g_cfg.coupleChance = static_cast<float>(atof(coupleBuf));
    if (g_cfg.coupleChance < 0.0f) g_cfg.coupleChance = 0.0f;
    if (g_cfg.coupleChance > 100.0f) g_cfg.coupleChance = 100.0f;
    g_cfg.gangKeepQuota = GetPrivateProfileIntA("Gangs", "KeepVanillaGangQuota", 1, path.c_str()) != 0;
}

void ClearFades();
void ResetBirthStats(CPool<CPed, CCopPed> *pool);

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

// ---- "only our peds" mode ---------------------------------------------------
// CPopulation::Update (0x616650) ends its population work with:
//   00616745: test al,al            ; the "generatePeds" argument
//   00616747: je  0061683F          ; encoded as 0F 84 F2 00 00 00 (6 bytes)
//   0061683F: pop esi / ret
// Replacing the 6 bytes with "jmp 0061683F" (E9 + rel32) makes the skip
// unconditional, so street and attractor generation never run while everything
// before it (ManagePopulation, pool-full removal, counter update) still does.
// Displacement: jmp is 5 bytes, so next-instruction is 0x61674C and
// 0x61683F - 0x61674C = 0xF3 (the je used 0xF2 because it is 6 bytes long).
// The trailing byte becomes a NOP. The patch is only applied if all six bytes
// still hold the vanilla values, so another mod's hook is never clobbered.
// The one-shot start-of-game burst is suppressed separately by zeroing
// CPopulation::m_CountDownToPedsAtStart (0xC0EC23) every frame.
constexpr uintptr_t A_POP_UPDATE_GATE      = 0x616747;
constexpr unsigned char GATE_VANILLA[6]    = { 0x0F, 0x84, 0xF2, 0x00, 0x00, 0x00 };
constexpr unsigned char GATE_PATCHED[6]    = { 0xE9, 0xF3, 0x00, 0x00, 0x00, 0x90 };
constexpr uintptr_t A_PEDS_START_COUNTDOWN = 0xC0EC23;

bool g_vanillaPedBlockApplied = false;

bool PatchCodeBytes(uintptr_t address, const unsigned char *expected, const unsigned char *replacement, size_t size) {
    unsigned char *p = reinterpret_cast<unsigned char *>(address);
    if (std::memcmp(p, expected, size) != 0)
        return false;
    DWORD oldProtect = 0;
    if (!VirtualProtect(p, size, PAGE_EXECUTE_READWRITE, &oldProtect))
        return false;
    std::memcpy(p, replacement, size);
    VirtualProtect(p, size, oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), p, size);
    return true;
}

void ApplyVanillaPedPolicy() {
    if (!g_cfg.disableVanillaPeds) {
        Logf("vanilla peds: generation ON (DisableVanillaPeds=0)");
        return;
    }
    if (g_vanillaPedBlockApplied) {
        Logf("vanilla peds: generation OFF (already patched)");
        return;
    }
    if (PatchCodeBytes(A_POP_UPDATE_GATE, GATE_VANILLA, GATE_PATCHED, sizeof(GATE_VANILLA))) {
        g_vanillaPedBlockApplied = true;
        Logf("vanilla peds: generation OFF (patched CPopulation::Update gate at 0x%X: je -> jmp)",
             static_cast<unsigned>(A_POP_UPDATE_GATE));
    } else {
        const unsigned char *b = reinterpret_cast<const unsigned char *>(A_POP_UPDATE_GATE);
        Logf("vanilla peds: patch SKIPPED at 0x%X (bytes %02X %02X %02X %02X %02X %02X, expected %02X %02X %02X %02X %02X %02X) - another mod hooked it, generation stays ON",
             static_cast<unsigned>(A_POP_UPDATE_GATE),
             b[0], b[1], b[2], b[3], b[4], b[5],
             GATE_VANILLA[0], GATE_VANILLA[1], GATE_VANILLA[2], GATE_VANILLA[3], GATE_VANILLA[4], GATE_VANILLA[5]);
    }
}

void SuppressStartOfGamePeds() {
    if (g_cfg.disableVanillaPeds)
        At<unsigned char>(A_PEDS_START_COUNTDOWN) = 0;
}

void BeginSession(const char *reason) {
    Logf("=== session begin (%s) ===", reason);
    DumpStatic();
    ApplyOverride();
    ApplyVanillaPedPolicy();
    Logf("config: enable=%d wander=%d useAddPed=%d targetMax=%d perSec=%d dist=%.0f..%.0f debug=%d",
         g_cfg.spawnerEnabled ? 1 : 0, g_cfg.wander ? 1 : 0, g_cfg.useAddPed ? 1 : 0,
         g_cfg.targetMax, g_cfg.perSecond,
         g_cfg.minDistance, g_cfg.maxDistance, g_cfg.debug ? 1 : 0);
    Logf("config: countOurPeds=%d disableVanillaPeds=%d diag=%d diagMs=%d makeWander=%d",
         g_cfg.countOurPeds ? 1 : 0, g_cfg.disableVanillaPeds ? 1 : 0,
         g_cfg.diag ? 1 : 0, g_cfg.diagIntervalMs, g_cfg.wander ? 1 : 0);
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
    g_lastDiag = 0;
    g_lastMaxInUse = 0xFFFFFFFFu;
    ResetBirthStats(At<CPool<CPed, CCopPed> *>(A_PED_POOL));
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
constexpr uintptr_t A_GROUPS_ACTIVE = 0xC098E0; // CPedGroups::ms_activeGroups[8]

int FreeGroupSlots() {
    const char *active = reinterpret_cast<const char *>(A_GROUPS_ACTIVE);
    int n = 0;
    for (int i = 0; i < 8; i++)
        if (!active[i]) n++;
    return n;
}

void SnapshotPedSlots(std::vector<unsigned char> &out) {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    out.assign(pool ? static_cast<size_t>(pool->m_nSize) : 0u, 0);
    if (!pool) return;
    for (int i = 0; i < pool->m_nSize; i++)
        if (pool->GetAt(i)) out[static_cast<size_t>(i)] = 1;
}

// PlaceGangMembers creates the peds itself, so learn which ones are ours by
// diffing pool slots before/after, then apply the same counting policy as the
// AddPed path.
int AdoptNewPeds(const std::vector<unsigned char> &before, const CVector &pos, float maxDist, bool expectGang) {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    if (!pool) return 0;
    int adopted = 0;
    for (int i = 0; i < pool->m_nSize; i++) {
        CPed *ped = pool->GetAt(i);
        if (!ped) continue;
        if (i < static_cast<int>(before.size()) && before[static_cast<size_t>(i)]) continue;
        const CVector &q = ped->GetPosition();
        if (std::fabs(q.x - pos.x) > maxDist || std::fabs(q.y - pos.y) > maxDist || std::fabs(q.z - pos.z) > 8.0f)
            continue;
        const int t = static_cast<int>(ped->m_nPedType);
        const bool gangType = (t >= static_cast<int>(PED_TYPE_GANG1) && t <= static_cast<int>(PED_TYPE_GANG10));
        if (gangType != expectGang)
            continue;
        if (!g_ourPeds.insert(ped).second) continue;
        // Only touch the population ledger when the game's own spawner is off:
        // with vanilla population running we cannot tell our fresh squad from a
        // simultaneously-spawned vanilla gang ped, and decrementing a vanilla
        // ped's counters can wrap ms_nNumGang (unsigned) into garbage.
        const bool countThisPed = g_cfg.countOurPeds || !g_cfg.disableVanillaPeds;
        if (!countThisPed)
            CPopulation::UpdatePedCount(ped, UPDATE_PED_COUNTER_DECREASE);
        adopted++;
    }
    if (adopted > 0) {
        RecordSpawnPosition(pos);
        g_spawnedTotal += adopted;
        g_spawnedThisSecond += adopted;
    }
    return adopted;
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

    // Gangs first, through the game's own group placer: it builds a real
    // CPedGroup (leader, followers, default task allocator), so members inherit
    // the vanilla gang decision maker, weapons and Grove/Ballas hostility.
    // This must run before the single-ped branches: with UseAddPed=1 the old
    // branch order made it unreachable.
    if (isGang && g_cfg.gangUseGamePlacer) {
        if (FreeGroupSlots() < 5)
            return; // keep >=3 of the 8 CPedGroup slots free: our squads are the
                    // only thing the backup build never exercised, and constant
                    // group create/free churn is the remaining risk here
        int squad = g_cfg.gangSquadMin;
        if (g_cfg.gangSquadMax > g_cfg.gangSquadMin)
            squad += static_cast<int>(Rng() % static_cast<uint32_t>(g_cfg.gangSquadMax - g_cfg.gangSquadMin + 1));
        std::vector<unsigned char> before;
        SnapshotPedSlots(before);
        CPopulation::PlaceGangMembers(type, squad, pos);
        const int adopted = AdoptNewPeds(before, pos, 20.0f, true);
        if (adopted > 0) g_gangTotal += adopted;
        return;
    }

    // Couples: the game's own pairing (PlaceCouple creates both peds and sets
    // CTaskComplexBeInCouple on each). Models come from the streamed ped models
    // because the popcycle pick often returns unstreamed ones.
    if (!isGang && g_cfg.coupleEnable && PedPoolUsed() + 2 <= PedPoolSize() &&
        (Rng() % 1000u) < static_cast<uint32_t>(g_cfg.coupleChance * 10.0f)) {
        int maleModel = CPopulation::IsFemale(model) ? -1 : model;
        int femaleModel = CPopulation::IsFemale(model) ? model : -1;
        for (int i = 0; i < 8 && (maleModel < 0 || femaleModel < 0); i++) {
            const int mi = static_cast<int>(At<uint32_t>(A_PEDS_LOADED + i * 4));
            if (mi < 0 || mi >= 400 || !CStreaming::HasModelLoaded(mi))
                continue;
            if (CPopulation::IsFemale(mi)) { if (femaleModel < 0) femaleModel = mi; }
            else if (maleModel < 0) maleModel = mi;
        }
        if (maleModel >= 0 && femaleModel >= 0) {
            std::vector<unsigned char> before;
            SnapshotPedSlots(before);
            CPopulation::PlaceCouple(PED_TYPE_CIVMALE, maleModel, PED_TYPE_CIVFEMALE, femaleModel, pos);
            if (AdoptNewPeds(before, pos, 20.0f, false) > 0)
                return;
        }
    }

    if (g_cfg.useAddPed) {
        // Let the game create the ped: this is the function its own population
        // code uses, so the result is a fully initialised pedestrian.
        CPed *added = CPopulation::AddPed(type, static_cast<unsigned int>(model), pos, g_cfg.wander);
        if (!added)
            return;
        // The CPed constructor already booked this ped into the population
        // counters (CPopulation::UpdatePedCount is called from inside it at
        // 0x5E8556), so this is where counting has to be *undone* when the
        // config says the ped must stay out of the ledger. UpdatePedCount is
        // idempotent: it only acts while the flag still matches the request.
        // Keeping our peds out of the ledger is what leaves the game's own
        // AddToPopulation gate open for vanilla couples / gang groups /
        // attractor (bench) peds.
        const bool countThisPed = g_cfg.countOurPeds && !(isGang && g_cfg.gangKeepQuota);
        if (!countThisPed)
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
        // (handled by the gang branch above; kept harmless)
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

    // The constructor already counted this ped, so an INCREASE here would be a
    // no-op (the population flag is already set). Roll the counting back when
    // the ped must not count; same rule as the AddPed path.
    const bool countThisPed = g_cfg.countOurPeds && !(isGang && g_cfg.gangKeepQuota);
    if (!countThisPed)
        CPopulation::UpdatePedCount(ped, UPDATE_PED_COUNTER_DECREASE);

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
// ---- ambient behaviour diagnostics (Phase 0) --------------------------------
// Read-only. Answers, with data, the questions the report could only rank:
//   * which nearby peds are ours vs vanilla (pool identity, not a guess)
//   * do our peds have the prerequisites the wander chat scan checks:
//     pavement contact surface, ped-scanner cache, no chat/attractor task stuck
//   * are the peds the player sees chatting ours or vanilla (chat task search)
// Nothing here changes a ped's state.
constexpr uintptr_t A_IS_PAVEMENT       = 0x55E7F0; // bool __thiscall SurfaceInfos_c::IsPavement(SurfaceId)
constexpr uintptr_t A_SURFACE_INFOS     = 0xB79538; // SurfaceInfos_c instance
constexpr size_t OFF_PED_FLAGS          = 0x474;    // dword bitfield block; bit2 = bHasBeenAddedToPopulation
constexpr size_t OFF_PED_CREATED_BY     = 0x484;    // unsigned char m_nCreatedBy
constexpr size_t OFF_INTEL_PED_SCAN     = 0x130;    // CPed*[16], the cache LookForChatPartners walks
constexpr size_t OFF_PED_INTEL          = 0x47C;    // CPedIntelligence*

// Chat-ish task ids come from eTaskType.h; 0x4B4 / 0x4BF are the two ids the
// vanilla chat scan refuses to run while they are present (see report §4.5).
constexpr int TASK_ID_4B4 = 0x4B4;
constexpr int TASK_ID_4BF = 0x4BF;

bool IsOurPed(CPed *ped, CPool<CPed, CCopPed> *pool) {
    if (!ped || !pool || !g_ourPeds.count(ped))
        return false;
    const int idx = pool->GetIndex(ped);
    return idx >= 0 && pool->GetAt(idx) == ped; // protects against recycled slots
}

void PruneOurPeds(CPool<CPed, CCopPed> *pool) {
    if (!pool)
        return;
    for (auto it = g_ourPeds.begin(); it != g_ourPeds.end();) {
        CPed *p = *it;
        const int idx = pool->GetIndex(p);
        if (!p || idx < 0 || pool->GetAt(idx) != p)
            it = g_ourPeds.erase(it);
        else
            ++it;
    }
}

// ---- ped birth/death accounting --------------------------------------------
// Counts how many peds actually enter/leave the pool, split by "ours" vs
// "non-ours" (vanilla population, attractor peds, cops, car occupants, other
// mods). Implemented by watching the pool slots: a ped pointer appearing in a
// slot that held no ped (or held a different ped) is a birth, the reverse is a
// death. No hook, no allocation, one pass over the pool per frame.
struct PedBirthStats {
    int ourSpawn = 0, ourDespawn = 0;
    int vanSpawn = 0, vanDespawn = 0;
    int vanCiv = 0, vanGang = 0, vanCop = 0, vanOther = 0;
    int lastOurSpawn = 0, lastVanSpawn = 0; // used for per-interval deltas
};
PedBirthStats g_births;

std::vector<CPed *> g_slotLastPed;     // pool slot -> ped seen last frame
std::vector<unsigned> g_slotSeenFrame; // pool slot -> frame index when seen
unsigned g_pedScanFrame = 1;
bool g_birthsPrimed = false;           // first scan only records, does not count

void ResetBirthStats(CPool<CPed, CCopPed> *pool) {
    g_births = PedBirthStats{};
    g_birthsPrimed = false;
    const int n = pool ? pool->m_nSize : 0;
    g_slotLastPed.assign(static_cast<size_t>(n), nullptr);
    g_slotSeenFrame.assign(static_cast<size_t>(n), 0u);
    g_pedScanFrame = 1;
}

void ClassifyVanillaBirth(const CPed *ped) {
    const int t = static_cast<int>(ped->m_nPedType);
    if (t == static_cast<int>(PED_TYPE_CIVMALE) || t == static_cast<int>(PED_TYPE_CIVFEMALE))
        g_births.vanCiv++;
    else if (t >= static_cast<int>(PED_TYPE_GANG1) && t <= static_cast<int>(PED_TYPE_GANG10))
        g_births.vanGang++;
    else if (t == static_cast<int>(PED_TYPE_COP))
        g_births.vanCop++;
    else
        g_births.vanOther++;
}

void TrackPedBirths() {
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    CPlayerPed *player = FindPlayerPed(-1);
    if (!pool || !player)
        return;
    const int n = pool->m_nSize;
    if (static_cast<int>(g_slotLastPed.size()) != n) {
        ResetBirthStats(pool);
        if (n == 0)
            return;
    }

    const unsigned prevFrame = g_pedScanFrame;
    ++g_pedScanFrame;

    // First pass after a session change: adopt whatever is already alive instead
    // of reporting it as freshly spawned.
    if (!g_birthsPrimed) {
        for (int i = 0; i < n; i++) {
            CPed *ped = pool->GetAt(i);
            const bool valid = (ped && ped != player);
            g_slotLastPed[static_cast<size_t>(i)] = valid ? ped : nullptr;
            g_slotSeenFrame[static_cast<size_t>(i)] = valid ? g_pedScanFrame : 0u;
        }
        g_birthsPrimed = true;
        return;
    }

    for (int i = 0; i < n; i++) {
        CPed *cur = pool->GetAt(i);
        CPed *old = g_slotLastPed[static_cast<size_t>(i)];

        if (cur && cur != player) {
            if (cur != old) {
                const bool ours = g_ourPeds.count(cur) != 0;
                if (ours) {
                    g_births.ourSpawn++;
                } else {
                    g_births.vanSpawn++;
                    ClassifyVanillaBirth(cur);
                }
                g_slotLastPed[static_cast<size_t>(i)] = cur;
            }
            g_slotSeenFrame[static_cast<size_t>(i)] = g_pedScanFrame;
            continue;
        }

        // slot is empty or holds the player
        if (old && g_slotSeenFrame[static_cast<size_t>(i)] == prevFrame) {
            if (g_ourPeds.count(old))
                g_births.ourDespawn++;
            else
                g_births.vanDespawn++;
        }
        g_slotLastPed[static_cast<size_t>(i)] = nullptr;
        g_slotSeenFrame[static_cast<size_t>(i)] = 0;
    }
}

bool IsPavementHere(const CPed *ped) {
    if (!ped)
        return false;
    typedef bool(__thiscall *Fn)(void *, unsigned char);
    return reinterpret_cast<Fn>(A_IS_PAVEMENT)(reinterpret_cast<void *>(A_SURFACE_INFOS),
                                              ped->m_nContactSurface);
}

// The game calls vtable+0x10 on the active task to compare task types
// (0x66FED4 in LookForChatPartners); the SDK has no GetTaskType() binding.
int ActiveTaskType(const CPed *ped) {
    if (!ped || !ped->m_pIntelligence)
        return -1;
    CTask *task = const_cast<CPedIntelligence *>(ped->m_pIntelligence)->m_TaskMgr.GetActiveTask();
    if (!task)
        return -1;
    void **vt = *reinterpret_cast<void ***>(task);
    if (!vt || reinterpret_cast<uintptr_t>(vt) < 0x1000)
        return -1;
    typedef int(__thiscall *Fn)(CTask *);
    Fn fn = reinterpret_cast<Fn>(vt[4]);
    if (!fn)
        return -1;
    return fn(task);
}

int ScannerCachedPeds(const CPed *ped) {
    if (!ped || !ped->m_pIntelligence)
        return -1;
    const char *base = reinterpret_cast<const char *>(ped->m_pIntelligence);
    int n = 0;
    for (int i = 0; i < 16; i++) {
        if (*reinterpret_cast<void *const *>(base + OFF_INTEL_PED_SCAN + i * 4))
            n++;
    }
    return n;
}

int ChatTaskId(const CPed *ped) {
    if (!ped || !ped->m_pIntelligence)
        return -1;
    auto &tm = const_cast<CPedIntelligence *>(ped->m_pIntelligence)->m_TaskMgr;
    if (tm.FindActiveTaskByType(static_cast<int>(TASK_COMPLEX_CHAT)))
        return static_cast<int>(TASK_COMPLEX_CHAT);
    if (tm.FindActiveTaskByType(static_cast<int>(TASK_COMPLEX_PARTNER_CHAT)))
        return static_cast<int>(TASK_COMPLEX_PARTNER_CHAT);
    if (tm.FindActiveTaskByType(static_cast<int>(TASK_SIMPLE_CHAT)))
        return static_cast<int>(TASK_SIMPLE_CHAT);
    return -1;
}

void LogPedDiag(const char *kind, CPed *ped, const CVector &playerPos, CPool<CPed, CCopPed> *pool) {
    const uint32_t flags = *reinterpret_cast<const uint32_t *>(reinterpret_cast<const char *>(ped) + OFF_PED_FLAGS);
    const int createdBy = static_cast<int>(*reinterpret_cast<const unsigned char *>(reinterpret_cast<const char *>(ped) + OFF_PED_CREATED_BY));
    const int added = (flags & 0x04) ? 1 : 0;
    const int intel = (ped->m_pIntelligence != nullptr) ? 1 : 0;
    const int dm = (ped->m_pIntelligence != nullptr) ? static_cast<int>(ped->m_pIntelligence->m_nDecisionMakerType) : -1;
    const CVector &q = ped->GetPosition();
    const float dx = q.x - playerPos.x, dy = q.y - playerPos.y;
    Logf("[DIAG-a1] %s ours=%d type=%d model=%d dm=%d createdBy=%d added=%d surf=%u pave=%d scan=%d task=%d chat=%d t4b4=%d t4bf=%d group=%d intel=%d dist=%.1f",
         kind,
         IsOurPed(ped, pool) ? 1 : 0,
         static_cast<int>(ped->m_nPedType),
         static_cast<int>(ped->m_nModelIndex),
         dm,
         createdBy, added,
         static_cast<unsigned>(ped->m_nContactSurface),
         IsPavementHere(ped) ? 1 : 0,
         ScannerCachedPeds(ped),
         ActiveTaskType(ped),
         ChatTaskId(ped),
         (ped->m_pIntelligence && ped->m_pIntelligence->FindTaskByType(TASK_ID_4B4)) ? 1 : 0,
         (ped->m_pIntelligence && ped->m_pIntelligence->FindTaskByType(TASK_ID_4BF)) ? 1 : 0,
         CPedGroups::GetPedsGroup(ped) ? 1 : 0,
         intel,
         std::sqrt(dx * dx + dy * dy));
}

// CTaskComplexPartner / CTaskComplexPartnerChat field offsets (gta-reversed
// TaskComplexPartner.h / TaskComplexPartnerChat.h, size 0x70 / 0x78):
//   0x38 m_partner (CPed::Ref), 0x58 m_leadSpeaker, 0x59 m_partnerState,
//   0x5C m_taskCompleted, 0x74 m_conversationEnabled (PartnerChat only).
// This prints both ends of a chat attempt: A is the ped that owns the task,
// B is the partner it is walking to. If B shows chat=-1 / bLead=-1, B never
// accepted its side of the exchange.
constexpr size_t OFF_TASK_PARTNER       = 0x38;
constexpr size_t OFF_TASK_LEAD_SPEAKER  = 0x58;
constexpr size_t OFF_TASK_PARTNER_STATE = 0x59;
constexpr size_t OFF_TASK_COMPLETED     = 0x5C;
constexpr size_t OFF_TASK_CONV_ENABLED  = 0x74;

int PartnerChatLead(CTask *task) {
    if (!task)
        return -1;
    return *reinterpret_cast<const unsigned char *>(reinterpret_cast<const char *>(task) + OFF_TASK_LEAD_SPEAKER) & 1;
}

int PartnerChatState(CTask *task) {
    if (!task)
        return -1;
    return static_cast<int>(*reinterpret_cast<const signed char *>(reinterpret_cast<const char *>(task) + OFF_TASK_PARTNER_STATE));
}

void LogPartnerChatDiag(CPed *ped, CPool<CPed, CCopPed> *pool) {
    if (!ped || !ped->m_pIntelligence)
        return;
    CTask *task = ped->m_pIntelligence->m_TaskMgr.FindActiveTaskByType(static_cast<int>(TASK_COMPLEX_PARTNER_CHAT));
    if (!task)
        return;
    const char *tb = reinterpret_cast<const char *>(task);
    CPed *partner = *reinterpret_cast<CPed *const *>(tb + OFF_TASK_PARTNER);
    const int lead = PartnerChatLead(task);
    const int pstate = PartnerChatState(task);
    const int done = *reinterpret_cast<const unsigned char *>(tb + OFF_TASK_COMPLETED) & 1;
    const int conv = *reinterpret_cast<const unsigned char *>(tb + OFF_TASK_CONV_ENABLED) & 1;

    int inPool = 0, bOurs = -1, bType = -1, bDm = -1, bTask = -1, bChat = -1, bLead = -1, bPstate = -1;
    float bDist = -1.0f;
    if (partner) {
        const int idx = pool ? pool->GetIndex(partner) : -1;
        if (pool && idx >= 0 && pool->GetAt(idx) == partner)
            inPool = 1;
        if (inPool) {
            bOurs = IsOurPed(partner, pool) ? 1 : 0;
            bType = static_cast<int>(partner->m_nPedType);
            bDm = partner->m_pIntelligence ? static_cast<int>(partner->m_pIntelligence->m_nDecisionMakerType) : -1;
            bTask = ActiveTaskType(partner);
            bChat = ChatTaskId(partner);
            if (partner->m_pIntelligence) {
                CTask *bt = partner->m_pIntelligence->m_TaskMgr.FindActiveTaskByType(static_cast<int>(TASK_COMPLEX_PARTNER_CHAT));
                bLead = PartnerChatLead(bt);
                bPstate = PartnerChatState(bt);
            }
            const CVector &a = ped->GetPosition();
            const CVector &b = partner->GetPosition();
            bDist = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y));
        }
    }
    Logf("[DIAG-a1] pair A(ours=%d type=%d dm=%d) lead=%d pstate=%d done=%d conv=%d -> B=%p inPool=%d ours=%d type=%d dm=%d task=%d chat=%d bLead=%d bPstate=%d dist=%.1f",
         IsOurPed(ped, pool) ? 1 : 0,
         static_cast<int>(ped->m_nPedType),
         ped->m_pIntelligence->m_nDecisionMakerType,
         lead, pstate, done, conv,
         static_cast<void *>(partner), inPool,
         bOurs, bType, bDm, bTask, bChat, bLead, bPstate, bDist);
}

void DiagTick() {
    if (!g_cfg.diag)
        return;
    auto *pool = At<CPool<CPed, CCopPed> *>(A_PED_POOL);
    CPlayerPed *player = FindPlayerPed(-1);
    if (!pool || !player)
        return;
    const uint64_t now = GetTickCount64();
    if (g_lastDiag != 0 && now - g_lastDiag < static_cast<uint64_t>(g_cfg.diagIntervalMs))
        return;
    g_lastDiag = now;

    PruneOurPeds(pool);

    const unsigned int maxInUse = At<unsigned int>(A_MAX_PEDS_IN_USE);
    if (maxInUse != g_lastMaxInUse) {
        if (g_lastMaxInUse != 0xFFFFFFFFu)
            Logf("[DIAG-a1] MaxNumberOfPedsInUse %u -> %u (someone writes it: MixSets / OLA / game)",
                 g_lastMaxInUse, maxInUse);
        g_lastMaxInUse = maxInUse;
    }

    const CVector pp = player->GetPosition();
    CPed *nearestOurs[3] = { nullptr, nullptr, nullptr };
    CPed *nearestVan[3] = { nullptr, nullptr, nullptr };
    float dOurs[3] = { 1e9f, 1e9f, 1e9f };
    float dVan[3] = { 1e9f, 1e9f, 1e9f };
    int oursAlive = 0, vanAlive = 0;

    for (int i = 0; i < pool->m_nSize; i++) {
        CPed *ped = pool->GetAt(i);
        if (!ped || ped == player)
            continue;
        const CVector &q = ped->GetPosition();
        const float dx = q.x - pp.x, dy = q.y - pp.y;
        const float d2 = dx * dx + dy * dy;
        const bool ours = IsOurPed(ped, pool);
        if (ours) oursAlive++; else vanAlive++;
        CPed **slot = ours ? nearestOurs : nearestVan;
        float *dist = ours ? dOurs : dVan;
        // keep the three smallest
        for (int k = 0; k < 3; k++) {
            if (d2 < dist[k]) {
                for (int m = 2; m > k; m--) {
                    dist[m] = dist[m - 1];
                    slot[m] = slot[m - 1];
                }
                dist[k] = d2;
                slot[k] = ped;
                break;
            }
        }
    }

    Logf("[DIAG-a1] counters civM=%u civF=%u gangs=%u cops=%u total=%u maxInUse=%u | pool=%d/%d oursAlive=%d vanillaAlive=%d",
         At<unsigned int>(0xC0EC70), At<unsigned int>(0xC0EC6C), At<unsigned int>(0xC0EC2C),
         At<unsigned int>(0xC0EC68), At<unsigned int>(A_TOTAL_PEDS), maxInUse,
         PedPoolUsed(), PedPoolSize(), oursAlive, vanAlive);

    Logf("[DIAG-a1] births: ours +%d/-%d | non-ours +%d/-%d (civ %d gang %d cop %d other %d) | since last: ours +%d non-ours +%d",
         g_births.ourSpawn, g_births.ourDespawn,
         g_births.vanSpawn, g_births.vanDespawn,
         g_births.vanCiv, g_births.vanGang, g_births.vanCop, g_births.vanOther,
         g_births.ourSpawn - g_births.lastOurSpawn,
         g_births.vanSpawn - g_births.lastVanSpawn);
    g_births.lastOurSpawn = g_births.ourSpawn;
    g_births.lastVanSpawn = g_births.vanSpawn;

    for (int k = 0; k < 3; k++) {
        if (nearestOurs[k]) LogPedDiag("our", nearestOurs[k], pp, pool);
    }
    for (int k = 0; k < 3; k++) {
        if (nearestVan[k]) LogPedDiag("vanilla", nearestVan[k], pp, pool);
    }

    // The two gates that are cheapest to falsify for our own peds.
    if (nearestOurs[0] && nearestOurs[1]) {
        Logf("[DIAG-a1] our[0] vs our[1]: AreFriends=%d",
             CPedIntelligence::AreFriends(*nearestOurs[0], *nearestOurs[1]) ? 1 : 0);
    }
    if (nearestOurs[0] && nearestVan[0]) {
        Logf("[DIAG-a1] our[0] vs vanilla[0]: AreFriends=%d",
             CPedIntelligence::AreFriends(*nearestOurs[0], *nearestVan[0]) ? 1 : 0);
    }

    // Who is actually chatting right now?
    int chatFound = 0;
    int pairLogged = 0;
    for (int i = 0; i < pool->m_nSize && chatFound < 8; i++) {
        CPed *ped = pool->GetAt(i);
        if (!ped || ped == player)
            continue;
        const int chatId = ChatTaskId(ped);
        if (chatId < 0)
            continue;
        chatFound++;
        LogPedDiag("chatting", ped, pp, pool);
        if (pairLogged < 4) {
            LogPartnerChatDiag(ped, pool);
            pairLogged++;
        }
    }
    if (chatFound == 0)
        Logf("[DIAG-a1] chat: no chatting ped in the pool right now");
}

void Sample() {
    const int zoneType = At<int>(A_ZONE_TYPE);
    const int timeIndex = At<int>(A_TIME_INDEX);
    const auto *table = reinterpret_cast<const unsigned char *>(A_ZONE_MAX_PEDS);

    int zoneMax = -1;
    if (zoneType >= 0 && zoneType < 20 && timeIndex >= 0 && timeIndex < 12)
        zoneMax = table[timeIndex * 20 + zoneType];

    Logf("sample total=%u maxInUse=%u density=%.2f zone=%d timeIdx=%d zoneMax=%d pool=%d/%d loaded=%u | target other=%.1f cops=%.1f gangs=%.1f dealers=%.1f | spawned=%d(+%d/s) gangs=%d vspawn=%d cand=%d zFail=%d clearFail=%d",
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
         g_spawnedTotal, g_spawnedThisSecond, g_gangTotal, g_births.vanSpawn,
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
    std::snprintf(g_hud2, sizeof(g_hud2), "zone %d | pool %d/%d | ours %d | other %d",
                  zoneType, PedPoolUsed(), PedPoolSize(), g_spawnedTotal, g_births.vanSpawn);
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
            SuppressStartOfGamePeds();
            TickSpawner();
            TrackPedBirths();
            const uint64_t now = GetTickCount64();
            UpdateFades(now);
            DiagTick();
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
