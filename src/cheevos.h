/*
 * ra_psp - cheevos.h
 *
 * Real achievements: definitions in RetroAchievements' MemAddr syntax, parsed
 * and evaluated by rcheevos against the game's memory on the console.
 *
 * WHAT IT IS AND WHAT IT IS NOT
 * -----------------------------
 * IT IS: rcheevos, the same library RetroArch and PPSSPP use, evaluating the
 * same definition strings the site evaluates. All 144 in the Mega Man set parse
 * without a single exception (docs/devlog/10-real-definitions.md).
 *
 * IT IS NOT, at this layer: network or login from the console. Definitions reach
 * the memory stick either from tools/ra_fetch.py on a PC or from the Vita-side
 * module, which downloads them for the disc that is running.
 *
 * WHY rc_runtime IS NOT USED
 * --------------------------
 * rcheevos offers rc_runtime_*, which manages the achievement list for you. It
 * drags in md5, pthread and gmtime -- for serialising progress and other
 * conveniences unused here (docs/devlog/09-rcheevos-viability.md). With the API
 * below the core fits in 30 KB with no thread dependencies, and the state to
 * carry is one boolean per achievement.
 *
 * THE ADDRESS SPACE
 * -----------------
 * rcheevos works in RA addresses. The psp = ra + 0x08000000 conversion lives
 * inside the peek, so ra_map.c stays where it was and rcheevos is not touched.
 */
#ifndef RA_PSP_CHEEVOS_H
#define RA_PSP_CHEEVOS_H

#include <psptypes.h>

/* The Mega Man set has 144 official achievements. 256 leaves room for larger
 * sets without the table weighing much: an entry is ~56 bytes now that the
 * definition lives in a pool rather than a fixed array. */
#define RA_CHEEVO_MAX        256
#define RA_CHEEVO_TITLE_SIZE 40

/*
 * Shared pool for the definition strings.
 *
 * Each achievement used to carry its own `char memaddr[256]`, and that broke on
 * contact with a real set: Mega Man's longest definition is 5,436 characters.
 * With fixed arrays it would take 144 x 5,437 = 780 KB to store 26,552 bytes of
 * text -- 97% padding.
 *
 * With a pool, the entire 144-definition set fits in 26 KB. 48 KB leaves margin
 * for larger sets. Measured, not estimated: see
 * docs/devlog/10-real-definitions.md.
 */
#define RA_CHEEVO_POOL_SIZE  (48 * 1024)

/* Cap on a single definition. The longest seen is 5,436; 8 KB leaves slack
 * without letting one corrupt line eat the whole pool. */
#define RA_CHEEVO_MEMADDR_MAX 8192

/* Headroom required of the arena before parsing a definition, as a multiple of
 * the size the pre-parse declares, with a floor in bytes.
 *
 * This exists because rcheevos does NOT check the return of its own mallocs: if
 * the arena runs out mid-parse it dereferences NULL, and in kernel mode that
 * powers the console off. Measured on the host and reproducible -- first with
 * synthetic definitions, then with the real 144-achievement set.
 *
 * The 6 comes from measuring actual consumption against the declared size: 2.0x
 * with one condition, 3.04x with 150, rising and then levelling off. Twice the
 * worst case observed. See src/cheevos.c and
 * docs/devlog/09-rcheevos-viability.md. */
#define RA_CHEEVO_ARENA_FACTOR 6
#define RA_CHEEVO_ARENA_FLOOR  4096

/*
 * Ids from here up are NOT game achievements: they are warnings the
 * RetroAchievements SERVER injects into the set.
 *
 * The number is not ours. It is RC_CLIENT_ACHIEVEMENT_WARNING_ID, from
 * rcheevos/src/rc_client.c:25, where they are filtered by the same rule:
 *
 *     if (achievement->public_.id >= RC_CLIENT_ACHIEVEMENT_WARNING_ID) {
 *         continue;    // ignore warning achievements
 *     }
 *
 * We ran into it on hardware before knowing it existed: the Mega Man set carried
 * id 101000001, "Warning: Unknown Emulator", with the definition `1=1.300.`
 * -- always true, with a 300-hit counter -- and it popped as a banner ~72 s into
 * the game. RA does not recognise this client's User-Agent and warns the player,
 * which is the right thing for it to do.
 *
 * They are filtered at load time, not at evaluation time, and recorded in the
 * log: the server not recognising us is a fact that matters when reporting
 * unlocks. See docs/devlog/14-client-recognition.md.
 */
#define RA_CHEEVO_WARNING_ID 101000001u

/* Called when an achievement goes TRIGGERED. */
typedef void (*ra_cheevo_unlock_fn)(u32 id, const char *title);

void ra_cheevos_init(void);
void ra_cheevos_set_unlock_sink(ra_cheevo_unlock_fn fn);

/* Stores a definition, copying the string into the pool. Does NOT parse it yet:
 * parsing needs the arena ready and the log open, and the config is read before
 * either exists. Returns 0 if it does not fit or data is missing. */
int ra_cheevos_add(u32 id, const char *title, const char *memaddr);

/* Loads definitions from a file of `cheevo <id> <memaddr> <title>` lines (the
 * one tools/ra_fetch.py generates). Returns how many were registered, or -1 if
 * the file could not be opened. Kept separate from the config because a set is
 * 144 lines of up to 5 KB and has no business mixed in with settings. */
int ra_cheevos_load_file(const char *path);

/*
 * The RetroAchievements game id the set carried, or 0 if it carried none.
 *
 * NOT the disc ID. RetroAchievements numbers games on its own (Mega Man Powered
 * Up is 3582) and startsession/ping identify them by that number. The disc ID
 * only serves to pick the file.
 */
u32 ra_cheevos_game_id(void);

/*
 * The game's title from the set's `game` line ("Mega Man: Powered Up"), or ""
 * if no set carried one. Never NULL.
 *
 * It travels in the HELLO so the Vita side can put it on screen. That side has
 * no other way to know it: the module name the loader reports is
 * "RockmanRockman", which is not what anybody calls the game.
 */
const char *ra_cheevos_game_title(void);

/*
 * Builds the path to a game's set: dir + DISCID + ".TXT".
 * Returns 1 if it fit whole, 0 if not (and then `out` is left empty).
 *
 * This is separate and returns success/failure because the failure mode is
 * treacherous: if the path comes out truncated, sceIoOpen fails and the symptom
 * is "0 achievements loaded", which is exactly what you see when the game has no
 * set at all. A truncated path would disguise itself as "game without
 * achievements" and nobody would go looking.
 *
 * Adds the '/' if the directory does not carry one, because writing
 * `cheevos_dir ms0:/RA` in the config is the natural thing to do and should not
 * break anything.
 *
 * The disc ID is used AS IS. On hardware it arrives uppercase (measured:
 * "ULUS10091" from disc0:/UMD_DATA.BIN) and tools/ra_fetch.py writes the file
 * uppercase to match; nothing is transformed here because inventing a
 * normalisation without knowing whether the filesystem is case-sensitive would
 * be guessing.
 */
int ra_cheevos_path_for_game(char *out, unsigned int out_size,
			     const char *dir, const char *disc_id);

/* Parses everything stored. Logs each definition with its size and each error
 * with its code -- an achievement that fails to parse has to say so, not vanish.
 * Returns how many ended up active. */
int ra_cheevos_parse_all(void);

/* One evaluation step. Call once per poll. */
void ra_cheevos_poll(void);

int ra_cheevos_count(void);
int ra_cheevos_active(void);
int ra_cheevos_unlocked(void);
/* Bytes of the definition pool in use, for the log. */
unsigned ra_cheevos_pool_used(void);

#endif /* RA_PSP_CHEEVOS_H */
