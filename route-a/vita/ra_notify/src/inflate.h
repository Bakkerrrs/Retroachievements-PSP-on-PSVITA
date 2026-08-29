/*
 * ra_psp - route-a/vita/ra_notify/src/inflate.h
 *
 * Inflating gzip (DEFLATE, RFC 1951) without a library.
 *
 *
 * WHY THIS HAS TO BE WRITTEN
 * ==========================
 * Because the alternatives ran out, in this order:
 *
 *   1. Downloading 226 KB WITH THE GAME RUNNING breaks notifications. Measured.
 *   2. Downloading them AT STARTUP breaks them too. Also measured, and this
 *      refuted the idea that "reading large at startup is safe": it is at 2954
 *      bytes, not at 225884. The threshold lies between the two.
 *   3. Requesting the file in pieces with `Range` does not work: dorequest.php
 *      ignores the header and answers 200 with the whole body. Checked.
 *
 * That leaves compression. The server DOES support gzip and the response drops
 * from 225885 to 20848 bytes (8910 for Ridge Racer), which falls between what is
 * verified safe and what is verified broken. It is the only lever that can put
 * the download below the threshold.
 *
 * And it has to be hand-written because there is no USER-mode decompressor on
 * the Vita. `ksceGzipDecompress` exists -- psp2kern/kernel/utils.h -- but it is
 * KERNEL-mode, and ra_notify.suprx is a user module inside SceShell. There is no
 * SceDeflt stub in VitaSDK, and zlib is not installed as a portlib.
 *
 *
 * HOW IT IS BUILT, AND WHY THAT WAY
 * =================================
 * The INPUT is read in pieces through a function the caller supplies, and the
 * OUTPUT is delivered to another. Neither fits in memory: the compressed side is
 * 21 KB but could be more for another game, and the decompressed side is 226 KB,
 * which does not exist in a SceShell module.
 *
 * The only thing genuinely stored is the 32 KB WINDOW, and that is not optional:
 * DEFLATE refers back to what has already been emitted, up to 32768 bytes. It is
 * the format's fixed price.
 *
 * The decoder runs in one go, not in pieces. Suspending an inflate mid-symbol is
 * where these things become unreadable; suspending only the READ is trivial.
 * Hence the split.
 *
 * The Huffman algorithm is the canonical counts-and-symbols one (from Mark
 * Adler's puff.c): two small arrays per table instead of a tree.
 *
 *
 * WHAT IT DOES NOT DO
 * ===================
 * It does not check gzip's CRC32 or the trailer's size. That sounds bad and it
 * is not: what decides whether the file is usable is the JSON parser that
 * follows, which already rejects anything that does not add up and is a stronger
 * check than a CRC -- a good CRC over a truncated JSON would still be useless.
 * And a CRC32 is 1 KB of table or 30 lines of loop to repeat what is already
 * known.
 *
 * It does not handle several concatenated gzip members. RA's response is one.
 *
 * Like httpbody.c and setjson.c, it includes NO VitaSDK header: it is tested on
 * the host against the real 20848 bytes, and they have to yield exactly 225885.
 */
#ifndef RA_INFLATE_H
#define RA_INFLATE_H

/*
 * DEFLATE's window. 32768 comes from the format, it is not a choice.
 */
#define RA_INF_WINDOW 32768

/* Input chunk requested at a time. */
#define RA_INF_IN 2048

/* Returns bytes in `buf` (up to `max`), 0 at the end, <0 on error. */
typedef int (*ra_inf_read)(void *user, char *buf, int max);

/* Receives the output in runs. Returns 0 if it could not write it. */
typedef int (*ra_inf_write)(void *user, const char *buf, int len);

enum {
	RA_INF_OK = 0,
	RA_INF_ERR_INPUT   = -1,  /* the read failed or ended early */
	RA_INF_ERR_HEADER  = -2,  /* not gzip, or uses something unsupported */
	RA_INF_ERR_STREAM  = -3,  /* the compressed data is not valid */
	RA_INF_ERR_OUTPUT  = -4   /* the sink said it could not write */
};

struct ra_inflate {
	/* --- what the caller wants to know --- */
	unsigned out_bytes;
	int      err;

	/* --- input --- */
	ra_inf_read  read;
	void        *read_user;
	char         in[RA_INF_IN];
	int          in_len, in_pos;
	int          in_eof;
	unsigned     bitbuf;
	int          bitcnt;

	/* --- output --- */
	ra_inf_write write;
	void        *write_user;
	unsigned char win[RA_INF_WINDOW];
	unsigned     win_pos;   /* how much is unflushed, and where the next goes */

	/* --- Huffman tables --- */
	short lit_cnt[16];
	short lit_sym[288];
	short dist_cnt[16];
	short dist_sym[30];
};

/*
 * Inflates a whole gzip member. Returns RA_INF_OK or one of the errors.
 *
 * `skip_gzip_header` 0 if what arrives is raw DEFLATE with no wrapper.
 */
int ra_inflate_run(struct ra_inflate *z,
		   ra_inf_read read, void *read_user,
		   ra_inf_write write, void *write_user,
		   int skip_gzip_header);

#endif /* RA_INFLATE_H */
