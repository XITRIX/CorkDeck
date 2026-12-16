/* Included by Wine's ws2_32 Unix side. Keep the SDK and service IPC
 * details here. Wine owns all Win32 conversion, packing and dispatch. */
static const char local_hostname[] = "wine-nx";

#ifdef __SWITCH2__
unsigned int wine_nx_dns_started, wine_nx_dns_finished;
struct nx_dns_request
{
    char *host, *port;
    struct addrinfo hints, *answer;
    int ret, saved_errno;
};

static void nx_dns_run( void *opaque )
{
    struct nx_dns_request *req = opaque;
    __atomic_fetch_add(&wine_nx_dns_started, 1, __ATOMIC_RELAXED);
    req->ret = getaddrinfo(req->host, req->port, &req->hints, &req->answer);
    req->saved_errno = errno;
    __atomic_fetch_add(&wine_nx_dns_finished, 1, __ATOMIC_RELAXED);
}
#endif

/* The resolver can pass its inputs to service IPC. Keep the buffers in
 * native heap memory for the duration of the request, off guest mappings. */
static int nx_resolve( const char *node, const char *service, const struct addrinfo *hints,
                       struct addrinfo **out )
{
#ifdef __SWITCH2__
    extern int wine_nx_resolve_native( void (*resolve)(void *), void *args );
    struct nx_dns_request *req = calloc(1, sizeof(*req));
    int ret = EAI_MEMORY, saved;
    *out = NULL;
    if (!req) return ret;
    req->host = node ? strdup(node) : NULL;
    req->port = service ? strdup(service) : NULL;
    if ((node && !req->host) || (service && !req->port)) saved = errno;
    else
    {
        req->hints = *hints;
        if (!wine_nx_resolve_native(nx_dns_run, req)) nx_dns_run(req);
        ret = req->ret;
        saved = req->saved_errno;
        if (!ret) *out = req->answer;
    }
    free(req->port);
    free(req->host);
    free(req);
    errno = saved;
    return ret;
#else
    *out = NULL;
    return getaddrinfo(node, service, hints, out);
#endif
}

static int nx_ipv4_result( const struct addrinfo *ai )
{
    return ai->ai_family == AF_INET && ai->ai_addr && ai->ai_addrlen >= sizeof(struct sockaddr_in);
}

/* libnx only resolves IPv4, may return incomplete records and repeats the
 * canonical name on every record. Keep the service reply intact for its
 * own freeaddrinfo() and expose a POSIX view for Wine. */
struct nx_answer
{
    struct addrinfo info;
    struct addrinfo *owner;
    struct sockaddr_in6 mapped;
};

static int nx_getaddrinfo( const char *node, const char *service, const struct addrinfo *hints,
                           struct addrinfo **out )
{
    struct addrinfo query = {0}, *answer = NULL, *src;
    struct nx_answer *list, *dst;
    size_t count = 0;
    int mapped, ret;

    *out = NULL;
    if (hints) query = *hints;
    mapped = query.ai_family == AF_INET6;
    if (mapped && !(query.ai_flags & AI_V4MAPPED)) return EAI_NONAME;
    if (!mapped && query.ai_family != AF_UNSPEC && query.ai_family != AF_INET) return EAI_FAMILY;
    query.ai_family = AF_INET;
    query.ai_flags &= ~(AI_ALL | AI_V4MAPPED);
    if ((ret = nx_resolve( node, service, &query, &answer ))) return ret;
    for (src = answer; src; src = src->ai_next)
        if (nx_ipv4_result( src )) ++count;
    if (!count || !(list = calloc( count, sizeof(*list) )))
    {
        if (answer) freeaddrinfo( answer );
        return count ? EAI_MEMORY : EAI_NONAME;
    }
    list->owner = answer;
    for (dst = list, src = answer; src; src = src->ai_next)
    {
        if (!nx_ipv4_result( src )) continue;
        dst->info = *src;
        if (dst != list || !(query.ai_flags & AI_CANONNAME)) dst->info.ai_canonname = NULL;
        if (mapped)
        {
            const struct sockaddr_in *v4 = (const struct sockaddr_in *)src->ai_addr;
            dst->mapped.sin6_family = dst->info.ai_family = AF_INET6;
            dst->mapped.sin6_port = v4->sin_port;
            dst->mapped.sin6_addr.s6_addr[10] = dst->mapped.sin6_addr.s6_addr[11] = 0xff;
            memcpy( &dst->mapped.sin6_addr.s6_addr[12], &v4->sin_addr, 4 );
            dst->info.ai_addr = (struct sockaddr *)&dst->mapped;
            dst->info.ai_addrlen = sizeof(dst->mapped);
        }
        dst->info.ai_next = --count ? &dst[1].info : NULL;
        ++dst;
    }
    *out = &list->info;
    return 0;
}

static void nx_freeaddrinfo( struct addrinfo *info )
{
    struct nx_answer *list = (struct nx_answer *)info;
    freeaddrinfo( list->owner );
    free( list );
}

/* The service has no record for the console itself. Build a POSIX hostent
 * over the native answers and retain them until Wine finishes its copy. */
static int nx_lookup_host( const char *name, struct hostent *host, struct addrinfo **owner )
{
    static char *aliases[] = { NULL };
    static struct in_addr local; /* Wine holds host_mutex */
    static char *addresses[] = { (char *)&local, NULL };
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_flags = AI_CANONNAME };
    struct addrinfo *src;
    size_t count = 0;
    int ret;

    host->h_addrtype = AF_INET;
    host->h_length = sizeof(local);
    host->h_aliases = aliases;
    *owner = NULL;
    if (!name || !*name || !strcasecmp( name, local_hostname ))
    {
        local.s_addr = gethostid();
        if (!local.s_addr || local.s_addr == INADDR_LOOPBACK) local.s_addr = htonl( INADDR_LOOPBACK );
        host->h_name = (char *)local_hostname;
        host->h_addr_list = addresses;
        return 0;
    }

    if ((ret = nx_getaddrinfo( name, NULL, &hints, owner ))) return addrinfo_err_from_unix( ret );
    for (src = *owner; src; src = src->ai_next) ++count;
    if (!(host->h_addr_list = calloc( count + 1, sizeof(char *) )))
    {
        nx_freeaddrinfo( *owner );
        return WSA_NOT_ENOUGH_MEMORY;
    }
    host->h_name = (*owner)->ai_canonname ? (*owner)->ai_canonname : (char *)name;
    for (count = 0, src = *owner; src; src = src->ai_next)
        host->h_addr_list[count++] = (char *)&((struct sockaddr_in *)src->ai_addr)->sin_addr;
    return 0;
}

/* Reverse lookup arguments can also point into guest mappings. */
static struct hostent *nx_gethostbyaddr( const void *addr, socklen_t len, int family )
{
    struct hostent *host;
    void *copy;
    if (!addr || family != AF_INET || len != sizeof(struct in_addr))
    {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }
    if (!(copy = malloc( len )))
    {
        h_errno = TRY_AGAIN;
        return NULL;
    }
    memcpy( copy, addr, len );
    host = gethostbyaddr( copy, len, family );
    free( copy );
    return host;
}

static int nx_getnameinfo( const struct sockaddr *addr, socklen_t len, char *host, socklen_t hostlen,
                           char *serv, socklen_t servlen, int flags )
{
    struct sockaddr *copy;
    char *h, *s;
    int ret, saved;

    if (!len) return EAI_FAMILY;
    hostlen = host ? min( hostlen, NI_MAXHOST ) : 0;
    servlen = serv ? min( servlen, NI_MAXSERV ) : 0;
    if (!(copy = calloc( 1, (size_t)len + hostlen + servlen ))) return EAI_MEMORY;
    memcpy( copy, addr, len );
#ifdef HAVE_STRUCT_SOCKADDR_SA_LEN
    copy->sa_len = len;
#endif
    h = (char *)copy + len;
    s = h + hostlen;
    ret = getnameinfo( copy, len, hostlen ? h : NULL, hostlen, servlen ? s : NULL, servlen, flags );
    saved = errno;
    if (!ret)
    {
        if (hostlen) memcpy( host, h, min( strnlen(h, hostlen) + 1, hostlen ) );
        if (servlen) memcpy( serv, s, min( strnlen(s, servlen) + 1, servlen ) );
    }
    free( copy );
    errno = saved;
    return ret;
}

#undef getaddrinfo
#undef freeaddrinfo
#define getaddrinfo nx_getaddrinfo
#define freeaddrinfo nx_freeaddrinfo
#undef gethostbyaddr
#define gethostbyaddr nx_gethostbyaddr
#define getnameinfo nx_getnameinfo
