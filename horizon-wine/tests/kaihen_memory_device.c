/* Device check for the documented kaiHEN image mapping API. */
#include <switch.h>
#include <kaihen.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE_SIZE_BYTES = 0x1000, IMAGE_SIZE = 3 * PAGE_SIZE_BYTES };

static FILE *log_file;

static void report(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    if (log_file)
    {
        va_start(args, format);
        vfprintf(log_file, format, args);
        va_end(args);
        fflush(log_file);
        fsdevCommitDevice("sdmc");
    }
}

static bool query_page(void *address, MemoryInfo *info)
{
    u32 page_info;
    Result rc = svcQueryMemory(info, &page_info, (u64)address);

    report("query %p rc=%#x", address, rc);
    if (R_SUCCEEDED(rc))
        report(" range=%#llx+%#llx type=%#x perm=%#x", (unsigned long long)info->addr,
               (unsigned long long)info->size, info->type, info->perm);
    report("\n");
    return R_SUCCEEDED(rc);
}

static bool test_image(void *destination, size_t size, bool check_mixed_permissions)
{
    KaihenJitImageRange ranges[] = {{0, PAGE_SIZE_BYTES, Perm_Rw, 0},
                                  {2 * PAGE_SIZE_BYTES, PAGE_SIZE_BYTES, Perm_Rx, 0}};
    volatile unsigned char *view = destination;
    unsigned char *source;
    MemoryInfo info;
    Result rc;
    bool passed = false;

    if (!destination || !query_page(destination, &info) || info.type != MemType_Unmapped ||
        (u64)destination - info.addr > info.size || size > info.size - ((u64)destination - info.addr))
    {
        report("image %p skipped because the range is unavailable\n", destination);
        return false;
    }
    source = aligned_alloc(PAGE_SIZE_BYTES, size);
    if (!source)
    {
        report("source allocation failed\n");
        return false;
    }
    memset(source, 0x2a, size);
    armDCacheFlush(source, size);
    rc = kaihenMapJitImage(destination, source, size, ranges, check_mixed_permissions ? 2 : 1);
    report("map %p rc=%#x\n", destination, rc);
    if (R_FAILED(rc))
    {
        free(source);
        return false;
    }

    if (query_page(destination, &info) && info.perm == Perm_Rw)
    {
        passed = view[0] == 0x2a;
        view[0] = 0x57;
        if (envIsSyscallHinted(0x02))
        {
            rc = svcSetMemoryPermission(destination, PAGE_SIZE_BYTES, Perm_R);
            report("set image page R rc=%#x\n", rc);
            if (R_SUCCEEDED(rc))
            {
                query_page(destination, &info);
                rc = svcSetMemoryPermission(destination, PAGE_SIZE_BYTES, Perm_Rw);
                report("set image page RW rc=%#x\n", rc);
                if (R_SUCCEEDED(rc)) query_page(destination, &info);
            }
        }
        else report("SetMemoryPermission unavailable\n");
    }
    if (check_mixed_permissions)
    {
        bool ro = query_page((void *)(view + PAGE_SIZE_BYTES), &info) && info.perm == Perm_R;
        bool rx = query_page((void *)(view + 2 * PAGE_SIZE_BYTES), &info) && info.perm == Perm_Rx;
        passed = passed && ro && rx;
    }

    rc = kaihenUnmapJitImage(destination, source, size);
    report("unmap %p rc=%#x\n", destination, rc);
    if (R_FAILED(rc)) return false;
    passed = passed && source[0] == 0x57;

    ranges[0].permission = Perm_R;
    armDCacheFlush(source, size);
    rc = kaihenMapJitImage(destination, source, size, ranges, 1);
    report("remap %p R rc=%#x\n", destination, rc);
    if (R_SUCCEEDED(rc))
    {
        bool readable = query_page(destination, &info) && info.perm == Perm_R && view[0] == 0x57;
        passed = passed && readable;
        rc = kaihenUnmapJitImage(destination, source, size);
        report("final unmap %p rc=%#x\n", destination, rc);
        if (R_FAILED(rc)) return false;
    }
    else passed = false;
    free(source);
    report("image %p %s\n", destination, passed ? "PASS" : "FAIL");
    return passed;
}

int main(void)
{
    PadState pad;
    Service ro;
    u64 address_space_start, address_space_size;
    const u64 shared_data = 0x7ffe0000;
    void *destination;
    bool sdk_image = false, fixed_image = false;
    Result rc;

    consoleInit(NULL);
    log_file = fopen("sdmc:/switch/corkdeck-kaihen-memory-test.log", "w");
    report("CorkDeck kaiHEN memory test\n\n");
    rc = kaihenGetRoSession(&ro);
    report("RO session rc=%#x\n", rc);
    if (R_SUCCEEDED(rc))
    {
        virtmemLock();
        destination = virtmemFindCodeMemory(IMAGE_SIZE, PAGE_SIZE_BYTES);
        virtmemUnlock();
        sdk_image = test_image(destination, IMAGE_SIZE, true);

        if (R_SUCCEEDED(svcGetInfo(&address_space_start, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0)) &&
            R_SUCCEEDED(svcGetInfo(&address_space_size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0)))
        {
            report("ASLR range %#llx+%#llx\n", (unsigned long long)address_space_start,
                   (unsigned long long)address_space_size);
            if (shared_data >= address_space_start && address_space_size >= PAGE_SIZE_BYTES &&
                shared_data - address_space_start <= address_space_size - PAGE_SIZE_BYTES)
                fixed_image = test_image((void *)shared_data, PAGE_SIZE_BYTES, false);
        }
    }
    report("\nSDK-selected mapping: %s\nWine shared data at %#llx: %s\n",
           sdk_image ? "PASS" : "FAIL", (unsigned long long)shared_data, fixed_image ? "PASS" : "FAIL");
    report("\nPress + to return to HBMenu.\n");
    if (log_file) fclose(log_file);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop())
    {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return !sdk_image || !fixed_image;
}
