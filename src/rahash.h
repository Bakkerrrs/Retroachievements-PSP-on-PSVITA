/*
 * ra_psp - src/rahash.h
 *
 * The hash RetroAchievements uses to identify a PSP game.
 *
 *
 * WHERE THIS COMES FROM
 * =====================
 * From rcheevos, vendored commit f1417fbf, file src/rhash/hash_disc.c, function
 * rc_hash_psp() -- read, not remembered:
 *
 *     md5_init()
 *     md5_append( PSP_GAME/PARAM.SFO,        whole file )
 *     md5_append( PSP_GAME/SYSDIR/EBOOT.BIN, whole file )
 *     md5_finish() -> 32 LOWERCASE hex characters
 *
 * Both files in full, in that order, into the same MD5. No separator, no file
 * name, no sector padding: rc_hash_cd_file() trims the last read to the exact
 * file size (`if (size < num_read) num_read = size`), so what goes into the MD5
 * is the file's bytes and nothing else.
 *
 * There is a cap, MAX_BUFFER_SIZE = 64 MB (src/rhash/rc_hash_internal.h:26),
 * which would truncate a larger file. A PSP EBOOT.BIN does not come close, so
 * it does not apply here -- but it is checked and reported in the log if it ever
 * did, because a truncated file would produce a hash different from RA's with no
 * hint as to why.
 *
 *
 * WHY IT MATTERS
 * ==============
 * Today the disc ID -> RA game mapping is supplied by whoever downloads the set
 * from a PC with tools/ra_fetch.py. With the hash the console can ask the server
 * itself (`r=gameid&m=<hash>`) and download the definitions on its own, no PC
 * involved.
 *
 * This first piece does NOT touch the network: it computes the hash and logs it.
 * Kept separate on purpose, because it is the one part that can be subtly wrong
 * -- a hash that does not match RA's fails to identify the game and there is no
 * way to see that from the inside. Checking it costs one boot and no risk.
 *
 *
 * WHAT IT COSTS
 * =============
 * Reading the whole EBOOT, which is megabytes. It runs on its own thread and
 * after everything else is up, so it does not delay the game's startup, and the
 * log records how long it took and how much it read. If it turns out expensive,
 * `disc_hash 0` switches it off.
 */
#ifndef RA_HASH_H
#define RA_HASH_H

#include <psptypes.h>

/* The two files RA feeds into the MD5, in this order.
 *
 * Redefinable only so that tests/host_test.c can point at temporary files and
 * check the algorithm against an MD5 computed elsewhere. On the console these
 * two paths are always the ones used. */
#ifndef RA_HASH_SFO
#define RA_HASH_SFO   "disc0:/PSP_GAME/PARAM.SFO"
#endif
#ifndef RA_HASH_EBOOT
#define RA_HASH_EBOOT "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN"
#endif

/* rcheevos' cap (rc_hash_internal.h:26). Should never apply here. */
#define RA_HASH_MAX_FILE (64u * 1024u * 1024u)

struct ra_hash_result {
	char hash[33];        /* 32 lowercase hex + '\0' */
	u32  sfo_bytes;
	u32  eboot_bytes;
	int  truncated;       /* 1 if either file exceeded RA_HASH_MAX_FILE */
};

/*
 * Computes the RA hash of the mounted disc. Returns 1 on success.
 *
 * 0 if either file is missing -- which is what happens when booting from an
 * EBOOT on the memory stick instead of an ISO/UMD: there disc0: has no such
 * structure and RA uses a different hash (of the whole PBP), not this one.
 */
int ra_hash_disc(struct ra_hash_result *out);

#endif /* RA_HASH_H */
