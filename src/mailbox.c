#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "mailbox.h"
#include "logger.h"
#include "util.h"

#define RA_MAILBOX_DIR  "RA"
#define RA_MAILBOX_FILE "MAILBOX.TXT"
#define RA_MAILBOX_PATH_SIZE 64
#define RA_MAILBOX_LINE_MAX  200

/* The mailbox must NOT depend on the log working. If the logger has not resolved
 * a path -- because the device took its time, or because a write failed and it
 * came unstuck -- the mailbox probes on its own. Chaining the two made a logging
 * failure take the whole channel with it, which is a far worse failure mode than
 * having no log. */
static int probe_device_dir(char *dir, unsigned int dir_size)
{
	static const char *const k_devices[] = { "ms0:/", "ef0:/" };
	unsigned int i;

	for (i = 0; i < sizeof(k_devices) / sizeof(k_devices[0]); i++) {
		char probe[RA_MAILBOX_PATH_SIZE];
		SceUID fd;

		/* The test is a real write: creating the mailbox file on that
		 * device. Probing the directory is not enough, because opening a
		 * directory as a file fails even when the device is mounted. */
		ra_strlcpy(probe, k_devices[i], sizeof(probe));
		ra_append_str(probe, sizeof(probe), RA_MAILBOX_DIR);
		sceIoMkdir(probe, 0777);
		ra_append_str(probe, sizeof(probe), "/" RA_MAILBOX_FILE);

		fd = sceIoOpen(probe, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
		if (fd >= 0) {
			sceIoClose(fd);
			ra_strlcpy(dir, k_devices[i], dir_size);
			ra_append_str(dir, dir_size, RA_MAILBOX_DIR);
			return 1;
		}
	}
	return 0;
}

static char g_path[RA_MAILBOX_PATH_SIZE];
static int  g_open;
static u32  g_count;

int ra_mailbox_open(const char *log_path)
{
	char dir[RA_MAILBOX_PATH_SIZE];
	SceUID fd;

	g_open = 0;
	g_path[0] = '\0';

	/* Only the DEVICE is taken from the log path -- the logger already resolved
	 * it by probing ms0: and then ef0:, and reusing it avoids probing twice and
	 * guarantees the mailbox lands on the same device as the log. The
	 * subdirectory is spelled out here:
	 *
	 *     "ms0:/RA/logs/RA_PSP.LOG"  ->  "ms0:/"  ->  "ms0:/RA"
	 *
	 * It used to be the log's PARENT directory, and that broke the day the log
	 * moved from <dev>/RA/ down to <dev>/RA/logs/: the mailbox silently followed
	 * it to <dev>/RA/logs/RA/, where the Vita side -- which looks at
	 * <ms>pspemu/RA/MAILBOX.TXT and nowhere else -- was never going to find it.
	 *
	 * BUT the mailbox must not depend on the log working. If the logger has not
	 * resolved a path -- because the device took its time, or because a write
	 * failed and it came unstuck -- the mailbox probes on its own. Chaining the
	 * two made a logging failure take the whole channel with it, which is a far
	 * worse failure mode than having no log. */
	if (log_path != NULL && log_path[0] != '\0' &&
	    ra_device_prefix(log_path, dir, sizeof(dir)) &&
	    ra_append_str(dir, sizeof(dir), RA_MAILBOX_DIR) < sizeof(dir) - 1) {
		/* Normal path. */
	} else if (!probe_device_dir(dir, sizeof(dir))) {
		return 0;
	}

	/* Fails if it already exists, which is the normal case and not an error. */
	sceIoMkdir(dir, 0777);

	/* "<dir>/MAILBOX.TXT" */
	ra_strlcpy(g_path, dir, sizeof(g_path));
	if (ra_append_str(g_path, sizeof(g_path), "/" RA_MAILBOX_FILE)
	    >= sizeof(g_path) - 1) {
		g_path[0] = '\0';
		return 0;
	}

	/* Check it can be opened in append mode. NEVER truncate from here: a
	 * PSP-side truncation goes through the __TRUNC__ path in msfs.c, which is
	 * unverified. If the mailbox has to be emptied, the Vita side does it. */
	fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	if (fd < 0) {
		g_path[0] = '\0';
		return 0;
	}
	sceIoClose(fd);

	g_open = 1;
	return 1;
}

int ra_mailbox_send(const char *text)
{
	char line[RA_MAILBOX_LINE_MAX];
	unsigned int len;
	SceUID fd;
	int written;

	if (!g_open || text == NULL)
		return 0;

	/* The '\n' goes in the SAME write as the text. Writing it separately would
	 * leave a window in which the Vita reader sees an unterminated line.
	 * ra_strlcpy() already truncates, so len <= sizeof(line)-2 and two bytes are
	 * left free for the '\n' and the terminator. */
	len = ra_strlcpy(line, text, sizeof(line) - 1);
	line[len] = '\n';
	line[len + 1] = '\0';

	fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	if (fd < 0) {
		/* The device may have gone away (USB mode, card removed). */
		return 0;
	}
	written = sceIoWrite(fd, line, len + 1);
	sceIoClose(fd);

	if (written != (int)(len + 1))
		return 0;

	g_count++;
	return 1;
}

const char *ra_mailbox_path(void)
{
	return g_open ? g_path : "";
}

u32 ra_mailbox_count(void)
{
	return g_count;
}
