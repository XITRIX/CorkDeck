#include <assert.h>
#include <stdlib.h>
static int fail_alloc;
static void *alloc_scratch(size_t n) { return fail_alloc ? NULL : malloc(n); }
#define malloc alloc_scratch
#include "../source/sd_movie.h"
#undef malloc
enum { CHUNK = 128*1024 };
static char data[CHUNK*3+91], dst[sizeof data+2];
struct stream { size_t pos, size; int fail; };
static ssize_t transfer(void *ctx, char *out, size_t n)
{
    struct stream *s = ctx;
    assert(n <= CHUNK && out != dst+1);
    if (s->fail && s->pos >= s->size) return -1;
    if (n > s->size-s->pos) n = s->size-s->pos;
    memcpy(out,data+s->pos,n);
    s->pos += n;
    return n;
}
int main(void)
{
    assert(sd_movie_path("/demo/intro.UsM") && sd_movie_path("movie.bk2"));
    assert(!sd_movie_path("a.usm.tmp") && !sd_movie_path("video"));
    for (size_t i=0;i<sizeof(data);i++) data[i]=(char)(i*13);
    for (size_t n=CHUNK/2;n<=sizeof data;n+=CHUNK/2-1)
    {
        struct stream s={0,n,0};
        memset(dst,0x55,sizeof(dst));
        assert(sd_native_read(&s,transfer,dst+1,sizeof(data))==(ssize_t)n);
        assert(!memcmp(data,dst+1,n) && dst[0]==0x55 && dst[n+1]==0x55);
    }
    struct stream s = {0,CHUNK,1};
    assert(sd_native_read(&s,transfer,dst+1,sizeof data)==CHUNK);
    assert(sd_native_read(&s,transfer,dst+1,CHUNK)==-1);
    s=(struct stream){0,sizeof data,0};
    assert(sd_native_read(&s,transfer,dst+1,sizeof data)==sizeof data);
    assert(!memcmp(data,dst+1,sizeof data));
    s=(struct stream){0,sizeof data,0};
    fail_alloc=1;
    assert(!sd_native_read(&s,transfer,dst+1,0));
    assert(sd_native_read(&s,transfer,dst+1,CHUNK)==-1 && errno==ENOMEM && !s.pos);
}
