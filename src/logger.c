#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "logger.h"
#include "util.h"

#define RA_LOG_BUF_SIZE   4096
#define RA_LOG_PATH_SIZE  64
/*
 * Everything in the project lives under `<device>RA/`, and the logs under
 * `RA/logs/`.
 *
 * WHY, AND WHY IT MATTERS MORE THAN IT LOOKS
 * ------------------------------------------
 * This log used to sit at the root of the memory stick and the Vita-side ones in
 * `ux0:data/`. Putting ONE case together meant going to two different places,
 * and the two sides of this project only make sense read side by side: the PSP
 * says "requested from the Vita side through the mailbox" and the answer is in
 * the other file. Now all five land in the same folder and are copied in one
 * go.
 */
#define RA_LOG_SUBDIR     "RA"
#define RA_LOG_SUBDIR2    "RA/logs"
#define RA_LOG_FILENAME   "RA/logs/RA_PSP.LOG"

static char  g_buf[RA_LOG_BUF_SIZE];
static u32   g_used;
static u32   g_dropped;

static char  g_path[RA_LOG_PATH_SIZE];
static int   g_have_path;

static char  g_device[16];
static int   g_have_device_hint;

/* When set, the FIRST physical write of this session truncates the file instead
 * of appending. See ra_log_set_reset(). */
static int   g_reset_pending;
/* Set to 1 if the truncation failed and the log had to be appended to instead.
 * main.c reads it to say so in the log; it is NOT logged from inside
 * ra_log_flush(), because ra_log_write() can call ra_log_flush() when the buffer
 * fills up and that would recurse. */
static int   g_reset_failed;

/* Devices probed in order when no hint was supplied. ef0: is the PSP Go's
 * internal storage; on other models the open simply fails and we fall through.
 */
static const char *const k_devices[] = { "ms0:/", "ef0:/" };

/* Returns 1 if the hint was accepted. A prefix that does not fit is rejected
 * rather than silently truncated: a truncated prefix would resolve to a
 * plausible-looking but wrong path, which is worse than falling back to
 * probing. */
int ra_log_set_device(const char *device_prefix)
{
	if (device_prefix == NULL || device_prefix[0] == '\0')
		return 0;
	if (ra_strlen(device_prefix) >= sizeof(g_device))
		return 0;

	ra_strlcpy(g_device, device_prefix, sizeof(g_device));
	g_have_device_hint = 1;
	/* Force re-resolution on the next flush. */
	g_have_path = 0;
	return 1;
}

/* Appends `tail` to `prefix` in `out`. 0 if it does not fit: a truncated path
 * would open a plausible but wrong file, which is worse than opening none. */
static int compose(char *out, unsigned int out_size, const char *prefix,
		   const char *tail)
{
	unsigned int len;

	if (ra_strlen(prefix) + ra_strlen(tail) >= out_size)
		return 0;
	ra_strlcpy(out, prefix, out_size);
	len = ra_strlen(out);
	ra_strlcpy(out + len, tail, out_size - len);
	return 1;
}

static int try_device(const char *prefix)
{
	char path[RA_LOG_PATH_SIZE];
	SceUID fd;

	/*
	 * The directories BEFORE opening. sceIoOpen with PSP_O_CREAT creates the
	 * file, never the directory, so without this the log would not exist on a
	 * freshly prepared card -- and a plugin that runs leaving no trace is
	 * indistinguishable from one that never loaded. Both mkdirs fail silently
	 * if they already exist, which is the normal case.
	 */
	if (compose(path, sizeof(path), prefix, RA_LOG_SUBDIR))
		sceIoMkdir(path, 0777);
	if (compose(path, sizeof(path), prefix, RA_LOG_SUBDIR2))
		sceIoMkdir(path, 0777);

	if (!compose(path, sizeof(path), prefix, RA_LOG_FILENAME))
		return 0;

	fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	if (fd < 0)
		return 0;
	sceIoClose(fd);

	ra_strlcpy(g_path, path, sizeof(g_path));
	g_have_path = 1;
	return 1;
}

void ra_log_set_reset(int enable)
{
	g_reset_pending = enable ? 1 : 0;
}

int ra_log_open(void)
{
	unsigned int i;

	if (g_have_path)
		return 1;

	if (g_have_device_hint && try_device(g_device))
		return 1;

	for (i = 0; i < sizeof(k_devices) / sizeof(k_devices[0]); i++) {
		if (try_device(k_devices[i]))
			return 1;
	}
	return 0;
}

const char *ra_log_path(void)
{
	return g_have_path ? g_path : "";
}

int ra_log_reset_failed(void)
{
	return g_reset_failed;
}

u32 ra_log_dropped(void)
{
	return g_dropped;
}

void ra_log_flush(void)
{
	SceUID fd;
	int written;

	if (g_used == 0)
		return;

	if (!g_have_path && !ra_log_open())
		return; /* keep buffering */

	/* PSP_O_TRUNC only on the very first physical write, and only if asked. The
	 * banner is still in the RAM buffer at that point -- ra_log_open() only
	 * probes writability, it writes nothing -- so truncating here discards the
	 * previous session and keeps this one's header intact. */
	if (g_reset_pending) {
		fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
		if (fd < 0) {
			/* Truncating is a convenience, never a requirement. Under
			 * Adrenaline a PSP-side truncate goes through the __TRUNC__
			 * path of Adrenaline/user/msfs.c, which is NOT verified -- and
			 * if it fails, the old code left g_reset_pending set, retried
			 * the same failing open on every flush, and produced no log at
			 * all. A log that cannot be emptied must still be a log. */
			g_reset_pending = 0;
			g_reset_failed = 1;
			fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
		}
	} else {
		fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	}
	if (fd < 0) {
		/* Device disappeared (USB mode, card pulled). Re-probe next time. */
		g_have_path = 0;
		return;
	}
	g_reset_pending = 0;

	written = sceIoWrite(fd, g_buf, g_used);
	sceIoClose(fd);

	if (written > 0) {
		if ((u32)written >= g_used) {
			g_used = 0;
		} else {
			u32 left = g_used - (u32)written;
			memcpy(g_buf, g_buf + written, left);
			g_used = left;
		}
	}
}

static void buf_putc(char c)
{
	if (g_used >= RA_LOG_BUF_SIZE) {
		ra_log_flush();
		if (g_used >= RA_LOG_BUF_SIZE) {
			/* Still nowhere to put it. Drop and account for it. */
			g_dropped++;
			return;
		}
	}
	g_buf[g_used++] = c;
}

void ra_log_write(const char *text)
{
	if (text == NULL)
		return;
	while (*text)
		buf_putc(*text++);
}

static void emit_unsigned(u32 value, u32 base, int upper, int width, int zero_pad)
{
	static const char *const digits_lower = "0123456789abcdef";
	static const char *const digits_upper = "0123456789ABCDEF";
	const char *digits = upper ? digits_upper : digits_lower;
	char tmp[32];
	int n = 0;

	if (value == 0) {
		tmp[n++] = '0';
	} else {
		while (value != 0 && n < (int)sizeof(tmp)) {
			tmp[n++] = digits[value % base];
			value /= base;
		}
	}

	while (n < width) {
		if (n >= (int)sizeof(tmp))
			break;
		tmp[n++] = zero_pad ? '0' : ' ';
	}

	while (n > 0)
		buf_putc(tmp[--n]);
}

/* Pulls the right width off the varargs list. A macro rather than a helper
 * taking va_list*: va_list is an array type on some hosts, so &ap is not
 * portable. See RA_PRIX32 in logger.h for why both widths are needed. */
#define RA_READ_U32(is_long) \
	((is_long) ? (u32)va_arg(ap, unsigned long) : (u32)va_arg(ap, unsigned int))

void ra_log_vprintf(const char *fmt, va_list ap)
{
	if (fmt == NULL)
		return;

	while (*fmt) {
		int width = 0;
		int zero_pad = 0;
		int is_long = 0;

		if (*fmt != '%') {
			buf_putc(*fmt++);
			continue;
		}
		fmt++; /* consume '%' */

		if (*fmt == '0') {
			zero_pad = 1;
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}

		/* 'l' matters here: PSPSDK's u32 is uint32_t, which psp-gcc maps to
		 * `long unsigned int`. Without the length modifier every u32 argument
		 * trips -Wformat, even though unsigned long and unsigned int are both
		 * 32 bits on MIPS32 and varargs-compatible. Honouring 'l' keeps
		 * -Wformat checking useful instead of silencing it. */
		if (*fmt == 'l') {
			is_long = 1;
			fmt++;
		}

		switch (*fmt) {
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (s == NULL)
				s = "(null)";
			while (*s)
				buf_putc(*s++);
			break;
		}
		case 'c':
			buf_putc((char)va_arg(ap, int));
			break;
		case 'd':
		case 'i': {
			int v = is_long ? (int)va_arg(ap, long) : va_arg(ap, int);
			u32 mag;
			if (v < 0) {
				buf_putc('-');
				mag = (u32)(-(v + 1)) + 1u; /* avoids UB on INT_MIN */
			} else {
				mag = (u32)v;
			}
			emit_unsigned(mag, 10, 0, width, zero_pad);
			break;
		}
		case 'u':
			emit_unsigned(RA_READ_U32(is_long), 10, 0, width, zero_pad);
			break;
		case 'x':
			emit_unsigned(RA_READ_U32(is_long), 16, 0, width, zero_pad);
			break;
		case 'X':
			emit_unsigned(RA_READ_U32(is_long), 16, 1, width, zero_pad);
			break;
		case 'p':
			buf_putc('0');
			buf_putc('x');
			emit_unsigned((u32)va_arg(ap, void *), 16, 1, 8, 1);
			break;
		case '%':
			buf_putc('%');
			break;
		case '\0':
			return;
		default:
			buf_putc('%');
			buf_putc(*fmt);
			break;
		}
		fmt++;
	}
}

void ra_log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	ra_log_vprintf(fmt, ap);
	va_end(ap);
}
