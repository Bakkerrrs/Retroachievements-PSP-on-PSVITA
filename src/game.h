/*
 * ra_psp - game.h
 *
 * Identification of whatever is currently running, and discovery of the main
 * user module (the game's EBOOT).
 *
 * TIMING, AND WHY THIS IS A POLLING API
 * -------------------------------------
 * ARK-4 starts GAME plugins from kernel context during boot, before the game
 * itself is loaded. Evidence, ARK-4 core/systemctrl/src/loadercore.c:277:
 *
 *     // load plugins before starting mediasync
 *     if (!pluginLoaded && strcmp(modname, "sceMediaSync") == 0) {
 *         loadXmbControl();
 *         LoadPlugins();
 *         ...
 *
 * and ARK-4 core/systemctrl/src/plugin.c:90 startPlugins(), which does
 * sceKernelLoadModule() + sceKernelStartModule() on each configured path.
 *
 * So at module_start() time there is no game module, no mounted memory stick
 * and nothing to read. Everything here has to be driven from a worker thread
 * that waits for the game to appear.
 */
#ifndef RA_PSP_GAME_H
#define RA_PSP_GAME_H

#include <psptypes.h>

#define RA_GAME_ID_SIZE     16
#define RA_GAME_PATH_SIZE   128
#define RA_GAME_MODNAME_SIZE 32
#define RA_GAME_SOURCE_SIZE 32

typedef struct {
	int  apitype;                              /* sceKernelInitApitype() */
	char boot_path[RA_GAME_PATH_SIZE];         /* sceKernelInitFileName() */

	char disc_id[RA_GAME_ID_SIZE];             /* e.g. "ULUS01234", "" if unknown */
	char disc_id_source[RA_GAME_SOURCE_SIZE];  /* where disc_id came from */

	int  main_module_found;
	char main_module[RA_GAME_MODNAME_SIZE];
	u32  text_addr;
	u32  text_size;
	u32  data_size;
	u32  bss_size;
	u16  attribute;
} ra_game_info;

/* Fills in apitype, boot_path and disc_id. Does not need the game module. */
void ra_game_identify(ra_game_info *info);

/* Polls the kernel module list until a user module whose text segment is at
 * least `min_text` bytes shows up in the user RAM partition, or the timeout
 * expires. Returns 1 if one was found.
 *
 * min_text is not a micro-optimisation: without it the search settles on the
 * first user module it sees, which on real hardware was sceKernelLibrary (a
 * 0xB80-byte system library at 0x08800000) found 250 ms into boot, long before
 * the game's EBOOT existed. Size is what separates a system library from a
 * retail executable. */
int ra_game_wait_for_main_module(ra_game_info *info, u32 timeout_ms, u32 poll_ms,
				 u32 min_text);

/* Dumps registered modules into the log. Pass user_only = 1 to list just the
 * user RAM partition, which is the interesting part and keeps the log readable
 * (a full dump is ~42 kernel modules). Returns the number printed. */
int ra_game_log_module_list(int user_only);

/* Human-readable name for an apitype value, or "unknown". Values are taken from
 * the runlevel checks in ARK-4 core/systemctrl/src/plugin.c. */
const char *ra_game_apitype_name(int apitype);

#endif /* RA_PSP_GAME_H */
