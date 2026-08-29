/*
 * ra_psp - src/rahash.c
 *
 * See rahash.h for where the algorithm comes from and why it is kept apart
 * from the network.
 */

#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "rahash.h"
#include "logger.h"
#include "util.h"

#include "md5.h"

/*
 * 8 KB. The real cost is reading from the disc, not the MD5, so a larger buffer
 * buys nothing measurable and this is bss in a kernel module. Static rather than
 * on the stack because PSP thread stacks are small.
 */
#define CHUNK 8192
static char g_buf[CHUNK];

/*
 * Feeds a whole file into the MD5. Returns the bytes fed, or -1 if it could not
 * be opened.
 *
 * `*trunc` is set to 1 if the file exceeds rcheevos' cap. It has never been seen
 * to happen and should not, but a hash that fails to match because of this would
 * be indistinguishable from a miscomputed one, so it is reported.
 */
static int feed_file(md5_state_t *md5, const char *path, int *trunc)
{
	SceUID fd;
	u32 total = 0;
	int n;

	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0)
		return -1;

	for (;;) {
		u32 room;

		if (total >= RA_HASH_MAX_FILE) {
			*trunc = 1;
			break;
		}
		room = RA_HASH_MAX_FILE - total;
		n = sceIoRead(fd, g_buf, room < CHUNK ? room : CHUNK);
		if (n <= 0)
			break;
		md5_append(md5, (const md5_byte_t *)g_buf, n);
		total += (u32)n;
	}

	sceIoClose(fd);
	return (int)total;
}

int ra_hash_disc(struct ra_hash_result *out)
{
	static const char hex[] = "0123456789abcdef";
	md5_state_t md5;
	md5_byte_t digest[16];
	int sfo, eboot, i;

	out->hash[0] = '\0';
	out->sfo_bytes = 0;
	out->eboot_bytes = 0;
	out->truncated = 0;

	md5_init(&md5);

	sfo = feed_file(&md5, RA_HASH_SFO, &out->truncated);
	if (sfo < 0) {
		ra_log_printf("[RA-PSP] hash: could not open %s. With no ISO/UMD mounted "
			      "there is no disc hash (RA uses a different one for PBPs)\n",
			      RA_HASH_SFO);
		return 0;
	}

	eboot = feed_file(&md5, RA_HASH_EBOOT, &out->truncated);
	if (eboot < 0) {
		ra_log_printf("[RA-PSP] hash: %s exists but %s does not. The hash needs "
			      "BOTH, so it is not computed\n", RA_HASH_SFO, RA_HASH_EBOOT);
		return 0;
	}

	out->sfo_bytes = (u32)sfo;
	out->eboot_bytes = (u32)eboot;

	md5_finish(&md5, digest);

	/* Lowercase, like rc_hash_finalize() with its "%02x". An uppercase hash
	 * would not be recognised by the server. */
	for (i = 0; i < 16; i++) {
		out->hash[i * 2]     = hex[(digest[i] >> 4) & 0xF];
		out->hash[i * 2 + 1] = hex[digest[i] & 0xF];
	}
	out->hash[32] = '\0';
	return 1;
}
