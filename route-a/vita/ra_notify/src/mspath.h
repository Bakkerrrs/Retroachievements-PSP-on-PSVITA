/*
 * ra_psp - route-a/vita/ra_notify/src/mspath.h
 *
 * Where the PSP's memory stick is, seen from the Vita.
 *
 * Adrenaline lets you choose the location in its menu, and
 * `getPspemuMemoryStickLocation()` returns one of five. What the PSP calls
 * `ms0:` is `<one of the five>/`, so ux0 must not be hardcoded.
 *
 * This exists as its own file because TWO modules need the list -- ra_notify and
 * ra_fetch -- and two copies of five paths is exactly the kind of thing that
 * drifts apart without anyone noticing.
 */
#ifndef RA_MSPATH_H
#define RA_MSPATH_H

#define RA_MS_ROOTS 5

/* The i-th root, e.g. "ux0:pspemu". NULL if i is out of range. */
const char *ra_ms_root(int i);

/*
 * Looks for `<root>/<rel>` in all five and returns 1 if it finds it, leaving the
 * full path in `out`. `rel` goes without the leading slash.
 */
int ra_ms_find(const char *rel, char *out, int out_size);

/*
 * Composes `<root i>/<rel>` without checking that it exists. For creating files.
 * Returns 1 if it fit.
 */
int ra_ms_compose(int i, const char *rel, char *out, int out_size);

#endif /* RA_MSPATH_H */
