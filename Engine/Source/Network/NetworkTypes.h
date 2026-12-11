#pragma once

#include <stdint.h>

#if PLATFORM_WINDOWS
#include <winsock.h>
#elif PLATFORM_DOLPHIN
#include <network.h>
#endif

#if PLATFORM_WINDOWS
    typedef SOCKET SocketHandle;
#elif PLATFORM_DOLPHIN
    typedef int32_t SocketHandle;
#endif

