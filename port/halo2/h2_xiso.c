/*
 * h2_xiso.c: validates a Halo 2 original Xbox (2004) retail disc image and
 * copies default.xbe, maps/ (with maps/fonts/) and bink/ into Documents/Halo 2,
 * staged and published exclusively via renameatx_np(..., RENAME_EXCL).
 *
 * Reuses the XDVDFS volume/directory reader from port/xbox/xg_xiso.c.
 */
#include "h2_xiso.h"

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define H2_MAX_ENTRIES 256
#define H2_MAX_FILE_SIZE (600u << 20)
#define H2_MAX_TOTAL_SIZE (6ull << 30)
#define H2_MAP_HEADER 0x800u
#define H2_MAP_VERSION 8u
#define H2_CE_MAP_VERSION 5u
#define H2_MAP_BUILD_OFFSET 0x120u
#define H2_MAP_TYPE_OFFSET 0x140u
#define H2_MAP_NAME_OFFSET 0x198u
#define H2_MAP_CHECKSUM_OFFSET 0x2d0u
#define H2_MAP_FOOTER_OFFSET 0x7fcu
#define H2_MAP_TAIL_CHECK 0x1000u
#define H2_COPY_BLOCK (1u << 20) /* 1 MiB, multiple of 16 bytes for map checksum */

struct h2_copy_item {
	char relpath[512];
	uint32_t sector;
	uint32_t size;
	int is_map;
	uint32_t expected_checksum;
};

struct h2_plan {
	struct h2_copy_item *items;
	size_t count;
	size_t capacity;
	uint64_t total_bytes;
};

static uint32_t read_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int normalize_name(const char *src, char *dst, size_t dst_size)
{
	size_t len = strlen(src);
	if (!len || len + 1 > dst_size)
		return 0;
	for (size_t i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)src[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
			c == '.' || c == '_' || c == '-' || c == ' '))
			return 0;
		dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : (char)c;
	}
	dst[len] = '\0';
	if (!strcmp(dst, ".") || !strcmp(dst, ".."))
		return 0;
	return 1;
}

static int has_map_suffix(const char *name)
{
	size_t len = strlen(name);
	return len > 4 && strcasecmp(name + len - 4, ".map") == 0;
}

static int plan_add(struct h2_plan *plan, const char *relpath, uint32_t sector, uint32_t size,
	int is_map, uint32_t expected_checksum)
{
	if (size > H2_MAX_FILE_SIZE)
		return -1;
	if (plan->total_bytes + size > H2_MAX_TOTAL_SIZE)
		return -1;
	if (plan->count == plan->capacity)
	{
		size_t next = plan->capacity ? plan->capacity * 2 : 64;
		struct h2_copy_item *grown = realloc(plan->items, next * sizeof(*grown));
		if (!grown)
			return -1;
		plan->items = grown;
		plan->capacity = next;
	}
	struct h2_copy_item *item = &plan->items[plan->count];
	int n = snprintf(item->relpath, sizeof(item->relpath), "%s", relpath);
	if (n < 0 || (size_t)n >= sizeof(item->relpath))
		return -1;
	plan->count++;
	item->sector = sector;
	item->size = size;
	item->is_map = is_map;
	item->expected_checksum = expected_checksum;
	plan->total_bytes += size;
	return 0;
}

/* Matches Halo 2's cache_copy_state_machine / checksum_buffer_mmx (port/link/map_file.c). */
static uint32_t h2_map_checksum(uint32_t sum, const uint8_t *bytes, size_t size)
{
	uint32_t words[2] = { 0, 0 }, block[2];
	size_t count = size / 8;
	if (count & 1)
	{
		words[0] = 0x08040201u;
		words[1] = 0x80402010u;
	}
	for (size_t i = 0; i < count; i++)
	{
		memcpy(block, bytes + i * 8, 8);
		words[0] ^= block[0];
		words[1] ^= block[1];
	}
	return sum ^ words[0] ^ words[1];
}

static int printable_build(const uint8_t *buf, char *out, size_t out_size)
{
	size_t i = 0;
	if (buf[0] < '0' || buf[0] > '9')
		return 0;
	for (; i < 32 && buf[i]; i++)
		if (buf[i] < ' ' || buf[i] > '~')
			return 0;
	if (i == 0 || i >= 32)
		return 0;
	snprintf(out, out_size, "%.*s", (int)i, (const char *)buf);
	return 1;
}

/* Returns 0 if valid retail Halo 2 map, else -1 with specific error message. */
static int validate_h2_map(FILE *file, const struct xg_xiso_volume *vol,
	const struct xg_xiso_entry *entry, uint32_t *checksum_out, char *error, size_t error_size)
{
	static const uint32_t max_by_type[5] = {
		0x11800000u, 0x05000000u, 0x05000000u, 0x0b400000u, 0x20800000u
	};
	uint8_t header[H2_MAP_HEADER];
	uint64_t offset = vol->base + entry->sector * XG_XISO_SECTOR;
	if (entry->size < H2_MAP_HEADER || !xg_xiso_read_at(file, offset, header, sizeof(header)))
	{
		snprintf(error, error_size, "This disc image is truncated: maps/%s is incomplete.", entry->name);
		return -1;
	}
	if (memcmp(header, "daeh", 4) != 0 || memcmp(header + H2_MAP_FOOTER_OFFSET, "toof", 4) != 0)
	{
		snprintf(error, error_size, "maps/%s is damaged or is not a valid Halo 2 map.", entry->name);
		return -1;
	}
	uint32_t version = read_le32(header + 4);
	if (version == H2_CE_MAP_VERSION)
	{
		snprintf(error, error_size, "This is a Halo: Combat Evolved disc, not Halo 2. Use the Halo: Combat Evolved edition instead.");
		return -1;
	}
	char build_str[40] = { 0 };
	int has_build = printable_build(header + H2_MAP_BUILD_OFFSET, build_str, sizeof(build_str));
	if (version != H2_MAP_VERSION)
	{
		if (has_build)
			snprintf(error, error_size, "This disc image is a different Halo build or update (%s); only retail Halo 2 for original Xbox (%s) is supported.",
				build_str, H2_RETAIL_MAP_BUILD);
		else
			snprintf(error, error_size, "This disc image uses an unsupported map version (%u); only retail Halo 2 for original Xbox (%s) is supported.",
				version, H2_RETAIL_MAP_BUILD);
		return -1;
	}
	if (!has_build || strcmp(build_str, H2_RETAIL_MAP_BUILD) != 0)
	{
		snprintf(error, error_size,
			"This disc image is another Halo 2 build or includes title updates (%s); only the original retail Xbox release (%s) is supported.",
			has_build ? build_str : "unknown build", H2_RETAIL_MAP_BUILD);
		return -1;
	}
	uint32_t declared_length = read_le32(header + 8);
	uint16_t map_type = read_le16(header + H2_MAP_TYPE_OFFSET);
	if (declared_length > entry->size)
	{
		snprintf(error, error_size, "This disc image is truncated: maps/%s is incomplete.", entry->name);
		return -1;
	}
	if (map_type >= 5 || declared_length < H2_MAP_HEADER || declared_length > max_by_type[map_type] ||
		declared_length != entry->size || !memchr(header + H2_MAP_NAME_OFFSET, 0, 32))
	{
		snprintf(error, error_size, "maps/%s is damaged: its header does not match its file length.", entry->name);
		return -1;
	}
	/* Reject zero-filled truncated tails (matches upstream port/link/disc_copy.c). */
	uint8_t tail[H2_MAP_TAIL_CHECK];
	size_t tail_len = entry->size < sizeof(tail) ? entry->size : sizeof(tail);
	if (!xg_xiso_read_at(file, offset + entry->size - tail_len, tail, tail_len))
	{
		snprintf(error, error_size, "This disc image is truncated: maps/%s could not be read to the end.", entry->name);
		return -1;
	}
	size_t nonzero = 0;
	for (size_t i = 0; i < tail_len; i++)
		if (tail[i] != 0) { nonzero = 1; break; }
	if (!nonzero)
	{
		snprintf(error, error_size, "This disc image is truncated: maps/%s is zero-filled at the end.", entry->name);
		return -1;
	}
	*checksum_out = read_le32(header + H2_MAP_CHECKSUM_OFFSET);
	return 0;
}

static int sha256_entry(FILE *file, const struct xg_xiso_volume *vol,
	const struct xg_xiso_entry *entry, char hex_out[65])
{
	CC_SHA256_CTX ctx;
	uint8_t digest[CC_SHA256_DIGEST_LENGTH];
	uint8_t *buf = malloc(H2_COPY_BLOCK);
	if (!buf)
		return -1;
	CC_SHA256_Init(&ctx);
	uint64_t offset = vol->base + entry->sector * XG_XISO_SECTOR;
	uint64_t remaining = entry->size;
	if (fseeko(file, (off_t)offset, SEEK_SET) != 0)
	{
		free(buf);
		return -1;
	}
	while (remaining)
	{
		size_t want = remaining < H2_COPY_BLOCK ? (size_t)remaining : H2_COPY_BLOCK;
		if (fread(buf, 1, want, file) != want)
		{
			free(buf);
			return -1;
		}
		CC_SHA256_Update(&ctx, buf, (CC_LONG)want);
		remaining -= want;
	}
	CC_SHA256_Final(digest, &ctx);
	free(buf);
	for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
		snprintf(hex_out + i * 2, 3, "%02x", digest[i]);
	hex_out[64] = '\0';
	return 0;
}

static int collect_subtree(FILE *file, const struct xg_xiso_volume *vol,
	uint32_t sector, uint32_t size, const char *prefix, int depth,
	struct h2_plan *plan, char *error, size_t error_size)
{
	if (depth > 8)
	{
		snprintf(error, error_size, "The disc image directory layout is too deep.");
		return -1;
	}
	struct xg_xiso_entry *entries = calloc(H2_MAX_ENTRIES, sizeof(*entries));
	if (!entries)
	{
		snprintf(error, error_size, "Out of memory reading the disc image.");
		return -1;
	}
	int count = xg_xiso_list_directory(file, vol, sector, size, entries, H2_MAX_ENTRIES);
	if (count == -2)
	{
		free(entries);
		snprintf(error, error_size, "This disc image is truncated: files inside %s reach past the end of the image.", prefix);
		return -1;
	}
	if (count < 0)
	{
		free(entries);
		snprintf(error, error_size, "The %s directory in the disc image is invalid.", prefix);
		return -1;
	}
	for (int i = 0; i < count; i++)
	{
		char norm[256], rel[512];
		if (!normalize_name(entries[i].name, norm, sizeof(norm)))
		{
			free(entries);
			snprintf(error, error_size, "The %s directory contains an unsupported filename.", prefix);
			return -1;
		}
		int n = snprintf(rel, sizeof(rel), "%s/%s", prefix, norm);
		if (n < 0 || (size_t)n >= sizeof(rel))
		{
			free(entries);
			snprintf(error, error_size, "A file path in %s is too long.", prefix);
			return -1;
		}
		if (entries[i].directory)
		{
			if (collect_subtree(file, vol, entries[i].sector, entries[i].size, rel, depth + 1, plan, error, error_size) != 0)
			{
				free(entries);
				return -1;
			}
		}
		else
		{
			if (plan_add(plan, rel, entries[i].sector, entries[i].size, 0, 0) != 0)
			{
				free(entries);
				snprintf(error, error_size, "The disc image files exceed the expected Halo 2 size limit.");
				return -1;
			}
		}
	}
	free(entries);
	return 0;
}

static int ensure_parent_dirs(int root_fd, const char *relpath)
{
	char copy[512];
	int n = snprintf(copy, sizeof(copy), "%s", relpath);
	if (n < 0 || (size_t)n >= sizeof(copy))
		return -1;
	int cur = dup(root_fd);
	if (cur < 0)
		return -1;
	char *p = copy;
	for (;;)
	{
		char *slash = strchr(p, '/');
		if (!slash)
			break;
		*slash = '\0';
		if (mkdirat(cur, p, 0755) != 0 && errno != EEXIST)
		{
			close(cur);
			return -1;
		}
		int next = openat(cur, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
		close(cur);
		if (next < 0)
			return -1;
		cur = next;
		p = slash + 1;
	}
	return cur;
}

static int write_all_fd(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0;
	while (off < len)
	{
		ssize_t w = write(fd, buf + off, len - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

static void remove_tree_at(int parent_fd, const char *name, int depth)
{
	if (parent_fd < 0 || !name || !*name || depth > 16)
		return;
	int fd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd < 0)
	{
		unlinkat(parent_fd, name, 0);
		return;
	}
	DIR *dir = fdopendir(fd);
	if (!dir)
	{
		close(fd);
		return;
	}
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL)
	{
		if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
			continue;
		struct stat st;
		if (fstatat(dirfd(dir), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode))
			remove_tree_at(dirfd(dir), ent->d_name, depth + 1);
		else
			unlinkat(dirfd(dir), ent->d_name, 0);
	}
	closedir(dir);
	unlinkat(parent_fd, name, AT_REMOVEDIR);
}

int h2_extract_disc_with_xbe_sha256(const char *image_path, const char *destination,
	const char *expected_xbe_sha256, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size)
{
	FILE *file = fopen(image_path, "rb");
	struct xg_xiso_entry *root = calloc(H2_MAX_ENTRIES, sizeof(*root));
	struct xg_xiso_entry *maps = calloc(H2_MAX_ENTRIES, sizeof(*maps));
	struct xg_xiso_entry *fonts = calloc(H2_MAX_ENTRIES, sizeof(*fonts));
	struct xg_xiso_volume vol = { 0 };
	struct h2_plan plan = { 0 };
	uint8_t *chunk = NULL;
	struct stat info;
	int dest_fd = -1, stage_fd = -1, result = -1;
	char stage_path[1100];
	const char *stage_name = NULL;
	int has_bink = 0;

	if (build_size) *build = '\0';
	if (error_size) *error = '\0';
	if (!file || !root || !maps || !fonts)
	{
		snprintf(error, error_size, "The disc image could not be opened.");
		goto done;
	}
	if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0)
	{
		snprintf(error, error_size, "The disc image must be a readable file.");
		goto done;
	}
	int open_rc = xg_xiso_open_volume(file, (uint64_t)info.st_size, &vol);
	if (open_rc == -1)
	{
		uint8_t pvd[80];
		if (xg_xiso_read_at(file, 0x8000, pvd, sizeof(pvd)) && pvd[0] == 1 && !memcmp(pvd + 1, "CD001", 5))
		{
			char vol_id[33];
			memcpy(vol_id, pvd + 40, 32);
			vol_id[32] = '\0';
			if (strstr(vol_id, "HALO 2") || strstr(vol_id, "HALO2"))
			{
				snprintf(error, error_size,
					"This is Halo 2 for Windows/PC (ISO 9660), not an original Xbox Halo 2 disc image. Use your original Xbox (2004) retail Halo 2 disc.");
				goto done;
			}
		}
		snprintf(error, error_size, "This is not an Xbox disc image.");
		goto done;
	}
	if (open_rc == -2)
	{
		snprintf(error, error_size, "This disc image is truncated: the Xbox volume header is incomplete.");
		goto done;
	}
	int roots = xg_xiso_list_directory(file, &vol, vol.root_sector, vol.root_size, root, H2_MAX_ENTRIES);
	if (roots == -2)
	{
		snprintf(error, error_size, "This disc image is truncated: its root directory or files reach past the end of the image.");
		goto done;
	}
	if (roots <= 0)
	{
		snprintf(error, error_size, "This disc image has an invalid root directory.");
		goto done;
	}

	const struct xg_xiso_entry *maps_entry = xg_xiso_find(root, roots, "maps");
	const struct xg_xiso_entry *xbe_entry = xg_xiso_find(root, roots, "default.xbe");
	const struct xg_xiso_entry *bink_entry = xg_xiso_find(root, roots, "bink");

	/* Inspect maps/ early so a Halo: Combat Evolved disc gets its own clear message. */
	if (!maps_entry || !maps_entry->directory)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (maps folder).");
		goto done;
	}
	int maps_count = xg_xiso_list_directory(file, &vol, maps_entry->sector, maps_entry->size, maps, H2_MAX_ENTRIES);
	if (maps_count == -2)
	{
		snprintf(error, error_size, "This disc image is truncated: files inside maps/ reach past the end of the image.");
		goto done;
	}
	if (maps_count <= 0)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (maps/ is empty).");
		goto done;
	}
	if (xg_xiso_find(maps, maps_count, "ui.map") && !xg_xiso_find(maps, maps_count, "mainmenu.map"))
	{
		snprintf(error, error_size, "This is a Halo: Combat Evolved disc, not Halo 2. Use the Halo: Combat Evolved edition instead.");
		goto done;
	}

	/* Check required Halo 2 files before hashing or copying. */
	if (!xbe_entry || xbe_entry->directory || xbe_entry->size < 4)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (default.xbe).");
		goto done;
	}
	char xbe_magic[4];
	if (!xg_xiso_read_at(file, vol.base + xbe_entry->sector * XG_XISO_SECTOR, xbe_magic, 4) ||
		memcmp(xbe_magic, "XBEH", 4) != 0)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing a valid Xbox executable (default.xbe).");
		goto done;
	}
	static const char *const required_maps[] = {
		"mainmenu.map", "shared.map", "single_player_shared.map"
	};
	for (size_t i = 0; i < 3; i++)
	{
		const struct xg_xiso_entry *m = xg_xiso_find(maps, maps_count, required_maps[i]);
		if (!m || m->directory)
		{
			snprintf(error, error_size, "This Halo 2 disc image is missing required files (maps/%s).", required_maps[i]);
			goto done;
		}
	}
	const struct xg_xiso_entry *fonts_entry = xg_xiso_find(maps, maps_count, "fonts");
	if (!fonts_entry || !fonts_entry->directory)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (maps/fonts/).");
		goto done;
	}
	int fonts_count = xg_xiso_list_directory(file, &vol, fonts_entry->sector, fonts_entry->size, fonts, H2_MAX_ENTRIES);
	if (fonts_count == -2)
	{
		snprintf(error, error_size, "This disc image is truncated: files inside maps/fonts/ reach past the end of the image.");
		goto done;
	}
	if (fonts_count <= 0 || !xg_xiso_find(fonts, fonts_count, "font_table.txt"))
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (maps/fonts/font_table.txt).");
		goto done;
	}

	/* Plan default.xbe, maps/ (validating every map header), maps/fonts/, and bink/. */
	if (plan_add(&plan, "default.xbe", xbe_entry->sector, xbe_entry->size, 0, 0) != 0)
	{
		snprintf(error, error_size, "default.xbe exceeds the supported file size.");
		goto done;
	}
	int map_files = 0;
	for (int i = 0; i < maps_count; i++)
	{
		char norm[256], rel[512];
		if (!normalize_name(maps[i].name, norm, sizeof(norm)))
		{
			snprintf(error, error_size, "maps/ contains an unsupported filename.");
			goto done;
		}
		int n = snprintf(rel, sizeof(rel), "maps/%s", norm);
		if (n < 0 || (size_t)n >= sizeof(rel))
		{
			snprintf(error, error_size, "A file path in maps/ is too long.");
			goto done;
		}
		if (maps[i].directory)
		{
			if (collect_subtree(file, &vol, maps[i].sector, maps[i].size, rel, 1, &plan, error, error_size) != 0)
				goto done;
		}
		else if (has_map_suffix(norm))
		{
			uint32_t expected_checksum = 0;
			if (validate_h2_map(file, &vol, &maps[i], &expected_checksum, error, error_size) != 0)
				goto done;
			map_files++;
			if (plan_add(&plan, rel, maps[i].sector, maps[i].size, 1, expected_checksum) != 0)
			{
				snprintf(error, error_size, "The disc image files exceed the expected Halo 2 size limit.");
				goto done;
			}
		}
		else
		{
			if (plan_add(&plan, rel, maps[i].sector, maps[i].size, 0, 0) != 0)
			{
				snprintf(error, error_size, "The disc image files exceed the expected Halo 2 size limit.");
				goto done;
			}
		}
	}
	if (map_files <= 3)
	{
		snprintf(error, error_size, "This Halo 2 disc image is missing required files (no level maps found beside menu and shared maps).");
		goto done;
	}
	if (bink_entry && bink_entry->directory)
	{
		has_bink = 1;
		if (collect_subtree(file, &vol, bink_entry->sector, bink_entry->size, "bink", 1, &plan, error, error_size) != 0)
			goto done;
	}

	/* Verify default.xbe SHA-256 against the retail original Xbox executable. */
	char actual_sha256[65];
	if (sha256_entry(file, &vol, xbe_entry, actual_sha256) != 0)
	{
		snprintf(error, error_size, "This disc image is truncated: default.xbe could not be read completely.");
		goto done;
	}
	if (!expected_xbe_sha256 || strcasecmp(actual_sha256, expected_xbe_sha256) != 0)
	{
		snprintf(error, error_size,
			"This disc's default.xbe does not match the retail original Xbox Halo 2 executable (SHA-256 mismatch). Title updates and modified discs are not supported.");
		goto done;
	}

	/* Stage into a unique directory under destination and publish exclusively. */
	int n = snprintf(stage_path, sizeof(stage_path), "%s/halo2.import-XXXXXX", destination);
	if (n < 0 || n >= (int)sizeof(stage_path))
	{
		snprintf(error, error_size, "The destination path is too long.");
		goto done;
	}
	if (mkdir(destination, 0755) != 0 && errno != EEXIST)
	{
		snprintf(error, error_size, "The Halo 2 folder could not be created safely (is there room for about 5 GB?).");
		goto done;
	}
	dest_fd = open(destination, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (dest_fd < 0)
	{
		snprintf(error, error_size, "The Halo 2 folder could not be opened safely.");
		goto done;
	}
	if ((!fstatat(dest_fd, "maps", &info, AT_SYMLINK_NOFOLLOW) || errno != ENOENT) ||
		(!fstatat(dest_fd, "default.xbe", &info, AT_SYMLINK_NOFOLLOW) || errno != ENOENT) ||
		(has_bink && (!fstatat(dest_fd, "bink", &info, AT_SYMLINK_NOFOLLOW) || errno != ENOENT)))
	{
		snprintf(error, error_size, "Your existing Halo 2 files were kept. Import into an empty Halo 2 folder.");
		goto done;
	}
	if (!mkdtemp(stage_path))
	{
		snprintf(error, error_size, "Could not create a staging folder (is there room for about 5 GB?).");
		goto done;
	}
	stage_name = strrchr(stage_path, '/') + 1;
	stage_fd = openat(dest_fd, stage_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (stage_fd < 0)
	{
		snprintf(error, error_size, "Could not open the staging folder safely.");
		goto done;
	}

	chunk = malloc(H2_COPY_BLOCK);
	if (!chunk)
	{
		snprintf(error, error_size, "Out of memory while copying Halo 2 files.");
		goto done;
	}
	uint64_t done_bytes = 0;
	for (size_t i = 0; i < plan.count; i++)
	{
		const struct h2_copy_item *item = &plan.items[i];
		int dir_fd = ensure_parent_dirs(stage_fd, item->relpath);
		if (dir_fd < 0)
		{
			snprintf(error, error_size, "Could not create folders for %s.", item->relpath);
			goto done;
		}
		const char *base_name = strrchr(item->relpath, '/');
		base_name = base_name ? base_name + 1 : item->relpath;
		int out_fd = openat(dir_fd, base_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
		close(dir_fd);
		if (out_fd < 0)
		{
			snprintf(error, error_size, "Could not write %s (is there room for about 5 GB?).", item->relpath);
			goto done;
		}
		uint64_t offset = vol.base + item->sector * XG_XISO_SECTOR;
		if (fseeko(file, (off_t)offset, SEEK_SET) != 0)
		{
			close(out_fd);
			snprintf(error, error_size, "Could not seek to %s in the disc image.", item->relpath);
			goto done;
		}
		uint64_t at = 0;
		uint32_t sum = 0;
		while (at < item->size)
		{
			size_t want = (item->is_map && at == 0) ? H2_MAP_HEADER : H2_COPY_BLOCK;
			if (want > item->size - at)
				want = (size_t)(item->size - at);
			if (fread(chunk, 1, want, file) != want)
			{
				close(out_fd);
				snprintf(error, error_size, "This disc image is truncated: reading %s failed.", item->relpath);
				goto done;
			}
			if (item->is_map && at > 0)
				sum = h2_map_checksum(sum, chunk, want);
			if (write_all_fd(out_fd, chunk, want) != 0)
			{
				close(out_fd);
				snprintf(error, error_size, "Copying %s failed (is there room for about 5 GB?).", item->relpath);
				goto done;
			}
			at += want;
			done_bytes += want;
			if (progress && plan.total_bytes > 0)
				progress((double)done_bytes / (double)plan.total_bytes, context);
		}
		if (close(out_fd) != 0)
		{
			snprintf(error, error_size, "Finishing %s failed; your existing Halo 2 files were kept.", item->relpath);
			goto done;
		}
		if (item->is_map && sum != item->expected_checksum)
		{
			snprintf(error, error_size, "The disc image is damaged: %s failed its checksum check.", item->relpath);
			goto done;
		}
	}

	/* Publish exclusively with RENAME_EXCL; default.xbe is published last as the ready marker. */
	if (renameatx_np(stage_fd, "maps", dest_fd, "maps", RENAME_EXCL) != 0)
	{
		snprintf(error, error_size, "Could not finish publishing Halo 2 maps; your existing files were kept.");
		goto done;
	}
	if (has_bink && renameatx_np(stage_fd, "bink", dest_fd, "bink", RENAME_EXCL) != 0)
	{
		snprintf(error, error_size, "Could not finish publishing Halo 2 films; your existing files were kept.");
		goto done;
	}
	if (renameatx_np(stage_fd, "default.xbe", dest_fd, "default.xbe", RENAME_EXCL) != 0)
	{
		snprintf(error, error_size, "Could not finish publishing Halo 2 default.xbe; your existing files were kept.");
		goto done;
	}
	/* Remove the now-empty staging folder; ignore errors if anything unexpected remains. */
	unlinkat(dest_fd, stage_name, AT_REMOVEDIR);

	if (build_size)
		snprintf(build, build_size, "%s", H2_RETAIL_MAP_BUILD);
	result = 0;

done:
	free(chunk);
	free(plan.items);
	if (stage_fd >= 0) close(stage_fd);
	if (result != 0 && dest_fd >= 0 && stage_name)
		remove_tree_at(dest_fd, stage_name, 0);
	if (dest_fd >= 0) close(dest_fd);
	if (file) fclose(file);
	free(root);
	free(maps);
	free(fonts);
	return result;
}

int h2_extract_disc(const char *image_path, const char *destination, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size)
{
	return h2_extract_disc_with_xbe_sha256(image_path, destination, H2_RETAIL_XBE_SHA256,
		progress, context, build, build_size, error, error_size);
}
