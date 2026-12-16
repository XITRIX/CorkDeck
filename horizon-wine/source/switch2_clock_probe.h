/* One-shot launcher diagnostic. No GPU request in the game runtime. */
#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

struct clock_probe {
    ClkrstSession clock[3];
    u32 original[3], hz[3], target, stable;
    int fd;
    struct sockaddr_in dest;
    FILE *log;
};

static void probe_log(struct clock_probe *p, const char *phase, Result rc)
{
    char line[200];
    snprintf(line,sizeof(line),"[CLOCK-SWEEP] %s rc=%08x cpu=%u gpu=%u emc=%u target=%u stable=%u",
             phase,rc,p->hz[0],p->hz[1],p->hz[2],p->target,p->stable);
    launcher_log("%s",line);
    if (p->log) { fprintf(p->log,"%s\n",line); fflush(p->log); }
    if (p->fd>=0) sendto(p->fd,line,strlen(line),MSG_DONTWAIT,
                         (struct sockaddr *)&p->dest,sizeof(p->dest));
}

static int probe_read(struct clock_probe *p, const char *phase)
{
    Result rc=0;
    for (int i=0;i<3;i++) {
        p->hz[i]=0;
        Result r=clkrstGetClockRate(&p->clock[i],&p->hz[i]);
        if (R_FAILED(r)) rc=r;
    }
    probe_log(p,phase,rc);
    return !R_FAILED(rc) && p->hz[0] && p->hz[1] && p->hz[2];
}

static void probe_run(struct clock_probe *p, struct ui *ui)
{
    const u32 increment=51000000;
    u32 limit=1020000000, rates[64]={0};
    PcvClockRatesListType type=PcvClockRatesListType_Invalid;
    s32 total=0;
    u32 baseline=0;
    int cpu=0, gpu=0, passed=0;
    Result rc;
    char status[140];
    if (!probe_read(p,"original")) return;
    memcpy(p->original,p->hz,sizeof(p->hz));
    if (p->original[1]!=561000000) {
        probe_log(p,"skip-unexpected-gpu",0);
        return;
    }
    rc=clkrstGetPossibleClockRates(&p->clock[1],rates,64,&type,&total);
    if (R_FAILED(rc)) type=PcvClockRatesListType_Invalid;
    if (!R_FAILED(rc) && total>0 && total<=64) {
        u32 max=0;
        for (int j=0;j<total;j++) if (rates[j]>max) max=rates[j];
        /* Only extend the sweep when the service advertises the range. */
        if (max>=p->original[1]) limit=max<1389750000 ? max : 1389750000;
    }
    snprintf(status,sizeof(status),"limits type=%d count=%d first=%u second=%u cap=%u",
             (int)type,(int)total,rates[0],rates[1],limit);
    probe_log(p,status,rc);
    if (limit<=p->original[1]) return;
    if (p->original[0]<1689600000) {
        rc=clkrstSetClockRate(&p->clock[0],1700000000);
        if (R_FAILED(rc)) { probe_log(p,"cpu-request-failed",rc); return; }
        cpu=1;
    }
    SDL_Delay(200);
    if (!probe_read(p,"cpu-only") || p->hz[0]<1689600000 ||
        p->hz[1]!=p->original[1] || !ui->running) goto restore;
    baseline=p->hz[0];
    p->stable=p->original[1];
    p->target=p->stable;
    while (p->target<limit) {
        u32 previous=p->target;
        u32 next=p->target+increment;
        if (next>limit) next=limit;
        if (type==PcvClockRatesListType_Discrete && total>0 && total<=64) {
            next=0;
            for (int j=0;j<total;j++)
                if (rates[j]>p->target && rates[j]<=limit && (!next || rates[j]<next))
                    next=rates[j];
            if (!next || next-p->stable>increment) break;
        }
        p->target=next;
        rc=clkrstSetClockRate(&p->clock[1],p->target);
        if (R_FAILED(rc)) { probe_log(p,"gpu-request-failed",rc); goto restore; }
        gpu=1;
        /* Ramp through the already measured lower range. */
        int samples=next<1020000000 ? 3 : 21;
        for (int i=0;i<samples;i++) {
            if (!probe_read(p,"sample")) goto restore;
            if (p->hz[0]<baseline) { probe_log(p,"cpu-drop",0); goto restore; }
            if (p->hz[2]<p->original[2]) { probe_log(p,"emc-drop",0); goto restore; }
            if (p->hz[1]>p->target || p->hz[1]<=p->stable) {
                probe_log(p,"gpu-limit",0);
                goto restore;
            }
            snprintf(status,sizeof(status),"CPU %u MHz    GPU %u MHz    Memory %u MHz",
                     p->hz[0]/1000000,p->hz[1]/1000000,p->hz[2]/1000000);
            ui_progress_update(ui,"Testing GPU clock steps",status,
                (u64)(previous-p->original[1])*21 + (u64)(next-previous)*(i+1)*21/samples,
                (u64)(limit-p->original[1])*21);
            if (!ui->running) goto restore;
            if (i+1<samples) SDL_Delay(250);
        }
        p->stable=p->hz[1];
        probe_log(p,"step-complete",0);
    }
    passed=1;
restore:
    if (gpu || (cpu && p->hz[1] && p->hz[1]!=p->original[1])) {
        rc=clkrstSetClockRate(&p->clock[1],p->original[1]);
        if (R_FAILED(rc)) probe_log(p,"gpu-restore-failed",rc);
    }
    if (cpu || (gpu && p->hz[0] && p->hz[0]<p->original[0])) {
        rc=clkrstSetClockRate(&p->clock[0],p->original[0]);
        if (R_FAILED(rc)) probe_log(p,"cpu-restore-failed",rc);
    }
    SDL_Delay(200);
    if (!probe_read(p,"restored") || memcmp(p->hz,p->original,sizeof(p->hz))) {
        probe_log(p,"restore-unconfirmed",0);
        if (ui->running) ui_message(ui,"Clock test","Could not confirm original clocks. Close CorkDeck before playing.");
        return;
    }
    probe_log(p,passed?"passed":"stopped",0);
}

static void launcher_clock_probe(struct ui *ui, const char *dir)
{
    struct clock_probe p={.fd=-1};
    char path[512],address[32];
    const PcvModuleId ids[]={PcvModuleId_CpuBus,PcvModuleId_GPU,PcvModuleId_EMC};
    int opened=0;
    snprintf(path,sizeof(path),"%s/clock-sweep-once",dir);
    if (!ui->running || unlink(path)) return;
    snprintf(path,sizeof(path),"%s/logs/clock-sweep.log",dir);
    p.log=fopen(path,"w");
    snprintf(path,sizeof(path),"%s/hen-health.txt",dir);
    FILE *config=fopen(path,"r");
    if (config) {
        if (fscanf(config,"%31s",address)==1 && inet_pton(AF_INET,address,&p.dest.sin_addr)==1) {
            p.dest.sin_family=AF_INET;
            p.dest.sin_port=htons(32145);
            p.fd=socket(AF_INET,SOCK_DGRAM,0);
        }
        fclose(config);
    }
    ui_progress_begin(ui);
    ui_progress_update(ui,"Clock test","Checking original rates",0,20);
    Result rc=clkrstInitialize();
    if (!R_FAILED(rc)) {
        for (;opened<3;opened++) {
            rc=clkrstOpenSession(&p.clock[opened],ids[opened],3);
            if (R_FAILED(rc)) break;
        }
        if (opened==3) probe_run(&p,ui);
        while (opened) clkrstCloseSession(&p.clock[--opened]);
        clkrstExit();
    }
    if (R_FAILED(rc)) probe_log(&p,"service-unavailable",rc);
    ui_progress_end(ui);
    if (p.fd>=0) close(p.fd);
    if (p.log) fclose(p.log);
}
