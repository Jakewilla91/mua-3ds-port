/* Headless PC backend. Runs a fixed number of frames, then asks to quit.
 * Purpose: boot and test game logic with no 3DS hardware or emulator.
 * Replace plat_gfx_* with an SDL2/OpenGL implementation later if you want
 * to see pictures on PC. */

#define _POSIX_C_SOURCE 199309L   /* clock_gettime under -std=c11 */

#include "platform/platform.h"
#include "platform/membudget.h"
#include "platform/fileutil.h"
#include "platform/savefile.h"
#include "host_gfx.h"
#include "platform/netpad.h"
#include "platform/netio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

#define HOST_MAX_FRAMES 120

static unsigned g_frame;

bool plat_init(void) { g_frame = 0; printf("[host] init\n"); return true; }
void host_audio_report(void); /* audio_host.c */

void plat_shutdown(void)
{
    plat_netpad_stop();
    plat_netio_shutdown();
    host_gfx_report();
    host_audio_report();
    printf("[host] shutdown after %u frames\n", g_frame);
}
void plat_log(const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    fputs("[host log] ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
}
void plat_fatal(const char* msg) { fprintf(stderr, "[host fatal] %s\n", msg); exit(1); }

bool plat_frame_begin(void) { return g_frame < HOST_MAX_FRAMES; }
void plat_frame_end(void) { g_frame++; }

uint64_t plat_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

void plat_sleep_ms(uint32_t ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, NULL);
}
bool plat_quit_requested(void) { return false; }     /* the headless host stops after HOST_MAX_FRAMES instead */

/* ---- Filesystem ---- */
struct PlatFile { FILE* fp; };

PlatFile* plat_file_open(const char* path)
{
    FILE* fp = fopen(path, "rb");
    if (!fp) return NULL;
    PlatFile* f = (PlatFile*)malloc(sizeof *f);
    if (!f) { fclose(fp); return NULL; }
    f->fp = fp;
    return f;
}
size_t plat_file_read(PlatFile* f, void* dst, size_t n) { return fread(dst, 1, n, f->fp); }
bool   plat_file_seek(PlatFile* f, size_t off) { return fseek(f->fp, (long)off, SEEK_SET) == 0; }
size_t plat_file_size(PlatFile* f) { return plat_stdio_size(f->fp); }   /* PLAT_FILE_SIZE_ERROR on failure */
void plat_file_close(PlatFile* f) { if (f) { fclose(f->fp); free(f); } }

bool plat_save_write(const char* slot, const void* data, size_t n)
{
    char path[256];
    if (!plat_savefile_path(path, sizeof path, "save_", slot)) return false;     /* invalid slot name */
    return plat_savefile_write(path, data, n);                       /* versioned, checksummed, crash-safe: platform/savefile.h */
}
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n)
{
    char path[256];
    if (out_n) *out_n = 0;
    if (!plat_savefile_path(path, sizeof path, "save_", slot)) return false;
    return plat_savefile_read_ex(path, dst, cap, out_n, plat_save_slot_allows_raw(slot) ? PLAT_SAVE_ALLOW_RAW : 0u);   /* false when missing, corrupt, or larger than cap */
}

/* ---- Input: no devices; always idle ---- */
void plat_input_poll(PlatInput* out) { memset(out, 0, sizeof *out); }

/* ---- Graphics: see gfx_host.c ---- */

/* ---- Audio: see audio_host.c ---- */

void plat_mem_log_report(const char* label)
{
    char buf[1024];
    plat_mem_format_report(buf, sizeof buf);
    plat_log("memory (%s):\n%s", label ? label : "report", buf);
}
