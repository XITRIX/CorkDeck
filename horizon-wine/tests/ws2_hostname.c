#include <assert.h>
#include <sys/mman.h>
#ifdef __APPLE__
/* Apple Silicon reserves the low 4 GiB. Model a WoW64 address as an
 * offset into this test's buffer while keeping NULL distinct. */
#include "windef.h"
static char *guest_base;
#undef ULongToPtr
#undef PtrToUlong
#define ULongToPtr(x) ((x) ? (void *)(guest_base + ((x) - 0x10000u)) : NULL)
#define PtrToUlong(p) ((p) ? (ULONG)((char *)(p) - guest_base + 0x10000u) : 0)
#define MAP_FIXED_NOREPLACE 0
#endif

#define gethostid mock_gethostid
#define gethostbyaddr mock_gethostbyaddr
#define getaddrinfo mock_getaddrinfo
#define freeaddrinfo mock_freeaddrinfo
#include "../source/ws2_32_unix.c"

/* Exercise Wine's process-stable ordering with a deterministic seed. */
TEB *WINAPI NtCurrentTeb(void)
{
    static PEB peb = { .NumberOfProcessors = 1 };
    static TEB teb = { .Peb = &peb };
    return &teb;
}
NTSTATUS WINAPI NtQuerySystemInformation(SYSTEM_INFORMATION_CLASS cls, PVOID buf, ULONG len, PULONG size)
{
    assert(cls == SystemInterruptInformation);
    memset(buf, 0, len);
    *size = len;
    return STATUS_SUCCESS;
}
int __cdecl __wine_dbg_output(const char *msg) { return 0; }
int __cdecl __wine_dbg_header(enum __wine_debug_class cls, struct __wine_debug_channel *channel,
                             const char *function) { return -1; }

static NTSTATUS get_host_by_name(const char *name, void *buffer, unsigned int *size, BOOL wow64)
{
    if (wow64)
    {
        char *guest = (char *)buffer - 0x400;
        strcpy(guest, name);
        struct { ULONG name, host, size; } args = { PtrToUlong(guest), PtrToUlong(buffer), PtrToUlong(size) };
        return wine_nx_ws2_32_wow64_unix_funcs[ws_unix_gethostbyname](&args);
    }
    struct gethostbyname_params args = { name, buffer, size };
    return wine_nx_ws2_32_unix_funcs[ws_unix_gethostbyname](&args);
}

static long local_ip;
static int dns_error, dns_calls, dns_frees;
static int expected_type = SOCK_STREAM, expected_protocol = -1;
static struct sockaddr_in addresses[2];
static struct addrinfo records[3];
static const char node[] = "example.test", port[] = "443";
static const struct addrinfo *original;
static int partial;


#ifdef __SWITCH2__
#include <pthread.h>
struct resolver_job { void (*fn)(void *); void *arg; };
static void *run_resolver( void *opaque )
{
    struct resolver_job *job = opaque;
    job->fn(job->arg);
    return NULL;
}

int wine_nx_resolve_native( void (*fn)(void *), void *arg )
{
    pthread_t thread;
    struct resolver_job job = {fn, arg};
    /* Alternate successful dispatch and the no-worker fallback. */
    if (dns_calls & 1) return 0;
    assert(!pthread_create(&thread, NULL, run_resolver, &job));
    assert(!pthread_join(thread, NULL));
    errno = 0;
    return 1;
}
#endif

long mock_gethostid(void) { return local_ip; }
static const void *guest_addr;
struct hostent *mock_gethostbyaddr(const void *addr, socklen_t len, int family)
{
    static char *aliases[] = { NULL }, *list[] = { (char *)&addresses[0].sin_addr, NULL };
    static struct hostent result = { .h_name = "reverse.test", .h_aliases = aliases, .h_addrtype = AF_INET,
                                     .h_length = 4, .h_addr_list = list };
    assert(addr != guest_addr && family == AF_INET && len == 4 && !memcmp(addr, guest_addr, 4));
    return &result;
}
int mock_getaddrinfo( const char *name, const char *service, const struct addrinfo *hints, struct addrinfo **out )
{
    assert( name && !strcmp(name, "example.test") );
    if (partial)
    {
        assert(service && !strcmp(service, port));
#ifdef __SWITCH2__
        assert(name != node && service != port && hints != original);
#endif
    }
    else assert( !service && hints->ai_family == AF_INET && hints->ai_socktype == expected_type );
    if (expected_protocol != -1) assert(hints->ai_protocol == expected_protocol);
    dns_calls++;
    if (dns_error == EAI_SYSTEM) { errno = EAGAIN; return dns_error; }
    *out = records;
    return dns_error;
}
void mock_freeaddrinfo( struct addrinfo *info ) { assert(info == records); dns_frees++; }

static void check_host( void *buffer, BOOL wow64, unsigned int count, const char *name, uint32_t ip )
{
    char *hostname;
    void *first;
    if (wow64)
    {
        struct WS_hostent32 *host = buffer;
        ULONG *list = ULongToPtr(host->h_addr_list);
        hostname = ULongToPtr(host->h_name);
        assert(host->h_addrtype == WS_AF_INET && host->h_length == 4);
        assert(!*(ULONG *)ULongToPtr(host->h_aliases));
        assert(!list[count]);
        first = ULongToPtr(list[0]);
    }
    else
    {
        struct WS_hostent *host = buffer;
        hostname = host->h_name;
        assert(host->h_addrtype == WS_AF_INET && host->h_length == 4);
        assert(!host->h_aliases[0] && !host->h_addr_list[count]);
        first = host->h_addr_list[0];
    }
    assert(!strcmp(hostname, name));
    assert(!memcmp(first, &ip, 4));
}

static void check_partial_answers(void)
{
    struct WS_addrinfo hints = { .ai_flags = WS_AI_CANONNAME }, buf[8];
    unsigned int size = 0;
    struct getaddrinfo_params args = { node, port, &hints, buf, &size };
    struct addrinfo local = {0}, *answer = records;
    int start = dns_calls;

    partial = 1;
    records[0].ai_addr = NULL;
    records[1].ai_addrlen = 2;
    records[1].ai_next = &records[2];
    assert(unix_getaddrinfo(&args) == WSAHOST_NOT_FOUND);
    records[2].ai_family = AF_INET;
    records[2].ai_addr = (void *)&addresses[0];
    records[2].ai_addrlen = sizeof(addresses[0]);
    records[2].ai_canonname = (char *)node;
    assert(unix_getaddrinfo(&args) == ERROR_INSUFFICIENT_BUFFER);
    assert(size == sizeof(buf[0]) + 32);
    assert(!unix_getaddrinfo(&args));
    assert(!buf[0].ai_next && !strcmp(buf[0].ai_canonname, node));
    original = &local;
    dns_error = EAI_SYSTEM;
    assert(nx_resolve(node, port, &local, &answer) == EAI_SYSTEM && errno == EAGAIN && !answer);
    dns_error = 0;
    assert(!nx_resolve(node, port, &local, &answer) && answer == records);
    assert(dns_calls == start + 5);
}

static void check_reverse(char *memory)
{
    struct WS_sockaddr_in *addr = (void *)(memory + 0x3000);
    char *host = memory + 0x4000, *service = memory + 0x5000;
    struct getnameinfo_params args = { (void *)addr, sizeof(*addr), host, 64, service, 16,
                                       WS_NI_NUMERICHOST | WS_NI_NUMERICSERV };
    struct { ULONG addr, len, host, host_len, service, service_len, flags; } args32 =
        { PtrToUlong(addr), sizeof(*addr), PtrToUlong(host), 64, PtrToUlong(service), 16, args.flags };
    addr->sin_family = WS_AF_INET;
    addr->sin_port = htons(443);
    memcpy(&addr->sin_addr, &addresses[0].sin_addr, 4);
    unsigned int *size = (void *)(memory + 0x6000);
    struct gethostbyaddr_params byaddr = { &addr->sin_addr, 4, WS_AF_INET, (void *)host, size };
    struct { ULONG addr, len, family, host, size; } byaddr32 =
        { PtrToUlong(&addr->sin_addr), 4, WS_AF_INET, PtrToUlong(host), PtrToUlong(size) };
    guest_addr = &addr->sin_addr;
    *size = 1024;
    assert(!wine_nx_ws2_32_unix_funcs[ws_unix_gethostbyaddr](&byaddr));
    check_host(host, FALSE, 1, "reverse.test", addresses[0].sin_addr.s_addr);
    assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_gethostbyaddr](&byaddr32));
    check_host(host, TRUE, 1, "reverse.test", addresses[0].sin_addr.s_addr);
    assert(!wine_nx_ws2_32_unix_funcs[ws_unix_getnameinfo](&args));
    assert(!strcmp(host, "10.0.0.1") && !strcmp(service, "443"));
    host[0] = service[0] = 0;
    assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getnameinfo](&args32));
    assert(!strcmp(host, "10.0.0.1") && !strcmp(service, "443"));
    args32.len = 1;
    assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getnameinfo](&args32) == WSAEAFNOSUPPORT);
}

int main(void)
{
    char *memory = mmap((void *)0x18000000, 0x10000, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    unsigned int *size = (void *)(memory + 0x1000), needed;
    struct { ULONG name, host, size; } byname;
    struct { ULONG name; unsigned int size; } hostname;
    int wide;

    assert(memory != MAP_FAILED);
#ifdef __APPLE__
    guest_base = memory;
#endif
    hostname.name = PtrToUlong(memory);
    hostname.size = 1;
    assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_gethostname](&hostname) == ERROR_INSUFFICIENT_BUFFER);
    hostname.size = 100;
    assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_gethostname](&hostname));
    assert(!strcmp(memory, "wine-nx"));
    byname.name = PtrToUlong(memory);
    byname.host = PtrToUlong(memory + 0x2000);
    byname.size = PtrToUlong(size);
    local_ip = htonl(0xc0a8010a);
    *size = 0;
    assert(wine_nx_ws2_32_wow64_unix_funcs[2](&byname) == ERROR_INSUFFICIENT_BUFFER);
    needed = *size;
    memset(memory + 0x2000, 0x5a, needed + 1);
    *size = needed - 1;
    assert(wine_nx_ws2_32_wow64_unix_funcs[2](&byname) == ERROR_INSUFFICIENT_BUFFER);
    assert((unsigned char)memory[0x2000] == 0x5a);
    assert(*size == needed);
    assert(!wine_nx_ws2_32_wow64_unix_funcs[2](&byname));
    check_host(memory + 0x2000, TRUE, 1, "wine-nx", local_ip);
    assert((unsigned char)memory[0x2000 + needed] == 0x5a);
    assert(!dns_calls);

    addresses[0].sin_family = addresses[1].sin_family = AF_INET;
    records[0].ai_family = records[1].ai_family = AF_INET;
    records[0].ai_addrlen = records[1].ai_addrlen = sizeof(addresses[0]);
    records[0].ai_addr = (void *)&addresses[0];
    records[1].ai_addr = (void *)&addresses[1];
    records[0].ai_next = &records[1];
    records[0].ai_canonname = "canonical.test";
    addresses[0].sin_addr.s_addr = htonl(0x0a000001);
    addresses[1].sin_addr.s_addr = htonl(0x0a000002);
    for (wide = 0; wide < 2; wide++)
    {
        *size = 1024;
        local_ip = INADDR_LOOPBACK;
        assert(!get_host_by_name("WINE-NX", memory + 0x2000, size, !wide));
        check_host(memory + 0x2000, !wide, 1, "wine-nx", htonl(INADDR_LOOPBACK));
        assert(!get_host_by_name("example.test", memory + 0x2000, size, !wide));
        check_host(memory + 0x2000, !wide, 2, "canonical.test", addresses[0].sin_addr.s_addr);
    }
    assert(dns_calls == 2 && dns_frees == 2);
    dns_error = EAI_AGAIN;
    assert(get_host_by_name("example.test", memory + 0x2000, size, TRUE) == WSATRY_AGAIN);
    assert(dns_frees == 2);

    /* getaddrinfo, 32-bit: libnx names every entry, Windows names only the
     * first and only when AI_CANONNAME is asked for. */
    {
        struct { ULONG node, service, hints, info, size; } gai;
        struct WS_addrinfo32 *hints = (void *)(memory + 0x1800), *first, *second;
        dns_error = 0;
        records[1].ai_canonname = "canonical.test";
        strcpy(memory, "example.test");
        memset(hints, 0, sizeof(*hints));
        hints->ai_family = WS_AF_INET;
        hints->ai_socktype = SOCK_STREAM;
        gai.node = PtrToUlong(memory);
        gai.service = 0;
        gai.hints = PtrToUlong(hints);
        gai.info = PtrToUlong(memory + 0x2000);
        gai.size = PtrToUlong(size);
        *size = 1024;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        first = (void *)(memory + 0x2000);
        second = ULongToPtr(first->ai_next);
        assert(!first->ai_canonname && second && !second->ai_canonname && !second->ai_next);
        assert(!(PtrToUlong(second) & 3));
        assert(!memcmp((char *)ULongToPtr(second->ai_addr) + 4, &addresses[1].sin_addr, 4));
        hints->ai_flags = AI_CANONNAME;
        *size = 1024;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        second = ULongToPtr(first->ai_next);
        assert(!strcmp(ULongToPtr(first->ai_canonname), "canonical.test"));
        assert(second && !second->ai_canonname && !(PtrToUlong(second) & 3));

        /* IPv6 queries: no addresses unless IPv4 ones may come mapped */
        hints->ai_flags = 0;
        hints->ai_family = WS_AF_INET6;
        *size = 1024;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSAHOST_NOT_FOUND);
        hints->ai_flags = WS_AI_V4MAPPED;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        second = ULongToPtr(first->ai_next);
        assert(first->ai_family == WS_AF_INET6 && first->ai_addrlen == 28 && second && !second->ai_next);
        {
            const unsigned char *a = ULongToPtr(first->ai_addr);
            static const unsigned char prefix[12] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff};
            assert(a[0] == WS_AF_INET6 && !a[1] && !memcmp(a + 4, "\0\0\0\0", 4));
            assert(!memcmp(a + 8, prefix, 12) && !memcmp(a + 20, &addresses[0].sin_addr, 4));
        }
        hints->ai_family = WS_AF_INET;
        hints->ai_flags = 0;
        int calls = dns_calls;
        hints->ai_socktype = 999;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSAESOCKTNOSUPPORT && calls == dns_calls);
        expected_type = 0;
        expected_protocol = hints->ai_protocol = IPPROTO_TCP;
        hints->ai_socktype = SOCK_DGRAM;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        assert(first->ai_socktype == SOCK_DGRAM && first->ai_protocol == IPPROTO_TCP);
        expected_protocol = hints->ai_protocol = IPPROTO_UDP;
        hints->ai_socktype = SOCK_STREAM;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        assert(first->ai_socktype == SOCK_STREAM && first->ai_protocol == IPPROTO_UDP);
        expected_type = SOCK_STREAM;
        expected_protocol = 0;
        hints->ai_protocol = IPPROTO_IPV6;
        assert(!wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai));
        assert(first->ai_protocol == IPPROTO_IPV6);
        hints->ai_protocol = 0;
        dns_error = EAI_SERVICE;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSATYPE_NOT_FOUND);
        dns_error = EAI_SOCKTYPE;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSAESOCKTNOSUPPORT);
        dns_error = EAI_BADFLAGS;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSAEINVAL);
        dns_error = 0;
#ifdef EAI_NODATA
        dns_error = EAI_NODATA;
        assert(wine_nx_ws2_32_wow64_unix_funcs[ws_unix_getaddrinfo](&gai) == WSAHOST_NOT_FOUND);
        dns_error = 0;
#endif
    }
    check_reverse(memory);
    check_partial_answers();
#ifdef __SWITCH2__
    assert(wine_nx_dns_started == (unsigned)dns_calls && wine_nx_dns_finished == wine_nx_dns_started);
#endif
    assert(!munmap(memory, 0x10000));
    puts("Winsock hostname tests passed");
}
