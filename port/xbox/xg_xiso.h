/* xg_xiso.h: XDVDFS disc reading and Halo CE maps/ extraction (xg_xiso.c). */
#ifndef XG_XISO_H
#define XG_XISO_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define XG_XISO_SECTOR 2048ull

struct xg_xiso_entry {
	char name[256];
	uint32_t sector;
	uint32_t size;
	int directory;
};

struct xg_xiso_volume {
	uint64_t image_size;
	uint64_t base;
	uint32_t root_sector;
	uint32_t root_size;
};

typedef void (*xg_extract_progress)(double fraction, void *context);

/* Reusable XDVDFS reader primitives (also used by Halo 2's importer). */
int xg_xiso_read_at(FILE *file, uint64_t offset, void *buffer, size_t size);
int xg_xiso_in_image(uint64_t length, uint64_t offset, uint64_t size);
/* Returns 0 on success, -1 if not an Xbox disc image, -2 if volume header is truncated. */
int xg_xiso_open_volume(FILE *file, uint64_t image_size, struct xg_xiso_volume *vol);
/* Returns entry count >= 0, -1 if malformed, -2 if directory or an entry exceeds image_size. */
int xg_xiso_list_directory(FILE *file, const struct xg_xiso_volume *vol,
	uint32_t sector, uint32_t size, struct xg_xiso_entry *entries, int capacity);
const struct xg_xiso_entry *xg_xiso_find(const struct xg_xiso_entry *entries, int count, const char *name);

/* Validates a bounded map inventory before copying into a unique staging
 * directory. Exclusive publication never replaces existing maps or saves.
 * Incomplete stages are retained, never reused. build receives the common map
 * build only on success. 0 on success, else -1 with a player-facing error. */
int xg_extract_maps(const char *image_path, const char *destination, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size);

#endif
