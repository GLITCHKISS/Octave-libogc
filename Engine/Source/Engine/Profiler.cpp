#include "Profiler.h"
#include "Engine.h"
#include "System/System.h"
#include "Maths.h"
#include "Clock.h"
#include "Log.h"
#include "Assertion.h"

#include "Graphics/Graphics.h"

#if PLATFORM_DOLPHIN
#include <ogc/lwp_watchdog.h>          // (gettime: the CPU's timebase -- the stats timed in its ticks, not through
                                       //  SYS_GetTimeMicroseconds' gettimeofday and its 64-bit divides)
#include <ogc/system.h>                // (SYS_GetArena1Lo/Hi: the memory malloc hasn't taken yet)
#endif

static Profiler* sProfiler = nullptr;

#if PLATFORM_DOLPHIN && PROFILING_ENABLED
// The console has no profiler window, so where the frame went is written to the SD diagnostic log
// (OctLog -> /octiso.log, a no-op unless that local logger is switched on): one line every few
// seconds, the average of every frame stat over them and then the same stats for the single worst
// frame. One line, not one a frame, because writing to the card is itself a hitch.
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#if API_GX
#include "Graphics/GX/GxUtils.h"
#endif
void OctLog(const char* format, ...);

bool OctPerfLogging()
{
    const EngineConfig* config = GetEngineConfig();
    return config != nullptr && config->mLogging;
}

static const float kPerfLogPeriod = 5.0f;
// The last period's two halves, kept for System.GetPerfReport(): a game can put them on screen
// where the card cannot be written (or read back) conveniently.
static char sPerfAverage[256] = "";
static char sPerfWorst[256] = "";
const char* GetPerfAverageLine() { return sPerfAverage; }
const char* GetPerfWorstLine() { return sPerfWorst; }
static const uint32_t kPerfMaxStats = 24;

// ---- LUA: where the game's scripts spend the frame. Every script's Tick is timed by name
// (Script::CallTick), and a script can time its own parts: System.PerfBegin(name) / PerfEnd().
// Each gets, a frame: its average and worst ms, and the Lua memory it allocated and the garbage
// collector freed while it ran (net, from the Lua heap's size before and after) -- garbage made
// every frame is collector work later, which comes back as uneven frames. Logged with the PERF
// lines as LUA lines. Times include what is nested inside them.
namespace
{
    struct LuaPerf
    {
        char mName[24];
        double mSumMs;
        float mWorstMs;
        float mFrameMs;             // this frame's so far
        uint32_t mFrame;            // which frame mFrameMs is
        double mAllocKb;
        double mFreedKb;
        float mPrevMs;              // the last frame's, kept as it ended (LuaPerfFrameDone): a HITCH line's
    };
    const uint32_t kMaxLuaPerf = 48;                    // (a game's scripts and their PerfBegin parts: 24 were too few,
                                                        //  the later parts never logged)
    LuaPerf sLuaPerf[kMaxLuaPerf];
    uint32_t sNumLuaPerf = 0;

    struct LuaPerfOpen
    {
        LuaPerf* mEntry;
        uint64_t mStartTicks;                    // (the timebase's)
        int64_t mStartBytes;
    };
    LuaPerfOpen sLuaOpen[16];
    uint32_t sNumLuaOpen = 0;

    // (each name's entry kept by the address of the string it came by -- a script's class name is the same string
    //  every tick -- checked against the entry's name, so a string freed and its address reused finds its own)
    struct LuaPerfSeen { const char* mPtr; LuaPerf* mEntry; };
    LuaPerfSeen sLuaSeen[64];

    LuaPerf* FindLuaPerfSlow(const char* name);

    LuaPerf* FindLuaPerf(const char* name)
    {
        LuaPerfSeen& seen = sLuaSeen[(uintptr_t(name) >> 2) & 63];
        if (seen.mPtr == name && seen.mEntry != nullptr &&
            strncmp(seen.mEntry->mName, name, sizeof(seen.mEntry->mName) - 1) == 0)
        {
            return seen.mEntry;
        }
        LuaPerf* e = FindLuaPerfSlow(name);
        seen.mPtr = name;
        seen.mEntry = e;
        return e;
    }

    LuaPerf* FindLuaPerfSlow(const char* name)
    {
        for (uint32_t i = 0; i < sNumLuaPerf; ++i)
        {
            if (strncmp(sLuaPerf[i].mName, name, sizeof(sLuaPerf[i].mName) - 1) == 0)
            {
                return &sLuaPerf[i];
            }
        }
        if (sNumLuaPerf == kMaxLuaPerf)
        {
            return nullptr;
        }
        LuaPerf* e = &sLuaPerf[sNumLuaPerf++];
        memset(e, 0, sizeof(*e));
        strncpy(e->mName, name, sizeof(e->mName) - 1);
        return e;
    }

    int64_t LuaHeapBytes()
    {
#if LUA_ENABLED
        lua_State* L = GetLua();
        return L ? (int64_t(lua_gc(L, LUA_GCCOUNT, 0)) * 1024 + lua_gc(L, LUA_GCCOUNTB, 0)) : 0;
#else
        return 0;
#endif
    }

    void LuaPerfAdd(LuaPerf* e, float ms, int64_t bytes)
    {
        const uint32_t frame = GetEngineState()->mFrameNumber;
        if (e->mFrame != frame)
        {
            e->mWorstMs = glm::max(e->mWorstMs, e->mFrameMs);
            e->mFrameMs = 0.0f;
            e->mFrame = frame;
        }
        e->mFrameMs += ms;
        e->mSumMs += ms;
        if (bytes >= 0) e->mAllocKb += bytes / 1024.0;
        else e->mFreedKb += -bytes / 1024.0;
    }

    void LogLuaPerf(uint32_t frames)
    {
        if (sNumLuaPerf == 0 || frames == 0)
        {
            return;
        }
        char line[500];
        int at = snprintf(line, sizeof(line), "LUA heap=%dK", int(LuaHeapBytes() / 1024));
        for (uint32_t i = 0; i < sNumLuaPerf; ++i)
        {
            LuaPerf& e = sLuaPerf[i];
            const float worst = glm::max(e.mWorstMs, e.mFrameMs);
            char item[96];
            snprintf(item, sizeof(item), " %s=%.2f/%.1fms+%.1fK-%.1fK", e.mName, e.mSumMs / frames, worst,
                     e.mAllocKb / frames, e.mFreedKb / frames);
            if (at + int(strlen(item)) >= int(sizeof(line)) - 1)
            {
                OctLog("%s", line);                         // too long for one line: go on in another
                at = snprintf(line, sizeof(line), "LUA+");
            }
            at += snprintf(line + at, sizeof(line) - at, "%s", item);
            e.mSumMs = 0.0;
            e.mWorstMs = 0.0f;
            e.mFrameMs = 0.0f;
            e.mAllocKb = e.mFreedKb = 0.0;
        }
        OctLog("%s", line);
    }

    // As a frame ends: each entry's time in it kept, for a HITCH line logged in the next (the frame's length is only
    // known then: the clock is read as the next one starts)
    void LuaPerfFrameDone(uint32_t frame)
    {
        for (uint32_t i = 0; i < sNumLuaPerf; ++i)
        {
            sLuaPerf[i].mPrevMs = (sLuaPerf[i].mFrame == frame) ? sLuaPerf[i].mFrameMs : 0.0f;
        }
    }

    // The scripts that took a millisecond or more in the last frame, onto a HITCH line
    int AppendLuaHitch(char* line, int at, int size)
    {
        for (uint32_t i = 0; i < sNumLuaPerf && at < size - 40; ++i)
        {
            if (sLuaPerf[i].mPrevMs >= 1.0f)
            {
                at += snprintf(line + at, size - at, " %s=%.1f", sLuaPerf[i].mName, sLuaPerf[i].mPrevMs);
            }
        }
        return at;
    }
}

void OctLuaPerfBegin(const char* name)
{
    if (!OctPerfLogging())                  // (no log: nothing to time -- the Lua heap read twice and the clock
        return;                             //  twice a script a frame for nothing)
    if (sNumLuaOpen < sizeof(sLuaOpen) / sizeof(sLuaOpen[0]))
    {
        LuaPerfOpen& o = sLuaOpen[sNumLuaOpen++];
        o.mEntry = FindLuaPerf(name);
        o.mStartBytes = LuaHeapBytes();
        o.mStartTicks = gettime();
    }
}

void OctLuaPerfEnd()
{
    if (!OctPerfLogging())
        return;
    if (sNumLuaOpen > 0)
    {
        const uint64_t nowTicks = gettime();
        LuaPerfOpen& o = sLuaOpen[--sNumLuaOpen];
        if (o.mEntry != nullptr)
        {
            const float ms = float(double(nowTicks - o.mStartTicks) / double(TB_TIMER_CLOCK));
            LuaPerfAdd(o.mEntry, ms, LuaHeapBytes() - o.mStartBytes);
        }
    }
}

// HITCH: a frame over kHitchMs, logged as it happens -- its length and what it spent it on (each stat of a
// millisecond or more, then each script's). The clock is read as a frame starts, so a frame's length is known only in
// the next one: what's logged is the frame before (sPrev), as kept when it ended. (The PERF worst line is the same.)
static const float kHitchMs = 25.0f;

static void LogFrameStats(const std::vector<CpuStat>& stats, float deltaTime)
{
    static float sSum[kPerfMaxStats] = {};
    static float sWorst[kPerfMaxStats] = {};
    static float sPrev[kPerfMaxStats] = {};             // the frame before's stats: the one deltaTime is the length of
    static bool sHavePrev = false;
    static float sWorstFrame = 0.0f;
    static float sTime = 0.0f;
    static uint32_t sFrames = 0;
    static uint32_t sEpoch = 0;

    if (sEpoch != OctPerfEpoch())           // (a new window asked for: what's gathered so far dropped)
    {
        sEpoch = OctPerfEpoch();
        for (uint32_t i = 0; i < kPerfMaxStats; ++i)
        {
            sSum[i] = 0.0f;
            sWorst[i] = 0.0f;
        }
        sWorstFrame = 0.0f;
        sTime = 0.0f;
        sFrames = 0;
        sHavePrev = false;
        return;
    }

    uint32_t count = glm::min<uint32_t>(uint32_t(stats.size()), kPerfMaxStats);
    float frameMs = deltaTime * 1000.0f;

    for (uint32_t i = 0; i < count; ++i)
    {
        sSum[i] += stats[i].mTime;
    }

    if (frameMs > kHitchMs && sHavePrev)
    {
        char line[500];
        int at = snprintf(line, sizeof(line), "HITCH %.0fms:", frameMs);
        for (uint32_t i = 0; i < count && at < int(sizeof(line)) - 24; ++i)
        {
            if (sPrev[i] >= 1.0f)
            {
                at += snprintf(line + at, sizeof(line) - at, " %s=%.1f", stats[i].mName, sPrev[i]);
            }
        }
        at += snprintf(line + at, sizeof(line) - at, " | lua");
        at = AppendLuaHitch(line, at, int(sizeof(line)));
        OctLog("%s", line);
    }

    if (frameMs > sWorstFrame)
    {
        sWorstFrame = frameMs;
        for (uint32_t i = 0; i < count; ++i)
        {
            sWorst[i] = sHavePrev ? sPrev[i] : stats[i].mTime;
        }
    }

    for (uint32_t i = 0; i < count; ++i)
    {
        sPrev[i] = stats[i].mTime;
    }
    sHavePrev = true;
    LuaPerfFrameDone(GetEngineState()->mFrameNumber);

    sTime += deltaTime;
    sFrames++;

    if (sTime >= kPerfLogPeriod)
    {
        char line[500];
        struct mallinfo info = mallinfo();
        size_t freeBytes = info.fordblks + size_t((char*)SYS_GetArena1Hi() - (char*)SYS_GetArena1Lo());
        int gpuK = 0;
#if API_GX
        gpuK = int(GxGpuFreeBytes() / 1024);        // (GPU memory's region: its free blocks, GxGpuMem.cpp)
#endif
        const int freeK = int(freeBytes / 1024) + gpuK;
        // free: all of it; heap: the gaps inside what malloc has taken; arena: what it can still take; gpu: the free
        // blocks inside the GPU's region (textures' and display lists' only: malloc -- Lua's heap -- can't use them)
        int at = snprintf(line, sizeof(line), "PERF %.1ffps free=%dK heap=%dK arena=%dK gpu=%dK avg", sFrames / sTime,
                          freeK, int(info.fordblks / 1024),
                          int(((char*)SYS_GetArena1Hi() - (char*)SYS_GetArena1Lo()) / 1024), gpuK);

        for (uint32_t i = 0; i < count && at < int(sizeof(line)) - 24; ++i)
        {
            at += snprintf(line + at, sizeof(line) - at, " %s=%.1f", stats[i].mName, sSum[i] / sFrames);
        }

        // Two lines, the average and the worst frame: one no longer fits OctLog's 512 bytes.
        OctLog("%s", line);

        at = snprintf(line, sizeof(line), "PERF worst %.0fms", sWorstFrame);

        for (uint32_t i = 0; i < count && at < int(sizeof(line)) - 24; ++i)
        {
            at += snprintf(line + at, sizeof(line) - at, " %s=%.1f", stats[i].mName, sWorst[i]);
        }

        OctLog("%s", line);
        LogLuaPerf(sFrames);

        int a = snprintf(sPerfAverage, sizeof(sPerfAverage), "avg");
        int w = snprintf(sPerfWorst, sizeof(sPerfWorst), "worst %.0f:", sWorstFrame);
        for (uint32_t i = 0; i < count; ++i)
        {
            // Three letters of the name, and only what took a millisecond somewhere: it has to fit a screen.
            if (sSum[i] / sFrames < 1.0f && sWorst[i] < 1.0f) continue;
            if (a < int(sizeof(sPerfAverage)) - 16) a += snprintf(sPerfAverage + a, sizeof(sPerfAverage) - a, " %.3s %.0f", stats[i].mName, sSum[i] / sFrames);
            if (w < int(sizeof(sPerfWorst)) - 16) w += snprintf(sPerfWorst + w, sizeof(sPerfWorst) - w, " %.3s %.0f", stats[i].mName, sWorst[i]);
        }

        for (uint32_t i = 0; i < kPerfMaxStats; ++i)
        {
            sSum[i] = 0.0f;
            sWorst[i] = 0.0f;
        }
        sWorstFrame = 0.0f;
        sTime = 0.0f;
        sFrames = 0;
    }
}
#endif

static volatile uint32_t sPerfEpoch = 0;

void OctPerfRestart()
{
    sPerfEpoch = sPerfEpoch + 1;
}

uint32_t OctPerfEpoch()
{
    return sPerfEpoch;
}

void Profiler::BeginFrame()
{
#if PROFILING_ENABLED
    // Clear out the start/end/elapse time on all stats
    for (uint32_t i = 0; i < mCpuFrameStats.size(); ++i)
    {
        mCpuFrameStats[i].mTime = 0.0f;
        mCpuFrameStats[i].mStartTime = 0;
        mCpuFrameStats[i].mEndTime = 0;
    }
#endif
}

void Profiler::EndFrame()
{
#if PROFILING_ENABLED
    float deltaTime = GetAppClock()->DeltaTime();

    // Calculate the elapsed time in milliseconds from the start/end microsecond times
    for (uint32_t i = 0; i < mCpuFrameStats.size(); ++i)
    {
        mCpuFrameStats[i].mSmoothedTime = Maths::Damp(mCpuFrameStats[i].mSmoothedTime, mCpuFrameStats[i].mTime, 0.05f, deltaTime);
    }

#if PLATFORM_DOLPHIN
    LogFrameStats(mCpuFrameStats, deltaTime);
#endif

    for (uint32_t i = 0; i < mGpuStats.size(); ++i)
    {
        mGpuStats[i].mSmoothedTime = Maths::Damp(mGpuStats[i].mSmoothedTime, mGpuStats[i].mTime, 0.05f, deltaTime);
    }
#endif
}

void Profiler::BeginCpuStat(const char* name, bool persistent)
{
#if PROFILING_ENABLED
    CpuStat* stat = FindCpuStat(name, persistent);

    if (stat == nullptr)
    {
        CpuStat newStat;
        strncpy(newStat.mName, name, STAT_NAME_LENGTH);

        if (persistent)
        {
            mCpuPersistentStats.push_back(newStat);
            stat = &mCpuPersistentStats.back();
        }
        else
        {
            mCpuFrameStats.push_back(newStat);
            stat = &mCpuFrameStats.back();
        }
    }

#if PLATFORM_DOLPHIN
    stat->mStartTime = gettime();            // (the timebase's ticks: EndCpuStat takes them back to ms)
#else
    stat->mStartTime = SYS_GetTimeMicroseconds();
#endif
#endif
}

void Profiler::EndCpuStat(const char* name, bool persistent)
{
#if PROFILING_ENABLED
    CpuStat* stat = FindCpuStat(name, persistent);
    OCT_ASSERT(stat);

    if (stat)
    {
#if PLATFORM_DOLPHIN
        stat->mEndTime = gettime();
        stat->mTime += float(double(stat->mEndTime - stat->mStartTime) / double(TB_TIMER_CLOCK));
#else
        stat->mEndTime = SYS_GetTimeMicroseconds();
        stat->mTime += (stat->mEndTime - stat->mStartTime) / 1000.0f;
#endif
    }
#endif
}

void Profiler::BeginGpuStat(const char* name)
{
#if PROFILING_ENABLED
    GFX_BeginGpuTimestamp(name);
#endif
}

void Profiler::EndGpuStat(const char* name)
{
#if PROFILING_ENABLED
    GFX_EndGpuTimestamp(name);
#endif
}

void Profiler::SetGpuStatTime(const char* name, float time)
{
    // The GFX implementation is responsible for calling this on all GPU stats at Frame's end.
#if PROFILING_ENABLED
    GpuStat* gpuStat = nullptr;
    for (uint32_t i = 0; i < mGpuStats.size(); ++i)
    {
        if (strncmp(mGpuStats[i].mName, name, STAT_NAME_LENGTH) == 0)
        {
            gpuStat = &mGpuStats[i];
            break;
        }
    }

    if (gpuStat == nullptr)
    {
        mGpuStats.push_back(GpuStat());
        gpuStat = &(mGpuStats.back());
        strncpy(gpuStat->mName, name, STAT_NAME_LENGTH);
    }

    gpuStat->mTime = time;
#endif
}

CpuStat* Profiler::FindCpuStat(const char* name, bool persistent)
{
    std::vector<CpuStat>& stats = persistent ? mCpuPersistentStats : mCpuFrameStats;
    CpuStat* retStat = nullptr;

#if PROFILING_ENABLED
    for (uint32_t i = 0; i < stats.size(); ++i)
    {
        if (strncmp(stats[i].mName, name, STAT_NAME_LENGTH) == 0)
        {
            retStat = &stats[i];
            break;
        }
    }
#endif

    return retStat;
}

const std::vector<CpuStat>& Profiler::GetCpuFrameStats() const
{
    return mCpuFrameStats;
}

const std::vector<CpuStat>& Profiler::GetCpuPersistentStats() const
{
    return mCpuPersistentStats;
}

const std::vector<GpuStat>& Profiler::GetGpuStats() const
{
    return mGpuStats;
}

void Profiler::LogPersistentStats()
{
    LogDebug("----- Persistent Stats -----");

    for (uint32_t i = 0; i < mCpuPersistentStats.size(); ++i)
    {
        LogDebug("%s: %f", mCpuPersistentStats[i].mName, mCpuPersistentStats[i].mTime);
    }

    LogDebug("----------------------------");
}

void Profiler::DumpPersistentStats()
{
    FILE* statFile = fopen("CpuStats.csv", "w");

    if (statFile != nullptr)
    {
        for (uint32_t i = 0; i < mCpuPersistentStats.size(); ++i)
        {
            fprintf(statFile, "%s, %f\n", mCpuPersistentStats[i].mName, mCpuPersistentStats[i].mTime);
        }

        fclose(statFile);
        statFile = nullptr;
    }
}

void CreateProfiler()
{
#if PROFILING_ENABLED
    if (sProfiler == nullptr)
    {
        sProfiler = new Profiler();
    }
#endif
}

void DestroyProfiler()
{
#if PROFILING_ENABLED
    if (sProfiler != nullptr)
    {
        delete sProfiler;
        sProfiler = nullptr;
    }
#endif
}

Profiler* GetProfiler()
{
#if PROFILING_ENABLED
    return sProfiler;
#else
    return nullptr;
#endif
}
