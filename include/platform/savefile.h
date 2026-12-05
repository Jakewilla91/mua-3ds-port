#ifndef PLATFORM_SAVEFILE_H
#define PLATFORM_SAVEFILE_H
/* Save files shared by the host and 3DS backends (src/platform/common/savefile.c).
 *
 * File format (version 1): 16-byte header, then the payload.
 *     "MUAS"  u16 version (1)  u16 reserved (0)  u32 payload length  u32 CRC-32 of the payload   (little endian)
 * A file that does not start with "MUAS" is a LEGACY raw save (the format before this one) and is returned as it
 * is; the next write upgrades it. A file that starts with "MUAS" but has the wrong version, length or CRC is
 * corrupt and is never returned.
 *
 * Writing is crash-safe: the new file is written next to the old one (<path>.tmp), flushed, checked by reading it
 * back, and only then swapped in. The previous good file is kept as <path>.bak until the swap is done, so a power
 * loss at any point leaves at least one complete save, and a read falls back to the .bak when the main file is
 * missing or corrupt. (The 3DS SD card's rename does not replace an existing file, hence the .bak step.) */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PLAT_SAVE_HEADER_BYTES 16
#define PLAT_SAVE_MAX_PAYLOAD  (16u * 1024u * 1024u)
#define PLAT_SAVE_SLOT_MAX     32

/* A slot name is 1..32 characters of A-Z a-z 0-9 _ -. No dots, slashes or anything else that could leave the
 * save directory or collide with the .tmp/.bak names. */
bool plat_save_slot_valid(const char* slot);

/* "<prefix><slot>.bin" into out. False (out = "") for an invalid slot or if it does not fit. */
bool plat_savefile_path(char* out, size_t cap, const char* prefix, const char* slot);

uint32_t plat_crc32(const void* data, size_t n);

/* Encode/decode the container in memory (exposed for tests). Encode needs PLAT_SAVE_HEADER_BYTES + n bytes. */
bool plat_save_encode(const void* payload, size_t n, void* out, size_t cap, size_t* out_n);
typedef enum { PLAT_SAVE_OK, PLAT_SAVE_LEGACY, PLAT_SAVE_CORRUPT } PlatSaveDecode;
/* OK/LEGACY: *payload points into `file` and *n is its length (for LEGACY the whole file). */
PlatSaveDecode plat_save_decode(const void* file, size_t file_n, const void** payload, size_t* n);

/* Whole-file operations on `path` (from plat_savefile_path). Write: true only when the new save is in place and
 * verified. Read: the payload, from the main file or else the backup; false if neither is valid, or the payload is
 * larger than cap (then *out_n = its size and dst is unspecified). */
bool plat_savefile_write(const char* path, const void* data, size_t n);
bool plat_savefile_read(const char* path, void* dst, size_t cap, size_t* out_n);

/* Test hook: make rename() refuse to replace an existing file, like the 3DS SD card. */
void plat_savefile_test_rename_noreplace(bool on);

#endif
