#include <pspkernel.h>

#include "watch.h"
#include "memory.h"
#include "logger.h"
#include "util.h"

typedef struct {
	u32  addr;
	u32  offset;     /* used when relative */
	u32  last;
	u8   size;
	u8   active;
	u8   relative;
	u8   primed;
	u8   notify;
	char label[RA_WATCH_LABEL_SIZE];
} ra_watch_entry;

static ra_watch_entry g_watch[RA_WATCH_MAX];
static int            g_watch_count;

static u32 g_scan_start;
static u32 g_scan_stride;
static u32 g_scan_slots;
static int g_scan_armed;
static int g_scan_primed;
static u32 g_scan_snapshot[RA_SCAN_MAX_SLOTS];

/* Changes found in the current pass, buffered so the pass can be classified as
 * "a few values moved" or "a region was swept" before anything is logged.
 * u16 indices are enough: RA_SCAN_MAX_SLOTS is 2048. Buffering the new value
 * lets the snapshot keep the old one until the decision is made, so a single
 * read pass is enough -- reading twice could see a third value. */
static u16 g_pass_index[RA_SCAN_MAX_SLOTS];
static u32 g_pass_value[RA_SCAN_MAX_SLOTS];

static u32 g_bulk_threshold = RA_SCAN_DEFAULT_BULK_THRESHOLD;
static u32 g_bulk_span = RA_SCAN_DEFAULT_BULK_SPAN;
static u32 g_bulk_events;

void ra_scan_set_bulk_threshold(u32 threshold)
{
	if (threshold > RA_SCAN_MAX_SLOTS)
		threshold = RA_SCAN_MAX_SLOTS;
	g_bulk_threshold = threshold;
}

u32 ra_scan_bulk_threshold(void)
{
	return g_bulk_threshold;
}

void ra_scan_set_bulk_span(u32 bytes)
{
	g_bulk_span = bytes;
}

u32 ra_scan_bulk_span(void)
{
	return g_bulk_span;
}

static u32 g_report_budget = 0xFFFFFFFFu;
static int g_budget_notice_logged;

/* Counts events actually WRITTEN to the log, not merely detected. The caller
 * needs this to decide whether a flush is worth doing, and the budget alone
 * cannot answer that: with an unlimited budget (0xFFFFFFFF) the counter never
 * moves, so "did the budget change?" is false even while events are being
 * written. This counter is monotonic and never saturates in practice. */
static u32 g_events_logged;

void ra_watch_set_report_budget(u32 max_reports)
{
	g_report_budget = max_reports;
	g_budget_notice_logged = 0;
}

u32 ra_watch_reports_left(void)
{
	return g_report_budget;
}

u32 ra_watch_events_logged(void)
{
	return g_events_logged;
}

static int consume_report(void)
{
	if (g_report_budget == 0) {
		if (!g_budget_notice_logged) {
			ra_log_write("[RA-PSP] report budget exhausted; further changes "
				     "are tracked but no longer logged\n");
			ra_log_flush();
			g_budget_notice_logged = 1;
		}
		return 0;
	}
	if (g_report_budget != 0xFFFFFFFFu)
		g_report_budget--;
	g_events_logged++;
	return 1;
}

/* --------------------------------------------------------------- watch list */

static ra_watch_event_fn g_event_sink;

void ra_watch_set_event_sink(ra_watch_event_fn fn)
{
	g_event_sink = fn;
}

static int add_entry(u32 addr, u32 offset, u8 size, const char *label,
		     int relative, int notify)
{
	ra_watch_entry *e;

	if (g_watch_count >= RA_WATCH_MAX)
		return 0;
	if (size != 1 && size != 2 && size != 4)
		return 0;

	e = &g_watch[g_watch_count];
	memset(e, 0, sizeof(*e));
	e->addr = addr;
	e->offset = offset;
	e->size = size;
	e->relative = (u8)(relative ? 1 : 0);
	e->active = (u8)(relative ? 0 : 1);
	e->notify = (u8)(notify ? 1 : 0);
	ra_strlcpy(e->label, label ? label : "watch", sizeof(e->label));
	g_watch_count++;
	return 1;
}

int ra_watch_add(u32 addr, u8 size, const char *label, int notify)
{
	return add_entry(addr, 0, size, label, 0, notify);
}

int ra_watch_add_relative(u32 offset, u8 size, const char *label, int notify)
{
	return add_entry(0, offset, size, label, 1, notify);
}

void ra_watch_resolve(u32 base)
{
	int i;

	for (i = 0; i < g_watch_count; i++) {
		if (!g_watch[i].relative || g_watch[i].active)
			continue;
		if (base == 0)
			continue;
		g_watch[i].addr = base + g_watch[i].offset;
		g_watch[i].active = 1;
	}
}

int ra_watch_count(void)
{
	return g_watch_count;
}

void ra_watch_prime(void)
{
	int i;

	for (i = 0; i < g_watch_count; i++) {
		ra_watch_entry *e = &g_watch[i];
		u32 value;

		if (!e->active) {
			ra_log_printf("[RA-PSP] watch '%s' skipped: relative offset "
				      "0x%08" RA_PRIX32 " could not be resolved\n",
				      e->label, e->offset);
			continue;
		}
		if (!ra_mem_read_value(e->addr, e->size, &value)) {
			ra_log_printf("[RA-PSP] watch '%s' skipped: 0x%08" RA_PRIX32 " (%d bytes) "
				      "is not readable\n",
				      e->label, e->addr, (int)e->size);
			e->active = 0;
			continue;
		}
		e->last = value;
		e->primed = 1;
		ra_log_printf("[RA-PSP] watching: 0x%08" RA_PRIX32 " size=%d label=%s initial=0x%08" RA_PRIX32 "\n",
			      e->addr, (int)e->size, e->label, value);
	}
}

int ra_watch_poll(u32 now_ms)
{
	int changes = 0;
	int i;

	for (i = 0; i < g_watch_count; i++) {
		ra_watch_entry *e = &g_watch[i];
		u32 value;

		if (!e->active || !e->primed)
			continue;
		if (!ra_mem_read_value(e->addr, e->size, &value))
			continue;
		if (value == e->last)
			continue;

		changes++;
		if (consume_report()) {
			/* One compact line per event: the old six-line block turned 200
			 * events into 1200 log lines and was unreadable on hardware. */
			ra_log_printf("[RA-PSP] chg t=%" RA_PRIu32 " %s 0x%08" RA_PRIX32
				      " %08" RA_PRIX32 " -> %08" RA_PRIX32 "\n",
				      now_ms, e->label, e->addr, e->last, value);
		}
		/* The notice does not spend log budget: they are two separate
		 * resources, and running out of log lines must not switch off the
		 * banners. */
		if (e->notify && g_event_sink != 0)
			g_event_sink(e->label, e->last, value, e->size);
		e->last = value;
	}
	return changes;
}

/* ----------------------------------------------------------- change scanner */

int ra_scan_configure(u32 start, u32 end, u32 stride)
{
	u32 span, slots;

	g_scan_armed = 0;
	g_scan_primed = 0;

	if (end <= start)
		return 0;

	start = (start + 3u) & ~3u; /* only aligned words are sampled */
	if (end <= start)
		return 0;

	span = end - start;

	/* stride == 0 means "use the finest stride that still fits the sample
	 * table". Without this the caller has to guess, and guessing high wastes
	 * the table: a 512 KB range at stride 4096 samples 128 words out of
	 * 131072, which is far too sparse to catch a specific value changing. */
	if (stride == 0) {
		stride = span / RA_SCAN_MAX_SLOTS;
		if (stride < 4)
			stride = 4;
		stride = (stride + 3u) & ~3u;
	} else {
		if (stride < 4)
			stride = 4;
		stride = (stride + 3u) & ~3u;
	}

	slots = span / stride;
	if (slots == 0)
		return 0;

	/* Widen the stride until the range fits in the fixed sample table. No
	 * dynamic allocation: this module must not compete with the game for the
	 * user partition, and the kernel partition is only 4 MB. */
	while (slots > RA_SCAN_MAX_SLOTS) {
		stride *= 2;
		slots = span / stride;
	}

	g_scan_start = start;
	g_scan_stride = stride;
	g_scan_slots = slots;
	g_scan_armed = 1;
	return 1;
}

int ra_scan_is_armed(void)
{
	return g_scan_armed;
}

u32 ra_scan_slots(void)
{
	return g_scan_slots;
}

u32 ra_scan_stride(void)
{
	return g_scan_stride;
}

void ra_scan_prime(void)
{
	u32 i;
	u32 readable = 0;

	if (!g_scan_armed)
		return;

	for (i = 0; i < g_scan_slots; i++) {
		u32 addr = g_scan_start + i * g_scan_stride;
		u32 value;

		if (ra_mem_read_u32(addr, &value)) {
			g_scan_snapshot[i] = value;
			readable++;
		} else {
			g_scan_snapshot[i] = 0;
		}
	}

	g_scan_primed = 1;
	ra_log_printf("[RA-PSP] scan armed: 0x%08" RA_PRIX32 " + %" RA_PRIu32 " slots x %" RA_PRIu32 " bytes "
		      "(%" RA_PRIu32 " readable)\n",
		      g_scan_start, g_scan_slots, g_scan_stride, readable);
}

static u32 slot_addr(u32 i)
{
	return g_scan_start + i * g_scan_stride;
}

int ra_scan_poll(u32 now_ms)
{
	u32 i;
	u32 found = 0;

	if (!g_scan_armed || !g_scan_primed)
		return 0;

	/* Pass 1: read every slot once and buffer what moved. Nothing is logged
	 * and the snapshot is untouched, because the decision below depends on how
	 * many slots moved in total. */
	for (i = 0; i < g_scan_slots; i++) {
		u32 value;

		if (!ra_mem_read_u32(slot_addr(i), &value))
			continue;
		if (value == g_scan_snapshot[i])
			continue;

		g_pass_index[found] = (u16)i;
		g_pass_value[found] = value;
		found++;
	}

	if (found == 0)
		return 0;

	/* Pass 2: one summary line for a sweep, one line per slot otherwise.
	 * g_pass_index is filled in ascending order, so first/last bound the span. */
	{
	u32 first = g_pass_index[0];
	u32 last = g_pass_index[found - 1];
	u32 span = slot_addr(last) - slot_addr(first) + 4u;

	if (g_bulk_threshold != 0 && found > g_bulk_threshold && span >= g_bulk_span) {
		g_bulk_events++;
		if (consume_report()) {
			ra_log_printf("[RA-PSP] bulk t=%" RA_PRIu32 " %" RA_PRIu32
				      " slots 0x%08" RA_PRIX32 "-0x%08" RA_PRIX32
				      " span=0x%" RA_PRIX32
				      " (region sweep, per-slot detail suppressed)\n",
				      now_ms, found, slot_addr(first), slot_addr(last),
				      span);
		}
	} else {
		for (i = 0; i < found; i++) {
			u32 slot = g_pass_index[i];

			if (consume_report()) {
				ra_log_printf("[RA-PSP] chg t=%" RA_PRIu32 " scan[%" RA_PRIu32
					      "] 0x%08" RA_PRIX32 " %08" RA_PRIX32 " -> %08"
					      RA_PRIX32 "\n",
					      now_ms, slot, slot_addr(slot),
					      g_scan_snapshot[slot], g_pass_value[i]);
			}
		}
	}

	} /* end of the first/last/span block */

	for (i = 0; i < found; i++)
		g_scan_snapshot[g_pass_index[i]] = g_pass_value[i];

	return (int)found;
}

u32 ra_scan_bulk_events(void)
{
	return g_bulk_events;
}
