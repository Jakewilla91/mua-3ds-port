/* Nintendo 3DS backend (devkitARM + libctru + citro3d). Skeleton only.
 * Each TODO is a work item; see docs/PLAN.md milestones 3-5. */

#include "platform/platform.h"
#include "platform/fileutil.h"
#include "platform/savefile.h"
#include "platform/netio.h"
#include "platform/netpad.h"
#include "shader_n3ds.h"
#include "gfx_n3ds.h"
#include "audio_n3ds.h"
#include "platform/membudget.h"
#include <3ds.h>
#include <citro3d.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

C3D_RenderTarget* g_top;
C3D_RenderTarget* g_bottom;
static bool g_is_new3ds;

void plat_log(const char* fmt, ...)
{
    char buf[256];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
    svcOutputDebugString(buf, n);

    /* Also to sdmc:/mua3ds.log. Emulators hide debug-level messages by default, so the
     * debug log alone is easy to miss. The first message of a run truncates the file;
     * later ones append. Harmless if the SD card is not available. */
    static bool started;
    FILE* f = fopen("sdmc:/mua3ds.log", started ? "a" : "w");
    if (f) {
        started = true;
        fwrite(buf, 1, (size_t)n, f);
        fputc('\n', f);
        fclose(f);
    }
}

/* Without this, a failed start just exits and the emulator silently returns to its
 * game list. Tear down the GPU, bring up a text console, show the message, wait. */
/* Which parts of the graphics stack are up, so teardown (normal, failed init, plat_fatal)
 * only undoes what exists and never runs twice. */
static bool g_gfx_up, g_c3d_up, g_ndsp_up, g_romfs_up;

static size_t g_target_booked[2];                     /* [0] top, [1] bottom: VRAM booked in platform/membudget.h */
static void delete_targets(void)
{
    if (g_top)    { C3D_RenderTargetDelete(g_top);    g_top = NULL; }
    if (g_bottom) { C3D_RenderTargetDelete(g_bottom); g_bottom = NULL; }
    for (int i = 0; i < 2; i++)
        if (g_target_booked[i]) { plat_mem_release(PLAT_MEM_TARGET, g_target_booked[i]); g_target_booked[i] = 0; }
}

void plat_mem_log_report(const char* label)
{
    char buf[1024];
    plat_mem_format_report(buf, sizeof buf);
    plat_log("memory (%s): system free: linear %u, vram %u\n%s", label ? label : "report",
             (unsigned)linearSpaceFree(), (unsigned)vramSpaceFree(), buf);
}

/* Tears down the GPU side (render targets, citro3d). gfx itself stays up so a text console
 * can still be shown by plat_fatal. */
static void gpu_down(void)
{
    n3ds_gfx_exit();
    n3ds_shader_exit();
    delete_targets();
    if (g_c3d_up) { C3D_Fini(); g_c3d_up = false; }
}

/* Without this, a failed start just exits and the emulator silently returns to its
 * game list. Tear down the GPU, bring up a text console, show the message, wait. */
void plat_fatal(const char* msg)
{
    plat_log("FATAL: %s", msg);
    if (!g_gfx_up) { gfxInitDefault(); g_gfx_up = true; }   /* init failed before gfx came up */
    gpu_down();
    consoleInit(GFX_TOP, NULL);
    printf("MUA 3DS: startup failed\n\n%s\n\nPress START to exit.\n", msg);
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    gfxExit();
    exit(1);
}

/* A render target is RGBA8 colour + a depth buffer in VRAM. If the 24-bit depth buffer
 * does not fit, retry with 16-bit depth (less precision, logged) instead of giving up.
 * Returns NULL only when even that fails. */
static C3D_RenderTarget* create_target(const char* name, int w, int h)
{
    int which = w == 240 && h == 320;
    size_t px = (size_t)w * (size_t)h;
    C3D_RenderTarget* t = NULL;
    if (plat_mem_acquire(PLAT_MEM_TARGET, px * 8)) {
        g_target_booked[which] = px * 8;
        t = C3D_RenderTargetCreate(w, h, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
        if (t) return t;
        plat_mem_release(PLAT_MEM_TARGET, px * 8); g_target_booked[which] = 0;
    }
    plat_log("plat_init: %s target %dx%d with 24-bit depth failed (vram free %u), trying 16-bit depth",
             name, w, h, (unsigned)vramSpaceFree());
    if (plat_mem_acquire(PLAT_MEM_TARGET, px * 6)) {
        g_target_booked[which] = px * 6;
        t = C3D_RenderTargetCreate(w, h, GPU_RB_RGBA8, GPU_RB_DEPTH16);
        if (!t) { plat_mem_release(PLAT_MEM_TARGET, px * 6); g_target_booked[which] = 0; }
    }
    if (!t) plat_log("plat_init: %s target %dx%d with 16-bit depth failed too (vram free %u)",
                     name, w, h, (unsigned)vramSpaceFree());
    return t;
}

/* Returns false (with a log line saying which step) instead of crashing; everything that
 * was brought up is torn down again, except gfx, which plat_fatal needs for its message. */
bool plat_init(void)
{
    plat_log("plat_init: start");
    gfxInitDefault();
    g_gfx_up = true;
    plat_log("plat_init: memory at start: linear free %u, vram free %u",
             (unsigned)linearSpaceFree(), (unsigned)vramSpaceFree());

    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        plat_log("plat_init: C3D_Init failed (command buffer %u bytes, linear free %u)",
                 (unsigned)C3D_DEFAULT_CMDBUF_SIZE, (unsigned)linearSpaceFree());
        return false;
    }
    g_c3d_up = true;

    g_top = create_target("top", 240, 400);
    if (!g_top) { gpu_down(); return false; }
    g_bottom = create_target("bottom", 240, 320);
    if (!g_bottom) { gpu_down(); return false; }

    /* The render targets are RGBA8, but gfxInitDefault leaves the displayed framebuffers
     * as 3-byte BGR8. The transfer must convert RGBA8 -> RGB8, otherwise 4-byte pixels
     * land in a 3-byte framebuffer and the screens show red/green/blue stripes. */
    const u32 display_flags =
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);
    C3D_RenderTargetSetOutput(g_top,    GFX_TOP,    GFX_LEFT,  display_flags);
    C3D_RenderTargetSetOutput(g_bottom, GFX_BOTTOM, GFX_LEFT,  display_flags);
    plat_log("plat_init: gfx and citro3d up (vram free %u)", (unsigned)vramSpaceFree());

    /* Shader before anything optional: without it nothing can be drawn. */
    n3ds_gfx_init();
    if (!n3ds_shader_init()) { gpu_down(); return false; }

    {   /* romfs holds the converted assets; the probe does not need it, the real game will. */
        Result r = romfsInit();
        g_romfs_up = R_SUCCEEDED(r);
        plat_log("plat_init: romfsInit -> %08lX (%s)", (unsigned long)r, g_romfs_up ? "ok" : "no romfs, asset loads will fail");
    }
    /* [F] fails without dspfirm.cdc on the SD card; the game then runs silent. */
    {
        Result r = ndspInit();
        g_ndsp_up = R_SUCCEEDED(r);
        plat_log("plat_init: ndspInit -> %08lX (%s)", (unsigned long)r, g_ndsp_up ? "audio on" : "audio off");
        n3ds_audio_set_available(g_ndsp_up);
        if (g_ndsp_up) ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    }
    APT_CheckNew3DS(&g_is_new3ds);
    if (g_is_new3ds) osSetSpeedupEnable(true);   /* 804 MHz */
    plat_log("plat_init: done (linear free %u, vram free %u)", (unsigned)linearSpaceFree(), (unsigned)vramSpaceFree());
    plat_mem_log_report("after init");
    /* TODO: vertex attribute layout, TEV/combiner defaults. */
    return true;
}

void plat_shutdown(void)
{
    plat_mem_log_report("at shutdown, before teardown");
    plat_netpad_stop();
    plat_netio_shutdown();
    if (g_ndsp_up) { ndspExit(); g_ndsp_up = false; }
    if (g_romfs_up) { romfsExit(); g_romfs_up = false; }
    gpu_down();
    if (g_gfx_up) { gfxExit(); g_gfx_up = false; }
}

bool plat_frame_begin(void)
{
    if (!aptMainLoop()) return false;
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    return true;
}

void plat_frame_end(void) { C3D_FrameEnd(0); }

uint64_t plat_time_ms(void) { return osGetTime(); }
void plat_sleep_ms(uint32_t ms) { svcSleepThread((s64)ms * 1000000LL); }
bool plat_quit_requested(void) { return !aptMainLoop(); }

/* ---- Filesystem: converted assets live in romfs:/ ---- */
struct PlatFile { FILE* fp; };

PlatFile* plat_file_open(const char* path)
{
    char full[256];
    snprintf(full, sizeof full, "romfs:/%s", path);
    FILE* fp = fopen(full, "rb");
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
    if (!plat_savefile_path(path, sizeof path, "sdmc:/mua_save_", slot)) return false;     /* invalid slot name */
    return plat_savefile_write(path, data, n);                       /* versioned, checksummed, crash-safe: platform/savefile.h */
}
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n)
{
    char path[256];
    if (out_n) *out_n = 0;
    if (!plat_savefile_path(path, sizeof path, "sdmc:/mua_save_", slot)) return false;
    return plat_savefile_read_ex(path, dst, cap, out_n, plat_save_slot_allows_raw(slot) ? PLAT_SAVE_ALLOW_RAW : 0u);   /* false when missing, corrupt, or larger than cap */
}

/* ---- Input ---- */
/* libctru key bits -> PlatButton bits. (The raw libctru bits are NOT the PlatButton values.) */
static uint32_t map_keys(u32 k)
{
    static const struct { u32 key; uint32_t btn; } map[] = {
        { KEY_A, BTN_A }, { KEY_B, BTN_B }, { KEY_X, BTN_X }, { KEY_Y, BTN_Y },
        { KEY_L, BTN_L }, { KEY_R, BTN_R }, { KEY_START, BTN_START }, { KEY_SELECT, BTN_SELECT },
        { KEY_DUP, BTN_DUP }, { KEY_DDOWN, BTN_DDOWN }, { KEY_DLEFT, BTN_DLEFT }, { KEY_DRIGHT, BTN_DRIGHT },
    };
    uint32_t out = 0;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (k & map[i].key) out |= map[i].btn;
    return out;
}

void plat_input_poll(PlatInput* out)
{
    memset(out, 0, sizeof *out);
    hidScanInput();
    u32 d = hidKeysDown(), h = hidKeysHeld();

    /* TODO: finalize mapping once the Wii control scheme is decided (docs/PLAN.md). */
    out->down = map_keys(d);
    out->held = map_keys(h);

    circlePosition cp; hidCircleRead(&cp);
    out->lstick_x = cp.dx / 156.0f;
    out->lstick_y = cp.dy / 156.0f;

    if (g_is_new3ds) {
        circlePosition cs; hidCstickRead(&cs);
        out->rstick_x = cs.dx / 146.0f;
        out->rstick_y = cs.dy / 146.0f;
    }

    if (h & KEY_TOUCH) {
        touchPosition tp; hidTouchRead(&tp);
        out->touch_down = true; out->touch_x = tp.px; out->touch_y = tp.py;
    }
}

/* ---- Graphics: see gfx_n3ds.c ---- */

/* ---- Audio: see audio_n3ds.c ---- */
