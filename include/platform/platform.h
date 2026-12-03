#ifndef PLATFORM_H
#define PLATFORM_H

/* Platform interface. src/game/ includes only this header (and its siblings).
 * Each backend (host, n3ds) implements every function declared here. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---- System ---- */
bool     plat_init(void);
void     plat_shutdown(void);

/* Diagnostics. plat_log: printf-style, goes to the emulator/debug log on 3DS
 * (svcOutputDebugString) and stderr on the host. plat_fatal: shows the message
 * (on the 3DS: on screen, until START is pressed), then exits the program. */
void     plat_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void     plat_fatal(const char* msg) __attribute__((noreturn));
bool     plat_frame_begin(void);   /* false => quit requested */
void     plat_frame_end(void);
uint64_t plat_time_ms(void);
void     plat_sleep_ms(uint32_t ms);      /* block the calling thread (used while waiting on the network) */
bool     plat_quit_requested(void);       /* true once the system wants the program to exit; safe to poll anywhere */

/* ---- Filesystem (read-only game data + writable save area) ---- */
typedef struct PlatFile PlatFile;
PlatFile* plat_file_open(const char* path);        /* from converted assets */
size_t    plat_file_read(PlatFile* f, void* dst, size_t n);
bool      plat_file_seek(PlatFile* f, size_t off);
size_t    plat_file_size(PlatFile* f);              /* PLAT_FILE_SIZE_ERROR (platform/fileutil.h) if unknown */
void      plat_file_close(PlatFile* f);
bool      plat_save_write(const char* slot, const void* data, size_t n);
/* false if the slot is missing or its file is larger than cap (never a silent truncation);
 * on success *out_n is the size read. See platform/fileutil.h. */
bool      plat_save_read(const char* slot, void* dst, size_t cap, size_t* out_n);

/* ---- Input ----
 * Logical buttons. Wiimote/Nunchuk actions are mapped onto these;
 * see docs/PLAN.md for the control scheme decisions. */
typedef enum {
    BTN_A = 1u << 0, BTN_B = 1u << 1, BTN_X = 1u << 2, BTN_Y = 1u << 3,
    BTN_L = 1u << 4, BTN_R = 1u << 5, BTN_START = 1u << 6, BTN_SELECT = 1u << 7,
    BTN_DUP = 1u << 8, BTN_DDOWN = 1u << 9, BTN_DLEFT = 1u << 10, BTN_DRIGHT = 1u << 11
} PlatButton;

typedef struct {
    uint32_t down;      /* buttons newly pressed this frame */
    uint32_t held;
    float    lstick_x, lstick_y;   /* -1..1 (circle pad) */
    float    rstick_x, rstick_y;   /* -1..1 (C-stick, New 3DS only; else 0) */
    bool     touch_down;
    int      touch_x, touch_y;     /* bottom screen, 320x240 */
} PlatInput;

void plat_input_poll(PlatInput* out);

/* ---- Graphics ----
 * See platform/gfx.h. Each GX feature the game uses maps to an entry there,
 * backed by a 3DS implementation (citro3d / PICA200 combiners). */
#include "platform/gfx.h"

/* ---- Frame sync / lockstep barrier ----
 * See platform/vi.h: VIWaitForRetrace(). */
#include "platform/vi.h"

/* ---- Audio ----
 * See platform/audio.h: sounds, voices, buses, streaming. */
#include "platform/audio.h"

#endif /* PLATFORM_H */
