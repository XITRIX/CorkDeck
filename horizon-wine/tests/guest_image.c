#include <assert.h>
#include <stdio.h>
#include "../fex/guest_image.h"

/* Evaluate the mask used by NXImageAddress independently of the range helper. */
static uint64_t emitter_result(struct nx_guest_image a, uint64_t p)
{
    uint64_t d = p - a.guest;
    uint64_t mask = 0 - (((d - a.size) & ~d) >> 63);
    return p + (mask & (a.host - a.guest));
}
int main(void)
{
    struct nx_guest_image a = {0x400000, 0xdfa0000, 0xb26000}, off = {0};
    assert(nx_image_valid(a));
    assert(!nx_image_valid(off));
    assert(!nx_image_valid((struct nx_guest_image){0x400000,0x401000,0x2000}));
    assert(!nx_image_valid((struct nx_guest_image){0x400000,0xfffff000,0x2000}));
    assert(!nx_image_valid((struct nx_guest_image){0,0x8000000,4096}));
    assert(!nx_image_valid((struct nx_guest_image){0x400001,0x8000000,4096}));
    for (uint64_t p=0; p<0x100000000ull; p+=4096) {
        for (int i=0; i<2; ++i) {
            uint64_t x = p+i*4095;
            uint64_t expect = x>=a.guest && x<a.guest+a.size ? a.host+x-a.guest : x;
            assert(nx_image_host(a,x)==expect && emitter_result(a,x)==expect);
            assert(nx_image_host(off,x)==x && nx_image_guest(off,x)==x);
            if (x>=a.guest && x<a.guest+a.size) assert(nx_image_guest(a,expect)==x);
        }
    }
    assert(nx_image_host(a,0x100400000ull)==0x100400000ull);
    puts("guest image range and direct fallback passed");
}
