#include <wchar.h>
#define __WINESRC__
#include "windef.h"
#undef __WINESRC__
#include "winbase.h"
#define __WINESRC__
#ifdef __APPLE__
/* Wine's winsock2.h declares these as functions. */
#include <machine/endian.h>
#undef htonl
#undef htons
#undef ntohl
#undef ntohs
#endif
