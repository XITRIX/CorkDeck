#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef int s32;
typedef unsigned long long u64;
typedef enum {PcvClockRatesListType_Invalid,PcvClockRatesListType_Discrete,PcvClockRatesListType_Range} PcvClockRatesListType;
typedef unsigned Result, u32, ClkrstSession;
typedef enum {PcvModuleId_CpuBus,PcvModuleId_GPU,PcvModuleId_EMC} PcvModuleId;
#define R_FAILED(x) ((x)!=0)
#define launcher_log(...) ((void)0)
#define SDL_Delay(ms) ((void)0)
#define ui_progress_begin(...) ((void)0)
#define ui_progress_end(...) ((void)0)
#define ui_progress_update(ui,title,status,current,total) assert((current)<=(total))
#define ui_message(...) ((void)0)
struct ui {int running;};
static unsigned hz[3],writes,mode,reads;
static Result clkrstInitialize(void){return 0;}
static void clkrstExit(void){}
static void clkrstCloseSession(ClkrstSession *s){(void)s;}
static Result clkrstOpenSession(ClkrstSession *s,PcvModuleId id,int arg){assert(arg==3);*s=id;return 0;}
static Result clkrstGetPossibleClockRates(ClkrstSession *s,u32 *rates,s32 cap,PcvClockRatesListType *type,s32 *count){
    assert(*s==1 && cap==64);
    *type=PcvClockRatesListType_Range; *count=2; rates[0]=100000000;rates[1]=mode==7?714000000:1389750000;
    if (mode==8) { *type=PcvClockRatesListType_Discrete; rates[0]=663000000;rates[1]=612000000; }
    return 0;
}
static Result clkrstGetClockRate(ClkrstSession *s,u32 *out){
    if (!*s && hz[1]==612000000 && ++reads==3) {
        if (mode==1) hz[0]=1100800000;
        if (mode==2) return 1;
    }
    if (!*s && mode==6 && hz[1]==765000000) hz[0]=998400000;
    *out=hz[*s]; return 0;
}
static Result clkrstSetClockRate(ClkrstSession *s,u32 value){
    assert(*s<2);writes++;
    if (mode==3 && value==612000000) return 2;
    hz[*s]=value==1700000000?1689600000:value;
    if (mode==4 && value==612000000) hz[1]=663000000;
    return 0;
}
#include "../source/switch2_clock_probe.h"
int main(void){
    (void)launcher_clock_probe;
    for(mode=0;mode<9;mode++){
        struct clock_probe p={.clock={0,1,2},.fd=-1};
        struct ui ui={1};
        reads=writes=0;
        hz[0]=1100800000;hz[1]=mode==5?768000000:561000000;hz[2]=2133000000;
        probe_run(&p,&ui);
        assert(!memcmp(hz,p.original,sizeof(hz)));
        unsigned expected[]={20,4,4,3,4,0,7,6,5};
        assert(writes==expected[mode]);
        if (mode==6 || mode==7) assert(p.stable==714000000);
        if (mode==0) assert(p.stable==1389750000);
        if (mode==8) assert(p.stable==663000000);
        assert(reads==(mode==0||mode>=6||mode==1||mode==2?3:0));
    }
    puts("Clock probe and rollback passed");
}
