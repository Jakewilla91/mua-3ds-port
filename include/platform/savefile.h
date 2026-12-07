#ifndef PLATFORM_SAVEFILE_H
#define PLATFORM_SAVEFILE_H
/* Save files shared by the host and 3DS backends (src/platform/common/savefile.c).
 *
 * File format (version 1): 16-byte header, then the payload.
 *     "MUAS"  u16 version (1)  u16 reserved (0)  u32 payload length  u32 CRC-32 of the payload   (little endian)
 * What is a container and what is a raw file. Every byte of a container is checked (magic, version, reserved, length against
 * the real file size, CRC over the payload), and a file only counts as RAW if it shows no sign of being a container:
 *   - its first four bytes are NOT within 4 bits of "MUAS" (a damaged magic is still close to it; a prefix of it, in a file
 *     shorter than four bytes, is a truncated container), and
 *   - its length field does NOT match its size (a damaged-magic container still has an intact length field, and the odds
 *     that a raw file matches are 2^-32).
 * A file that looks like a container but fails any check is CORRUPT, never raw: a damaged save is not handed to the game
 * as if it were data, and the .bak is tried instead.
 *
 * Raw files are accepted only where the caller says so (plat_save_slot_allows_raw: the hand-written "netpad" text config,
 * today). Everywhere else a raw file is not a save: reads refuse it. A raw file that really is an old save is brought in by
 * the explicit plat_savefile_import_raw, which needs the size the old format had and keeps the original as <path>.legacy.
 * Not detected: a container that was both truncated AND had its magic destroyed looks raw; slots that do not allow raw
 * files are safe from that, a raw-allowed slot must validate what it parses (netpad does).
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
/* OK: a valid container, payload and length set. LEGACY: shows no sign of being a container (see above): *payload is the
 * whole file; the caller decides whether a raw file is acceptable. CORRUPT: looks like a container but is damaged. */
PlatSaveDecode plat_save_decode(const void* file, size_t file_n, const void** payload, size_t* n);

/* Whole-file operations on `path` (from plat_savefile_path). Write: true only when the new save is in place and
 * verified. Read: the payload, from the main file or else the backup; false if neither is valid, or the payload is
 * larger than cap (then *out_n = its size and dst is unspecified). plat_savefile_read is STRICT: only a valid container is
 * a save. plat_savefile_read_ex with PLAT_SAVE_ALLOW_RAW also accepts a raw file (never a damaged container). */
#define PLAT_SAVE_ALLOW_RAW 1u
bool plat_savefile_write(const char* path, const void* data, size_t n);
bool plat_savefile_read(const char* path, void* dst, size_t cap, size_t* out_n);
bool plat_savefile_read_ex(const char* path, void* dst, size_t cap, size_t* out_n, unsigned flags);

/* Which slots may hold a raw file: the text config slot "netpad" only. Used by plat_save_read in the platform backends. */
bool plat_save_slot_allows_raw(const char* slot);

/* Explicit migration of an old raw save into the container format.
 *   DONE     the raw file (exactly expected_size bytes) was copied to <path>.legacy, verified, and replaced by a container
 *   NOTHING  there is no file, or it already is a valid container
 *   REFUSED  it looks like a damaged container, or its size is not expected_size (or expected_size is 0): nothing was touched
 *   FAILED   a write failed: the original at `path` is untouched */
typedef enum { PLAT_IMPORT_DONE, PLAT_IMPORT_NOTHING, PLAT_IMPORT_REFUSED, PLAT_IMPORT_FAILED } PlatSaveImport;
PlatSaveImport plat_savefile_import_raw(const char* path, size_t expected_size);

/* Test hook: make rename() refuse to replace an existing file, like the 3DS SD card. */
void plat_savefile_test_rename_noreplace(bool on);

#endif
