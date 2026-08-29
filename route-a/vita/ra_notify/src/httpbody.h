/*
 * ra_psp - route-a/vita/ra_notify/src/httpbody.h
 *
 * Extracting the body of an HTTP response that arrives in pieces on a socket.
 *
 *
 * WHY IT EXISTS, AND WHY IT DID NOT BEFORE
 * ========================================
 * Until now every response in the project was handled one of two ways: read 16
 * bytes and look at the status code, or read the whole response into a buffer
 * and look for a key with ra_net_body(). Both work because those responses are
 * small and fit.
 *
 * `r=patch` does not fit. It is 226 KB (measured: 225885 for the JSON, 226002
 * with chunking, 226888 with headers), and there are not 226 KB of bss to spend
 * in a SceShell module. It has to be written to disk as it arrives.
 *
 * And it arrives CHUNKED. That is measured too, with a request identical to the
 * plugin's -- same User-Agent, same `Connection: close`:
 *
 *     HTTP/1.1 200 OK
 *     connection: close
 *     transfer-encoding: chunked
 *
 *     807e\r\n{"Success":true,"PatchData":{...   ...}\r\n0\r\n\r\n
 *
 * `Connection: close` does NOT prevent chunking, which was the assumption
 * ra_net_post was written on ("the end of the body is the socket closing and
 * neither Content-Length nor chunked has to be interpreted"). For short JSON
 * object responses it makes no difference, because the chunking is a single
 * chunk and the keys are found anyway; for 226 KB in 7 chunks it does: the
 * `807e\r\n` markers would end up embedded in the JSON.
 *
 *
 * WHY IT IS ITS OWN MODULE AND USES NO VITASDK
 * ============================================
 * So it can be tested on the host. It is a state machine over bytes split
 * wherever the socket feels like splitting them, and the case that breaks these
 * things -- a `\r\n\r\n` or a chunk size straddling two reads -- does not
 * reproduce by hand on a console. Feeding it byte by byte from a test does.
 *
 * It includes no psp2 header, on purpose.
 */
#ifndef RA_HTTPBODY_H
#define RA_HTTPBODY_H

/*
 * How much of the headers is kept so they can be inspected.
 *
 * Cloudflare's, measured, are 887 bytes; 2048 leaves plenty of margin.
 *
 * If they overflowed anyway, the response is REJECTED entirely (`hdr_overflow`
 * and `malformed`). That sounds drastic and it is not: the header left out could
 * be exactly `Transfer-Encoding`, and without it the body would be treated as
 * unchunked, i.e. the `807e\r\n` markers would be written inside the JSON and
 * out would come a corrupt file that looks correct. A set that loads halfway is
 * worse than no set: there is no way to see it from the inside. Rejecting leaves
 * a line in the log and a retry on the next boot.
 */
#define RA_HTTP_HDR_MAX 2048

struct ra_http_body {
	/* --- what the caller wants to know --- */
	int status;          /* HTTP status code, or 0 if it could not be read */
	int chunked;         /* 1 if the response came chunked */
	unsigned body_bytes; /* body bytes delivered to the sink */
	int hdr_overflow;    /* 1 if the headers did not fit in the buffer */
	int malformed;       /* 1 if the chunking could not be interpreted */
	int complete;        /* 1 if the final chunk was reached (0\r\n) */

	/* --- internal state --- */
	int phase;           /* 0 headers, 1 body, 2 finished */
	int hdr_match;       /* consecutive bytes of "\r\n\r\n" seen */
	int hdr_len;
	char hdr[RA_HTTP_HDR_MAX];

	int ck_state;        /* 0 size, 1 data, 2 CRLF after the data */
	unsigned ck_left;    /* bytes left in the current chunk */
	int ck_digits;       /* hex digits read of the size */
	int ck_ext;          /* 1 = inside an extension, ignored */
};

/* The body is delivered in pieces to this function. Never called with len 0. */
typedef void (*ra_http_sink)(void *user, const char *data, int len);

void ra_http_body_init(struct ra_http_body *h);

/*
 * Feeds `len` bytes exactly as they came off the socket. It can be called with
 * any chunking, byte by byte included.
 *
 * Returns 1 while it needs more input, 0 when the body is complete, and -1 if
 * the chunking is malformed (and then `malformed` is left at 1 and nothing more
 * is delivered).
 */
int ra_http_body_feed(struct ra_http_body *h, const char *data, int len,
		      ra_http_sink sink, void *user);

/*
 * 1 if the stored headers contain `name: ...value...`, case-insensitively.
 * `name` goes without the colon.
 */
int ra_http_header_has(const struct ra_http_body *h, const char *name,
		       const char *value);

#endif /* RA_HTTPBODY_H */
