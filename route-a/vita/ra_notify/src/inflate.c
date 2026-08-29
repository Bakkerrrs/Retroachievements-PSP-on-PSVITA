/*
 * ra_psp - route-a/vita/ra_notify/src/inflate.c
 *
 * See inflate.h for why this exists and why it had to be written by hand.
 *
 * DEFLATE per RFC 1951, and the gzip wrapper per RFC 1952. The Huffman decoder
 * is the canonical counts-and-symbols one: to decode, lengths 1 to 15 are walked
 * keeping the count of codes and the first code of each length, building no
 * tree.
 *
 * No libc: the module links with -nostdlib.
 */

#include "inflate.h"

/* -------------------------------------------------------------- input */

static int next_byte(struct ra_inflate *z)
{
	if (z->in_pos >= z->in_len) {
		int n;

		if (z->in_eof)
			return -1;
		n = z->read(z->read_user, z->in, RA_INF_IN);
		if (n < 0)
			return -1;
		if (n == 0) {
			z->in_eof = 1;
			return -1;
		}
		z->in_len = n;
		z->in_pos = 0;
	}
	return (unsigned char)z->in[z->in_pos++];
}

/*
 * `need` bits, least significant first, which is how DEFLATE packs them.
 * -1 if the input ran out first.
 */
static int bits(struct ra_inflate *z, int need)
{
	unsigned val = z->bitbuf;

	while (z->bitcnt < need) {
		int c = next_byte(z);

		if (c < 0)
			return -1;
		val |= (unsigned)c << z->bitcnt;
		z->bitcnt += 8;
	}
	z->bitbuf = val >> need;
	z->bitcnt -= need;
	return (int)(val & ((1u << need) - 1));
}

/* ------------------------------------------------------------- output */

static int emit(struct ra_inflate *z, unsigned char b)
{
	z->win[z->win_pos++] = b;
	z->out_bytes++;
	if (z->win_pos == RA_INF_WINDOW) {
		/*
		 * The window is full: it is flushed whole and started again.
		 *
		 * Flushing the WHOLE window and not half of it has a consequence worth
		 * seeing: right afterwards, back-references still need the previous
		 * 32 KB, and they are gone. Hence `copy_back` does not read from `win`
		 * directly but through the circular offset below -- the window is NOT
		 * emptied when flushed, it is only marked as flushed.
		 */
		if (!z->write(z->write_user, (const char *)z->win, RA_INF_WINDOW))
			return 0;
		z->win_pos = 0;
	}
	return 1;
}

/*
 * A back-reference: `len` bytes from `dist` positions earlier.
 *
 * Copied byte by byte and not in a block on purpose: DEFLATE allows dist < len
 * (the copy overlaps what it is writing, and that is how repeated runs are
 * expanded). A memcpy would give a different result.
 */
static int copy_back(struct ra_inflate *z, unsigned dist, unsigned len)
{
	unsigned i;

	/* It returns the real error codes, not a generic -1.
	 *
	 * It used to return -1 and the caller translated "any negative" into
	 * ERR_STREAM, so a WRITE failure -- a full card -- was reported as a corrupt
	 * stream and sent you to look in the wrong place. The failing-sink test found
	 * it, not the console. */
	if (dist == 0 || dist > RA_INF_WINDOW)
		return RA_INF_ERR_STREAM;
	for (i = 0; i < len; i++) {
		unsigned from = (z->win_pos + RA_INF_WINDOW - dist) % RA_INF_WINDOW;

		if (!emit(z, z->win[from]))
			return RA_INF_ERR_OUTPUT;
	}
	return RA_INF_OK;
}

/* Whatever is left unflushed at the end. */
static int flush(struct ra_inflate *z)
{
	if (z->win_pos == 0)
		return 1;
	if (!z->write(z->write_user, (const char *)z->win, (int)z->win_pos))
		return 0;
	z->win_pos = 0;
	return 1;
}

/* --------------------------------------------------------- Huffman */

/*
 * Builds counts and symbols from the code lengths.
 *
 * `cnt[l]` = how many codes have length l. `sym` = the symbols ordered by
 * length and, within each length, by value. That is all a canonical Huffman
 * decode needs.
 */
static int build(short *cnt, short *sym, const short *len, int n)
{
	int i, l, left;
	short offs[16];

	for (l = 0; l < 16; l++)
		cnt[l] = 0;
	for (i = 0; i < n; i++)
		cnt[len[i]]++;
	if (cnt[0] == n)
		return 0;   /* empty table: valid (e.g. no distances at all) */

	/* The code may be complete or incomplete, but not impossible. */
	left = 1;
	for (l = 1; l < 16; l++) {
		left <<= 1;
		left -= cnt[l];
		if (left < 0)
			return -1;   /* more codes of that length than slots */
	}

	offs[1] = 0;
	for (l = 1; l < 15; l++)
		offs[l + 1] = (short)(offs[l] + cnt[l]);
	for (i = 0; i < n; i++)
		if (len[i] != 0)
			sym[offs[len[i]]++] = (short)i;
	return left;   /* >0 = incomplete, which DEFLATE allows in some cases */
}

static int decode(struct ra_inflate *z, const short *cnt, const short *sym)
{
	int code = 0, first = 0, index = 0, l;

	for (l = 1; l < 16; l++) {
		int b = bits(z, 1);

		if (b < 0)
			return RA_INF_ERR_INPUT;
		code |= b;
		if (code - first < cnt[l])
			return sym[index + (code - first)];
		index += cnt[l];
		first = (first + cnt[l]) << 1;
		code <<= 1;
	}
	return RA_INF_ERR_STREAM;   /* 16 bits with no fit: not a valid code */
}

/* ------------------------------------------------------------- blocks */

/* RFC 1951, 3.2.5. */
static const short k_len_base[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
	35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const short k_len_extra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
	3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const short k_dist_base[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
	257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
	12289, 16385, 24577
};
static const short k_dist_extra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
	7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static int coded_block(struct ra_inflate *z)
{
	for (;;) {
		int sym = decode(z, z->lit_cnt, z->lit_sym);

		if (sym < 0)
			return sym;
		if (sym < 256) {
			if (!emit(z, (unsigned char)sym))
				return RA_INF_ERR_OUTPUT;
			continue;
		}
		if (sym == 256)
			return RA_INF_OK;   /* end of block */

		sym -= 257;
		if (sym >= 29)
			return RA_INF_ERR_STREAM;
		{
			int extra = bits(z, k_len_extra[sym]);
			unsigned len, dist;
			int dsym, dextra, r;

			if (extra < 0)
				return RA_INF_ERR_INPUT;
			len = (unsigned)(k_len_base[sym] + extra);

			dsym = decode(z, z->dist_cnt, z->dist_sym);
			if (dsym < 0)
				return dsym;
			if (dsym >= 30)
				return RA_INF_ERR_STREAM;
			dextra = bits(z, k_dist_extra[dsym]);
			if (dextra < 0)
				return RA_INF_ERR_INPUT;
			dist = (unsigned)(k_dist_base[dsym] + dextra);

			/* A distance greater than what has been emitted would point at
			 * uninitialised window garbage. That is a corrupt stream, not an
			 * exotic case. */
			if (dist > z->out_bytes)
				return RA_INF_ERR_STREAM;
			r = copy_back(z, dist, len);
			if (r != RA_INF_OK)
				return r;
		}
	}
}

static void fixed_tables(struct ra_inflate *z)
{
	short len[288];
	int i;

	/* RFC 1951, 3.2.6. */
	for (i = 0; i < 144; i++) len[i] = 8;
	for (; i < 256; i++)      len[i] = 9;
	for (; i < 280; i++)      len[i] = 7;
	for (; i < 288; i++)      len[i] = 8;
	build(z->lit_cnt, z->lit_sym, len, 288);

	for (i = 0; i < 30; i++)  len[i] = 5;
	build(z->dist_cnt, z->dist_sym, len, 30);
}

static int dynamic_tables(struct ra_inflate *z)
{
	/* The order the code-length alphabet's lengths come in. It is neither
	 * arbitrary nor memorable: RFC 1951, 3.2.7. */
	static const short k_order[19] = {
		16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
	};
	short len[288 + 30];
	short cl_cnt[16], cl_sym[19];
	int nlen, ndist, ncode, i, r;

	nlen  = bits(z, 5);
	ndist = bits(z, 5);
	ncode = bits(z, 4);
	if (nlen < 0 || ndist < 0 || ncode < 0)
		return RA_INF_ERR_INPUT;
	nlen  += 257;
	ndist += 1;
	ncode += 4;
	if (nlen > 288 || ndist > 30)
		return RA_INF_ERR_STREAM;

	for (i = 0; i < 19; i++)
		len[i] = 0;
	for (i = 0; i < ncode; i++) {
		int v = bits(z, 3);

		if (v < 0)
			return RA_INF_ERR_INPUT;
		len[k_order[i]] = (short)v;
	}
	{
		short tmp[19];

		for (i = 0; i < 19; i++)
			tmp[i] = len[i];
		if (build(cl_cnt, cl_sym, tmp, 19) != 0)
			return RA_INF_ERR_STREAM;   /* this one does have to be complete */
	}

	/* The real lengths, with their three repeat codes. */
	i = 0;
	while (i < nlen + ndist) {
		int sym = decode(z, cl_cnt, cl_sym);
		int rep = 0, val = 0;

		if (sym < 0)
			return sym;
		if (sym < 16) {
			len[i++] = (short)sym;
			continue;
		}
		if (sym == 16) {
			if (i == 0)
				return RA_INF_ERR_STREAM;   /* nothing to repeat */
			val = len[i - 1];
			rep = bits(z, 2);
			if (rep < 0)
				return RA_INF_ERR_INPUT;
			rep += 3;
		} else if (sym == 17) {
			rep = bits(z, 3);
			if (rep < 0)
				return RA_INF_ERR_INPUT;
			rep += 3;
		} else {
			rep = bits(z, 7);
			if (rep < 0)
				return RA_INF_ERR_INPUT;
			rep += 11;
		}
		if (i + rep > nlen + ndist)
			return RA_INF_ERR_STREAM;
		while (rep-- > 0)
			len[i++] = (short)val;
	}
	if (len[256] == 0)
		return RA_INF_ERR_STREAM;   /* no end-of-block code */

	/*
	 * An INCOMPLETE code -- one leaving unused slots -- is only valid when there
	 * is at most one symbol, because then no ambiguity is possible. It is puff.c's
	 * rule and not a detail: accepting any incomplete code would let a corrupt
	 * stream decode as if it were good.
	 */
	r = build(z->lit_cnt, z->lit_sym, len, nlen);
	if (r < 0 || (r > 0 && nlen != z->lit_cnt[0] + z->lit_cnt[1]))
		return RA_INF_ERR_STREAM;

	r = build(z->dist_cnt, z->dist_sym, len + nlen, ndist);
	if (r < 0 || (r > 0 && ndist != z->dist_cnt[0] + z->dist_cnt[1]))
		return RA_INF_ERR_STREAM;
	return RA_INF_OK;
}

static int raw_block(struct ra_inflate *z)
{
	int lo, hi, nlo, nhi;
	unsigned n;

	/* Uncompressed blocks start on a byte boundary. */
	z->bitbuf = 0;
	z->bitcnt = 0;

	lo = next_byte(z);
	hi = next_byte(z);
	nlo = next_byte(z);
	nhi = next_byte(z);
	if (lo < 0 || hi < 0 || nlo < 0 || nhi < 0)
		return RA_INF_ERR_INPUT;
	n = (unsigned)(lo | (hi << 8));
	if ((unsigned)(nlo | (nhi << 8)) != (~n & 0xFFFF))
		return RA_INF_ERR_STREAM;   /* LEN and its complement do not agree */

	while (n-- > 0) {
		int c = next_byte(z);

		if (c < 0)
			return RA_INF_ERR_INPUT;
		if (!emit(z, (unsigned char)c))
			return RA_INF_ERR_OUTPUT;
	}
	return RA_INF_OK;
}

/* ------------------------------------------------------- gzip header */

static int gzip_header(struct ra_inflate *z)
{
	int m1, m2, cm, flg, i;

	m1 = next_byte(z);
	m2 = next_byte(z);
	cm = next_byte(z);
	flg = next_byte(z);
	if (m1 < 0 || m2 < 0 || cm < 0 || flg < 0)
		return RA_INF_ERR_INPUT;
	if (m1 != 0x1F || m2 != 0x8B)
		return RA_INF_ERR_HEADER;
	if (cm != 8)
		return RA_INF_ERR_HEADER;   /* DEFLATE only */
	if (flg & 0xE0)
		return RA_INF_ERR_HEADER;   /* reserved bits set */

	for (i = 0; i < 6; i++)          /* MTIME(4) XFL OS */
		if (next_byte(z) < 0)
			return RA_INF_ERR_INPUT;

	if (flg & 0x04) {                /* FEXTRA */
		int a = next_byte(z), b = next_byte(z);
		int n;

		if (a < 0 || b < 0)
			return RA_INF_ERR_INPUT;
		n = a | (b << 8);
		while (n-- > 0)
			if (next_byte(z) < 0)
				return RA_INF_ERR_INPUT;
	}
	if (flg & 0x08) {                /* FNAME, NUL-terminated */
		int c;
		do {
			c = next_byte(z);
			if (c < 0)
				return RA_INF_ERR_INPUT;
		} while (c != 0);
	}
	if (flg & 0x10) {                /* FCOMMENT */
		int c;
		do {
			c = next_byte(z);
			if (c < 0)
				return RA_INF_ERR_INPUT;
		} while (c != 0);
	}
	if (flg & 0x02) {                /* FHCRC */
		if (next_byte(z) < 0 || next_byte(z) < 0)
			return RA_INF_ERR_INPUT;
	}
	return RA_INF_OK;
}

/* -------------------------------------------------------------- top */

int ra_inflate_run(struct ra_inflate *z,
		   ra_inf_read read, void *read_user,
		   ra_inf_write write, void *write_user,
		   int skip_gzip_header)
{
	int r;

	z->out_bytes = 0;
	z->err = RA_INF_OK;
	z->read = read;
	z->read_user = read_user;
	z->in_len = 0;
	z->in_pos = 0;
	z->in_eof = 0;
	z->bitbuf = 0;
	z->bitcnt = 0;
	z->write = write;
	z->write_user = write_user;
	z->win_pos = 0;

	if (skip_gzip_header) {
		r = gzip_header(z);
		if (r != RA_INF_OK) {
			z->err = r;
			return r;
		}
	}

	for (;;) {
		int last = bits(z, 1);
		int type;

		if (last < 0) {
			z->err = RA_INF_ERR_INPUT;
			return z->err;
		}
		type = bits(z, 2);
		if (type < 0) {
			z->err = RA_INF_ERR_INPUT;
			return z->err;
		}

		if (type == 0) {
			r = raw_block(z);
		} else if (type == 1) {
			fixed_tables(z);
			r = coded_block(z);
		} else if (type == 2) {
			r = dynamic_tables(z);
			if (r == RA_INF_OK)
				r = coded_block(z);
		} else {
			r = RA_INF_ERR_STREAM;   /* type 3 does not exist */
		}

		if (r != RA_INF_OK) {
			z->err = r;
			return r;
		}
		if (last)
			break;
	}

	if (!flush(z)) {
		z->err = RA_INF_ERR_OUTPUT;
		return z->err;
	}
	return RA_INF_OK;
}
