/*
 *  platform setting definition (ESP-IDF 5.x port)
 *
 *  (c) Philippe, philippe_44@outlook.com
 *
 * This software is released under the MIT License.
 * https://opensource.org/licenses/MIT
 */

#ifndef __PLATFORM_H
#define __PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"

#ifndef min
#define min(a,b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a,b) (((a) > (b)) ? (a) : (b))
#endif

typedef int16_t   s16_t;
typedef int32_t   s32_t;
typedef int64_t   s64_t;
typedef uint8_t   u8_t;
typedef uint16_t  u16_t;
typedef uint32_t  u32_t;
typedef unsigned long long u64_t;

#define last_error() errno
#define ERROR_WOULDBLOCK EWOULDBLOCK
#define closesocket(s) close(s)
#define S_ADDR(X) X.s_addr

typedef struct ntp_s {
  u32_t seconds;
  u32_t fraction;
} ntp_t;

u32_t raop_gettime_ms(void);
#define gettime_ms raop_gettime_ms

#endif  // __PLATFORM_H
