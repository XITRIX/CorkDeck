#pragma once
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

/* Keep the filesystem transfer in native memory. A single guest buffer
 * can span several separately mapped images. Copy only completed bytes. */
static inline int sd_movie_path(const char *path)
{
    const char *ext = strrchr(path,'.');
    return ext && (!strcasecmp(ext,".usm") || !strcasecmp(ext,".mp4") ||
                   !strcasecmp(ext,".bk2") || !strcasecmp(ext,".bik") ||
                   !strcasecmp(ext,".wmv") || !strcasecmp(ext,".webm"));
}
typedef ssize_t (*sd_native_reader)(void *,char *,size_t);
static inline ssize_t sd_native_read(void *ctx, sd_native_reader reader, char *out, size_t len)
{
    size_t limit = 128 * 1024, done = 0;
    if (!len) return 0;
    char *scratch = malloc(len < limit ? len : limit);
    if (!scratch) { errno = ENOMEM; return -1; }
    while (done < len)
    {
        size_t n = len-done < limit ? len-done : limit;
        ssize_t got = reader(ctx,scratch,n);
        if (got <= 0)
        {
            free(scratch);
            return done ? (ssize_t)done : got;
        }
        memcpy(out+done,scratch,got);
        done += got;
        if ((size_t)got != n) break;
    }
    free(scratch);
    return done;
}
