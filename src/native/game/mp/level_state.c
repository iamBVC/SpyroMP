/* src/native/game/mp/level_state.c — multiplayer: the state of the level.
 *
 * Doors, bridges, lifts and other moving scenery are world chunk
 * animations: nine tables (from g_nWorldAnimTextureFrameCount, a count and a
 * list of entries each) whose entries hold a flags byte (halted or running),
 * the current step and a delay. Switches and the props they drive keep what
 * happened in their actor's mode and sub-mode.
 *
 * Each player sends what changed in its game since the level was loaded:
 * the chunk animations that were started or moved to another step, and the
 * mode of the actors outside the kill groups that still stand where they
 * were loaded (switches, props; an enemy's defeat is kills.c's). Another game takes such a change
 * when it still has that piece as the level was loaded, once the change has
 * stood for MP_LEVEL_WAIT frames (MP_ACTOR_WAIT for an actor): so a player who joins, arrives later or
 * respawns finds the doors the group opened open, and the switches pressed,
 * and a door opened in one game while the other player was elsewhere opens
 * in that game too. Something changed in both games is left to each. */

#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_level_out") void host_mp_level_out(const void *data, int len);
MP_HOST("mp_level_in") int host_mp_level_in(int slot, void *buf, int max);
int printf(const char *fmt, ...);
int MpIsBoss(const Actor *a); /* boss.c: a boss's fight is the boss sync's */
int MpIsMob(int type);        /* mobs.c: and an enemy's that one's */

#define MP_LEVEL_EVERY 15         /* frames between sends and looks */
#define MP_LEVEL_WAIT (2 * 30)    /* frames a change stands before it is taken */
/* An actor's mode, longer: a prop stays in the one it reached, an enemy
   standing still goes through its own and back. */
#define MP_ACTOR_WAIT (5 * 30)
#define MP_LEVEL_SLOTS 16         /* players (mp_net.h MP_MAX_PLAYERS) */
/* Frames after a load in which the scenery comes to rest: gates that shut
   as the level starts (Toasty's) are as loaded once they are shut. */
#define MP_LEVEL_REST (3 * 30)
#define N_TABLES 9
#define MAX_ENTRIES 1024
#define MAX_BLOB 1400
#define CHUNK_HALTED 0x2

static int s_level = -1;
static int s_ok;                     /* the tables fit: in use */
static int s_clock;
static int s_counts[N_TABLES];
static int s_total;
static unsigned char s_base[MAX_ENTRIES][3]; /* flags, step, delay at load */
static int s_want[MAX_ENTRIES];      /* a remote change waiting, -1 none */
static int s_since[MAX_ENTRIES];     /* frame it was first seen */
static int s_nact;
static unsigned char s_abase[256][2]; /* mode, sub-mode at load */
static int s_apos[256][3];
static int s_awant[256];
static int s_asince[256];
static unsigned char s_blob[MAX_BLOB];

/* Hook: the level is loaded again, after a death too (spawned.c). */
void MpLevelStateReloaded(void) {
  s_level = -1;
}

static unsigned char *Entry(int t, int i) {
  int *tab = &g_nWorldAnimTextureFrameCount;
  unsigned char **list = (unsigned char **)tab[2 * t + 1];

  return list[i];
}

/* What a chunk animation's state means: halted at a step, or running (its
   step and delay move on their own). */
static int ChunkKey(int flags, int step) {
  return (flags & CHUNK_HALTED) ? (flags | step << 8) : flags;
}

static int IsPersonal(int type) {
  /* These only follow how near this game's own dragon or camera is. */
  return type == ACTOR_TYPE_PORTAL_NAME || type == ACTOR_TYPE_LEVEL_EXIT ||
         type == ACTOR_TYPE_CHECKPOINT || type == ACTOR_TYPE_SAVE_HOST;
}

/* An actor that may carry level state: loaded with the level, outside the
   kill groups (a switch, a prop; not an enemy, a chest or a gem, which can
   be defeated or picked up) and standing where it was loaded. */
static int Settled(int i) {
  Actor *a = &g_pActorListBase[i];

  /* Not a boss, nor Metalhead's pods, which open and close by themselves (an
     open one owns the platforms it raised). */
  return a->mode < ACTOR_MODE_DORMANT && !MpIsBoss(a) && !MpIsMob(a->type) &&
         !IsPersonal(a->type) &&
         a->type != ACTOR_TYPE_PLATFORM_POD &&
         (a->killGroup & ACTOR_KILL_GROUP_MASK) == ACTOR_KILL_GROUP_MASK &&
         a->posX == s_apos[i][0] && a->posY == s_apos[i][1] &&
         a->posZ == s_apos[i][2];
}

static void Snapshot(void) {
  int *tab = &g_nWorldAnimTextureFrameCount;
  int t, i, k = 0;
  Actor *a;

  s_ok = 1;
  for (t = 0; t < N_TABLES; t++) {
    s_counts[t] = tab[2 * t];
    if (s_counts[t] < 0 || k + s_counts[t] > MAX_ENTRIES ||
        (s_counts[t] > 0 && tab[2 * t + 1] == 0)) {
      s_ok = 0;
      return;
    }
    for (i = 0; i < s_counts[t]; i++, k++) {
      unsigned char *e = Entry(t, i);

      s_base[k][0] = e[1];
      s_base[k][1] = e[2];
      s_base[k][2] = e[3];
      s_want[k] = -1;
    }
  }
  s_total = k;
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    s_abase[i][0] = a->mode;
    s_abase[i][1] = a->subMode;
    s_apos[i][0] = a->posX;
    s_apos[i][1] = a->posY;
    s_apos[i][2] = a->posZ;
    s_awant[i] = -1;
  }
  s_nact = i;
}

/* This game's changes since the load: u16 counts[9], u16 n, n x (u8 table,
   u16 index, flags, step, delay), u16 m, m x (u8 actor, mode, sub-mode). */
static int Build(void) {
  int o = 0, t, i, k = 0, n = 0, at;

  for (t = 0; t < N_TABLES; t++) {
    s_blob[o++] = (unsigned char)s_counts[t];
    s_blob[o++] = (unsigned char)(s_counts[t] >> 8);
  }
  at = o;
  o += 2;
  for (t = 0; t < N_TABLES; t++) {
    for (i = 0; i < s_counts[t]; i++, k++) {
      unsigned char *e = Entry(t, i);

      if (ChunkKey(e[1], e[2]) == ChunkKey(s_base[k][0], s_base[k][1]) ||
          o + 6 > MAX_BLOB - 300) {
        continue;
      }
      s_blob[o++] = (unsigned char)t;
      s_blob[o++] = (unsigned char)i;
      s_blob[o++] = (unsigned char)(i >> 8);
      s_blob[o++] = e[1];
      s_blob[o++] = e[2];
      s_blob[o++] = e[3];
      n++;
    }
  }
  s_blob[at] = (unsigned char)n;
  s_blob[at + 1] = (unsigned char)(n >> 8);
  at = o;
  o += 2;
  n = 0;
  for (i = 0; i < s_nact && o + 3 <= MAX_BLOB; i++) {
    Actor *a = &g_pActorListBase[i];

    if (!Settled(i) ||
        (a->mode == s_abase[i][0] && a->subMode == s_abase[i][1])) {
      continue;
    }
    s_blob[o++] = (unsigned char)i;
    s_blob[o++] = a->mode;
    s_blob[o++] = a->subMode;
    n++;
  }
  s_blob[at] = (unsigned char)n;
  s_blob[at + 1] = (unsigned char)(n >> 8);
  return o;
}

static int U16(const unsigned char *p) { return p[0] | p[1] << 8; }

/* Takes another game's changes: the ones that have stood long enough, for
   pieces this game still has as they were loaded. 1 when scenery moved. */
static int Apply(const unsigned char *b, int len) {
  int o = 0, t, n, j, moved = 0;
  int first[N_TABLES];

  if (len < 2 * N_TABLES + 4) {
    return 0;
  }
  for (t = 0, n = 0; t < N_TABLES; t++, o += 2) {
    if (U16(b + o) != s_counts[t]) {
      return 0; /* another build of the level: nothing in common */
    }
    first[t] = n;
    n += s_counts[t];
  }
  n = U16(b + o);
  o += 2;
  for (j = 0; j < n && o + 6 <= len; j++, o += 6) {
    int i = U16(b + o + 1), k, key;
    unsigned char *e;

    t = b[o];
    if (t >= N_TABLES || i >= s_counts[t]) {
      continue;
    }
    k = first[t] + i;
    e = Entry(t, i);
    if (ChunkKey(e[1], e[2]) != ChunkKey(s_base[k][0], s_base[k][1])) {
      s_want[k] = -1; /* changed here too: this game's own */
      continue;
    }
    key = ChunkKey(b[o + 3], b[o + 4]);
    if (s_want[k] != key) {
      s_want[k] = key;
      s_since[k] = s_clock;
      continue;
    }
    if (s_clock - s_since[k] < MP_LEVEL_WAIT) {
      continue;
    }
    e[1] = b[o + 3];
    e[2] = b[o + 4];
    e[3] = b[o + 5];
    s_want[k] = -1;
    moved = 1;
  }
  if (o + 2 > len) {
    return moved;
  }
  n = U16(b + o);
  o += 2;
  for (j = 0; j < n && o + 3 <= len; j++, o += 3) {
    int i = b[o], key = b[o + 1] | b[o + 2] << 8;
    Actor *a;

    if (i >= s_nact) {
      continue;
    }
    a = &g_pActorListBase[i];
    if (!Settled(i) || a->mode != s_abase[i][0] ||
        a->subMode != s_abase[i][1]) {
      s_awant[i] = -1;
      continue;
    }
    if (s_awant[i] != key) {
      s_awant[i] = key;
      s_asince[i] = s_clock;
      continue;
    }
    if (s_clock - s_asince[i] < MP_ACTOR_WAIT) {
      continue;
    }
    a->mode = b[o + 1];
    a->subMode = b[o + 2];
    s_awant[i] = -1;
    printf("mp: actor %d (type %d) set as the group left it\n", i, a->type);
  }
  return moved;
}

/* Each gameplay frame, after the actors' update (actors.c). */
void MpSyncLevel(void) {
  static unsigned char in[MAX_BLOB];
  int slot, len, moved = 0;

  if (!host_mp_active() || g_nGamestate != GS_GAMEPLAY ||
      g_nActiveLevelId % 10 == 5 /* flight levels: flight.c */) {
    return;
  }
  if (g_nActiveLevelId != s_level) {
    s_level = g_nActiveLevelId;
    s_clock = 0;
    Snapshot();
  }
  s_clock++;
  if (s_clock <= MP_LEVEL_REST) {
    if (s_clock % MP_LEVEL_EVERY == 0) {
      Snapshot();
    }
    return;
  }
  if (!s_ok || s_clock % MP_LEVEL_EVERY != 0) {
    return;
  }
  host_mp_level_out(s_blob, Build());
  for (slot = 0; slot < MP_LEVEL_SLOTS; slot++) {
    len = host_mp_level_in(slot, in, MAX_BLOB);
    if (len > 0) {
      moved |= Apply(in, len);
    }
  }
  if (moved) {
    /* Doors and lifts to the step taken, their floors with them. */
    ResetWorldChunkAnimations();
    printf("mp: moving scenery set as the group left it\n");
  }
}

/* Test hook (SPYROMP_TEST_SCENE=frame:20:0): starts every halted chunk
   animation, as switches and doors would. The number started. */
__attribute__((export_name("native_mp_test_level"))) int
native_mp_test_level(void) {
  int *tab = &g_nWorldAnimTextureFrameCount;
  int t, i, n = 0;

  for (t = 0; t < N_TABLES; t++) {
    for (i = 0; i < tab[2 * t] && tab[2 * t + 1] != 0; i++) {
      unsigned char *e = Entry(t, i);

      if (e[1] & CHUNK_HALTED) {
        e[1] &= ~CHUNK_HALTED;
        n++;
      }
    }
  }
  return n;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:21:0): every pressure switch in the
   level as stood on (its prop's bit set). The number set. */
__attribute__((export_name("native_mp_test_switches"))) int
native_mp_test_switches(void) {
  Actor *a;
  int n = 0;

  for (a = g_pActorListBase; a < g_pActorPoolDynBase &&
                             a->mode != ACTOR_MODE_END;
       a++) {
    if (a->type == ACTOR_TYPE_PRESSURE_SWITCH && a->state != 0) {
      const int *st = (const int *)a->state;

      g_pActorListBase[st[1]].subMode |= 1 << st[0];
      n++;
    }
  }
  return n;
}
