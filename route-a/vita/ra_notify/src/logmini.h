/* Minimal log shared by the Vita-side modules.
 *
 * A header with inline functions on purpose: the modules are compiled separately
 * and share no objects, and duplicating twenty lines is simpler than setting up
 * a static library for this.
 *
 * sceIoOpen with SCE_O_CREAT creates the FILE, not the DIRECTORY, hence the
 * mkdirs. A module that runs but leaves no trace is indistinguishable from one
 * that never loaded, and that already cost two runs.
 *
 * WHERE THEY WRITE, AND WHY THERE
 * -------------------------------
 * In `ux0:pspemu/RA/logs/`, the same folder the PSP side leaves its log in: what
 * the PSP calls `ms0:/RA/logs/` is exactly that path seen from the Vita.
 *
 * These four logs used to live in `ux0:data/` and the PSP's at the root of the
 * memory stick, and putting ONE case together meant going to two places. And the
 * two sides only make sense read side by side: the PSP says "requested from the
 * Vita side through the mailbox" and the answer is in the other file. Now they
 * are copied in one go.
 *
 * A SINGLE PATH, and that is deliberate. `mspath.h` tries five roots because the
 * memory stick's location is configurable in Adrenaline's menu, and to find the
 * MAILBOX or a SET you have to look wherever it is. A log is the other way
 * round: it is written, not searched for, and spreading it across five possible
 * places depending on which partition answered first is exactly what made a case
 * hard to assemble.
 *
 * If anyone ever moves the memory stick out of `ux0:`, this keeps writing to
 * `ux0:pspemu/RA/logs/` and has to be changed here. It is one `#define`, and
 * that is better than logs turning up somewhere different each time. */
#ifndef RA_LOGMINI_H
#define RA_LOGMINI_H

#include <stdarg.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#define RA_LOG_DEFINE(NAME)                                                   \
static const char *const g_log_path = "ux0:pspemu/RA/logs/" NAME ".log";      \
                                                                              \
static SceUID log_open(void)                                                  \
{                                                                             \
	/* The directories BEFORE opening: SCE_O_CREAT creates the file, never \
	 * the directory. They fail silently if they exist, as is normal. */   \
	sceIoMkdir("ux0:pspemu/RA", 0777);                                    \
	sceIoMkdir("ux0:pspemu/RA/logs", 0777);                               \
	return sceIoOpen(g_log_path,                                          \
			 SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);     \
}                                                                             \
                                                                              \
static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));\
static void logf_(const char *fmt, ...)                                       \
{                                                                             \
	char line[256];                                                       \
	va_list ap;                                                           \
	SceUID fd;                                                            \
	int n;                                                                \
                                                                              \
	va_start(ap, fmt);                                                    \
	n = sceClibVsnprintf(line, sizeof(line), fmt, ap);                    \
	va_end(ap);                                                           \
	if (n <= 0) return;                                                   \
	if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;             \
	fd = log_open();                                                      \
	if (fd < 0) return;                                                   \
	sceIoWrite(fd, line, n);                                              \
	sceIoClose(fd);                                                       \
}

#endif
