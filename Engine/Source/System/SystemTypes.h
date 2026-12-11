#pragma once

#include "Constants.h"
#include "Maths.h"
#include <string>

#if PLATFORM_WINDOWS
#include <Windows.h>
#elif PLATFORM_DOLPHIN
#include <gccore.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#endif

#if PLATFORM_WINDOWS
typedef HANDLE ThreadObject;
typedef HANDLE MutexObject;
typedef DWORD ThreadFuncRet;
#elif PLATFORM_DOLPHIN
typedef lwp_t ThreadObject;
typedef mutex_t MutexObject;
typedef void* ThreadFuncRet;
#endif

typedef ThreadFuncRet(*ThreadFuncFP)(void*);

#define THREAD_RETURN() return 0;

enum class ScreenOrientation : uint8_t
{
    Landscape,
    Portrait,
    Auto,

    Count
};

struct DirEntry
{
    char mDirectoryPath[MAX_PATH_SIZE + 1] = { };
    char mFilename[MAX_PATH_SIZE + 1] = { };
    bool mDirectory = false;
    bool mValid = false;

#if PLATFORM_WINDOWS
    WIN32_FIND_DATA mFindData = { };
    HANDLE mFindHandle = nullptr;
#elif PLATFORM_DOLPHIN
    DIR* mDir = nullptr;
    void* mIsoEnum = nullptr;   // ISO FST directory enumeration state (nullptr = FAT)
#endif
};

struct SystemState
{
#if PLATFORM_WINDOWS
    HINSTANCE mConnection = nullptr;
    HWND mWindow = nullptr;
    POINT mMinSize = {};
    bool mWindowHasFocus = true;
    bool mFullscreen = false;
#elif PLATFORM_DOLPHIN
    void* mFrameBuffers[2] = { };
    void* mConsoleBuffer = nullptr;
    GXRModeObj mGxRmode = { };
    uint32_t mFrameIndex = 0;
    void* mMemoryCardMountArea = nullptr;
    bool mMemoryCardMounted = false;
#endif
};

enum class LogSeverity : uint32_t
{
    Debug,
    Warning,
    Error,

    Count
};

struct MemoryStat
{
    std::string mName;
    uint64_t mBytesFree = 0;
    uint64_t mBytesAllocated = 0;
};
