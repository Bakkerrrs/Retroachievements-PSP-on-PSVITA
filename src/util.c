#include "util.h"

void *memcpy(void *dst, const void *src, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;
	while (n--)
		*d++ = *s++;
	return dst;
}

void *memset(void *dst, int c, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	while (n--)
		*d++ = (unsigned char)c;
	return dst;
}

unsigned int ra_strlen(const char *s)
{
	const char *p = s;
	if (s == NULL)
		return 0;
	while (*p)
		p++;
	return (unsigned int)(p - s);
}

unsigned int ra_strlcpy(char *dst, const char *src, unsigned int dst_size)
{
	unsigned int i = 0;

	if (dst == NULL || dst_size == 0)
		return 0;

	if (src != NULL) {
		while (i + 1 < dst_size && src[i]) {
			dst[i] = src[i];
			i++;
		}
	}
	dst[i] = '\0';
	return i;
}

unsigned int ra_append_str(char *dst, unsigned int dst_size, const char *s)
{
	unsigned int len;

	if (dst == NULL || dst_size == 0)
		return 0;
	len = ra_strlen(dst);
	if (len >= dst_size - 1)
		return len;
	return len + ra_strlcpy(dst + len, s, dst_size - len);
}

unsigned int ra_append_u32(char *dst, unsigned int dst_size, u32 v)
{
	/* 10 digits is the most a u32 takes (4294967295), plus the terminator. */
	char tmp[11];
	unsigned int i = sizeof(tmp) - 1;

	tmp[i] = '\0';
	do {
		tmp[--i] = (char)('0' + (v % 10u));
		v /= 10u;
	} while (v != 0 && i > 0);

	return ra_append_str(dst, dst_size, tmp + i);
}

int ra_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int ra_lower(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

int ra_strncasecmp(const char *a, const char *b, unsigned int n)
{
	while (n--) {
		int ca = ra_lower((unsigned char)*a++);
		int cb = ra_lower((unsigned char)*b++);
		if (ca != cb)
			return ca - cb;
		if (ca == 0)
			return 0;
	}
	return 0;
}

const char *ra_skip_ws(const char *s)
{
	if (s == NULL)
		return "";
	while (*s == ' ' || *s == '\t')
		s++;
	return s;
}

int ra_sibling_path(const char *path, const char *name, char *out, unsigned int out_size)
{
	unsigned int len = ra_strlen(path);
	unsigned int cut = 0;
	unsigned int i;

	for (i = 0; i < len; i++) {
		if (path[i] == '/')
			cut = i + 1;
	}
	if (cut == 0 || cut >= out_size)
		return 0;

	memcpy(out, path, cut);
	out[cut] = '\0';
	ra_strlcpy(out + cut, name, out_size - cut);
	return 1;
}

int ra_device_prefix(const char *path, char *out, unsigned int out_size)
{
	unsigned int i;

	if (path == NULL || out == NULL || out_size == 0)
		return 0;
	out[0] = '\0';

	for (i = 0; path[i] != '\0'; i++) {
		if (path[i] != ':')
			continue;
		/* Include the ':' and, if there is one, the '/' right after it, so
		 * the result concatenates cleanly with a relative subpath. */
		if (path[i + 1] == '/')
			i++;
		if (i + 2 > out_size)
			return 0;
		memcpy(out, path, i + 1);
		out[i + 1] = '\0';
		return 1;
	}
	return 0;
}

int ra_parse_u32(const char *s, u32 *out)
{
	u32 value = 0;
	int digits = 0;

	s = ra_skip_ws(s);

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		s += 2;
		while (1) {
			int c = (unsigned char)*s;
			u32 d;
			if (c >= '0' && c <= '9')
				d = (u32)(c - '0');
			else if (c >= 'a' && c <= 'f')
				d = (u32)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				d = (u32)(c - 'A' + 10);
			else
				break;
			value = (value << 4) | d;
			digits++;
			s++;
		}
	} else {
		while (*s >= '0' && *s <= '9') {
			value = value * 10 + (u32)(*s - '0');
			digits++;
			s++;
		}
	}

	if (digits == 0)
		return 0;

	if (out != NULL)
		*out = value;
	return 1;
}
