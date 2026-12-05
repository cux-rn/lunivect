/*
 * Lunivect Core - internal: operating-system headers with consistent configuration.
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/core may include this file.
 */
#ifndef LUNIVECT_SRC_CORE_OS_H
#define LUNIVECT_SRC_CORE_OS_H

#include "lunivect/config.h"

#if defined(LNV_PLATFORM_WINDOWS)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  if defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
#    ifndef _GNU_SOURCE
#      define _GNU_SOURCE
#    endif
#  elif defined(LNV_PLATFORM_APPLE)
#    ifndef _DARWIN_C_SOURCE
#      define _DARWIN_C_SOURCE
#    endif
#  endif
#  include <errno.h>
#  include <fcntl.h>
#  include <pthread.h>
#  include <sched.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <time.h>
#  include <unistd.h>
#endif

#endif /* LUNIVECT_SRC_CORE_OS_H */
