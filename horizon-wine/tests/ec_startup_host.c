#include <assert.h>
#include "../source/ec_startup.h"
int main(void)
{
    assert(nx_ec_bad_target(0,0,0));
    assert(nx_ec_bad_target(0x1800d077d,1,1));
    assert(nx_ec_bad_target(0x1800d077c,1,0));
    assert(!nx_ec_bad_target(0x1800d077c,0,0));
    assert(!nx_ec_bad_target(0x1800d077c,1,1));
    struct nx_ec_window w={0};
    assert(!nx_ec_note(&w,0,123,0));
    w.seq=1;
    for (unsigned i=1;i<=4096;i++) {
        int entry=nx_ec_note(&w,1,0,0);
        int leave=nx_ec_note(&w,0,i*4,0);
        if (i<=8) assert(entry && leave);
    }
    assert(w.seq==4097 && w.lines==192);
    assert(!nx_ec_note(&w,0,123,1));
}
