/*
 * ra_psp - host tests
 *
 * Compiled with the HOST compiler, not psp-gcc, against the real PSPSDK
 * headers. It covers the parts of the plugin that are pure logic and therefore
 * testable without a PSP: the log formatter and the string/number helpers.
 *
 * It cannot cover anything that touches PSP memory, modules or the kernel.
 * Those need real hardware; see docs/devlog/02-risks-and-experiments.md.
 *
 *   make -C tests && tests/host_test
 */

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdlib.h>

#include <psptypes.h>
#include <pspkerneltypes.h>
#include <pspiofilemgr.h>

#include "logger.h"
#include "util.h"
#include "config.h"
#include "notify.h"
#include "rc_shim.h"
#include "cheevos.h"
#include "rahash.h"
#include "rp.h"
#include <ctype.h>   /* glibc's: an INDEPENDENT oracle for our table */

/* Host stand-ins for the IO calls logger.c and config.c make.
 *
 * PSP_O_RDONLY is 0x0001 and PSP_O_WRONLY is 0x0002, so the flag decides which
 * open mode to use -- config.c reads, logger.c appends. */
SceUID sceIoOpen(const char *file, int flags, SceMode mode)
{
	int host = 0;

	(void)mode;
	/* Translate the flags faithfully. An earlier version hardcoded O_APPEND and
	 * ignored them, which meant a test of PSP_O_TRUNC was really testing this
	 * stub rather than the logger. */
	if ((flags & PSP_O_RDWR) == PSP_O_RDWR)
		host = O_RDWR;
	else if (flags & PSP_O_WRONLY)
		host = O_WRONLY;
	else
		host = O_RDONLY;

	if (flags & PSP_O_CREAT)
		host |= O_CREAT;
	if (flags & PSP_O_APPEND)
		host |= O_APPEND;
	if (flags & PSP_O_TRUNC)
		host |= O_TRUNC;
	if (flags & PSP_O_EXCL)
		host |= O_EXCL;

	return open(file, host, 0644);
}

int sceIoWrite(SceUID fd, const void *data, SceSize size)
{
	return (int)write(fd, data, size);
}

int sceIoRead(SceUID fd, void *data, SceSize size)
{
	return (int)read(fd, data, size);
}

/* The logger creates `RA/` and `RA/logs/` before opening: PSP_O_CREAT creates
 * the file, never the directory. Without this stub the test linked but there
 * would be no folder to write into. */
int sceIoMkdir(const char *dir, SceMode mode)
{
	(void)mode;
	return mkdir(dir, 0777);
}

int sceIoClose(SceUID fd)
{
	return close(fd);
}

/* Directory listing, so the DIAGNOSTIC path of ra_cheevos_load_file can be
 * tested: when the file does not open, the plugin lists the folder. It is
 * implemented for real with opendir/readdir instead of returning empty, because
 * an empty stub would make the test pass without checking anything. */
#define STUB_DIR_MAX 8
static DIR   *stub_dirs[STUB_DIR_MAX];
static int    stub_dir_used[STUB_DIR_MAX];

SceUID sceIoDopen(const char *dirname)
{
	int i;

	for (i = 0; i < STUB_DIR_MAX; i++) {
		if (stub_dir_used[i])
			continue;
		stub_dirs[i] = opendir(dirname);
		if (!stub_dirs[i])
			return -1;
		stub_dir_used[i] = 1;
		return i;
	}
	return -1;
}

int sceIoDread(SceUID fd, SceIoDirent *dir)
{
	struct dirent *e;

	if (fd < 0 || fd >= STUB_DIR_MAX || !stub_dir_used[fd])
		return -1;
	e = readdir(stub_dirs[fd]);
	if (!e)
		return 0;
	snprintf(dir->d_name, sizeof(dir->d_name), "%s", e->d_name);
	return 1;
}

int sceIoDclose(SceUID fd)
{
	if (fd < 0 || fd >= STUB_DIR_MAX || !stub_dir_used[fd])
		return -1;
	closedir(stub_dirs[fd]);
	stub_dir_used[fd] = 0;
	return 0;
}

/* --------------------------------------------------------- stubs for config.c
 *
 * config.c calls into watch, dump and ra_map. Those need PSP memory, so they are
 * replaced with recorders: the test asserts on WHAT config.c asked for, which is
 * exactly the contract that broke on hardware. */

#define STUB_MAX 16

typedef struct {
	u32 addr;
	u8  size;
	int notify;
	char label[32];
} stub_watch;

static stub_watch stub_watches[STUB_MAX];
static int stub_watch_count;
static stub_watch stub_rel[STUB_MAX];
static int stub_rel_count;
static u32 stub_dump_addr[STUB_MAX];
static int stub_dump_count;

static void record(stub_watch *dst, int *n, u32 addr, u8 size, const char *label,
		   int notify)
{
	if (*n >= STUB_MAX)
		return;
	dst[*n].addr = addr;
	dst[*n].size = size;
	dst[*n].notify = notify;
	snprintf(dst[*n].label, sizeof(dst[*n].label), "%s", label ? label : "");
	(*n)++;
}

int ra_watch_add(u32 addr, u8 size, const char *label, int notify)
{
	record(stub_watches, &stub_watch_count, addr, size, label, notify);
	return 1;
}

int ra_watch_add_relative(u32 offset, u8 size, const char *label, int notify)
{
	record(stub_rel, &stub_rel_count, offset, size, label, notify);
	return 1;
}

int ra_dump_queue(u32 addr, u32 size, const char *name)
{
	(void)size;
	(void)name;
	if (stub_dump_count < STUB_MAX)
		stub_dump_addr[stub_dump_count++] = addr;
	return 1;
}

/* cheevos.c is linked FOR REAL in this test, so there is no ra_cheevos_add
 * stub: what the config registers is checked through the achievement module
 * itself. More real wiring, less mock-up. */

/* The real mapping, kept as a literal so the test fails if config.c ever stops
 * routing watch_ra through it. See docs/devlog/03-address-mapping.md. */
u32 ra_map_to_psp(u32 ra_address)
{
	return ra_address + 0x08000000u;
}

static void stubs_reset(void)
{
	stub_watch_count = 0;
	stub_rel_count = 0;
	stub_dump_count = 0;
}

static int fails;

#define CHECK(cond)                                                       \
	do {                                                              \
		if (!(cond)) {                                            \
			printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
			fails++;                                          \
		}                                                         \
	} while (0)

/* Kept short on purpose: ra_log_set_device() rejects prefixes that do not
 * fit its internal buffer, the same way a real "ms0:/" prefix does. */
#define LOG_PREFIX "/tmp/ratest_"
/* The logger composes `<prefix>RA/logs/RA_PSP.LOG` -- the whole project lives
 * under `RA/` and the logs under `RA/logs/`. The test has to look where the
 * logger writes, not where it used to write. */
#define LOG_FILE   LOG_PREFIX "RA/logs/RA_PSP.LOG"

static void test_parse_u32(void)
{
	u32 v;

	CHECK(ra_parse_u32("0x08804000", &v) && v == 0x08804000u);
	CHECK(ra_parse_u32("0XFF", &v) && v == 0xFFu);
	CHECK(ra_parse_u32("250", &v) && v == 250u);
	CHECK(ra_parse_u32("   4  ", &v) && v == 4u);
	CHECK(ra_parse_u32("0", &v) && v == 0u);
	CHECK(!ra_parse_u32("abc", &v));
	CHECK(!ra_parse_u32("", &v));
}

static void test_strings(void)
{
	char b[32];

	CHECK(ra_strlen("abc") == 3);
	CHECK(ra_strlen(NULL) == 0);

	CHECK(ra_strlcpy(b, "abcdef", 4) == 3 && strcmp(b, "abc") == 0);
	CHECK(ra_strlcpy(b, "hi", sizeof(b)) == 2 && strcmp(b, "hi") == 0);
	CHECK(ra_strlcpy(b, NULL, sizeof(b)) == 0 && b[0] == '\0');

	CHECK(ra_strcmp("a", "a") == 0);
	CHECK(ra_strcmp("a", "b") != 0);
	CHECK(ra_strncasecmp("ON", "on", 3) == 0);
	CHECK(ra_strncasecmp("off", "on", 3) != 0);

	/* String building without snprintf, used by the mailbox lines. */
	b[0] = '\0';
	CHECK(ra_append_str(b, sizeof(b), "TEST ") == 5);
	CHECK(ra_append_u32(b, sizeof(b), 7) == 6);
	CHECK(ra_append_str(b, sizeof(b), " t=") == 9);
	CHECK(ra_append_u32(b, sizeof(b), 123456) == 15);
	CHECK(strcmp(b, "TEST 7 t=123456") == 0);

	b[0] = '\0';
	CHECK(ra_append_u32(b, sizeof(b), 0) == 1 && strcmp(b, "0") == 0);
	b[0] = '\0';
	CHECK(ra_append_u32(b, sizeof(b), 4294967295u) == 10);
	CHECK(strcmp(b, "4294967295") == 0);

	/* Truncates instead of overflowing, and never grows past the buffer. */
	{
		char small[8];
		small[0] = '\0';
		ra_append_str(small, sizeof(small), "abcdefghijkl");
		CHECK(strlen(small) == sizeof(small) - 1);
		CHECK(ra_append_str(small, sizeof(small), "more") == sizeof(small) - 1);
		CHECK(strlen(small) == sizeof(small) - 1);
		CHECK(ra_append_u32(small, sizeof(small), 99) == sizeof(small) - 1);
	}

	CHECK(ra_sibling_path("ms0:/SEPLUGINS/ra_psp.prx", "RA_PSP.TXT", b, sizeof(b)));
	CHECK(strcmp(b, "ms0:/SEPLUGINS/RA_PSP.TXT") == 0);
	CHECK(!ra_sibling_path("no_slash_here", "X", b, sizeof(b)));

	/*
	 * The device prefix, which is how the mailbox finds its directory.
	 *
	 * This is here because deriving it from the log's PARENT broke silently: the
	 * log moved to <dev>/RA/logs/ and the mailbox followed it to
	 * <dev>/RA/logs/RA/, where the Vita side does not look. The prefix does not
	 * care how deep the log sits.
	 */
	CHECK(ra_device_prefix("ms0:/RA/logs/RA_PSP.LOG", b, sizeof(b)));
	CHECK(strcmp(b, "ms0:/") == 0);
	CHECK(ra_append_str(b, sizeof(b), "RA") && strcmp(b, "ms0:/RA") == 0);
	CHECK(ra_device_prefix("ef0:/RA/RA_PSP.LOG", b, sizeof(b)));
	CHECK(strcmp(b, "ef0:/") == 0);
	/* No '/' after the ':' is still a valid device prefix. */
	CHECK(ra_device_prefix("ms0:RA/x.log", b, sizeof(b)));
	CHECK(strcmp(b, "ms0:") == 0);
	CHECK(!ra_device_prefix("no_colon_here/x.log", b, sizeof(b)));
	CHECK(b[0] == '\0');
	{
		char tiny[4];
		CHECK(!ra_device_prefix("ms0:/RA/x.log", tiny, sizeof(tiny)));
		CHECK(tiny[0] == '\0');
	}
}

static void test_formatter(void)
{
	FILE *f;
	char line[256];

	unlink(LOG_FILE);
	CHECK(ra_log_set_device(LOG_PREFIX));
	CHECK(!ra_log_set_device("/this/prefix/is/far/too/long/to/fit"));
	CHECK(ra_log_open());

	/* The exact shapes used by the plugin's log lines. */
	/* Uses the RA_PRIX32 / RA_PRIu32 macros so the test exercises the same
	 * format-string shape the plugin uses, not a host-only variant. */
	{
		u32 addr = 0x08804000u, val = 250u, small = 0xAu, mid = 0xABCu, zero = 0u;
		ra_log_printf("addr=0x%08" RA_PRIX32 " val=%" RA_PRIu32
			      " neg=%d s=%s c=%c pct=%%\n",
			      addr, val, -7, "hola", 'K');
		ra_log_printf("w3=[%03" RA_PRIX32 "] nopad=[%" RA_PRIX32
			      "] zero=[%08" RA_PRIX32 "]\n", small, mid, zero);
	}
	ra_log_flush();

	f = fopen(LOG_FILE, "r");
	CHECK(f != NULL);
	if (f == NULL)
		return;

	CHECK(fgets(line, sizeof(line), f) != NULL);
	CHECK(strcmp(line, "addr=0x08804000 val=250 neg=-7 s=hola c=K pct=%\n") == 0);

	CHECK(fgets(line, sizeof(line), f) != NULL);
	CHECK(strcmp(line, "w3=[00A] nopad=[ABC] zero=[00000000]\n") == 0);

	fclose(f);
	unlink(LOG_FILE);
}

/*
 * The regression this file exists for.
 *
 * ra_config_load() used to read the file into a fixed 2 KB buffer and parse that,
 * so every directive past byte 2047 was dropped without a word in the log. On
 * hardware, with a 4581-byte per-game config, report_budget took effect and the
 * three watches and the scan range did not: the run looked like a plain default
 * run, and it cost a full hardware round to notice.
 *
 * So the test writes a config whose interesting directives are DELIBERATELY past
 * the old cutoff, and asserts they all took effect.
 */
/* ra_config_load() looks for the config NEXT TO the plugin (ra_sibling_path
 * cuts at the last '/'), so the fixture needs a directory of its own. */
#define CFG_DIR    "/tmp/ra_psp_hosttest"
#define CFG_PLUGIN CFG_DIR "/ra_psp.prx"
#define CFG_PATH   CFG_DIR "/RA_PSP.TXT"

static void test_config_past_the_old_cutoff(void)
{
	ra_config cfg;
	FILE *f;
	int i;

	stubs_reset();
	mkdir(CFG_DIR, 0777);
	ra_config_set_plugin_path(CFG_PLUGIN);

	f = fopen(CFG_PATH, "w");
	CHECK(f != NULL);
	if (f == NULL)
		return;

	/* Directives that used to fit. */
	fprintf(f, "report_budget 1000\n");
	fprintf(f, "watch_rel 0x0 4 control\n");

	/* Padding: comments only, pushing what follows well past byte 2047. */
	for (i = 0; i < 60; i++)
		fprintf(f, "# padding line %02d, here to move the real directives"
			   " past the old 2047-byte cutoff\n", i);

	/* Directives that used to be silently dropped. */
	fprintf(f, "watch 0x0938CB20 4 cand_counter\n");
	fprintf(f, "watch_ra 0x01342DA0 4 from_ra notify\n");
	fprintf(f, "scan 0x0938C000 0x0938E000 0\n");
	fprintf(f, "scan_bulk_span 4096\n");
	fprintf(f, "dump 0x08A00000 0x1000 heap1\n");
	fprintf(f, "heartbeat_ms 15000\n");
	/* No trailing newline on the last line: it is still a line. */
	fprintf(f, "interval_ms 100");
	fclose(f);

	/* Confirm the fixture really does straddle the old limit, otherwise the
	 * test would pass for the wrong reason. */
	f = fopen(CFG_PATH, "r");
	CHECK(f != NULL);
	if (f != NULL) {
		long size;
		fseek(f, 0, SEEK_END);
		size = ftell(f);
		fclose(f);
		CHECK(size > 2048);
	}

	ra_config_defaults(&cfg);
	CHECK(ra_log_set_device(LOG_PREFIX) == 1);
	CHECK(ra_config_load(&cfg) == 1);

	/* Before the cutoff: these always worked. */
	CHECK(cfg.report_budget == 1000);
	CHECK(stub_rel_count == 1);
	CHECK(stub_rel[0].addr == 0x0u);
	CHECK(strcmp(stub_rel[0].label, "control") == 0);

	/* After the cutoff: these are the regression. */
	CHECK(stub_watch_count == 2);
	CHECK(stub_watches[0].addr == 0x0938CB20u);
	CHECK(stub_watches[0].size == 4);
	CHECK(strcmp(stub_watches[0].label, "cand_counter") == 0);

	/* watch_ra must arrive already converted: 0x01342DA0 + 0x08000000. */
	CHECK(stub_watches[1].addr == 0x09342DA0u);
	CHECK(strcmp(stub_watches[1].label, "from_ra") == 0);

	/* The 4th `notify` token arrives, and its absence does not enable it by accident. */
	CHECK(stub_watches[1].notify == 1);
	CHECK(stub_watches[0].notify == 0);
	CHECK(stub_rel[0].notify == 0);

	CHECK(cfg.explicit_scan == 1);
	CHECK(cfg.scan_start == 0x0938C000u);
	CHECK(cfg.scan_end == 0x0938E000u);
	CHECK(cfg.scan_stride == 0u); /* 0 = finest stride that fits */
	CHECK(cfg.scan_bulk_span == 4096u);
	CHECK(stub_dump_count == 1);
	CHECK(stub_dump_addr[0] == 0x08A00000u);
	CHECK(cfg.heartbeat_ms == 15000u);

	/* The final line, which has no newline after it. */
	CHECK(cfg.poll_interval_ms == 100u);

	unlink(CFG_PATH);
	unlink(LOG_FILE);
}

/* An over-long line must be refused outright, not applied truncated: a cut
 * `watch` line would name a different address than the one written down. */
static void test_config_overlong_line_is_refused(void)
{
	ra_config cfg;
	FILE *f;
	int i;

	stubs_reset();
	mkdir(CFG_DIR, 0777);
	ra_config_set_plugin_path(CFG_PLUGIN);

	f = fopen(CFG_PATH, "w");
	CHECK(f != NULL);
	if (f == NULL)
		return;
	/* Deliberately exceeding RA_CONFIG_LINE. The number is derived from the limit
	 * rather than written by hand: when the limit went from 200 to 512 to make
	 * room for MemAddr definitions, a fixed 250 stopped being a long line and this
	 * test started checking the opposite of what it claims. */
	fputs("watch 0x08800000 4 ", f);
	for (i = 0; i < RA_CONFIG_LINE + 50; i++)
		fputc('x', f);
	fputs("\nwatch 0x08900000 4 after\n", f);
	fclose(f);

	ra_config_defaults(&cfg);
	CHECK(ra_log_set_device(LOG_PREFIX) == 1);
	CHECK(ra_config_load(&cfg) == 1);

	/* Only the second watch survives, and parsing continues past the bad line. */
	CHECK(stub_watch_count == 1);
	CHECK(stub_watches[0].addr == 0x08900000u);
	CHECK(strcmp(stub_watches[0].label, "after") == 0);

	unlink(CFG_PATH);
	unlink(LOG_FILE);
}

/*
 * log_reset must empty the file on the FIRST physical write, not when it is
 * called -- otherwise it would either delete the banner it is supposed to keep,
 * or (if it truncated on every flush) throw away everything but the last 4 KB.
 * Both failures are silent and only visible on hardware.
 */
static void test_log_reset(void)
{
	FILE *f;
	char line[256];

	/* Session 1: plain append behaviour. */
	unlink(LOG_FILE);
	CHECK(ra_log_set_device(LOG_PREFIX) == 1);
	ra_log_write("SESSION-ONE\n");
	ra_log_flush();

	/* Session 2 with reset off: session 1 must still be there. */
	ra_log_set_reset(0);
	ra_log_write("SESSION-TWO\n");
	ra_log_flush();

	f = fopen(LOG_FILE, "r");
	CHECK(f != NULL);
	if (f != NULL) {
		CHECK(fgets(line, sizeof(line), f) && strcmp(line, "SESSION-ONE\n") == 0);
		CHECK(fgets(line, sizeof(line), f) && strcmp(line, "SESSION-TWO\n") == 0);
		fclose(f);
	}

	/* Session 3 with reset on: the banner written BEFORE the first flush must
	 * survive, and everything older must be gone. */
	ra_log_set_reset(1);
	ra_log_write("BANNER-THREE\n");
	ra_log_flush();
	/* And a second flush in the same session must APPEND, not truncate again. */
	ra_log_write("MORE-THREE\n");
	ra_log_flush();

	f = fopen(LOG_FILE, "r");
	CHECK(f != NULL);
	if (f != NULL) {
		CHECK(fgets(line, sizeof(line), f) && strcmp(line, "BANNER-THREE\n") == 0);
		CHECK(fgets(line, sizeof(line), f) && strcmp(line, "MORE-THREE\n") == 0);
		CHECK(fgets(line, sizeof(line), f) == NULL); /* nothing else survived */
		fclose(f);
	}

	unlink(LOG_FILE);
}

/* ------------------------------------------------------------------ notify */
/*
 * This is the piece that decides what the player sees, and the only one in the
 * project with a timer. Not having it under test is exactly how the bug the
 * hardware run exposed got in: a global clock let the noisiest watch kill the
 * rarest ones. test_notify_real_death() reproduces that sequence with the
 * literal numbers from the console log.
 */

#define NSENT_MAX 32
static char nsent[NSENT_MAX][RA_NOTIFY_LINE_SIZE];
static int  nsent_count;
static int  nsend_fails; /* > 0: the sender pretends to be broken */

static int notify_stub(const char *line)
{
	if (nsend_fails > 0) {
		nsend_fails--;
		return 0;
	}
	if (nsent_count < NSENT_MAX)
		ra_strlcpy(nsent[nsent_count], line, RA_NOTIFY_LINE_SIZE);
	nsent_count++;
	return 1;
}

static void notify_reset(u32 min_ms, u32 gap_ms, u32 budget)
{
	nsent_count = 0;
	nsend_fails = 0;
	memset(nsent, 0, sizeof(nsent));
	ra_notify_init(min_ms, gap_ms, budget);
	ra_notify_set_sender(notify_stub);
}

static void test_notify_basico(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	/* Nothing pending: pumping does not invent banners. */
	ra_notify_pump(0);
	CHECK(nsent_count == 0);

	/* A label's first event goes out on the first pump. Queueing and sending
	 * are separate steps: the event alone does not send. */
	ra_notify_event(1000, "health", 28, 26);
	CHECK(nsent_count == 0);
	CHECK(ra_notify_pending() == 1);
	ra_notify_pump(1000);
	CHECK(nsent_count == 1);
	CHECK(strcmp(nsent[0], "health 28 -> 26") == 0);
	CHECK(ra_notify_pending() == 0);
	CHECK(ra_notify_sent() == 1);
}

static void test_notify_ventana_por_etiqueta(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	ra_notify_event(1000, "health", 28, 26);
	ra_notify_pump(1000);
	CHECK(nsent_count == 1);

	/* Inside ITS label's window: it is kept, not lost. */
	ra_notify_event(2000, "health", 26, 24);
	ra_notify_pump(2000);
	CHECK(nsent_count == 1);
	CHECK(ra_notify_pending() == 1);

	/* And it goes out on its own as soon as the window opens. This is what the
	 * global-clock version did not do: there the drop was final. */
	ra_notify_pump(4000);
	CHECK(nsent_count == 2);
	CHECK(strcmp(nsent[1], "health 26 -> 24") == 0);
	CHECK(ra_notify_lost() == 0);
}

static void test_notify_fusion(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	ra_notify_event(1000, "health", 28, 26);
	ra_notify_pump(1000);

	/* Three hits in a row while the window is closed merge into one, keeping
	 * the ORIGINAL old value: where it came from, not the last step. */
	ra_notify_event(1500, "health", 26, 24);
	ra_notify_event(2000, "health", 24, 22);
	ra_notify_event(2500, "health", 22, 20);
	CHECK(ra_notify_merged() == 2);
	CHECK(ra_notify_pending() == 1);

	ra_notify_pump(4500);
	CHECK(nsent_count == 2);
	CHECK(strcmp(nsent[1], "health 26 -> 20") == 0);
}

static void test_notify_fusion_nula(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	/* There and back to the same value: there is nothing to announce, and a
	 * "health 28 -> 28" banner would be noise. */
	ra_notify_event(1000, "health", 28, 26);
	ra_notify_event(1100, "health", 26, 28);
	CHECK(ra_notify_pending() == 0);
	CHECK(ra_notify_lost() == 1);

	ra_notify_pump(9000);
	CHECK(nsent_count == 0);
}

static void test_notify_real_death(void)
{
	/*
	 * The literal sequence from RA_PSP.LOG, the 22-Aug Mega Man run:
	 *
	 *   t=93632 health         2 -> 0
	 *   t=93632 player_status  1 -> 3     (death)
	 *   t=98200 health         0 -> 28
	 *   t=98200 lives          2 -> 1
	 *   t=98200 player_status  3 -> 1     (respawn)
	 *
	 * With the global clock ONE of the five made it out (health 2 -> 0) and the
	 * other four were lost forever, the death among them. Here none is lost: all
	 * five have to end up on screen.
	 */
	notify_reset(3000, 800, 0xFFFFFFFFu);

	ra_notify_event(93632, "health", 2, 0);
	ra_notify_event(93632, "player_status", 1, 3);
	ra_notify_pump(93632);
	ra_notify_pump(94500); /* past the global gap */
	CHECK(nsent_count == 2);
	CHECK(ra_notify_lost() == 0);

	ra_notify_event(98200, "health", 0, 28);
	ra_notify_event(98200, "lives", 2, 1);
	ra_notify_event(98200, "player_status", 3, 1);
	ra_notify_pump(98200);
	ra_notify_pump(99100);
	ra_notify_pump(100000);
	CHECK(nsent_count == 5);
	CHECK(ra_notify_lost() == 0);
	CHECK(ra_notify_pending() == 0);

	/* And what matters: the death and the lost life ARE there, not just the
	 * noisy counter. The check is by content because the order within a burst
	 * depends on who has been waiting longest. */
	{
		int i, muerte = 0, vidas = 0, revive = 0;

		for (i = 0; i < nsent_count; i++) {
			if (strcmp(nsent[i], "player_status 1 -> 3") == 0) muerte++;
			if (strcmp(nsent[i], "lives 2 -> 1") == 0)         vidas++;
			if (strcmp(nsent[i], "player_status 3 -> 1") == 0) revive++;
		}
		CHECK(muerte == 1);
		CHECK(vidas == 1);
		CHECK(revive == 1);
	}
}

static void test_notify_ruidosa_no_mata_a_la_rara(void)
{
	int i, raras = 0;
	u32 t;

	/* health changes every 250 ms for 30 s -- a busy run. stage_id changes
	 * exactly once, in the middle of the storm. It has to come out anyway. */
	notify_reset(3000, 800, 0xFFFFFFFFu);

	for (t = 1000; t <= 31000; t += 250) {
		ra_notify_event(t, "health", 100 - (t / 250), 99 - (t / 250));
		if (t == 15000)
			ra_notify_event(t, "stage_id", 34, 1);
		ra_notify_pump(t);
	}

	for (i = 0; i < nsent_count; i++) {
		if (strcmp(nsent[i], "stage_id 34 -> 1") == 0)
			raras++;
	}
	CHECK(raras == 1);

	/* And health was limited to its own window: 30 s at 3 s per banner is 11
	 * at most, not the 120 changes there were. */
	CHECK(nsent_count <= 13);
	CHECK(ra_notify_merged() > 100);
}

static void test_notify_hueco_global(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	/* Two different labels at the same instant: both have their window open,
	 * but the global gap keeps them from overlapping. One per pump. */
	ra_notify_event(1000, "health", 28, 26);
	ra_notify_event(1000, "lives", 2, 1);
	ra_notify_pump(1000);
	CHECK(nsent_count == 1);
	ra_notify_pump(1100);          /* still inside the gap */
	CHECK(nsent_count == 1);
	ra_notify_pump(1900);          /* past the gap */
	CHECK(nsent_count == 2);
}

static void test_notify_presupuesto(void)
{
	notify_reset(3000, 800, 2);

	ra_notify_event(1000, "a", 0, 1);
	ra_notify_pump(1000);
	ra_notify_event(2000, "b", 0, 1);
	ra_notify_pump(2000);
	CHECK(nsent_count == 2);
	CHECK(ra_notify_budget_left() == 0);

	/* Spent: new events are counted as lost and are NOT queued. Queueing them
	 * would only build a queue that can no longer drain. */
	ra_notify_event(3000, "c", 0, 1);
	ra_notify_pump(9000);
	CHECK(nsent_count == 2);
	CHECK(ra_notify_lost() == 1);
	CHECK(ra_notify_pending() == 0);
}

static void test_notify_reintento(void)
{
	notify_reset(3000, 800, 0xFFFFFFFFu);

	/* The mailbox fails once. The event is NOT lost: it stays pending and goes
	 * out on the next attempt. A write failure must not cost a notice. */
	nsend_fails = 1;
	ra_notify_event(1000, "health", 28, 26);
	ra_notify_pump(1000);
	CHECK(nsent_count == 0);
	CHECK(ra_notify_failed() == 1);
	CHECK(ra_notify_pending() == 1);

	/* And the retry respects the gap, so a broken sender does not retry on
	 * every poll. */
	ra_notify_pump(1100);
	CHECK(nsent_count == 0);
	ra_notify_pump(2000);
	CHECK(nsent_count == 1);
	CHECK(strcmp(nsent[0], "health 28 -> 26") == 0);
}

static void test_notify_sin_emisor(void)
{
	/* ra_notify_init leaves the sender as it was, so it has to be removed by
	 * hand: that is what happens when the mailbox does not open. Events pile up
	 * but nothing blows up. */
	notify_reset(3000, 800, 0xFFFFFFFFu);
	ra_notify_set_sender(0);
	ra_notify_event(1000, "health", 28, 26);
	ra_notify_pump(1000);
	CHECK(nsent_count == 0);
	CHECK(ra_notify_pending() == 1);
	ra_notify_set_sender(notify_stub);
}

static void test_notify_ranuras_agotadas(void)
{
	char name[8];
	int i;

	notify_reset(3000, 800, 0xFFFFFFFFu);

	/* More distinct labels than slots. The ones that do not fit are counted as
	 * lost instead of writing past the array. */
	for (i = 0; i < RA_NOTIFY_MAX_LABELS + 3; i++) {
		name[0] = 'w';
		name[1] = (char)('a' + i);
		name[2] = '\0';
		ra_notify_event(1000, name, 0, 1);
	}
	CHECK(ra_notify_pending() == RA_NOTIFY_MAX_LABELS);
	CHECK(ra_notify_lost() == 3);
}

static void test_notify_reloj_da_la_vuelta(void)
{
	/*
	 * elapsed_ms() wraps every ~71 minutes, and its REAL values have to be used
	 * or the test proves nothing. The arithmetic: the microsecond subtraction is
	 * u32, so it returns to zero at 2^32 us = 4,294,967,296 us = 4,294,967 ms.
	 * That is, elapsed_ms walks 0 .. ~4294967 and jumps to 0; it never comes near
	 * 0xFFFFFFFF. An early version of this test used 0xFFFFF000 and passed with
	 * signed AND unsigned subtraction, i.e. it checked nothing.
	 *
	 * With unsigned subtraction, after the wrap every window looks open and the
	 * notice goes out. With signed subtraction the difference comes out negative
	 * and EVERY label would be frozen until the clock got back to the previous
	 * value: 71 minutes without a single banner.
	 */
	notify_reset(3000, 800, 0xFFFFFFFFu);

	ra_notify_event(4294000u, "health", 28, 26);  /* just before the wrap */
	ra_notify_pump(4294000u);
	CHECK(nsent_count == 1);

	ra_notify_event(100u, "health", 26, 24);      /* on the other side already */
	ra_notify_pump(100u);
	CHECK(nsent_count == 2);
	CHECK(strcmp(nsent[1], "health 26 -> 24") == 0);
}

/* ------------------------------------------------------------------ rc_shim */
/*
 * The ctype table is THE test that was missing.
 *
 * In the viability test it was left all zeros to measure the link. The link
 * closed perfectly with 0 unresolved symbols, and rcheevos' parser would have
 * been completely broken: isdigit() always false, no achievement definition
 * would parse. A clean link says absolutely nothing about this.
 *
 * The oracle is the host's <ctype.h>, which is glibc and therefore an
 * implementation INDEPENDENT of ours. The PSP SDK ships no ctype.h of its own
 * (checked), so on the host there is no possible circularity: our table is
 * compared against another implementation of the same C99 rules.
 */
#define T_U 0001
#define T_L 0002
#define T_N 0004
#define T_S 0010
#define T_P 0020
#define T_C 0040
#define T_X 0100
#define T_B 0200

static void test_ctype_table(void)
{
	const char *t;
	int c, mismatches = 0;

	ra_rc_shim_init();
	t = ra_rc_ctype_table();

	/* Slot 0 is the EOF cell and newlib leaves it zero. */
	CHECK(t[0] == 0);

	/* newlib indexes as (_ctype_ + 1)[c], so character c is at t[c+1]. */
	for (c = 0; c < 256; c++) {
		int f = t[c + 1];

		if (!!(f & T_N) != !!isdigit(c))  mismatches++;
		if (!!(f & T_S) != !!isspace(c))  mismatches++;
		if (!!(f & T_U) != !!isupper(c))  mismatches++;
		if (!!(f & T_L) != !!islower(c))  mismatches++;
		if (!!(f & T_C) != !!iscntrl(c))  mismatches++;
		if (!!(f & T_P) != !!ispunct(c))  mismatches++;
		if (!!(f & T_B) != !!isblank(c))  mismatches++;
		/* newlib's isxdigit is (_X | _N), so the union is compared. */
		if (!!(f & (T_X | T_N)) != !!isxdigit(c)) mismatches++;
	}
	CHECK(mismatches == 0);
	if (mismatches)
		printf("  (the ctype table differs from <ctype.h> in %d cases)\n", mismatches);

	/* And newlib's compound macros, which derive from these bits. */
	CHECK((t['A' + 1] & (T_U | T_L)) == T_U);
	CHECK((t['a' + 1] & (T_U | T_L)) == T_L);
	CHECK((t['7' + 1] & T_N) != 0);
	CHECK((t['f' + 1] & T_X) != 0);
	CHECK((t['g' + 1] & T_X) == 0);
}

static void test_arena(void)
{
	void *a, *b;
	unsigned before;

	ra_rc_shim_init();
	CHECK(ra_rc_arena_used() == 0);
	CHECK(ra_rc_arena_failed() == 0);

	a = ra_rc_alloc(1);
	CHECK(a != NULL);
	/* Aligned to 8: MIPS does not forgive a misaligned access, and
	 * rc_memref_t carries 64-bit fields. */
	CHECK(((unsigned long)a % 8) == 0);
	CHECK(ra_rc_arena_used() == 8);

	b = ra_rc_alloc(9);
	CHECK(b != NULL);
	CHECK(((unsigned long)b % 8) == 0);
	CHECK(b != a);
	CHECK(ra_rc_arena_used() == 24);   /* 8 + 16 */

	/* calloc pone a cero de verdad. */
	{
		unsigned char *z = (unsigned char *)ra_rc_calloc(32, 1);
		int i, nonzero = 0;
		CHECK(z != NULL);
		for (i = 0; i < 32; i++) if (z[i]) nonzero++;
		CHECK(nonzero == 0);
	}

	/* calloc's product overflow: it must not return a small block believing it
	 * is enormous.
	 *
	 * The operands are derived from sizeof(size_t) on purpose. The first version
	 * used 0x10000000 * 0x100, which overflows the PSP's 32 bits but NOT the
	 * host's 64: there the product is just a large number, the arena rejects it
	 * by size, and the test passed without ever reaching the overflow check. A
	 * mutation test gave it away -- removing the check broke nothing. With
	 * (1 << (bits-1)) * 4 the product is exactly 0 at any width, which is the
	 * dangerous case: allocating 0 and believing it is gigabytes. */
	before = ra_rc_arena_failed();
	{
		size_t half = (size_t)1 << (sizeof(size_t) * 8 - 1);
		CHECK(ra_rc_calloc(half, 4) == NULL);
	}
	CHECK(ra_rc_arena_failed() == before + 1);

	/* realloc preserves the contents. */
	{
		char *p = (char *)ra_rc_alloc(16);
		char *q;
		ra_strlcpy(p, "0xH00ae7676", 16);
		q = (char *)ra_rc_realloc(p, 64);
		CHECK(q != NULL);
		CHECK(strcmp(q, "0xH00ae7676") == 0);
	}

	/* Exhaust it: it is refused cleanly and counted, not overflowed. */
	before = ra_rc_arena_failed();
	CHECK(ra_rc_alloc(ra_rc_arena_size()) == NULL);
	CHECK(ra_rc_arena_failed() == before + 1);
	/* And it stays usable after a refusal. */
	CHECK(ra_rc_alloc(8) != NULL);
}

static void test_fmod(void)
{
	/* The viability test's version cast to long and broke on large values;
	 * these cases are exactly the ones that catch that. */
	CHECK(ra_rc_fmod(10.0, 3.0) == 1.0);
	CHECK(ra_rc_fmod(9.0, 3.0) == 0.0);
	CHECK(ra_rc_fmod(2.0, 5.0) == 2.0);
	CHECK(ra_rc_fmod(-10.0, 3.0) == -1.0);
	CHECK(ra_rc_fmod(10.0, -3.0) == 1.0);
	CHECK(ra_rc_fmod(5.0, 0.0) == 0.0);
	/* Beyond what fits in a 32-bit long, which is where the viability test's
	 * version broke. The ceiling is 2^53 (~9.0e15): above that a double cannot
	 * represent "+7", and the thing that would be wrong is the test. Hence
	 * 1.0e15 and not 1.0e18. */
	CHECK(ra_rc_fmod(1.0e15, 1.0e6) == 0.0);
	CHECK(ra_rc_fmod(1.0e15 + 7.0, 1.0e6) == 7.0);
	CHECK(ra_rc_fmod(4294967296.0, 10.0) == 6.0);   /* 2^32, justo pasado u32 */
}

static unsigned char fake_mem[0x01000000];

int ra_mem_read_value(u32 addr, u8 size, u32 *out)
{
	/* cheevos.c passes addresses ALREADY translated by ra_map_to_psp(), so
	 * here the translation has to be undone to index the array. That the test
	 * has to do it is the sign that the translation really happened. */
	u32 ra;

	if (addr < 0x08000000u)
		return 0;
	ra = addr - 0x08000000u;
	if (ra + size > sizeof(fake_mem))
		return 0;
	*out = 0;
	memcpy(out, fake_mem + ra, size);
	return 1;
}

static u32  unlocked_id;
static char unlocked_title[64];
static int  unlock_calls;

static void unlock_recorder(u32 id, const char *title)
{
	unlocked_id = id;
	snprintf(unlocked_title, sizeof(unlocked_title), "%s", title ? title : "");
	unlock_calls++;
}

/*
 * The defaults that decide what the SCREEN does.
 *
 * mailbox_test_ms shipped at 15000 -- Spike B's heartbeat -- long after the
 * channel had been measured, so a stock install put a `TEST n` banner over the
 * game every 15 seconds and hid the unlock it shared the screen with. Every
 * experiment config written after Spike B turned it off by hand, which was the
 * tell nobody read.
 *
 * A default that costs the player's screen is worth pinning down.
 */
static void test_defaults_that_reach_the_screen(void)
{
	ra_config cfg;

	printf("\nthe defaults that reach the screen:\n");
	ra_config_defaults(&cfg);

	/* Off: it writes to the memory stick, and that must not start by surprise. */
	CHECK(cfg.mailbox == 0);

	/* Off: instrumentation, not a feature. */
	CHECK(cfg.mailbox_test_ms == 0);

	/* And the brakes on the banners, which are what stop a burst of counters
	 * from becoming a hundred notifications in a row. */
	CHECK(cfg.notify_min_ms > 0);
	CHECK(cfg.notify_gap_ms > 0);
	CHECK(cfg.notify_budget > 0);
}

static void test_config_cheevo(void)
{
	ra_config cfg;
	FILE *f;
	int k;

	stubs_reset();
	mkdir(CFG_DIR, 0777);
	ra_config_set_plugin_path(CFG_PLUGIN);
	ra_config_defaults(&cfg);

	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;
	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);

	f = fopen(CFG_PATH, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs("cheevo 7 0xH00ae7676=1_0xH00af67f4=3 Die on Cut Man\n", f);
	fputs("cheevo 8 0xH00af6af8=28 Full health\n", f);
	fputs("cheevo 9\n", f);                    /* no definition -> rejected */
	fputs("cheevo xyz 0xH1=1 Bad id\n", f);    /* non-numeric id -> rejected */
	fclose(f);

	CHECK(ra_log_set_device(LOG_PREFIX) == 1);
	CHECK(ra_config_load(&cfg) == 1);

	/* The two good ones go in, the two bad ones do not. */
	CHECK(ra_cheevos_count() == 2);

	/* And they arrived INTACT: had the parser cut the definition at a space,
	 * or mixed title and memaddr, rcheevos would not parse it. */
	CHECK(ra_cheevos_parse_all() == 2);

	/* The title contains spaces and is the rest of the line: checked by firing
	 * the achievement and looking at what text reaches the notice. */
	fake_mem[0x00ae7676] = 34;
	fake_mem[0x00af67f4] = 1;
	for (k = 0; k < 3; k++) ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	fake_mem[0x00ae7676] = 1;
	fake_mem[0x00af67f4] = 3;
	for (k = 0; k < 3; k++) ra_cheevos_poll();
	CHECK(unlock_calls == 1);
	CHECK(unlocked_id == 7);
	CHECK(strcmp(unlocked_title, "Die on Cut Man") == 0);

	unlink(CFG_PATH);
	unlink(LOG_FILE);
}

/* ---------------------------------------------- achievements end to end */
/*
 * This is the test that covers what the achievement layer really does: a
 * definition in RetroAchievements' MemAddr syntax, parsed by rcheevos, evaluated
 * against memory, firing once and only once.
 *
 * cheevos.c reads memory through ra_mem_read_value(), which on the PSP validates
 * ranges and on the host is replaced by this array. That way the test exercises
 * cheevos.c's real code -- the RA -> PSP address translation included -- and not
 * a mock-up of it.
 */
static void test_cheevo_end_to_end(void)
{
	int i;

	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;
	unlocked_id = 0;
	unlocked_title[0] = '\0';

	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);

	/* Both addresses are verified on hardware:
	 *   0x00ae7676 stage_id       (01 = Cut Man New Style)
	 *   0x00af67f4 player_status  (03 = Dead)
	 * "die on Cut Man's stage". */
	CHECK(ra_cheevos_add(1, "Die on Cut Man",
			     "0xH00ae7676=1_0xH00af67f4=3") == 1);
	/* A malformed definition is accepted when registered and rejected when
	 * parsed, with its error code in the log. That it gets this far is
	 * deliberate: the config knows nothing of MemAddr syntax, rcheevos does. */
	CHECK(ra_cheevos_add(2, "Basura", "this is not a definition") == 1);
	/* And an empty one does not even get past registration. */
	CHECK(ra_cheevos_add(3, "Vacia", "") == 0);

	CHECK(ra_cheevos_count() == 2);
	CHECK(ra_cheevos_parse_all() == 1);   /* only the good one stays active */
	CHECK(ra_cheevos_active() == 1);

	/* Initial state: in the menu, alive. It does not fire. */
	fake_mem[0x00ae7676] = 34;
	fake_mem[0x00af67f4] = 1;
	for (i = 0; i < 3; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* On the stage, alive. Still does not fire: the death condition is missing. */
	fake_mem[0x00ae7676] = 1;
	for (i = 0; i < 3; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* Dies on the stage. Fires. */
	fake_mem[0x00af67f4] = 3;
	ra_cheevos_poll();
	CHECK(unlock_calls == 1);
	CHECK(unlocked_id == 1);
	CHECK(strcmp(unlocked_title, "Die on Cut Man") == 0);
	CHECK(ra_cheevos_unlocked() == 1);
	CHECK(ra_cheevos_active() == 0);

	/* And it does NOT fire again even though the condition still holds. An
	 * achievement unlocks once; if this failed, the player would get a banner
	 * every 250 ms while the state did not change. */
	for (i = 0; i < 20; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 1);
}

static void test_cheevo_no_dispara_al_arrancar(void)
{
	int i;

	/*
	 * The case that justifies using rc_evaluate_trigger and not rc_test_trigger.
	 *
	 * If the condition is ALREADY true when the achievement is activated, it must
	 * not unlock: rcheevos requires it to be false at least once first (the
	 * WAITING state). With rc_test_trigger, which only says "it is true now",
	 * starting the plugin mid-stage with the player dead would hand out the
	 * achievement.
	 */
	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;

	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);
	CHECK(ra_cheevos_add(1, "No regalado", "0xH00ae7676=1_0xH00af67f4=3") == 1);
	CHECK(ra_cheevos_parse_all() == 1);

	/* The condition is true from the very first poll. */
	fake_mem[0x00ae7676] = 1;
	fake_mem[0x00af67f4] = 3;
	for (i = 0; i < 10; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* It becomes false... */
	fake_mem[0x00af67f4] = 1;
	ra_cheevos_poll();
	CHECK(unlock_calls == 0);
	/* ...and now, on becoming true again, it fires. */
	fake_mem[0x00af67f4] = 3;
	ra_cheevos_poll();
	CHECK(unlock_calls == 1);
}

/*
 * The definitions SHIPPED in docs/devlog/configs/achievements.txt, verbatim.
 *
 * A config is a deliverable: if one of these stops parsing or changes
 * behaviour, the user finds out on the console and not here. Copied as-is so
 * this test fails if someone edits them by accident.
 */
static void test_definiciones_enviadas(void)
{
	int i;

	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;
	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);

	CHECK(ra_cheevos_add(1, "Enter Cut Man", "0xH00ae7676=1") == 1);
	CHECK(ra_cheevos_add(2, "Die on Cut Man", "0xH00ae7676=1_0xH00af67f4=3") == 1);
	CHECK(ra_cheevos_add(3, "Take a hit",
			     "0xH00af6af8<d0xH00af6af8_0xH00af6af8>0") == 1);
	CHECK(ra_cheevos_parse_all() == 3);

	/* Menu y stage select: ninguno salta. */
	fake_mem[0x00ae7676] = 0x21; ra_cheevos_poll();
	fake_mem[0x00ae7676] = 0x22; ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* Entering the stage fires 1 and only 1. */
	fake_mem[0x00ae7676] = 1;
	fake_mem[0x00af67f4] = 1;
	fake_mem[0x00af6af8] = 28;
	ra_cheevos_poll();
	CHECK(unlock_calls == 1);
	CHECK(unlocked_id == 1);

	/* A hit fires 3. */
	fake_mem[0x00af6af8] = 26;
	ra_cheevos_poll();
	CHECK(unlock_calls == 2);
	CHECK(unlocked_id == 3);

	/* Dying fires 2. */
	fake_mem[0x00af6af8] = 0;
	fake_mem[0x00af67f4] = 3;
	ra_cheevos_poll();
	CHECK(unlock_calls == 3);
	CHECK(unlocked_id == 2);

	/* And nothing repeats. */
	fake_mem[0x00af6af8] = 28;
	fake_mem[0x00af67f4] = 1;
	for (i = 0; i < 10; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 3);
}

static void test_golpe_no_dispara_al_morir(void)
{
	/*
	 * The branch the config's comment claims and the simulation did NOT get to
	 * exercise, because the achievement had already fired on an ordinary hit: the
	 * `>0` guard has to stop "Take a hit" from firing on the death transition,
	 * where health drops to 0 in one go.
	 *
	 * Without the guard, dying would count as taking a hit. With it, it does not.
	 */
	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;
	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);
	CHECK(ra_cheevos_add(3, "Take a hit",
			     "0xH00af6af8<d0xH00af6af8_0xH00af6af8>0") == 1);
	CHECK(ra_cheevos_parse_all() == 1);

	/* Full health, one poll to settle the delta. */
	fake_mem[0x00af6af8] = 28;
	ra_cheevos_poll();
	ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* A one-hit death: 28 -> 0. It must NOT count. */
	fake_mem[0x00af6af8] = 0;
	ra_cheevos_poll();
	ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* Nor does respawning (health goes UP). */
	fake_mem[0x00af6af8] = 28;
	ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* A real hit does. */
	fake_mem[0x00af6af8] = 26;
	ra_cheevos_poll();
	CHECK(unlock_calls == 1);
}

static void test_arena_sin_margen_no_parsea(void)
{
	/*
	 * The most dangerous bug that has turned up in the project, and it was found
	 * by a measurement rather than a test: rc_parse_trigger does NOT check the
	 * return of its own mallocs. If the arena runs out MID-parse, rcheevos
	 * dereferences NULL. Reproduced on the host with 8 KB free: the trigger
	 * buffer's allocation succeeded and the parse blew up afterwards. In kernel
	 * mode that is not a segfault, it is the console powering off.
	 *
	 * That is why cheevos.c demands headroom BEFORE parsing. Here the arena is
	 * exhausted by hand and we check that it refuses instead of trying.
	 *
	 * What this test does NOT demonstrate: that the guard prevents the crash. On
	 * the host rcheevos uses the host's malloc, so the arena is not in its way.
	 * It demonstrates that the guard fires. That it prevents the crash comes from
	 * the measured consumption ratio (2.0x to 3.04x) against the factor of 6
	 * demanded.
	 */
	unsigned libre;

	ra_rc_shim_init();
	ra_cheevos_init();
	CHECK(ra_cheevos_add(1, "Cabe", "0xH00ae7676=1") == 1);
	CHECK(ra_cheevos_parse_all() == 1);

	/* Now with no headroom: leave less than the floor. */
	ra_rc_shim_init();
	ra_cheevos_init();
	libre = ra_rc_arena_size() - RA_CHEEVO_ARENA_FLOOR / 2;
	CHECK(ra_rc_alloc(libre) != NULL);
	CHECK(ra_rc_arena_size() - ra_rc_arena_used() < RA_CHEEVO_ARENA_FLOOR);

	CHECK(ra_cheevos_add(1, "No cabe", "0xH00ae7676=1") == 1);
	CHECK(ra_cheevos_parse_all() == 0);   /* it refuses, it does not try */
	CHECK(ra_cheevos_active() == 0);

	/* And with a clean arena it parses again: the refusal leaves no broken state. */
	ra_rc_shim_init();
	ra_cheevos_init();
	CHECK(ra_cheevos_add(1, "Again", "0xH00ae7676=1") == 1);
	CHECK(ra_cheevos_parse_all() == 1);
}

static void write_file(const char *path, const char *content)
{
	FILE *f = fopen(path, "w");
	if (f) { fputs(content, f); fclose(f); }
}

/*
 * The set's `game` line carries the id AND the title, and both are needed.
 *
 * The id goes in the HELLO because startsession and ping identify a game by
 * that number. The TITLE goes in the HELLO because the Vita side is what puts a
 * name on screen and has no other way to learn it: the module name the loader
 * reports is "RockmanRockman", which is not what anybody calls the game.
 *
 * It used to be read and only logged. A banner cannot read the log.
 */
static void test_game_line_id_and_title(void)
{
	const char *path = CFG_DIR "/gameline.txt";

	printf("\nthe game line: id and title\n");

	ra_rc_shim_init();
	ra_cheevos_init();
	CHECK(ra_cheevos_game_id() == 0);
	CHECK(ra_cheevos_game_title() != NULL);
	CHECK(ra_cheevos_game_title()[0] == '\0');

	write_file(path,
		"game\t3582\tMega Man: Powered Up\n"
		"cheevo\t1\tEnter Cut Man\t0xH00ae7676=1\n");

	CHECK(ra_cheevos_load_file(path) == 1);
	CHECK(ra_cheevos_game_id() == 3582);
	/* Spaces and the colon survive: it is the rest of the field, not a token. */
	CHECK(strcmp(ra_cheevos_game_title(), "Mega Man: Powered Up") == 0);

	/* A set with no `game` line leaves both empty rather than stale. */
	ra_cheevos_init();
	write_file(path, "cheevo\t1\tEnter Cut Man\t0xH00ae7676=1\n");
	CHECK(ra_cheevos_load_file(path) == 1);
	CHECK(ra_cheevos_game_id() == 0);
	CHECK(ra_cheevos_game_title()[0] == '\0');

	unlink(path);
}

static void test_cheevos_load_file(void)
{
	/*
	 * THE REGRESSION THIS FILE EXISTS TO PREVENT.
	 *
	 * RetroAchievements definitions CONTAIN SPACES: the 16-bit read prefix
	 * serialises as "0x " with a space. The format's first version separated
	 * fields by spaces and cut those definitions in half -- 8 of the Mega Man
	 * set's 144.
	 *
	 * It was found because the parse said "136 active of 144", and that was luck:
	 * the cut falls right after a dangling "0x", which is not valid syntax, so
	 * all eight were rejected noisily. A cut elsewhere would have produced a
	 * valid BUT DIFFERENT definition: an achievement that fires when it should
	 * not, without one error line anywhere.
	 *
	 * The case with spaces below is verbatim from the real set.
	 */
	const char *path = CFG_DIR "/cheevos.txt";

	ra_rc_shim_init();
	ra_cheevos_init();

	write_file(path,
		"# a comment, ignored\n"
		"\n"
		"cheevo\t1\tSimple\t0xH00ae7676=1\n"
		"cheevo\t2\tWith spaces\t0x 00af680a=17036_0xH00ae7676=1\n"
		"cheevo\t3\tTitle with plenty of spaces\t0xH00af6af8=28\n"
		/* A warning injected by the server when it does not recognise the
		 * client. It is NOT a game achievement and must not be loaded or
		 * evaluated. We ran into it on hardware: it popped as a banner ~72 s
		 * in. The threshold rule is rcheevos' own (rc_client.c:954). */
		"cheevo\t101000001\tWarning: Unknown Emulator\t1=1.300.\n"
		"cheevo 4 without tabs 0xH1=1\n"        /* rejected: no tabs */
		"cheevo\t5\tonly two tabs\n"             /* rejected: no definition */
		"cheevo\tabc\tnon-numeric id\t0xH1=1\n"   /* rejected */
		"loose junk\n");                          /* ignored */

	CHECK(ra_cheevos_load_file(path) == 3);
	CHECK(ra_cheevos_count() == 3);

	/* The definition with spaces arrived WHOLE. Had it been cut at the first
	 * space, "0x" would be left, and that does not parse. */
	CHECK(ra_cheevos_parse_all() == 3);

	/* And the pool stores exactly what the text takes, with its NUL. */
	CHECK(ra_cheevos_pool_used() ==
	      strlen("0xH00ae7676=1") + 1 +
	      strlen("0x 00af680a=17036_0xH00ae7676=1") + 1 +
	      strlen("0xH00af6af8=28") + 1);

	unlink(path);
}

static void test_cheevos_ruta_por_disc_id(void)
{
	/*
	 * PICKING THE SET BY THE DETECTED GAME.
	 *
	 * It is what allows changing games without editing the config: the plugin
	 * already knows ULUS10091 is running, so it opens ms0:/RA/ULUS10091.TXT.
	 *
	 * It is tested here because the failure mode is treacherous. A truncated path
	 * gives no error: sceIoOpen fails and the symptom is "0 achievements loaded",
	 * which is EXACTLY what you see when that game has no set. A truncation would
	 * disguise itself as "game without achievements" and nobody would ever look.
	 */
	char out[64];

	/* The real case, with the disc ID measured on hardware. */
	CHECK(ra_cheevos_path_for_game(out, sizeof(out), "ms0:/RA/", "ULUS10091") == 1);
	CHECK(strcmp(out, "ms0:/RA/ULUS10091.TXT") == 0);

	/* With no trailing '/': writing `cheevos_dir ms0:/RA` in the config is the
	 * natural thing to do and must not break anything. */
	CHECK(ra_cheevos_path_for_game(out, sizeof(out), "ms0:/RA", "ULUS10091") == 1);
	CHECK(strcmp(out, "ms0:/RA/ULUS10091.TXT") == 0);

	/* The device root already ends in ':' and gets no extra '/'. */
	CHECK(ra_cheevos_path_for_game(out, sizeof(out), "ms0:", "ULUS10091") == 1);
	CHECK(strcmp(out, "ms0:ULUS10091.TXT") == 0);

	/*
	 * AND THE IMPORTANT PART: if it does not fit, it says so, and does not return
	 * half a path. The cap is computed from the path that does fit, so this case
	 * keeps testing what it claims even if the format changes.
	 */
	{
		char justo[sizeof("ms0:/RA/ULUS10091.TXT")];
		char corto[sizeof("ms0:/RA/ULUS10091.TXT") - 1];

		CHECK(ra_cheevos_path_for_game(justo, sizeof(justo), "ms0:/RA/",
					       "ULUS10091") == 1);
		CHECK(strcmp(justo, "ms0:/RA/ULUS10091.TXT") == 0);

		CHECK(ra_cheevos_path_for_game(corto, sizeof(corto), "ms0:/RA/",
					       "ULUS10091") == 0);
		CHECK(corto[0] == '\0');   /* vacia, no cortada */
	}

	/* With no disc ID there is no name to compose: this happens on boots where
	 * UMD_DATA.BIN does not exist. Nothing is invented there either. */
	CHECK(ra_cheevos_path_for_game(out, sizeof(out), "ms0:/RA/", "") == 0);
	CHECK(out[0] == '\0');
	CHECK(ra_cheevos_path_for_game(out, sizeof(out), "", "ULUS10091") == 0);
	CHECK(out[0] == '\0');

	/* An impossible buffer must not be written past. */
	CHECK(ra_cheevos_path_for_game(out, 1, "ms0:/RA/", "ULUS10091") == 0);
	CHECK(out[0] == '\0');
}

static void test_cheevos_load_file_ausente(void)
{
	/*
	 * And that the failure path SAYS WHAT IS in the folder.
	 *
	 * Three hardware runs have been lost to "the file was not where the code was
	 * looking", and all three times the log said "could not open X" -- true and
	 * useless, because it does not distinguish "you did not copy it" from "it is
	 * named differently". The listing answers both at once.
	 */
	FILE *f;
	char line[512];
	int vio_vecino = 0;

	mkdir(CFG_DIR, 0777);
	write_file(CFG_DIR "/vecino_visible.txt", "x\n");

	unlink(LOG_FILE);
	CHECK(ra_log_set_device(LOG_PREFIX) == 1);
	CHECK(ra_log_open() == 1);

	ra_cheevos_init();
	CHECK(ra_cheevos_load_file(CFG_DIR "/does_not_exist.txt") == -1);
	CHECK(ra_cheevos_count() == 0);
	ra_log_flush();

	f = fopen(LOG_FILE, "r");
	CHECK(f != NULL);
	if (f) {
		while (fgets(line, sizeof(line), f))
			if (strstr(line, "vecino_visible.txt"))
				vio_vecino = 1;
		fclose(f);
	}
	/* The log has to name a file that IS in the folder. */
	CHECK(vio_vecino == 1);

	unlink(CFG_DIR "/vecino_visible.txt");
	unlink(LOG_FILE);
}

static void test_cheevo_con_espacios_dispara(void)
{
	/* That the definition with spaces not only parses but EVALUATES correctly:
	 * "pos_x is 17036 and you are on Cut Man". With the definition cut short this
	 * could not possibly work. */
	int i;

	memset(fake_mem, 0, sizeof(fake_mem));
	unlock_calls = 0;
	ra_rc_shim_init();
	ra_cheevos_init();
	ra_cheevos_set_unlock_sink(unlock_recorder);
	CHECK(ra_cheevos_add(9, "With spaces",
			     "0x 00af680a=17036_0xH00ae7676=1") == 1);
	CHECK(ra_cheevos_parse_all() == 1);

	fake_mem[0x00ae7676] = 1;
	for (i = 0; i < 3; i++) ra_cheevos_poll();
	CHECK(unlock_calls == 0);

	/* 17036 = 0x428C, little endian. */
	fake_mem[0x00af680a] = 0x8C;
	fake_mem[0x00af680b] = 0x42;
	ra_cheevos_poll();
	CHECK(unlock_calls == 1);
	CHECK(unlocked_id == 9);
}

/*
 * THE HASH RETROACHIEVEMENTS IDENTIFIES A PSP GAME BY.
 *
 * It is what will let the console download its own definitions with no PC, and
 * it is the one piece of that which can be SUBTLY wrong: a hash that does not
 * match RA's gives no error, it simply fails to identify the game, and from the
 * inside there is no way to see why.
 *
 * The algorithm comes from the vendored rcheevos commit, rc_hash_psp() in
 * src/rhash/hash_disc.c, read there:
 *
 *     md5( whole PARAM.SFO ++ whole EBOOT.BIN )  -> 32 lowercase hex
 *
 * The expected value was computed with python hashlib, NOT with the same md5.c
 * the code uses: if both were wrong, they would agree.
 *
 * The sizes are chosen: 1234 bytes is not a multiple of the read chunk (8192),
 * so the partial tail is exercised, and 20000 is more than two chunks.
 */
static void escribe_patron(const char *path, int n, int base, int mod)
{
	FILE *f = fopen(path, "wb");
	int i;

	CHECK(f != NULL);
	if (!f)
		return;
	for (i = 0; i < n; i++)
		fputc(base + (i % mod), f);
	fclose(f);
}

static void test_hash_de_disco(void)
{
	struct ra_hash_result h;

	/* 1. The good case. */
	escribe_patron(RA_HASH_SFO, 1234, 'a', 26);
	escribe_patron(RA_HASH_EBOOT, 20000, '0', 10);

	CHECK(ra_hash_disc(&h) == 1);
	CHECK(strcmp(h.hash, "e4b15e9d84891eec408810cd54ea0bf8") == 0);
	CHECK(h.sfo_bytes == 1234);
	CHECK(h.eboot_bytes == 20000);
	CHECK(h.truncated == 0);
	/* Exactly 32 characters, and none uppercase: the server would not
	 * recognise an uppercase hash. */
	CHECK(strlen(h.hash) == 32);
	{
		int i, mayus = 0;
		for (i = 0; i < 32; i++)
			if (h.hash[i] >= 'A' && h.hash[i] <= 'Z')
				mayus++;
		CHECK(mayus == 0);
	}
	/* And it is NOT the reversed order's, which is the easy mistake to make. */
	CHECK(strcmp(h.hash, "c1f820613506f26dbb52bb0608d3e029") != 0);
	/* Nor the SFO's alone, which is what you would get if the EBOOT never went in. */
	CHECK(strcmp(h.hash, "607be812a269381107c3205401857fce") != 0);

	/* 2. With no EBOOT there is no hash. Returning the SFO's alone would be
	 * worse than returning nothing: it would misidentify the game silently. */
	remove(RA_HASH_EBOOT);
	CHECK(ra_hash_disc(&h) == 0);
	CHECK(h.hash[0] == '\0');

	/* 3. Nor with no SFO. That is what happens booting from an EBOOT on the
	 * memory stick: there disc0: has no such structure and RA uses another
	 * hash. */
	remove(RA_HASH_SFO);
	CHECK(ra_hash_disc(&h) == 0);
	CHECK(h.hash[0] == '\0');

	/*
	 * 3b. And the case that really bites: the SFO is missing but the EBOOT IS
	 * there.
	 *
	 * If we carried on here, out would come the EBOOT's hash alone, successfully
	 * and with 32 perfectly plausible characters -- and that hash would
	 * misidentify the game without leaving a clue. It has to fail.
	 */
	escribe_patron(RA_HASH_EBOOT, 20000, '0', 10);
	CHECK(ra_hash_disc(&h) == 0);
	CHECK(h.hash[0] == '\0');
	remove(RA_HASH_EBOOT);

	/* 4. An empty file is still a file: it counts as 0 bytes, not as absent,
	 * and the hash comes out the same as the SFO's alone. */
	escribe_patron(RA_HASH_SFO, 1234, 'a', 26);
	escribe_patron(RA_HASH_EBOOT, 0, '0', 10);
	CHECK(ra_hash_disc(&h) == 1);
	CHECK(h.eboot_bytes == 0);
	CHECK(strcmp(h.hash, "607be812a269381107c3205401857fce") == 0);

	remove(RA_HASH_SFO);
	remove(RA_HASH_EBOOT);
}

/*
 * RICH PRESENCE WITH THE REAL ARENA.
 *
 * WHY THIS TEST EXISTS
 * ====================
 * Because the bench (tests/churn_bench.c) measures with a 16 MB arena, and with
 * that the script parses fine. On the console, with 320 KB and the 143-achievement
 * set already in, `rc_richpresence_size` returned -11. The bench could not see
 * that: measuring how much it COSTS and checking that it FITS are two different
 * questions, and only the first had been asked.
 *
 * This runs the real code -- src/rp.c and src/rc_shim.c with the real
 * RA_RC_ARENA_SIZE -- after loading a real set, which is the only way to
 * reproduce the console's condition on the host.
 *
 * Both files are RetroAchievements data and are NOT versioned; without them the
 * case is skipped, and says so.
 */
static void test_rp_con_arena_real(void)
{
	const char *set = getenv("RA_TEST_SET");
	const char *rp  = getenv("RA_TEST_RP");
	unsigned tras_set;

	if (!set || !rp) {
		printf("  (skipped: set RA_TEST_SET=<set>.TXT and RA_TEST_RP=<script>.RP.TXT)\n");
		return;
	}

	ra_rc_shim_init();
	ra_cheevos_init();
	ra_rp_init();

	if (ra_cheevos_load_file(set) <= 0) {
		printf("  (skipped: %s could not be read)\n", set);
		return;
	}
	ra_cheevos_parse_all();
	tras_set = ra_rc_arena_used();
	printf("  set: %d definitions, %d active; arena %u/%u, %u left\n",
	       ra_cheevos_count(), ra_cheevos_active(),
	       tras_set, ra_rc_arena_size(), ra_rc_arena_size() - tras_set);

	/* This is where the console returned -11. */
	CHECK(ra_rp_load_file(rp) == 1);
	CHECK(ra_rp_active());
	printf("  rich presence: %u bytes of arena, %u/%u overall\n",
	       ra_rp_arena_used(), ra_rc_arena_used(), ra_rc_arena_size());
}

/*
 * OUR strtoul AGAINST THE SYSTEM'S.
 *
 * It exists because the PSP firmware's is NOT C's: it treats "0b" as a binary
 * prefix and returns 0. That broke the rich presence script at `0x0b=Mega` --
 * it came in as key 0, which `0x00=Mega Man` already held -- and would have
 * silently broken any achievement address starting with `0b`, because operand.c
 * and memref.c parse with the same strtoul.
 *
 * The oracle is glibc's strtoul, which is C's. Both the value AND the endptr are
 * checked: the caller decides what to do based on where it stopped, so a
 * misplaced endptr is as serious as a wrong number.
 */
static void una_conversion(const char *s, int base)
{
	char *e_mio = 0, *e_ref = 0;
	unsigned long mio = ra_rc_strtoul(s, &e_mio, base);
	unsigned long ref = strtoul(s, &e_ref, base);

	if (mio != ref || (e_mio - s) != (e_ref - s)) {
		printf("FAIL strtoul(\"%s\", %d): ours %lu@%d, expected %lu@%d\n",
		       s, base, mio, (int)(e_mio - s), ref, (int)(e_ref - s));
		fails++;
	}
}

static void test_strtoul(void)
{
	static const char *const casos[] = {
		/* THE CASE THAT BROKE THE CONSOLE, and its neighbours from the same Lookup. */
		"0b=Mega", "0a=Mega Man C", "09=Mega Man S", "00=Mega Man",
		"0B=X", "0b", "0x", "0x=", 
		/* achievement addresses, which go through the same path */
		"ae7676=36", "0b1234=1", "H0b1234", "ffffffff", "100000000",
		/* the ordinary stuff */
		"0", "7", "42=", "  12", "+5", "-1", "", "=", "z", "0x1f", "0X1F",
		"12-34", "1,2", "007", "  \t 0x0b=",
	};
	unsigned i;

	for (i = 0; i < sizeof(casos) / sizeof(casos[0]); i++) {
		una_conversion(casos[i], 16);
		una_conversion(casos[i], 10);
		una_conversion(casos[i], 0);
	}
}

int main(void)
{
	test_parse_u32();
	test_strings();
	test_formatter();
	test_log_reset();
	test_config_past_the_old_cutoff();
	test_config_overlong_line_is_refused();
	test_notify_basico();
	test_notify_ventana_por_etiqueta();
	test_notify_fusion();
	test_notify_fusion_nula();
	test_notify_real_death();
	test_notify_ruidosa_no_mata_a_la_rara();
	test_notify_hueco_global();
	test_notify_presupuesto();
	test_notify_reintento();
	test_notify_sin_emisor();
	test_notify_ranuras_agotadas();
	test_notify_reloj_da_la_vuelta();
	test_ctype_table();
	test_arena();
	test_fmod();
	test_game_line_id_and_title();
	test_defaults_that_reach_the_screen();
	test_config_cheevo();
	test_cheevo_end_to_end();
	test_cheevo_no_dispara_al_arrancar();
	test_definiciones_enviadas();
	test_golpe_no_dispara_al_morir();
	test_arena_sin_margen_no_parsea();
	test_cheevos_load_file();
	test_cheevos_ruta_por_disc_id();
	test_cheevos_load_file_ausente();
	test_cheevo_con_espacios_dispara();
	test_strtoul();
	test_hash_de_disco();
	printf("rich presence with the real arena:\n");
	test_rp_con_arena_real();

	if (fails != 0) {
		printf("\n%d failure(s)\n", fails);
		return 1;
	}
	printf("all host tests passed\n");
	return 0;
}
