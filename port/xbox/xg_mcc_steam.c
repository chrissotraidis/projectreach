/*
 * xg_mcc_steam.c: OpenCE 410's Android-only host imports for MCC package
 * hashing and the Steam Workshop (port/android/guest/runtime/guest_host.h).
 *
 * HaloPad answers them as OpenCE's non-Android builds do. No hashing job
 * starts, so the guest fingerprints MCC packages and offered files itself
 * (mcc_resource_check.inl, mcc_share_session.c). The Steam client is absent:
 * the Workshop screen lists nothing, a joiner's Workshop install never begins
 * (the host's own offer is used) and no author is known.
 */
#include "xg_host.h"

int xh_host_mcc_hash_start(uint32_t request) { (void)request; return -1; }
int xh_host_mcc_hash_wait(int id, int milliseconds, uint32_t result)
{
	(void)id; (void)milliseconds; (void)result;
	return -1;
}
void xh_host_mcc_hash_cancel(int id) { (void)id; }

int xh_host_sha256_start(uint32_t path) { (void)path; return -1; }
int xh_host_sha256_poll(int id, uint32_t digest, uint32_t size)
{
	(void)id; (void)digest; (void)size;
	return -1;
}
void xh_host_sha256_cancel(int id) { (void)id; }

/* the Workshop screen (steam_screen.c's non-Android answers) */
void xh_host_steam_open(uint32_t data_root) { (void)data_root; }
void xh_host_steam_close(void) {}
int xh_host_steam_poll(void) { return 0; }
int xh_host_steam_count(void) { return 0; }
int xh_host_steam_view(void) { return 0; }
int xh_host_steam_first(void) { return 0; }
void xh_host_steam_set_first(int first) { (void)first; }
int xh_host_steam_chosen(void) { return 0; }
void xh_host_steam_set_chosen(int chosen) { (void)chosen; }
void xh_host_steam_row(int place, uint32_t name, int name_size, uint32_t state, int state_size)
{
	(void)place; (void)name; (void)name_size; (void)state; (void)state_size;
}
void xh_host_steam_details(int place, uint32_t title, int title_size, uint32_t text, int text_size,
	uint32_t author, int author_size)
{
	(void)place; (void)title; (void)title_size; (void)text; (void)text_size; (void)author; (void)author_size;
}
void xh_host_steam_choose(int place) { (void)place; }
int xh_host_steam_back(void) { return 0; }
int xh_host_steam_picture(uint32_t key, uint32_t pixels) { (void)key; (void)pixels; return 0; }
int xh_host_steam_text_wanted(uint32_t initial, int initial_size, uint32_t secret)
{
	(void)initial; (void)initial_size; (void)secret;
	return 0;
}
void xh_host_steam_text_caption(int kind, uint32_t text, int text_size) { (void)kind; (void)text; (void)text_size; }
void xh_host_steam_text_typed(int kind, uint32_t text, int saved) { (void)kind; (void)text; (void)saved; }

/* a joiner's MCC package from the Workshop (mcc_share.c) */
int xh_host_steam_shared_fetch(uint32_t data_root) { (void)data_root; return 0; }
int xh_host_steam_shared_state(void) { return 0; }
int xh_host_steam_install_start(uint32_t data_root, uint32_t id_low, uint32_t id_high)
{
	(void)data_root; (void)id_low; (void)id_high;
	return 0;
}
int xh_host_steam_install_status(void) { return 0; }
void xh_host_steam_install_progress(uint32_t progress) { (void)progress; }
int xh_host_steam_take_rescan(void) { return 0; }

/* a Workshop item's author (workshop_authors.c): none, as its web build */
int xh_host_steam_author(uint32_t item_id, uint32_t name, int name_size)
{
	(void)item_id;
	if (name && name_size > 0)
		*G(char *, name) = 0;
	return 0;
}
