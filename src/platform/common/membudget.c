#include "platform/membudget.h"
#include <stdio.h>
#include <string.h>

static PlatMemStats g;

PlatMemPool plat_mem_pool_of(PlatMemCat c) { return c == PLAT_MEM_TARGET ? PLAT_POOL_VRAM : PLAT_POOL_LINEAR; }
const char* plat_mem_cat_name(PlatMemCat c)
{
    static const char* n[PLAT_MEM_COUNT] = { "textures", "meshes", "audio", "render targets" };
    return (unsigned)c < PLAT_MEM_COUNT ? n[c] : "?";
}
const char* plat_mem_pool_name(PlatMemPool p) { return p == PLAT_POOL_VRAM ? "vram" : p == PLAT_POOL_LINEAR ? "linear" : "?"; }

bool plat_mem_acquire(PlatMemCat c, size_t bytes)
{
    if ((unsigned)c >= PLAT_MEM_COUNT) return false;
    PlatMemPoolStats* p = &g.pool[plat_mem_pool_of(c)];
    if (bytes > (size_t)-1 - p->cur || (p->budget && p->cur + bytes > p->budget)) {
        g.cat[c].refused++; p->refused++;
        return false;
    }
    PlatMemCatStats* s = &g.cat[c];
    s->cur += bytes; s->allocs++;
    if (s->cur > s->peak) s->peak = s->cur;
    p->cur += bytes;
    if (p->cur > p->peak) p->peak = p->cur;
    return true;
}

void plat_mem_release(PlatMemCat c, size_t bytes)
{
    if ((unsigned)c >= PLAT_MEM_COUNT) return;
    PlatMemCatStats* s = &g.cat[c];
    PlatMemPoolStats* p = &g.pool[plat_mem_pool_of(c)];
    if (bytes > s->cur) { g.bad_releases++; return; }
    s->cur -= bytes; s->frees++;
    p->cur -= bytes;
}

void plat_mem_set_budget(PlatMemPool p, size_t bytes) { if ((unsigned)p < PLAT_POOL_COUNT) g.pool[p].budget = bytes; }
void plat_mem_get_stats(PlatMemStats* out) { *out = g; }

void plat_mem_reset_peaks(void)
{
    for (int i = 0; i < PLAT_MEM_COUNT; i++) g.cat[i].peak = g.cat[i].cur;
    for (int i = 0; i < PLAT_POOL_COUNT; i++) g.pool[i].peak = g.pool[i].cur;
}

void plat_mem_reset(void) { memset(&g, 0, sizeof g); }

bool plat_mem_balanced(void)
{
    for (int i = 0; i < PLAT_MEM_COUNT; i++) if (g.cat[i].cur != 0) return false;
    return g.bad_releases == 0;
}

static void human(char* out, size_t cap, size_t b)
{
    if (b >= 1024u * 1024u) snprintf(out, cap, "%.2f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024u)    snprintf(out, cap, "%.1f KB", (double)b / 1024.0);
    else                    snprintf(out, cap, "%u B", (unsigned)b);
}

size_t plat_mem_format_report(char* out, size_t cap)
{
    if (!out || cap == 0) return 0;
    out[0] = 0;
    size_t used = 0;
    for (int pi = 0; pi < PLAT_POOL_COUNT; pi++) {
        const PlatMemPoolStats* p = &g.pool[pi];
        char now[32], peak[32], bud[32];
        human(now, sizeof now, p->cur); human(peak, sizeof peak, p->peak);
        if (p->budget) human(bud, sizeof bud, p->budget); else snprintf(bud, sizeof bud, "no budget");
        int w = snprintf(out + used, cap - used, "%s: now %s, peak %s, %s, refused %u\n", plat_mem_pool_name((PlatMemPool)pi), now, peak, bud, p->refused);
        if (w < 0 || (size_t)w >= cap - used) return cap - 1;
        used += (size_t)w;
        for (int ci = 0; ci < PLAT_MEM_COUNT; ci++) {
            if (plat_mem_pool_of((PlatMemCat)ci) != (PlatMemPool)pi) continue;
            const PlatMemCatStats* s = &g.cat[ci];
            human(now, sizeof now, s->cur); human(peak, sizeof peak, s->peak);
            w = snprintf(out + used, cap - used, "  %-15s now %s, peak %s, %u allocs / %u frees, refused %u\n",
                         plat_mem_cat_name((PlatMemCat)ci), now, peak, s->allocs, s->frees, s->refused);
            if (w < 0 || (size_t)w >= cap - used) return cap - 1;
            used += (size_t)w;
        }
    }
    if (g.bad_releases) {
        int w = snprintf(out + used, cap - used, "BUG: %u release(s) of more memory than was booked\n", g.bad_releases);
        if (w > 0 && (size_t)w < cap - used) used += (size_t)w;
    }
    return used;
}

size_t plat_tex_bytes(PlatTexFormat fmt, int w, int h)
{
    if (w <= 0 || h <= 0) return 0;
    size_t px = (size_t)w * (size_t)h;
    switch (fmt) {
        case PLAT_TEX_RGBA8: return px * 4;
        case PLAT_TEX_RGB8:  return px * 3;
        case PLAT_TEX_RGBA4: case PLAT_TEX_RGB565: case PLAT_TEX_LA8: return px * 2;
        case PLAT_TEX_L8: case PLAT_TEX_A8: case PLAT_TEX_LA4: return px;
        case PLAT_TEX_L4: case PLAT_TEX_A4: return (px + 1) / 2;
        case PLAT_TEX_ETC1:   return (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * 8;
        case PLAT_TEX_ETC1A4: return (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * 16;
    }
    return 0;
}
