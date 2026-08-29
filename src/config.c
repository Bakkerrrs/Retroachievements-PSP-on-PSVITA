#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "config.h"
#include "watch.h"
#include "cheevos.h"
#include "dump.h"
#include "ra_map.h"
#include "logger.h"
#include "util.h"

#include "addresses.h"

#define RA_CONFIG_FILENAME "RA_PSP.TXT"

/* Read granularity, and the longest single line that will be honoured.
 *
 * These are NOT a cap on the file. The previous version slurped the whole file
 * into a 2 KB buffer and parsed that, which silently dropped everything past
 * byte 2047. On hardware, with a 4581-byte per-game config, that meant
 * report_budget (offset 1552) and log_module_list (1667) took effect while the
 * three watches (2535, 3001, 3284) and the scan range (3967) vanished without a
 * word in the log -- the run looked like a plain default run. Streaming the file
 * a chunk at a time removes the cliff instead of moving it further out. */
#define RA_CONFIG_CHUNK 512

static char g_plugin_path[RA_CONFIG_PATH_SIZE];
static char g_resolved_path[RA_CONFIG_PATH_SIZE];

void ra_config_set_plugin_path(const char *path)
{
	ra_strlcpy(g_plugin_path, path, sizeof(g_plugin_path));
}

const char *ra_config_plugin_path(void)
{
	return g_plugin_path;
}

void ra_config_defaults(ra_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->poll_interval_ms  = RA_DEFAULT_POLL_INTERVAL_MS;
	cfg->flush_interval_ms = RA_DEFAULT_FLUSH_INTERVAL_MS;
	cfg->module_wait_ms    = RA_DEFAULT_MODULE_WAIT_MS;
	cfg->module_poll_ms    = RA_DEFAULT_MODULE_POLL_MS;
	cfg->main_module_min_text = RA_DEFAULT_MAIN_MODULE_MIN_TEXT;
	cfg->report_budget     = RA_DEFAULT_REPORT_BUDGET;
	cfg->heartbeat_ms      = RA_DEFAULT_HEARTBEAT_MS;
	cfg->mailbox           = RA_DEFAULT_MAILBOX;
	cfg->mailbox_test_ms   = RA_DEFAULT_MAILBOX_TEST_MS;
	cfg->notify_min_ms     = RA_DEFAULT_NOTIFY_MIN_MS;
	cfg->notify_gap_ms     = RA_DEFAULT_NOTIFY_GAP_MS;
	cfg->notify_budget     = RA_DEFAULT_NOTIFY_BUDGET;
	cfg->allow_nongame     = RA_DEFAULT_ALLOW_NONGAME;
	cfg->cache_sync        = RA_DEFAULT_CACHE_SYNC;
	cfg->log_module_list   = RA_DEFAULT_LOG_MODULE_LIST;
	cfg->scan_auto         = RA_DEFAULT_SCAN_AUTO;
	cfg->scan_settle_ms    = RA_DEFAULT_SCAN_SETTLE_MS;
	cfg->scan_bulk_threshold = RA_SCAN_DEFAULT_BULK_THRESHOLD;
	cfg->scan_bulk_span      = RA_SCAN_DEFAULT_BULK_SPAN;
	cfg->dump_auto         = RA_DEFAULT_DUMP_AUTO;
	cfg->dump_delay_ms     = RA_DEFAULT_DUMP_DELAY_MS;
	cfg->cheevos_file[0]   = '\0';
	ra_strlcpy(cfg->cheevos_dir, RA_DEFAULT_CHEEVOS_DIR, sizeof(cfg->cheevos_dir));
	cfg->disc_hash         = RA_DEFAULT_DISC_HASH;
	cfg->set_wait_ms       = RA_DEFAULT_SET_WAIT_MS;
	cfg->set_poll_ms       = RA_DEFAULT_SET_POLL_MS;
	cfg->rp                = RA_DEFAULT_RP;
	cfg->rp_interval_ms    = RA_DEFAULT_RP_INTERVAL_MS;
}

/* Returns 1 if the file exists and could be opened, 0 otherwise. */
static int file_exists(const char *path)
{
	SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0777);

	if (fd < 0)
		return 0;
	sceIoClose(fd);
	return 1;
}

/* Splits off the next whitespace-delimited token. Returns a pointer past it. */
static const char *next_token(const char *s, char *out, unsigned int out_size)
{
	unsigned int i = 0;

	s = ra_skip_ws(s);
	while (*s && *s != ' ' && *s != '\t') {
		if (i + 1 < out_size)
			out[i++] = *s;
		s++;
	}
	out[i] = '\0';
	return s;
}

static int token_is(const char *tok, const char *name)
{
	return ra_strcmp(tok, name) == 0;
}

static int parse_bool(const char *s)
{
	if (token_is(s, "1") || ra_strncasecmp(s, "on", 3) == 0 ||
	    ra_strncasecmp(s, "true", 5) == 0 || ra_strncasecmp(s, "yes", 4) == 0)
		return 1;
	return 0;
}

static void apply_line(ra_config *cfg, const char *line)
{
	char key[24];
	char a[40], b[40], c[40], d[40];
	const char *p;
	u32 v;

	line = ra_skip_ws(line);
	if (*line == '\0' || *line == '#' || *line == ';')
		return;
	if (line[0] == '/' && line[1] == '/')
		return;

	p = next_token(line, key, sizeof(key));
	if (key[0] == '\0')
		return;

	if (token_is(key, "device")) {
		next_token(p, a, sizeof(a));
		ra_strlcpy(cfg->device, a, sizeof(cfg->device));
		return;
	}
	if (token_is(key, "interval_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v) && v > 0)
			cfg->poll_interval_ms = v;
		return;
	}
	if (token_is(key, "flush_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->flush_interval_ms = v;
		return;
	}
	if (token_is(key, "module_wait_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->module_wait_ms = v;
		return;
	}
	if (token_is(key, "main_module_min_text")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->main_module_min_text = v;
		return;
	}
	if (token_is(key, "report_budget")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->report_budget = v;
		return;
	}
	if (token_is(key, "mailbox")) {
		next_token(p, a, sizeof(a));
		cfg->mailbox = parse_bool(a);
		return;
	}
	if (token_is(key, "mailbox_test_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->mailbox_test_ms = v;
		return;
	}
	if (token_is(key, "cheevos_file")) {
		next_token(p, a, sizeof(a));
		ra_strlcpy(cfg->cheevos_file, a, sizeof(cfg->cheevos_file));
		return;
	}
	if (token_is(key, "cheevos_dir")) {
		next_token(p, a, sizeof(a));
		ra_strlcpy(cfg->cheevos_dir, a, sizeof(cfg->cheevos_dir));
		return;
	}
	if (token_is(key, "cheevo")) {
		/* cheevo <id> <memaddr> <title, spaces and all, to end of line>
		 *
		 * The memaddr gets its own static buffer rather than one of the 40-byte
		 * `a`/`b`/`c`: it would not fit, and it cannot live on the stack because
		 * the monitor thread has 16 KB. It is parsed later, not here -- see
		 * ra_cheevos_add(). */
		static char memaddr[RA_CHEEVO_MEMADDR_MAX];
		u32 id;

		p = next_token(p, a, sizeof(a));
		if (!ra_parse_u32(a, &id)) {
			ra_log_printf("[RA-PSP] config: cheevo with invalid id '%s', "
				      "line ignored\n", a);
			return;
		}
		p = next_token(p, memaddr, sizeof(memaddr));
		p = ra_skip_ws(p);
		if (!ra_cheevos_add(id, p, memaddr))
			ra_log_printf("[RA-PSP] config: cheevo %" RA_PRIu32 " rejected "
				      "(no room, or definition empty or over %d bytes)\n",
				      id, RA_CHEEVO_MEMADDR_MAX - 1);
		else
			ra_log_printf("[RA-PSP] config: cheevo %" RA_PRIu32 " '%s' registered\n",
				      id, p);
		return;
	}
	if (token_is(key, "notify_min_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->notify_min_ms = v;
		return;
	}
	if (token_is(key, "notify_gap_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->notify_gap_ms = v;
		return;
	}
	if (token_is(key, "notify_budget")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->notify_budget = v;
		return;
	}
	if (token_is(key, "heartbeat_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->heartbeat_ms = v;
		return;
	}
	if (token_is(key, "allow_nongame")) {
		next_token(p, a, sizeof(a));
		cfg->allow_nongame = parse_bool(a);
		return;
	}
	if (token_is(key, "cache_sync")) {
		next_token(p, a, sizeof(a));
		cfg->cache_sync = parse_bool(a);
		return;
	}
	if (token_is(key, "disc_hash")) {
		next_token(p, a, sizeof(a));
		cfg->disc_hash = parse_bool(a);
		return;
	}
	if (token_is(key, "log_reset")) {
		next_token(p, a, sizeof(a));
		cfg->log_reset = parse_bool(a);
		return;
	}
	if (token_is(key, "log_module_list")) {
		next_token(p, a, sizeof(a));
		cfg->log_module_list = parse_bool(a);
		return;
	}
	if (token_is(key, "rp")) {
		next_token(p, a, sizeof(a));
		cfg->rp = parse_bool(a);
		return;
	}
	if (token_is(key, "rp_interval_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->rp_interval_ms = v;
		return;
	}
	if (token_is(key, "set_wait_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->set_wait_ms = v;
		return;
	}
	if (token_is(key, "set_poll_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->set_poll_ms = v;
		return;
	}
	if (token_is(key, "scan_settle_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->scan_settle_ms = v;
		return;
	}
	if (token_is(key, "scan_bulk_span")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->scan_bulk_span = v;
		return;
	}
	if (token_is(key, "scan_bulk_threshold")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->scan_bulk_threshold = v;
		return;
	}
	if (token_is(key, "scan_auto")) {
		next_token(p, a, sizeof(a));
		cfg->scan_auto = parse_bool(a);
		return;
	}
	if (token_is(key, "dump_auto")) {
		next_token(p, a, sizeof(a));
		cfg->dump_auto = parse_bool(a);
		return;
	}
	if (token_is(key, "dump_delay_ms")) {
		next_token(p, a, sizeof(a));
		if (ra_parse_u32(a, &v))
			cfg->dump_delay_ms = v;
		return;
	}
	if (token_is(key, "dump") || token_is(key, "dump_ra")) {
		u32 addr, size;
		int is_ra = token_is(key, "dump_ra");
		p = next_token(p, a, sizeof(a));
		p = next_token(p, b, sizeof(b));
		next_token(p, c, sizeof(c));
		if (!ra_parse_u32(a, &addr) || !ra_parse_u32(b, &size))
			return;
		if (is_ra) {
			u32 psp = ra_map_to_psp(addr);
			ra_log_printf("[RA-PSP] dump_ra 0x%08" RA_PRIX32 " -> psp 0x%08" RA_PRIX32 "\n", addr, psp);
			addr = psp;
		}
		ra_dump_queue(addr, size, c[0] ? c : "RANGE");
		return;
	}
	if (token_is(key, "scan")) {
		u32 start, end, stride = 4096;
		p = next_token(p, a, sizeof(a));
		p = next_token(p, b, sizeof(b));
		next_token(p, c, sizeof(c));
		if (!ra_parse_u32(a, &start) || !ra_parse_u32(b, &end))
			return;
		if (c[0] && !ra_parse_u32(c, &stride))
			return;
		cfg->explicit_scan = 1;
		cfg->scan_start = start;
		cfg->scan_end = end;
		cfg->scan_stride = stride;
		return;
	}
	if (token_is(key, "watch") || token_is(key, "watch_rel") ||
	    token_is(key, "watch_ra")) {
		u32 addr, size = 4;
		int relative = token_is(key, "watch_rel");
		int is_ra = token_is(key, "watch_ra");
		int notify;
		p = next_token(p, a, sizeof(a));
		p = next_token(p, b, sizeof(b));
		p = next_token(p, c, sizeof(c));
		next_token(p, d, sizeof(d));
		if (!ra_parse_u32(a, &addr))
			return;
		if (b[0] && !ra_parse_u32(b, &size))
			return;

		/* Optional fourth token: `notify` marks this watch as worth an on-screen
		 * banner, not just a log line. It lives here and not in a global key
		 * because the decision is per address: the player's position changes four
		 * times a second. */
		notify = token_is(d, "notify");
		if (d[0] && !notify)
			ra_log_printf("[RA-PSP] config: 4o token '%s' ignorado; "
				      "el unico reconocido es 'notify'\n", d);

		if (relative) {
			ra_watch_add_relative(addr, (u8)size,
					      c[0] ? c : "watch_rel", notify);
		} else if (is_ra) {
			u32 psp = ra_map_to_psp(addr);
			ra_log_printf("[RA-PSP] watch_ra 0x%08" RA_PRIX32 " -> psp 0x%08" RA_PRIX32 "%s\n",
				      addr, psp, notify ? " (notify)" : "");
			ra_watch_add(psp, (u8)size, c[0] ? c : "watch_ra", notify);
		} else {
			ra_watch_add(addr, (u8)size, c[0] ? c : "watch", notify);
		}
		return;
	}

	ra_log_printf("[RA-PSP] config: ignoring unknown key '%s'\n", key);
}

/* Streams the file and applies one line at a time. Returns the number of lines
 * applied, or -1 if the file could not be opened. */
static int parse_file(ra_config *cfg, const char *path)
{
	static char chunk[RA_CONFIG_CHUNK];
	static char line[RA_CONFIG_LINE];
	SceUID fd;
	int n;
	unsigned int len = 0;
	int skipping = 0;
	int overlong = 0;
	int lines = 0;

	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0)
		return -1;

	while ((n = sceIoRead(fd, chunk, sizeof(chunk))) > 0) {
		int i;

		for (i = 0; i < n; i++) {
			char ch = chunk[i];

			if (ch == '\n' || ch == '\r') {
				if (!skipping) {
					line[len] = '\0';
					apply_line(cfg, line);
					lines++;
				}
				len = 0;
				skipping = 0;
				continue;
			}
			if (skipping)
				continue;
			if (len + 1 >= sizeof(line)) {
				/* Refuse the line instead of applying a truncated one. A cut
				 * `watch` line would name a different address, which is worse
				 * than no watch at all. */
				line[len] = '\0';
				ra_log_printf("[RA-PSP] config: line longer than %d chars, "
					      "ignored: %s\n", RA_CONFIG_LINE - 1, line);
				overlong++;
				skipping = 1;
				len = 0;
				continue;
			}
			line[len++] = ch;
		}
	}

	/* A last line with no trailing newline is still a line. */
	if (len > 0 && !skipping) {
		line[len] = '\0';
		apply_line(cfg, line);
		lines++;
	}

	sceIoClose(fd);

	if (overlong != 0)
		ra_log_printf("[RA-PSP] config: %d line(s) were too long and were "
			      "ignored\n", overlong);
	return lines;
}

int ra_config_load(ra_config *cfg)
{
	char path[RA_CONFIG_PATH_SIZE];
	/*
	 * `RA/` WINS, and the old locations stay as a fallback.
	 *
	 * Everything in the project already lives under `<device>RA/`: definitions,
	 * mailbox, rich presence script and logs. The config was the last thing left
	 * outside, in `seplugins/`, next to the .prx.
	 *
	 * The old paths still work ON PURPOSE -- moving the file must not leave the
	 * console unable to start -- but they come AFTER, and the preferred ones also
	 * come before the "next to the plugin" probe. If the one in `seplugins/` won,
	 * moving the config to `RA/` would have no effect and the log would say it
	 * loaded one file while you edited another: the worst possible failure in a
	 * settings file. When an old path is used it is reported, so the migration
	 * closes itself out.
	 */
	static const char *const preferred[] = {
		"ms0:/RA/" RA_CONFIG_FILENAME,
		"ef0:/RA/" RA_CONFIG_FILENAME,
	};
	static const char *const fallbacks[] = {
		"ms0:/SEPLUGINS/" RA_CONFIG_FILENAME,
		"ef0:/SEPLUGINS/" RA_CONFIG_FILENAME,
		"ms0:/" RA_CONFIG_FILENAME,
		"ef0:/" RA_CONFIG_FILENAME,
	};
	const char *found = NULL;
	int legacy = 0;
	unsigned int i;
	int lines;

	for (i = 0; found == NULL && i < sizeof(preferred) / sizeof(preferred[0]); i++) {
		if (file_exists(preferred[i]))
			found = preferred[i];
	}

	if (found == NULL &&
	    g_plugin_path[0] &&
	    ra_sibling_path(g_plugin_path, RA_CONFIG_FILENAME, path, sizeof(path)) &&
	    file_exists(path)) {
		found = path;
		legacy = 1;
	}

	for (i = 0; found == NULL && i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
		if (file_exists(fallbacks[i])) {
			found = fallbacks[i];
			legacy = 1;
		}
	}

	if (found == NULL) {
		ra_log_write("[RA-PSP] no config file found, using compile-time defaults\n");
		return 0;
	}

	ra_strlcpy(g_resolved_path, found, sizeof(g_resolved_path));
	lines = parse_file(cfg, found);
	if (lines < 0) {
		ra_log_printf("[RA-PSP] config: %s disappeared between the probe and "
			      "the read; using compile-time defaults\n", g_resolved_path);
		return 0;
	}

	/* The line count is here so a config that did not fully apply is visible in
	 * the log. Without it, a truncated read looks exactly like a default run. */
	ra_log_printf("[RA-PSP] config loaded from %s (%d lines)\n",
		      g_resolved_path, lines);
	if (legacy)
		ra_log_printf("[RA-PSP] config: this is an old location. Move it to "
			      "ms0:/RA/%s and the whole project sits in one "
			      "folder\n", RA_CONFIG_FILENAME);
	return 1;
}
