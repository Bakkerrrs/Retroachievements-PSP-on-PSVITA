/*
 * ra_psp - notify.c
 *
 * See notify.h for the why. There is only logic here: no I/O, no clock of its
 * own, no <pspkernel.h>. Time comes in as a parameter and output goes out
 * through a function pointer, which is what makes this testable on the host.
 */

#include "notify.h"
#include "util.h"

typedef struct {
	char label[RA_NOTIFY_LABEL_SIZE];
	u32  last_sent_ms;
	u8   used;
	u8   ever_sent;
	u8   has_pending;
	u8   pad;
	u32  pending_old;
	u32  pending_new;
	u32  pending_since;
} ra_notify_slot;

static ra_notify_slot g_slot[RA_NOTIFY_MAX_LABELS];
static int            g_slot_count;

static u32 g_min_ms;
static u32 g_gap_ms;
static u32 g_budget;

static u32 g_last_any_ms;
static int g_any_sent;

static u32 g_sent;
static u32 g_merged;
static u32 g_lost;
static u32 g_failed;

static ra_notify_send_fn g_sender;

void ra_notify_init(u32 min_ms, u32 gap_ms, u32 budget)
{
	memset(g_slot, 0, sizeof(g_slot));
	g_slot_count = 0;
	g_min_ms = min_ms;
	g_gap_ms = gap_ms;
	g_budget = budget;
	g_last_any_ms = 0;
	g_any_sent = 0;
	g_sent = 0;
	g_merged = 0;
	g_lost = 0;
	g_failed = 0;
}

void ra_notify_set_sender(ra_notify_send_fn fn)
{
	g_sender = fn;
}

/* Subtractions are always done as `now - then` in unsigned u32, which gives the
 * right answer even when the millisecond clock wraps (every ~71 minutes: see the
 * elapsed_ms note in main.c). Comparing the instants directly would not. */
static int elapsed_at_least(u32 now_ms, u32 since_ms, u32 want_ms)
{
	return (u32)(now_ms - since_ms) >= want_ms;
}

static ra_notify_slot *slot_for(const char *label)
{
	int i;

	for (i = 0; i < g_slot_count; i++) {
		if (ra_strcmp(g_slot[i].label, label) == 0)
			return &g_slot[i];
	}

	if (g_slot_count >= RA_NOTIFY_MAX_LABELS)
		return 0;

	{
		ra_notify_slot *s = &g_slot[g_slot_count];

		memset(s, 0, sizeof(*s));
		ra_strlcpy(s->label, label ? label : "watch", sizeof(s->label));
		s->used = 1;
		g_slot_count++;
		return s;
	}
}

void ra_notify_event(u32 now_ms, const char *label, u32 old_value, u32 new_value)
{
	ra_notify_slot *s;

	/* With no budget nothing is recorded. Leaving it pending would only build a
	 * queue that can no longer drain. */
	if (g_budget == 0) {
		g_lost++;
		return;
	}

	s = slot_for(label);
	if (s == 0) {
		g_lost++;
		return;
	}

	if (!s->has_pending) {
		s->has_pending = 1;
		s->pending_old = old_value;
		s->pending_new = new_value;
		s->pending_since = now_ms;
		return;
	}

	/* Merge: the ORIGINAL old value is kept, because what the player wants to
	 * read is where it came from, not the last intermediate step. And
	 * pending_since is kept too, so a label that changes constantly cannot keep
	 * rejuvenating itself in the queue and jump ahead of ones waiting longer. */
	s->pending_new = new_value;
	g_merged++;

	/* A merge can cancel out: 28 -> 26 -> 28 is no change at all, and a
	 * "health 28 -> 28" banner is noise. */
	if (s->pending_new == s->pending_old) {
		s->has_pending = 0;
		g_lost++;
	}
}

void ra_notify_pump(u32 now_ms)
{
	int best = -1;
	int i;
	char line[RA_NOTIFY_LINE_SIZE];
	ra_notify_slot *s;

	if (g_sender == 0 || g_budget == 0)
		return;

	/* Global gap: keeps two banners from overlapping on screen. */
	if (g_any_sent && !elapsed_at_least(now_ms, g_last_any_ms, g_gap_ms))
		return;

	for (i = 0; i < g_slot_count; i++) {
		if (!g_slot[i].has_pending)
			continue;
		/* The label's own clock. */
		if (g_slot[i].ever_sent &&
		    !elapsed_at_least(now_ms, g_slot[i].last_sent_ms, g_min_ms))
			continue;
		/* The one waiting longest wins: without this a noisy label with its
		 * window always open could jump ahead of another indefinitely. */
		if (best < 0 ||
		    (u32)(now_ms - g_slot[i].pending_since) >
		    (u32)(now_ms - g_slot[best].pending_since))
			best = i;
	}

	if (best < 0)
		return;

	s = &g_slot[best];

	line[0] = '\0';
	ra_append_str(line, sizeof(line), s->label);
	ra_append_str(line, sizeof(line), " ");
	ra_append_u32(line, sizeof(line), s->pending_old);
	ra_append_str(line, sizeof(line), " -> ");
	ra_append_u32(line, sizeof(line), s->pending_new);

	if (!g_sender(line)) {
		/* It stays pending and is retried. But the global clock advances all
		 * the same, so a broken sender retries every gap_ms rather than on
		 * every poll. */
		g_failed++;
		g_last_any_ms = now_ms;
		g_any_sent = 1;
		return;
	}

	s->has_pending = 0;
	s->last_sent_ms = now_ms;
	s->ever_sent = 1;
	g_last_any_ms = now_ms;
	g_any_sent = 1;
	g_sent++;
	if (g_budget != 0xFFFFFFFFu)
		g_budget--;
}

u32 ra_notify_sent(void)
{
	return g_sent;
}

u32 ra_notify_pending(void)
{
	u32 n = 0;
	int i;

	for (i = 0; i < g_slot_count; i++) {
		if (g_slot[i].has_pending)
			n++;
	}
	return n;
}

u32 ra_notify_merged(void)
{
	return g_merged;
}

u32 ra_notify_lost(void)
{
	return g_lost;
}

u32 ra_notify_failed(void)
{
	return g_failed;
}

u32 ra_notify_budget_left(void)
{
	return g_budget;
}
