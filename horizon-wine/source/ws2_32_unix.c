/* Build Wine's full native and WoW64 resolver tables in the static runtime. */
#include "config.h"
#include <arpa/inet.h>
#include <netdb.h>
#include <strings.h>
#undef HAVE_IFADDRS_H
#undef HAVE_LINUX_GETHOSTBYNAME_R_6
#define WINE_NX_WS2
#define __wine_unix_call_funcs wine_nx_ws2_32_unix_funcs
#define __wine_unix_call_wow64_funcs wine_nx_ws2_32_wow64_unix_funcs
#include "../../dlls/ws2_32/unixlib.c"

const unsigned int wine_nx_ws2_32_wow64_unix_count = ARRAY_SIZE(wine_nx_ws2_32_wow64_unix_funcs);
