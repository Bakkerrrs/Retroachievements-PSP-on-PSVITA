/*
 * ra_psp - route-a/vita/ra_notify/src/httpbody.c
 *
 * See httpbody.h for why this exists and why it does not touch VitaSDK.
 *
 * No libc: the module links with -nostdlib, so the string comparisons are done
 * by hand. It is four lines and it avoids a dependency.
 */

#include "httpbody.h"

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

void ra_http_body_init(struct ra_http_body *h)
{
	int i;

	h->status = 0;
	h->chunked = 0;
	h->body_bytes = 0;
	h->hdr_overflow = 0;
	h->malformed = 0;
	h->complete = 0;
	h->phase = 0;
	h->hdr_match = 0;
	h->hdr_len = 0;
	h->ck_state = 0;
	h->ck_left = 0;
	h->ck_digits = 0;
	h->ck_ext = 0;
	for (i = 0; i < RA_HTTP_HDR_MAX; i++)
		h->hdr[i] = '\0';
}

/* "HTTP/1.1 200 OK" -> 200. 0 if it does not have that shape. */
static int parse_status(const char *hdr, int len)
{
	int i = 0, v = 0, digits = 0;

	while (i < len && hdr[i] != ' ')
		i++;
	while (i < len && hdr[i] == ' ')
		i++;
	while (i < len && hdr[i] >= '0' && hdr[i] <= '9') {
		v = v * 10 + (hdr[i] - '0');
		i++;
		digits++;
	}
	return digits > 0 ? v : 0;
}

int ra_http_header_has(const struct ra_http_body *h, const char *name,
		       const char *value)
{
	int i, j;

	for (i = 0; i < h->hdr_len; i++) {
		/* It has to start the line: `transfer-encoding` inside another header's
		 * value does not count. */
		if (i > 0 && h->hdr[i - 1] != '\n')
			continue;
		for (j = 0; name[j]; j++)
			if (i + j >= h->hdr_len ||
			    lower(h->hdr[i + j]) != lower(name[j]))
				break;
		if (name[j] != '\0')
			continue;
		/* Look for the value up to the end of THAT line. */
		{
			int k = i + j;

			while (k < h->hdr_len && h->hdr[k] != '\n') {
				int m;

				for (m = 0; value[m]; m++)
					if (k + m >= h->hdr_len ||
					    lower(h->hdr[k + m]) != lower(value[m]))
						break;
				if (value[m] == '\0')
					return 1;
				k++;
			}
		}
	}
	return 0;
}

/*
 * One byte of a chunked body. Returns 1 to continue, 0 for the end, -1 for
 * malformed.
 *
 * `*out` is set to 1 if this byte is data that has to be delivered.
 */
static int chunk_byte(struct ra_http_body *h, char c, int *out)
{
	*out = 0;

	switch (h->ck_state) {
	case 0: {  /* the size line: hex, then optional extensions, CRLF */
		int v;

		if (c == '\r')
			return 1;            /* ignored; the '\n' closes the line */
		if (c == '\n') {
			if (h->ck_digits == 0)
				return -1;   /* CRLF with no digits: not a size */
			h->ck_digits = 0;
			h->ck_ext = 0;
			if (h->ck_left == 0) {
				/* Final chunk. What follows are trailers, which RA does not
				 * send and which we do not need. */
				h->complete = 1;
				h->phase = 2;
				return 0;
			}
			h->ck_state = 1;
			return 1;
		}
		if (h->ck_ext)
			return 1;
		if (c == ';' || c == ' ') {
			h->ck_ext = 1;       /* `807e;foo=x` -> the rest is ignored */
			return 1;
		}
		v = hexval(c);
		if (v < 0)
			return -1;
		/* A size of more than 8 hex digits does not fit in 32 bits. Rather than
		 * overflow silently, we declare the response uninterpretable. */
		if (h->ck_digits >= 8)
			return -1;
		h->ck_left = (h->ck_left << 4) | (unsigned)v;
		h->ck_digits++;
		return 1;
	}
	case 1:  /* the chunk's data */
		*out = 1;
		h->ck_left--;
		if (h->ck_left == 0)
			h->ck_state = 2;
		return 1;

	default:  /* CRLF after the data */
		if (c == '\r')
			return 1;
		if (c == '\n') {
			h->ck_state = 0;
			h->ck_left = 0;
			return 1;
		}
		return -1;
	}
}

int ra_http_body_feed(struct ra_http_body *h, const char *data, int len,
		      ra_http_sink sink, void *user)
{
	int i = 0;

	if (h->malformed)
		return -1;
	if (h->phase == 2)
		return 0;

	/* --- headers: look for "\r\n\r\n" over the stream --- */
	while (h->phase == 0 && i < len) {
		char c = data[i++];

		if (h->hdr_len < RA_HTTP_HDR_MAX) {
			h->hdr[h->hdr_len++] = c;
		} else {
			/*
			 * THE WHOLE RESPONSE IS REJECTED, and that is not excessive zeal.
			 *
			 * If the headers do not fit, `Transfer-Encoding` may have been left
			 * out. And then the body would be treated as NOT chunked, i.e. the
			 * `807e\r\n` markers would be written inside the JSON and the file
			 * would come out corrupt while looking correct. A corrupt set that
			 * loads halfway is worse than no set: there is no way to see it from
			 * the inside.
			 *
			 * Rejecting leaves a line in the log and a retry on the next boot.
			 * And it should not happen: Cloudflare's measured headers are 887
			 * bytes against a 2048-byte buffer.
			 */
			h->hdr_overflow = 1;
			h->malformed = 1;
			return -1;
		}

		if ((h->hdr_match == 0 && c == '\r') ||
		    (h->hdr_match == 1 && c == '\n') ||
		    (h->hdr_match == 2 && c == '\r') ||
		    (h->hdr_match == 3 && c == '\n'))
			h->hdr_match++;
		else
			h->hdr_match = (c == '\r') ? 1 : 0;

		if (h->hdr_match == 4) {
			h->phase = 1;
			h->status = parse_status(h->hdr, h->hdr_len);
			h->chunked = ra_http_header_has(h, "transfer-encoding", "chunked");
		}
	}

	if (h->phase != 1)
		return 1;

	/* --- body --- */
	if (!h->chunked) {
		/*
		 * Unchunked, the body comes through verbatim and ends when the server
		 * closes the socket, which is what `Connection: close` assumes. RA has
		 * not been seen to answer r=patch that way, but if it ever does this
		 * works instead of failing.
		 */
		if (i < len) {
			h->body_bytes += (unsigned)(len - i);
			sink(user, data + i, len - i);
		}
		return 1;
	}

	/*
	 * Chunked.
	 *
	 * The data is delivered in contiguous RUNS, not byte by byte: the sink writes
	 * to disk and one call per byte would be 226000 writes. This way it is 7, one
	 * per chunk.
	 *
	 * Every byte passes through chunk_byte() exactly ONCE. That matters: an
	 * earlier version went back to close the run and reprocessed the first
	 * structural byte. With CRLF that was harmless by luck (the '\r' is a no-op
	 * in that state), but with a lone '\n' the second pass read it as an empty
	 * chunk size and declared the response malformed.
	 */
	{
		int run_start = -1;

		while (i < len) {
			int is_data, r;

			r = chunk_byte(h, data[i], &is_data);

			if (is_data) {
				if (run_start < 0)
					run_start = i;
			} else if (run_start >= 0) {
				/* The run ends just before this byte. */
				h->body_bytes += (unsigned)(i - run_start);
				sink(user, data + run_start, i - run_start);
				run_start = -1;
			}

			if (r < 0) {
				h->malformed = 1;
				return -1;
			}
			i++;
			if (r == 0)
				break;   /* final chunk */
		}

		if (run_start >= 0 && i > run_start) {
			h->body_bytes += (unsigned)(i - run_start);
			sink(user, data + run_start, i - run_start);
		}
	}
	return h->phase == 2 ? 0 : 1;
}
