#include "level.h"
#include "platform/membudget.h"
#include "platform/platform.h"
#include <string.h>

static struct {
    bool        active;
    int         id;
    PlatArena   arena;
    PlatMemStats base;
    PlatTexture tex[LEVEL_MAX_TRACKED];
    PlatMesh    mesh[LEVEL_MAX_TRACKED];
    LevelReport rep;                     /* counters accumulated while the level runs */
} L;

bool level_begin(int id, size_t arena_bytes)
{
    if (L.active) return false;
    memset(&L, 0, sizeof L);
    if (!plat_arena_create(&L.arena, arena_bytes)) return false;
    L.active = true;
    L.id = id;
    plat_mem_get_stats(&L.base);
    plat_mem_reset_peaks();                 /* the peaks reported at the end belong to this level */
    return true;
}

bool level_active(void) { return L.active; }
int level_id(void) { return L.active ? L.id : -1; }
PlatArena* level_arena(void) { return L.active ? &L.arena : NULL; }

PlatTexture level_texture_create(const void* data, int w, int h, PlatTexFormat fmt, const PlatSampler* sampler)
{
    if (!L.active) return PLAT_TEXTURE_NONE;
    int slot = -1;
    for (int i = 0; i < LEVEL_MAX_TRACKED && slot < 0; i++) if (L.tex[i] == PLAT_TEXTURE_NONE) slot = i;
    if (slot < 0) { L.rep.refused++; return PLAT_TEXTURE_NONE; }
    PlatTexture t = plat_gfx_texture_create(data, w, h, fmt, sampler);
    if (t == PLAT_TEXTURE_NONE) { L.rep.refused++; return t; }
    L.tex[slot] = t;
    L.rep.textures_created++;
    return t;
}

PlatMesh level_mesh_create(const void* vertices, int vertex_count, const PlatVertexLayout* layout,
                           const uint16_t* indices, int index_count, PlatPrimitive prim)
{
    if (!L.active) return PLAT_MESH_NONE;
    int slot = -1;
    for (int i = 0; i < LEVEL_MAX_TRACKED && slot < 0; i++) if (L.mesh[i] == PLAT_MESH_NONE) slot = i;
    if (slot < 0) { L.rep.refused++; return PLAT_MESH_NONE; }
    PlatMesh m = plat_gfx_mesh_create(vertices, vertex_count, layout, indices, index_count, prim);
    if (m == PLAT_MESH_NONE) { L.rep.refused++; return m; }
    L.mesh[slot] = m;
    L.rep.meshes_created++;
    return m;
}

bool level_texture_destroy(PlatTexture t)
{
    if (!L.active || t == PLAT_TEXTURE_NONE) return false;
    for (int i = 0; i < LEVEL_MAX_TRACKED; i++)
        if (L.tex[i] == t) { plat_gfx_texture_destroy(t); L.tex[i] = PLAT_TEXTURE_NONE; return true; }
    L.rep.bad_destroys++;
    return false;
}

bool level_mesh_destroy(PlatMesh m)
{
    if (!L.active || m == PLAT_MESH_NONE) return false;
    for (int i = 0; i < LEVEL_MAX_TRACKED; i++)
        if (L.mesh[i] == m) { plat_gfx_mesh_destroy(m); L.mesh[i] = PLAT_MESH_NONE; return true; }
    L.rep.bad_destroys++;
    return false;
}

LevelReport level_end(void)
{
    LevelReport r;
    memset(&r, 0, sizeof r);
    r.clean = true;
    if (!L.active) return r;

    r = L.rep;
    r.ran = true;
    r.id = L.id;
    r.arena_cap = L.arena.cap; r.arena_peak = L.arena.peak;
    r.arena_allocs = L.arena.allocs; r.arena_failed = L.arena.failed; r.arena_failed_bytes = L.arena.failed_bytes;
    for (int i = 0; i < LEVEL_MAX_TRACKED; i++) {
        if (L.tex[i] != PLAT_TEXTURE_NONE)  { plat_gfx_texture_destroy(L.tex[i]); r.textures_freed_at_end++; }
        if (L.mesh[i] != PLAT_MESH_NONE)    { plat_gfx_mesh_destroy(L.mesh[i]);  r.meshes_freed_at_end++; }
    }
    PlatMemStats peak;
    plat_mem_get_stats(&peak);                                       /* peaks first: they include what was just destroyed */
    r.gpu_peak_linear = peak.pool[PLAT_POOL_LINEAR].peak; r.gpu_peak_vram = peak.pool[PLAT_POOL_VRAM].peak;

    char line[200];
    plat_arena_format_report(&L.arena, "level arena", line, sizeof line);
    plat_arena_destroy(&L.arena);

    PlatMemStats now;
    plat_mem_get_stats(&now);
    for (int c = 0; c < PLAT_MEM_COUNT; c++)
        if (now.cat[c].cur > L.base.cat[c].cur) r.leaked_bytes += now.cat[c].cur - L.base.cat[c].cur;
    r.clean = r.leaked_bytes == 0 && r.bad_destroys == 0;
    plat_log("level %d ended: %s; gpu peak linear %u B, vram %u B; %u texture(s), %u mesh(es) freed at the end; %s",
             r.id, line, (unsigned)r.gpu_peak_linear, (unsigned)r.gpu_peak_vram, r.textures_freed_at_end, r.meshes_freed_at_end,
             r.clean ? "clean" : "LEAK");
    memset(&L, 0, sizeof L);
    return r;
}
