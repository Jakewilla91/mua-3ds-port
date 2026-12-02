/* Nintendo 3DS backend (devkitARM + libctru + citro3d). Skeleton only.
 * Each TODO is a work item; see docs/PLAN.md milestones 3-5. */

#include "platform/platform.h"
#include "platform/netio.h"
#include "platform/netpad.h"
#include "shader_n3ds.h"
#include "gfx_n3ds.h"
#include "audio_n3ds.h"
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
void plat_fatal(const char* msg)
{
    plat_log("FATAL: %s", msg);
    C3D_Fini();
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

bool plat_init(void)
{
    plat_log("plat_init: start");
    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    g_top    = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    g_bottom = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    /* The render targets are RGBA8, but gfxInitDefault leaves the displayed framebuffers
     * as 3-byte BGR8. The transfer must convert RGBA8 -> RGB8, otherwise 4-byte pixels
     * land in a 3-byte framebuffer and the screens show red/green/blue stripes. */
    const u32 display_flags =
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);
    C3D_RenderTargetSetOutput(g_top,    GFX_TOP,    GFX_LEFT,  display_flags);
    C3D_RenderTargetSetOutput(g_bottom, GFX_BOTTOM, GFX_LEFT,  display_flags);
    plat_log("plat_init: gfx and citro3d up");
    plat_log("plat_init: romfsInit -> %08lX", (unsigned long)romfsInit());
    /* [F] fails without dspfirm.cdc on the SD card; the game then runs silent. */
    {
        Result r = ndspInit();
        plat_log("plat_init: ndspInit -> %08lX (%s)", (unsigned long)r, R_SUCCEEDED(r) ? "audio on" : "audio off");
        n3ds_audio_set_available(R_SUCCEEDED(r));
        if (R_SUCCEEDED(r)) ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    }
    APT_CheckNew3DS(&g_is_new3ds);
    if (g_is_new3ds) osSetSpeedupEnable(true);   /* 804 MHz */
    n3ds_gfx_init();
    if (!n3ds_shader_init()) plat_fatal("vertex shader failed to load (see log)");
    plat_log("plat_init: done");
    /* TODO: vertex attribute layout, TEV/combiner defaults. */
    return true;
}

void plat_shutdown(void)
{
    plat_netpad_stop();
    plat_netio_shutdown();
    n3ds_shader_exit();
    ndspExit();
    romfsExit();
    C3D_Fini();
    gfxExit();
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
size_t plat_file_size(PlatFile* f)
{
    long cur = ftell(f->fp);
    fseek(f->fp, 0, SEEK_END);
    long end = ftell(f->fp);
    fseek(f->fp, cur, SEEK_SET);
    return (size_t)end;
}
void plat_file_close(PlatFile* f) { if (f) { fclose(f->fp); free(f); } }

bool plat_save_write(const char* slot, const void* data, size_t n)
{
    /* TODO: use the sdmc:/ path or real save-data archive for CIA builds. */
    char path[256];
    snprintf(path, sizeof path, "sdmc:/mua_save_%s.bin", slot);
    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    size_t w = fwrite(data, 1, n, fp);
    fclose(fp);
    return w == n;
}
bool plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n)
{
    char path[256];
    snprintf(path, sizeof path, "sdmc:/mua_save_%s.bin", slot);
    FILE* fp = fopen(path, "rb");
    if (!fp) return false;
    size_t r = fread(dst, 1, cap, fp);
    fclose(fp);
    if (out_n) *out_n = r;
    return true;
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
