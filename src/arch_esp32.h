#pragma once

#if MG_ARCH == MG_ARCH_ESP32

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include "esp_idf_version.h"  // keep this include
#include "esp_mac.h"          // keep this include
#include "esp_ota_ops.h"      // keep this include
#include "esp_system.h"       // keep this include
#include "esp_timer.h"        // keep this include
#if MG_ENABLE_HEALTH
#include "esp_core_dump.h"     // keep this include
#include "esp_memory_utils.h"  // keep this include
#include "esp_partition.h"     // keep this include
#endif

#define MG_PATH_MAX 128

#ifndef MG_ENABLE_POSIX_FS
#define MG_ENABLE_POSIX_FS 1
#endif

#endif
