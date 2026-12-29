/* h2_xiso.h: validated Halo 2 (2004 original Xbox retail) disc importer.
 * Reuses the XDVDFS reader in port/xbox/xg_xiso.c. */
#ifndef H2_XISO_H
#define H2_XISO_H
#include <stddef.h>
#include "../xbox/xg_xiso.h"

#define H2_RETAIL_XBE_SHA256 "03215919bb7163259257d361f4c7bf802a7ab12aa85e2689436369b5c427935d"
#define H2_RETAIL_MAP_BUILD  "02.09.27.09809"

/* Validates a Halo 2 original Xbox (2004) retail disc image (no title updates)
 * and copies default.xbe, maps/ (including maps/fonts/), and bink/ into a
 * unique staging folder under destination before publishing exclusively with
 * RENAME_EXCL. Existing Halo 2 files and saves are never replaced.
 * Returns 0 on success (writing H2_RETAIL_MAP_BUILD into build), else -1 with
 * a distinct player-facing error message. */
int h2_extract_disc(const char *image_path, const char *destination, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size);

/* Same validation and staging flow, parameterized by the expected default.xbe
 * SHA-256 hex digest for synthetic unit tests. Production callers must use
 * h2_extract_disc(), which enforces H2_RETAIL_XBE_SHA256. */
int h2_extract_disc_with_xbe_sha256(const char *image_path, const char *destination,
	const char *expected_xbe_sha256, xg_extract_progress progress, void *context,
	char *build, size_t build_size, char *error, size_t error_size);

#endif
