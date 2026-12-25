#include <switch.h>

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <time.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "wine/server.h"
#include "unix_private.h"
#include "horizon_private.h"
#include "horizon_runtime_paths.h"
#define WINE_NX_PREFIX_DIRECTORIES
#include "horizon_prefix.h"
#undef WINE_NX_PREFIX_DIRECTORIES
#include "launcher.h"
#include "app_update.h"
#include "launcher_shipping.h"
#include "launcher_ue_libraries.h"
#include "ue_compute.h"
#include "diagnostics/lan_log.h"
#ifdef __SWITCH2__
#include "diagnostics/hen_health.h"
#include "diagnostics/native_report.h"
#include "diagnostics/crash_recorder.h"
#include "kaihen_jit.h"
#endif
#include "net_ca.h"
#include "diagnostics/log_tail.h"
#include "diagnostics/fault_watch.h"
#include "low_window.h"
#include "forwarder.h"
#include "forwarder_launch.h"
#include "launcher_catalog.h"
#include "launcher_list.h"
#include "launcher_settings.h"
#include "steam/steam_local.h"
#include "steam/steam_storage.h"
#include "game_language.h"
#include "steam/steam_session.h"
#include "steam/steam_provider.h"
#include "steam/steam_wire.h"
#include "steam/steam_legacy_registry.h"
#include "steam/steam_install_script.h"
#include "fex_options.h"
#include "config_json.h"
#include "app/app_settings.h"
#include "app/app_records.h"
#include "app/app_version.h"
#include "pointer_cursor.h"
#include "compositor.h"
#include "shader_ram_cache.h"
#include "osk.h"
#include "std_stream_lines.h"
#include "thread_profile.h"
#ifdef __SWITCH2__
#include "diagnostics/hot_profile.h"
#endif
#include "performance.h"
#ifdef __SWITCH2__
#include "box64_recycle.h"
#endif
#include "dxvk_releases.h"
#include "horizon_dlls.h"
#include "horizon_dll_features.h"
#ifdef WINE_NX_SWAP_POC
#include "swap_file.h"
#include "horizon_swap.h"
static struct swap_file game_swap;
static int game_swap_open;
#endif
#ifdef WINE_NX_FEX
#include "fex_jit.h"
#ifdef __SWITCH2__
#include "fex_staged.h"
extern int wine_nx_borrowed_stack( uintptr_t, size_t, unsigned *, uintptr_t *, size_t * );
extern int wine_nx_join_finished_pthreads(void);
#endif
int wine_nx_fex_active;
extern int wine_nx_fex_exception_attach(void);
extern void wine_nx_fex_exception_detach(void);
#endif
#ifdef WINE_NX_VULKAN
#include "graphics_config.h"
#endif
#ifdef WINE_NX_LSFG
#include "lsfg_config.h"
#endif

/* The sampler finds an x86 context through these without Wine's headers. */
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_CPURESERVED] ) == NX_PROF_TEB_CPU_AREA );
C_ASSERT( sizeof(WOW64_CPURESERVED) == NX_PROF_CPU_CONTEXT && TYPE_ALIGNMENT( I386_CONTEXT ) <= NX_PROF_CPU_CONTEXT );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Ebp ) == NX_PROF_I386_EBP );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Esp ) == NX_PROF_I386_ESP );

#ifndef __SWITCH2__
u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 256 * 1024 * 1024;
#endif
unsigned char __attribute__((aligned(16))) __nx_exception_stack[0x10000];
uint64_t __nx_exception_stack_size = sizeof(__nx_exception_stack);
/* Run __libnx_exception_handler even when hbloader/Atmosphere has attached
 * as the debugger (which is always the case for NRO launches). Without this,
 * libnx's exception.s short-circuits to abort before calling our handler. */
u32 __nx_exception_ignoredebug = 1;

#define WINE_ROOT "sdmc:/switch/wine"
#define WINE_DRIVE_C WINE_ROOT "/drive_c"
#define WINE_SYSTEM_DIR WINE_NX_RUNTIME_SYSTEM32
/* The profile shell32 resolves: it ignores %USERPROFILE% and builds every
 * CSIDL_Type_User folder as ProfilesDirectory + GetUserNameW(), which this
 * Wine answers "steamuser" (dlls/advapi32/advapi.c). A profile under any
 * other name leaves SHGetFolderPath failing the folder-exists check, and a
 * game that does not test the result builds its path from an empty string. */
#define WINE_USER_DIR WINE_DRIVE_C "/users/steamuser"
#define RUNTIME_DIR WINE_ROOT
/* Every log the runtime writes, and the program's standard handles. */
#define RUNTIME_LOGS RUNTIME_DIR "/logs"
/* Everything a person sets, in one place. */
#define CONFIG_DIR  RUNTIME_DIR "/config"
#define CONFIG_FILE CONFIG_DIR "/settings.json"
#define DEFAULT_TARGET WINE_DRIVE_C "/curl/curl.exe"
#ifdef WINE_NX_SWAP_POC
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2743"
#elif defined(WINE_NX_FEX)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2743"
#elif defined(WINE_NX_AMD64)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-box64-3"
#elif defined(WINE_NX_BOX64_DYNAREC)
#define WINE_NX_RUNTIME_BUILD "nx-wow64-dynarec-258"
#else
#define WINE_NX_RUNTIME_BUILD "nx-wow64-console-11"
#endif
#define MAX_RUNTIME_MODULES 64
#define MAX_IMPORT_DEPTH 16

extern void wine_nx_runtime_platform_init(void);
extern void wine_nx_runtime_network_init(void);
extern void wine_nx_runtime_network_fast( int fast );
extern void wine_nx_runtime_environment_init(void);
extern NTSTATUS wine_nx_loader_bootstrap( const UNICODE_STRING *main_nt_name );
extern NTSTATUS wine_nx_loader_fixup_main_imports(void);
extern NTSTATUS wine_nx_loader_attach_main(void);
extern const char *wine_nx_loader_last_import_dll(void);
extern NTSTATUS wine_nx_loader_last_import_status(void);
extern const char *wine_nx_loader_last_open_path(void);
extern NTSTATUS wine_nx_loader_last_open_status(void);
extern const char *wine_nx_loader_last_export_diag(void);
extern int wine_nx_sd_cache_install(void);
extern void wine_nx_sd_cache_flush(void);
#ifdef WINE_NX_USB_STORAGE
extern int wine_nx_usb_list( struct wine_nx_launcher_usb_volume *volumes, int max );
#endif

static FILE *log_file;
/* A second copy, kept from the moment a program starts. The next run of the
 * launcher opens autorun_runtime.log afresh and what the program did is gone
 * with it, so a program's own log is a file of its own, which only the next
 * run of that same program writes over. */
static FILE *game_log_file;

struct runtime_module
{
    char path[512];
    char dir[512];
    char name[128];
    void *base;
    SIZE_T size;
    IMAGE_NT_HEADERS64 *nt;
    int is_main;
    int resolving_imports;
    int imports_scanned;
};

struct import_stats
{
    unsigned int dlls;
    unsigned int loaded_dlls;
    unsigned int missing_dlls;
    unsigned int imports;
    unsigned int bound;
    unsigned int unresolved;
    unsigned int forwarded;
};

static struct runtime_module modules[MAX_RUNTIME_MODULES];
static unsigned int module_count;

static pthread_t log_main_thread;
static int log_main_thread_set;

/* The text console and the Wine framebuffer both own the default nwindow, so
 * once a GUI app brings up the display driver we hand the screen over to the
 * framebuffer and stop driving the console (logs still go to the file). */
static int wine_nx_console_active = 1;
/* The console is left standing but is not written to. The start-up has a few
 * dozen lines to say and they all went to the screen, so every run began with a
 * terminal filling up -- in front of the launcher, or in front of the game when
 * no launcher was shown. They go to the log alone now. The console speaks for
 * the one line that says which game is starting, and again if the game cannot
 * be started, since then the screen is all there is to say so on. */
static int wine_nx_console_quiet = 1;
static Framebuffer wine_nx_fb;
static int wine_nx_fb_ready;
static pthread_mutex_t wine_nx_fb_mutex = PTHREAD_MUTEX_INITIALIZER;
static void *wine_nx_fb_pending_bits;
static int wine_nx_fb_pending_stride;
static int wine_nx_fb_pending_dirty;
static int wine_nx_fb_lock_depth;
static u64 wine_nx_fb_last_present;
static unsigned int wine_nx_fb_frames; /* frames queued to the display, for [PROGRESS] */

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static char log_file_buffer[64 * 1024];
static int log_flusher_running;

/* Lines that must reach the SD card even if the process dies right after. */
#ifdef __SWITCH2__
static int trace_loader;

#include "ec_startup.h"
#include "box64_links.h"
static __thread struct nx_ec_window ec_window;
#endif
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
static unsigned int fex_boot_trace, guest_image_trace;
static int fex_boot_line(const char *s)
{
    return !strncmp(s, "[FEX-BOOT]", 10) ||
           !strncmp(s, "[GUEST-IMAGE]", 13) ||
           (__atomic_load_n(&guest_image_trace, __ATOMIC_RELAXED) && (!strncmp(s, "[PEMAP]", 7) || !strncmp(s, "[LDRCALL]", 9))) ||
           (__atomic_load_n(&fex_boot_trace, __ATOMIC_RELAXED) &&
            (!strncmp(s, "[PEMAP]", 7) || !strncmp(s, "[LDRCALL]", 9) ||
             !strncmp(s, "[AMD64]", 7) || !strncmp(s, "[STARTUP]", 9)));
}
#endif
static int log_line_is_urgent( const char *line )
{
#ifdef __SWITCH2__
    if (!strncmp( line, "[CHAIN]", 7 ) || !strncmp( line, "[QUIT]", 6 )) return 1;
    if (strstr( line, "Unknown thread state" ) || strstr( line, "* Assertion at " )) return 1;
#ifdef WINE_NX_FEX
    if (fex_boot_line(line)) return 1;
    if (__atomic_load_n(&guest_image_trace, __ATOMIC_RELAXED) && !strncmp(line, "[NXRICH] ", 9)) return 1;
    if (__atomic_load_n(&guest_image_trace, __ATOMIC_RELAXED) &&
        (!strncmp(line, "[NXDELAY]", 9) || !strncmp(line, "[NXLDR] return ", 15) || !strncmp(line, "[NXLDR] enter ", 14)))
    {
        static unsigned int loader_edges;
        return __atomic_fetch_add(&loader_edges, 1, __ATOMIC_RELAXED) < 512;
    }
#endif
    if (strstr(line,"[STEAM LOCAL]") || !strncmp(line,"[PIPE]",6) || !strncmp(line, "[CODEC]", 7) || !strncmp(line,"[EC-START]",10)) return 1;
    if (trace_loader && (!strncmp(line,"[NXLDR]",7) || strstr(line,"No implementation for ") || !strncmp(line,"[PEMAP]",7) || !strncmp(line,"[LDRCALL]",9))) return 1;
#endif
    return !strncmp( line, "[EXC]", 5 ) || !strncmp( line, "[EXIT]", 6 ) ||
           !strncmp( line, "[FAIL]", 6 ) || !strncmp( line, "[PE32 TEST]", 11 ) ||
           !strncmp( line, "[VKSTEP]", 8 ) || !strncmp( line, "[VKPSO]", 7 ) ||
           !strncmp( line, "[NXVK BOOT]", 11 ) || !strncmp( line, "[QUIT]", 6 ) ||
           !strncmp( line, "[LIFECYCLE] final", 17 ) || !strncmp( line, "[LIFECYCLE] verdict", 19 );
}

/* Diagnostics switched off as a whole (app_settings.h): the log keeps only
 * what reports a failure, and which build wrote it. */
static int runtime_log_failures_only;

static int log_line_is_kept( const char *line )
{
    return !runtime_log_failures_only || log_line_is_urgent( line ) ||
           !strncmp( line, "[BUILD]", 7 ) || !strncmp( line, "[BLOCK]", 7 ) || !strncmp( line, "[VAFAIL]", 8 );
}

static void runtime_tick_std_streams(void);
static void runtime_report_interpreter(void);

/* Set at startup unless gl-noclean.txt or gl-clean.txt chose: the cache clean
 * of pinned GPU buffers before each submission goes off and on. */
static int clean_alternates;
extern int wine_nx_nouveau_skip_clean __attribute__((weak));

/* A test of the clean libdrm_nouveau does before every GPU submission, ~12% of
 * Direct3D's drawing thread in NFSU2: from a minute in, 30 seconds off, 30
 * seconds on. [PROGRESS] cleans= stops growing while it is off, so one race
 * shows its cost, and whether anything flickers shows whether the GPU needs it. */
static void runtime_alternate_clean(void)
{
    static u64 start;
    static int last = -1;
    u64 now = armGetSystemTick(), seconds;
    int skip;

    if (!clean_alternates) return;
    if (!start) start = now;
    seconds = armTicksToNs( now - start ) / 1000000000ull;
    skip = seconds >= 60 && (seconds / 30) % 2 == 0;
    if (skip == last) return;
    last = skip;
    wine_nx_nouveau_skip_clean = skip;
    if (log_file)
    {
        pthread_mutex_lock( &log_mutex );
        fprintf( log_file, "[CLEAN] %s at %llus\n", skip ? "off" : "on", (unsigned long long)seconds );
        pthread_mutex_unlock( &log_mutex );
    }
}

/* Watches for the program stopping without stopping. It runs on a thread of its
 * own, and touches nothing but the kernel: the flusher below shares its lot with
 * whatever the program is stuck in -- the card, a lock of Wine's -- and a watch
 * kept there would be stuck in the same place and say nothing, which is what a
 * hang looked like until now. */
static void log_line( const char *fmt, ... ) __attribute__((format(printf,1,2)));
void wine_nx_vk_screen_idle( int now );

#ifdef WINE_NX_SWAP_POC
static void runtime_report_swap_io(void)
{
    const struct swap_file *file = &game_swap;
    if (!__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE )) return;
    log_line( "[SWAP-IO] used_mb=%llu scan_k=%llu scan_ms=%llu no_run=%llu "
              "writes=%llu write_mb=%llu write_ms=%llu max_write_ms=%llu "
              "reads=%llu read_mb=%llu read_ms=%llu max_read_ms=%llu errors=%llu/%llu fs=0x%x",
              (unsigned long long)(__atomic_load_n( &file->used_units, __ATOMIC_RELAXED ) * SWAP_FILE_UNIT) >> 20,
              (unsigned long long)__atomic_load_n( &file->scan_units, __ATOMIC_RELAXED ) >> 10,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->scan_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->no_run, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->writes, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->write_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->reads, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->write_errors, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_errors, __ATOMIC_RELAXED ),
              (unsigned int)__atomic_load_n( &file->store.fs_error, __ATOMIC_RELAXED ) );
}
#endif

static volatile int stall_watch_quit;
static int stall_watch_running;
static Thread stall_watch_thread;

/* Flushing each line to the SD card serialized every thread behind the file
 * lock. Buffer instead and flush often enough that a hang loses under 200 ms.
 * The same thread emits idle partial output lines and reports interpreter speed. */
static int log_flusher_quit;
#ifdef __SWITCH2__
static Thread log_flusher_thread;
#define FLUSH_STAGE(n) hen_health_flusher(n)
#else
static pthread_t log_flusher_thread;
#define FLUSH_STAGE(n) ((void)0)
#endif
static int runtime_profile;
static int remote_snapshot_enabled, game_diagnostics_active;
static struct wine_nx_log_tail remote_log_tail;
static u64 remote_snapshot_run;
static int runtime_fault_kind;
static int runtime_steam_load_failed, runtime_steam_dialog, runtime_steam_service_missing;
static int runtime_mono_missing;
static u64 runtime_fault_tick;
enum startup_stage { STARTUP_PREPARE = 1, STARTUP_TRANSLATOR, STARTUP_DLLS,
                     STARTUP_GUEST, STARTUP_GRAPHICS, STARTUP_PRESENTED };
static int startup_stage;
static u64 startup_started, startup_changed;
static char startup_name[128];
static void startup_set( enum startup_stage stage );
static void startup_poll( void );
static int startup_snapshot( FILE *file );
static int runtime_live_read( char *out, size_t capacity );

/* Two closed files let another process read at least one complete snapshot.
 * No extra thread; at most 16 KiB per two seconds, only when the tail changed.
 * SD writes happen outside log_mutex, so this cannot serialize game logging. */
static void remote_snapshot_write( void )
{
    static u64 saved_sequence;
    static unsigned int slot;
    char bytes[WINE_NX_LOG_TAIL_CAPACITY], path[256];
    size_t size;
    u64 sequence;
    FILE *file;

    if (!remote_snapshot_enabled || pthread_mutex_trylock( &log_mutex )) return;
    sequence = remote_log_tail.sequence;
    size = wine_nx_log_tail_copy( &remote_log_tail, bytes, sizeof(bytes) );
    pthread_mutex_unlock( &log_mutex );
    if (!size || sequence == saved_sequence) return;
    snprintf( path, sizeof(path), RUNTIME_LOGS "/remote-snapshot-%c.log", slot ? 'b' : 'a' );
    if (!(file = fopen( path, "wb" ))) return;
    int ok = fwrite( bytes, 1, size, file ) == size;
    if (ok) ok = startup_snapshot( file );
    if (ok) ok = fprintf( file, "[REMOTE-SNAPSHOT] run=%016llx sequence=%llu tick=%llu build=%s\n",
                         (unsigned long long)remote_snapshot_run, (unsigned long long)sequence,
                         (unsigned long long)armGetSystemTick(), WINE_NX_RUNTIME_BUILD ) > 0;
    if (fclose( file )) ok = 0;
    if (ok) { saved_sequence = sequence; slot ^= 1; }
}

static unsigned int startup_successful_presents( void );
#ifdef __SWITCH2__
#include "switch2_cpu_clock.h"
#endif
#if defined(__SWITCH2__) && defined(WINE_NX_VULKAN)
#include "dxvk_ec.h"
static int ec_boot_pending;
static void check_ec_boot(void)
{
    extern unsigned int wine_nx_vk_successful_presents;
    int mode=__atomic_load_n(&ec_boot_pending,__ATOMIC_ACQUIRE);
    if (mode && nx_ec_confirm(__atomic_load_n(&wine_nx_vk_successful_presents,__ATOMIC_RELAXED),mode)) {
        __atomic_store_n(&ec_boot_pending,0,__ATOMIC_RELEASE);
        log_line("[DXVK-EC] startup confirmed after 30 Vulkan presents");
    }
}
#endif


static void *log_flusher( void *arg )
{
    unsigned int ticks = 0;

    (void)arg;
    while (!__atomic_load_n( &log_flusher_quit, __ATOMIC_RELAXED ))
    {
        FLUSH_STAGE( 1 );
        svcSleepThread( 200000000LL );
        if (__atomic_load_n( &log_flusher_quit, __ATOMIC_ACQUIRE )) break;
        FLUSH_STAGE( 2 );
#ifdef __SWITCH2__
        nx_gpu_guard();
#endif
        runtime_tick_std_streams();
        FLUSH_STAGE( 3 );
        if (++ticks % 25 == 0)
        {
#ifdef WINE_NX_SWAP_POC
            if (__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE ))
            {
                horizon_swap_report();
                runtime_report_swap_io();
            }
            if (runtime_profile) horizon_swap_native_profile();
#endif
            runtime_report_interpreter();
#ifdef __SWITCH2__
            if (ticks % 50 == 0) { nx_cpu_report(); nx_graphics_report(0); }
            extern unsigned int wine_nx_select_direct, wine_nx_select_pipe;
            log_line( "[SYNC] cumulative waits direct=%u pipe=%u",
                      __atomic_load_n( &wine_nx_select_direct, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_select_pipe, __ATOMIC_RELAXED ) );
#ifdef WINE_NX_BOX64_DYNAREC
            extern unsigned wine_nx_link_active, wine_nx_link_reuses, wine_nx_link_fallbacks;
            extern void wine_nx_box64_recycle_stats(unsigned *, unsigned *);
            unsigned reused_code, deferred;
            wine_nx_box64_recycle_stats(&reused_code, &deferred);
            extern void nx_cache_stats(unsigned *,unsigned *,unsigned *);
            unsigned cache_hits,cache_added,cache_rejected;
            extern void nx_mem_report(void (*)(const char *));
            nx_mem_report(wine_nx_runtime_trace);
#ifdef WINE_NX_VULKAN
            extern void nx_vk_report(void (*)(const char *));
            check_ec_boot();
            nx_vk_report(wine_nx_runtime_trace);
#endif
            nx_cache_stats(&cache_hits,&cache_added,&cache_rejected);
            extern unsigned nx_cache_dll_stats(unsigned *,unsigned *,unsigned *,unsigned *);
            unsigned dll_loaded,dll_hits,dll_added,dll_rebased;
            unsigned dll_maps=nx_cache_dll_stats(&dll_loaded,&dll_hits,&dll_added,&dll_rebased);
            log_line("[BOX64-DLL] loaded=%u hits=%u added=%u maps=%u rebased=%u",dll_loaded,dll_hits,dll_added,dll_maps,dll_rebased);
            log_line("[BOX64-CACHE] hits=%u added=%u rejected=%u",cache_hits,cache_added,cache_rejected);
            log_line( "[DYNAREC] code reuse allocations=%u deferred=%u", reused_code, deferred );
            log_line( "[DYNAREC] link tables active=%u reused=%u fallback_attempts=%u",
                      __atomic_load_n( &wine_nx_link_active, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_link_reuses, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_link_fallbacks, __ATOMIC_RELAXED ) );
#endif
#endif
        }
        FLUSH_STAGE( 4 );
        if (ticks % 10 == 0) startup_poll();
        FLUSH_STAGE( 5 );
        if (ticks % 50 == 0) wine_nx_perf_report();
        if (ticks % 5 == 0)
        {
            extern int horizon_registry_flush(void);
            FLUSH_STAGE( 6 );
            horizon_registry_flush();
        }
        FLUSH_STAGE( 7 );
        if (ticks % 10 == 0) wine_nx_thread_balance();
        FLUSH_STAGE( 8 );
        if (ticks % 10 == 0)
        {
            /* The hot shader copies give way before the program runs out: they
             * go under 96 MB free and come back over 144 MB (and OOM paths also
             * call wine_nx_shader_ram_reclaim directly). */
            static int low;
#ifdef __SWITCH2__
            unsigned long long left = heapGetFreeSize();
#else
            struct mallinfo heap = mallinfo();
            extern char *fake_heap_start, *fake_heap_end;
            unsigned long long size = (unsigned long long)(fake_heap_end - fake_heap_start);
            unsigned long long left = heap.fordblks + (size > heap.arena ? size - heap.arena : 0);
#endif

            if (!low && left < (96ull << 20))
            {
                low = 1;
                wine_nx_shader_ram_pressure( 1 );
                log_line( "[SHADER-RAM] %llu MB free: hot copies dropped until memory is back", left >> 20 );
            }
            else if (low && left > (144ull << 20))
            {
                low = 0;
                wine_nx_shader_ram_pressure( 0 );
                log_line( "[SHADER-RAM] %llu MB free: hot copies kept again", left >> 20 );
            }
        }
        FLUSH_STAGE( 9 );
        runtime_alternate_clean();
        {
            /* Games can continue loading long after presentation starts.
             * Bound missing log tails during that interval without blocking
             * the rendering thread or increasing remote snapshot traffic. */
            int drawing = startup_successful_presents() != 0;
            unsigned interval = 50;
#ifdef __SWITCH2__
            static unsigned first_draw;
            if (drawing && !first_draw) first_draw = ticks;
            if (drawing && ticks - first_draw < 300) interval = 5;
#endif

            if (!drawing || ticks % interval == 0)
            {
                pthread_mutex_lock( &log_mutex );
                fflush( log_file );
                if (game_log_file) fflush( game_log_file );
                pthread_mutex_unlock( &log_mutex );
            }
            if (ticks % (drawing ? 50 : 10) == 0) remote_snapshot_write();
        }
        /* Writes held back from the card, the log's own among them: they
         * reach it as soon as they did when every write went straight out. */
        FLUSH_STAGE( 10 );
        wine_nx_sd_cache_flush();
        FLUSH_STAGE( 11 );
        if (!__atomic_load_n( &log_flusher_quit, __ATOMIC_ACQUIRE )) wine_nx_vk_screen_idle( 0 );
    }
    FLUSH_STAGE( 12 );
    return NULL;
}

#ifdef __SWITCH2__
/* A native thread lets us wait for actual termination with a deadline.
 * pthread_join has no timeout on libounce. */
static void log_flusher_entry( void *arg )
{
    log_flusher( arg );
}

static int start_switch2_flusher( void )
{
    if (R_FAILED( threadCreate( &log_flusher_thread, log_flusher_entry, NULL, NULL,
                                0x40000, 0x38, -2 ) )) return 0;
    if (R_SUCCEEDED( threadStart( &log_flusher_thread ) )) return 1;
    threadClose( &log_flusher_thread );
    return 0;
}

static void join_switch2_flusher( void )
{
    if (R_FAILED( waitSingle( waiterForThread( &log_flusher_thread ), 2000000000ULL ) ))
    {
        /* It may still own a Wine lock. Do not close its handle, reuse the
         * heap, unmap guest pages or attempt another synchronous SD write. */
        hen_health_phase( 10 );
        hen_health_stop();
        svcExitProcess();
    }
    threadClose( &log_flusher_thread );
}
#endif

/* A running thread keeps its stack, which libnx maps out of the heap, lent to
 * the mapping: the loader then cannot reset the heap and gives up with
 * InvalidMemoryState. Every thread this runtime owns has to end before it does. */
/* Its stack is heap lent to it, like every thread's, so it has to end and be
 * waited for before the loader can take the process back. */
static int stop_stall_watch( void )
{
    if (!stall_watch_running) return 1;
    stall_watch_running = 0;
    __atomic_store_n( (int *)&stall_watch_quit, 1, __ATOMIC_RELAXED );
    if (R_SUCCEEDED( waitSingle( waiterForThread( &stall_watch_thread ), 3000000000ULL ) ))
        threadClose( &stall_watch_thread );
    else
    {
        log_line( "[EXIT] the stall watch did not end; its stack stays lent out" );
        return 0;
    }
    return 1;
}

#ifdef __SWITCH2__
/* A manual game exit never returns this address space to the loader. Keep
 * the independent input thread alive through worker joins and unmapping. */
static u64 manual_quit_tick;
static int manual_quit(void)
{
    return __atomic_load_n( &manual_quit_tick, __ATOMIC_ACQUIRE ) != 0;
}
#endif

static void stop_log_flusher( void )
{
#ifdef __SWITCH2__
    if (!manual_quit())
#endif
        stop_stall_watch();
    if (!log_flusher_running) return;
    __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELEASE );
#ifdef __SWITCH2__
    join_switch2_flusher();
#else
    pthread_join( log_flusher_thread, NULL );
#endif
    log_flusher_running = 0;
}

/* Logging must not be able to stop the program. The flusher holds this lock
 * while it writes to the card, and a write that does not come back would
 * otherwise take every thread that logs a line down with it -- which looks
 * exactly like the game hanging. A line that cannot be written is dropped and
 * counted instead. */
static unsigned int log_lines_dropped;

static int log_lock_bounded( void )
{
    int i;

    for (i = 0; i < 50; i++)
    {
        if (!pthread_mutex_trylock( &log_mutex )) return 1;
        svcSleepThread( 1000000LL );
    }
    __atomic_add_fetch( &log_lines_dropped, 1, __ATOMIC_RELAXED );
    return 0;
}

static void log_line( const char *fmt, ... )
{
    /* The software console aborts the process (framebufferBegin →
     * diagAbortWithResult) when driven from any thread but the one that
     * called consoleInit, including exception handlers running on Wine
     * secondary threads.  Off the main thread, log to the file only. */
    int on_main = wine_nx_console_active && !wine_nx_console_quiet &&
                  (!log_main_thread_set || pthread_equal( pthread_self(), log_main_thread ));
    char line[1024];
    va_list args;
    int len;

    va_start( args, fmt );
    len = vsnprintf( line, sizeof(line) - 1, fmt, args );
    va_end( args );
    if (len < 0) return;
    if (len > (int)sizeof(line) - 2) len = sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    if (!strncmp(line, "Mono: GC_", 9)) nx_crash_managed_gc(line);
#endif
    {
        int expected = 0, fault = wine_nx_fault_kind( line );
        if (fault && __atomic_compare_exchange_n( &runtime_fault_kind, &expected, fault, 0,
                                                 __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE ))
            __atomic_store_n( &runtime_fault_tick, armGetSystemTick(), __ATOMIC_RELEASE );
    }

    /* Syscall and Vulkan traces stay in the file: each console update presents a frame. */
    on_main = on_main && strncmp( line, "[SYSCALL]", 9 ) && strncmp( line, "[NXVK BOOT]", 11 );
    if (on_main) fputs( line, stdout );

    if (log_file && log_line_is_kept( line ) && log_lock_bounded())
    {
        /* One write per line, so concurrent threads never interleave. */
        unsigned int dropped = __atomic_exchange_n( &log_lines_dropped, 0, __ATOMIC_RELAXED );
        int flush = !log_flusher_running || log_line_is_urgent( line );

        if (dropped) fprintf( log_file, "[LOG] %u lines dropped while the card was busy\n", dropped );
        wine_nx_log_tail_append( &remote_log_tail, line, len );
        fwrite( line, 1, len, log_file );
        if (flush) fflush( log_file );
        if (game_log_file)
        {
            fwrite( line, 1, len, game_log_file );
            if (flush) fflush( game_log_file );
        }
        pthread_mutex_unlock( &log_mutex );
    }
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    if (fex_boot_line(line)) wine_nx_sd_cache_flush();
#endif
    if (on_main) consoleUpdate( NULL );
}

/* A program's own log, kept from the moment it is about to start: everything
 * the runtime has said so far, and everything it says from here. The launcher's
 * next run opens autorun_runtime.log afresh, and without this the run that
 * mattered is gone before it can be read off the card. */
extern int wine_nx_runtime_verbose;
/* Set before open_game_log for an entry that keeps the log of each session. */
static const char *game_log_session_dir;
static long long game_log_session_start;

static void report_begin( const char *name, const char *log_path );

static void open_game_log( const char *target )
{
    char path[512], name[128];
    const char *base = strrchr( target, '/' );
    FILE *sofar;
    size_t i, len;

    if (!log_file) return;
    base = base ? base + 1 : target;
    if (!base[0]) return;
    snprintf( startup_name, sizeof(startup_name), "%s", base );
#ifdef __SWITCH2__
    trace_loader = wine_nx_runtime_verbose;
#endif
    __atomic_store_n( &runtime_fault_kind, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &runtime_steam_load_failed, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &runtime_steam_dialog, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &runtime_steam_service_missing, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &runtime_mono_missing, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &runtime_fault_tick, 0, __ATOMIC_RELEASE );
    __atomic_store_n( &startup_started, armGetSystemTick(), __ATOMIC_RELEASE );
    __atomic_store_n( &game_diagnostics_active, 1, __ATOMIC_RELEASE );
    startup_set( STARTUP_PREPARE );
    for (i = 0; base[i] && i < sizeof(name) - 1; i++)
    {
        char c = base[i];

        /* A name a card can hold, and one word: "Halo - Combat Evolved" is a
         * folder, but HALO.EXE is what the file is called. */
        name[i] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_' ? c : '-';
    }
    name[i] = 0;
    if ((len = strlen( name )) > 4 && !strcasecmp( name + len - 4, ".exe" )) name[len - 4] = 0;
    /* Beside the runtime's own log, named after the program and the diagnostics
     * the run had on, so a verbose or profiled run does not replace the plain
     * one it is being compared with: Sims2EP9.log, Sims2EP9_verbose_profiler.log. */
    snprintf( path, sizeof(path), "%s/%s%s%s.log", RUNTIME_LOGS, name,
              wine_nx_runtime_verbose ? "_verbose" : "", runtime_profile ? "_profiler" : "" );
    if (game_log_session_dir && game_log_session_dir[0])
        snprintf( path, sizeof(path), "%s/%lld.log", game_log_session_dir, game_log_session_start );

    pthread_mutex_lock( &log_mutex );
    fflush( log_file );
    if ((game_log_file = fopen( path, "w" )))
    {
        /* What was said before this point, so the file stands on its own. */
        if ((sofar = fopen( RUNTIME_LOGS "/autorun_runtime.log", "r" )))
        {
            char chunk[4096];
            size_t got;

            while ((got = fread( chunk, 1, sizeof(chunk), sofar )) > 0) fwrite( chunk, 1, got, game_log_file );
            fclose( sofar );
        }
        fflush( game_log_file );
    }
    pthread_mutex_unlock( &log_mutex );
    log_line( "[LOG] this run is kept in %s", path );
    report_begin( name, path );
}

static const char *startup_label( int stage )
{
    switch (stage)
    {
    case STARTUP_TRANSLATOR: return "Preparing CPU translator";
    case STARTUP_DLLS: return "Loading Wine and Windows DLLs";
    case STARTUP_GUEST: return "Starting program and initializing DLLs";
    case STARTUP_GRAPHICS: return "Initializing graphics; waiting for presentation";
    case STARTUP_PRESENTED: return "Graphics API reports successful presentation";
    default: return "Preparing runtime";
    }
}

/* Preserve the last completed handoff if the launcher or loader terminates
 * the process before the background SD flush can run. */
static void startup_checkpoint( const char *message )
{
    if (!__atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE )) return;
    log_line( "[STARTUP] %s", message );
    if (!log_lock_bounded()) return;
    if (log_file) fflush( log_file );
    if (game_log_file) fflush( game_log_file );
    pthread_mutex_unlock( &log_mutex );
    wine_nx_sd_cache_flush();
}

static void startup_set( enum startup_stage stage )
{
    int current = __atomic_load_n( &startup_stage, __ATOMIC_ACQUIRE );
    if (!__atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE )) return;
    while (current < (int)stage)
    {
        if (__atomic_compare_exchange_n( &startup_stage, &current, stage, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE ))
        {
            __atomic_store_n( &startup_changed, armGetSystemTick(), __ATOMIC_RELEASE );
            log_line( "[STARTUP] stage=%d %s", stage, startup_label( stage ) );
            /* The console is safe only on its owning thread, and only before
             * the graphics backend takes the display. Never draw over a game. */
            if (stage < STARTUP_GRAPHICS && log_main_thread_set && pthread_equal( pthread_self(), log_main_thread ))
            {
                pthread_mutex_lock( &wine_nx_fb_mutex );
                if (wine_nx_console_active)
                {
                    printf( "\x1b[2J\x1b[HStarting %s\n\n%s\n\nInitialization can take several minutes.\n", startup_name,
                            startup_label( stage ) );
                    consoleUpdate( NULL );
                }
                pthread_mutex_unlock( &wine_nx_fb_mutex );
            }
            return;
        }
    }
}

static unsigned int startup_successful_presents( void )
{
    extern unsigned int wine_nx_gl_successful_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_successful_presents __attribute__((weak));
    return (&wine_nx_gl_successful_swaps ? __atomic_load_n( &wine_nx_gl_successful_swaps, __ATOMIC_RELAXED ) : 0) +
           (&wine_nx_vk_successful_presents ? __atomic_load_n( &wine_nx_vk_successful_presents, __ATOMIC_RELAXED ) : 0);
}

static int startup_format( char *out, size_t capacity )
{
    u64 now = armGetSystemTick();
    u64 started = __atomic_load_n( &startup_started, __ATOMIC_ACQUIRE );
    u64 changed = __atomic_load_n( &startup_changed, __ATOMIC_ACQUIRE );
    int active = __atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE );
    u64 fault_tick = __atomic_load_n( &runtime_fault_tick, __ATOMIC_ACQUIRE );
    return snprintf( out, capacity, "\n[REMOTE-STATE] active=%d stage=%d total_s=%llu stage_s=%llu graphics_successful_presents=%u window_frames=%u fatal_kind=%d fatal_age_s=%llu\n",
                    active, __atomic_load_n( &startup_stage, __ATOMIC_ACQUIRE ),
                    (unsigned long long)(active && now >= started ? armTicksToNs( now - started ) / 1000000000ULL : 0),
                    (unsigned long long)(active && now >= changed ? armTicksToNs( now - changed ) / 1000000000ULL : 0),
                    startup_successful_presents(), __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) + wine_nx_compositor_frames_fast(),
                    __atomic_load_n( &runtime_fault_kind, __ATOMIC_ACQUIRE ),
                    (unsigned long long)(fault_tick && now >= fault_tick ? armTicksToNs( now - fault_tick ) / 1000000000ULL : 0) );
}

static int startup_snapshot( FILE *file )
{
    char state[512];
    int n = startup_format( state, sizeof(state) );
    return n > 0 && n < (int)sizeof(state) && fwrite( state, 1, n, file ) == (size_t)n;
}

/* HTTP reader: bounded copy only while holding log_mutex. Socket I/O and
 * redaction happen in lan_log after the lock is released. No SD read, no flush. */
static int runtime_live_read( char *out, size_t capacity )
{
    size_t size, skip = 0;
    u64 sequence;
    int n;
    if (capacity < WINE_NX_LOG_TAIL_CAPACITY + 1024) return EINVAL;
    if (pthread_mutex_trylock( &log_mutex )) return EBUSY;
    size = wine_nx_log_tail_copy( &remote_log_tail, out, WINE_NX_LOG_TAIL_CAPACITY );
    sequence = remote_log_tail.sequence;
    pthread_mutex_unlock( &log_mutex );
    if (size == WINE_NX_LOG_TAIL_CAPACITY)
    {
        while (skip < size && out[skip] != '\n') skip++;
        if (skip < size) skip++;
        memmove( out, out + skip, size - skip );
        size -= skip;
    }
    n = startup_format( out + size, capacity - size );
    if (n < 0 || (size_t)n >= capacity - size) return EOVERFLOW;
    size += n;
    n = snprintf( out + size, capacity - size,
                  "[REMOTE-SNAPSHOT] run=%016llx sequence=%llu tick=%llu build=%s\n",
                  (unsigned long long)remote_snapshot_run, (unsigned long long)sequence,
                  (unsigned long long)armGetSystemTick(), WINE_NX_RUNTIME_BUILD );
    return n < 0 || (size_t)n >= capacity - size ? EOVERFLOW : 0;
}

static void startup_poll( void )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));
    static unsigned int polls;
    u64 now, started, changed;
    unsigned int presentations, windows;
    int stage;
    if (!__atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE )) return;
    presentations = (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
                    (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
    windows = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) + wine_nx_compositor_frames_fast();
    if (startup_successful_presents()) startup_set( STARTUP_PRESENTED );
    if (++polls % 5) return;
    now = armGetSystemTick();
    started = __atomic_load_n( &startup_started, __ATOMIC_ACQUIRE );
    changed = __atomic_load_n( &startup_changed, __ATOMIC_ACQUIRE );
    stage = __atomic_load_n( &startup_stage, __ATOMIC_ACQUIRE );
    log_line( "[STARTUP] stage=%d total_s=%llu stage_s=%llu graphics_presents=%u window_frames=%u graphics_successful_presents=%u",
              stage, (unsigned long long)(armTicksToNs( now >= started ? now - started : 0 ) / 1000000000ULL),
              (unsigned long long)(armTicksToNs( now >= changed ? now - changed : 0 ) / 1000000000ULL),
              presentations, windows, startup_successful_presents() );
}

/* Keep a separate pad state so a blocked framebuffer or compositor cannot
 * prevent the quit chord from reaching the normal Wine shutdown path. */
#define WINE_NX_QUIT_CHORD_NS 1000000000ull
void wine_nx_request_quit( const char *why );

static int quit_chord_held( u64 buttons, u64 now, u64 *since )
{
    const u64 chord = HidNpadButton_Plus | HidNpadButton_Minus;

    if ((buttons & chord) != chord) *since = 0;
    else if (!*since) *since = now;
    else if (armTicksToNs( now - *since ) >= WINE_NX_QUIT_CHORD_NS) return 1;
    return 0;
}

#ifdef __SWITCH2__
/* Only count quiet time while actually sampling a connected controller.
 * A pause in polling is not evidence that the game was idle. */
struct pad_observation { u64 previous, quiet_since; };

static u64 observe_pad( struct pad_observation *state, const PadState *pad, u64 now )
{
    u64 gap = state->previous ? armTicksToNs( now - state->previous ) : 0;
    state->previous = now;
    if (gap >= 2000000000ULL)
    {
        nx_native_worker( 0, "controller poll gap (ms)", gap / 1000000ULL );
        state->quiet_since = 0;
    }
    if (!padIsConnected( pad ) || padGetButtons( pad )) state->quiet_since = 0;
    else
    {
        if (!state->quiet_since) state->quiet_since = now;
        for (unsigned i = 0; i < 2; ++i)
        {
            HidAnalogStickState stick = padGetStickPos( pad, i );
            if (stick.x < -8000 || stick.x > 8000 || stick.y < -8000 || stick.y > 8000)
                state->quiet_since = 0;
        }
    }
    return state->quiet_since ? armTicksToNs( now - state->quiet_since ) / 1000000ULL : 0;
}

/* Sample without taking a Wine, display, or thread registry lock. */
static void report_guest_startup( unsigned int seconds, int connected )
{
    char health[HEN_HEALTH_LINE_SIZE];
    hen_health_format( health, sizeof(health) );
    if (health[0]) log_line( "%s", health );
    extern ULONGLONG wine_nx_box64_runs_total __attribute__((weak));
    extern ULONGLONG wine_nx_box64_executed_total __attribute__((weak));
    extern ULONGLONG wine_nx_box64_last_timeout_rip __attribute__((weak));
    extern LONG wine_nx_box64_live_engines __attribute__((weak));
    extern unsigned int wine_nx_syscalls __attribute__((weak));

    if (startup_successful_presents() || !&wine_nx_box64_runs_total || !&wine_nx_box64_live_engines) return;
    log_line( "[NXINPUT] startup_s=%u connected=%d interpreter_runs=%llu active=%d syscalls=%u instructions=%llu last_batch_rip=%#llx",
              seconds, connected, (unsigned long long)__atomic_load_n( &wine_nx_box64_runs_total, __ATOMIC_RELAXED ),
              (int)__atomic_load_n( &wine_nx_box64_live_engines, __ATOMIC_RELAXED ),
              &wine_nx_syscalls ? __atomic_load_n( &wine_nx_syscalls, __ATOMIC_RELAXED ) : 0,
              &wine_nx_box64_executed_total ? (unsigned long long)__atomic_load_n( &wine_nx_box64_executed_total, __ATOMIC_RELAXED ) : 0,
              &wine_nx_box64_last_timeout_rip ? (unsigned long long)__atomic_load_n( &wine_nx_box64_last_timeout_rip, __ATOMIC_RELAXED ) : 0 );
}
#endif

static void stall_watch( void *arg )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));
    unsigned int quiet = 0, last_frames = ~0u, reported = 0;
#ifdef __SWITCH2__
    PadState pad;
    int input_ready = 0, attempted = 0;
    struct pad_observation observation = {0};
    u64 chord_since = 0, quiet_ms = 0;
    unsigned int last_report = 0, last_health = 0, image_watermark = 0;
#endif

    (void)arg;
    while (!__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ))
    {
        unsigned int frames;
        int i;

        /* Five seconds, in slices, so quitting does not wait for them. */
        for (i = 0; i < 50 && !__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ); i++)
        {
            svcSleepThread( 100000000LL );
#ifdef __SWITCH2__
            u64 requested = __atomic_load_n( &manual_quit_tick, __ATOMIC_ACQUIRE );
            if (requested)
            {
                /* No Wine, SD or display locks on this fallback path. */
                if (armTicksToNs( armGetSystemTick() - requested ) >= 15000000000ULL)
                    svcExitProcess();
                continue;
            }
            if (!__atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE )) continue;
            /* The launcher no longer pumps applet notifications during guest execution. */
            if (!appletMainLoop())
            {
                wine_nx_request_quit( "HOS exit request" );
                continue;
            }
            if (!attempted)
            {
                attempted = 1;
                input_ready = R_SUCCEEDED( hidInitialize() );
                if (input_ready) padInitializeDefault( &pad );
                log_line( "[NXINPUT] independent quit polling %s", input_ready ? "ready" : "unavailable" );
            }
            if (input_ready)
            {
                padUpdate( &pad );
                const u64 buttons = padGetButtons( &pad );
                quiet_ms = observe_pad( &observation, &pad, armGetSystemTick() );
                nx_hot_buttons((buttons & (HidNpadButton_StickL | HidNpadButton_StickR)) ==
                               (HidNpadButton_StickL | HidNpadButton_StickR));
                hen_health_input( padIsConnected( &pad ), (buttons & HidNpadButton_Plus ? 1 : 0) |
                                  (buttons & HidNpadButton_Minus ? 2 : 0) );
                if (quit_chord_held( buttons, armGetSystemTick(), &chord_since ))
                    wine_nx_request_quit( "+ and - held (independent poll)" );
            }
            if (manual_quit()) continue;
            /* Retain FEX, mapping and fault counts during gameplay as well
             * as startup. A resume should produce one sample, never a burst. */
            {
                u64 start = __atomic_load_n( &startup_started, __ATOMIC_ACQUIRE );
                unsigned int seconds = armTicksToNs( armGetSystemTick() - start ) / 1000000000ULL;
                if (seconds > last_report)
                {
                    extern unsigned int wine_nx_health_maps, wine_nx_health_unmaps;
                    unsigned mapped = __atomic_load_n( &wine_nx_health_maps, __ATOMIC_RELAXED );
                    unsigned unmapped = __atomic_load_n( &wine_nx_health_unmaps, __ATOMIC_RELAXED );
                    unsigned level = mapped > unmapped ? (mapped - unmapped) / 256 : 0;
                    last_report = seconds;
                    if (seconds <= 15 || level > image_watermark || seconds - last_health >= 5)
                    {
                        last_health = seconds;
                        report_guest_startup( seconds, input_ready && padIsConnected( &pad ) );
                        log_line( "[NXINPUT] elapsed_s=%u connected=%d pad_quiet_ms=%llu focus=%d mode=%d",
                                  seconds, input_ready && padIsConnected( &pad ), (unsigned long long)quiet_ms,
                                  appletGetFocusState(), appletGetOperationMode() );
                    }
                    if (level > image_watermark) image_watermark = level;
                }
            }
#endif
        }
        if (__atomic_load_n( &stall_watch_quit, __ATOMIC_RELAXED )) break;
#ifdef __SWITCH2__
        if (manual_quit()) continue;
#endif
        if (!__atomic_load_n( &game_diagnostics_active, __ATOMIC_ACQUIRE ))
        {
            quiet = reported = 0;
            last_frames = ~0u;
            continue;
        }
        frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +
                 (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
                 wine_nx_compositor_frames_fast() +
                 (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
#ifdef __SWITCH2__
        if (quiet == 1 && frames == last_frames && frames && wine_nx_runtime_verbose)
        {
            extern u64 wine_nx_xinput_last_poll;
            u64 poll = __atomic_load_n( &wine_nx_xinput_last_poll, __ATOMIC_RELAXED );
            u64 now = armGetSystemTick();
            log_line( "[XINPUT] stall at %u frames, last connected gamepad read %lld ms ago",
                      frames, poll && now >= poll ? (long long)(armTicksToNs(now-poll)/1000000) : -1LL );
        }
#endif
        if (frames != last_frames) { quiet = 0; reported = 0; }
        else quiet++;
        last_frames = frames;
        /* Ten seconds without a frame. A game loading a level does that too, so
         * this says its piece three times and then leaves the log alone. */
        if (quiet >= 2 && reported < 3)
        {
            log_line( "[STALL] no frame drawn for %u s; where the threads are standing", quiet * 5 );
            wine_nx_threads_report_stalled();
#ifdef __SWITCH2__
            extern void horizon_report_active_waits(void) __attribute__((weak));
            if (horizon_report_active_waits) horizon_report_active_waits();
#endif
            reported++;
        }
#ifdef __SWITCH2__
        /* Keep sampling long waits after the initial three stall reports,
         * without suspending any workers. */
        else if (!frames && quiet && !(quiet % 6) && wine_nx_runtime_verbose)
        {
            nx_jit_report();
            wine_nx_pending_wait_report();
        }
#endif
    }
#ifdef __SWITCH2__
    if (input_ready) hidExit();
#endif
}


#ifdef __SWITCH2__
#ifdef WINE_NX_FEX
void wine_nx_ec_worker_start( unsigned int tid, uintptr_t entry )
{
    if (nx_crash_ec_worker_start(tid, entry)) nx_native_worker( tid, "EC worker entry", entry );
}
#endif
/* Keep the last worker exit visible even if HOS ends the app before the
 * next periodic SD flush. Bound this diagnostic to startup workers. */
void wine_nx_worker_checkpoint( unsigned int tid, const char *step )
{
    static unsigned int count;
    nx_native_worker( tid, step, 0 );
    if (runtime_log_failures_only || manual_quit() || startup_successful_presents() ||
        !wine_nx_runtime_verbose ||
        __atomic_fetch_add( &count, 1, __ATOMIC_RELAXED ) >= 256) return;
    log_line( "[EXIT] worker tid=%u %s", tid, step );
    wine_nx_sd_cache_flush();
}
#endif

#ifdef __SWITCH2__
void wine_nx_trace_ec_alloc( void *slot, void *base, SIZE_T size, ULONG type, NTSTATUS status, BOOL stub )
{
    MemoryInfo info;
    u32 page_info;
    int perm = -1;
    if (!trace_loader) return;
    if (!status && R_SUCCEEDED( svcQueryMemory( &info, &page_info, (uintptr_t)base ) ))
        perm = info.perm;
    log_line( "[PEMAP] RWX slot=%p base=%p size=%#lx type=%x status=%08x stub=%d native_perm=%d",
              slot, base, (unsigned long)size, type, status, stub, perm );
}
#endif

#ifdef __SWITCH2__
/* Validate the actual execute permission before handing the PC to the
 * ARM64EC return thunk. A stale page bitmap must not cause a native jump. */
int nx_ec_startup_check(int entering,uint64_t entry,uint64_t pc,uint64_t sp,
                        uint64_t arg,uint64_t r8,uint64_t ax,unsigned status)
{
    if (!trace_loader) return 0;
    if (!ec_window.seq) ec_window.seq=1;
    if (ec_window.seq>4096) return 0;
    MemoryInfo m={0};
    u32 page;
    int known=!entering && !status && R_SUCCEEDED(svcQueryMemory(&m,&page,pc));
    int bad=!entering && !status && nx_ec_bad_target(pc,known,m.perm & Perm_X);
    unsigned seq=ec_window.seq;
    if (bad || nx_ec_note(&ec_window,entering,pc,status))
        log_line("[EC-START] %s seq=%u entry=%llx pc=%llx sp=%llx arg=%llx r8=%llx ax=%llx status=%08x perm=%d reject=%d",
            entering ? "enter" : "return",seq,(unsigned long long)entry,(unsigned long long)pc,
            (unsigned long long)sp,(unsigned long long)arg,(unsigned long long)r8,(unsigned long long)ax,status,known ? (int)m.perm : -1,bad);
    return bad;
}
#endif

#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
__thread unsigned int wine_nx_loader_blocks;

void wine_nx_fex_loader_block(unsigned long long rip, unsigned long long bytes)
{
    log_line("[GUEST-IMAGE] compiled guest=%08llx bytes=%llu", rip, bytes);
}

void wine_nx_fex_exception_trace(unsigned code, unsigned eip, unsigned esp, unsigned first,
                                 unsigned long long address)
{
    log_line("[GUEST-IMAGE] exception=%08x eip=%08x esp=%08x first=%u address=%llx",
             code, eip, esp, first, address);
}

void wine_nx_fex_map_stage(unsigned int base, unsigned int stage)
{
    if (stage == 20 || stage == 21)
    {
        nx_crash_managed_page(stage == 20 ? "fex_read_data" : "fex_read_code", base);
        return;
    }
    if (stage == 18 || stage == 19)
    {
        nx_crash_managed_page(stage == 18 ? "fex_live_call" : "fex_live_jump", base);
        return;
    }
    if (stage == 17)
    {
        log_line( "[FAIL] FEX could not compile managed guest code page=%08x", base );
        return;
    }
    if (stage == 15 || stage == 16)
    {
        nx_crash_managed_page(stage == 15 ? "fex_reuse" : "fex_rwx_reserve", base);
        return;
    }
    if (stage == 14)
    {
        log_line( "[MONO] managed x86 compilation synchronized with memory notifications" );
        return;
    }
    if (stage == 13)
    {
        log_line( "[MONO] managed x86 using guest lookup for direct branches" );
        return;
    }
    if (stage == 12)
    {
        if (nx_crash_managed_invalidate(base))
            log_line( "[MONO] revalidating modified code page=%08x", base );
        return;
    }
    if (stage == 11)
    {
        nx_crash_managed_start();
        log_line( "[MONO] managed x86 using guest return lookup" );
        return;
    }
    if (stage == 9 || stage == 10)
    {
        log_line( "%s", stage == 9 ? "[MONO] FEX detected the Mono runtime" :
                  "[WOW64] restored FEX return stack after a nested callback" );
        return;
    }
    static const char *const names[] = { "", "map callback", "path resolved", "permissions ready", "image ready",
                                         "map lock released", "map syscall returned to FEX", "writable code changed",
                                         "thread using guest return lookup" };
    static unsigned int count;
    if (!stage || stage >= ARRAY_SIZE(names) || !__atomic_load_n(&guest_image_trace, __ATOMIC_RELAXED) ||
        __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED) >= 288) return;
    if (stage == 5)
    {
        static unsigned int maps;
        extern __thread unsigned int wine_nx_loader_calls;
        /* Bound synchronous tracing to the early dependency walk. */
        if (__atomic_fetch_add(&maps, 1, __ATOMIC_RELAXED) == 8)
        {
            wine_nx_loader_calls = 96;
            wine_nx_loader_blocks = 64;
        }
    }
    log_line("[GUEST-IMAGE] %s=%08x %s", stage == 6 ? "return_page" : stage == 7 ? "guest_page" : "base",
             base, names[stage]);
}

void wine_nx_fex_range(const void *rx, size_t size)
{
    static unsigned int ranges;
    if (__atomic_fetch_add(&ranges, 1, __ATOMIC_RELAXED) < 32)
        log_line("[FEX-BOOT] code bitmap status=00000000 size=%zu rx=%p", size, rx);
}

void wine_nx_fex_boot(const char *event, unsigned int status, unsigned long long size)
{
    if (!status && !__atomic_load_n(&fex_boot_trace, __ATOMIC_RELAXED))
    {
        /* A later cache expansion happens on a live translation worker. */
        static unsigned int growth_events;
        if (strcmp(event, "allocate") && strcmp(event, "code bitmap")) return;
        if (__atomic_fetch_add(&growth_events, 1, __ATOMIC_RELAXED) >= 32) return;
    }
    log_line("[FEX-BOOT] %s status=%08x size=%llu", event, status, size);
    if (!status && !strcmp(event, "first block"))
    {
        extern __thread unsigned int wine_nx_loader_calls;
        wine_nx_loader_calls = 0;
        __atomic_store_n(&fex_boot_trace, 0, __ATOMIC_RELAXED);
    }
}
#endif

void wine_nx_runtime_trace( const char *msg )
{
    static const char missing_service[] = "[NXSCM] missing service=Steam Client Service ";
    if (!strncmp(msg, missing_service, sizeof(missing_service)-1))
        __atomic_store_n(&runtime_steam_service_missing, 1, __ATOMIC_RELEASE);
    if (strstr( msg, ":err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not installed" ))
        __atomic_store_n( &runtime_mono_missing, 1, __ATOMIC_RELEASE );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    /* A short RPC exchange can fit entirely between two ordinary log flushes.
     * Save only bounded diagnostic metadata in the independent native log. */
    if (!strncmp(msg, "[NXSCM] ", 8) ||
        (!strncmp(msg, "[ASYNC] done: pipe ", 19) && strstr(msg, " read by ")))
        nx_native_worker(0, msg, 0);
    /* A dialog can complete several layout steps between sampler drains.
     * Capture the first subsequent translations and native calls on its worker. */
    if (__atomic_load_n(&guest_image_trace, __ATOMIC_RELAXED) &&
        !strcmp(msg, "[NXRICH] fit ready") && !runtime_log_failures_only)
    {
        static unsigned int traced;
        if (!__atomic_exchange_n(&traced, 1, __ATOMIC_RELAXED))
        {
            extern __thread unsigned int wine_nx_loader_calls;
            wine_nx_loader_blocks = 64;
            /* RichEdit and child enumeration alone consumed 24 calls. Keep
             * the button callbacks and subsequent dialog messages visible. */
            wine_nx_loader_calls = 80;
        }
    }
#endif
    log_line( "%s", msg );
}

/* Per-operation traces (system calls, server requests, fonts, window painting)
 * are formatted and written to the SD card as they happen, which slows the
 * whole program down. Their call sites check this first; it is set from
 * sdmc:/switch/wine/verbose.txt containing 1. */
int wine_nx_runtime_verbose;
static enum launcher_d3d_renderer runtime_d3d;
static enum dxvk_source runtime_dxvk_source;
#include "../fex/guest_image.h"
static struct nx_guest_image runtime_guest_image;
static int runtime_managed_x86;
static int runtime_fex;
static int runtime_four_cores;
#ifdef __SWITCH2__
int wine_nx_box64_allow_returns;
int wine_nx_box64_fast_direct, wine_nx_box64_fast_ret;
#endif
static int runtime_dxvk_hud;
static char runtime_vkd3d_version[32];
static char runtime_dxvk_version[32];
int wine_nx_directx10_enabled = 1;
int wine_nx_dinput_gamepad_mode = 1;
int wine_nx_cursor_mode = 0;  /* 0 = auto, 1 = always show, 2 = always hide */

static int parse_cursor_mode( const char *val )
{
    if (!val || !val[0]) return 0;
    if (strcmp( val, "1" ) == 0 || strcasecmp( val, "show" ) == 0 || strcasecmp( val, "on" ) == 0) return 1;
    if (strcmp( val, "2" ) == 0 || strcasecmp( val, "hide" ) == 0 || strcasecmp( val, "off" ) == 0) return 2;
    return 0;
}

extern int wine_nx_xinput_button_layout;
static double mouse_scale = 1.0;

static double parse_mouse_scale( const char *value )
{
    char *end;
    long percent = strtol( value, &end, 10 );
    if (*end || percent < 25 || percent > 300) return 1.0;
    return percent / 100.0;
}

static int parse_button_layout( const char *val )
{
    if (!val || !val[0]) return 0;
    if (strcmp( val, "1" ) == 0 || strcasecmp( val, "nintendo" ) == 0 || strcasecmp( val, "abxy" ) == 0) return 1;
    if (strcmp( val, "2" ) == 0 || strcasecmp( val, "swap-ab" ) == 0 || strcasecmp( val, "ab" ) == 0) return 2;
    return 0;
}

static int cursor_effective_visible( int game_visible )
{
    if (wine_nx_cursor_mode == 1) return 1;
    if (wine_nx_cursor_mode == 2) return 0;
    return !!game_visible;
}

static int parse_dinput_gamepad_mode( const char *val )
{
    if (!val || !val[0]) return 1;
    if (strcmp( val, "0" ) == 0 || strcasecmp( val, "off" ) == 0 ||
        strcasecmp( val, "false" ) == 0 || strcasecmp( val, "xinput" ) == 0)
        return 0;
    if (strcmp( val, "2" ) == 0 || strcasecmp( val, "legacy" ) == 0 ||
        strcasecmp( val, "classic" ) == 0 || strcasecmp( val, "win7" ) == 0)
        return 2;
    return 1;
}

#ifdef __SWITCH2__
int wine_nx_vk_boot_trace_enabled(void)
{
    return !runtime_log_failures_only && wine_nx_runtime_verbose;
}

/* Only the thread returning from the first game PSO needs this short
 * trace. Record both directions even for operations outside the GPU counters. */
static __thread unsigned int post_pipeline_steps;
void wine_nx_post_pipeline( const char *phase, unsigned long long pc, unsigned long long target, unsigned int code, unsigned long long arg )
{
    if (!post_pipeline_steps) return;
    if (manual_quit() || startup_successful_presents())
    {
        post_pipeline_steps = 0;
        return;
    }
    --post_pipeline_steps;
    log_line( "[VKSTEP] post=%u %s pc=%llx target=%llx code=%x arg=%llx",
              64 - post_pipeline_steps, phase, pc, target, code, arg );
    wine_nx_sd_cache_flush();
}

/* Periodic GPU samples can miss a whole driver call between two ticks.
 * Persist a bounded window around the first game shaders after VKD3D boot. */
void wine_nx_vk_checkpoint( const char *name, unsigned int serial, int returning, int result )
{
    static unsigned int count;
    if (manual_quit() || startup_successful_presents() || !wine_nx_runtime_verbose ||
        __atomic_fetch_add( &count, 1, __ATOMIC_RELAXED ) >= 96) return;
    if (returning && serial == 1 && !strcmp( name, "vkCreateGraphicsPipelines" ))
        post_pipeline_steps = 64;
    log_line( "[VKSTEP] %s #%u %s rc=%d thread=%x sp=%p", name, serial,
              returning ? "returned" : "entered", result, threadGetCurHandle(), &serial );
    wine_nx_sd_cache_flush();
}

/* Keep service IPC and driver compilation off Wine's mapped stacks.
 * A failure return means the callback never started and may run inline. */
static Result run_native_job( void (*fn)(void *), void *args, size_t stack_size )
{
    Thread worker;
    Result rc = threadCreate( &worker, fn, args, NULL, stack_size, 0x3a, -2 );
    if (R_FAILED(rc)) return rc;
    rc = threadStart( &worker );
    if (R_FAILED(rc))
    {
        threadClose( &worker );
        return rc;
    }
    /* Never retry the callback or release its parameters after start. */
    if (R_FAILED( threadWaitForExit( &worker ) ))
    {
        if (R_FAILED( waitSingle( waiterForThread( &worker ), UINT64_MAX ) ))
            svcExitProcess();
    }
    threadClose( &worker );
    return 0;
}

int wine_nx_resolve_native( void (*resolve)(void *), void *args )
{
    static unsigned active;
    Result rc;
    if (!horizon_uses_kaihen_guest_vm() || manual_quit()) return 0;
    if (__atomic_fetch_add(&active, 1, __ATOMIC_RELAXED) >= 4)
    {
        __atomic_fetch_sub(&active, 1, __ATOMIC_RELAXED);
        return 0;
    }
    u64 start = armGetSystemTick();
    rc = run_native_job( resolve, args, 256 * 1024 );
    __atomic_fetch_sub(&active, 1, __ATOMIC_RELAXED);
    log_line( "[GAI] native worker rc=%x elapsed_us=%llu", rc,
              (unsigned long long)(armTicksToNs(armGetSystemTick() - start) / 1000) );
    return !R_FAILED(rc);
}

/* Both 64-bit D3D paths enter the same OunceVK compiler on Wine's mapped
 * stacks. VKD3D can also submit a large batch after its splash frame. */
int wine_nx_vk_startup_compiler(void)
{
    unsigned int frames = runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D ? 2 :
                          runtime_d3d == LAUNCHER_D3D_DXVK ? 1 : 0;
    return frames && horizon_uses_kaihen_guest_vm() &&
           startup_successful_presents() < frames && !manual_quit();
}

/* UE precache workers can enter the native shader compiler at the same
 * time as background and render workers. Bound transient memory per process.
 * Keep calls synchronous and release the mutex before entering the driver. */
static int limit_ue_pipelines;
static unsigned int pipeline_waits;
static pthread_mutex_t pipeline_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pipeline_available = PTHREAD_COND_INITIALIZER;
static unsigned int pipeline_active;
__thread unsigned int wine_nx_vk_compiling;

struct pipeline_job
{
    void (*compile)(void *);
    void *args;
};

static void run_pipeline_job( void *opaque )
{
    const struct pipeline_job *job = opaque;
    wine_nx_vk_compiling = 1;
    job->compile( job->args );
    wine_nx_vk_compiling = 0;
}

int wine_nx_vk_compile_native( void (*compile)(void *), void *args )
{
    struct pipeline_job job = { compile, args };
    int native = wine_nx_vk_startup_compiler();
    /* DXVK can compile on render threads as well as its compiler pool.
     * Bound the extra 8 MiB stacks during the first frame. */
    int limited = (native && runtime_d3d == LAUNCHER_D3D_DXVK) ||
                  (__atomic_load_n( &limit_ue_pipelines, __ATOMIC_ACQUIRE ) && !manual_quit());

    if (wine_nx_vk_compiling || (!native && !limited)) return 0;
    if (limited)
    {
        pthread_mutex_lock( &pipeline_mutex );
        if (pipeline_active >= 2) __atomic_fetch_add( &pipeline_waits, 1, __ATOMIC_RELAXED );
        while (pipeline_active >= 2) pthread_cond_wait( &pipeline_available, &pipeline_mutex );
        ++pipeline_active;
        pthread_mutex_unlock( &pipeline_mutex );
    }
    if (native)
    {
        Result rc = run_native_job( run_pipeline_job, &job, 8 * 1024 * 1024 );
        if (R_FAILED(rc))
        {
            log_line( "[VKPSO] native compiler unavailable rc=%x, compiling inline", rc );
            if (!limited) return 0;
            run_pipeline_job( &job );
        }
    }
    else run_pipeline_job( &job );
    if (limited)
    {
        pthread_mutex_lock( &pipeline_mutex );
        --pipeline_active;
        pthread_cond_signal( &pipeline_available );
        pthread_mutex_unlock( &pipeline_mutex );
    }
    return 1;
}

void wine_nx_vk_pipeline_info( unsigned int serial, unsigned int count, unsigned long long flags,
                               unsigned int stages, unsigned int parts, unsigned int links,
                               unsigned int colors, unsigned int depth, unsigned int dynamic_rendering )
{
    if (manual_quit() || startup_successful_presents() || !wine_nx_runtime_verbose) return;
    log_line( "[VKPSO] #%u count=%u flags=%llx stages=%x library_parts=%x links=%u dynamic_rendering=%u colors=%u depth=%u",
              serial, count, flags, stages, parts, links, dynamic_rendering, colors, depth );
    wine_nx_sd_cache_flush();
}

void wine_nx_vk_boot_trace( const char *operation, const int *result )
{
    if (result) log_line( "[NXVK BOOT] %s returned %d", operation, *result );
    else log_line( "[NXVK BOOT] %s entered", operation );
}
#endif

/* libdrm_nouveau's switch for CPU-cacheable pinned GPU memory, cleared by
 * sdmc:/switch/wine/gl-uncached.txt containing 1. */
extern int wine_nx_nouveau_pin_cached __attribute__((weak));
/* Set by sdmc:/switch/wine/gl-noclean.txt containing 1: submissions skip the CPU
 * cache clean of pinned GPU buffers, to see whether the GPU needs it. */
extern int wine_nx_nouveau_skip_clean __attribute__((weak));

/* Whether the display driver registers its GPU, source and monitor with
 * win32u's device manager, which programs enumerate and wined3d insists on.
 * sdmc:/switch/wine/no-display-devices.txt containing 1 goes back to the
 * forced virtual screen, in case that walk of the registry misbehaves. */
int wine_nx_display_devices = 1;

/* Whether the win32u Switch driver opens the on-screen keyboard by itself
 * when an edit-like control gets keyboard focus (dlls/win32u/winnx_drv.c).
 * keyboard-on-text-focus: false in config/settings.json turns that off (an
 * older card's no-swkbd-auto.txt is moved into it), leaving
 * programs to open it themselves through NtUserShowSoftwareKeyboard. */
int wine_nx_swkbd_auto_enabled = 1;

/***********************************************************************
 * Framebuffer platform hooks used by the win32u Switch display driver
 * (dlls/win32u/winnx_drv.c).  The driver renders into ordinary DIB memory;
 * these present the dirty pixels to the libnx framebuffer.
 */
#define WINE_NX_FB_W 1280
#define WINE_NX_FB_H 720

/* The drawn cursor, guarded by wine_nx_fb_mutex. */
static struct pointer_cursor wine_nx_cursor =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static int wine_nx_cursor_moved;
static int wine_nx_cursor_visible = 1;  /* 0 while the program hides the mouse cursor */
static int wine_nx_gl_window;  /* an OpenGL window surface owns the screen's NWindow */
/* Controller and touchscreen state, guarded by wine_nx_pointer_mutex. */
static pthread_mutex_t wine_nx_pointer_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct pointer_cursor wine_nx_pointer =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static PadState wine_nx_pad;
static u64 wine_nx_pointer_tick;
static int wine_nx_pointer_ready;
/* What the polls saw since the last wine_nx_pointer_take(). */
static struct pointer_buttons wine_nx_pointer_buttons;
static int wine_nx_pointer_moved;
/* A touch points at a place, and the place is what Wine is given. */
static int wine_nx_pointer_placed;
/* A finger sending keys: where it went down, and how far it has gone since.
 * Half a centimetre of a 1280-pixel screen, so that a tap is not a direction. */
#define WINE_NX_TOUCH_STEP 40
static int wine_nx_touch_held, wine_nx_touch_x, wine_nx_touch_y, wine_nx_touch_dx, wine_nx_touch_dy;
/* The position Wine last had, from a take or the program's SetCursorPos. */
static int wine_nx_pointer_sent_x = WINE_NX_FB_W / 2, wine_nx_pointer_sent_y = WINE_NX_FB_H / 2;

/* Take the screen from the text console and bring up a linear framebuffer. */
#ifdef __SWITCH2__
static const char *retry_guest_memory(void)
{
    if (!horizon_guest_mappings_available()) return horizon_guest_mapping_error();
    log_line( "[HMAP] Windows memory check passed on retry" );
    return NULL;
}

#define LOAD_DIALOG_NOTICE RUNTIME_LOGS "/unshown-steam-load-error"
static uintptr_t load_dialog_hwnd, popup_hwnd;
int wine_nx_dialog_active(void)
{
    return !!__atomic_load_n(&popup_hwnd,__ATOMIC_ACQUIRE);
}
static pthread_mutex_t popup_mutex = PTHREAD_MUTEX_INITIALIZER;
static int popup_presenter;
static u64 fb_failure_tick;

void wine_nx_note_load_dialog( void *hwnd, const char *text, int popup )
{
    uintptr_t expected = (uintptr_t)hwnd;
    if (popup) __atomic_store_n( &popup_hwnd, expected, __ATOMIC_RELEASE );
    else
    {
        __atomic_compare_exchange_n( &popup_hwnd, &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED );
        expected = (uintptr_t)hwnd;
    }
    int code = !strcmp(text, "Steam Error | OK | Application load error S:0000065432") ? 'S' :
               !strcmp(text, "Steam Error | OK | Application load error 6:0000065432") ? '6' : 0;
    if (code)
    {
        __atomic_store_n( &runtime_steam_dialog, code, __ATOMIC_RELEASE );
        __atomic_store_n( &load_dialog_hwnd, expected, __ATOMIC_RELEASE );
    }
    else
        __atomic_compare_exchange_n( &load_dialog_hwnd, &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED );
}

/* Called only after the driver has also tried the popup presenter. Keep
 * the launcher notice as a last resort for an undismissable dialog. */
void wine_nx_failed_dialog_frame( void *hwnd )
{
    FILE *notice;
    int report = 0;
    if (!hwnd || startup_successful_presents()) return;
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (fb_failure_tick && !wine_nx_gl_window && !wine_nx_fb_ready && !wine_nx_fb_frames &&
        !wine_nx_compositor_frames_fast() &&
        __atomic_load_n( &load_dialog_hwnd, __ATOMIC_ACQUIRE ) == (uintptr_t)hwnd)
        report = !__atomic_exchange_n( &runtime_steam_load_failed, 1, __ATOMIC_ACQ_REL );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (!report) return;
    notice = fopen( LOAD_DIALOG_NOTICE, "w" );
    int code = __atomic_load_n( &runtime_steam_dialog, __ATOMIC_ACQUIRE );
    if (notice) fputc(code, notice);
    if (!notice || fclose( notice )) log_line( "[NXFB] could not save launch error notice" );
    log_line( "[QUIT] Steam application load error %c:0000065432 could not be displayed by framebuffer or EGL", code );
    wine_nx_request_quit( "startup error window unavailable" );
}

void wine_nx_dialog_hidden( void *hwnd )
{
    uintptr_t expected = (uintptr_t)hwnd;
    __atomic_compare_exchange_n( &load_dialog_hwnd, &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED );
    expected = (uintptr_t)hwnd;
    __atomic_compare_exchange_n( &popup_hwnd, &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED );
}

/* Called with the framebuffer lock held. Only a visible startup popup may
 * request EGL after a failed framebuffer allocation. */
static int popup_needs_presenter( void *hwnd )
{
    return hwnd && fb_failure_tick && !wine_nx_gl_window && !wine_nx_fb_ready &&
           !wine_nx_fb_frames && !wine_nx_compositor_frames_fast() &&
           !__atomic_load_n( &runtime_steam_load_failed, __ATOMIC_ACQUIRE ) &&
           __atomic_load_n( &popup_hwnd, __ATOMIC_ACQUIRE ) == (uintptr_t)hwnd;
}
#endif

int wine_nx_fb_init(void)
{
    Result rc;
    if (wine_nx_fb_ready) return 0;
    if (wine_nx_gl_window) return -1;  /* an OpenGL surface has the screen */
#ifdef __SWITCH2__
    if (__atomic_load_n( &runtime_steam_load_failed, __ATOMIC_ACQUIRE )) return -1;
    if (__atomic_load_n( &popup_presenter, __ATOMIC_ACQUIRE )) return -1;
    if (fb_failure_tick && armTicksToNs( armGetSystemTick() - fb_failure_tick ) < 500000000ULL)
        return -1;
#endif
    startup_set( STARTUP_GRAPHICS );
    log_line( "[NXFB] fb_init: taking screen from console" );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    rc = framebufferCreate( &wine_nx_fb, nwindowGetDefault(),
                            WINE_NX_FB_W, WINE_NX_FB_H, PIXEL_FORMAT_RGBA_8888, 3 );
    if (R_FAILED( rc ))
    {
#ifdef __SWITCH2__
        fb_failure_tick = armGetSystemTick();
#endif
        log_line( "[NXFB] framebufferCreate FAILED rc=0x%x", rc );
        return -1;
    }
    rc = framebufferMakeLinear( &wine_nx_fb );
    if (R_FAILED( rc ))
    {
        framebufferClose( &wine_nx_fb );
#ifdef __SWITCH2__
        fb_failure_tick = armGetSystemTick();
#endif
        log_line( "[NXFB] framebufferMakeLinear FAILED rc=0x%x", rc );
        return -1;
    }
#ifdef __SWITCH2__
    fb_failure_tick = 0;
#endif
    wine_nx_fb_ready = 1;
    log_line( "[NXFB] framebuffer ready %dx%d", WINE_NX_FB_W, WINE_NX_FB_H );
    return 0;
}

/* Acquire the back buffer for writing; returns linear RGBA8888 pixels. */
void *wine_nx_fb_lock( int *width, int *height, int *stride_px )
{
    u32 stride = 0;
    void *bits = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_fb_ready && wine_nx_fb_init())
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    if (!wine_nx_fb_pending_bits)
    {
        wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
        wine_nx_fb_pending_stride = (int)(stride / 4);
    }
    bits = wine_nx_fb_pending_bits;
    if (!bits)
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    wine_nx_fb_lock_depth++;
    if (width)     *width     = WINE_NX_FB_W;
    if (height)    *height    = WINE_NX_FB_H;
    if (stride_px) *stride_px = wine_nx_fb_pending_stride;
    return bits;
}

void wine_nx_fb_unlock(void)
{
    wine_nx_fb_pending_dirty = 1;
    if (wine_nx_fb_lock_depth > 0) wine_nx_fb_lock_depth--;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* The OpenGL compositor (compositor.c) presents the screen, unless
 * sdmc:/switch/wine/framebuffer.txt containing 1 keeps the framebuffer. */
static int wine_nx_compositor_mode = 1;
extern const struct compositor_backend wine_nx_compositor_egl_backend;

/* Stop driving the text console, which shares the NWindow; for the compositor. */
void wine_nx_screen_leave_console(void)
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* Whether the compositor presents the screen, starting it on the first call.
 * The display driver asks before giving a window surface a layer, and an
 * OpenGL surface asks before it takes the screen, so the compositor never
 * starts, and never draws, while a program's OpenGL has the screen. */
static int start_window_presenter(void);
int wine_nx_compositor_enabled(void)
{
#ifdef __SWITCH2__
    if (!wine_nx_compositor_mode) return __atomic_load_n( &popup_presenter, __ATOMIC_ACQUIRE ) == 1;
#else
    if (!wine_nx_compositor_mode) return 0;
#endif
    return start_window_presenter();
}

static int start_window_presenter(void)
{
    static int cursor_synced;
    int x, y, visible;

    /* The console shares the NWindow. Leave it from this Wine thread, as the
     * framebuffer does, not from the presenter. */
    if (!wine_nx_compositor_running()) wine_nx_screen_leave_console();
    if (wine_nx_compositor_start( &wine_nx_compositor_egl_backend, WINE_NX_FB_W, WINE_NX_FB_H )) return 0;
    if (!__atomic_exchange_n( &cursor_synced, 1, __ATOMIC_ACQ_REL ))
    {
        pthread_mutex_lock( &wine_nx_fb_mutex );
        x = (int)wine_nx_cursor.x;
        y = (int)wine_nx_cursor.y;
        visible = cursor_effective_visible( wine_nx_cursor_visible );
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        wine_nx_compositor_cursor( x, y, visible );
    }
    return 1;
}

#ifdef __SWITCH2__
int wine_nx_present_popup( void *hwnd )
{
    int start, ready = 0;
    if (startup_successful_presents()) return 0;
    /* Serialize screen ownership with GL/Vulkan. The presenter itself
     * needs the framebuffer lock for console and cursor handoff. */
    pthread_mutex_lock( &popup_mutex );
    pthread_mutex_lock( &wine_nx_fb_mutex );
    start = popup_needs_presenter( hwnd );
    /* A second startup surface may have been created before the first
     * popup switched the window system to EGL. Reuse its presenter. */
    if (__atomic_load_n( &popup_presenter, __ATOMIC_ACQUIRE ) == 1)
    {
        start = 0;
        ready = hwnd && !wine_nx_gl_window && !wine_nx_fb_ready &&
                __atomic_load_n( &popup_hwnd, __ATOMIC_ACQUIRE ) == (uintptr_t)hwnd &&
                !__atomic_load_n( &runtime_steam_load_failed, __ATOMIC_ACQUIRE );
    }
    if (start) __atomic_store_n( &popup_presenter, -1, __ATOMIC_RELEASE );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (ready) ready = wine_nx_compositor_running();
    if (start)
    {
        ready = start_window_presenter();
        __atomic_store_n( &popup_presenter, ready, __ATOMIC_RELEASE );
        log_line( "[NXFB] startup popup %p EGL presenter ready=%d", hwnd, ready );
    }
    pthread_mutex_unlock( &popup_mutex );
    return ready;
}
#endif

/* An OpenGL window surface takes the screen. libnx's framebuffer and EGL cannot
 * both queue buffers to the default NWindow, so the framebuffer is closed, or
 * the compositor gives the screen up, while the surface exists; GDI keeps
 * drawing into window surfaces, shown again once the surface is gone. Returns
 * NULL while another surface has the screen or the framebuffer is being drawn. */
void *wine_nx_gl_acquire_window(void)
{
    startup_set( STARTUP_GRAPHICS );
#ifdef __SWITCH2__
    pthread_mutex_lock( &popup_mutex );
#endif
    int compositor = wine_nx_compositor_enabled();
    NWindow *window = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_gl_window && !wine_nx_fb_lock_depth
#ifdef __SWITCH2__
        && !__atomic_load_n( &runtime_steam_load_failed, __ATOMIC_ACQUIRE )
#endif
       )
    {
        if (compositor)
            ;  /* suspended below, without this lock, as it waits for the presenter */
        else if (wine_nx_fb_ready)
        {
            framebufferClose( &wine_nx_fb );
#ifdef __SWITCH2__
            Result layer_rc = nwindowReleaseVi2Layer( nwindowGetDefault() );
            log_line( "[NXFB] framebuffer VI2 release rc=%#x", layer_rc );
#endif
            wine_nx_fb_ready = 0;
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
        }
        else if (wine_nx_console_active)
        {
            consoleExit( NULL );
            wine_nx_console_active = 0;
        }
        window = nwindowGetDefault();
        wine_nx_gl_window = 1;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (window && compositor) wine_nx_compositor_suspend();
#ifdef __SWITCH2__
    if (window && compositor && __atomic_load_n( &popup_presenter, __ATOMIC_ACQUIRE ) == 1)
    {
        Result rc = nwindowReleaseVi2Layer( window );
        log_line( "[NXFB] popup VI2 release rc=%#x", rc );
    }
    pthread_mutex_unlock( &popup_mutex );
#endif
    if (window) nwindowSetDimensions( window, WINE_NX_FB_W, WINE_NX_FB_H );
    log_line( "[NXGL] %s", window ? "screen handed to an OpenGL surface" : "screen busy; OpenGL surface refused" );
    return window;
}

/* The OpenGL surface is destroyed; the framebuffer or the compositor may take
 * the screen back. */
void wine_nx_gl_release_window(void)
{
    int compositor = wine_nx_compositor_running();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    wine_nx_gl_window = 0;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    log_line( "[NXGL] screen returned to the %s", compositor ? "compositor" : "framebuffer" );
    if (compositor) wine_nx_compositor_resume();
}

/* A Vulkan surface takes the screen with its first swapchain, not when it is
 * made. A program makes a Direct3D device to ask what the video card can do,
 * or long before it draws, and DXVK makes the surface with the device: taken
 * then, the screen went black with the program's windows still to be read
 * (Fallout 3's launcher reports what it detected in a message box, with its
 * device still there). The screen goes back half a second after the last
 * swapchain is gone, so one that is only being made again keeps it. */
#define WINE_NX_VK_IDLE_NS 500000000ull
static int wine_nx_vk_screen;       /* Vulkan is what holds wine_nx_gl_window */
static int wine_nx_vk_swapchains;   /* that exist now */
static u64 wine_nx_vk_idle_tick;    /* when the last of them went */

void *wine_nx_vk_window(void)
{
    return nwindowGetDefault();
}

int wine_nx_vk_swapchain_acquire(void)
{
    int held, attempt;

    for (attempt = 0; attempt < 2; attempt++)
    {
        pthread_mutex_lock( &wine_nx_fb_mutex );
        if ((held = wine_nx_vk_screen)) wine_nx_vk_swapchains++;
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        if (held) return 1;
        if (wine_nx_gl_acquire_window())
        {
            pthread_mutex_lock( &wine_nx_fb_mutex );
            wine_nx_vk_screen = 1;
            wine_nx_vk_swapchains = 1;
            pthread_mutex_unlock( &wine_nx_fb_mutex );
            log_line( "[NXVK] a Vulkan swapchain has the screen" );
            return 1;
        }
        /* Another thread's swapchain may have taken it meanwhile. */
    }
    return 0;
}

void wine_nx_vk_swapchain_release(void)
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_vk_swapchains && !--wine_nx_vk_swapchains) wine_nx_vk_idle_tick = armGetSystemTick();
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* The screen back to the windows once no swapchain has it: at once when a
 * surface is destroyed, after a pause from the runtime's timer. */
void wine_nx_vk_screen_idle( int now )
{
    int release = 0;

    /* A timer tick can retry later. Never block SD writeback behind a
     * renderer that owns the framebuffer during swapchain setup. */
    if (now) pthread_mutex_lock( &wine_nx_fb_mutex );
    else if (pthread_mutex_trylock( &wine_nx_fb_mutex )) return;
    if (wine_nx_vk_screen && !wine_nx_vk_swapchains &&
        (now || armTicksToNs( armGetSystemTick() - wine_nx_vk_idle_tick ) >= WINE_NX_VK_IDLE_NS))
    {
        wine_nx_vk_screen = 0;
        release = 1;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (release) wine_nx_gl_release_window();
}

/* Each present converts the whole screen, so frames that only move the
 * cursor are held to the display rate. */
#define WINE_NX_CURSOR_FRAME_NS 16666667ull

void wine_nx_fb_present(void)
{
    u64 now = armGetSystemTick();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready && !wine_nx_fb_lock_depth &&
        ((wine_nx_fb_pending_bits && wine_nx_fb_pending_dirty) ||
         (wine_nx_cursor_moved && armTicksToNs( now - wine_nx_fb_last_present ) >= WINE_NX_CURSOR_FRAME_NS)))
    {
        if (!wine_nx_fb_pending_bits)
        {
            u32 stride = 0;

            wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
            wine_nx_fb_pending_stride = (int)(stride / 4);
        }
        if (wine_nx_fb_pending_bits)
        {
            int draw_cur = cursor_effective_visible( wine_nx_cursor_visible );
            if (draw_cur)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 1 );
            framebufferEnd( &wine_nx_fb );
            if (draw_cur)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 0 );
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
            wine_nx_cursor_moved = 0;
            wine_nx_fb_last_present = now;
            __atomic_add_fetch( &wine_nx_fb_frames, 1, __ATOMIC_RELAXED );
        }
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

static void wine_nx_cursor_move( int x, int y )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (x != (int)wine_nx_cursor.x || y != (int)wine_nx_cursor.y)
    {
        pointer_cursor_place( &wine_nx_cursor, x, y );
        if (wine_nx_cursor_visible) wine_nx_cursor_moved = 1;
    }
    x = (int)wine_nx_cursor.x;
    y = (int)wine_nx_cursor.y;
    int visible = cursor_effective_visible( wine_nx_cursor_visible );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, visible );
}

/* The program showed or hid the mouse cursor. Programs that draw their own,
 * like OpenTTD, hide it; the arrow must not be drawn over theirs. */
void wine_nx_cursor_show( int visible )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_cursor_visible != !!visible)
    {
        wine_nx_cursor_visible = !!visible;
        wine_nx_cursor_moved = 1;  /* present the change */
    }
    int x = (int)wine_nx_cursor.x, y = (int)wine_nx_cursor.y;
    int eff = cursor_effective_visible( wine_nx_cursor_visible );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, eff );
}

/* Current software cursor state for direct OpenGL (winnx_opengl.c) and Vulkan
 * (vulkan.c) swapchain overlays. Returns 1 when the arrow should be drawn. */
int wine_nx_cursor_state( int *x, int *y, int *screen_w, int *screen_h )
{
    int vis, cx, cy, w, h;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    vis = cursor_effective_visible( wine_nx_cursor_visible );
    cx = (int)wine_nx_cursor.x;
    cy = (int)wine_nx_cursor.y;
    w = wine_nx_cursor.width > 0 ? wine_nx_cursor.width : 1280;
    h = wine_nx_cursor.height > 0 ? wine_nx_cursor.height : 720;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (!vis) return 0;
    if (x) *x = cx;
    if (y) *y = cy;
    if (screen_w) *screen_w = w;
    if (screen_h) *screen_h = h;
    return 1;
}

/* The floating keyboard (osk.c) draws its labels with the console's own font,
 * which stays mapped for as long as the service is open. */
int wine_nx_osk_font( const void **data, size_t *size )
{
    static int opened;
    PlFontData font;

    if (!opened && R_FAILED( plInitialize( PlServiceType_User ) )) return 0;
    opened = 1;
    if (R_FAILED( plGetSharedFontByType( &font, PlSharedFontType_Standard ) ) || !font.address) return 0;
    *data = font.address;
    *size = font.size;
    return 1;
}

/* The controller's buttons as the floating keyboard reads them. */
static unsigned int osk_buttons( u64 held )
{
    static const struct { u64 button; unsigned int osk; } map[] =
    {
        { HidNpadButton_Up, OSK_UP }, { HidNpadButton_Down, OSK_DOWN },
        { HidNpadButton_Left, OSK_LEFT }, { HidNpadButton_Right, OSK_RIGHT },
        { HidNpadButton_A, OSK_A }, { HidNpadButton_B, OSK_B }, { HidNpadButton_X, OSK_X },
        { HidNpadButton_Y, OSK_Y }, { HidNpadButton_L, OSK_L }, { HidNpadButton_R, OSK_R },
        { HidNpadButton_ZL, OSK_ZL }, { HidNpadButton_ZR, OSK_ZR }, { HidNpadButton_Plus, OSK_PLUS },
        { HidNpadButton_Minus, OSK_MINUS }, { HidNpadButton_StickL, OSK_STICKL },
        { HidNpadButton_StickR, OSK_STICKR },
    };
    unsigned int bits = 0, i;

    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (held & map[i].button) bits |= map[i].osk;
    return bits;
}

/* What the controller held at the last poll, so a keyboard opened by a
 * program (NtUserShowSoftwareKeyboard, or a text field taking focus) does not
 * take the A that clicked the field for a key. */
static unsigned int osk_last_held;

uint64_t wine_nx_osk_clock( void )
{
    return armTicksToNs( armGetSystemTick() );
}

void wine_nx_keyboard_open( void )
{
    if (!wine_nx_osk_visible()) log_line( "[OSK] opened by the program" );
    wine_nx_osk_show( 1, __atomic_load_n( &osk_last_held, __ATOMIC_RELAXED ) );
}

/* Buttons reported by wine_nx_pointer_poll(). */
#define WINE_NX_POINTER_LEFT  0x1
#define WINE_NX_POINTER_RIGHT 0x2

/* The console has no keyboard, so the controller stands in for one. These are
 * the controls that send keys, in the order of the bits in
 * wine_nx_pad_key_state. A and B are the mouse buttons unless given a key.
 * sdmc:/switch/wine/keys.txt overrides the virtual-key codes, one NAME=code
 * line each, and a program's own NAME.keys.txt next to it overrides those, so
 * a game that wants other keys needs no new build. */
enum
{
    WINE_NX_KEY_UP, WINE_NX_KEY_DOWN, WINE_NX_KEY_LEFT, WINE_NX_KEY_RIGHT,
    WINE_NX_KEY_X, WINE_NX_KEY_Y, WINE_NX_KEY_L, WINE_NX_KEY_R,
    WINE_NX_KEY_ZL, WINE_NX_KEY_ZR, WINE_NX_KEY_PLUS, WINE_NX_KEY_MINUS,
    WINE_NX_KEY_STICKL, WINE_NX_KEY_STICKR, WINE_NX_KEY_A, WINE_NX_KEY_B,
    /* Each of the three things that point, for a game that walks with one set
     * of keys and works its menus with another. The left stick sends what the
     * d-pad does until it is given keys of its own. */
    WINE_NX_KEY_LUP, WINE_NX_KEY_LDOWN, WINE_NX_KEY_LLEFT, WINE_NX_KEY_LRIGHT,
    WINE_NX_KEY_RUP, WINE_NX_KEY_RDOWN, WINE_NX_KEY_RLEFT, WINE_NX_KEY_RRIGHT,
    WINE_NX_KEY_TUP, WINE_NX_KEY_TDOWN, WINE_NX_KEY_TLEFT, WINE_NX_KEY_TRIGHT,
    WINE_NX_KEY_COUNT
};

/* What each of them does: move the mouse, or send its four keys. */
enum { WINE_NX_DEVICE_LEFT, WINE_NX_DEVICE_RIGHT, WINE_NX_DEVICE_DPAD, WINE_NX_DEVICE_TOUCH,
       WINE_NX_DEVICE_COUNT };
#define WINE_NX_POINTS  0   /* moves the mouse */
#define WINE_NX_PRESSES 1   /* sends its four keys */
static const char *const wine_nx_device_names[WINE_NX_DEVICE_COUNT] =
    { "LSTICK", "RSTICK", "DPAD", "TOUCH" };
/* The left stick and the d-pad have always sent keys; the others have pointed. */
static unsigned char wine_nx_device_mode[WINE_NX_DEVICE_COUNT] =
    { WINE_NX_PRESSES, WINE_NX_POINTS, WINE_NX_PRESSES, WINE_NX_POINTS };

static const char *const wine_nx_pad_key_names[WINE_NX_KEY_COUNT] =
{
    "UP", "DOWN", "LEFT", "RIGHT", "X", "Y", "L", "R",
    "ZL", "ZR", "PLUS", "MINUS", "STICKL", "STICKR", "A", "B",
    "LUP", "LDOWN", "LLEFT", "LRIGHT",
    "RUP", "RDOWN", "RLEFT", "RRIGHT",
    "TUP", "TDOWN", "TLEFT", "TRIGHT"
};

/* Defaults that suit a game: the d-pad and left stick steer, the triggers
 * accelerate and brake, and the face and shoulder buttons carry what a keyboard
 * usually has under the left hand. */
unsigned short wine_nx_pad_keys[WINE_NX_KEY_COUNT] =
{
    0x26, 0x28, 0x25, 0x27,  /* arrows */
    0x20, 0x46,              /* X space, Y f */
    0x09, 0x10,              /* L tab, R shift */
    0x28, 0x26,              /* ZL down, ZR up */
    0x1b, 0x09,              /* plus escape, minus tab */
    0x11, 0x12,              /* stick presses: control, alt */
    0, 0,                    /* A and B: none, so they click */
    0, 0, 0, 0,              /* the left stick: none, so it steers with the d-pad */
    0x26, 0x28, 0x25, 0x27,  /* the right stick, were it to send keys: arrows */
    0x26, 0x28, 0x25, 0x27,  /* and a finger dragged across the screen */
};

/* Which of those controls are held, read by the display driver's ProcessEvents
 * (dlls/win32u/winnx_drv.c), which turns the changes into key events. Zeroed
 * while a program reads the controller through XInput (below), so it never
 * competes with what the program reads there itself. */
unsigned int wine_nx_pad_key_state;

/* When a program last read the controller through XInput (xinput_unix.c). */
extern u64 wine_nx_xinput_last_poll;

void wine_nx_leave_process( const char *why );

/* One mouse for win32u, in native 1280x720 display coordinates: the right
 * analog stick moves the cursor, A holds the left button and B the right,
 * and a touchscreen contact puts the cursor under the finger with the left
 * button held.  Returns nonzero when the position changed. While the floating
 * keyboard is up (osk.c) the controller works it instead, and a finger on it
 * is not the program's. */
/* Whether the controller also stands in for a keyboard and a mouse while a
 * program is not reading it as a gamepad. Off unless the settings say so
 * ("controller-as-keyboard-and-mouse"): a game gets the XInput controller and
 * nothing else from it, and the touchscreen is the pointer. */
static int wine_nx_pad_emulation;

int wine_nx_input_service_acquire(void)
{
    return R_SUCCEEDED( hidInitialize() );
}

void wine_nx_input_service_release(void)
{
    hidExit();
}

int wine_nx_pointer_poll( int *x, int *y, unsigned int *buttons )
{
    HidTouchScreenState touch = {0};
    HidAnalogStickState stick;
    unsigned int pressed = 0;
    u64 now, held, all_held, xinput_poll;
    int moved, gamepad, leave = 0, keyboard = 0, on_keyboard = 0;
    static int osk_combo;
    static u64 osk_swallowed;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    if (!wine_nx_pointer_ready)
    {
        hidInitializeTouchScreen();
        padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
        padInitializeDefault( &wine_nx_pad );
        wine_nx_pointer_tick = armGetSystemTick();
        wine_nx_pointer_ready = 1;
        if (wine_nx_runtime_verbose)
            log_line( wine_nx_pad_emulation
                      ? "[NXINPUT] pointer ready: touchscreen, right stick cursor, A left button, B right button"
                      : "[NXINPUT] pointer ready: touchscreen; the controller is an XInput gamepad only" );
    }
    padUpdate( &wine_nx_pad );
    now = armGetSystemTick();
    held = all_held = padGetButtons( &wine_nx_pad );
    stick = padGetStickPos( &wine_nx_pad, 1 );
    /* A program reading the controller through XInput gets it whole: no keys,
     * clicks or cursor come from it meanwhile. The touchscreen still points. */
    xinput_poll = __atomic_load_n( &wine_nx_xinput_last_poll, __ATOMIC_RELAXED );
    gamepad = !wine_nx_pad_emulation ||
              (xinput_poll && (xinput_poll >= now || armTicksToNs( now - xinput_poll ) < 1000000000ull));
    moved = 0;
    /* The floating keyboard: Minus and the right stick click open it, and
     * while it is up the buttons, the d-pad and the left stick are its. The
     * buttons held when it goes away stay away from the program until they
     * are let go, so the Minus that closed it does not also press Tab. */
    {
        const u64 combo = HidNpadButton_Minus | HidNpadButton_StickR;
        unsigned int bits = osk_buttons( held );

        if ((held & combo) == combo && !osk_combo && !wine_nx_osk_visible())
        {
            wine_nx_osk_show( 1, bits );
            log_line( "[OSK] opened with Minus and the right stick" );
        }
        osk_combo = (held & combo) == combo;
        __atomic_store_n( &osk_last_held, bits, __ATOMIC_RELAXED );
        if (wine_nx_osk_visible())
        {
            HidAnalogStickState left = padGetStickPos( &wine_nx_pad, 0 );
            int touching = hidGetTouchScreenStates( &touch, 1 ) && touch.count > 0;

            on_keyboard = wine_nx_osk_input( bits, left.x, left.y, touching,
                                             touching ? (int)touch.touches[0].x : 0,
                                             touching ? (int)touch.touches[0].y : 0, armTicksToNs( now ) );
            keyboard = 1;
            osk_swallowed = held;
        }
        else osk_swallowed &= held;
        held &= ~osk_swallowed;
        /* The window compositor draws only when told; the Vulkan and OpenGL
         * presents look for themselves. */
        {
            static unsigned int drawn_generation;
            unsigned int now_generation = wine_nx_osk_generation();

            if (now_generation != drawn_generation)
            {
                drawn_generation = now_generation;
                wine_nx_compositor_redraw();
            }
        }
    }
    if (!on_keyboard && hidGetTouchScreenStates( &touch, 1 ) && touch.count > 0)
    {
        if (wine_nx_device_mode[WINE_NX_DEVICE_TOUCH] == WINE_NX_POINTS)
        {
            int old_x = (int)wine_nx_pointer.x, old_y = (int)wine_nx_pointer.y;

            pointer_cursor_place( &wine_nx_pointer, touch.touches[0].x, touch.touches[0].y );
            moved = (int)wine_nx_pointer.x != old_x || (int)wine_nx_pointer.y != old_y;
            wine_nx_pointer_placed |= moved;
            pressed |= WINE_NX_POINTER_LEFT;
        }
        else
        {
            /* Sending keys: which way the finger has gone from where it went
             * down, far enough that a tap is not a direction. */
            if (!wine_nx_touch_held)
            {
                wine_nx_touch_x = touch.touches[0].x;
                wine_nx_touch_y = touch.touches[0].y;
            }
            wine_nx_touch_dx = (int)touch.touches[0].x - wine_nx_touch_x;
            wine_nx_touch_dy = (int)touch.touches[0].y - wine_nx_touch_y;
            wine_nx_touch_held = 1;
        }
    }
    else
    {
        wine_nx_touch_held = wine_nx_touch_dx = wine_nx_touch_dy = 0;
        if (wine_nx_device_mode[WINE_NX_DEVICE_RIGHT] == WINE_NX_POINTS)
            moved = gamepad ? 0 : pointer_cursor_scaled_step( &wine_nx_pointer, stick.x, stick.y,
                                                       armTicksToNs( now - wine_nx_pointer_tick ), mouse_scale );
    }
    /* The left stick points as well when it is set to, so a game played with
     * the mouse alone has both of them for it. */
    if (!gamepad && !keyboard && wine_nx_device_mode[WINE_NX_DEVICE_LEFT] == WINE_NX_POINTS)
    {
        HidAnalogStickState left = padGetStickPos( &wine_nx_pad, 0 );

        moved |= pointer_cursor_scaled_step( &wine_nx_pointer, left.x, left.y,
                                      armTicksToNs( now - wine_nx_pointer_tick ), mouse_scale );
    }
    /* And the d-pad, which has no tilt to speak of: a direction held is the
     * stick pushed the whole way. */
    if (!gamepad && !keyboard && wine_nx_device_mode[WINE_NX_DEVICE_DPAD] == WINE_NX_POINTS)
    {
        int dpad_x = 0, dpad_y = 0;

        if (held & HidNpadButton_Left) dpad_x -= POINTER_CURSOR_STICK_MAX;
        if (held & HidNpadButton_Right) dpad_x += POINTER_CURSOR_STICK_MAX;
        if (held & HidNpadButton_Down) dpad_y -= POINTER_CURSOR_STICK_MAX;
        if (held & HidNpadButton_Up) dpad_y += POINTER_CURSOR_STICK_MAX;
        if (dpad_x || dpad_y)
            moved |= pointer_cursor_step( &wine_nx_pointer, dpad_x, dpad_y,
                                          armTicksToNs( now - wine_nx_pointer_tick ) );
    }
    wine_nx_pointer_tick = now;
    if (!gamepad && (held & HidNpadButton_A) && !wine_nx_pad_keys[WINE_NX_KEY_A]) pressed |= WINE_NX_POINTER_LEFT;
    if (!gamepad && (held & HidNpadButton_B) && !wine_nx_pad_keys[WINE_NX_KEY_B]) pressed |= WINE_NX_POINTER_RIGHT;
    {
        /* The left stick steers as well as the d-pad, past a dead zone. */
        HidAnalogStickState steer = padGetStickPos( &wine_nx_pad, 0 );
        static const struct { u64 button; int key; } buttons[] =
        {
            { HidNpadButton_X, WINE_NX_KEY_X }, { HidNpadButton_Y, WINE_NX_KEY_Y },
            { HidNpadButton_L, WINE_NX_KEY_L }, { HidNpadButton_R, WINE_NX_KEY_R },
            { HidNpadButton_ZL, WINE_NX_KEY_ZL }, { HidNpadButton_ZR, WINE_NX_KEY_ZR },
            { HidNpadButton_Plus, WINE_NX_KEY_PLUS }, { HidNpadButton_Minus, WINE_NX_KEY_MINUS },
            { HidNpadButton_StickL, WINE_NX_KEY_STICKL }, { HidNpadButton_StickR, WINE_NX_KEY_STICKR },
            /* The d-pad's four are left out when it is moving the mouse. */
            { HidNpadButton_Up, WINE_NX_KEY_UP }, { HidNpadButton_Down, WINE_NX_KEY_DOWN },
            { HidNpadButton_Left, WINE_NX_KEY_LEFT }, { HidNpadButton_Right, WINE_NX_KEY_RIGHT },
            { HidNpadButton_A, WINE_NX_KEY_A }, { HidNpadButton_B, WINE_NX_KEY_B },  /* sent only if given a key */
        };
        unsigned int keys = 0, i;

        for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++)
        {
            if (wine_nx_device_mode[WINE_NX_DEVICE_DPAD] == WINE_NX_POINTS &&
                buttons[i].key >= WINE_NX_KEY_UP && buttons[i].key <= WINE_NX_KEY_RIGHT)
                continue;
            if (held & buttons[i].button) keys |= 1u << buttons[i].key;
        }
        /* The left stick steers with the d-pad unless it was given keys of
         * its own: Halo walks with w, a, s and d and works its menus with the
         * arrows, and one controller has to do both. */
        if (wine_nx_device_mode[WINE_NX_DEVICE_LEFT] == WINE_NX_PRESSES)
        {
            if (steer.y >  12000) keys |= 1u << (wine_nx_pad_keys[WINE_NX_KEY_LUP] ? WINE_NX_KEY_LUP : WINE_NX_KEY_UP);
            if (steer.y < -12000) keys |= 1u << (wine_nx_pad_keys[WINE_NX_KEY_LDOWN] ? WINE_NX_KEY_LDOWN : WINE_NX_KEY_DOWN);
            if (steer.x < -12000) keys |= 1u << (wine_nx_pad_keys[WINE_NX_KEY_LLEFT] ? WINE_NX_KEY_LLEFT : WINE_NX_KEY_LEFT);
            if (steer.x >  12000) keys |= 1u << (wine_nx_pad_keys[WINE_NX_KEY_LRIGHT] ? WINE_NX_KEY_LRIGHT : WINE_NX_KEY_RIGHT);
        }
        if (wine_nx_device_mode[WINE_NX_DEVICE_RIGHT] == WINE_NX_PRESSES)
        {
            if (stick.y >  12000) keys |= 1u << WINE_NX_KEY_RUP;
            if (stick.y < -12000) keys |= 1u << WINE_NX_KEY_RDOWN;
            if (stick.x < -12000) keys |= 1u << WINE_NX_KEY_RLEFT;
            if (stick.x >  12000) keys |= 1u << WINE_NX_KEY_RRIGHT;
        }
        /* A finger held away from where it went down, by more than a tap. */
        if (wine_nx_touch_held)
        {
            if (wine_nx_touch_dy < -WINE_NX_TOUCH_STEP) keys |= 1u << WINE_NX_KEY_TUP;
            if (wine_nx_touch_dy >  WINE_NX_TOUCH_STEP) keys |= 1u << WINE_NX_KEY_TDOWN;
            if (wine_nx_touch_dx < -WINE_NX_TOUCH_STEP) keys |= 1u << WINE_NX_KEY_TLEFT;
            if (wine_nx_touch_dx >  WINE_NX_TOUCH_STEP) keys |= 1u << WINE_NX_KEY_TRIGHT;
        }
        if (gamepad || keyboard) keys = 0;
        __atomic_store_n( &wine_nx_pad_key_state, keys, __ATOMIC_RELAXED );
    }
    *x = (int)wine_nx_pointer.x;
    *y = (int)wine_nx_pointer.y;
    *buttons = pressed;
    pointer_buttons_update( &wine_nx_pointer_buttons, pressed );
    wine_nx_pointer_moved |= moved;
    /* + and - held together close the program, whether or not it still draws:
     * this poll runs on the display driver's thread, outside it. */
    {
        static u64 chord_since;
        leave = quit_chord_held( all_held, now, &chord_since );
    }
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    if (leave) wine_nx_request_quit( "+ and - held" );

    wine_nx_cursor_move( *x, *y );
    return moved;
}

/* Hand over what the polls saw since the previous take: the position, whether
 * it changed, the buttons held now, and those pressed or released in between.
 * The display driver polls from a background thread, which has no TEB and
 * must not call into Wine, and delivers the input from a Wine thread. */
/* The movement the stick has made since the last call, in whole pixels. */
int wine_nx_pointer_take_motion( int *dx, int *dy )
{
    int any;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    any = pointer_cursor_take_motion( &wine_nx_pointer, dx, dy );
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    return any;
}

/* Whether a touch pointed at a place since the last call. */
int wine_nx_pointer_take_placed( void )
{
    int placed;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    placed = wine_nx_pointer_placed;
    wine_nx_pointer_placed = 0;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    return placed;
}

int wine_nx_pointer_take( int *x, int *y, unsigned int *buttons, unsigned int *pressed, unsigned int *released )
{
    struct pointer_buttons taken;
    int moved;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    *x = wine_nx_pointer_sent_x = (int)wine_nx_pointer.x;
    *y = wine_nx_pointer_sent_y = (int)wine_nx_pointer.y;
    taken = pointer_buttons_take( &wine_nx_pointer_buttons );
    moved = wine_nx_pointer_moved;
    wine_nx_pointer_moved = 0;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );

    *buttons = taken.held;
    *pressed = taken.pressed;
    *released = taken.released;
    return moved;
}

/* Follow a position set by the application (SetCursorPos), keeping the stick
 * motion Wine has not been handed yet (pointer_cursor_warp). */
void wine_nx_pointer_set_pos( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    wine_nx_pointer_moved = pointer_cursor_warp( &wine_nx_pointer, wine_nx_pointer_sent_x,
                                                 wine_nx_pointer_sent_y, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

/* The cursor is where the server put it rather than where the stick pushed:
 * clipped to the screen, or held still for a program that took the mouse for
 * itself. The arrow goes there, and nothing is lost by it -- the movement has
 * been sent already, and what is left of it waits in the pointer's own count,
 * not in where the arrow happens to be. */
void wine_nx_pointer_follow( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    pointer_cursor_place( &wine_nx_pointer, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

static int call_pe_entry_point( void *entry )
{
    extern void wine_nx_set_active_pe_teb( TEB *teb );
    uintptr_t ret;
    uintptr_t teb = (uintptr_t)NtCurrentTeb();

    wine_nx_set_active_pe_teb( (TEB *)teb );
    __asm__ volatile(
        "mov x16, %[entry]\n\t"
        "mov x17, %[teb]\n\t"
        "mov x20, x18\n\t"
        "mov x18, x17\n\t"
        "blr x16\n\t"
        "mov x18, x20\n\t"
        "mov %[ret], x0\n\t"
        : [ret] "=r"(ret)
        : [entry] "r"(entry), [teb] "r"(teb)
        : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
          "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x20",
          "x30", "memory", "cc" );

    return (int)ret;
}

#ifdef __SWITCH2__
static void clear_engine_unlock(void);
#endif
static void park_forever(void)
{
#ifdef __SWITCH2__
    clear_engine_unlock();
    nx_cpu_stop(1);
#endif
    log_line( "[EXIT] parked after runtime handoff; close from HOME" );
    for (;;) svcSleepThread( 1000000000LL );
}

static void trim_line( char *line )
{
    size_t len = strlen( line );

    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                   line[len - 1] == ' ' || line[len - 1] == '\t'))
        line[--len] = 0;
}

/* The program's standard output and error are files (see
 * runtime_open_std_file). NtWriteFile hands every write to them to
 * wine_nx_runtime_std_write, which copies it into this log line by line. */
struct std_stream
{
    const char *path;
    const char *tag;
    struct std_stream_lines lines;
};

static struct std_stream std_streams[] =
{
    { .path = RUNTIME_LOGS "/stdout.txt", .tag = "STDOUT" },
    { .path = RUNTIME_LOGS "/stderr.txt", .tag = "STDERR" },
};
static pthread_mutex_t std_stream_mutex = PTHREAD_MUTEX_INITIALIZER;

#define STD_STREAM_LOG_LINES 2000
#define STD_STREAM_IDLE_TICKS 5  /* flusher ticks (1 s) before a partial line is shown */

static void std_stream_log( void *ctx, const char *line )
{
    struct std_stream *stream = ctx;

    if (stream->lines.lines < STD_STREAM_LOG_LINES) log_line( "[%s] %s", stream->tag, line );
    else if (stream->lines.lines == STD_STREAM_LOG_LINES)
        log_line( "[%s] (further output only in %s)", stream->tag, stream->path );
}

/* stream: 1 standard output, 2 standard error (horizon_mark_std_stream). */
void wine_nx_runtime_std_write( int stream, const char *data, size_t size )
{
    struct std_stream *target;

    if (stream < 1 || stream > 2) return;
    target = &std_streams[stream - 1];
    pthread_mutex_lock( &std_stream_mutex );
    std_stream_lines_feed( &target->lines, data, size, std_stream_log, target );
    pthread_mutex_unlock( &std_stream_mutex );
}

static void runtime_tick_std_streams(void)
{
    unsigned int i;

    if (pthread_mutex_trylock( &std_stream_mutex )) return;
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
        std_stream_lines_tick( &std_streams[i].lines, STD_STREAM_IDLE_TICKS, std_stream_log, &std_streams[i] );
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Called from NtTerminateProcess before the final lifecycle report. */
void wine_nx_runtime_dump_std_streams(void)
{
    unsigned int i;

    pthread_mutex_lock( &std_stream_mutex );
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
    {
        struct std_stream *stream = &std_streams[i];
        struct stat st;
        int rc;

        std_stream_lines_emit( &stream->lines, std_stream_log, stream );
        /* Plain stat() of a file still open for writing fails (EIO in console-3);
         * record the file system's result code and the fallback Wine now uses. */
        errno = 0;
        rc = stat( stream->path, &st );
        log_line( "[STDIO] %s bytes=%llu lines=%u; stat while open: rc=%d errno=%d fs=0x%x; open-file stat=%d",
                  stream->tag, stream->lines.bytes, stream->lines.lines, rc, errno,
                  rc ? (unsigned int)fsdevGetLastResult() : 0, horizon_stat_open_file( stream->path, &st ) );
    }
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Present only in runtimes linked with the Box64 interpreter. */
extern ULONGLONG wine_nx_box64_executed_total __attribute__((weak));
extern ULONGLONG wine_nx_box64_runs_total __attribute__((weak));

/* Guest instruction throughput since the previous report. */
static void runtime_report_interpreter(void)
{
    static ULONGLONG last_executed, last_runs;
    static u64 last_tick;
    ULONGLONG executed, runs;
    u64 now = armGetSystemTick();
    double seconds;

    if (!wine_nx_runtime_verbose)
    {
        /* Report progress every 10 seconds, or a heartbeat every 30 when idle. */
        extern unsigned int wine_nx_file_reads __attribute__((weak));
        extern unsigned long long wine_nx_file_read_100ns __attribute__((weak));
        extern unsigned int wine_nx_syscalls __attribute__((weak));
        extern unsigned int wine_nx_audio_underruns __attribute__((weak));
        extern unsigned int wine_nx_sd_reads, wine_nx_sd_hits;
        extern unsigned long long wine_nx_sd_read_ns, wine_nx_sd_bytes;
        extern unsigned int wine_nx_sd_writes, wine_nx_sd_writes_held;
        extern unsigned long long wine_nx_sd_write_ns;
        extern unsigned int wine_nx_sd_stats, wine_nx_sd_stat_hits, wine_nx_sd_flush_jump, wine_nx_sd_flush_path,
                            wine_nx_sd_flush_end, wine_nx_sd_flush_close, wine_nx_sd_flush_timer;
        extern unsigned long long wine_nx_file_read_bytes __attribute__((weak));
        extern unsigned int wine_nx_sd_cache_mb( void );
        extern unsigned int wine_nx_usb_reads __attribute__((weak));
        extern unsigned int wine_nx_usb_sectors __attribute__((weak));
        extern unsigned int wine_nx_usb_cache_hits __attribute__((weak));
        extern unsigned int wine_nx_usb_failures __attribute__((weak));
        extern unsigned long long wine_nx_usb_read_ns __attribute__((weak));
        extern unsigned int wine_nx_gl_swaps __attribute__((weak)), wine_nx_gl_calls __attribute__((weak));
        extern unsigned int wine_nx_vk_presents __attribute__((weak));
        extern unsigned int wine_nx_gl_persistent_failures __attribute__((weak));
        extern unsigned long long wine_nx_gl_swap_time __attribute__((weak)), wine_nx_gl_call_time __attribute__((weak));
        extern unsigned long long wine_nx_gl_copy_bytes __attribute__((weak));
        extern void wine_nx_gl_profile( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_fence_wait_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_tex_direct __attribute__((weak)), wine_nx_nouveau_tex_staging __attribute__((weak));
        extern unsigned int wine_nx_nouveau_buf_readback __attribute__((weak)), wine_nx_nouveau_fence_waits __attribute__((weak));
        extern unsigned int wine_nx_nouveau_pinned_buffers __attribute__((weak));
        extern unsigned int wine_nx_nouveau_wrap_result __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_new __attribute__((weak)), wine_nx_nouveau_bo_reused __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_evicted __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_bo_new_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_cache_cleans __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_ns __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_bytes __attribute__((weak));
        extern unsigned int wine_nx_gl_explicit_flushes __attribute__((weak));
        extern int wine_nx_gl_pinned_memory __attribute__((weak));
        extern unsigned int wine_nx_syscall_counts[] __attribute__((weak));
        static unsigned int calls, last_reads = ~0u, last_frames = ~0u;
        static unsigned int last_usb_reads = ~0u, last_usb_hits = ~0u;
        static u64 start;
        unsigned int reads = &wine_nx_file_reads ? __atomic_load_n( &wine_nx_file_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_reads = &wine_nx_usb_reads ?
                                 __atomic_load_n( &wine_nx_usb_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_hits = &wine_nx_usb_cache_hits ?
                                __atomic_load_n( &wine_nx_usb_cache_hits, __ATOMIC_RELAXED ) : 0;
        unsigned int gl_frames = &wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0;
        unsigned int frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) + gl_frames +
                              wine_nx_compositor_frames_fast() +
                              (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
        unsigned long long read_ms = &wine_nx_file_read_100ns
                                     ? __atomic_load_n( &wine_nx_file_read_100ns, __ATOMIC_RELAXED ) / 10000 : 0;
        unsigned int syscalls = &wine_nx_syscalls ? __atomic_load_n( &wine_nx_syscalls, __ATOMIC_RELAXED ) : 0;
        char native[384] = "", gl[512] = "", audio[32] = "", systop[64] = "", usb[128] = "";

        if (!start) start = now;
        if (++calls % 2) return;
        if (reads == last_reads && frames == last_frames && usb_reads == last_usb_reads &&
            usb_hits == last_usb_hits && calls % 6) return;
        last_reads = reads;
        last_frames = frames;
        last_usb_reads = usb_reads;
        last_usb_hits = usb_hits;
        /* The three system calls made most since the last line, as id:calls: a
         * program's busy loop shows here without verbose traces. */
        if (wine_nx_syscall_counts)
        {
            static unsigned int last_counts[0x2000];
            unsigned int best_id[3] = {0}, best_n[3] = {0}, id, k, j;
            int len;

            for (id = 0; id < 0x2000; id++)
            {
                unsigned int count = __atomic_load_n( &wine_nx_syscall_counts[id], __ATOMIC_RELAXED );
                unsigned int n = count - last_counts[id];

                last_counts[id] = count;
                for (k = 0; k < 3; k++)
                {
                    if (n <= best_n[k]) continue;
                    for (j = 2; j > k; j--)
                    {
                        best_n[j] = best_n[j - 1];
                        best_id[j] = best_id[j - 1];
                    }
                    best_n[k] = n;
                    best_id[k] = id;
                    break;
                }
            }
            len = snprintf( systop, sizeof(systop), " sys_top=" );
            for (k = 0; k < 3 && best_n[k] && len > 0 && len < (int)sizeof(systop); k++)
                len += snprintf( systop + len, sizeof(systop) - len, "%s%x:%u", k ? "," : "", best_id[k], best_n[k] );
            if (!best_n[0]) systop[0] = 0;
        }
#ifdef WINE_NX_BOX64_DYNAREC
        {
            extern unsigned long long wine_nx_box64_native_entries;
            extern unsigned int wine_nx_box64_block_tests;
            extern unsigned int wine_nx_box64_invalidations, wine_nx_box64_marked_lookups;
            extern unsigned int wine_nx_box64_callret_clean, wine_nx_box64_callret_dirty;
            extern unsigned int wine_nx_box64_translator_locks, wine_nx_box64_inline_unix_calls;
            extern uint64_t wine_nx_box64_dynarec_bytes, wine_nx_box64_arena_bytes;
            extern uint64_t wine_nx_box64_code_translated;
            extern unsigned int wine_nx_box64_purges, wine_nx_box64_purged_blocks;
            extern unsigned long long wine_nx_box64_purged_bytes, wine_nx_box64_purge_ns;
            /* code_mb is the translated code held now over the code memory the
             * kernel gave, and code_all_mb every byte ever translated: apart
             * they say how much of an arena is blocks the run still uses and
             * how much passed through it. */
            snprintf( native, sizeof(native), " native_entries=%llu block_tests=%u invalidations=%u marked_lookups=%u"
                      " callret_clean=%u callret_dirty=%u translator_locks=%u inline_unix=%u code_mb=%llu/%llu"
                      " code_all_mb=%llu purged=%u/%u/%lluMB/%llums",
                      __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_block_tests, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_invalidations, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_marked_lookups, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_clean, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_dirty, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_translator_locks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_inline_unix_calls, __ATOMIC_RELAXED ),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) >> 20),
                      (unsigned long long)(wine_nx_box64_arena_bytes >> 20),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_code_translated, __ATOMIC_RELAXED ) >> 20),
                      /* purges, the blocks they gave back, those blocks' size and the time spent */
                      __atomic_load_n( &wine_nx_box64_purges, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_blocks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_bytes, __ATOMIC_RELAXED ) >> 20,
                      __atomic_load_n( &wine_nx_box64_purge_ns, __ATOMIC_RELAXED ) / 1000000 );
        }
#endif
        /* OpenGL: frames swapped and the time in eglSwapBuffers, calls into opengl32's unix
         * side and their time, megabytes copied to 32-bit buffer mappings, persistent
         * mappings refused, whether pinned memory works (1), was refused (-1) or is not
         * needed because a 32-bit address space keeps every mapping below 4 GB (2),
         * and the slowest opengl32 functions of the last 10 seconds. */
        if (gl_frames || (&wine_nx_gl_calls && wine_nx_gl_calls))
        {
            int len = snprintf( gl, sizeof(gl), " gl_frames=%u swap_ms=%llu gl_calls=%u gl_ms=%llu copy_mb=%llu persistent_fail=%u pinned=%d",
                                gl_frames, __atomic_load_n( &wine_nx_gl_swap_time, __ATOMIC_RELAXED ) / 10000,
                                __atomic_load_n( &wine_nx_gl_calls, __ATOMIC_RELAXED ),
                                __atomic_load_n( &wine_nx_gl_call_time, __ATOMIC_RELAXED ) / 10000,
                                (&wine_nx_gl_copy_bytes ? __atomic_load_n( &wine_nx_gl_copy_bytes, __ATOMIC_RELAXED ) : 0) >> 20,
                                &wine_nx_gl_persistent_failures ? wine_nx_gl_persistent_failures : 0,
                                &wine_nx_gl_pinned_memory ? wine_nx_gl_pinned_memory : 0 );
            /* Mesa's nouveau: texture transfers mapped in place or through staging
             * buffers, buffer reads through a GPU copy, waits for the GPU with their
             * time, pinned buffers created and nvservices' last refusal to pin. */
            if (&wine_nx_nouveau_tex_direct && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " tex_direct=%u tex_staging=%u buf_readback=%u fence_waits=%u fence_ms=%llu pinned_bufs=%u pin_rc=%#x",
                                 wine_nx_nouveau_tex_direct, wine_nx_nouveau_tex_staging,
                                 wine_nx_nouveau_buf_readback, wine_nx_nouveau_fence_waits,
                                 wine_nx_nouveau_fence_wait_ns / 1000000,
                                 &wine_nx_nouveau_pinned_buffers ? wine_nx_nouveau_pinned_buffers : 0,
                                 &wine_nx_nouveau_wrap_result ? wine_nx_nouveau_wrap_result : 0 );
            /* Buffer objects created for the GPU, taken from the reuse cache instead,
             * destroyed to make room in it, and the time creating them (each costs a
             * heap block and nvservices calls). */
            if (&wine_nx_nouveau_bo_new && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " bo_new=%u bo_reuse=%u bo_evict=%u bo_ms=%llu pin_cached=%d cleans=%u clean_ms=%llu clean_mb=%llu range_flushes=%u",
                                 wine_nx_nouveau_bo_new, wine_nx_nouveau_bo_reused,
                                 &wine_nx_nouveau_bo_evicted ? wine_nx_nouveau_bo_evicted : 0,
                                 wine_nx_nouveau_bo_new_ns / 1000000,
                                 &wine_nx_nouveau_pin_cached ? wine_nx_nouveau_pin_cached : 0,
                                 &wine_nx_nouveau_cache_cleans ? wine_nx_nouveau_cache_cleans : 0,
                                 &wine_nx_nouveau_cache_clean_ns ? wine_nx_nouveau_cache_clean_ns / 1000000 : 0,
                                 &wine_nx_nouveau_cache_clean_bytes ? wine_nx_nouveau_cache_clean_bytes / (1024 * 1024) : 0,
                                 &wine_nx_gl_explicit_flushes ? wine_nx_gl_explicit_flushes : 0 );
            if (&wine_nx_gl_profile && len > 0 && len < (int)sizeof(gl)) wine_nx_gl_profile( gl + len, sizeof(gl) - len );
        }
        /* Gaps in playback: audout ran out of queued frames. */
        if (&wine_nx_audio_underruns && wine_nx_audio_underruns)
            snprintf( audio, sizeof(audio), " audio_under=%u",
                      __atomic_load_n( &wine_nx_audio_underruns, __ATOMIC_RELAXED ) );
        if (usb_reads || usb_hits)
            snprintf( usb, sizeof(usb), " usb_reads=%u usb_sectors=%u usb_ms=%llu usb_hits=%u usb_fail=%u",
                      usb_reads,
                      &wine_nx_usb_sectors ? __atomic_load_n( &wine_nx_usb_sectors, __ATOMIC_RELAXED ) : 0,
                      &wine_nx_usb_read_ns ?
                          __atomic_load_n( &wine_nx_usb_read_ns, __ATOMIC_RELAXED ) / 1000000 : 0,
                      usb_hits,
                      &wine_nx_usb_failures ?
                          __atomic_load_n( &wine_nx_usb_failures, __ATOMIC_RELAXED ) : 0 );
        /* The libnx heap backs everything: Wine's guest memory, the GPU's
         * buffers and translated code. Under a 32-bit address space it is only
         * the heap region (1 GiB, or 2 GiB without the alias region). Free is
         * what malloc holds unused plus what it has not taken from the heap. */
#ifdef __SWITCH2__
        unsigned long long heap_free = heapGetFreeSize();
        unsigned long long heap_size = heapGetTotalSize();
        unsigned long long heap_used = heap_size > heap_free ? heap_size - heap_free : 0;
#else
        struct mallinfo heap = mallinfo();
        extern char *fake_heap_start, *fake_heap_end;
        unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
        unsigned long long heap_free = heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0);
        unsigned long long heap_used = heap.uordblks;
#endif

        /* read_mb is what the program asked for and sd_mb what the card gave:
         * apart they say whether a run is reading a lot or reading the same
         * bytes again, which the request counts alone cannot. cache_mb is what
         * the cache holds, which follows the heap the game leaves free. */
        log_line( "[PROGRESS] %llus reads=%u read_ms=%llu read_mb=%llu sd_reads=%u sd_ms=%llu sd_mb=%llu "
                  "sd_writes=%u sd_write_ms=%llu writes_held=%u sd_stats=%u stat_hits=%u flushes=%u/%u/%u/%u/%u "
                  "cache_hits=%u cache_mb=%u syscalls=%u "
                  "frames=%u heap_used_mb=%llu heap_free_mb=%llu%s%s%s%s%s",
                  (unsigned long long)(armTicksToNs( now - start ) / 1000000000ull), reads, read_ms,
                  &wine_nx_file_read_bytes
                      ? __atomic_load_n( &wine_nx_file_read_bytes, __ATOMIC_RELAXED ) >> 20 : 0,
                  __atomic_load_n( &wine_nx_sd_reads, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_read_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_bytes, __ATOMIC_RELAXED ) >> 20,
                  __atomic_load_n( &wine_nx_sd_writes, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_write_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_writes_held, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stats, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stat_hits, __ATOMIC_RELAXED ),
                  wine_nx_sd_flush_jump, wine_nx_sd_flush_path, wine_nx_sd_flush_end,
                  wine_nx_sd_flush_close, wine_nx_sd_flush_timer,
                  __atomic_load_n( &wine_nx_sd_hits, __ATOMIC_RELAXED ), wine_nx_sd_cache_mb(), syscalls, frames,
                  heap_used >> 20, heap_free >> 20, systop, native, gl, audio, usb );
        {
            extern void wine_nx_thread_report( void );
            extern void horizon_memory_pool_stats( char *buffer, size_t size );
            char pool_stats[256];
            horizon_memory_pool_stats( pool_stats, sizeof(pool_stats) );
            if (pool_stats[0]) log_line( "%s", pool_stats );
            {
                extern void horizon_memory_account( char *buffer, size_t size );

#ifdef __SWITCH2__
                if (__atomic_load_n( &limit_ue_pipelines, __ATOMIC_ACQUIRE ))
                    log_line( "[VKPSO-LIMIT] waits=%u", __atomic_load_n( &pipeline_waits, __ATOMIC_RELAXED ) );
#endif
                horizon_memory_account( pool_stats, sizeof(pool_stats) );
                if (pool_stats[0]) log_line( "%s", pool_stats );
            }
            wine_nx_thread_report();
        }
        return;
    }

#ifdef WINE_NX_BOX64_DYNAREC
    {
        extern unsigned long long wine_nx_box64_native_entries;
        extern uint64_t wine_nx_box64_dynarec_bytes;
        static unsigned long long last_entries = ~0ull;
        unsigned long long entries = __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED );

        /* Nothing to report in the launcher or once the program has parked. */
        if (entries != last_entries)
            log_line( "[DYNAREC] native_entries=%llu emitted_bytes=%llu", entries,
                      (unsigned long long)__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) );
        last_entries = entries;
    }
#endif
    if (!&wine_nx_box64_executed_total || !&wine_nx_box64_runs_total) return;
    executed = __atomic_load_n( &wine_nx_box64_executed_total, __ATOMIC_RELAXED );
    runs = __atomic_load_n( &wine_nx_box64_runs_total, __ATOMIC_RELAXED );
    if (last_tick && executed != last_executed)
    {
        seconds = armTicksToNs( now - last_tick ) / 1e9;
        log_line( "[BOX64] instructions=%llu (%.2fM/s) runs=%llu (%.0f/s)",
                  (unsigned long long)executed, (executed - last_executed) / seconds / 1e6,
                  (unsigned long long)runs, (runs - last_runs) / seconds );
    }
    last_executed = executed;
    last_runs = runs;
    last_tick = now;
}

/* Horizon gives this application one process, so a Windows program cannot be
 * given a child. What a game's launcher wants, though, is to be replaced: it
 * asks for the game and ends. The request is remembered here, and a program
 * that ends by itself without having drawn a frame of its own is followed by
 * the one it asked for, with the launcher's settings. While it has drawn
 * nothing the request is answered as taken (the caller gets real objects that
 * stand for a program already over, so waiting for it returns); a game that
 * is already drawing and asks for a helper is refused as before. */
#define CHAIN_FILE WINE_NX_RUNTIME_ROOT "/run-next-chain.txt"
#define RUN_NEXT_FILE WINE_NX_RUNTIME_ROOT "/run-next.txt"
#define CHAIN_DEPTH_MAX 3
static pthread_mutex_t chain_mutex = PTHREAD_MUTEX_INITIALIZER;
static char chain_child[512];          /* the program asked for, as the runtime names files */
static char chain_child_args[768];     /* what followed its name on the command line */
static char chain_owner[512];          /* whose settings this program runs with, when chained */
static char chain_args[768];           /* the arguments it was chained with */
static char chain_target[512];         /* the program running now */
static unsigned int chain_depth;
#ifdef __SWITCH2__
static int chain_restart_queued;
#endif
static char shipping_owner[512];

static const char *profile_target( const char *target )
{
    return shipping_owner[0] && !strcmp( target, chain_target ) ? shipping_owner : target;
}

int wine_nx_note_child_program( const char *unix_name, const WCHAR *command, unsigned int chars )
{
    int taken, same;

    char args[sizeof(chain_child_args)] = "";
    unsigned int i = 0, n = 0;
    int quoted = 0;

    if (!unix_name || !unix_name[0] || unix_name[1] == ':' || strlen( unix_name ) >= sizeof(chain_child)) return 0;
#ifdef __SWITCH2__
    /* A service needs a live process. Never enqueue the packaged helper
     * as the next foreground application or report a completed child. */
    static const char service[] = "steamworks-local/valve-client/bin/SteamService.exe";
    size_t length = strlen( unix_name ), suffix = sizeof(service) - 1;
    if (length >= suffix && (length == suffix || unix_name[length - suffix - 1] == '/') &&
        !strcasecmp( unix_name + length - suffix, service ))
    {
        log_line( "[STEAM SERVICE] concurrent child requested, process host unavailable" );
        return -1;
    }
    /* A crash reporter is a concurrent helper. Running it after the game
     * has exited loses its parent and can displace a real launcher target.
     * Use the ordinary completed-child handles without scheduling a chain. */
    const char *child_leaf = strrchr(unix_name,'/');
    child_leaf = child_leaf ? child_leaf+1 : unix_name;
    if (!strcasecmp(child_leaf,"crashpad_handler_64.exe") || !strcasecmp(child_leaf,"crashpad_handler.exe"))
    {
        log_line("[CHAIN] skipped concurrent helper %s",child_leaf);
        return 1;
    }
#endif
    /* Past the program's own name, quoted or not, are its arguments. Text that
     * is not plain is not carried over rather than carried over wrongly. */
    for (; command && i < chars && (quoted || (command[i] != ' ' && command[i] != '\t')); i++)
        if (command[i] == '"') quoted = !quoted;
    while (command && i < chars && (command[i] == ' ' || command[i] == '\t')) i++;
    for (; command && i < chars; i++)
    {
        if (command[i] < 0x20 || command[i] > 0x7e || n + 1 >= sizeof(args)) { n = 0; break; }
        args[n++] = (char)command[i];
    }
    args[n] = 0;
    pthread_mutex_lock( &chain_mutex );
    same = !strcasecmp( unix_name, chain_target );
    taken = !same && chain_depth < CHAIN_DEPTH_MAX && !startup_successful_presents();
#ifdef __SWITCH2__
    /* A startup dialog may relaunch its executable in another mode. Allow
     * one such handoff, with representable arguments, before rendering. */
    if (same && !chain_depth && args[0] && !quoted && !startup_successful_presents() &&
        strlen( unix_name ) + n + 4 < 1024) taken = 1;
    if (chain_restart_queued) taken = 0;
#endif
    if (taken)
    {
        memcpy( chain_child, unix_name, strlen( unix_name ) + 1 );
        memcpy( chain_child_args, args, n + 1 );
    }
    pthread_mutex_unlock( &chain_mutex );
    log_line( "[CHAIN] %s %s args=%u depth=%u %s", same ? "restart" : "child", unix_name,
              n, chain_depth, taken ? "accepted pending exit" : "refused" );
    return taken;
}

/* The program whose settings apply: the launcher's, for a program it started. */
static const char *settings_owner( const char *target )
{
    return chain_owner[0] && !strcmp( target, chain_target ) ? chain_owner : profile_target( target );
}

/* A file of one line, replacing what was there. */
static int write_line( const char *path, const char *text )
{
    FILE *file = fopen( path, "w" );
    int ok;

    if (!file) return 0;
    ok = fprintf( file, "%s\n", text ) > 0;
    return !fclose( file ) && ok;
}

/* Commit the launch target last. Both files are consumed once at startup. */
static int queue_chain_locked(void)
{
    char line[sizeof(chain_owner) + sizeof(chain_child_args) + 16];

    snprintf( line, sizeof(line), "%u\t%s\t%s", chain_depth + 1,
              chain_owner[0] ? chain_owner : profile_target( chain_target ), chain_child_args );
    if (write_line( CHAIN_FILE, line ) && write_line( RUN_NEXT_FILE, chain_child )) return 1;
    remove( CHAIN_FILE );
    return 0;
}

#ifdef __SWITCH2__
/* A worker may exit while the main thread is waiting on it. Save a clean
 * self-restart before parking so it also survives a host-process exit. */
static void queue_self_restart(void)
{
    extern unsigned int wine_nx_program_exited, wine_nx_program_exit_code;

    if (!__atomic_load_n( &wine_nx_program_exited, __ATOMIC_ACQUIRE ) ||
        wine_nx_program_exit_code || manual_quit() || startup_successful_presents()) return;
    pthread_mutex_lock( &chain_mutex );
    if (!chain_restart_queued && !chain_depth && chain_child_args[0] &&
        !strcasecmp( chain_child, chain_target ) && !access( chain_child, F_OK ))
    {
        if (!access( RUN_NEXT_FILE, F_OK ) || errno != ENOENT)
            log_line( "[CHAIN] leaving existing or inaccessible launch request alone" );
        else
        {
            chain_restart_queued = queue_chain_locked();
            log_line( "[CHAIN] self-restart %s", chain_restart_queued ? "queued for next launch" : "write failed" );
            if (chain_restart_queued) wine_nx_sd_cache_flush();
        }
    }
    pthread_mutex_unlock( &chain_mutex );
}
#endif

static int read_first_line( const char *path, char *line, size_t size )
{
    FILE *file = fopen( path, "r" );

    if (!file) return 0;
    if (!fgets( line, size, file ))
    {
        fclose( file );
        return 0;
    }
    fclose( file );
    trim_line( line );
    return line[0] != 0;
}

static int read_bool_file( const char *path )
{
    char line[32];

    if (!read_first_line( path, line, sizeof(line) )) return 0;
    return !strcmp( line, "1" ) || !strcasecmp( line, "true" ) ||
           !strcasecmp( line, "yes" ) || !strcasecmp( line, "run" );
}

static struct wine_nx_config runtime_config;
static int runtime_config_moved;  /* a setting was found in the file it used to be */
/* Read at the start, wanted on the way out, when the card may be busy. */
static int runtime_loader_anyway, runtime_reopen_launcher, runtime_dxvk_on_add;

/* A setting, with the file it used to be for a card written by an earlier
 * build. The file is read only when the settings file has nothing to say, and
 * what it said is written into the settings file and the file itself taken
 * away: a card is moved over once and is tidy afterwards. A name here says
 * what it turns on, where half the files said what they turned off, so `flip`
 * marks the ones whose answer is the other way round. */
static int config_bool( const char *key, int fallback, const char *was, int flip )
{
    char path[512];

    if (wine_nx_config_find( &runtime_config, key ) >= 0)
        return wine_nx_config_bool( &runtime_config, key, fallback );
    snprintf( path, sizeof(path), "%s/%s", RUNTIME_DIR, was );
    if (!access( path, F_OK ))
    {
        int value = read_bool_file( path );

        if (flip) value = !value;
        wine_nx_config_set_bool( &runtime_config, key, value );
        runtime_config_moved = 1;
        remove( path );
        log_line( "[CONFIG] %s moved into settings.json as %s: %s", was, key, value ? "true" : "false" );
        return value;
    }
    wine_nx_config_set_bool( &runtime_config, key, fallback );
    return fallback;
}

/* switch/wine/keys.txt: one NAME=code line for each control whose key should
 * differ from the default, where code is a Windows virtual-key code, decimal or
 * 0x-prefixed. Unknown names and malformed lines are reported and skipped, so a
 * typo costs one control rather than the file. */
static void read_key_map( const char *path )
{
    char line[80];
    FILE *file = fopen( path, "r" );
    unsigned int changed = 0;

    if (!file) return;
    while (fgets( line, sizeof(line), file ))
    {
        char *equals, *name = line, *value;
        unsigned int i;
        int c;

        /* Drop the rest of a line longer than the buffer: the tail of a long
         * comment must not be read as a control. */
        if (!strchr( line, '\n' ) && !feof( file ))
            while ((c = fgetc( file )) != EOF && c != '\n') {}
        trim_line( line );
        if (!line[0] || line[0] == '#') continue;
        if (!(equals = strchr( line, '=' )))
        {
            log_line( "[NXINPUT] %s: no '=' in '%s'", path, line );
            continue;
        }
        *equals = 0;
        value = equals + 1;
        while (*name == ' ') name++;
        while (*value == ' ') value++;
        /* The three that point say what they do rather than which key they
         * are: LSTICK=mouse, RSTICK=keys. */
        for (i = 0; i < WINE_NX_DEVICE_COUNT; i++)
            if (!strcasecmp( name, wine_nx_device_names[i] ))
            {
                if (!strcasecmp( value, "mouse" )) wine_nx_device_mode[i] = WINE_NX_POINTS;
                else if (!strcasecmp( value, "keys" )) wine_nx_device_mode[i] = WINE_NX_PRESSES;
                else
                {
                    log_line( "[NXINPUT] %s: %s is mouse or keys, not '%s'", path, name, value );
                    break;
                }
                changed++;
                break;
            }
        if (i < WINE_NX_DEVICE_COUNT) continue;
        for (i = 0; i < WINE_NX_KEY_COUNT; i++)
            if (!strcasecmp( name, wine_nx_pad_key_names[i] ))
            {
                wine_nx_pad_keys[i] = (unsigned short)strtoul( value, NULL, 0 );
                changed++;
                break;
            }
        if (i == WINE_NX_KEY_COUNT) log_line( "[NXINPUT] %s: unknown control '%s'", path, name );
    }
    fclose( file );
    log_line( "[NXINPUT] %s: %u controls remapped", path, changed );
}

static unsigned int close_handle_object( HANDLE handle )
{
    unsigned int status;

    SERVER_START_REQ( close_handle )
    {
        req->handle = wine_server_obj_handle( handle );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_init_process_done( BOOL *suspend )
{
    unsigned int status;
    struct teb_data *teb_data = get_teb_data( get_thread_data() );

    teb_data->syscall_table = KeServiceDescriptorTable;
    teb_data->syscall_trace = FALSE;
    horizon_pin_current_thread( 0 );

    SERVER_START_REQ( init_process_done )
    {
        req->teb = wine_server_client_ptr( NtCurrentTeb() );
        req->peb = wine_server_client_ptr( NtCurrentTeb()->Peb );
        status = wine_server_call( req );
        if (suspend) *suspend = !status && reply->suspend;
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_open_exe( const char *path, HANDLE *handle )
{
    OBJECT_ATTRIBUTES attr;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    return open_unix_file( handle, path, FILE_READ_DATA | SYNCHRONIZE, &attr,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0 );
}

static int file_exists( const char *path )
{
    struct stat st;

    return !stat( path, &st ) && S_ISREG( st.st_mode );
}

static const char *path_basename( const char *path )
{
    const char *slash = strrchr( path, '/' );
    const char *backslash = strrchr( path, '\\' );

    if (!slash || backslash > slash) slash = backslash;
    return slash ? slash + 1 : path;
}

static void path_dirname( const char *path, char *dir, size_t size )
{
    const char *base = path_basename( path );
    size_t len = base > path ? (size_t)(base - path - 1) : 0;

    if (!len)
    {
        snprintf( dir, size, "%s", WINE_DRIVE_C );
        return;
    }
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

static int join_path( char *out, size_t size, const char *dir, const char *name )
{
    int ret = snprintf( out, size, "%s/%s", dir, name );

    return ret > 0 && (size_t)ret < size;
}

static void slash_to_backslash( char *path )
{
    for (; *path; path++) if (*path == '/') *path = '\\';
}

static int target_to_dos_path( const char *target, char *dos_path, size_t size )
{
    int ret;

    if (strlen( target ) > 2 && target[1] == ':')
    {
        ret = snprintf( dos_path, size, "%s", target );
        if (ret <= 0 || (size_t)ret >= size) return 0;
        slash_to_backslash( dos_path );
        return 1;
    }

    /* A file on the card or a USB drive, as file.c maps them. */
    if (!strncmp( target, "sdmc:", 5 ) || !strncmp( target, "ums", 3 ))
        return launcher_dos_path( target, dos_path, size );
    ret = snprintf( dos_path, size, "C:\\%s", path_basename( target ) );

    if (ret <= 0 || (size_t)ret >= size) return 0;
    slash_to_backslash( dos_path );
    return 1;
}

static void dos_dirname( const char *path, char *dir, size_t size )
{
    const char *slash = strrchr( path, '\\' );
    size_t len;

    if (!slash)
    {
        snprintf( dir, size, "C:\\" );
        return;
    }
    len = slash - path;
    if (len < 3) len = 3;
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

extern DWORD ntdll_umbstowcs( const char *src, DWORD srclen, WCHAR *dst, DWORD dstlen );

/* The allocation reserves one WCHAR per input byte. Use Wine's filesystem
 * conversion and advance by the actual UTF-16 length, including for PATH. */
static void put_process_string( WCHAR **cursor, UNICODE_STRING *string, const char *value )
{
    size_t bytes = value ? strlen( value ) : 0;
    size_t len = bytes ? ntdll_umbstowcs( value, bytes, *cursor, bytes ) : 0;

    string->Buffer = *cursor;
    string->Length = len * sizeof(WCHAR);
    string->MaximumLength = (len + 1) * sizeof(WCHAR);
    (*cursor)[len] = 0;
    *cursor += len + 1;
}

/* Minimal environment (sorted, NUL-separated; the literal's own terminator
 * ends the block). Console programs and Wine's DLLs look these up. The user
 * profile is where programs keep saves and settings, and where DXVK keeps
 * its shader cache (LOCALAPPDATA); its directories are made at start-up. */
static const char runtime_environment[] =
    "ALLUSERSPROFILE=C:\\ProgramData\0"
    "APPDATA=C:\\users\\steamuser\\AppData\\Roaming\0"
#ifdef __SWITCH2__
    /* Wine's set_wow64_environment selects the view for each process. */
    "CommonProgramFiles=C:\\Program Files\\Common Files\0"
    "CommonProgramFiles(x86)=C:\\Program Files (x86)\\Common Files\0"
    "CommonProgramW6432=C:\\Program Files\\Common Files\0"
#endif
    "COMPUTERNAME=WINE-NX\0"
    "ComSpec=C:\\windows\\system32\\cmd.exe\0"
    "DXVK_ASYNC=1\0"
    "DXVK_CONFIG_FILE=C:\\users\\steamuser\\AppData\\Local\\Autorun\\dxvk.conf\0"
    "DXVK_HUD=0\0"
    "HOMEDRIVE=C:\0"
    "HOMEPATH=\\users\\steamuser\0"
    "LOCALAPPDATA=C:\\users\\steamuser\\AppData\\Local\0"
    "PATH=C:\\windows\\system32;C:\\windows\0"
    "PATHEXT=.com;.exe;.bat;.cmd;.vbs;.vbe;.js;.jse;.wsf;.wsh\0"
    "ProgramData=C:\\ProgramData\0"
#ifdef __SWITCH2__
    "ProgramFiles=C:\\Program Files\0"
    "ProgramFiles(x86)=C:\\Program Files (x86)\0"
    "ProgramW6432=C:\\Program Files\0"
#endif
    "PUBLIC=C:\\users\\Public\0"
    "SystemDrive=C:\0"
    "SystemRoot=C:\\windows\0"
    "TEMP=C:\\users\\steamuser\\AppData\\Local\\Temp\0"
    "TMP=C:\\users\\steamuser\\AppData\\Local\\Temp\0"
    "USERNAME=steamuser\0"
#ifdef __SWITCH2__
    "WINE_NX_EMBED_SCM=1\0"
#endif
    "WINEUSERNAME=steamuser\0"
    "USERPROFILE=C:\\users\\steamuser\0"
#ifdef __SWITCH2__
    "WINE_NX_MF_SYSTEM_MEMORY=2\0"
    "VKD3D_CONFIG=single_queue\0"
#endif
    "VKD3D_SHADER_CACHE_PATH=C:\\users\\steamuser\\AppData\\Local\\Autorun\0"
    "windir=C:\\windows\0"
    "WINE_D3D_CONFIG=cs_spin_count=64,explicit_buffer_flush=1\0"
    "WINE_NX_GRAPHICS_PATH=\0";

#ifdef __SWITCH2__
/* PE32 CLR programs share one Wine Mono policy under FEX. Suspend at
 * managed safe points instead of interrupting translated native callbacks.
 * Use SGen's runtime allocator to avoid translating the managed fast
 * path that updates the thread-local allocation buffer around collections.
 * Include the final NUL of each block in the environment size. */
static size_t managed_environment( int diagnostics, char *buffer, size_t size )
{
    static const char managed[] = "WINE_NX_FEX_MANAGED_X86=1\0"
                                  "MONO_GC_PARAMS=major=marksweep,nursery-size=16m\0"
                                  "MONO_GC_DEBUG=no-managed-allocator\0"
                                  "MONO_THREADS_SUSPEND=coop";
    static const char trace[] = "MONO_LOG_LEVEL=debug\0MONO_LOG_MASK=gc";
    size_t used = sizeof(managed) + (diagnostics ? sizeof(trace) : 0);

    if (size < used) return 0;
    memcpy( buffer, managed, sizeof(managed) );
    if (diagnostics) memcpy( buffer + sizeof(managed), trace, sizeof(trace) );
    return used;
}
#endif

static size_t runtime_fex_environment( const char *target, char *buffer, size_t size )
{
    struct launcher_kv kv = {{0}, 0};
    char path[768], configured[64];
    size_t used = 0;
    const char *tso = "0", *multiblock = "1", *maxinst = "1000", *smc = "none";
    const char *vector_tso = "0", *copy_tso = "0", *half_barrier = "0", *reduced_x87 = "0";
    int i;

    if (!runtime_fex) return 0;
    {
        void *start, *limit;
        static const char wide_host[] = "WINE_NX_FEX_WIDE_HOST=1";

        horizon_get_address_space_limits( &start, &limit );
        if ((uintptr_t)limit > 0x100000000ULL)
        {
            if (sizeof(wide_host) > size) return 0;
            memcpy( buffer, wide_host, sizeof(wide_host) );
            used = sizeof(wide_host);
        }
    }
#ifdef __SWITCH2__
    if (runtime_managed_x86)
    {
        size_t bytes = managed_environment( !runtime_log_failures_only, buffer + used, size - used );
        if (!bytes) return 0;
        used += bytes;
        log_line( "[MONO] PE32 CLR requested cooperative suspension, serial major GC, 16 MiB nursery, runtime allocator, GC trace=%u",
                  !runtime_log_failures_only );
    }
#endif
    if (target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, settings_owner( target ), path, sizeof(path) ) &&
        !launcher_kv_load( &kv, path ))
    {
        log_line( "[FEX] program settings are too large; using defaults" );
        kv.size = 0;
        kv.text[0] = 0;
    }
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    /* Consume before entering Wine. Even a failed boot restores normal settings. */
    int single_block = !unlink(RUNTIME_DIR "/fex-single-block-once.txt");
    if (single_block) log_line("[FEX-BOOT] single-block translation trial for this launch");
#endif
    for (i = 0; i < NX_FEX_OPTION_COUNT; i++)
    {
        const struct nx_fex_option *option = nx_fex_options + i;
        const char *value;
        int length;

        value = nx_fex_program_value( option,
                launcher_kv_get( &kv, option->name, configured, sizeof(configured) ) ? configured : NULL,
                main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64, runtime_guest_image.size != 0, runtime_managed_x86 );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
        if (single_block && option->id == NX_FEX_MULTIBLOCK) value="0";
        if (single_block && option->id == NX_FEX_MAXINST) value="250";
#endif
        if (option->id == NX_FEX_DISABLE_L2)
        {
            char experiment[16];
            if (read_first_line(RUNTIME_DIR "/fex-l2-cache.txt", experiment, sizeof(experiment)))
            {
                if (!strcmp(experiment,"1")) value="0";
                else if (!strcmp(experiment,"0")) value="1";
            }
            log_line("[FEX-CACHE] L2=%s", !strcmp(value,"0") ? "enabled" : "disabled");
        }
        if (option->id == NX_FEX_DYNAMIC_L1)
            log_line("[FEX-CACHE] L1=%s", !strcmp(value,"0") ? "fixed" : "dynamic");
        length = snprintf( buffer + used, size - used, "%s=%s", option->name, value );
        if (length < 0 || (size_t)length + 1 > size - used) return 0;
        used += length + 1;
        if (option->id == NX_FEX_TSO) tso = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_VECTOR_TSO) vector_tso = value;
        else if (option->id == NX_FEX_MEMCPY_TSO) copy_tso = value;
        else if (option->id == NX_FEX_HALF_BARRIER) half_barrier = value;
        else if (option->id == NX_FEX_X87_REDUCED) reduced_x87 = value;
        else if (option->id == NX_FEX_MULTIBLOCK) multiblock = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_MAXINST) maxinst = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_SMC) smc = value;
    }
    log_line( "[FEX] TSO=%s multiblock=%s maxinst=%s smc=%s vector_tso=%s memcpy_tso=%s half_barrier=%s reduced_x87=%s",
              tso, multiblock, maxinst, smc, vector_tso, copy_tso, half_barrier, reduced_x87 );
    return used;
}

/* Horizon has no console device: the standard handles are files next to the
 * runtime, copied into this log when the process exits. */
static HANDLE runtime_open_std_file( const char *path, ACCESS_MASK access, ULONG disposition )
{
    OBJECT_ATTRIBUTES attr;
    HANDLE handle = 0;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    attr.Attributes = OBJ_INHERIT;
    if (open_unix_file( &handle, path, access | SYNCHRONIZE, &attr, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, disposition,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 ))
        return 0;
    return handle;
}

/* Steam engine: an x86 or x64 program whose protection asks for the running Steam
 * client gets Valve's own client engine, started in the program before its
 * entry point by CorkDeck's starter library (ntdll loads the library that
 * CORKDECK_ENGINE_PRELOAD names). The starter signs the engine in with the account's
 * saved login, handed over here in the environment and taken out of it by the
 * starter before the program runs. The registry then names Valve's library
 * (runtime_prepare_legacy_steam or runtime_register_engine64). */
#ifdef __SWITCH2__
/* One transient unlock for the selected executable. No passphrase or extra
 * session file survives the prompt. Clear on cancellation and redirection. */
static struct steam_auth *launch_auth;
static char launch_exe[512];

static void clear_engine_unlock(void)
{
    if (launch_auth) { steam_auth_clear(launch_auth); free(launch_auth); }
    launch_auth = NULL;
    launch_exe[0] = 0;
}

static unsigned unlock_engine_once(const char *exe,const char *pass,struct steam_provider *online)
{
    clear_engine_unlock();
    if (!exe || !*exe || strlen(exe)>=sizeof(launch_exe)) return 3401;
    launch_auth=calloc(1,sizeof(*launch_auth));
    if (!launch_auth) return 3401;
    unsigned error=online && !pass ? steam_provider_prepare_launch(online,launch_auth) :
                   pass && !online ? steam_session_load(RUNTIME_DIR,pass,launch_auth) : 3401;
    if (error) clear_engine_unlock();
    else strcpy(launch_exe,exe);
    return error;
}

static struct steam_auth *take_engine_unlock(const char *exe)
{
    struct steam_auth *result=NULL;
    if (launch_auth && exe && !strcmp(launch_exe,exe)) {
        result=launch_auth;
        launch_auth=NULL;
    }
    clear_engine_unlock();
    return result;
}
#endif
static int runtime_engine_active;
static char runtime_engine_ntdll[1100];
static char runtime_engine_client[256];
static char runtime_engine_search[272];
static unsigned int steam_start_trace_budget;

/* Optional, bounded diagnostics for the Steam launch path. The call sites
 * supply registry names from a fixed list, handles and status codes only. */
void wine_nx_steam_start_trace( const char *event, unsigned int first, unsigned int second,
                              unsigned int third, unsigned int status )
{
    unsigned int remaining = __atomic_load_n( &steam_start_trace_budget, __ATOMIC_RELAXED );
    while (remaining)
    {
        if (!__atomic_compare_exchange_n( &steam_start_trace_budget, &remaining, remaining - 1,
                                          1, __ATOMIC_RELAXED, __ATOMIC_RELAXED )) continue;
        log_line( "[STEAM START TRACE] seq=%u tid=%u %s a=%08x b=%08x c=%08x status=%08x",
                  129 - remaining, (unsigned int)GetCurrentThreadId(), event, first, second, third, status );
        return;
    }
}

static size_t runtime_engine_environment( const char *target, char *buffer, size_t size )
{
    struct steam_auth *auth = NULL;
    char folder[1024], dos_folder[256], log_dos[256];
    const char *base = strrchr( target, '/' );
    int choice, length;
    unsigned app_id;
    int sixty_four = 0;
    size_t used = 0;

    runtime_engine_active = 0;
    runtime_engine_search[0] = 0;
    if (target[1] == ':') return 0;
    runtime_engine_ntdll[0] = 0;
    if (main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64) sixty_four = 1;
    else if (main_image_info.Machine != IMAGE_FILE_MACHINE_I386) return 0;
    choice = launcher_steam_engine_choice( RUNTIME_DIR, settings_owner( target ) );
    if (!choice || (choice < 0 && !steam_engine_program( target ))) return 0;
    if (!steam_engine_ready_for( RUNTIME_DIR, sixty_four ) || !steam_engine_folder( RUNTIME_DIR, folder ) ||
        !launcher_dos_path( folder, dos_folder, sizeof(dos_folder) ) ||
        !launcher_dos_path( RUNTIME_LOGS "/steam-engine.log", log_dos, sizeof(log_dos) ))
    {
        log_line( "[STEAM ENGINE] Valve's %s Steam client engine is not ready on the card",
                  sixty_four ? "x64" : "x86" );
        return 0;
    }
    unsigned int session_status = 0;
#ifdef __SWITCH2__
    auth = take_engine_unlock(target);
    if (auth) log_line("[STEAM ENGINE] sign-in ready for this launch");
#endif
    if (!auth)
    {
        if (!steam_session_automatic( RUNTIME_DIR ))
        {
            log_line( "[STEAM ENGINE] no launch sign-in available" );
            goto done;
        }
        if (!(auth = calloc( 1, sizeof(*auth) ))) return 0;
        session_status = steam_session_load_automatic( RUNTIME_DIR, auth );
    }
    if (session_status || !auth->refresh_token[0] || !auth->account_name[0] || !auth->steam_id)
    {
        log_line( "[STEAM ENGINE] automatic sign-in could not load a complete session, status=%u", session_status );
        goto done;
    }
    {
        int sdk = steam_local_restore_original( target, main_image_info.Machine );
        if (sdk == STEAM_LOCAL_READY) log_line( "[STEAM ENGINE] restored the game's original Steam API" );
        else if (sdk != STEAM_LOCAL_NONE)
        {
            log_line( "[STEAM ENGINE] cannot restore the game's original Steam API: %s", steam_local_error( sdk ) );
            goto done;
        }
    }
    unsigned settle_ms = 3000;
#ifdef __SWITCH2__
    settle_ms = steam_engine_settle_ms(folder);
    log_line("[STEAM ENGINE] appinfo cache=%s settle_ms=%u",
             settle_ms == 3000 ? "present" : "unavailable", settle_ms);
    nx_crash_startup_delay(settle_ms);
#endif
    length = snprintf( buffer, size,
                       "CORKDECK_ENGINE_PRELOAD=%s\\%s%c"
                       "CORKDECK_ENGINE_VALVE=%s%c"
                       "CORKDECK_ENGINE_GAME=%s%c"
                       "CORKDECK_ENGINE_LOG=%s%c"
                       "CORKDECK_ENGINE_SETTLE_MS=%u%c"
                       "CORKDECK_ENGINE_ACCOUNT=%s%c"
                       "CORKDECK_ENGINE_STEAMID=%llu%c"
                       "CORKDECK_ENGINE_TOKEN=%s%c",
                       dos_folder, sixty_four ? STEAM_ENGINE_STARTER64 : STEAM_ENGINE_STARTER, 0,
                       dos_folder, 0, base ? base + 1 : target, 0, log_dos, 0, settle_ms, 0,
                       auth->account_name, 0, (unsigned long long)auth->steam_id, 0, auth->refresh_token, 0 );
    if (length < 0 || (size_t)length >= size) { log_line( "[STEAM ENGINE] login does not fit the environment" ); goto done; }
    used = length;
    /* The Steam client names the application in the environment of a program
     * it starts, and the engine reads it there for the program's connection. */
    if ((app_id = steam_install_app_id( target )))
    {
        length = snprintf( buffer + used, size - used, "SteamAppId=%u%cSteamGameId=%u%c", app_id, 0, app_id, 0 );
        if (length < 0 || (size_t)length >= size - used) { log_line( "[STEAM ENGINE] the application does not fit the environment" ); used = 0; goto done; }
        used += length;
    }
    snprintf( runtime_engine_client, sizeof(runtime_engine_client), "%s\\%s", dos_folder,
              sixty_four ? "steamclient64.dll" : "steamclient.dll" );
    snprintf( runtime_engine_ntdll, sizeof(runtime_engine_ntdll), "%s/%s/ntdll.dll", folder,
              sixty_four ? STEAM_ENGINE_NTDLL_FOLDER64 : STEAM_ENGINE_NTDLL_FOLDER );
#ifdef __SWITCH2__
    if (sixty_four)
    {
        if (steam_engine_sdl64_ready( folder ))
            snprintf( runtime_engine_search, sizeof(runtime_engine_search), ";%s\\" STEAM_ENGINE_BIN64, dos_folder );
        log_line( "[STEAM ENGINE] SDL3 x64 fallback=%s", *runtime_engine_search ? "verified" : "unavailable" );
    }
    if (app_id)
    {
        int depots = steam_engine_library_open( folder, target, app_id );
        log_line( "[STEAM LIBRARY] app=%u depots=%d mount=%s", app_id, depots,
                  depots ? "ready" : "unchanged" );
    }
#endif
#ifdef __SWITCH2__
    /* Loader hints describe the environment, not a successful child launch.
     * Do not issue privileged process calls to probe for their availability. */
    extern int horizon_process_table_probe(void);
    log_line( "[WINE PROCESS] handle isolation and exit=%s loader hints create=%d start=%d terminate=%d",
              horizon_process_table_probe() ? "passed" : "failed",
              envIsSyscallHinted( 0x79 ), envIsSyscallHinted( 0x7a ), envIsSyscallHinted( 0x7b ) );
    int service_files = steam_engine_service_missing( folder, 0 );
    log_line( "[STEAM SERVICE] package=%s machine=x86 concurrent_host=unavailable",
              service_files < 0 ? "conflict" : service_files ? "incomplete" : "verified" );
    if (!service_files)
    {
        extern unsigned int horizon_x86_process_probe( const char *path );
        char helper[1100];
        int n = snprintf( helper, sizeof(helper), "%s/bin/SteamService.exe", folder );
        if (n > 0 && (size_t)n < sizeof(helper))
            log_line( "[WINE PROCESS] private PE32 image and thread layout status=%08x execution=unavailable",
                      horizon_x86_process_probe( helper ) );
    }
    /* Valve's client writes service diagnostics under Common Files.
     * Creating the log directories does not register a Windows service. */
    mkdir( WINE_DRIVE_C "/Program Files (x86)/Common Files/Steam", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files (x86)/Common Files/Steam/logs", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files/Common Files/Steam", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files/Common Files/Steam/logs", 0777 );
#endif
    runtime_engine_active = 1;
    if (!unlink( RUNTIME_DIR "/steam-start-trace-once.flag" ) || !access( RUNTIME_DIR "/steam-start-trace.flag", F_OK ))
    {
        __atomic_store_n( &steam_start_trace_budget, 128, __ATOMIC_RELAXED );
        log_line( "[STEAM START TRACE] arm app=%u machine=%04x pid=%u", app_id,
                  main_image_info.Machine, (unsigned int)GetCurrentProcessId() );
    }
    log_line( "[STEAM ENGINE] Valve's %s Steam client engine starts in this program before its entry point (%s), application %u",
              sixty_four ? "x64" : "x86", dos_folder, app_id );
done:
    if (auth) { steam_auth_clear( auth ); free( auth ); }
    return used;
}

static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params( const char *target,
                                                                   UNICODE_STRING *main_nt_name,
                                                                   char *dos_path, size_t dos_path_size )
{
    RTL_USER_PROCESS_PARAMETERS *params;
    char nt_path[640], dll_path[4352], current_dir[512], package_path[3072] = "";
    char cmdline[1024], args_buf[896], args_path[512];
    char fex_environment[NX_FEX_OPTION_COUNT * 80], engine_environment[6144];
    size_t chars, size, i, fex_environment_size, engine_environment_size;
    WCHAR *cursor;
    const char *cmdline_str, *dxvk_hud = launcher_hud_values[runtime_dxvk_hud];
    char dxvk_dir[96], vkd3d_dir[96], vkd3d_path[104] = "", graphics_path[320] = "";
    struct dxvk_version dxvk = {0}, vkd3d = {0};

    if (runtime_d3d != LAUNCHER_D3D_WINE)
    {
        dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine, runtime_dxvk_version, &dxvk );
        if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)
            vkd3d_resolve_version( RUNTIME_DIR, main_image_info.Machine, runtime_vkd3d_version, &vkd3d );
    }

    if (!target_to_dos_path( target, dos_path, dos_path_size )) return NULL;
    fex_environment_size = runtime_fex_environment( target, fex_environment, sizeof(fex_environment) );
    if (vkd3d.installed &&
        launcher_vkd3d_version_directory( main_image_info.Machine, vkd3d.bundled ? "" : vkd3d.version,
                                          vkd3d_dir, sizeof(vkd3d_dir) ))
    {
        snprintf( vkd3d_path, sizeof(vkd3d_path), "C:\\%s;", vkd3d_dir );
        log_line( "[VKD3D] payload C:\\%s; application-local DLLs take priority", vkd3d_dir );
    }
    /* Keep native DXVK DLLs separate for each guest architecture. */
    if (dxvk.installed &&
        launcher_dxvk_version_directory( main_image_info.Machine, runtime_dxvk_source,
                                         dxvk.bundled ? "" : dxvk.version,
                                         dxvk_dir, sizeof(dxvk_dir) ))
    {
        const char *ec_path = "";
#if defined(__SWITCH2__) && defined(WINE_NX_VULKAN)
        if (main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 && runtime_fex &&
            runtime_dxvk_source == DXVK_SOURCE_OFFICIAL && dxvk.bundled &&
            (runtime_d3d == LAUNCHER_D3D_DXVK ||
             (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D && vkd3d.bundled && *vkd3d_path)))
        {
            enum nx_ec_mode mode=*vkd3d_path ? NX_EC_VKD3D : NX_EC_DXVK;
            enum nx_ec_status ec=nx_ec_begin(target,mode);
            if (ec==NX_EC_READY) {
                ec_path="C:\\" NX_EC_DIR ";";
                __atomic_store_n(&ec_boot_pending,mode,__ATOMIC_RELEASE);
                log_line("[DXVK-EC] selected ARM64EC 3.2.1%s, fallback C:\\%s",mode==NX_EC_VKD3D ? " with VKD3D" : "",dxvk_dir);
            } else if (ec!=NX_EC_OFF) {
                log_line("[DXVK-EC] AMD64 fallback (%s)",ec==NX_EC_PENDING_BOOT ?
                    "unconfirmed previous boot" : ec==NX_EC_LOCAL ? "application-local graphics DLL" : "incomplete package");
            }
        }
#endif
        snprintf( graphics_path, sizeof(graphics_path), "%s%sC:\\%s;", vkd3d_path, ec_path, dxvk_dir );
        if (*ec_path) log_line("[DXVK] AMD64 fallback version %s",dxvk.version);
        else if (dxvk.version[0])
            log_line( "[DXVK] %s payload C:\\%s (version %s); application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir, dxvk.version );
        else
            log_line( "[DXVK] %s bundled payload C:\\%s; application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir );
        /* The bundled 32-bit DXVK is d3d9 alone. Its Direct3D 10/11 DLLs come from the
         * release of the same version, searched after it so the bundled d3d9 stays first;
         * the launcher fetches that release. Without it the program quietly gets Wine's
         * wined3d over OpenGL, many times slower: say so. */
        if (dxvk.bundled && !dxvk_payload_has_d3d11( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine, "" ))
        {
            char release_dir[96];
            size_t used = strlen( graphics_path );
            if (wine_nx_directx10_enabled && dxvk.version[0] &&
                dxvk_payload_has_d3d11( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine, dxvk.version ) &&
                launcher_dxvk_version_directory( main_image_info.Machine, runtime_dxvk_source, dxvk.version,
                                                 release_dir, sizeof(release_dir) ) &&
                (size_t)snprintf( graphics_path + used, sizeof(graphics_path) - used, "C:\\%s;", release_dir )
                    < sizeof(graphics_path) - used)
                log_line( "[DXVK] Direct3D 10/11 from C:\\%s beside the bundled d3d9", release_dir );
            else if (!wine_nx_directx10_enabled)
            {
                graphics_path[used] = 0;
                log_line( "[DXVK] DirectX 10 hidden by setting (directx10=0); DirectX 9 mode preferred" );
            }
            else
            {
                graphics_path[used] = 0;
                log_line( "[DXVK] C:\\%s has no d3d11.dll/dxgi.dll and DXVK %s is not downloaded: Direct3D 10 "
                          "and 11 run on Wine's wined3d (OpenGL), not DXVK", dxvk_dir, dxvk.version );
            }
        }
    }
    else if (runtime_d3d != LAUNCHER_D3D_WINE)
        log_line( "[DXVK] selected payload is not installed; using Wine Direct3D" );
#ifdef __SWITCH2__
    char package[512];
    if (ue_package( target, package, sizeof(package) ))
    {
        size_t used = 0;
        char last[128] = "";
        for (unsigned i = 0; i < UE_LIB_COUNT; ++i)
        {
            char folder[768], dos[768], relative[128];
            if (!ue_library_dir( package, i, relative, sizeof(relative) ) || !strcmp( last, relative )) continue;
            int n = snprintf( folder, sizeof(folder), "%s/%s", package, relative );
            if (n <= 0 || (size_t)n >= sizeof(folder)) continue;
            if (!target_to_dos_path( folder, dos, sizeof(dos) )) continue;
            size_t len = strlen( dos );
            if (used + len + 2 > sizeof(package_path)) return NULL;
            memcpy( package_path + used, dos, len );
            used += len;
            package_path[used++] = ';';
            strcpy( last, relative );
        }
        log_line( "[DLL] Unreal package search path: %s", package_path );
        __atomic_store_n( &limit_ue_pipelines, runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D && *vkd3d_path &&
                             horizon_uses_kaihen_guest_vm() &&
                             wine_nx_config_bool( &runtime_config, "ue-limit-pipelines", 1 ), __ATOMIC_RELEASE );
        if (__atomic_load_n( &limit_ue_pipelines, __ATOMIC_ACQUIRE )) log_line( "[VKPSO] Unreal VKD3D pipeline concurrency limited to two" );
        if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D && *vkd3d_path &&
            wine_nx_config_bool(&runtime_config, "ue-defer-compute", 1))
        {
            extern void wine_nx_ue_publish(const char *, const char *);
            char original[1024];
            const char *copy = WINE_USER_DIR "/AppData/Local/Autorun/ue-compute.ini";
            if (ue_compute_copy(target,WINE_USER_DIR "/AppData/Local",copy,original,sizeof(original)))
            {
                wine_nx_ue_publish(original,copy);
                log_line("[UE] prepared launch-only compute defaults");
            }
        }
    }
#endif
    /* Read args.txt next to the target NRO (sdmc:/switch/wine/args.txt).
     * Format expected: "<argv[0]> <args...>" — a full Win32 command line.
     * If present, use it verbatim as CommandLine so curl etc. see args via
     * GetCommandLineA/W. Otherwise use the quoted executable path. */
    /* A program's own controls, over the shared ones: SPEED2.EXE reads
     * SPEED2.keys.txt, unless its settings say to use Autorun's alone. The
     * file is left where it is either way, so turning it back on brings back
     * the keys that were set rather than the defaults. */
    {
        char keys_path[512], settings_path[520];
        struct launcher_settings settings;
        struct launcher_kv kv;
        int own = -1;

        if (target[1] != ':' &&
            launcher_program_settings_path( RUNTIME_DIR, settings_owner( target ), settings_path, sizeof(settings_path) ) &&
            launcher_kv_load( &kv, settings_path ) && kv.size)
        {
            launcher_settings_read( &kv, &settings );
            own = settings.own_controls;
        }
        if (own != 0 && target[1] != ':' && launcher_keys_path( profile_target( target ), keys_path, sizeof(keys_path) ))
            read_key_map( keys_path );
        else if (own == 0) log_line( "[NXINPUT] %s: Autorun's controls, not its own", target );
    }
    /* Its own Box64 options, read when its first x86 code runs: SPEED2.box64.txt. */
    {
        extern char wine_nx_box64_options_path[] __attribute__((weak));

        if (&wine_nx_box64_options_path && target[1] != ':')
            launcher_sibling_path( profile_target( target ), ".box64.txt", wine_nx_box64_options_path, 512 );
    }

    if (!launcher_command_line( dos_path, "", cmdline, sizeof(cmdline) )) return NULL;
    cmdline_str = cmdline;
    if (chain_args[0] && !strcmp( target, chain_target ) &&
        launcher_command_line( dos_path, chain_args, cmdline, sizeof(cmdline) ))
        log_line( "[ARGS] from the program that started this one; CommandLine='%s'", cmdline_str );
    else if (target[1] != ':' && launcher_args_path( profile_target( target ), args_path, sizeof(args_path) ) &&
        read_first_line( args_path, args_buf, sizeof(args_buf) ) &&
        launcher_command_line( dos_path, args_buf, cmdline, sizeof(cmdline) ))
    {
        cmdline_str = cmdline;
        log_line( "[ARGS] from %s; CommandLine='%s'", args_path, cmdline_str );
    }
    else if (!read_first_line( RUNTIME_DIR "/args.txt", args_buf, sizeof(args_buf) ) || !args_buf[0])
        log_line( "[ARGS] no args.txt; CommandLine='%s'", cmdline_str );
    else if (!launcher_args_match( args_buf, dos_path ))
        log_line( "[ARGS] args.txt is for another program; CommandLine='%s'", cmdline_str );
    else
    {
        snprintf( cmdline, sizeof(cmdline), "%s", args_buf );
        cmdline_str = cmdline;
        log_line( "[ARGS] CommandLine='%s'", cmdline_str );
    }

    engine_environment_size = runtime_engine_environment( target, engine_environment, sizeof(engine_environment) );
#ifdef __SWITCH2__
    if (runtime_engine_active && steam_engine_library_launch( target, dos_path, dos_path_size, cmdline, sizeof(cmdline) ))
        log_line( "[STEAM LIBRARY] launching from %s", dos_path );
#endif
    dos_dirname( dos_path, current_dir, sizeof(current_dir) );
    snprintf( nt_path, sizeof(nt_path), "\\??\\%s", dos_path );
    snprintf( dll_path, sizeof(dll_path), "%s;%s%sC:\\windows\\system32;C:\\windows;C:\\%s",
              current_dir, graphics_path, package_path, runtime_engine_search );
    /* The current directory ends in a backslash, as RtlSetCurrentDirectory_U
     * stores it; relative paths are appended to it directly. */
    if ((chars = strlen( current_dir )) && current_dir[chars - 1] != '\\' && chars + 1 < sizeof(current_dir))
        memcpy( current_dir + chars, "\\", 2 );

    chars = strlen( current_dir ) + 1;
    chars += strlen( dll_path ) + 1;
    chars += strlen( runtime_engine_search ); /* PATH suffix */
    chars += strlen( dos_path ) + 1;
    chars += strlen( cmdline_str ) + 1;
    chars += strlen( dos_path ) + 1;
    chars += strlen( nt_path ) + 1;
    chars += sizeof(runtime_environment) + 2 * strlen( graphics_path ) + strlen( package_path ) + strlen( dxvk_hud ) - 1;
    chars += fex_environment_size;
    chars += engine_environment_size;
    chars += sizeof("WINE_NX_DINPUT_GAMEPAD=legacy");
    size = sizeof(*params) + chars * sizeof(WCHAR);

    if (!(params = calloc( 1, size )))
    {
        steam_secret_clear( engine_environment, sizeof(engine_environment) );
        return NULL;
    }
    params->AllocationSize = size;
    params->Size = size;
    params->Flags = PROCESS_PARAMS_FLAG_NORMALIZED;
    /* The Switch runtime presents one foreground desktop application.  Use
     * the standard Win32 startup hint so applications maximize their own
     * top-level window while dialogs and child windows keep normal sizing. */
    params->dwFlags = STARTF_USESHOWWINDOW;
    params->wShowWindow = SW_SHOWMAXIMIZED;
    params->ProcessGroupId = GetCurrentProcessId();

    cursor = (WCHAR *)(params + 1);
    put_process_string( &cursor, &params->CurrentDirectory.DosPath, current_dir );
    put_process_string( &cursor, &params->DllPath, dll_path );
    put_process_string( &cursor, &params->ImagePathName, dos_path );
    put_process_string( &cursor, &params->CommandLine, cmdline_str );
    put_process_string( &cursor, &params->WindowTitle, dos_path );
    put_process_string( &cursor, main_nt_name, nt_path );
    params->Environment = cursor;
    for (const char *entry = runtime_environment; *entry; entry += strlen( entry ) + 1)
    {
        const char *value = entry;

#ifdef __SWITCH2__
        /* Explicitly armed, single-launch queue isolation. No persistent
         * profile changes or environment overrides on later launches. */
        if (!strcmp( entry, "VKD3D_CONFIG=single_queue" ))
        {
            if (runtime_d3d != LAUNCHER_D3D_DXVK_VKD3D || !*vkd3d_path ||
                unlink( RUNTIME_DIR "/vkd3d-single-queue-once.flag" )) continue;
            log_line( "[VKD3D] single_queue diagnostic enabled for this launch" );
        }
        if (!strcmp( entry, "WINE_NX_MF_SYSTEM_MEMORY=2" ))
        {
            char package[512];
            if (!ue_package( target, package, sizeof(package) )) continue;
            log_line( "[CODEC] Requesting 720p system memory H264 samples" );
        }
#endif
        if (runtime_d3d == LAUNCHER_D3D_WINE && !strncmp( entry, "DXVK_", 5 )) continue;
        if (!strncmp( entry, "DXVK_ASYNC=", 11 ) &&
            (runtime_dxvk_source != DXVK_SOURCE_GPLASYNC || !dxvk.installed)) continue;
        if (!strncmp( entry, "DXVK_HUD=", 9 ))
        {
            for (i = 0; i < 9; i++) *cursor++ = (unsigned char)*value++;
            value = dxvk_hud;
        }
        if (!strncmp( entry, "PATH=", 5 ))
        {
            for (i = 0; i < 5; i++) *cursor++ = (unsigned char)*value++;
            cursor += ntdll_umbstowcs( graphics_path, strlen(graphics_path), cursor, strlen(graphics_path) );
            cursor += ntdll_umbstowcs( package_path, strlen(package_path), cursor, strlen(package_path) );
            /* Keep game, graphics, package and system libraries ahead of
             * the client's optional modules in both loader search paths. */
            cursor += ntdll_umbstowcs( value, strlen(value), cursor, strlen(value) );
            value = runtime_engine_search;
        }
        if (!strncmp( entry, "WINE_NX_GRAPHICS_PATH=", 22 ))
        {
            for (i = 0; i < 22; i++) *cursor++ = (unsigned char)*value++;
            value = graphics_path;
        }
        cursor += ntdll_umbstowcs( value, strlen(value) + 1, cursor, strlen(value) + 1 );
    }
    cursor += ntdll_umbstowcs( fex_environment, fex_environment_size, cursor, fex_environment_size );
    cursor += ntdll_umbstowcs( engine_environment, engine_environment_size, cursor, engine_environment_size );
    if (wine_nx_dinput_gamepad_mode == 0)
    {
        static const char dinput_off[] = "WINE_NX_DINPUT_GAMEPAD=0";
        for (i = 0; i < sizeof(dinput_off); i++) *cursor++ = (unsigned char)dinput_off[i];
        log_line( "[NXINPUT] DirectInput gamepad hidden (dinput-gamepad=0); XInput only" );
    }
    else if (wine_nx_dinput_gamepad_mode == 2)
    {
        static const char dinput_legacy[] = "WINE_NX_DINPUT_GAMEPAD=legacy";
        for (i = 0; i < sizeof(dinput_legacy); i++) *cursor++ = (unsigned char)dinput_legacy[i];
        log_line( "[NXINPUT] DirectInput gamepad mode: legacy (Z/Rz right stick, digital LT/RT)" );
    }
    steam_secret_clear( engine_environment, sizeof(engine_environment) );
    *cursor++ = 0;
    params->EnvironmentSize = (cursor - (WCHAR *)params->Environment) * sizeof(WCHAR);

    params->hStdInput = runtime_open_std_file( RUNTIME_LOGS "/stdin.txt", GENERIC_READ, FILE_OPEN_IF );
    params->hStdOutput = runtime_open_std_file( RUNTIME_LOGS "/stdout.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    params->hStdError = runtime_open_std_file( RUNTIME_LOGS "/stderr.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    log_line( "[STDIO] stdin=%p stdout=%p stderr=%p (" RUNTIME_LOGS "/std*.txt)",
              params->hStdInput, params->hStdOutput, params->hStdError );
    horizon_mark_std_stream( params->hStdOutput, 1 );
    horizon_mark_std_stream( params->hStdError, 2 );
    return params;
}

static void runtime_init_peb_process( TEB *teb, void *module,
                                      RTL_USER_PROCESS_PARAMETERS *params )
{
    PEB *peb = teb->Peb;

    peb->ImageBaseAddress           = module;
    peb->ProcessParameters          = params;
    peb->NumberOfProcessors         = cpu_count;
    peb->OSMajorVersion             = 10;
    peb->OSMinorVersion             = 0;
    peb->OSBuildNumber              = 19045;
    peb->OSPlatformId               = VER_PLATFORM_WIN32_NT;
    peb->ImageSubSystem             = main_image_info.SubSystemType;
    peb->ImageSubSystemMajorVersion = main_image_info.MajorSubsystemVersion;
    peb->ImageSubSystemMinorVersion = main_image_info.MinorSubsystemVersion;
}

static int dll_name_matches( const char *loaded, const char *wanted )
{
    return !strcasecmp( loaded, wanted );
}

static struct runtime_module *find_module_by_name( const char *name )
{
    unsigned int i;

    for (i = 0; i < module_count; i++)
        if (dll_name_matches( modules[i].name, name )) return &modules[i];
    return NULL;
}

static void *rva_ptr( const struct runtime_module *module, DWORD rva, SIZE_T bytes )
{
    if (!rva || rva >= module->size) return NULL;
    if (bytes > module->size - rva) return NULL;
    return (char *)module->base + rva;
}

static IMAGE_NT_HEADERS64 *runtime_nt_headers( void *module )
{
    IMAGE_DOS_HEADER *dos = module;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    return (IMAGE_NT_HEADERS64 *)((char *)module + dos->e_lfanew);
}

static unsigned int map_pe_image( const char *path, void **module, SIZE_T *view_size )
{
    HANDLE file = 0, section = 0;
    unsigned int status;

    *module = NULL;
    *view_size = 0;

    status = runtime_open_exe( path, &file );
    if (status) return status;

    status = NtCreateSection( &section, SECTION_MAP_READ | SECTION_MAP_EXECUTE | SECTION_QUERY,
                              NULL, NULL, PAGE_EXECUTE_READ, SEC_IMAGE, file );
    if (!status)
    {
        status = NtMapViewOfSection( section, NtCurrentProcess(), module, 0, 0, NULL,
                                     view_size, ViewShare, 0, PAGE_EXECUTE_READ );
        if (status == STATUS_IMAGE_NOT_AT_BASE) status = STATUS_SUCCESS;
        close_handle_object( section );
    }
    close_handle_object( file );
    return status;
}

static struct runtime_module *register_module( const char *path, void *base, SIZE_T size, int is_main )
{
    struct runtime_module *module;
    IMAGE_NT_HEADERS64 *nt;

    if (module_count >= MAX_RUNTIME_MODULES)
    {
        log_line( "[FAIL] module table full" );
        return NULL;
    }

    nt = runtime_nt_headers( base );
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        log_line( "[FAIL] %s mapped image does not look like PE32+", path );
        return NULL;
    }

    module = &modules[module_count++];
    memset( module, 0, sizeof(*module) );
    snprintf( module->path, sizeof(module->path), "%s", path );
    snprintf( module->name, sizeof(module->name), "%s", path_basename( path ) );
    path_dirname( path, module->dir, sizeof(module->dir) );
    module->base = base;
    module->size = size;
    module->nt = nt;
    module->is_main = is_main;

    log_line( "[LOAD] %s base=%p size=0x%lx entry=0x%x",
              module->name, module->base, (unsigned long)module->size,
              module->nt->OptionalHeader.AddressOfEntryPoint );
    return module;
}

static int find_dll_path( const struct runtime_module *parent, const char *dll, char *path, size_t size )
{
    if (parent && join_path( path, size, parent->dir, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_SYSTEM_DIR, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_DRIVE_C, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, RUNTIME_DIR, dll ) && file_exists( path )) return 1;
    return 0;
}

static struct runtime_module *load_dll_module( const struct runtime_module *parent, const char *dll,
                                               struct import_stats *stats )
{
    char path[512];
    void *base;
    SIZE_T size;
    unsigned int status;
    struct runtime_module *module;

    if ((module = find_module_by_name( dll ))) return module;
    if (!find_dll_path( parent, dll, path, sizeof(path) ))
    {
        log_line( "[MISS] DLL %s not found in local runtime paths", dll );
        stats->missing_dlls++;
        return NULL;
    }

    status = map_pe_image( path, &base, &size );
    if (status)
    {
        log_line( "[FAIL] load DLL %s status=%08x", path, status );
        stats->missing_dlls++;
        return NULL;
    }

    module = register_module( path, base, size, 0 );
    if (module) stats->loaded_dlls++;
    return module;
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth );

static void *resolve_export( const struct runtime_module *module, const char *name, WORD ordinal,
                             const struct runtime_module *parent, struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY *exports;
    DWORD *functions, *names;
    WORD *ordinals;
    DWORD function_rva = 0;
    DWORD index;
    unsigned int i;

    if (!dir->VirtualAddress || !dir->Size) return NULL;
    exports = rva_ptr( module, dir->VirtualAddress, sizeof(*exports) );
    if (!exports) return NULL;

    functions = rva_ptr( module, exports->AddressOfFunctions, exports->NumberOfFunctions * sizeof(*functions) );
    names = rva_ptr( module, exports->AddressOfNames, exports->NumberOfNames * sizeof(*names) );
    ordinals = rva_ptr( module, exports->AddressOfNameOrdinals, exports->NumberOfNames * sizeof(*ordinals) );
    if (!functions || (!names && exports->NumberOfNames) || (!ordinals && exports->NumberOfNames)) return NULL;

    if (name)
    {
        for (i = 0; i < exports->NumberOfNames; i++)
        {
            const char *export_name = rva_ptr( module, names[i], 1 );

            if (!export_name || strcmp( export_name, name )) continue;
            index = ordinals[i];
            if (index >= exports->NumberOfFunctions) return NULL;
            function_rva = functions[index];
            break;
        }
        if (!function_rva) return NULL;
    }
    else
    {
        if (ordinal < exports->Base) return NULL;
        index = ordinal - exports->Base;
        if (index >= exports->NumberOfFunctions) return NULL;
        function_rva = functions[index];
    }

    if (function_rva >= dir->VirtualAddress && function_rva < dir->VirtualAddress + dir->Size)
    {
        const char *forwarder = rva_ptr( module, function_rva, 1 );

        if (!forwarder) return NULL;
        stats->forwarded++;
        return resolve_forwarder( parent, forwarder, stats, depth + 1 );
    }

    return rva_ptr( module, function_rva, 1 );
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth )
{
    char dll[128], name[128];
    const char *dot = strrchr( forwarder, '.' );
    struct runtime_module *module;

    if (!dot || dot == forwarder || depth > MAX_IMPORT_DEPTH) return NULL;
    if ((size_t)(dot - forwarder) >= sizeof(dll)) return NULL;
    memcpy( dll, forwarder, dot - forwarder );
    dll[dot - forwarder] = 0;
    if (!strchr( dll, '.' )) strncat( dll, ".dll", sizeof(dll) - strlen(dll) - 1 );
    snprintf( name, sizeof(name), "%s", dot + 1 );

    module = load_dll_module( parent, dll, stats );
    if (!module) return NULL;
    if (name[0] == '#') return resolve_export( module, NULL, (WORD)strtoul( name + 1, NULL, 10 ),
                                               parent, stats, depth + 1 );
    return resolve_export( module, name, 0, parent, stats, depth + 1 );
}

static int write_iat_entry( ULONGLONG *slot, void *value )
{
    void *protect_base = (void *)((uintptr_t)slot & ~(uintptr_t)0xfff);
    SIZE_T protect_size = ((uintptr_t)slot - (uintptr_t)protect_base) + sizeof(*slot);
    ULONG old_protect = 0;
    unsigned int status;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     PAGE_READWRITE, &old_protect );
    if (status)
    {
        log_line( "[FAIL] NtProtectVirtualMemory(IAT) status=%08x", status );
        return 0;
    }

    *slot = (ULONGLONG)(uintptr_t)value;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     old_protect, &old_protect );
    if (status) log_line( "[WARN] restore IAT protection status=%08x", status );
    return 1;
}

static void __attribute__((unused)) resolve_module_imports( struct runtime_module *module,
                                                            struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *desc;
    unsigned int desc_count = 0;

    if (module->imports_scanned || module->resolving_imports) return;
    if (depth > MAX_IMPORT_DEPTH)
    {
        log_line( "[MISS] import recursion limit at %s", module->name );
        stats->unresolved++;
        return;
    }

    module->resolving_imports = 1;
    if (!dir->VirtualAddress || !dir->Size)
    {
        module->imports_scanned = 1;
        module->resolving_imports = 0;
        return;
    }

    desc = rva_ptr( module, dir->VirtualAddress, sizeof(*desc) );
    if (!desc)
    {
        log_line( "[FAIL] invalid import directory in %s", module->name );
        stats->unresolved++;
        module->resolving_imports = 0;
        return;
    }

    for (; desc->Name || desc->FirstThunk || desc->OriginalFirstThunk; desc++, desc_count++)
    {
        const char *dll_name;
        IMAGE_THUNK_DATA64 *lookup, *iat;
        DWORD lookup_rva;
        struct runtime_module *dll_module;
        unsigned int thunk_count = 0;

        if (desc_count > 512)
        {
            log_line( "[FAIL] too many import descriptors in %s", module->name );
            stats->unresolved++;
            break;
        }

        dll_name = rva_ptr( module, desc->Name, 1 );
        if (!dll_name)
        {
            log_line( "[FAIL] invalid import DLL name in %s", module->name );
            stats->unresolved++;
            continue;
        }

        stats->dlls++;
        log_line( "[IMPORT] %s -> %s", module->name, dll_name );
        dll_module = load_dll_module( module, dll_name, stats );
        if (!dll_module)
        {
            stats->unresolved++;
            continue;
        }

        resolve_module_imports( dll_module, stats, depth + 1 );

        lookup_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        lookup = rva_ptr( module, lookup_rva, sizeof(*lookup) );
        iat = rva_ptr( module, desc->FirstThunk, sizeof(*iat) );
        if (!lookup || !iat)
        {
            log_line( "[FAIL] invalid thunk table for %s in %s", dll_name, module->name );
            stats->unresolved++;
            continue;
        }

        for (; lookup->u1.AddressOfData; lookup++, iat++, thunk_count++)
        {
            const char *import_name = NULL;
            WORD ordinal = 0;
            void *target;

            if (thunk_count > 8192)
            {
                log_line( "[FAIL] too many thunks for %s in %s", dll_name, module->name );
                stats->unresolved++;
                break;
            }

            stats->imports++;
            if (IMAGE_SNAP_BY_ORDINAL64( lookup->u1.Ordinal ))
            {
                ordinal = IMAGE_ORDINAL64( lookup->u1.Ordinal );
                target = resolve_export( dll_module, NULL, ordinal, module, stats, depth + 1 );
            }
            else
            {
                IMAGE_IMPORT_BY_NAME *by_name = rva_ptr( module, (DWORD)lookup->u1.AddressOfData,
                                                          sizeof(*by_name) );

                if (!by_name)
                {
                    log_line( "[MISS] invalid import name rva=0x%llx in %s",
                              (unsigned long long)lookup->u1.AddressOfData, module->name );
                    stats->unresolved++;
                    continue;
                }
                import_name = by_name->Name;
                target = resolve_export( dll_module, import_name, 0, module, stats, depth + 1 );
            }

            if (!target)
            {
                if (import_name) log_line( "[MISS] %s!%s", dll_name, import_name );
                else log_line( "[MISS] %s ordinal %u", dll_name, ordinal );
                stats->unresolved++;
                continue;
            }

            if (write_iat_entry( &iat->u1.Function, target ))
            {
                stats->bound++;
                if (import_name) log_line( "[BIND] %s!%s -> %p", dll_name, import_name, target );
                else log_line( "[BIND] %s ordinal %u -> %p", dll_name, ordinal, target );
            }
            else stats->unresolved++;
        }
    }

    module->imports_scanned = 1;
    module->resolving_imports = 0;
}

#ifdef __SWITCH2__
static NTSTATUS runtime_create_registry_path( const char *path, HANDLE *key );

/* The engine runs from its own Windows library directory. Publish the
 * actual folder for clients that use the install keys to locate files.
 * Never overwrite an existing installation or claim a bootstrapper or a
 * Windows service is present. Called before guest entry. */
static NTSTATUS steam_engine_path_default( const char *key_path, const WCHAR *value_name,
                                          const WCHAR *folder, unsigned int chars )
{
    struct steam_legacy_value_info value;
    UNICODE_STRING name;
    HANDLE key;
    NTSTATUS status;
    ULONG bytes;

    if ((status = runtime_create_registry_path( key_path, &key ))) return status;
    steam_legacy_registry_name( &name, value_name );
    status = NtQueryValueKey( key, &name, KeyValuePartialInformation, &value, sizeof(value), &bytes );
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        status = NtSetValueKey( key, &name, 0, REG_SZ, (void *)folder, (chars + 1) * sizeof(WCHAR) );
    NtClose( key );
    return status;
}

static void steam_engine_register_folder( const WCHAR *client )
{
    static const WCHAR install[] = u"InstallPath", steam[] = u"SteamPath";
    WCHAR folder[256];
    unsigned int n, length;
    NTSTATUS user, machine, wow;

    if (!steam_legacy_registry_path_valid( client, &n ) || n >= sizeof(folder)/sizeof(folder[0])) return;
    length = n;
    while (n && client[n-1] != '\\') n--;
    if (n <= 3 || (!steam_legacy_registry_basename( client, n, length, "steamclient.dll" ) &&
                   !steam_legacy_registry_basename( client, n, length, "steamclient64.dll" ))) return;
    --n;
    memcpy( folder, client, n * sizeof(WCHAR) );
    folder[n] = 0;
    user = steam_engine_path_default( "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Valve\\Steam", steam, folder, n );
    machine = steam_engine_path_default( "\\Registry\\Machine\\Software\\Valve\\Steam", install, folder, n );
    wow = steam_engine_path_default( "\\Registry\\Machine\\Software\\Wow6432Node\\Valve\\Steam", install, folder, n );
    log_line( "[STEAM ENGINE] directory defaults user=%08x machine=%08x wow=%08x",
              (unsigned)user, (unsigned)machine, (unsigned)wow );
}
#endif

/* A game of the first Steam generation loads Valve's Steam.dll, and that
 * looks its client library up in the user's registry. For a registered
 * installation whose program needs it, the local provider is prepared and its
 * path recorded here, before the program runs. A value somebody else wrote is
 * left alone, and a failure is the program's to report: it starts either way. */
static void runtime_prepare_legacy_steam( const char *target )
{
    struct steam_legacy_context context;
    WCHAR path[ARRAY_SIZE(context.client_dos_path)];
    NTSTATUS failure = 0;
    unsigned int i;
    int result;

    if (target[1] == ':') return;
    if (launcher_is_local_game( RUNTIME_DIR, settings_owner( target ) )) return;
    result = steam_legacy_prepare( RUNTIME_DIR, target, IMAGE_FILE_MACHINE_I386, &context );
    if (result == STEAM_LOCAL_NONE) return;
    if (result != STEAM_LOCAL_READY)
    {
        log_line( "[STEAM LEGACY] this program needs the old Steam client; not prepared: %s",
                  result == STEAM_LOCAL_PAYLOAD_MISSING ? "the legacy component is not installed"
                  : steam_local_error( result ) );
        return;
    }
    if (runtime_engine_active)
    {
        /* Valve's own library, so a protection that checks the client's signature sees Valve's. */
        memset( context.client_dos_path, 0, sizeof(context.client_dos_path) );
        memcpy( context.client_dos_path, runtime_engine_client,
                min( strlen( runtime_engine_client ), sizeof(context.client_dos_path) - 1 ) );
    }
    for (i = 0; context.client_dos_path[i]; i++) path[i] = (unsigned char)context.client_dos_path[i];
    path[i] = 0;
    result = steam_legacy_registry_register( path, &failure );
#ifdef __SWITCH2__
    if (runtime_engine_active && result == STEAM_LEGACY_REGISTRY_READY) steam_engine_register_folder( path );
#endif
    log_line( "[STEAM LEGACY] appid=%u client=%s registration=%s status=%08x", context.app_id,
              context.client_dos_path, result == STEAM_LEGACY_REGISTRY_READY ? "ready"
              : result == STEAM_LEGACY_REGISTRY_CONFLICT ? "kept another client's value" : "failed",
              (unsigned int)failure );
}

/* A 64-bit program with Valve's engine: the Steam wrapper finds the running
 * client under SteamClientDll64. */
static void runtime_register_engine64( void )
{
    WCHAR path[256];
    NTSTATUS failure = 0;
    unsigned int i;
    int result;

    for (i = 0; runtime_engine_client[i] && i < ARRAY_SIZE(path) - 1; i++)
        path[i] = (unsigned char)runtime_engine_client[i];
    path[i] = 0;
    result = steam_legacy_registry_register_as( path, &failure, 1 );
#ifdef __SWITCH2__
    if (result == STEAM_LEGACY_REGISTRY_READY) steam_engine_register_folder( path );
#endif
    wine_nx_steam_start_trace( "registration", (unsigned int)GetCurrentProcessId(), result, 64, failure );
    log_line( "[STEAM ENGINE] 64-bit client %s registration=%s status=%08x", runtime_engine_client,
              result == STEAM_LEGACY_REGISTRY_READY ? "ready"
              : result == STEAM_LEGACY_REGISTRY_CONFLICT ? "kept another client's value" : "failed",
              (unsigned int)failure );
}

static NTSTATUS runtime_target_machine( const char *path, USHORT *machine )
{
    IMAGE_DOS_HEADER dos;
    struct { DWORD signature; IMAGE_FILE_HEADER file; WORD magic; } nt;
    FILE *file = fopen( path, "rb" );
    NTSTATUS status = STATUS_INVALID_IMAGE_FORMAT;
    if (!file) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (fread( &dos, sizeof(dos), 1, file ) == 1 && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && !fseek( file, dos.e_lfanew, SEEK_SET ) &&
        fread( &nt, sizeof(nt), 1, file ) == 1 && nt.signature == IMAGE_NT_SIGNATURE)
    {
        if ((nt.file.Machine == IMAGE_FILE_MACHINE_ARM64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#ifdef WINE_NX_BOX64_INTERPRETER
            || (nt.file.Machine == IMAGE_FILE_MACHINE_I386 && nt.magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
#endif
#ifdef WINE_NX_AMD64
            || (nt.file.Machine == IMAGE_FILE_MACHINE_AMD64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#endif
           ) { *machine = nt.file.Machine; status = STATUS_SUCCESS; }
    }
    fclose( file );
    return status;
}

static int launcher_machine( const char *path, unsigned short *machine )
{
    return runtime_target_machine( path, machine ) != STATUS_SUCCESS;
}

#ifdef WINE_NX_BOX64_INTERPRETER
extern NTSTATUS wine_nx_init_wow64_peb( RTL_USER_PROCESS_PARAMETERS *, void * );
extern NTSTATUS wine_nx_prepare_wow64_ntdll( HMODULE, HMODULE );
extern NTSTATUS wine_nx_loader_prepare_wow64( HMODULE *, void **, BOOL, const struct nx_guest_image * );

static void *runtime_wow64_initialize;
extern void (*wine_nx_wow64_thread_start)( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

#include "signal_arm64_start.h"

static NTSTATUS runtime_init_x86_context( TEB *teb, void *entry, void *arg, BOOL suspend )
{
    struct thread_data *data = get_thread_data();
    I386_CONTEXT *ctx;
    CONTEXT native = { .ContextFlags = CONTEXT_ALL };

    if (!data || !teb || data->teb != teb || !teb->TlsSlots[WOW64_TLS_CPURESERVED] ||
        !(ctx = get_cpu_area( data, IMAGE_FILE_MACHINE_I386 )) || !get_wow_teb(teb) ||
        !pLdrSystemDllInitBlock || !pLdrSystemDllInitBlock->pRtlUserThreadStart ||
        (ULONG_PTR)entry > 0xffffffff || ((ULONG_PTR)arg > 0xffffffff && arg != peb))
        return STATUS_INVALID_PARAMETER;
    /* Only the mapping between the low guest alias and its host view is
     * platform-specific. Wine owns the register layout and suspend handshake. */
    memset( ctx, 0, sizeof(*ctx) );
    entry = (void *)(uintptr_t)nx_image_guest( runtime_guest_image, (uintptr_t)entry );
    arg = (void *)(uintptr_t)nx_image_guest( runtime_guest_image, (uintptr_t)arg );
    init_arm64_thread_context( data, teb, entry, arg, suspend, &native );
    return STATUS_SUCCESS;
}

#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
/* FEX spills the WoW64 context before entering a guest service. Internal
 * native allocations may still see the previous saved guest context. */
unsigned wine_nx_saved_worker_context( unsigned *eip, unsigned *esp )
{
    struct thread_data *data = get_thread_data();
    I386_CONTEXT *ctx;
    if (!data || !data->teb || !data->teb->TlsSlots[WOW64_TLS_CPURESERVED]) return 0;
    if (!(ctx = get_cpu_area( data, IMAGE_FILE_MACHINE_I386 ))) return 0;
    *eip = ctx->Eip;
    *esp = ctx->Esp;
    return HandleToULong( data->teb->ClientId.UniqueThread );
}
#endif

static void runtime_start_x86_thread( PRTL_THREAD_START_ROUTINE entry, void *arg, BOOL suspend, TEB *teb )
{
    NTSTATUS status;
#ifdef __SWITCH2__
    nx_native_worker( HandleToULong( teb->ClientId.UniqueThread ), "WoW64 entry", (uintptr_t)entry );
#endif
    if (!runtime_wow64_initialize) status = STATUS_NOT_SUPPORTED;
    else status = runtime_init_x86_context( teb, (void *)entry, arg, suspend );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    if (!status && runtime_managed_x86)
    {
        I386_CONTEXT *ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
        nx_crash_managed_worker_start( HandleToULong( teb->ClientId.UniqueThread ), ctx->Eax,
                                       (uintptr_t)teb->Tib.StackLimit, (uintptr_t)teb->Tib.StackBase,
                                       get_wow_teb(teb)->Tib.StackLimit, get_wow_teb(teb)->Tib.StackBase );
    }
#endif
    if (!status && runtime_guest_image.size)
    {
        I386_CONTEXT *ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
#ifdef __SWITCH2__
        nx_crash_guest_worker_start();
#endif
        log_line( "[GUEST-IMAGE] worker entry=%p guest=%08x arg=%p guest_arg=%08x esp=%08x",
                  entry, ctx->Eax, arg, ctx->Ebx, ctx->Esp );
    }
    log_line( "[WOW64 THREAD] entry=%p TEB32=%p status=%08x suspended=%d", entry, get_wow_teb(teb), status, suspend );
#ifdef __SWITCH2__
    nx_native_worker( HandleToULong( teb->ClientId.UniqueThread ), "WoW64 initialized", (unsigned int)status );
#endif
    if (!status) call_pe_entry_point( runtime_wow64_initialize );
}

extern void wine_nx_load_apiset_dll(void);

static NTSTATUS runtime_start_wow64( void *module, void *entry,
                                     RTL_USER_PROCESS_PARAMETERS *params,
                                     const UNICODE_STRING *main_nt_name, BOOL autorun )
{
    HMODULE native, guest = NULL;
    void *initialize = NULL;
    SIZE_T size;
    NTSTATUS status;
    I386_CONTEXT *ctx;
    TEB *teb = NtCurrentTeb();
    startup_set( STARTUP_DLLS );
    status = wine_nx_init_wow64_peb( params, module );
    log_line( "[WOW64] PEB32 status=%08x", status );
    if (status) return status;
    /* Both PEBs point at the one schema, so it goes after the 32-bit PEB. */
    wine_nx_load_apiset_dll();
    log_line( "[WOW64] api set schema=%p", teb->Peb->ApiSetMap );
    status = wine_nx_loader_bootstrap( main_nt_name );
    log_line( "[WOW64] native loader bootstrap status=%08x", status );
    if (status) return status;
    status = wine_nx_loader_prepare_wow64( &native, &initialize, runtime_fex, &runtime_guest_image );
    log_line( "[WOW64] native DLLs status=%08x", status );
    if (status) return status;
    status = map_pe_image( runtime_engine_ntdll[0] ? runtime_engine_ntdll : WINE_NX_RUNTIME_SYSWOW64 "/ntdll.dll",
                           (void **)&guest, &size );
    if (status) return status;
    /* ntdll cannot relocate itself (cf. load_wow64_ntdll); the main image is
     * relocated by the x86 loader because it is the PEB's ImageBaseAddress. */
    if ((status = virtual_relocate_module( guest ))) return status;
    if ((ULONG_PTR)guest > 0xffffffff || size > 0x100000000ULL - (ULONG_PTR)guest)
        return STATUS_INVALID_ADDRESS;
    status = wine_nx_prepare_wow64_ntdll( native, guest );
    log_line( "[WOW64] guest ntdll=%p init block status=%08x", guest, status );
    if (status) return status;
    status = init_thread_stack( teb, 0x7fffffff, main_image_info.MaximumStackSize,
                                 main_image_info.CommittedStackSize );
    if (status) return status;
    if (runtime_guest_image.size)
    {
        /* Only the i386 loader sees the preferred address. Native ntdll and
         * its PEB continue using the real mapping for section bookkeeping. */
        wow_peb->ImageBaseAddress = runtime_guest_image.guest;
        entry = (void *)(uintptr_t)nx_image_guest( runtime_guest_image, (uintptr_t)entry );
        log_line( "[GUEST-IMAGE] PEB32=%08x entry=%p", wow_peb->ImageBaseAddress, entry );
    }
    status = runtime_init_x86_context( teb, entry, wow_peb, FALSE );
    if (status) return status;
    ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
    runtime_wow64_initialize = initialize;
    wine_nx_wow64_thread_start = runtime_start_x86_thread;
    log_line( "[WOW64] loader ready: TEB32=%p stack=%08x entry=%08x", get_wow_teb(teb), ctx->Esp, ctx->Eax );
    if (autorun)
    {
        s32 priority = -1;
        Result rc;

        /* Horizon round-robins only priority 59 on cores 0-2 (every 10 ms);
         * libnx creates every worker at 59. Left at hbloader's higher priority,
         * a main thread spinning on a lock (e.g. an RtlWaitOnAddress bucket)
         * never lets a worker holding it on the same core run. */
        svcGetThreadPriority( &priority, CUR_THREAD_HANDLE );
        rc = svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
        log_line( "[WOW64] main thread priority %d -> 59 rc=%x", (int)priority, rc );

        /* Wow64LdrpInitialize currently ignores its native context argument.
         * It changes the saved x86 PC to LdrInitializeThunk and never returns. */
        log_line( "[WOW64] entering Wine's x86 LdrInitializeThunk via ARM64 wow64.dll" );
        startup_set( STARTUP_GUEST );
        wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
        call_pe_entry_point( initialize );
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS runtime_create_registry_path( const char *path, HANDLE *key )
{
    WCHAR key_name[400];
    UNICODE_STRING name = {0};
    OBJECT_ATTRIBUTES attr;
    HANDLE next;
    NTSTATUS status;
    size_t i, length = strlen( path );

    *key = NULL;
    if (!length || path[0] != '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (length >= ARRAY_SIZE(key_name)) return STATUS_NAME_TOO_LONG;
    for (i = 0; i <= length; i++) key_name[i] = (unsigned char)path[i];
    name.Buffer = key_name;
    name.MaximumLength = sizeof(key_name);

    for (i = 1; i <= length; i++)
    {
        WCHAR end = key_name[i];

        if (end && end != '\\') continue;
        key_name[i] = 0;
        name.Length = i * sizeof(WCHAR);
        InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, NULL, NULL );
        /* Persistent, like the key on Windows: a volatile parent created here
         * would refuse every non-volatile key later made below Software\Microsoft. */
        status = NtCreateKey( &next, KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_QUERY_VALUE, &attr, 0, NULL,
                              REG_OPTION_NON_VOLATILE, NULL );
        key_name[i] = end;
        if (status) return status;
        if (!end)
        {
            *key = next;
            return STATUS_SUCCESS;
        }
        NtClose( next );
    }
    return STATUS_OBJECT_PATH_SYNTAX_BAD;
}

#ifdef WINE_NX_AMD64
static NTSTATUS runtime_prepare_arm64ec(void)
{
    static const char key_path[] = "\\Registry\\Machine\\Software\\Microsoft\\Wow64\\amd64";
    WCHAR cpu_name[32];
    const char *cpu_module = runtime_fex ? "libarm64ecfex.dll" : "winebox64ec.dll";
    unsigned int i;
    UNICODE_STRING value = {0};
    HMODULE ntdll = NULL;
    HANDLE key;
    SIZE_T size;
    NTSTATUS status;
    TEB *teb = NtCurrentTeb();
    extern NTSTATUS wine_nx_prepare_arm64ec_ntdll( HMODULE );

    status = runtime_create_registry_path( key_path, &key );
    log_line( "[AMD64] CPU registry status=%08x", status );
    if (status) return status;
    for (i = 0; cpu_module[i]; i++) cpu_name[i] = cpu_module[i];
    cpu_name[i] = 0;
    status = NtSetValueKey( key, &value, 0, REG_SZ, cpu_name, (i + 1) * sizeof(WCHAR) );
    NtClose( key );
    if (status) return status;

    wine_nx_load_apiset_dll();
    status = map_pe_image( runtime_engine_ntdll[0] ? runtime_engine_ntdll : WINE_SYSTEM_DIR "/ntdll.dll",
                           (void **)&ntdll, &size );
    if (!status) status = virtual_relocate_module( ntdll );
    if (!status) status = wine_nx_prepare_arm64ec_ntdll( ntdll );
    log_line( "[AMD64] ARM64EC ntdll=%p status=%08x", ntdll, status );
    if (status) return status;
#ifdef __SWITCH2__
    extern void wine_nx_set_ec_ntdll_range( void *, SIZE_T );
    wine_nx_set_ec_ntdll_range( ntdll, size );
    /* The ARM64EC loader recurses through imports before Box64 runs. The
     * Switch syscall dispatcher also uses the caller's stack. Precommit
     * both main-thread stacks independently of the executable name. */
    if (horizon_uses_kaihen_guest_vm())
    {
        status = horizon_init_graphics_stack( teb, main_image_info.MaximumStackSize, main_image_info.CommittedStackSize );
        if (!status) log_line( "[AMD64] startup stacks native=%p..%p emulator=%p..%p",
                              teb->Tib.StackLimit, teb->Tib.StackBase,
                              (void *)teb->ChpeV2CpuAreaInfo->EmulatorStackLimit,
                              (void *)teb->ChpeV2CpuAreaInfo->EmulatorStackBase );
    }
    else
#endif
        status = init_thread_stack( teb, 0, main_image_info.MaximumStackSize, main_image_info.CommittedStackSize );
    if (status) return status;
    log_line( "[AMD64] loader ready: TEB=%p stack=%p CPU area=%p", teb, teb->Tib.StackBase,
              teb->ChpeV2CpuAreaInfo );
    return STATUS_SUCCESS;
}
#endif

/* Steam runs a game's install script once after installing it: the registry
 * values the game's launcher finds the game by, and its first settings copied
 * to the user's documents. A game installed here never had it run, so what it
 * asks for is done before the program starts, once. The mark is kept in the
 * registry the values went to: a registry that was reset gets them again, and
 * so does a game whose folder moved. Values are written as Steam writes them,
 * over what was there; a file already in the user's folder is never replaced. */
#define INSTALL_SCRIPT_MARKS "\\Registry\\Machine\\Software\\CorkDeck\\Install scripts"
#define INSTALL_SCRIPT_COPY_FILES 512
#define INSTALL_SCRIPT_COPY_DEPTH 6

static NTSTATUS install_script_set_value( HANDLE key, const char *name, ULONG type, const void *data, ULONG size )
{
    WCHAR wide[520];
    UNICODE_STRING value = {0};

    if (strlen( name ) >= ARRAY_SIZE(wide)) return STATUS_NAME_TOO_LONG;
    value.Buffer = wide;
    value.Length = ntdll_umbstowcs( name, strlen( name ), wide, ARRAY_SIZE(wide) ) * sizeof(WCHAR);
    value.MaximumLength = sizeof(wide);
    return NtSetValueKey( key, &value, 0, type, data, size );
}

static NTSTATUS install_script_set_string( const char *key_path, const char *name, const char *text )
{
    WCHAR wide[520];
    HANDLE key;
    NTSTATUS status;
    DWORD chars;

    if (strlen( text ) >= ARRAY_SIZE(wide)) return STATUS_BUFFER_OVERFLOW;
    if ((status = runtime_create_registry_path( key_path, &key ))) return status;
    chars = ntdll_umbstowcs( text, strlen( text ), wide, ARRAY_SIZE(wide) - 1 );
    wide[chars] = 0;
    status = install_script_set_value( key, name, REG_SZ, wide, (chars + 1) * sizeof(WCHAR) );
    NtClose( key );
    return status;
}

#ifdef __SWITCH2__
/* A minimal prefix never ran wineboot. Populate missing OS metadata for
 * programs checking Windows feature availability through the registry. */
static void runtime_seed_windows_version(void)
{
    static const char version[] = "\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion";
    static const char product[] = "\\Registry\\Machine\\System\\CurrentControlSet\\Control\\ProductOptions";
    static const struct { const char *path, *name, *text; DWORD number; } values[] =
    {
        {product, "ProductType", "WinNT", 0},
        {version, "CurrentBuild", "19045", 0},
        {version, "CurrentBuildNumber", "19045", 0},
        {version, "CurrentMinorVersionNumber", NULL, 0},
        {version, "CurrentMajorVersionNumber", NULL, 10},
        {version, "CurrentVersion", "6.3", 0}, /* legacy string on Windows 10 */
        {version, "ProductName", "Windows 10 Pro", 0},
        {version, "DisplayVersion", "22H2", 0}
    };
    HANDLE key = NULL;
    unsigned int i, added = 0;
    NTSTATUS status = STATUS_SUCCESS;

    for (i = 0; i < ARRAY_SIZE(values); i++)
    {
        WCHAR name[64], text[64];
        UNICODE_STRING value = {0};
        ULONG bytes;
        KEY_VALUE_PARTIAL_INFORMATION info;
        if (!i || values[i].path != values[i-1].path)
        {
            if (key) NtClose( key );
            if ((status = runtime_create_registry_path( values[i].path, &key ))) break;
        }
        value.Buffer = name;
        value.MaximumLength = sizeof(name);
        value.Length = ntdll_umbstowcs( values[i].name, strlen(values[i].name), name, ARRAY_SIZE(name) ) * sizeof(WCHAR);
        status = NtQueryValueKey( key, &value, KeyValuePartialInformation, &info, sizeof(info), &bytes );
        if (!status || status == STATUS_BUFFER_OVERFLOW || status == STATUS_BUFFER_TOO_SMALL)
        {
            status = STATUS_SUCCESS;
            continue;
        }
        if (status != STATUS_OBJECT_NAME_NOT_FOUND) break;
        if (values[i].text)
        {
            DWORD n = ntdll_umbstowcs( values[i].text, strlen(values[i].text), text, ARRAY_SIZE(text)-1 );
            text[n] = 0;
            status = install_script_set_value( key, values[i].name, REG_SZ, text, (n+1)*sizeof(WCHAR) );
        }
        else status = install_script_set_value( key, values[i].name, REG_DWORD, &values[i].number, sizeof(DWORD) );
        if (status) break;
        added++;
    }
    if (key) NtClose( key );
    log_line( "[WINVER] Windows 10 build 19045 defaults added=%u status=%08x", added, status );
}
#endif

/* Whether the mark kept for this installation is the one given. */
static int install_script_marked( const char *install_dir, const char *mark )
{
    struct { ULONG title, type, bytes; WCHAR data[40]; } info;
    WCHAR wide[520];
    UNICODE_STRING value = {0};
    HANDLE key;
    ULONG size = 0;
    NTSTATUS status;
    unsigned int i;

    if (strlen( install_dir ) >= ARRAY_SIZE(wide) || runtime_create_registry_path( INSTALL_SCRIPT_MARKS, &key )) return 0;
    value.Buffer = wide;
    value.Length = ntdll_umbstowcs( install_dir, strlen( install_dir ), wide, ARRAY_SIZE(wide) ) * sizeof(WCHAR);
    value.MaximumLength = sizeof(wide);
    status = NtQueryValueKey( key, &value, KeyValuePartialInformation, &info, sizeof(info), &size );
    NtClose( key );
    if (status || info.type != REG_SZ || info.bytes != (strlen( mark ) + 1) * sizeof(WCHAR)) return 0;
    for (i = 0; mark[i]; i++) if (info.data[i] != (unsigned char)mark[i]) return 0;
    return 1;
}

/* The file of a Windows path below 'dos_root', which is 'unix_root' here. */
static int install_script_unix_path( const char *dos, const char *dos_root, const char *unix_root,
                                     char *out, size_t size )
{
    size_t root = strlen( dos_root ), start = strlen( unix_root ), i;
    int n;

    if (strncasecmp( dos, dos_root, root ) || (dos[root] && dos[root] != '\\') || strstr( dos, ".." )) return 0;
    n = snprintf( out, size, "%s%s", unix_root, dos + root );
    if (n <= 0 || (size_t)n >= size) return 0;
    for (i = start; out[i]; i++) if (out[i] == '\\') out[i] = '/';
    while (i > start && out[i - 1] == '/') out[--i] = 0;
    return 1;
}

/* Every folder of the path past its first 'fixed' characters. */
static int install_script_make_folders( char *path, size_t fixed )
{
    struct stat st;
    char *p;

    for (p = path + fixed; ; p++)
    {
        char end = *p;

        if (end && end != '/') continue;
        if (p > path + fixed)
        {
            *p = 0;
            if (mkdir( path, 0777 ) && (stat( path, &st ) || !S_ISDIR( st.st_mode )))
            {
                *p = end;
                return 0;
            }
            *p = end;
        }
        if (!end) return 1;
    }
}

static int install_script_copy_file( const char *from, const char *to )
{
    char block[16384], part[800];
    FILE *in, *out;
    size_t n;
    int ok = 1;

    if (snprintf( part, sizeof(part), "%s.part", to ) >= (int)sizeof(part)) return 0;
    if (!(in = fopen( from, "rb" ))) return 0;
    if (!(out = fopen( part, "wb" )))
    {
        fclose( in );
        return 0;
    }
    while (ok && (n = fread( block, 1, sizeof(block), in ))) ok = fwrite( block, 1, n, out ) == n;
    if (ferror( in )) ok = 0;
    fclose( in );
    if (fclose( out )) ok = 0;
    if (ok && rename( part, to )) ok = 0;
    if (!ok) remove( part );
    return ok;
}

#ifdef __SWITCH2__
#include "wine_prefix_install.h"

static void runtime_install_framework( int wide )
{
    static const char key_name[] = "\\Registry\\Machine\\Software\\Microsoft\\.NETFramework";
    static const char *const roots[] = {"C:\\windows\\Microsoft.NET\\Framework\\",
                                        "C:\\windows\\Microsoft.NET\\Framework64\\"};
    static const char owner[] = "CorkDeckMonoRoot";
    struct { ULONG title, type, bytes; WCHAR data[64]; } info;
    WCHAR name[32], previous[64];
    UNICODE_STRING value = {0};
    ULONG bytes;
    HANDLE key;
    NTSTATUS status;
    int change = 1;

    if (access( wide ? WINE_NX_RUNTIME_WINDOWS "/mono/mono-2.0/bin/libmono-2.0-x86_64.dll"
                     : WINE_NX_RUNTIME_WINDOWS "/mono/mono-2.0/bin/libmono-2.0-x86.dll", R_OK )) return;
    if (runtime_create_registry_path( key_name, &key )) return;
    value.Buffer = name;
    value.MaximumLength = sizeof(name);
    value.Length = ntdll_umbstowcs( "InstallRoot", 11, name, ARRAY_SIZE(name) ) * sizeof(WCHAR);
    status = NtQueryValueKey( key, &value, KeyValuePartialInformation, &info, sizeof(info), &bytes );
    NtClose( key );
    /* Horizon currently shares the registry between both architectures.
     * Only switch an InstallRoot we originally provisioned ourselves. */
    if (!status)
    {
        if (info.type != REG_SZ || !install_script_marked( owner, "WineMono" )) return;
        int current;
        for (current = 0; current < 2; current++)
        {
            const char *root = roots[current];
            DWORD n = ntdll_umbstowcs( root, strlen( root ), previous, ARRAY_SIZE(previous)-1 );
            previous[n] = 0;
            if (info.bytes == (n+1)*sizeof(WCHAR) && !memcmp( info.data, previous, info.bytes )) break;
        }
        if (current == 2) return;
        change = wide != current;
    }
    else if (status != STATUS_OBJECT_NAME_NOT_FOUND) return;
    if (!runtime_install_framework_files( wide )) return;
    status = STATUS_SUCCESS;
    if (change)
    {
        status = install_script_set_string( INSTALL_SCRIPT_MARKS, owner, "WineMono" );
        if (!status) status = install_script_set_string( key_name, "InstallRoot", roots[wide] );
    }
    log_line( "[MONO] Framework root=%s status=%08x", roots[wide], (unsigned int)status );
}
#endif

struct install_script_copy
{
    unsigned int copied, kept, failed, seen;
};

static void install_script_copy_folder( const char *from, const char *to, unsigned int depth,
                                        struct install_script_copy *count )
{
    char source[768], target[768];
    struct dirent *entry;
    struct stat st;
    DIR *dir;

    if (!(dir = opendir( from )))
    {
        count->failed++;
        return;
    }
    while ((entry = readdir( dir )))
    {
        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        if (++count->seen > INSTALL_SCRIPT_COPY_FILES ||
            snprintf( source, sizeof(source), "%s/%s", from, entry->d_name ) >= (int)sizeof(source) ||
            snprintf( target, sizeof(target), "%s/%s", to, entry->d_name ) >= (int)sizeof(target) ||
            stat( source, &st ))
        {
            count->failed++;
            continue;
        }
        if (S_ISDIR( st.st_mode ))
        {
            if (depth >= INSTALL_SCRIPT_COPY_DEPTH || (mkdir( target, 0777 ) && errno != EEXIST)) count->failed++;
            else install_script_copy_folder( source, target, depth + 1, count );
        }
        else if (!S_ISREG( st.st_mode )) continue;
        else if (!stat( target, &st )) count->kept++;
        else if (install_script_copy_file( source, target )) count->copied++;
        else count->failed++;
    }
    closedir( dir );
}

static struct app_settings runtime_settings;

/* Local registrations have no Steam marker. Only consider an unambiguous
 * install script beside the executable, without searching parent folders. */
static int local_install_script_path( const char *base, char *path, size_t size )
{
    DIR *dir = opendir( base );
    struct dirent *entry;
    int found = 0;

    if (!dir) return 0;
    while ((entry = readdir( dir )))
    {
        const char *name = entry->d_name;
        size_t digits = strspn( name, "0123456789" );
        if (strcasecmp( name, "installscript.vdf" ) &&
            (!digits || digits > 10 || strcasecmp( name + digits, "_install.vdf" ))) continue;
        if (found || snprintf( path, size, "%s/%s", base, name ) >= (int)size)
        {
            found = 0;
            break;
        }
        found = 1;
    }
    closedir( dir );
    return found;
}

static void runtime_seed_local_install( const struct steam_script_plan *plan, const char *exe, const char *dir )
{
    const struct steam_script_op *values[2];
    unsigned count = steam_local_install_values( plan, exe, dir, values ), added = 0;
    NTSTATUS status;
    HANDLE key;

    if (!count) return;
    status = runtime_create_registry_path( values[0]->key, &key );
    if (!status)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            const struct steam_script_op *op = values[i];
            WCHAR wide[520];
            UNICODE_STRING name = {0};
            KEY_VALUE_PARTIAL_INFORMATION info;
            ULONG size;
            DWORD chars;

            name.Buffer = wide;
            name.MaximumLength = sizeof(wide);
            name.Length = ntdll_umbstowcs( op->name, strlen(op->name), wide, ARRAY_SIZE(wide) ) * sizeof(WCHAR);
            status = NtQueryValueKey( key, &name, KeyValuePartialInformation, &info, sizeof(info), &size );
            if (!status || status == STATUS_BUFFER_OVERFLOW || status == STATUS_BUFFER_TOO_SMALL)
            {
                status = STATUS_SUCCESS;
                continue;
            }
            if (status != STATUS_OBJECT_NAME_NOT_FOUND) break;
            chars = ntdll_umbstowcs( op->text, strlen(op->text), wide, ARRAY_SIZE(wide) - 1 );
            wide[chars] = 0;
            status = install_script_set_value( key, op->name, REG_SZ, wide, (chars + 1) * sizeof(WCHAR) );
            if (status) break;
            ++added;
        }
        NtClose( key );
    }
    log_line( "[INSTALL SCRIPT] local install metadata matched=%u added=%u status=%08x",
              count, added, (unsigned int)status );
}

static void runtime_apply_install_script( const char *target )
{
    static const char user_sid[] = "S-1-5-21-0-0-0-1000";
    char base[512], path[600], script[600], install_dir[512], language[32] = "", mark[32], line[128];
    struct steam_script_places places = {0};
    struct steam_script_plan *plan = NULL;
    struct install_script_copy copy = {0};
    unsigned int depth, i, values = 0, failed = 0;
    NTSTATUS status = 0;
    char *text = NULL, *slash;
    struct stat st;
    FILE *file;
    size_t size;
    int local, repair;

    /* The installation's folder: the one Steam's files were put in, which the
     * program may be some folders below. */
    if (target[1] == ':' || strlen( target ) >= sizeof(base)) return;
    local = launcher_is_local_game( RUNTIME_DIR, settings_owner( target ) );
#ifndef __SWITCH2__
    if (local) return;
#endif
    strcpy( base, target );
    for (depth = 0; ; depth++)
    {
        if (depth >= 8 || !(slash = strrchr( base, '/' ))) return;
        *slash = 0;
        if (local) break;
        snprintf( path, sizeof(path), "%s/autorun-steam-install.ini", base );
        if (!access( path, F_OK )) break;
    }
    if (local)
    {
        if (!local_install_script_path( base, path, sizeof(path) )) return;
    }
    else snprintf( path, sizeof(path), "%s/installscript.vdf", base );
    if (stat( path, &st ) || !S_ISREG( st.st_mode ))
    {
        if (local) return;
        /* Steam's metadata names the script, often after the application:
         * Mirror's Edge's is 17410_install.vdf. The installation marker keeps
         * that name; one made before it did is tried by the usual one. */
        char named[256] = "";
        unsigned int app = steam_install_app_id( target ), n;

        snprintf( path, sizeof(path), "%s/autorun-steam-install.ini", base );
        if ((file = fopen( path, "r" )))
        {
            while (fgets( line, sizeof(line), file ))
            {
                trim_line( line );
                if (!strncmp( line, "installscript=", 14 ) && strlen( line + 14 ) < sizeof(named))
                    strcpy( named, line + 14 );
            }
            fclose( file );
        }
        for (n = 0; named[n]; n++) if (named[n] == '\\') named[n] = '/';
        if (named[0] == '/' || strstr( named, ".." )) named[0] = 0;
        if (named[0]) snprintf( path, sizeof(path), "%s/%s", base, named );
        else if (app) snprintf( path, sizeof(path), "%s/%u_install.vdf", base, app );
        else return;
        if (stat( path, &st ) || !S_ISREG( st.st_mode )) return;
    }
    if (!st.st_size || st.st_size > STEAM_SCRIPT_MAX_BYTES || !launcher_dos_path( base, install_dir, sizeof(install_dir) ))
    {
        log_line( "[INSTALL SCRIPT] %s is not read: %lld bytes", path, (long long)st.st_size );
        return;
    }
    size = st.st_size;
    snprintf( script, sizeof(script), "%s", path );
    if (!(text = malloc( size )) || !(file = fopen( path, "rb" ))) goto done;
    i = fread( text, 1, size, file ) == size;
    fclose( file );
    if (!i) goto done;

    /* The language the game was installed in, as the local Steam library of
     * the program's folder was told it. */
    snprintf( path, sizeof(path), "%.*s/autorun-steam.ini", (int)(path_basename( target ) - target - 1), target );
    if (!local && (file = fopen( path, "r" )))
    {
        while (fgets( line, sizeof(line), file ))
        {
            trim_line( line );
            if (!strncmp( line, "language=", 9 ) && strlen( line + 9 ) < sizeof(language)) strcpy( language, line + 9 );
        }
        fclose( file );
    }
    /* Without the local library beside the program (a game of the old Steam.dll,
     * or with no Steamworks at all) the installation marker still says which
     * language was downloaded. */
    snprintf( path, sizeof(path), "%s/autorun-steam-install.ini", base );
    if (!local && !language[0] && (file = fopen( path, "r" )))
    {
        while (fgets( line, sizeof(line), file ))
        {
            trim_line( line );
            if (!strncmp( line, "language=", 9 ) && strlen( line + 9 ) < sizeof(language)) strcpy( language, line + 9 );
        }
        fclose( file );
    }
    /* The language the program was given for itself goes over both. */
    {
        const struct game_language *own = game_language_find( runtime_settings.values[APP_SET_GAME_LANGUAGE].text );

        if (own) snprintf( language, sizeof(language), "%s", own->steam );
    }

    places.install_dir = install_dir;
    places.documents = "C:\\users\\steamuser\\Documents";
    places.public_documents = "C:\\users\\Public\\Documents";
    places.app_data = "C:\\users\\steamuser\\AppData\\Roaming";
    places.local_app_data = "C:\\users\\steamuser\\AppData\\Local";
    places.windows = "C:\\windows";
    places.root_drive = "C:";
    places.user_sid = user_sid;
    places.language = language[0] ? language : "english";
    /* Version the prefix layout independently of individual NRO builds. */
#ifdef __SWITCH2__
    const char *layout = "ec2-";
#else
    const char *layout = "";
#endif
    snprintf( mark, sizeof(mark), "%s%016llx", layout,
              (unsigned long long)steam_install_script_mark( text, size, &places ) );
    repair = !local && (install_script_marked( install_dir, mark ) ||
                        (*layout && install_script_marked( install_dir, mark + strlen(layout) )));

    if (!(plan = malloc( sizeof(*plan) ))) goto done;
    if (!steam_install_script_plan( text, size, &places, plan ))
    {
        log_line( "[INSTALL SCRIPT] %s could not be read as a script", script );
        goto done;
    }
    if (local)
    {
        runtime_seed_local_install( plan, path_basename( target ), install_dir );
        goto done;
    }
    for (i = 0; i < plan->count; i++)
    {
        const struct steam_script_op *op = &plan->ops[i];
        char from[768], to[768];
        HANDLE key;

        /* A completed script can lose a value or a default file on a prefix
         * update. Seed only missing outputs. Keep explicit user settings. */
        if (repair && (op->kind == STEAM_SCRIPT_STRING || op->kind == STEAM_SCRIPT_DWORD))
        {
            WCHAR wide[520];
            UNICODE_STRING value = {0};
            ULONG bytes;
            if (strlen( op->name ) >= ARRAY_SIZE(wide)) { failed++; continue; }
            if (runtime_create_registry_path( op->key, &key )) { failed++; continue; }
            value.Buffer = wide;
            value.Length = ntdll_umbstowcs( op->name, strlen( op->name ), wide, ARRAY_SIZE(wide) ) * sizeof(WCHAR);
            value.MaximumLength = sizeof(wide);
            status = NtQueryValueKey( key, &value, KeyValuePartialInformation, NULL, 0, &bytes );
            NtClose( key );
            if (status != STATUS_OBJECT_NAME_NOT_FOUND)
            {
                if (status && status != STATUS_BUFFER_TOO_SMALL && status != STATUS_BUFFER_OVERFLOW) failed++;
                continue;
            }
        }
        switch (op->kind)
        {
        case STEAM_SCRIPT_KEY:
            if (!(status = runtime_create_registry_path( op->key, &key ))) NtClose( key );
            break;
        case STEAM_SCRIPT_STRING:
            status = install_script_set_string( op->key, op->name, op->text );
            break;
        case STEAM_SCRIPT_DWORD:
            if ((status = runtime_create_registry_path( op->key, &key ))) break;
            status = install_script_set_value( key, op->name, REG_DWORD, &op->number, sizeof(op->number) );
            NtClose( key );
            break;
        case STEAM_SCRIPT_COPY:
            /* From the game's own folder to the user's profile, and nowhere else. */
            if (!install_script_unix_path( op->key, install_dir, base, from, sizeof(from) ) ||
                !install_script_unix_path( op->text, "C:\\users", WINE_DRIVE_C "/users", to, sizeof(to) ))
            {
                plan->skipped++;
                continue;
            }
            if (stat( from, &st ) || !S_ISDIR( st.st_mode )) continue;  /* nothing shipped to copy */
            if (!install_script_make_folders( to, strlen( WINE_DRIVE_C ) )) copy.failed++;
            else install_script_copy_folder( from, to, 0, &copy );
            continue;
        }
        if (status)
        {
            failed++;
            log_line( "[INSTALL SCRIPT] %s \"%s\" was not written: status %08x", op->key, op->name, (unsigned int)status );
        }
        else values++;
    }
    failed += copy.failed;
    /* Marked when all of it is in place; what failed is tried again next time. */
    if (!failed && !install_script_marked( install_dir, mark ) &&
        (status = install_script_set_string( INSTALL_SCRIPT_MARKS, install_dir, mark )))
        log_line( "[INSTALL SCRIPT] the mark was not kept: status %08x", (unsigned int)status );
    log_line( "[INSTALL SCRIPT] %s: %u registry entries written, %u files copied to the user's folders, "
              "%u already there, %u entries left out, %u failed (language %s)",
              install_dir, values, copy.copied, copy.kept, plan->skipped, failed, places.language );
done:
    free( plan );
    free( text );
}

/* A PE32 CLR application can generate and patch executable pages without
 * needing the fixed-address alias. Only inspect the directory, never JIT
 * memory or the managed payload. Recompute the flag on each launch. */
static int managed_x86_image( const IMAGE_NT_HEADERS32 *nt, SIZE_T size )
{
    const IMAGE_DATA_DIRECTORY *clr;
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR ||
        nt->FileHeader.SizeOfOptionalHeader < FIELD_OFFSET( IMAGE_OPTIONAL_HEADER32,
            DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR + 1] )) return 0;
    clr = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    return clr->VirtualAddress && clr->Size >= 0x48 && clr->VirtualAddress < size &&
           clr->Size <= size - clr->VirtualAddress;
}

#ifdef __SWITCH2__
static int managed_amd64_image( const IMAGE_NT_HEADERS64 *nt, SIZE_T size )
{
    const IMAGE_DATA_DIRECTORY *clr;
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR ||
        nt->FileHeader.SizeOfOptionalHeader < FIELD_OFFSET( IMAGE_OPTIONAL_HEADER64,
            DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR + 1] )) return 0;
    clr = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    return clr->VirtualAddress && clr->Size >= 0x48 && clr->VirtualAddress < size &&
           clr->Size <= size - clr->VirtualAddress;
}

#endif

static int runtime_describe_image( void *module, SIZE_T size, void **entry )
{
    IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( module );
    IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt;
    IMAGE_DATA_DIRECTORY *imports;
    BOOL guest32;

    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC))
    {
        log_line( "[FAIL] mapped image has no recognized PE optional header" );
        return 0;
    }

    guest32 = nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    runtime_managed_x86 = guest32 && managed_x86_image( nt32, size );
    if (runtime_managed_x86 && runtime_fex)
        log_line( "[MONO] PE32 CLR image detected, automatic FEX policy checks writable code" );
#define IMAGE_FIELD(name) (guest32 ? nt32->OptionalHeader.name : nt->OptionalHeader.name)
    imports = guest32 ? &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] :
                        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    *entry = (char *)module + IMAGE_FIELD(AddressOfEntryPoint);

    main_image_info.TransferAddress = *entry;
    main_image_info.MaximumStackSize = IMAGE_FIELD(SizeOfStackReserve);
    main_image_info.CommittedStackSize = IMAGE_FIELD(SizeOfStackCommit);
    main_image_info.SubSystemType = IMAGE_FIELD(Subsystem);
    main_image_info.MajorSubsystemVersion = IMAGE_FIELD(MajorSubsystemVersion);
    main_image_info.MinorSubsystemVersion = IMAGE_FIELD(MinorSubsystemVersion);
    main_image_info.MajorOperatingSystemVersion = IMAGE_FIELD(MajorOperatingSystemVersion);
    main_image_info.MinorOperatingSystemVersion = IMAGE_FIELD(MinorOperatingSystemVersion);
    main_image_info.ImageCharacteristics = nt->FileHeader.Characteristics;
    main_image_info.DllCharacteristics = IMAGE_FIELD(DllCharacteristics);
    main_image_info.Machine = nt->FileHeader.Machine;
    main_image_info.ImageContainsCode = TRUE;
    main_image_info.ImageFlags = 0;
    if (IMAGE_FIELD(DllCharacteristics) & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE)
        main_image_info.ImageDynamicallyRelocated = 1;
    main_image_info.LoaderFlags = IMAGE_FIELD(LoaderFlags);
    main_image_info.ImageFileSize = IMAGE_FIELD(SizeOfImage);
    main_image_info.CheckSum = IMAGE_FIELD(CheckSum);

    /* The dynarec sizes its first code arena from this: the heap has a large
     * block to give now, and will not have one later (wow64_box64_dynarec.c). */
    {
        extern size_t wine_nx_box64_image_size __attribute__((weak));

        if (&wine_nx_box64_image_size) wine_nx_box64_image_size = size;
    }
    log_line( "[IMAGE] base=%p size=0x%lx preferred=0x%llx entry_rva=0x%x machine=0x%x",
              module, (unsigned long)size,
              (unsigned long long)IMAGE_FIELD(ImageBase),
              IMAGE_FIELD(AddressOfEntryPoint), nt->FileHeader.Machine );
    /* A program with no relocations only works at the address it was linked for. */
    {
        const IMAGE_DATA_DIRECTORY *relocs = guest32 ?
            &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] :
            &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        runtime_guest_image = (struct nx_guest_image){0};
        if ((ULONG_PTR)module != (ULONG_PTR)IMAGE_FIELD(ImageBase) &&
            (!relocs->Size || (nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED)) &&
            !(IMAGE_FIELD(DllCharacteristics) & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE))
        {
#ifdef __SWITCH2__
            if (guest32 && runtime_fex && horizon_uses_kaihen_guest_vm() &&
                nt->FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
                access( RUNTIME_DIR "/disable-guest-image.txt", F_OK ) != 0)
            {
                void *start, *limit;
                struct nx_guest_image a = { nt32->OptionalHeader.ImageBase, (uintptr_t)module, nt32->OptionalHeader.SizeOfImage };
                horizon_get_address_space_limits( &start, &limit );
                if (!nx_image_valid(a) || (uintptr_t)module != a.host || a.size > size ||
                    (uint64_t)a.guest + a.size > (uintptr_t)start || IMAGE_FIELD(AddressOfEntryPoint) >= a.size)
                {
                    log_line( "[GUEST-IMAGE] unsafe range guest=%x host=%p size=%x view=%lx floor=%p",
                              a.guest, module, a.size, (unsigned long)size, start );
                    return 0;
                }
                runtime_guest_image = a;
#ifdef WINE_NX_FEX
                nx_crash_guest_image(a.guest, a.size);
                __atomic_store_n(&guest_image_trace, 1, __ATOMIC_RELAXED);
#endif
                log_line( "[GUEST-IMAGE] guest=%08x host=%08x size=%x floor=%p", a.guest, a.host, a.size, start );
            }
            else
#endif
            {
                log_line( "[IMAGE] this program cannot be moved: no relocations, linked for 0x%llx, mapped at %p.",
                          (unsigned long long)IMAGE_FIELD(ImageBase), module );
#ifdef __SWITCH2__
                if (guest32) return 0;
#endif
            }
        }
    }
    /* Fixed-address images still need their preferred guest address. */
    {
        const IMAGE_DATA_DIRECTORY *relocs = guest32 ?
            &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] :
            &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        log_line( "[IMAGE] subsystem=%u dll_char=0x%x imports=0x%x/0x%x sections=%u relocs=0x%x/0x%x (%s)",
                  IMAGE_FIELD(Subsystem), IMAGE_FIELD(DllCharacteristics),
                  imports->VirtualAddress, imports->Size, nt->FileHeader.NumberOfSections,
                  relocs->VirtualAddress, relocs->Size,
                  relocs->Size ? "relocatable" : "fixed-address image" );
    }
    return 1;
#undef IMAGE_FIELD
}

/***********************************************************************
 * Leaving the process
 *
 * The homebrew loader takes the process back when main returns, unmaps this
 * program and resets the heap. Pages the graphics driver lent to nvservices are
 * pages the kernel will not let it reset: it gives up with InvalidMemoryState
 * (0xd401) and writes a crash report naming hbl. Ending the process instead is
 * no better, because the loader runs inside the album applet and killing that
 * leaves the system to notice on its own.
 *
 * So the lent pages go back first, by closing the driver session, and the
 * program then leaves the ordinary way.
 */
static void log_step( const char *step )
{
    log_line( "[EXIT] %s", step );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

/* What the loader had already lent out when this program started: it maps its
 * own NRO out of the heap, so those pages read as borrowed and are its business.
 * Anything lent that is not one of these was lent by this program, and is what
 * the loader will refuse to reset. */
#define LOADER_LENT_MAX 32
static struct { u64 addr, size; } loader_lent[LOADER_LENT_MAX];
static int loader_lent_count;

static int lent_by_loader( u64 addr, u64 size )
{
    int i;

    for (i = 0; i < loader_lent_count; i++)
        if (loader_lent[i].addr == addr && loader_lent[i].size == size) return 1;
    return 0;
}

/* Regions the loader cannot cope with: pages lent to another process, and heap
 * pages carrying an attribute of any kind. The loader reads the next program
 * into the whole heap in one file read, and the kernel maps that buffer into the
 * filesystem process for the length of the call, which it refuses over a page
 * that is not plain memory. Logs them when report is set, saying which were
 * already there when this program started, and returns how many there are; ours
 * come back through mine when it is given. */
static int memory_left_behind_ex( int report, int *mine )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0;
    int lines = 0, regions = 0, ours = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        /* The loader's own module pages carry MemAttr_IsPermissionLocked and are
         * its business; the heap is the part it has to be able to use. */
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) ||
            (info.type == MemType_Heap && info.attr))
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";
            int loaders = lent_by_loader( info.addr, info.size );

            /* Every one of ours is named: whatever is left is what the next run
             * has to give back, and there is no telling beforehand how many. */
            if (report && (!loaders || lines < 8) && lines < 96)
            {
                log_line( "[EXIT] still held: %010llx-%010llx %lluKB %s perm=%x attr=%x%s%s%s%s",
                          (unsigned long long)info.addr, (unsigned long long)(info.addr + info.size),
                          (unsigned long long)(info.size / 1024), type,
                          (unsigned)info.perm, (unsigned)info.attr,
                          info.attr & MemAttr_IsDeviceMapped ? " device" : "",
                          info.attr & MemAttr_IsBorrowed ? " borrowed" : "",
                          info.attr & MemAttr_IsUncached ? " uncached" : "",
                          loaders ? " (the loader's)" : "" );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
                if (!loaders && (info.attr & MemAttr_IsBorrowed))
                {
                    unsigned handle;
                    uintptr_t entry;
                    size_t size;
                    if (wine_nx_borrowed_stack( info.addr, info.size, &handle, &entry, &size ))
                        log_line( "[EXIT] native stack handle=%x entry=%p size=%zu", handle, (void *)entry, size );
                }
#endif
                lines++;
            }
            if (!loaders) ours++;
            regions++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (mine) *mine = ours;
    return regions;
}

static int memory_left_behind( int report )
{
    return memory_left_behind_ex( report, NULL );
}

/* Remembers what the loader had lent when this program started, so the end can
 * tell the loader's own pages from the ones this program failed to give back. */
static void note_loader_lent_memory( void )
{
    u64 address = 0;

    loader_lent_count = 0;
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) &&
            loader_lent_count < LOADER_LENT_MAX)
        {
            loader_lent[loader_lent_count].addr = info.addr;
            loader_lent[loader_lent_count].size = info.size;
            loader_lent_count++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* The whole address space, to compare what this program leaves behind with what
 * it was given: the loader undoes its own mappings when the program returns,
 * and refuses when a region is not in the state it expects. */
static void log_memory_map( const char *when )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0, heap_base = 0, heap_size = 0;
    int lines = 0;

    svcGetInfo( &heap_base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0 );
    svcGetInfo( &heap_size, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0 );
    log_line( "[MAP] %s: heap region %010llx+%lluKB", when, (unsigned long long)heap_base,
              (unsigned long long)(heap_size / 1024) );
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type != MemType_Unmapped && lines < 40)
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";

            log_line( "[MAP] %s: %010llx-%010llx %s perm=%x attr=%x", when, (unsigned long long)info.addr,
                      (unsigned long long)(info.addr + info.size), type, (unsigned)info.perm, (unsigned)info.attr );
            lines++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* Says how much is lent away at a point in the start-up, so the step that lends
 * it can be told apart from the ones that do not. */
static void log_lent_memory( const char *after )
{
    u64 address = 0, total = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped))
        {
            regions++;
            total += info.size;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    log_line( "[MEM] after %s: %d regions lent away, %llu KB", after, regions, (unsigned long long)(total / 1024) );
}

/* A line the card has before the next step runs: the flusher thread is gone by
 * the time these are written, so a step that never returns would otherwise take
 * its own account of itself with it. */
static void log_flushed( const char *fmt, ... )
{
    char line[320];
    va_list args;

    va_start( args, fmt );
    vsnprintf( line, sizeof(line), fmt, args );
    va_end( args );
    log_line( "%s", line );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

static int device_regions( void );

/* Mesa says which driver session it is closing; on the card before the next one
 * starts, so a log that stops names the one that did not come back. The count
 * is what the stage before it left, which is how much each one gave back. */
static void log_graphics_step( const char *what )
{
    char line[96];

    snprintf( line, sizeof(line), "closing the %s session, %d pages still with the GPU",
              what, device_regions() );
    log_step( line );
}

/* Heap pages the GPU still has: Mesa registers its buffers with nvservices, and
 * the game that owned them is gone without giving them back. */
static int device_regions( void )
{
    u64 address = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & MemAttr_IsDeviceMapped) regions++;
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    return regions;
}

/* The screen's own buffers: libnx registers the text console's and Wine's
 * framebuffer with the graphics driver, so each is heap the GPU holds and each
 * counts as one open of the driver session. Nothing may draw afterwards. */
static void release_screen_buffers( void )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready)
    {
        framebufferClose( &wine_nx_fb );
        wine_nx_fb_ready = 0;
        wine_nx_fb_pending_bits = NULL;
        wine_nx_fb_pending_stride = 0;
        wine_nx_fb_pending_dirty = 0;
        log_line( "[EXIT] framebuffer closed" );
    }
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    /* A program's OpenGL or Vulkan surface that was never destroyed left its
     * images with the display, which holds them -- and through them the driver's
     * buffers -- until the window they were configured on lets them go. */
    nwindowReleaseBuffers( nwindowGetDefault() );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* A step of the closing that waits on something outside this program, run on a
 * thread of its own so that it cannot take the way out with it: libnx waits
 * inside the driver close for nvservices to unmap the transfer memory, and that
 * wait has no end -- build 161 stopped there and the console never came back.
 * A step that does not finish now costs its few seconds and a line in the log,
 * and the thread it was left on shows in what is still lent out. */
struct closing_step
{
    void (*run)( void );
    volatile int done;
};

static void *closing_step_thread( void *arg )
{
    struct closing_step *step = arg;

    step->run();
    __atomic_store_n( &step->done, 1, __ATOMIC_RELEASE );
    return NULL;
}

/* Returns whether the step ran to the end within seconds. */
static int run_closing_step( void (*run)( void ), int seconds, const char *what )
{
    struct closing_step *step = calloc( 1, sizeof(*step) );  /* left behind if it hangs */
    pthread_t thread;
    int i;

    if (!step) return 0;
    step->run = run;
    log_flushed( "[EXIT] %s", what );
    if (pthread_create( &thread, NULL, closing_step_thread, step ))
    {
        log_flushed( "[EXIT] no thread to %s on", what );
        free( step );
        return 0;
    }
    for (i = 0; i < seconds * 20 && !__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ); i++)
        svcSleepThread( 50000000LL );
    if (!__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ))
    {
        log_flushed( "[EXIT] %s did not finish in %d s", what, seconds );
        return 0;
    }
    pthread_join( thread, NULL );
    free( step );
    return 1;
}

/* Closing the last nvdrv session is what makes nvservices give a process's
 * buffers back, and it is also what returns the driver's own 8 MB transfer
 * memory, which comes out of this heap. libnx counts the opens -- the text
 * console, Wine's framebuffer and Mesa each took one -- and ignores a close once
 * the count is at zero, so this closes it more often than it was opened. */
static void close_graphics_driver( void )
{
    int i;

    for (i = 0; i < 16; i++) nvExit();
}

/* mesa-switch (u_queue.c): Mesa's worker threads, which take 8 MB stacks of
 * heap on this platform (u_thread.c), and are ended and joined the way its own
 * atexit handler ends them. */
static void stop_mesa_workers( void )
{
    extern void util_queue_kill_all_threads( void ) __attribute__((weak));

    if (&util_queue_kill_all_threads) util_queue_kill_all_threads();
}

/* Gives the graphics driver's pages back: the buffers of the screen, then the
 * driver taken apart object by object, then the session itself. */
static void release_lent_memory( void )
{
    /* mesa-switch (nouveau_horizon_runtime.c): closes the driver sessions
     * whatever still holds them, which is the only way left once the program
     * that owned the buffers has gone without freeing them. */
    extern void nouveau_horizon_runtime_shutdown( void (*step)( const char *what ) ) __attribute__((weak));
    int before = device_regions(), i;

    /* The screen first: the text console and Wine's framebuffer are buffers of
     * libnx's own, registered with the driver, and each holds one open. */
    release_screen_buffers();
    log_flushed( "[QUIT] the screen gave its buffers back: %d pages with the GPU, was %d",
                 device_regions(), before );
    if (&nouveau_horizon_runtime_shutdown) nouveau_horizon_runtime_shutdown( log_graphics_step );
    log_flushed( "[QUIT] the driver was taken apart: %d pages with the GPU, was %d",
                 device_regions(), before );
    run_closing_step( close_graphics_driver, 5, "closing the driver session" );
    /* nvservices unmaps on its own, a moment after the session closes. */
    for (i = 0; i < 40 && device_regions(); i++) svcSleepThread( 50000000LL );
    log_flushed( "[QUIT] graphics driver closed: %d pages held by the GPU, was %d",
                 device_regions(), before );
}

/* The graphics driver's buffers are marked uncached while it has them, by
 * libnx's nvMapCreate, and the mark is taken off again by nvMapClose. The
 * program that owned them never got that far, and closing the driver's session
 * gives the pages back without touching the mark. It has to go: the loader reads
 * the next program into the whole heap in one file read, and the kernel refuses
 * to lend the filesystem process a buffer with a marked page anywhere in it --
 * InvalidCurrentMemory, which the loader then stops the console with. Returns
 * how many it could not clear. */
static int clear_heap_attributes( void )
{
    u64 address = 0, bytes = 0;
    int cleared = 0, refused = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type == MemType_Heap && (info.attr & MemAttr_IsUncached))
        {
            if (R_SUCCEEDED( svcSetMemoryAttribute( (void *)(uintptr_t)info.addr, info.size,
                                                    MemAttr_IsUncached, 0 ) ))
            {
                bytes += info.size;
                cleared++;
            }
            else refused++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (cleared || refused)
        log_flushed( "[QUIT] %d uncached heap regions made plain again, %lluKB, %d refused",
                     cleared, (unsigned long long)(bytes / 1024), refused );
    return refused;
}

/* Gives the pages back and says what is left; nonzero when the loader will
 * still refuse to clean up. */
static int leave_cleanly( void )
{
#ifdef __SWITCH2__
    clear_engine_unlock();
#endif
    int left = memory_left_behind( 0 ), after;

    lan_log_stop(); /* Optional read-only diagnostics must release its socket/thread. */
    wine_nx_sd_cache_flush();
    /* Services opened for the whole run hold heap pages of their own: the
     * sockets take a transfer memory at start-up and nothing ever gave it back.
     * Close them and say what each one returns, so the one that matters shows. */
    socketExit();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] sockets closed: %d regions lent, was %d", after, left );
    left = after;
    stop_log_flusher();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] flusher thread ended: %d regions lent, was %d", after, left );
    left = after;
    log_memory_map( "exit" );
    log_step( "leaving through the loader" );
    return left;
}

/***********************************************************************
 * Returning to the launcher
 *
 * Horizon cannot end one thread from another, so each ends itself at its next
 * system call, and the main thread jumps back to where it started the program.
 * With every thread gone and every service closed, the loader can take the
 * process back and start this program again, which opens the launcher.
 */
volatile int wine_nx_quit_requested;
/* libnx's weak default is 0: when this program ends, leave through the loader.
 * 1 closes the application itself, the way the HOME menu closes it. Set at the
 * end of return_to_launcher, so only the way out chooses it. */
u32 __nx_applet_exit_mode = 0;
static jmp_buf quit_jump;
static int quit_jump_ready;
static char own_nro[512];

static int launcher_schedule_restart(void)
{
    return envHasNextLoad() && R_SUCCEEDED( envSetNextLoad( RUNTIME_DIR "/wine-nx-runtime.nro",
                                                           RUNTIME_DIR "/wine-nx-runtime.nro" ) );
}

/* Called wherever a thread can leave off what it is doing. Never returns while
 * a quit is under way: the thread it is called on ends, or, for the one that
 * started the program, unwinds to main. */
static volatile int quit_go;        /* the parked threads may end */
/* libnx has no pthread_detach, so a thread's stack is given back only when it is
 * joined. Each one that ends leaves itself here to be joined. */
#define QUIT_JOIN_MAX 256
static pthread_t quit_joinable[QUIT_JOIN_MAX];
static volatile int quit_joinable_count;
#ifdef __SWITCH2__
/* Release parked workers in small groups so that dozens of libounce
 * pthread destructors do not all contend for the same locks at once. */
static int quit_release_limit;
static unsigned int quit_deferred_handle;
#endif

/* A thread that has stopped where it can be ended waits here. It ends only once
 * every one of the program's threads has arrived: a thread ended while another
 * is still running takes a lock or a buffer with it, and the program is left
 * unable to go on. If they do not all arrive, they all carry on instead. */
void wine_nx_quit_point( void )
{
    extern BOOL wine_nx_in_uninterrupted_section(void);
    unsigned int left = 0;
    int i;

    if (!wine_nx_quit_requested) return;
    /* A nested server request can reach a quit point while Wine holds the
     * virtual-memory lock. Let the operation leave its critical section. */
    if (wine_nx_in_uninterrupted_section())
    {
#ifdef __SWITCH2__
        /* Don't take a log or SD lock inside a Wine critical section. */
        __atomic_store_n( &quit_deferred_handle, threadGetCurHandle(), __ATOMIC_RELAXED );
#endif
        return;
    }
    if (!quit_jump_ready || !log_main_thread_set || !pthread_equal( pthread_self(), log_main_thread ))
    {
        int waited;

        wine_nx_thread_parked( 1 );
#ifdef __SWITCH2__
        if (!manual_quit()) log_line( "[QUIT] parked worker handle=%x", threadGetCurHandle() );
#endif
        /* Bounded: if the thread that started the program never gets to decide,
         * this one goes back to what it was doing rather than wait for ever. */
        for (waited = 0; wine_nx_quit_requested && !quit_go && waited < 1600; waited++)
            svcSleepThread( 5000000LL );
        if (quit_go)
        {
            int slot = __atomic_fetch_add( &quit_joinable_count, 1, __ATOMIC_SEQ_CST );

#ifdef __SWITCH2__
            if (manual_quit())
                while (slot < QUIT_JOIN_MAX && slot >= __atomic_load_n( &quit_release_limit, __ATOMIC_ACQUIRE ))
                    svcSleepThread( 2000000LL );
#endif
            if (slot < QUIT_JOIN_MAX) quit_joinable[slot] = pthread_self();
            if (wine_nx_thread_unregister) wine_nx_thread_unregister();
            pthread_exit( NULL );
        }
        wine_nx_thread_parked( 0 );
        return;
    }
#ifdef __SWITCH2__
    if (manual_quit()) nx_cpu_stop(1);
    else log_line( "[QUIT] main thread reached shutdown barrier handle=%x", threadGetCurHandle() );
#endif
    int parked = -1;
    /* The thread that started the program waits here, inside the system call it
     * was making, for the others to park. */
    for (i = 0; i < 500; i++)
    {
        parked = wine_nx_threads_parked( &left );
        if (parked == (int)left) break;
        wine_nx_threads_wake();
        svcSleepThread( 10000000LL );
    }
    log_line( "[QUIT] %d of the program's %u threads parked after %d ms",
              parked, left, i * 10 );
    if (parked != (int)left)
    {
#ifdef __SWITCH2__
        if (manual_quit())
        {
            /* Never tear down images beneath a worker that failed to park. */
            hen_health_phase( 9 );
            wine_nx_threads_report_unparked();
            log_line( "[QUIT] workers still active, closing host without loader reuse" );
            wine_nx_sd_cache_flush();
            hen_health_stop();
            svcExitProcess();
        }
#endif
        /* Not all of them: nothing has ended, so the program carries on. */
        wine_nx_threads_report_unparked();
        __atomic_store_n( (int *)&wine_nx_quit_requested, 0, __ATOMIC_SEQ_CST );
        log_line( "[QUIT] not all of them stopped; the program keeps running" );
        return;
    }
#ifdef __SWITCH2__
    if (manual_quit())
    {
        /* End periodic work before releasing workers that own Wine state. */
        __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELEASE );
        hen_health_phase( 2 );
    }
#endif
    __atomic_store_n( (int *)&quit_go, 1, __ATOMIC_SEQ_CST );
    for (i = 0; i < 200 && wine_nx_threads_program(); i++)
    {
#ifdef __SWITCH2__
        if (manual_quit())
        {
            __atomic_store_n( &quit_release_limit, (i + 1) * 4, __ATOMIC_RELEASE );
            if (!(i % 20)) hen_health_phase( 20 + i / 20 );
        }
#endif
        svcSleepThread( 10000000LL );
    }
#ifdef __SWITCH2__
    __atomic_store_n( &quit_release_limit, QUIT_JOIN_MAX, __ATOMIC_RELEASE );
#endif
#ifdef __SWITCH2__
    if (manual_quit()) hen_health_phase( 12 );
    else
#endif
        log_line( "[QUIT] %u of the program's threads left after letting them end", wine_nx_threads_program() );
    quit_jump_ready = 0;
    longjmp( quit_jump, 1 );
}

/* + and - held together. The threads take it from here. */
static void request_shutdown( const char *why, int manual )
{
#ifdef __SWITCH2__
    static int claimed;
    if (__atomic_exchange_n( &claimed, 1, __ATOMIC_ACQ_REL )) return;
    if (manual)
    {
        __atomic_store_n( &manual_quit_tick, armGetSystemTick(), __ATOMIC_RELEASE );
        hen_health_phase( 1 );
        __atomic_store_n( &wine_nx_quit_requested, 1, __ATOMIC_RELEASE );
        /* The caller can be the timeout thread. Do not log or wait here. */
        return;
    }
#else
    (void)manual;
#endif
    if (__atomic_exchange_n( (int *)&wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST )) return;
    log_line( "[QUIT] %s; ending %u threads to return to the launcher", why, wine_nx_threads_other() );
    wine_nx_threads_wake();
}

void wine_nx_request_quit( const char *why )
{
    request_shutdown( why, 1 );
}

/* Wine calls this where it used to park after the program it ran terminated.
 * It cannot return to main from there, so the kernel ends the process. */
void wine_nx_leave_process( const char *why )
{
    log_line( "[EXIT] %s; returning to the launcher", why );
#ifdef __SWITCH2__
    queue_self_restart();
#endif
    /* The same road as the chord: the threads stop, this one parks with them if
     * it is not the one that started the program, and that one takes over. */
    request_shutdown( why, 0 );
#ifdef __SWITCH2__
    {
        extern void horizon_wake_shutdown_waiters(void);
        horizon_wake_shutdown_waiters();
    }
#endif
    wine_nx_quit_point();
    /* Only here when the threads would not all stop, or there is no way back to
     * main. On Switch 2 let Horizon close the process's resources together. */
#ifdef __SWITCH2__
    log_line( "[QUIT] last worker deferred inside critical section=%x",
              __atomic_load_n( &quit_deferred_handle, __ATOMIC_RELAXED ) );
    wine_nx_threads_report_unparked();
#endif
    log_line( "[EXIT] the launcher cannot be reached from here; closing" );
#ifndef __SWITCH2__
    leave_cleanly();
#else
    nx_cpu_stop(1);
#endif
    svcExitProcess();
    __builtin_unreachable();
}

/* Every thread the program left has to end before the loader takes over. Waits
 * for them, closes what the runtime opened, and asks the loader for this
 * program again, with no arguments, which is what opens the launcher. */
/***********************************************************************
 * Thread-local pages
 *
 * The kernel keeps each thread's local storage in a page it maps itself, eight
 * threads to a page, and places a new page at random in the code region when a
 * new thread finds no free slot. The program's memory is reserved in this
 * process's bookkeeping only, so to the kernel it is free, and on a 32-bit
 * address space the random search often lands in it: The Sims 2 had a page put
 * in the middle of 4 MB it had reserved, could not commit the 4 MB, and wrote
 * through them anyway. An empty page is given back and a new thread takes a
 * slot in an existing page first, so once the program's image is mapped
 * placeholder threads fill every slot the process can have, one per page stays
 * behind to keep its page, and those pages are taken out of the program's
 * reservations. Threads made later take slots in pages already out of its way.
 */
#define TLS_PLACEHOLDERS_MAX 96   /* Horizon's thread limit for an application */

static Thread tls_threads[TLS_PLACEHOLDERS_MAX];
static unsigned long long tls_page[TLS_PLACEHOLDERS_MAX];
static unsigned char tls_keep[TLS_PLACEHOLDERS_MAX];
static unsigned int tls_count;
static UEvent tls_trimmed, tls_released;

static void tls_placeholder( void *arg )
{
    unsigned int index = (unsigned int)(uintptr_t)arg;

    __atomic_store_n( &tls_page[index], (unsigned long long)(uintptr_t)armGetTls() & ~0xfffull,
                      __ATOMIC_RELEASE );
    waitSingle( waiterForUEvent( &tls_trimmed ), UINT64_MAX );
    if (!__atomic_load_n( &tls_keep[index], __ATOMIC_ACQUIRE )) return;
    waitSingle( waiterForUEvent( &tls_released ), UINT64_MAX );
}

static void hold_thread_local_pages( void )
{
    extern unsigned int horizon_drop_thread_local_pages( unsigned int *found );
    unsigned int i, j, kept = 0, found = 0, dropped;
    Result rc = 0;

    ueventCreate( &tls_trimmed, false );
    ueventCreate( &tls_released, false );
    for (i = 0; i < TLS_PLACEHOLDERS_MAX; i++)
    {
        /* 0x3b, the lowest priority an application may give a thread on cores
         * 0 to 2 -- 0x3f is core 3's, and build 238 was refused all 96. All
         * they do is wait. Their stacks are libnx's, mapped where it keeps
         * stacks, clear of the program's memory. */
        if (R_FAILED( rc = threadCreate( &tls_threads[i], tls_placeholder, (void *)(uintptr_t)i, NULL, 0x2000, 0x3b, -2 ) ))
            break;
        if (R_FAILED( threadStart( &tls_threads[i] ) ))
        {
            threadClose( &tls_threads[i] );
            break;
        }
        while (!__atomic_load_n( &tls_page[i], __ATOMIC_ACQUIRE )) svcSleepThread( 100000 );
    }
    tls_count = i;
    for (i = 0; i < tls_count; i++)
    {
        for (j = 0; j < i; j++)
            if (tls_keep[j] && tls_page[j] == tls_page[i]) break;
        if (j == i)
        {
            tls_keep[i] = 1;
            kept++;
        }
    }
    ueventSignal( &tls_trimmed );
    for (i = 0; i < tls_count; i++)
    {
        if (tls_keep[i]) continue;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    dropped = horizon_drop_thread_local_pages( &found );
    log_line( "[TLS] %u placeholder threads (the next refused: rc=%#x), %u kept to hold a thread-local page "
              "each; of %u such pages below 4 GB, %u were inside the program's reserved memory and were taken "
              "out of it", tls_count, rc, kept, found, dropped );
}

/* Before the loader takes the process back: the placeholders' stacks are on
 * the heap it resets. */
static void release_thread_local_pages( void )
{
    unsigned int i;

    if (!tls_count) return;
    ueventSignal( &tls_released );
    for (i = 0; i < tls_count; i++)
    {
        if (!tls_keep[i]) continue;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    tls_count = 0;
}

/* Autorun's components setup (tools/autorun_setup.c): what wineboot registers
 * on a computer -- DirectShow, DirectX Media Objects, the MP3 decoder -- run
 * once before the first program on a card, and again when a build raises the
 * version. The mark is kept with the registry it wrote to, so a card whose
 * registry was reset runs it again. */
#define COMPONENTS_VERSION 1
#define COMPONENTS_SETUP   WINE_NX_RUNTIME_WINDOWS "/autorun-setup.exe"
#define COMPONENTS_DONE    WINE_NX_RUNTIME_ROOT "/registry/components-1.done"
static char runtime_after_components[512];

/* NtTerminateProcess accepts every DWORD, including mscoree's -1. Keep the
 * legacy value for setup/chain decisions but track actual exits separately. */
unsigned int wine_nx_program_exit_code = ~0u;
unsigned int wine_nx_program_exited;

/* Keep the selected program in memory until setup has exited. A crash during
 * setup must leave the next startup free to open the library. */
static void run_components_first( char *target, size_t size )
{
    const char *name = strrchr( target, '/' );

    if (!access( COMPONENTS_DONE, F_OK ) || access( COMPONENTS_SETUP, F_OK )) return;
    if (!strcasecmp( target, COMPONENTS_SETUP )) return;
    if (!envHasNextLoad() || !own_nro[0])
    {
        log_line( "[SETUP] Windows components not set up yet; this loader cannot start Autorun again, so "
                  "%s goes first", name ? name + 1 : target );
        return;
    }
    snprintf( runtime_after_components, sizeof(runtime_after_components), "%s", target );
    log_line( "[SETUP] first program on this card: setting up Windows components before %s",
              name ? name + 1 : target );
    snprintf( target, size, "%s", COMPONENTS_SETUP );
}

static void session_finish( void );
static void report_finish( void );
static void report_recover( void );

#ifdef __SWITCH2__
/* libounce runs its normal finalizers before calling the NRO exit function. */
static NX_NORETURN void exit_host_process( int result )
{
    (void)result;
    svcExitProcess();
}

/* An NRO normally hands its heap back to the loader. If resources are
 * still lent, request libounce's application exit instead. Its applet
 * cleanup replaces our fallback when it can notify the system. */
static int finish_host_application( const char *reason )
{
    __nx_applet_exit_mode = 1;
    envSetExitFuncPtr( exit_host_process );
    log_step( reason );
    wine_nx_sd_cache_flush();
    return 0;
}

static int finish_manual_quit( unsigned int failed_code_unmaps )
{
    /* Return through main so libounce can notify HOS of a normal app exit.
     * The SDK installs the application exit callback during applet cleanup.
     * If it cannot, never hand the interrupted Vulkan heap to the loader. */
    if (failed_code_unmaps)
    {
        hen_health_phase( 11 );
        hen_health_stop();
        exit_host_process( 0 );
    }
    hen_health_phase( 7 );
    if (!hen_health_stop()) exit_host_process( 0 );
    socketExit();
    if (!stop_stall_watch()) exit_host_process( 0 );
    return finish_host_application( "manual quit complete, returning through libounce application exit" );
}
#endif

static int return_to_launcher( void )
{
#ifdef __SWITCH2__
    clear_engine_unlock();
#endif
    int i, workers_stopped, still_lent = 0;
    unsigned int failed_code_unmaps = 0;

#ifdef __SWITCH2__
    nx_cpu_stop(1);
    if (manual_quit()) hen_health_phase( 13 );
#endif
    lan_log_stop(); /* Join diagnostics before runtime teardown and loader restart. */
#ifdef __SWITCH2__
    if (manual_quit())
    {
        hen_health_phase( 3 );
        /* Stop periodic registry, profiling and screen work before closing
         * the services it calls. Keep the input watchdog and UDP alive. */
        __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELEASE );
    }
    else if (!hen_health_stop())
    {
        log_line( "[EXIT] health worker unresponsive; closing host process" );
        exit_host_process( 0 );
    }
#endif
#ifdef __SWITCH2__
    if (!wine_nx_threads_program())
    {
        extern void wine_nx_media_shutdown(void);
        wine_nx_media_shutdown();
    }
#endif
    wine_nx_perf_stop();
#ifdef __SWITCH2__
    if (manual_quit())
    {
        log_line( "[QUIT] manual Switch 2 exit, flushing pending writes" );
        wine_nx_sd_cache_flush();
        hen_health_phase( 4 );
        stop_log_flusher();
        hen_health_phase( 5 );
    }
#endif
    session_finish();

    /* Only reached with the program's threads already gone. Both of these wait
     * for the thread they end: a thread of the runtime's own has no quit point
     * to stop at, and while it runs it holds the heap pages of its stack. */
    {
        /* dlls/win32u/winnx_drv.c: polls the sticks and presents the screen. */
        extern int wine_nx_input_thread_stop( void ) __attribute__((weak));

        if (&wine_nx_input_thread_stop && !wine_nx_input_thread_stop())
        {
#ifdef __SWITCH2__
            log_line( "[EXIT] input/display worker still running; closing the host process" );
            exit_host_process( 0 );
#endif
        }
    }
    wine_nx_compositor_stop();
    wine_nx_profile_stop();
#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_stop(void);
        wine_nx_usb_stop();
    }
#endif
    release_thread_local_pages();
    /* Mesa's worker threads outlive the program that made work for them. */
    workers_stopped = run_closing_step( stop_mesa_workers, 5, "ending the graphics library's worker threads" );
    for (i = 0; i < 200 && wine_nx_threads_other(); i++) svcSleepThread( 10000000LL );
#ifdef __SWITCH2__
    if (!workers_stopped || wine_nx_threads_other())
    {
        log_line( "[EXIT] worker teardown incomplete; closing the host process" );
        exit_host_process( 0 );
    }
#else
    (void)workers_stopped;
#endif
    /* A thread that has unregistered is not finished: it still runs its own
     * teardown, which touches memory that is about to be taken away. Its stack
     * is given back as it really ends, so wait for the lent regions to settle
     * before touching anything. */
    {
        int previous = -1, now, still = 0;

        for (i = 0; i < 60 && still < 3; i++)
        {
            svcSleepThread( 50000000LL );
            now = memory_left_behind( 0 );
            still = now == previous ? still + 1 : 0;
            previous = now;
        }
        log_line( "[QUIT] threads finished after %d ms, %d regions lent", i * 50, previous );
    }
    {
        /* Joining an ended thread is what gives its stack back to the heap. */
        int i, count = __atomic_load_n( &quit_joinable_count, __ATOMIC_SEQ_CST );
        int joined = 0;

#ifdef __SWITCH2__
        if (count > QUIT_JOIN_MAX) exit_host_process( 0 );
#endif
        if (count > QUIT_JOIN_MAX) count = QUIT_JOIN_MAX;
        for (i = 0; i < count; i++)
            if (!pthread_join( quit_joinable[i], NULL )) joined++;
        log_line( "[QUIT] %d of %d ended threads joined, %d regions lent", joined, count,
                  memory_left_behind( 0 ) );
#ifdef __SWITCH2__
        if (joined != count) exit_host_process( 0 );
#endif
    }
    {
        /* dlls/win32u/font.c: the console's fonts are shared memory this process
         * keeps while it draws. The loader starts this program again in the same
         * process, so one left mapped is left for good. */
        extern void wine_nx_release_shared_fonts( void ) __attribute__((weak));

        if (&wine_nx_release_shared_fonts) wine_nx_release_shared_fonts();
    }
    {
#ifdef __SWITCH2__
#ifdef WINE_NX_BOX64_DYNAREC
        if (!wine_nx_threads_program()) {
            extern int nx_cache_finish(void);
            log_line("[BOX64-CACHE] saved=%d",nx_cache_finish());
        }
#endif
        if (!nx_jit_stop()) exit_host_process( 0 );
#endif
        /* Translated code lives in kernel code memory over heap pages, which are
         * lent to it while the arena lives. Nothing runs guest code any more. */
        extern unsigned int wine_nx_box64_release_arenas( unsigned long long *bytes )
            __attribute__((weak));
        unsigned long long bytes = 0;

        if (&wine_nx_box64_release_arenas)
        {
            unsigned int closed = wine_nx_box64_release_arenas( &bytes );
#ifdef __SWITCH2__
            if (closed == ~0u) exit_host_process(0);
#ifdef WINE_NX_BOX64_DYNAREC
            extern void wine_nx_box64_free_links(void);
            wine_nx_box64_free_links();
#endif
#endif

            log_line( "[QUIT] %u code arenas given back, %lluMB, %d regions lent",
                      closed, bytes >> 20, memory_left_behind( 0 ) );
        }
    }
    {
        /* The thread that ends is joined by the next one to end, in Wine and in
         * the server both, so the last of each is still holding its stack. */
        extern unsigned int horizon_release_thread_stacks( void ) __attribute__((weak));

        if (&horizon_release_thread_stacks)
        {
            unsigned int joined = horizon_release_thread_stacks();
#ifdef __SWITCH2__
            extern unsigned int wine_nx_worker_join_error;
            if (__atomic_load_n( &wine_nx_worker_join_error, __ATOMIC_ACQUIRE ))
            {
                log_line( "[EXIT] worker join failed, keeping guest mappings intact" );
                wine_nx_sd_cache_flush();
                exit_host_process( 0 );
            }
#endif

            log_line( "[QUIT] %u stacks of ended threads given back, %d regions lent",
                      joined, memory_left_behind( 0 ) );
        }
    }
#ifdef WINE_NX_FEX
    {
        extern void wine_nx_xinput_stop_vibration(void);
        wine_nx_xinput_stop_vibration();
    }
#ifdef __SWITCH2__
    if (!wine_nx_fex_active && horizon_uses_kaihen_guest_vm()) wine_nx_fex_exception_detach();
#endif
    if (wine_nx_fex_active)
    {
        size_t retained = wine_nx_fex_jit_release();
        wine_nx_fex_exception_detach();
        log_line( "[FEX] code memory retained at exit: %zu bytes", retained );
    }
#endif
#ifdef __SWITCH2__
    if (manual_quit()) hen_health_phase( 8 );
    else
#endif
    {
        socketExit();
        stop_log_flusher();
    }
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        horizon_swap_report();
        runtime_report_swap_io();
        if (runtime_profile) horizon_swap_native_profile();
        horizon_swap_configure( NULL );
    }
#endif
    {
        /* Wine's code mappings outlive its threads; the loader must not find them. */
        extern void horizon_release_code_mappings( unsigned int *released, unsigned int *failed )
            __attribute__((weak));
        unsigned int released = 0;

        if (&horizon_release_code_mappings)
        {
            horizon_release_code_mappings( &released, &failed_code_unmaps );
            log_line( "[QUIT] %u code mappings given back, %u refused", released, failed_code_unmaps );
        }
    }
#ifdef __SWITCH2__
    if (manual_quit())
    {
        /* No heap reset or driver refcount draining for a game interrupted
         * inside Vulkan. Horizon owns the remaining process resources. */
        hen_health_phase( 6 );
        report_finish();
        wine_nx_sd_cache_flush();
        return finish_manual_quit( failed_code_unmaps );
    }
#endif
    /* Name whatever is left: at this point there should be nothing but the
     * pages the loader itself lent out before this program started. */
    release_lent_memory();
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    if (!wine_nx_threads_other())
    {
        int joined = wine_nx_join_finished_pthreads();
        if (joined < 0) log_line( "[QUIT] native workers still active or unavailable, skipping final joins" );
        else log_line( "[QUIT] %d additional finished library threads joined", joined );
    }
#endif
    clear_heap_attributes();
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        swap_file_close( &game_swap );
        __atomic_store_n( &game_swap_open, 0, __ATOMIC_RELEASE );
    }
#endif
    {
        int mine = 0, left = memory_left_behind_ex( 1, &mine );

        log_line( "[QUIT] %u threads and %d lent regions left, %d of them ours",
                  wine_nx_threads_other(), left, mine );
        /* The loader takes the process back by unmapping this program and
         * resetting the heap, and the kernel refuses both over a page that is
         * still lent: it gives up with InvalidCurrentMemory (0xd401) and the
         * console dies with a crash report. So a page of ours left over is
         * reason enough not to go that way, and the log says which. With
         * switch/wine/loader-anyway.txt the loader is handed the process as it
         * is, to find out what it will still take. */
        if ((mine || failed_code_unmaps) && !runtime_loader_anyway)
        {
            log_step( "cleanup left memory in use; the loader cannot safely reuse this process" );
            log_memory_map( "exit" );
            still_lent = 1;
        }
    }
    if (runtime_after_components[0] && wine_nx_program_exit_code != ~0u)
    {
        char done[64];

        /* Marked whatever it answered, so a step that cannot work does not
         * run before every program; the log and the mark say how it went. */
        snprintf( done, sizeof(done), "version %d, exit code 0x%x", COMPONENTS_VERSION, wine_nx_program_exit_code );
        if (!write_line( COMPONENTS_DONE, done ))
            log_line( "[FAIL] could not record the Windows setup result (%s)", done );
        else
        {
            log_line( "[SETUP] Windows components setup: %s", done );
            if (!write_line( RUN_NEXT_FILE, runtime_after_components ))
                log_line( "[FAIL] could not queue %s after Windows setup", runtime_after_components );
        }
    }
    /* A launcher that asked for another program and ended is followed by it. */
    pthread_mutex_lock( &chain_mutex );
    if (chain_child[0] && wine_nx_program_exit_code != ~0u && !startup_successful_presents() &&
        chain_depth < CHAIN_DEPTH_MAX && strcasecmp( chain_child, chain_target ) && !access( chain_child, F_OK ))
    {
        if (queue_chain_locked())
            log_line( "[CHAIN] the program ended without drawing; starting %s next", chain_child );
    }
    pthread_mutex_unlock( &chain_mutex );
    /* A program waiting in run-next.txt (after the components setup) is started
     * by the runtime started again, whether or not the launcher would be. */
    report_finish();
    if (!still_lent && (runtime_reopen_launcher || !access( RUN_NEXT_FILE, F_OK )) &&
        envHasNextLoad() && own_nro[0] && R_SUCCEEDED( envSetNextLoad( own_nro, own_nro ) ))
    {
        log_step( "starting this program again for the launcher" );
        return 0;
    }
#ifndef __SWITCH2__
    /* The loader cannot have the process back, and the user wants the shell
     * after a program: the system starts the application afresh instead, which
     * gives everything back the sure way. Only an application may ask that. */
    if (still_lent && runtime_reopen_launcher && appletGetAppletType() == AppletType_Application)
    {
        Result rc;

        log_step( "asking the system to start the application again for the launcher" );
        wine_nx_sd_cache_flush();
        rc = appletRestartProgram( NULL, 0 );
        log_line( "[EXIT] the system did not restart the application: rc=0x%x", rc );
    }
#else
    /* A dirty heap cannot be handed back to hbloader. End its host process
     * after libounce cleanup and preserve any queued Windows launch on disk. */
    if (still_lent)
        return finish_host_application( "memory still in use, requesting libounce application exit" );
#endif
    __nx_applet_exit_mode = 1;
    log_step( "closing this program; the console goes back to the menu" );
    return 0;
}

/* The session in hand, for the entry's record (app_records.h): which entry of
 * the library the program is, when it started and the images it mapped. */
static unsigned int session_app;
static long long session_start;
static char session_log_dir[600];
static struct { char name[168]; unsigned long long base, size; } session_images[320];
static unsigned int session_image_count;
#ifdef __SWITCH2__
static void note_mapped_file_probe( const char *leaf );
#endif

void wine_nx_note_image( const WCHAR *name, unsigned int chars, void *base, SIZE_T size )
{
    unsigned int slot = __atomic_fetch_add( &session_image_count, 1, __ATOMIC_RELAXED ), i, skip = 0;

    if (slot >= ARRAY_SIZE(session_images) || !name) return;
    if (chars >= 4 && name[0] == '\\' && name[1] == '?' && name[2] == '?' && name[3] == '\\') skip = 4;
    for (i = 0; i + skip < chars && i < sizeof(session_images[0].name) - 1; i++)
        session_images[slot].name[i] = name[i + skip] < 0x80 ? (char)name[i + skip] : '?';
    session_images[slot].name[i] = 0;
    session_images[slot].base = (ULONG_PTR)base;
    session_images[slot].size = size;
#ifdef __SWITCH2__
    if (i + skip == chars) note_mapped_file_probe( path_basename( session_images[slot].name ) );
    nx_hot_image(session_images[slot].name,(uintptr_t)base,size);
    nx_crash_image(session_images[slot].name,(uintptr_t)base,size);
#ifdef WINE_NX_BOX64_DYNAREC
    const char *leaf=session_images[slot].name;
    for (const char *c=leaf;*c;c++) if (*c=='/' || *c=='\\') leaf=c+1;
#ifdef WINE_NX_VULKAN
    if (!strcasecmp(leaf,"winevulkan.dll")) {
        extern void nx_vk_map(uintptr_t,size_t);
        nx_vk_map((uintptr_t)base,size);
    }
#endif
    if (!strcasecmp(leaf,"ucrtbase.dll")) {
        extern void nx_crt_map(uintptr_t,size_t);
        nx_crt_map((uintptr_t)base,size);
    } else if (!strcasecmp(leaf,"kernelbase.dll") || !strcasecmp(leaf,"ntdll.dll") || !strcasecmp(leaf,"kernel32.dll")) {
        extern void nx_leaf_map(uintptr_t,size_t,int);
        nx_leaf_map((uintptr_t)base,size,!strcasecmp(leaf,"kernel32.dll") ? 2 : !strcasecmp(leaf,"kernelbase.dll"));
    }
#endif
#endif
}

static unsigned int runtime_catalog_id( const char *path )
{
    struct launcher_catalog *catalog = malloc( sizeof(*catalog) );
    unsigned int id = 0;
    int i;

    if (!catalog) return 0;
    if (launcher_catalog_load( catalog, RUNTIME_DIR "/" LAUNCHER_CATALOG_FILE ) == LAUNCHER_CATALOG_OK)
        for (i = 0; i < catalog->count; i++)
            if (!strcasecmp( catalog->entries[i].path, path )) id = catalog->entries[i].id;
    free( catalog );
    return id;
}

/* Where a mapped image came from, by the folder it was in. */
static const char *session_image_origin( const char *name, const char *program_dir )
{
    size_t length = strlen( program_dir );

    if (length && !strncasecmp( name, program_dir, length )) return "the application's folder";
    if (strcasestr( name, "\\dxvk" )) return "DXVK";
    if (strcasestr( name, "\\vkd3d" )) return "VKD3D";
    if (strcasestr( name, "\\steamworks-local\\" )) return "local Steam component";
    if (strcasestr( name, "\\windows\\system32\\" ) || strcasestr( name, "\\windows\\syswow64\\" ))
        return "Windows components";
    return "elsewhere";
}

static const char *runtime_end_reason( unsigned int frames, const char *fault )
{
    if (__atomic_load_n( &runtime_fault_kind, __ATOMIC_ACQUIRE )) return fault;
    int code = __atomic_load_n( &runtime_steam_dialog, __ATOMIC_ACQUIRE );
    if (__atomic_load_n( &runtime_steam_load_failed, __ATOMIC_ACQUIRE ) ||
        (code && !frames && __atomic_load_n( &wine_nx_program_exited, __ATOMIC_ACQUIRE ) && wine_nx_program_exit_code))
    {
        if (code == 'S')
            return __atomic_load_n( &runtime_steam_service_missing, __ATOMIC_ACQUIRE ) ?
                "Steam application load error S:0000065432 (Steam Client Service lookup also failed)" :
                "Steam application load error S:0000065432";
        return "Steam application load error 6:0000065432";
    }
    if (!__atomic_load_n( &wine_nx_program_exited, __ATOMIC_ACQUIRE )) return "closed from outside";
    if (!frames && wine_nx_program_exit_code == ~0u && __atomic_load_n( &runtime_mono_missing, __ATOMIC_ACQUIRE ))
        return "Wine Mono is not installed";
    return frames ? "closed by the application" : "ended without showing a frame";
}

/* Written when the program is over: the entry's session, and the modules it
 * loaded with where each came from. */
static void session_finish( void )
{
    struct app_session session = { .start = session_start };
    char program_dir[512] = "", *slash;
    unsigned int i, count = __atomic_load_n( &session_image_count, __ATOMIC_RELAXED );
    FILE *file;

#ifdef __SWITCH2__
    if (runtime_engine_active) log_line( "[STEAM LIBRARY] game directory lookups=%u", steam_engine_library_close() );
#endif
    if (!session_start || runtime_log_failures_only) return;
    if (count > ARRAY_SIZE(session_images)) count = ARRAY_SIZE(session_images);
    if (count)
    {
        snprintf( program_dir, sizeof(program_dir), "%s", session_images[0].name );
        if ((slash = strrchr( program_dir, '\\' ))) slash[1] = 0;
    }
    mkdir( RUNTIME_DIR "/corkdeck", 0777 );
    if ((file = fopen( RUNTIME_DIR "/corkdeck/last-modules.txt", "w" )))
    {
        for (i = 0; i < count; i++)
            fprintf( file, "%s\n    %s, %llu KB\n", session_images[i].name,
                     session_image_origin( session_images[i].name, program_dir ), session_images[i].size >> 10 );
        fclose( file );
    }
    if (!session_app) return;
    session.seconds = (unsigned int)(time( NULL ) - session_start);
    session.exit_code = wine_nx_program_exit_code;
    session.frames = startup_successful_presents();
    snprintf( session.build, sizeof(session.build), "%s", CORKDECK_VERSION );
    snprintf( session.note, sizeof(session.note), "%s",
              runtime_end_reason( session.frames, "stopped by a fault (see the log)" ) );
    if (!app_record_add_session( RUNTIME_DIR, session_app, &session ))
        log_line( "[SESSION] could not write the session of entry %u", session_app );
    session_start = 0;
}

/***********************************************************************
 * Reports: every run of a program in a folder of its own
 *
 *     switch/wine/reports/<program>/<YYYYMMDD-HHMMSS>/
 *         game.log       the run's log
 *         session.txt    how it ended, how long it ran, frames, build
 *         settings.txt   the settings it ran with and where each came from
 *         modules.txt    what it loaded (when it ended by itself)
 *         snapshot-a.log, snapshot-b.log   the last state written for the network
 *         native.log     first native exception and termination call on Switch 2
 *         crash-tail.log  last 16 KiB of stack events after an interrupted run
 *
 * Nothing more is written while the program runs: the log goes where it always
 * went, and is copied when the run ends. A run that ended with nobody to copy
 * it -- closed from the HOME menu, or the whole application gone -- left
 * reports/running.txt saying where its log is, and the next start of the
 * application files it then, before anything writes that log again.
 */
#define REPORTS_DIR RUNTIME_DIR "/reports"
#define REPORTS_RUNNING REPORTS_DIR "/running.txt"

static char report_dir[640], report_log[640];
static long long report_start;
static unsigned int report_app;

static int report_copy( const char *from, const char *dir, const char *name )
{
    char to[760], chunk[16384];
    FILE *in, *out;
    size_t got;
    int ok = 1;

    snprintf( to, sizeof(to), "%s/%s", dir, name );
    if (!(in = fopen( from, "rb" ))) return 0;
    if (!(out = fopen( to, "wb" ))) { fclose( in ); return 0; }
    while ((got = fread( chunk, 1, sizeof(chunk), in )) > 0)
        if (fwrite( chunk, 1, got, out ) != got) { ok = 0; break; }
    fclose( in );
    return !fclose( out ) && ok;
}

#ifdef __SWITCH2__
/* The next game's recorder truncates the shared stack log. Retain complete
 * trailing records only, and ignore stale logs from before this session. */
static void report_crash_tail( const char *dir, long long start )
{
    const char *source = RUNTIME_LOGS "/crash-stacks.log";
    char path[760], data[16384], *first = data;
    struct stat st;
    FILE *in, *out;
    size_t size;

    if (stat( source, &st ) || st.st_mtime < start || st.st_size <= 0) return;
    if (!(in = fopen( source, "rb" ))) return;
    if (st.st_size > (off_t)sizeof(data) && fseek( in, -(long)sizeof(data), SEEK_END ))
    { fclose( in ); return; }
    size = fread( data, 1, sizeof(data), in );
    fclose( in );
    if (st.st_size > (off_t)sizeof(data))
    {
        if (!(first = memchr( data, '\n', size ))) return;
        first++;
    }
    while (size && data[size - 1] != '\n') size--;
    if (first >= data + size) return;
    snprintf( path, sizeof(path), "%s/crash-tail.log", dir );
    if (!(out = fopen( path, "wb" ))) return;
    fwrite( first, 1, data + size - first, out );
    fclose( out );
}
#endif

static void report_session( const char *dir, long long start, unsigned int app, const char *program, const char *ended,
                            unsigned int seconds, unsigned int exit_code, unsigned int frames, int exit_known,
                            const char *version, const char *build )
{
    char path[760];
    FILE *file;

    snprintf( path, sizeof(path), "%s/session.txt", dir );
    if (!(file = fopen( path, "w" ))) return;
    fprintf( file, "schema=1\nprogram=%s\nlibrary-entry=%u\nstart=%lld\nended=%s\nseconds=%u\n", program, app, start,
             ended, seconds );
    if (exit_known) fprintf( file, "exit-code=0x%08x\nframes=%u\n", exit_code, frames );
    else fprintf( file, "exit-code=unknown\nframes=unknown\n" );
    fprintf( file, "build=CorkDeck %s (%s)\n", version, build );
    fclose( file );
}

/* A run starts: its folder, the settings it has, and the note that it runs. */
static void report_begin( const char *name, const char *log_path )
{
    char line[1500], stamp[32], folder[600];
    time_t now = time( NULL );
    struct tm *at = localtime( &now );

    report_dir[0] = 0;
    if (runtime_log_failures_only || !name[0]) return;
    strftime( stamp, sizeof(stamp), "%Y%m%d-%H%M%S", at );
    mkdir( REPORTS_DIR, 0777 );
    snprintf( folder, sizeof(folder), "%s/%s", REPORTS_DIR, name );
    mkdir( folder, 0777 );
    snprintf( report_dir, sizeof(report_dir), "%s/%s", folder, stamp );
    if (mkdir( report_dir, 0777 ) && errno != EEXIST)
    {
        log_line( "[REPORT] could not make %s (errno %d); this run is not filed", report_dir, errno );
        report_dir[0] = 0;
        return;
    }
    snprintf( report_log, sizeof(report_log), "%s", log_path );
    report_start = (long long)now;
    report_app = session_app;
    report_copy( RUNTIME_DIR "/corkdeck/last-settings.txt", report_dir, "settings.txt" );
    /* A different NRO may be the one that files this report after a crash. */
    snprintf( line, sizeof(line), "%s\t%s\t%u\t%lld\t%s\t%s\t%s", report_dir, report_log, report_app, report_start,
              name, CORKDECK_VERSION, WINE_NX_RUNTIME_BUILD );
    if (!write_line( REPORTS_RUNNING, line )) log_line( "[REPORT] could not write %s", REPORTS_RUNNING );
    log_line( "[REPORT] this run is filed in %s", report_dir );
}

#ifdef __SWITCH2__
/* Keep failed opens in memory until a frameless exit. Never retain folder
 * names or file contents. Attribute probes stay limited to program files. */
static pthread_mutex_t probe_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct startup_probe
{
    char leaf[196];
    const char *location;
    unsigned status, ms, repeats;
    int disposition;
} startup_probes[32];
static unsigned probe_first, probe_count, mapped_probes, dropped_probes;

/* OPEN_IF returning PATH_NOT_FOUND for a client log means a parent is
 * missing. Report only known installation suffixes, never user paths. */
static const char *startup_log_location( const WCHAR *name, unsigned end )
{
    static const char *const locations[] = {
        "common files\\steam\\logs\\", "program files (x86)\\steam\\logs\\",
        "program files\\steam\\logs\\", "programdata\\steam\\logs\\",
        "valve-client\\bin\\logs\\", "windows\\system32\\logs\\", "windows\\syswow64\\logs\\",
        "valve-client\\logs\\", "steam\\logs\\", "bin\\logs\\", "logs\\"
    };
    for (unsigned i = 0; i < ARRAY_SIZE(locations); i++)
    {
        unsigned len = strlen( locations[i] ), j;
        if (end < len || (end > len && name[end-len-1] != '\\' && name[end-len-1] != '/')) continue;
        for (j = 0; j < len; j++)
        {
            unsigned c = name[end-len+j];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c == '/') c = '\\';
            if (c != (unsigned char)locations[i][j]) break;
        }
        if (j == len) return locations[i];
    }
    return end ? "other" : "relative";
}

/* Loader searches often try several directories before mapping a DLL.
 * Retire only the most recent matching name miss, preserving other errors. */
static void note_mapped_file_probe( const char *leaf )
{
    size_t len = strlen( leaf );
    if (len < 5 || strcasecmp( leaf + len - 4, ".dll" ) || runtime_log_failures_only ||
        startup_successful_presents()) return;
    pthread_mutex_lock( &probe_mutex );
    if (probe_count)
    {
        struct startup_probe *p = &startup_probes[(probe_first + probe_count - 1) % ARRAY_SIZE(startup_probes)];
        if (p->status == (unsigned)STATUS_OBJECT_NAME_NOT_FOUND && !strcasecmp( p->leaf, leaf ))
        {
            --probe_count;
            ++mapped_probes;
        }
    }
    pthread_mutex_unlock( &probe_mutex );
}

void wine_nx_failed_file_probe( const WCHAR *name, unsigned len, unsigned status, int disposition )
{
    struct startup_probe *p;
    char leaf[sizeof(p->leaf)];
    const char *location = NULL;
    unsigned first = len, prefix = 0;
    DWORD bytes;
    u64 started, now;

    if (!name || !len || runtime_log_failures_only || startup_successful_presents()) return;
    started = __atomic_load_n( &startup_started, __ATOMIC_ACQUIRE );
    if (!started) return;
    now = armGetSystemTick();
    while (first && name[first-1] != '/' && name[first-1] != '\\' && name[first-1] != ':') --first;
    if (first == len) return;
    if (len - first > 64)
    {
        first = len - 64;
        memcpy( leaf, "...", 3 );
        prefix = 3;
    }
    RtlUnicodeToUTF8N( leaf + prefix, sizeof(leaf) - prefix - 1, &bytes, name + first,
                       (len - first) * sizeof(WCHAR) );
    bytes += prefix;
    for (unsigned i = prefix; i < bytes; ++i)
        if ((unsigned char)leaf[i] < 32 || leaf[i] == 127) leaf[i] = '?';
    leaf[bytes] = 0;
    if (!strcasecmp( leaf, "service_log.txt" )) location = startup_log_location( name, first );
    if (disposition < 0 && (bytes < 5 || (strcasecmp( leaf + bytes - 4, ".exe" ) &&
                                           strcasecmp( leaf + bytes - 4, ".dll" )))) return;

    pthread_mutex_lock( &probe_mutex );
    /* Coalesce consecutive retries and keep the latest timestamp. */
    p = probe_count ? &startup_probes[(probe_first + probe_count - 1) % ARRAY_SIZE(startup_probes)] : NULL;
    if (!p || p->status != status || p->disposition != disposition || p->location != location || strcmp( p->leaf, leaf ))
    {
        if (probe_count == ARRAY_SIZE(startup_probes))
        {
            probe_first = (probe_first + 1) % ARRAY_SIZE(startup_probes);
            ++dropped_probes;
            --probe_count;
        }
        p = &startup_probes[(probe_first + probe_count++) % ARRAY_SIZE(startup_probes)];
        strcpy( p->leaf, leaf );
        p->location = location;
        p->status = status;
        p->disposition = disposition;
        p->repeats = 0;
    }
    p->repeats++;
    p->ms = armTicksToNs( now - started ) / 1000000;
    pthread_mutex_unlock( &probe_mutex );
}

static void report_file_probes(void)
{
    if (pthread_mutex_trylock( &probe_mutex )) return;
    if (mapped_probes || dropped_probes)
        log_line( "[FILE-SEARCH] mapped_after_miss=%u dropped=%u", mapped_probes, dropped_probes );
    for (unsigned i = 0; i < probe_count; ++i)
    {
        const struct startup_probe *p = &startup_probes[(probe_first + i) % ARRAY_SIZE(startup_probes)];
        log_line( "[FILE-PROBE] name=%s status=%08x op=%s disp=%d ms=%u count=%u%s%s", p->leaf, p->status,
                  p->disposition < 0 ? "attributes" : "open", p->disposition, p->ms, p->repeats,
                  p->location ? " folder=" : "", p->location ? p->location : "" );
    }
    pthread_mutex_unlock( &probe_mutex );
}
#endif

/* The run ended and the runtime is still here to say how. */
static void report_finish( void )
{
    unsigned int frames = startup_successful_presents(), seconds;
    const char *ended;

#ifdef __SWITCH2__
    if (!frames && !runtime_log_failures_only)
    {
        extern void wine_nx_report_startup_errors(void) __attribute__((weak));
        extern void wine_nx_report_startup_links(void) __attribute__((weak));
        if (wine_nx_report_startup_errors) wine_nx_report_startup_errors();
        if (wine_nx_report_startup_links) wine_nx_report_startup_links();
        report_file_probes();
    }
#endif
    if (!report_dir[0]) return;
    seconds = (unsigned int)(time( NULL ) - report_start);
    ended = runtime_end_reason( frames, "stopped by a fault (see game.log)" );
    log_line( "[REPORT] filing this run: %s after %u s", ended, seconds );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    /* The card does not let a file be read while it is open for writing: the
     * log is closed for the copy and opened again for the lines still to come. */
    if (game_log_file) fclose( game_log_file );
    game_log_file = NULL;
    wine_nx_sd_cache_flush();
    report_copy( report_log, report_dir, "game.log" );
    game_log_file = fopen( report_log, "a" );
    pthread_mutex_unlock( &log_mutex );
    report_copy( RUNTIME_DIR "/corkdeck/last-modules.txt", report_dir, "modules.txt" );
    report_copy( RUNTIME_LOGS "/remote-snapshot-a.log", report_dir, "snapshot-a.log" );
    report_copy( RUNTIME_LOGS "/remote-snapshot-b.log", report_dir, "snapshot-b.log" );
    report_session( report_dir, report_start, report_app, startup_name, ended, seconds, wine_nx_program_exit_code, frames, 1,
                    CORKDECK_VERSION, WINE_NX_RUNTIME_BUILD );
    remove( REPORTS_RUNNING );
    report_dir[0] = 0;
}

/* At the application's start: a run that nobody filed is filed now. */
static void report_recover( void )
{
    char line[1500], *field[7], *at = line, previous[64] = "unknown";
    const char *version = "unknown", *build = previous;
    struct stat st;
    struct app_session session = {0};
    long long start;
    unsigned int app, seconds = 0;
    int i;

    if (!read_first_line( REPORTS_RUNNING, line, sizeof(line) )) return;
    for (i = 0; i < 7; )
    {
        field[i++] = at;
        if (!(at = strchr( at, '\t' ))) break;
        *at++ = 0;
    }
    remove( REPORTS_RUNNING );
    if (i < 5 || strncmp( field[0], REPORTS_DIR "/", sizeof(REPORTS_DIR) )) return;
    if (i == 7 && *field[5] && *field[6])
    {
        version = field[5];
        build = field[6];
    }
    else
    {
        /* Older markers lack the build. Only trust the interrupted game's header. */
        FILE *file = fopen( field[1], "r" );
        if (file)
        {
            char header[512];
            for (i = 0; i < 32 && fgets( header, sizeof(header), file ); i++)
                if (!strncmp( header, "[BUILD] nx-", 11 ) && sscanf( header, "[BUILD] %63s", previous ) == 1) break;
            fclose( file );
        }
    }
    app = (unsigned int)strtoul( field[2], NULL, 10 );
    start = strtoll( field[3], NULL, 10 );
    /* How long it ran is not known; the log's last write is the closest there is. */
    if (!stat( field[1], &st ) && (long long)st.st_mtime > start && (long long)st.st_mtime - start < 7 * 24 * 3600)
        seconds = (unsigned int)((long long)st.st_mtime - start);
    report_copy( field[1], field[0], "game.log" );
#ifdef __SWITCH2__
    report_crash_tail( field[0], start );
#endif
    report_copy( RUNTIME_LOGS "/remote-snapshot-a.log", field[0], "snapshot-a.log" );
    report_copy( RUNTIME_LOGS "/remote-snapshot-b.log", field[0], "snapshot-b.log" );
    report_session( field[0], start, app, field[4], "ended without a word: closed from the HOME menu, or the application crashed whole",
                    seconds, 0, 0, 0, version, build );
    if (app)
    {
        session.start = start;
        session.seconds = seconds;
        session.exit_code = ~0u;
        snprintf( session.build, sizeof(session.build), "%s", strcmp( version, "unknown" ) ? version : build );
        snprintf( session.note, sizeof(session.note), "closed from HOME or crashed whole" );
        app_record_add_session( RUNTIME_DIR, app, &session );
    }
    log_line( "[REPORT] the run before this start ended without a word; filed in %s", field[0] );
}

/* The settings the program runs with, from every layer that can give one
 * (app_settings.h), and why each is what it is. */
static struct app_settings runtime_settings;
static struct launcher_kv runtime_profile_kv;
static int runtime_profile_read;

static int runtime_experiment_line( void *context, const char *file, char *line, size_t size )
{
    char path[512];

    (void)context;
    snprintf( path, sizeof(path), "%s/%s", RUNTIME_DIR, file );
    return read_first_line( path, line, size );
}

/* A setting whose choices are numbers: the chosen one, or what a test file
 * wrote when that is a number the list does not offer. */
static unsigned long runtime_setting_number( enum app_setting id, unsigned long most )
{
    const struct app_setting_def *def = app_setting_def( id );
    const struct app_setting_value *value = &runtime_settings.values[id];
    const char *text = value->effective >= 0 ? def->choices[value->effective].value : value->text;
    unsigned long number;
    char *end;

    if (!text || !text[0]) return 0;
    number = strtoul( text, &end, 10 );
    return *end || number > most ? 0 : number;
}

static void runtime_resolve_settings( const char *target, USHORT machine )
{
    struct app_settings_limits limits = { .machine = machine, .four_cores_available = wine_nx_four_cores_available() };
    char keys[512];
    FILE *applied;
    int id;

#ifdef WINE_NX_VULKAN
    limits.vulkan = 1;
#endif
    limits.lsfg_installed = !access( RUNTIME_DIR "/lsfg/Lossless.dll", R_OK );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    limits.fex_installed = nx_fex_staged_available(RUNTIME_DIR, machine);
#else
    limits.fex_installed = !access( machine == IMAGE_FILE_MACHINE_AMD64 ? WINE_SYSTEM_DIR "/libarm64ecfex.dll"
                                                                         : WINE_SYSTEM_DIR "/libwow64fex.dll", R_OK );
#endif
    limits.has_own_keys = target[1] != ':' && launcher_keys_path( settings_owner( target ), keys, sizeof(keys) ) &&
                          !access( keys, R_OK );
    app_settings_resolve( &runtime_settings, &runtime_config, runtime_profile_read ? &runtime_profile_kv : NULL,
                          &limits, runtime_experiment_line, NULL );
    mkdir( RUNTIME_DIR "/corkdeck", 0777 );
    applied = fopen( RUNTIME_DIR "/corkdeck/last-settings.txt", "w" );
    if (applied) fprintf( applied, "%s\n\n", target );
    for (id = 0; id < APP_SET_COUNT; id++)
    {
        const struct app_setting_def *def = app_setting_def( id );
        const struct app_setting_value *value = &runtime_settings.values[id];

        /* Named when somebody chose it or something overrode it; a default says nothing. */
        if (value->source == APP_LAYER_DEFAULT) continue;
        log_line( "[SETTING] %s = %s (%s%s%s)", def->name[APP_LANG_EN],
                  app_setting_value_label( &runtime_settings, id, APP_LANG_EN ),
                  app_setting_layer_name( value->source, APP_LANG_EN ), value->reason ? ": " : "",
                  app_setting_reason_text( value->reason, APP_LANG_EN ) );
        if (applied)
            fprintf( applied, "%s = %s\n    %s%s%s\n", def->name[APP_LANG_EN],
                     app_setting_value_label( &runtime_settings, id, APP_LANG_EN ),
                     app_setting_layer_name( value->source, APP_LANG_EN ), value->reason ? ": " : "",
                     app_setting_reason_text( value->reason, APP_LANG_EN ) );
    }
    if (applied)
    {
        fprintf( applied, "\nEverything else is at its default.\n" );
        fclose( applied );
    }
    /* Whose session this is: the entry of the library the program was started as. */
    session_app = target[1] != ':' ? runtime_catalog_id( settings_owner( target ) ) : 0;
    session_start = (long long)time( NULL );
    __atomic_store_n( &session_image_count, 0, __ATOMIC_RELAXED );
    session_log_dir[0] = 0;
    if (session_app && app_settings_get( &runtime_settings, APP_SET_SESSION_LOGS ) > 0)
        app_record_folder( RUNTIME_DIR, session_app, session_log_dir, sizeof(session_log_dir) );
}

/* The host address-space width is fixed when Horizon creates the process. */
static int runtime_address_space_bits( void )
{
    u64 base = 0, size = 0, limit;

    if (R_FAILED( svcGetInfo( &base, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0 ) ) ||
        R_FAILED( svcGetInfo( &size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 ) ))
        return 0;
    limit = base + size;
    if (limit <= 0x100000000ull) return 32;
    if (limit <= 0x1000000000ull) return 36;
    return 39;
}

/* Which system memory the console booted from. Atmosphere answers through a
 * configuration item of its own; without it there is no way to tell, and the
 * caller says so rather than guessing. */
static int runtime_on_emummc( void )
{
    const SplConfigItem ExosphereEmummcType = (SplConfigItem)65007;
    u64 type = 0;
    int result = -1;

    if (R_SUCCEEDED( splInitialize() ))
    {
        if (R_SUCCEEDED( splGetConfig( ExosphereEmummcType, &type ) )) result = type != 0;
        splExit();
    }
    return result;
}

/* What the forwarder installer has to say, as it says it. */
static void log_line_plain( const char *line )
{
    log_line( "%s", line );
}

#ifndef __SWITCH2__
static unsigned int launcher_install_forwarder( const char **step )
{
    struct wine_nx_forwarder request =
    {
        .nro_path = RUNTIME_DIR "/wine-nx-runtime.nro",
        .args = NULL,
        .name = "CorkDeck",
        .author = "Maj0ra'sMask",
        .icon = wine_nx_icon_any,
        .icon_size = wine_nx_icon_any_size,
    };
    unsigned int rc;

    wine_nx_forwarder_report = log_line_plain;
    rc = wine_nx_forwarder_install( &request, step );
    log_line( "[LAUNCHER] forwarder %016llx: rc=0x%x%s%s",
              wine_nx_forwarder_title_id( request.nro_path, NULL ), rc,
              rc && step && *step ? " at " : "", rc && step && *step ? *step : "" );
    return rc;
}

static unsigned int launcher_install_game_forwarder( const struct wine_nx_forwarder *request, const char **step )
{
    bool installed = false;
    Result rc;
    *step = "reading " AUTORUN_NRO;
    if (access( AUTORUN_NRO, R_OK )) return MAKERESULT( Module_Libnx, LibnxError_NotFound );
    *step = "checking the Autorun forwarder";
    if (R_FAILED( rc = nsInitialize() )) return rc;
    rc = nsIsAnyApplicationEntityInstalled( AUTORUN_TITLE_ID, &installed );
    nsExit();
    if (R_FAILED( rc )) return rc;
    if (!installed && (rc = launcher_install_forwarder( step ))) return rc;
    wine_nx_forwarder_report = log_line_plain;
    return wine_nx_forwarder_install( request, step );
}
#endif

static int runtime_forwarded_game( char *target, size_t size )
{
    struct autorun_game_launch launch = {0};
    struct launcher_catalog *catalog;
    AppletStorage storage;
    s64 bytes = 0;
    Result rc;
    int found = 0, i;

    if (R_FAILED( appletPopLaunchParameter( &storage, AppletLaunchParameterKind_UserChannel ) )) return 0;
    rc = appletStorageGetSize( &storage, &bytes );
    if (R_SUCCEEDED( rc ) && bytes == sizeof(launch)) rc = appletStorageRead( &storage, 0, &launch, sizeof(launch) );
    appletStorageClose( &storage );
    if (R_FAILED( rc ) || !autorun_game_launch_valid( &launch, bytes )) return -1;
    if (!(catalog = malloc( sizeof(*catalog) ))) return -1;
    if (launcher_catalog_load( catalog, RUNTIME_DIR "/" LAUNCHER_CATALOG_FILE ) == LAUNCHER_CATALOG_OK)
        for (i = 0; i < catalog->count; i++)
            if (catalog->entries[i].id == launch.game_id)
            {
                if (strlen( catalog->entries[i].path ) < size)
                {
                    strcpy( target, catalog->entries[i].path );
                    found = 1;
                }
                break;
            }
    free( catalog );
    return found ? 1 : -1;
}

static unsigned long long runtime_title_id( void )
{
    u64 id = 0;

    if (R_FAILED( svcGetInfo( &id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) )) return 0;
    return id;
}

static void runtime_boost_thread_limit(void)
{
    if (appletGetAppletType() != AppletType_Application || R_FAILED(pmshellInitialize())) return;
    pmshellBoostApplicationThreadResourceLimit();
    pmshellExit();
}

int main( int argc, char **argv )
{
    char target[512] = DEFAULT_TARGET;
    TEB *teb;
    void *module = NULL;
    void *entry = NULL;
    SIZE_T view_size = 0;
    struct runtime_module *registered_main;
    RTL_USER_PROCESS_PARAMETERS *params;
    UNICODE_STRING main_nt_name;
    char dos_path[512];
    unsigned int status;
    unsigned int ldr_status = STATUS_INVALID_IMAGE_FORMAT;
    unsigned int attach_status = STATUS_INVALID_IMAGE_FORMAT;
    int autorun, resumed_program = 0, forwarded_game;
    const char *launch_error = NULL;
    const char *guest_memory_error = NULL;
    int low_window_available;
    USHORT target_machine;
    int sd_cache = wine_nx_sd_cache_install();  /* before any file on the card is opened */

#ifdef WINE_NX_SWAP_POC
    if (wine_nx_fex_exception_attach()) return 1;
#endif

    log_main_thread = pthread_self();
    log_main_thread_set = 1;
    if (argc > 0 && argv[0] && strstr( argv[0], ".nro" )) snprintf( own_nro, sizeof(own_nro), "%s", argv[0] );
    else snprintf( own_nro, sizeof(own_nro), "%s", WINE_NX_RUNTIME_NRO );
    /* Before the console, whose framebuffer is lent to the graphics driver:
     * what is lent now is the loader's, and everything after it is ours. */
    note_loader_lent_memory();
    consoleInit( NULL );
    /* One empty frame, so the screen is this program's and blank from the start
     * rather than whatever was on it before. */
    consoleUpdate( NULL );
    mkdir( "sdmc:/switch", 0777 );
    mkdir( RUNTIME_DIR, 0777 );
    mkdir( WINE_DRIVE_C, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS "/temp", 0777 );
    mkdir( WINE_SYSTEM_DIR, 0777 );
    /* The prefix template contains parents before their children. Repair
     * missing directories on existing cards without touching saved files. */
    for (unsigned i = 0; i < ARRAY_SIZE(prefix_dirs); ++i)
    {
        char folder[512];
        snprintf( folder, sizeof(folder), WINE_DRIVE_C "/%s", prefix_dirs[i] );
        if (mkdir( folder, 0777 ) && errno != EEXIST)
            printf( "[PREFIX] directory %s unavailable, errno=%d\n", prefix_dirs[i], errno );
    }
#ifdef __SWITCH2__
    mkdir( WINE_DRIVE_C "/Program Files", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files/Common Files", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files (x86)", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files (x86)/Common Files", 0777 );
#endif
    mkdir( WINE_DRIVE_C "/users/Public/Documents/Steam", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Local/Autorun", 0777 );
    mkdir( RUNTIME_LOGS, 0777 );
    if (!steam_update_recover(RUNTIME_DIR)) {
        printf("Steam update recovery failed. Check the SD card and restart CorkDeck.\n");
        consoleUpdate(NULL);
        svcSleepThread(4000000000LL);
        return 1;
    }
    remote_snapshot_enabled = read_bool_file( RUNTIME_DIR "/remote-snapshot.txt" ) > 0;
    remote_snapshot_run = armGetSystemTick();
    lan_log_set_live_reader( runtime_live_read );
    lan_log_set_performance_control( wine_nx_perf_control );
    /* The logs of the two starts before this one are kept: what went wrong is
     * often in the start that came before the one that shows it. */
    remove( RUNTIME_LOGS "/autorun_runtime.2.log" );
    rename( RUNTIME_LOGS "/autorun_runtime.1.log", RUNTIME_LOGS "/autorun_runtime.2.log" );
    rename( RUNTIME_LOGS "/autorun_runtime.log", RUNTIME_LOGS "/autorun_runtime.1.log" );
    log_file = fopen( RUNTIME_LOGS "/autorun_runtime.log", "w" );
    if (log_file)
    {
        setvbuf( log_file, log_file_buffer, _IOFBF, sizeof(log_file_buffer) );
#ifdef __SWITCH2__
        log_flusher_running = start_switch2_flusher();
        if (!log_flusher_running) log_line( "[FAIL] native log flusher unavailable" );
#else
        log_flusher_running = !pthread_create( &log_flusher_thread, NULL, log_flusher, NULL );
#endif
        /* Above the program's threads (59) and below the audio feeder (56), so
         * it is read even when they are all busy waiting. */
        if (R_SUCCEEDED( threadCreate( &stall_watch_thread, stall_watch, NULL, NULL, 0x8000, 0x38, -2 ) ))
        {
            if (R_FAILED( threadStart( &stall_watch_thread ) )) threadClose( &stall_watch_thread );
            else stall_watch_running = 1;
        }
        if (!stall_watch_running) log_line( "[FAIL] could not start the stall watcher" );
    }
    /* First, before anything else: which build this is and which file it was
     * started from. Without it a log from an older NRO on the card reads just
     * like one from the new one. */
    log_line( "[BUILD] CorkDeck %s, %s from %s (address space %d bits)", CORKDECK_VERSION, WINE_NX_RUNTIME_BUILD, own_nro,
              runtime_address_space_bits() );
    runtime_boost_thread_limit();
    /* Before anything writes a program's log or the snapshots again. */
    report_recover();
    log_line( "[REMOTE] closed log snapshots v1: %s (remote-snapshot.txt)",
              remote_snapshot_enabled ? "enabled" : "disabled" );
    log_line( "[LOWVA] forwarder title %016llx", runtime_title_id() );
    low_window_available = wine_nx_low_window_probe( log_line_plain );
    /* The launcher can access SteamGridDB before a game is selected. */
    log_memory_map( "start-up" );
    log_line( "[MAP] start-up: %d regions the loader already had lent", loader_lent_count );
    wine_nx_runtime_network_init();
    log_lent_memory( "the network" );

#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_start(void);

        wine_nx_usb_start();
    }
#endif
    mkdir( CONFIG_DIR, 0777 );
    wine_nx_config_load( &runtime_config, CONFIG_FILE );
    autorun = config_bool( "run-the-chosen-program", 0, "run-entry.txt", 0 );
    wine_nx_runtime_verbose = config_bool( "verbose-log", 0, "verbose.txt", 0 );
    /* Pinned GPU buffers are CPU-cacheable unless asked for the old mapping,
     * which is there to compare the two. */
    if (&wine_nx_nouveau_pin_cached && !config_bool( "gl-pinned-buffers-cached", 1, "gl-uncached.txt", 1 ))
        wine_nx_nouveau_pin_cached = 0;
    if (&wine_nx_nouveau_skip_clean && !config_bool( "gl-clean-before-submit", 1, "gl-noclean.txt", 1 ))
        wine_nx_nouveau_skip_clean = 1;
    else if (&wine_nx_nouveau_skip_clean && config_bool( "gl-clean-test", 0, "gl-clean-test.txt", 0 ))
        clean_alternates = 1;
    if (&wine_nx_nouveau_pin_cached && &wine_nx_nouveau_skip_clean)
        log_line( "[INIT] pinned GPU buffers %s, cache clean before submissions %s",
                  wine_nx_nouveau_pin_cached ? "cacheable" : "uncached",
                  wine_nx_nouveau_skip_clean ? "off" : clean_alternates ? "alternating from 60 s, 30 s off/30 s on" : "on" );
    if (!config_bool( "core-balancing", 1, "no-balance.txt", 1 )) wine_nx_balance_enabled = 0;
    log_line( "[INIT] core balancing %s", wine_nx_balance_enabled ? "on" : "off" );
    runtime_profile = config_bool( "profiler", 0, "profile.txt", 0 );
    /* The key map keeps a file of its own: it is a line for each control, with
     * room for the comments that say what the codes mean. */
    read_key_map( CONFIG_DIR "/keys.txt" );
    read_key_map( RUNTIME_DIR "/keys.txt" );
    if (!config_bool( "display-devices", 1, "no-display-devices.txt", 1 )) wine_nx_display_devices = 0;
    log_line( "[INIT] display devices %s", wine_nx_display_devices ? "registered" : "off" );
    if (!config_bool( "windows-through-opengl", 1, "framebuffer.txt", 1 )) wine_nx_compositor_mode = 0;
    log_line( "[INIT] windows shown by %s",
              wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    /* Both are wanted on the way out, when the card is a poor thing to ask. */
    runtime_loader_anyway = config_bool( "hand-the-process-back-anyway", 0, "loader-anyway.txt", 0 );
    runtime_reopen_launcher = config_bool( "reopen-the-launcher-on-exit", 1, "reload-launcher.txt", 0 );
    runtime_dxvk_on_add = wine_nx_config_bool( &runtime_config, "dxvk-for-new-games", 1 );
    wine_nx_pad_emulation = wine_nx_config_bool( &runtime_config, "controller-as-keyboard-and-mouse", 0 );
    {
        extern int wine_nx_xinput_vibration_enabled;
        wine_nx_xinput_vibration_enabled = wine_nx_config_bool( &runtime_config, "controller-vibration", 1 );
        wine_nx_directx10_enabled = wine_nx_config_bool( &runtime_config, "directx10", 1 );
        {
            char dmode[32];
            if (wine_nx_config_string_value( &runtime_config, "dinput-gamepad", dmode, sizeof(dmode) ))
                wine_nx_dinput_gamepad_mode = parse_dinput_gamepad_mode( dmode );
            else
                wine_nx_dinput_gamepad_mode = wine_nx_config_bool( &runtime_config, "dinput-gamepad", 1 ) ? 1 : 0;
            if (wine_nx_config_string_value( &runtime_config, "mouse-sensitivity", dmode, sizeof(dmode) ))
                mouse_scale = parse_mouse_scale( dmode );
            if (wine_nx_config_string_value( &runtime_config, "button-layout", dmode, sizeof(dmode) ))
                wine_nx_xinput_button_layout = parse_button_layout( dmode );
            if (wine_nx_config_string_value( &runtime_config, "mouse-cursor", dmode, sizeof(dmode) ))
                wine_nx_cursor_mode = parse_cursor_mode( dmode );
        }
    }
    wine_nx_swkbd_auto_enabled = config_bool( "keyboard-on-text-focus", 1, "no-swkbd-auto.txt", 1 );
    log_line( "[INIT] on-screen keyboard opens on text focus: %s", wine_nx_swkbd_auto_enabled ? "yes" : "no" );
    if (runtime_config_moved && wine_nx_config_save( &runtime_config, CONFIG_FILE ))
        log_line( "[CONFIG] settings written to %s", CONFIG_FILE );
#ifdef WINE_NX_VULKAN
    /* This runtime links mesa-switch (switch-dev image); vulkan-probe.txt
     * reports what its NVK offers, for Vulkan and DXVK (vulkan_probe.c). */
    {
        int vulkan_probe = config_bool( "vulkan-probe", 0, "vulkan-probe.txt", 0 );

#ifdef __SWITCH2__
        log_line( "[INIT] OunceVK OpenGL and Vulkan; Vulkan probe %s",
#else
        log_line( "[INIT] Mesa from mesa-switch: OpenGL through nvc0, Vulkan through NVK; Vulkan probe %s",
#endif
                  vulkan_probe ? "on" : "off" );
        if (vulkan_probe)
        {
            extern void wine_nx_vulkan_probe( void );

            wine_nx_vulkan_probe();
            log_lent_memory( "the Vulkan probe" );
        }
    }
#endif
#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_wait(void);

        wine_nx_usb_wait();
    }
#endif
    forwarded_game = runtime_forwarded_game( target, sizeof(target) );
    if (forwarded_game < 0) launch_error = "This shortcut no longer matches a game in the library. Create it again from the game's Library settings.";
    else if (forwarded_game > 0 && access( target, R_OK ))
    {
        launch_error = "The shortcut's game is unavailable. Connect its USB drive or use Locate executable in the game's Library settings.";
        forwarded_game = -1;
    }
    if (!forwarded_game && read_first_line( RUN_NEXT_FILE, target, sizeof(target) ) && target[0])
    {
        char chain[sizeof(chain_owner) + sizeof(chain_args) + 16], *owner, *args;

        remove( RUN_NEXT_FILE );
        /* One use, like the file it came with: who started this program. */
        if (read_first_line( CHAIN_FILE, chain, sizeof(chain) ) && (owner = strchr( chain, '\t' )))
        {
            *owner++ = 0;
            if ((args = strchr( owner, '\t' ))) *args++ = 0;
            chain_depth = (unsigned int)strtoul( chain, NULL, 10 );
            snprintf( chain_owner, sizeof(chain_owner), "%s", owner );
            snprintf( chain_args, sizeof(chain_args), "%s", args ? args : "" );
            snprintf( chain_target, sizeof(chain_target), "%s", target );
            resumed_program = 1;
        }
        remove( CHAIN_FILE );
        if (resumed_program || !access( COMPONENTS_DONE, F_OK ))
        {
            autorun = resumed_program = 1;
            log_line( "[SETUP] resuming %s", target );
        }
        else
        {
            log_line( "[SETUP] previous Windows setup was interrupted; opening the library" );
            snprintf( target, sizeof(target), "%s", DEFAULT_TARGET );
        }
    }
#ifdef __SWITCH2__
    if (!horizon_guest_mappings_available())
    {
        guest_memory_error = horizon_guest_mapping_error();
        log_line( "[FAIL] Windows startup: %s", guest_memory_error );
        if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
        {
            launch_error = guest_memory_error;
            forwarded_game = -1;
            resumed_program = 0;
        }
    }
#endif
    if ((forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0])) &&
        steam_update_blocked( RUNTIME_DIR, (forwarded_game || resumed_program) ? target : argv[1] ))
    {
        launch_error = "Update incomplete. Use Manage > Check for updates before playing.";
        forwarded_game = -1;
        resumed_program = autorun = 0;
    }
    /* A program started without the launcher -- from its forwarder, resumed
     * after the components setup, or named on the command line -- needs the
     * card's Windows DLLs as much as one chosen there. Without them, or with
     * DLLs from an earlier release that do not match this runtime, Wine could
     * only stop in the loader, and on the screen that is a black one. The
     * launcher offers them instead. */
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        char why[160];

        if (!horizon_dlls_ready( RUNTIME_DIR, horizon_dll_runtime_features,
                                 sizeof(horizon_dll_runtime_features) / sizeof(horizon_dll_runtime_features[0]),
                                 why, sizeof(why) ))
        {
            log_line( "[DLLS] %s The launcher offers them.", why );
            launch_error = "Games need Autorun's Windows DLLs. Download them in Settings > System > Windows DLLs.";
            forwarded_game = -1;
            resumed_program = autorun = 0;
        }
    }
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        const char *name;

        autorun = 1;
        if (!resumed_program && !forwarded_game) snprintf( target, sizeof(target), "%s", argv[1] );
        name = strrchr( target, '/' );
        log_line( "[TARGET] starting %s", name ? name + 1 : target );
    }
    else
    {
        struct wine_nx_launcher_options options =
        {
            .runtime_dir = RUNTIME_DIR,
            .emummc = runtime_on_emummc(),
            .build = "CorkDeck " CORKDECK_VERSION " (" WINE_NX_RUNTIME_BUILD ")",
            .machine_of = launcher_machine,
#ifdef __SWITCH2__
            .unlock_engine = unlock_engine_once,
            .retry_guest_memory = retry_guest_memory,
#endif
#ifdef WINE_NX_USB_STORAGE
            .list_usb = wine_nx_usb_list,
#endif
            .address_space_bits = runtime_address_space_bits(),
            .low_window = low_window_available,
            .four_cores_available = wine_nx_four_cores_available(),
            .reopen_launcher = runtime_reopen_launcher,
            .dxvk_on_add = runtime_dxvk_on_add,
#ifndef __SWITCH2__
            .own_forwarder = runtime_title_id() == wine_nx_forwarder_title_id( RUNTIME_DIR "/wine-nx-runtime.nro", NULL ),
            .install_forwarder = launcher_install_forwarder,
            .install_game_forwarder = launcher_install_game_forwarder,
#endif
            .launch_error = launch_error,
            .guest_memory_error = guest_memory_error,
            .schedule_restart = envHasNextLoad() ? launcher_schedule_restart : NULL,
#ifdef WINE_NX_VULKAN
            .vulkan = 1,
#endif
            .verbose = wine_nx_runtime_verbose,
            .profile = runtime_profile,
            .framebuffer = !wine_nx_compositor_mode,
            .swkbd_auto = wine_nx_swkbd_auto_enabled,
        };
        int chosen;

        /* Without a program on the command line, let the user choose one;
         * target.txt only preselects the last choice. The launcher draws with
         * SDL, so the console gives up the screen until it returns. */
        read_first_line( RUNTIME_DIR "/target.txt", target, sizeof(target) );
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        log_line( "[LAUNCHER] bringing the screen up: closing the console" );
        consoleExit( NULL );
        wine_nx_console_active = 0;
        log_lent_memory( "the settings" );
        log_line( "[LAUNCHER] bringing the screen up: the launcher" );
        wine_nx_runtime_network_fast( 1 );
        /* Before anything in the launcher opens an HTTPS connection. */
        mkdir( RUNTIME_DIR "/corkdeck", 0777 );
        if (!corkdeck_ca_install( CORKDECK_CA_BUNDLE ))
            log_line( "[NET] the certificate list could not be written; HTTPS will fail" );
#ifdef CORKDECK_BUILTIN_UPDATER
        options.check_updates = !strcasecmp( own_nro, RUNTIME_DIR "/wine-nx-runtime.nro" ) ||
                                !strcasecmp( own_nro, "/switch/wine/wine-nx-runtime.nro" );
#endif
#ifdef __SWITCH2__
        if (!options.launch_error)
        {
            FILE *notice = fopen( LOAD_DIALOG_NOTICE, "r" );
            if (notice)
            {
                int code = fgetc(notice);
                fclose(notice);
                unlink(LOAD_DIALOG_NOTICE);
                options.launch_error = code == 'S' ?
                    "Steam could not start the game (S:0000065432). The Windows error dialog could not be displayed." :
                    "Steam could not start the game (6:0000065432). The Windows error dialog could not be displayed.";
            }
        }
#endif
        chosen = wine_nx_launcher_run( &options, target, sizeof(target) );
#ifdef __SWITCH2__
        /* SDL has destroyed its renderer and window. The old VI2 layer
         * retains a single-use GPU session even after EGL shuts down. */
        if (chosen)
        {
            Result layer_rc = nwindowReleaseVi2Layer( nwindowGetDefault() );
            log_line( "[NXFB] launcher VI2 release rc=%#x", layer_rc );
        }
#endif
        lan_log_network_pause();
        wine_nx_runtime_network_fast( 0 );
        lan_log_network_resume();
        if (chosen) lan_log_game_phase();
        log_lent_memory( "the launcher" );
        /* The console stays off from here: after SDL's EGL surface let the
         * screen go, libnx's console was set up but could not dequeue a buffer,
         * and its first line aborted in framebufferBegin (build 106). The log
         * goes to the file until the compositor or the framebuffer, which set
         * up every buffer as EGL does, takes the screen. */
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        /* The shell changes the general settings and writes them itself (the
         * settings model, app/app_settings.h); what the runtime keeps of them
         * is read back from the file it left. */
        wine_nx_config_load( &runtime_config, CONFIG_FILE );
        {
            char value[64];
            mouse_scale = wine_nx_config_string_value( &runtime_config, "mouse-sensitivity", value, sizeof(value) )
                          ? parse_mouse_scale( value ) : 1.0;
            wine_nx_xinput_button_layout = wine_nx_config_string_value( &runtime_config, "button-layout", value, sizeof(value) )
                                          ? parse_button_layout( value ) : 0;
        }
        runtime_reopen_launcher = wine_nx_config_bool( &runtime_config, "reopen-the-launcher-on-exit", 1 );
        runtime_dxvk_on_add = wine_nx_config_bool( &runtime_config, "dxvk-for-new-games", 1 );
        wine_nx_swkbd_auto_enabled = wine_nx_config_bool( &runtime_config, "keyboard-on-text-focus", 1 );
        if (!wine_nx_config_bool( &runtime_config, "core-balancing", 1 )) wine_nx_balance_enabled = 0;
        if (!chosen)
        {
            log_line( "[LAUNCHER] closed without starting a program" );
#ifdef CORKDECK_BUILTIN_UPDATER
            if (options.update_restart) launcher_schedule_restart();
#endif
            if (options.reboot_requested)
            {
                Result rc = bpcInitialize();
                if (R_SUCCEEDED( rc ))
                {
                    fflush( NULL );
                    rc = bpcRebootSystem();
                    bpcExit();
                }
                log_line( "[SETUP] Console restart returned 0x%x; restart from the HOME menu if needed", rc );
            }
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
        autorun = 1;
    }

    if (steam_update_blocked( RUNTIME_DIR, target ))
    {
        log_line( "[STEAM] refusing to start a partially updated game" );
        leave_cleanly();
        return 0;
    }
    run_components_first( target, sizeof(target) );
#ifdef __SWITCH2__
    if (!chain_owner[0])
    {
        char shipping[sizeof(target)];
        if (launcher_shipping_target( target, shipping, sizeof(shipping), launcher_machine ) == shipping)
        {
            strcpy( shipping_owner, target );
            strcpy( target, shipping );
            strcpy( chain_target, shipping );
            log_line( "[LAUNCHER] Direct Win64 launch: %s (profile %s)", target, shipping_owner );
        }
    }
#endif

    /* From here a thread may be asked to end; this one comes back here. */
    if (setjmp( quit_jump )) return return_to_launcher();
    quit_jump_ready = 1;

    /* The program's own settings, written by the launcher next to it, over the global files. */
    {
        struct launcher_settings settings;
        struct launcher_kv kv;
        char settings_path[520];

        runtime_d3d = LAUNCHER_D3D_DXVK;
        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
        runtime_dxvk_hud = 0;
#ifdef WINE_NX_FEX
        runtime_fex = 1;
#else
        runtime_fex = 0;
#endif
        runtime_four_cores = 1;
        horizon_fast_sync_enabled = LAUNCHER_DEFAULT_FAST_SYNC;
#ifdef WINE_NX_VULKAN
        wine_nx_graphics_configure( 0, 1 );
        wine_nx_upscaling_configure( 0, 0.4f );
#endif
#ifdef WINE_NX_LSFG
        wine_nx_lsfg_configure( 0, 1, 1 );
#endif
        runtime_vkd3d_version[0] = 0;
        runtime_dxvk_version[0] = 0;
        if (target[1] != ':' &&
            launcher_program_settings_path( RUNTIME_DIR, settings_owner( target ), settings_path, sizeof(settings_path) ) &&
            launcher_kv_load( &kv, settings_path ))
        {
            runtime_profile_kv = kv;
            runtime_profile_read = 1;
            {
                char vbuf[16];
                if (launcher_kv_get( &kv, "directx10", vbuf, sizeof(vbuf) ))
                    wine_nx_directx10_enabled = strcmp( vbuf, "0" ) != 0 && strcasecmp( vbuf, "off" ) != 0;
                if (launcher_kv_get( &kv, "dinput-gamepad", vbuf, sizeof(vbuf) ))
                    wine_nx_dinput_gamepad_mode = parse_dinput_gamepad_mode( vbuf );
                if (launcher_kv_get( &kv, "mouse-sensitivity", vbuf, sizeof(vbuf) ))
                    mouse_scale = parse_mouse_scale( vbuf );
                if (launcher_kv_get( &kv, "button-layout", vbuf, sizeof(vbuf) ))
                {
                    wine_nx_xinput_button_layout = parse_button_layout( vbuf );
                }
                if (launcher_kv_get( &kv, "mouse-cursor", vbuf, sizeof(vbuf) ))
                    wine_nx_cursor_mode = parse_cursor_mode( vbuf );
            }
            /* What the program's file leaves out follows the general settings:
             * runtime_profile_kv above keeps the file as it is, for the report. */
            app_settings_fill_profile( &kv, &runtime_config );
            launcher_settings_read( &kv, &settings );
            horizon_fast_sync_enabled = settings.fast_sync;
#ifdef WINE_NX_FEX
            runtime_fex = settings.fex;
#endif
            runtime_four_cores = settings.four_cores;
#ifdef WINE_NX_VULKAN
            extern void wine_nx_vulkan_set_host_reserve( unsigned int mib );
            int reserve_mib = launcher_kv_get_int( &kv, "vulkan-host-reserve-mib", 0 );

            runtime_d3d = settings.d3d;
            if (runtime_d3d != LAUNCHER_D3D_WINE && reserve_mib >= 64 && reserve_mib <= 512)
                wine_nx_vulkan_set_host_reserve( reserve_mib );
            runtime_dxvk_source = settings.dxvk_source;
            runtime_dxvk_hud = settings.dxvk_hud;
            wine_nx_graphics_configure( launcher_frame_limits[settings.frame_limit], settings.vsync );
            wine_nx_upscaling_configure( settings.upscaling, launcher_sharpness_values[settings.upscaling_sharpness] );
#ifdef WINE_NX_LSFG
            wine_nx_lsfg_configure( settings.lsfg_enabled, settings.lsfg_performance, settings.lsfg_flow );
#endif
            memcpy( runtime_vkd3d_version, settings.vkd3d_version, sizeof(runtime_vkd3d_version) );
            memcpy( runtime_dxvk_version, settings.dxvk_version, sizeof(runtime_dxvk_version) );
            if (runtime_d3d != LAUNCHER_D3D_WINE)
            {
                struct launcher_kv graphics;

                if (!launcher_dxvk_config( &settings, graphics.text, sizeof(graphics.text) ))
                    return return_to_launcher();
                {
                    struct launcher_kv game;
                    char game_conf[520], *slash;

                    snprintf( game_conf, sizeof(game_conf), "%s", target );
                    if ((slash = strrchr( game_conf, '/' )) &&
                        (size_t)(slash + 1 - game_conf) + sizeof("dxvk.conf") <= sizeof(game_conf))
                    {
                        strcpy( slash + 1, "dxvk.conf" );
                        if (launcher_kv_load( &game, game_conf ) && game.size)
                            log_line( launcher_dxvk_config_add( graphics.text, sizeof(graphics.text),
                                                                game.text, game.size )
                                      ? "[DXVK] %s read after the launcher's settings"
                                      : "[DXVK] %s left out: too large", game_conf );
                    }
                }
                graphics.size = strlen( graphics.text );
                {
                    struct launcher_kv experiment;
                    if (launcher_kv_load(&experiment, RUNTIME_DIR "/dxvk-experiment.conf") && experiment.size)
                        log_line(launcher_dxvk_config_add(graphics.text, sizeof(graphics.text), experiment.text, experiment.size)
                                 ? "[DXVK] experimental config applied after game settings"
                                 : "[DXVK] experimental config rejected: too large");
                    graphics.size = strlen(graphics.text);
                }
                if (!launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" ))
                {
                    log_line( "[DXVK] could not write graphics settings" );
                    return return_to_launcher();
                }
                log_line( "[DXVK] HUD %s, frame limit %s, VSync %s",
                          launcher_hud_labels[settings.dxvk_hud], launcher_frame_limit_labels[settings.frame_limit],
                          settings.vsync ? "on" : "off" );
            }
#endif
            log_line( "[SETTINGS] %s: verbose %s, profiler %s, windows %s, Direct3D %s", settings_path,
                      settings.verbose < 0 ? "global" : settings.verbose ? "on" : "off",
                      settings.profile < 0 ? "global" : settings.profile ? "on" : "off",
                      settings.framebuffer < 0 ? "global" : settings.framebuffer ? "framebuffer" : "compositor",
#ifdef WINE_NX_VULKAN
                      settings.d3d == LAUNCHER_D3D_WINE ? "Wine" :
                      settings.d3d == LAUNCHER_D3D_DXVK ? "DXVK" : "DXVK + VKD3D" );
#else
                      settings.d3d != LAUNCHER_D3D_WINE ? "Wine (DXVK needs the Vulkan runtime)" : "Wine" );
#endif
        }
    }

    {
        USHORT machine = 0;

        runtime_target_machine( target, &machine );
        runtime_resolve_settings( target, machine );
    }
#ifdef __SWITCH2__
    /* The decoder checks the actual H.264 stream and NV12 output type,
     * and keeps the software path when the hardware rejects a stream. */
    {
        extern int wine_nx_hw_video;
        wine_nx_hw_video = 1;
    }
#endif
    {
        /* Its own language: Wine's locale before NLS starts, and the word the
         * local Steamworks library gives the game. */
        const struct game_language *language =
            game_language_find( runtime_settings.values[APP_SET_GAME_LANGUAGE].text );

        steam_local_game_language( language ? language->steam : NULL );
        if (language)
        {
            setenv( "WINE_NX_GAME_LOCALE", language->locale, 1 );
            log_line( "[LANGUAGE] the program runs in %s (%s)", language->steam, language->locale );
        }
        else unsetenv( "WINE_NX_GAME_LOCALE" );
    }
    /* The performance display may be chosen for every program at once, so the
     * value that applies is the model's, not the profile's alone. */
    if (app_settings_get( &runtime_settings, APP_SET_DXVK_HUD ) >= 0)
        runtime_dxvk_hud = app_settings_get( &runtime_settings, APP_SET_DXVK_HUD );
    wine_nx_runtime_verbose = app_settings_get( &runtime_settings, APP_SET_VERBOSE ) > 0;
    runtime_profile = app_settings_get( &runtime_settings, APP_SET_PROFILER ) > 0;
    wine_nx_compositor_mode = !app_settings_get( &runtime_settings, APP_SET_WINDOWS );
#ifdef __SWITCH2__
    /* Zink can keep VI2 busy after EGL detaches. Close the framebuffer
     * synchronously before Vulkan takes over. Respect explicit choices. */
    if (wine_nx_compositor_mode && runtime_d3d != LAUNCHER_D3D_WINE &&
        runtime_settings.values[APP_SET_WINDOWS].layer[APP_LAYER_PROFILE] < 0 &&
        runtime_settings.values[APP_SET_WINDOWS].source != APP_LAYER_EXPERIMENT)
    {
        wine_nx_compositor_mode = 0;
        log_line( "[NXVK] Framebuffer startup windows for Vulkan handoff" );
    }
#endif
    wine_nx_pad_emulation = app_settings_get( &runtime_settings, APP_SET_PAD_AS_KEYBOARD ) > 0;
    {
        extern int wine_nx_xinput_vibration_enabled;
        wine_nx_xinput_vibration_enabled = app_settings_get( &runtime_settings, APP_SET_CONTROLLER_VIBRATION ) > 0;
    }
    remote_snapshot_enabled = app_settings_get( &runtime_settings, APP_SET_REMOTE_SNAPSHOT ) > 0;
    /* Views of files read on demand (upstream 4c9841d0, horizon.c): the
     * program's setting, or lazy-file-views.txt in its folder, which a game's
     * own setup can leave there. */
    {
        extern int wine_nx_lazy_file_views;
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*slazy-file-views.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        wine_nx_lazy_file_views = app_settings_get( &runtime_settings, APP_SET_LAZY_FILE_VIEWS ) > 0 ||
            (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ));
    }
    if (!app_settings_get( &runtime_settings, APP_SET_DIAGNOSTICS_MODE ))
    {
        log_line( "[BUILD] diagnostics are switched off: from here only failures are written" );
        lan_log_stop();
        runtime_log_failures_only = 1;
    }
    horizon_server_profile_enabled = runtime_profile;
    game_log_session_dir = session_log_dir;
    game_log_session_start = session_start;
    if (!runtime_log_failures_only) open_game_log( target );
    startup_checkpoint( "Launch settings resolved; initializing host runtime" );
    wine_nx_perf_start( app_settings_get( &runtime_settings, APP_SET_PERF_COUNTERS ) > 0 ? NX_PERF_CONTINUOUS : 0 );
    log_line( "wine-nx-runtime: generic Wine ntdll PE loader path" );
    log_line( "[BUILD] %s", WINE_NX_RUNTIME_BUILD );
    log_line( "[SYNC] %s", horizon_fast_sync_enabled ? "Horizon queued waits" : "Standard" );
    startup_checkpoint( "Configuring CPU affinity and worker policy" );
    wine_nx_thread_configure_cores( runtime_four_cores );
    wine_nx_thread_configure_policy( (int)runtime_setting_number( APP_SET_WORKER_POLICY, 4 ) );
    {
        unsigned long mb = runtime_setting_number( APP_SET_SHADER_RAM_MB, 64 );

        wine_nx_shader_ram_configure(mb * 1024 * 1024);
        log_line("[SHADER-RAM] budget_mb=%lu persistent_backend=unchanged", mb);
        {
            extern void wine_nx_wait_configure(int);
            int waits = app_settings_get( &runtime_settings, APP_SET_WAIT_DIAGNOSTICS ) > 0;
            if (!unlink(RUNTIME_DIR "/wait-trace-once.flag")) waits = 1;
            wine_nx_wait_configure(waits);
            log_line("[WAIT-PENDING] diagnostics=%s", waits ? "enabled" : "disabled");
        }
        {
            wine_nx_stall_snapshots_enabled = app_settings_get( &runtime_settings, APP_SET_STALL_SNAPSHOTS ) > 0;
            log_line("[STALL] paused snapshots %s", wine_nx_stall_snapshots_enabled ? "enabled" : "disabled");
        }
    }
    log_line( "[SDCACHE] %s", sd_cache ? "sdmc reads cached: 128 KB chunks, 8 per file, 32 to 192 MB in all"
                                      : "no sdmc device; reads are not cached" );
    {
        extern int wine_nx_lazy_file_views;
        if (wine_nx_lazy_file_views)
            log_line( "[INIT] views of files read on demand (lazy-file-views): only the parts a program touches come from the card" );
    }
    log_line( "[INIT] verbose traces %s (verbose.txt)", wine_nx_runtime_verbose ? "on" : "off" );
    log_line( "[INIT] sampling profiler %s", runtime_profile ? "on" : "off" );
    log_line( "[INIT] windows shown by %s", wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    log_line( "[TARGET] %s", target );
    snprintf( chain_target, sizeof(chain_target), "%s", target );
    if (chain_owner[0]) log_line( "[CHAIN] started by %s (step %u), with its settings", chain_owner, chain_depth );

    startup_checkpoint( "Reading the executable's machine type" );
    status = runtime_target_machine( target, &target_machine );
    if (status || (status = horizon_set_process_machine( target_machine )))
    {
        log_line( "[FAIL] target machine status=%08x", status );
        park_forever();
    }
    main_image_info.Machine = target_machine;
#ifdef __SWITCH2__
    if (horizon_uses_kaihen_guest_vm())
        nx_clocks_start( &runtime_config, log_flusher_running );
#endif
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
    /* Use the existing per-thread exception entry for the Box64 loader too.
     * The default handler shares one stack and touches the interrupted stack
     * before switching away. This does not select the FEX translator. */
    if (horizon_uses_kaihen_guest_vm() && target_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        if (wine_nx_fex_exception_attach())
            log_line("[FAIL] using shared exception stack for the main thread");
        else log_line("[CPU] dedicated exception stack ready");
    }
    if (runtime_fex && horizon_uses_kaihen_guest_vm())
    {
        const char *reason = NULL;
        int error = 0;
        if (app_settings_get(&runtime_settings, APP_SET_TRANSLATOR) != 1)
            reason = "no matching staged CPU module";
        else if (!access(RUNTIME_DIR "/disable-fex.txt", F_OK) || !access(RUNTIME_DIR "/disable-jit.txt", F_OK))
            reason = "disabled by runtime override";
        else if ((error = wine_nx_fex_exception_attach())) reason = "thread attachment";
        else if ((error = wine_nx_fex_jit_probe())) reason = "staged JIT preflight";
        if (reason)
        {
            runtime_fex = 0;
            log_line("[CPU] FEX unavailable (%s, rc=%d), using Box64", reason, error);
        }
        else log_line("[FEX] 2612.1 kaiHEN staged JIT preflight passed, ABI 4");
    }
#endif
    if (runtime_fex)
    {
#ifdef WINE_NX_FEX
        const char *cpu_module = target_machine == IMAGE_FILE_MACHINE_AMD64 ?
                                 WINE_SYSTEM_DIR "/libarm64ecfex.dll" :
                                 WINE_SYSTEM_DIR "/libwow64fex.dll";

        if ((target_machine != IMAGE_FILE_MACHINE_AMD64 && target_machine != IMAGE_FILE_MACHINE_I386) ||
            access( cpu_module, R_OK ))
        {
            log_line( "[FAIL] FEX CPU module missing or unsupported target: %04x (%s)", target_machine, cpu_module );
            return return_to_launcher();
        }
        startup_checkpoint( "Initializing FEX exception handling" );
        if (wine_nx_fex_exception_attach())
        {
            log_line( "[FAIL] FEX exception setup failed" );
            return return_to_launcher();
        }
        wine_nx_fex_active = 1;
#ifdef __SWITCH2__
        __atomic_store_n(&fex_boot_trace, 1, __ATOMIC_RELAXED);
#endif
#else
        log_line( "[FAIL] this runtime was built without FEX" );
        return return_to_launcher();
#endif
    }
    startup_set( STARTUP_TRANSLATOR );
    log_line( "[CPU] %s", target_machine == IMAGE_FILE_MACHINE_ARM64 ? "Native ARM64" :
#ifdef __SWITCH2__
                         runtime_fex ? "FEX-2612.1" : "Box64" );
#else
                         runtime_fex ? "FEX-2609" : "Box64" );
#endif
#ifdef WINE_NX_AMD64
    if (target_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        void *start, *end;

        horizon_get_address_space_limits( &start, &end );
        if ((ULONG_PTR)end < 0x8000000000ULL)
        {
            log_line( "[FAIL] AMD64 requires the 39-bit forwarder; current address space %p-%p", start, end );
            park_forever();
        }
    }
#endif
#ifdef WINE_NX_SWAP_POC
    {
        struct launcher_kv kv;
        if (launcher_kv_load( &kv, RUNTIME_DIR "/launcher.txt" ) &&
            launcher_kv_get_int( &kv, "swap-mb", 0 ))
        {
            unsigned int size = launcher_kv_get_int( &kv, "swap-mb", 0 );
            u64 bits = 0;
            svcGetInfo( &bits, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 );
            if (bits < (UINT64_C(1) << 36) || swap_file_open( &game_swap, RUNTIME_DIR "/swap-poc", size ))
            {
                log_line( "[SWAP-GAME] startup failed: check SD swap files and the 39-bit forwarder (errno=%d fs=0x%x)",
                          errno, game_swap.store.fs_error );
                return return_to_launcher();
            }
            struct horizon_swap_storage storage = { &game_swap, swap_file_save, swap_file_load,
                                                    swap_file_discard, game_swap.store.size };
            horizon_swap_configure( &storage );
            __atomic_store_n( &game_swap_open, 1, __ATOMIC_RELEASE );
            log_line( "[SWAP-GAME] enabled capacity=%uMiB reserve=128MiB path=" RUNTIME_DIR "/swap-poc", size );
        }
    }
#endif
    startup_checkpoint( "Initializing the Wine platform and syscall bridge" );
    wine_nx_runtime_platform_init();
    log_line( "[INIT] Wine paths/unix bridge ready" );
    startup_checkpoint( "Initializing Wine virtual memory" );
    virtual_init();
    log_line( "[INIT] virtual memory ready" );
    /* The symbol index ships with the runtime. Only the resolved profiler
     * setting permits pausing game threads. Start after guest reservations. */
    if (runtime_profile)
    {
        extern void wine_nx_profile_start( void );
        wine_nx_profile_start();
    }
    startup_checkpoint( "Creating the Wine server process" );
    server_init_process( virtual_alloc_first_thread_data() );
    log_line( "[INIT] server process initialized" );

    startup_checkpoint( "Initializing the Windows environment and locale" );
    wine_nx_runtime_environment_init();
    log_line( "[INIT] Wine NLS/environment ready" );
#ifdef __SWITCH2__
    /* Capture mapping failures before a Windows thread exists. */
    if (horizon_uses_kaihen_guest_vm() && !runtime_log_failures_only)
        hen_health_start( RUNTIME_DIR "/hen-health.txt", report_dir, WINE_NX_RUNTIME_BUILD );
#endif
    startup_checkpoint( "Mapping the Windows executable" );
    status = map_pe_image( target, &module, &view_size );
    if (status || !runtime_describe_image( module, view_size, &entry ))
    {
        log_line( "[FAIL] map target status=%08x", status ? status : STATUS_INVALID_IMAGE_FORMAT );
#ifdef __SWITCH2__
        /* No guest thread can reach a quit point here. Unwind on the main
         * thread instead of leaving the input watchdog to force termination. */
        request_shutdown( "executable mapping failed", 1 );
        return return_to_launcher();
#else
        park_forever();
#endif
    }
    main_module = module;
#ifdef __SWITCH2__
    nx_hot_image(target,(uintptr_t)module,view_size);
#endif
    startup_checkpoint( "Allocating the first Windows thread environment" );
    virtual_alloc_first_teb();
    teb = NtCurrentTeb();
    if (!teb || NtCurrentTeb() != teb || !teb->Peb)
    {
        log_line( "[FAIL] virtual_alloc_first_teb" );
        park_forever();
    }
    /* Upstream's start_main_thread does this; without it the PEB (and the
     * WoW64 PEB copied from it) reports zero processors to GetSystemInfo. */
    init_cpu_info();
    teb->Peb->NumberOfProcessors = cpu_count;
    /* Upstream's dbg_init also copies the debug channels to the page after
     * the WoW64 PEB, where the Windows-side ntdlls look them up. Left zeroed,
     * every channel is off there, so loader errors such as a missing DLL never
     * reach the log. dbg_init itself is not called because it moves the
     * unix-side debug buffers into TEBs, which the runtime's threads lack. */
    {
        struct __wine_debug_channel *options = (void *)((char *)teb->Peb + 2 * page_size);
        /* In the order of their names. seh: every exception a program raises, with its
         * code and address -- what a program that catches its own fault and leaves says nothing of. */
        static const char channels[][15] = { "dnsapi", "iphlpapi", "nsi", "secur32", "seh", "timestamp", "winhttp", "winsock" };
        unsigned int i = 0;

        for (; wine_nx_runtime_verbose && i < ARRAY_SIZE(channels); i++)
        {
            memcpy( options[i].name, channels[i], sizeof(channels[i]) );
            options[i].flags = (1 << __WINE_DBCL_ERR) | (1 << __WINE_DBCL_WARN) |
                               (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_TRACE);
        }
        options[i].name[0] = 0;
        /* Wine reports a good deal at warning level and returns quietly after
         * it, which is where wined3d refuses to start, so verbose runs want it. */
        options[i].flags = (1 << __WINE_DBCL_ERR) |
                           (wine_nx_runtime_verbose ? (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_WARN) : 0);
    }
    {
        unsigned long long total, used;

        horizon_get_memory_info( &total, &used );
        log_line( "[INIT] processors=%u memory=%llu MB used=%llu MB", (unsigned int)teb->Peb->NumberOfProcessors,
                  total >> 20, used >> 20 );
    }
    wine_nx_start_user_shared_data_clock();
    log_line( "[INIT] shared data clock initialized" );

#ifdef WINE_NX_AMD64
    if (target_machine != IMAGE_FILE_MACHINE_AMD64)
#endif
    {
        status = runtime_init_process_done( NULL );
        if (status)
        {
            log_line( "[FAIL] init_process_done status=%08x", status );
            park_forever();
        }
    }

    /* With the image mapped, so no thread-local page can be put where it has
     * to go, and before the program runs or makes a thread of its own. */
#ifdef __SWITCH2__
    if (target_machine == IMAGE_FILE_MACHINE_AMD64 && runtime_address_space_bits() == 39)
    {
        /* Only the Win32 reservation workaround needs the placeholder stacks. */
        extern unsigned int horizon_drop_thread_local_pages( unsigned int *found );
        unsigned int found, dropped = horizon_drop_thread_local_pages( &found );
        log_line( "[TLS] 39-bit x64 launch: %u low TLS pages, %u excluded, no placeholders", found, dropped );
    }
    else
#endif
    if (!low_window_available) hold_thread_local_pages();
    else log_line( "[TLS] kernel TLS stays above 4 GiB; placeholder threads not needed" );
#ifdef __SWITCH2__
    if ((target_machine == IMAGE_FILE_MACHINE_AMD64 || target_machine == IMAGE_FILE_MACHINE_I386) &&
        horizon_uses_kaihen_guest_vm() && !runtime_fex)
    {
        int jit_allowed = access(RUNTIME_DIR "/disable-jit.txt", F_OK) != 0;
#ifdef WINE_NX_BOX64_DYNAREC
        extern int wine_nx_box64_staged, wine_nx_box64_links_enabled;
        extern struct nx_code_gate wine_nx_code_gate;
        wine_nx_code_gate.legacy = access(RUNTIME_DIR "/legacy-box64-recycle.txt", F_OK) == 0;
        wine_nx_box64_staged = jit_allowed &&
            app_settings_get(&runtime_settings, APP_SET_BOX64_DYNAREC) > 0 &&
            access(RUNTIME_DIR "/disable-box64-dynarec.txt", F_OK) != 0;
        wine_nx_box64_links_enabled = wine_nx_box64_staged &&
            app_settings_get(&runtime_settings, APP_SET_BOX64_LINKS) > 0 &&
            access(RUNTIME_DIR "/disable-box64-links.txt", F_OK) != 0;
        wine_nx_box64_allow_returns = access(RUNTIME_DIR "/disable-box64-callret.txt", F_OK) != 0;
        /* Immutable for all translation passes and the lifetime of the cache. */
        wine_nx_box64_fast_direct = wine_nx_box64_links_enabled &&
            access(RUNTIME_DIR "/disable-box64-fast-direct.txt", F_OK) != 0;
        wine_nx_box64_fast_ret = wine_nx_box64_links_enabled &&
            wine_nx_box64_allow_returns &&
            access(RUNTIME_DIR "/disable-box64-fast-ret.txt", F_OK) != 0;
        log_line("[CPU] Box64 link budget=%u", (unsigned)NX_LINK_BUDGET);
        log_line("[CPU] Box64 fast_direct=%d fast_ret=%d", wine_nx_box64_fast_direct, wine_nx_box64_fast_ret);
        log_line("[CPU] kaiHEN %s Box64 dynarec=%d direct_links=%d",
                 target_machine == IMAGE_FILE_MACHINE_AMD64 ? "x64" : "x86",
                 wine_nx_box64_staged, wine_nx_box64_links_enabled);
#endif
        /* The fallback fragment decoder only accepts long-mode instructions. */
        if (jit_allowed && target_machine == IMAGE_FILE_MACHINE_AMD64)
        {
            IMAGE_NT_HEADERS64 *nt = runtime_nt_headers(module);
            size_t offset = nt->OptionalHeader.BaseOfCode, size = nt->OptionalHeader.SizeOfCode;
#ifdef WINE_NX_BOX64_DYNAREC
            if (wine_nx_box64_staged) {
                extern void nx_cache_image(const void *, size_t, uintptr_t, size_t);
                const IMAGE_SECTION_HEADER *sec=IMAGE_FIRST_SECTION(nt);
                for (unsigned j=0; j<nt->FileHeader.NumberOfSections; j++,sec++) {
                    if (sec->VirtualAddress!=offset || !(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
                        (sec->Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
                    size_t n=sec->Misc.VirtualSize;
                    if (offset<view_size && n<=view_size-offset) nx_cache_image((const char *)module+offset,n,(uintptr_t)module,view_size);
                    break;
                }
            }
#endif
            if (offset < view_size && size <= view_size - offset)
                nx_jit_start((const char *)module + offset, size);
        }
    }
#endif
    {
        params = runtime_create_process_params( target, &main_nt_name, dos_path, sizeof(dos_path) );
#ifdef __SWITCH2__
        clear_engine_unlock();
#endif
        if (!params)
        {
            log_line( "[FAIL] process parameter allocation" );
            park_forever();
        }
#ifdef __SWITCH2__
        _Static_assert( sizeof(dos_path) + 4 <= HORIZON_PROCESS_IMAGE_CHARS, "NT image name must fit" );
        horizon_record_process_image( &main_nt_name );
#endif
        runtime_init_peb_process( teb, module, params );
        log_line( "[PEB] image=%s nt=\\??\\%s", dos_path, dos_path );
#ifdef __SWITCH2__
        runtime_seed_windows_version();
        if (target_machine == IMAGE_FILE_MACHINE_I386 || target_machine == IMAGE_FILE_MACHINE_AMD64)
        {
            int wide = target_machine == IMAGE_FILE_MACHINE_AMD64;
            runtime_install_assemblies( wide );
            if (runtime_managed_x86 || (wide && managed_amd64_image( runtime_nt_headers(module), view_size )))
                runtime_install_framework( wide );
        }
#endif
        runtime_apply_install_script( target );
        if (target_machine == IMAGE_FILE_MACHINE_I386) runtime_prepare_legacy_steam( target );
        else if (target_machine == IMAGE_FILE_MACHINE_AMD64 && runtime_engine_active) runtime_register_engine64();

#ifdef WINE_NX_AMD64
        if (target_machine == IMAGE_FILE_MACHINE_AMD64)
        {
            BOOL suspend = FALSE;
            extern void wine_nx_start_arm64ec_thread( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

            startup_set( STARTUP_DLLS );
            status = runtime_prepare_arm64ec();
            if (!status) status = runtime_init_process_done( &suspend );
            log_line( "[AMD64] startup status=%08x", status );
            if (!status && autorun)
            {
                svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
                wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
                startup_set( STARTUP_GUEST );
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
                if (runtime_fex)
                {
                    extern __thread unsigned int wine_nx_loader_calls;
                    wine_nx_loader_calls = 96;
                    log_line("[FEX-BOOT] entering ARM64EC loader");
                }
#endif
                wine_nx_start_arm64ec_thread( (PRTL_THREAD_START_ROUTINE)entry, teb->Peb, suspend, teb );
            }
            park_forever();
        }
#endif
#ifdef WINE_NX_BOX64_INTERPRETER
        if (target_machine == IMAGE_FILE_MACHINE_I386)
        {
            status = runtime_start_wow64( module, entry, params, &main_nt_name, autorun );
            log_line( "[WOW64] startup status=%08x", status );
#ifdef __SWITCH2__
            if (status && __atomic_load_n( &startup_stage, __ATOMIC_ACQUIRE ) == STARTUP_DLLS)
            {
                request_shutdown( "WoW64 startup failed", 1 );
                return return_to_launcher();
            }
#endif
            park_forever();
        }
#endif
        registered_main = register_module( target, module, view_size, 1 );
        if (registered_main)
        {
            startup_set( STARTUP_DLLS );
            status = wine_nx_loader_bootstrap( &main_nt_name );
            log_line( "[LDR] bootstrap status=%08x", status );
            if (!status)
            {
                ldr_status = wine_nx_loader_fixup_main_imports();
                log_line( "[LDR] fixup_imports status=%08x", ldr_status );
                if (ldr_status && wine_nx_loader_last_import_dll()[0])
                    log_line( "[LDR] last failed import=%s status=%08x",
                              wine_nx_loader_last_import_dll(),
                              wine_nx_loader_last_import_status() );
                if (ldr_status && wine_nx_loader_last_open_path()[0])
                    log_line( "[LDR] last dll open=%s status=%08x",
                              wine_nx_loader_last_open_path(),
                              wine_nx_loader_last_open_status() );
                if (ldr_status && wine_nx_loader_last_export_diag()[0])
                    log_line( "[LDR] export diag=%s", wine_nx_loader_last_export_diag() );
                if (!ldr_status)
                {
                    attach_status = wine_nx_loader_attach_main();
                    log_line( "[LDR] process_attach status=%08x", attach_status );
                }
            }
        }
        log_line( "[READY] PE image is mapped by Wine ntdll; entry=%p", entry );
        if (autorun && !ldr_status && !attach_status)
        {
            log_line( "[RUN] run-entry.txt enabled; jumping to PE entry after Wine loader attach" );
            log_line( "[RUN] entry returned %d", call_pe_entry_point( entry ) );
        }
        else if (autorun)
        {
            /* Nothing will draw now, so the screen goes back to being the only
             * place this can be read without a computer. */
            wine_nx_console_quiet = 0;
            log_line( "[BLOCK] run-entry.txt enabled, but loader status import=%08x attach=%08x",
                      ldr_status, attach_status );
        }
    }

    park_forever();
    return 0;
}
