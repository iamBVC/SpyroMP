/* src/native/game/mp/mobs.c — multiplayer: how enemies think.
 *
 * The game of the player nearest to an enemy runs it (actors.c), and the
 * others take its position and animation. That alone leaves every game with
 * a mind of its own for it: here it still sleeps, there it charges. So the
 * runner sends that too, for the types below: the mode, the sub-mode, the
 * state block and how far it is along its paths. A game that takes the enemy
 * over goes on from there.
 *
 * A state block is level data, at the same address in every game. Its length
 * is not kept anywhere: it runs up to the next thing some pointer of the
 * level points at (MpNoteReloc sees them all being made). Words that hold a
 * pointer stay each game's own.
 *
 * Every game still runs the enemy's update, for its sounds, its shots and
 * the hits it deals. In a game that does not run it, it sees the dragon of
 * the player who does (MpActorBegin, before each actor's update), unless the
 * local one is next to it; what it does to the dragon it saw is undone. */

#include "actor_modes.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_owner") int host_mp_owner(int idx);
MP_HOST("mp_my_id") int host_mp_my_id(void);
MP_HOST("mp_mob_out") int host_mp_mob_out(int idx, const void *data, int len);
MP_HOST("mp_mob_in") int host_mp_mob_in(int *idx, void *buf, int max);
int printf(const char *fmt, ...);
void MpTakeDefeat(Actor *a, int idx); /* kills.c */

static const short s_types[] = {
    ACTOR_TYPE_BIG_CHARGING_RAM,
    ACTOR_TYPE_BIG_LUNGING_GUARD,
    ACTOR_TYPE_BOLT_CASTER,
    ACTOR_TYPE_BOLT_GUARD,
    ACTOR_TYPE_BOLT_SENTRY,
    ACTOR_TYPE_BOMB_LOBBER,
    ACTOR_TYPE_BOULDER_THROWER,
    ACTOR_TYPE_BOULDER_THROWER_B,
    ACTOR_TYPE_BRAWLER,
    ACTOR_TYPE_BURST_GUNNER,
    ACTOR_TYPE_CARRIED_THROWER,
    ACTOR_TYPE_CHARGING_GUARD,
    ACTOR_TYPE_CHARGING_RAM,
    ACTOR_TYPE_CHARGING_YAK,
    ACTOR_TYPE_CHASING_PATH_GUARD,
    ACTOR_TYPE_CHUNK_OPERATOR,
    ACTOR_TYPE_CIRCLING_BIRD,
    ACTOR_TYPE_FENCE_CAPTAIN,
    ACTOR_TYPE_FENCE_GUARD,
    ACTOR_TYPE_FLEEING_WALKER,
    ACTOR_TYPE_FLOCK_LEADER,
    ACTOR_TYPE_GATEKEEPER,
    ACTOR_TYPE_GATEKEEPER_B,
    ACTOR_TYPE_GRABBER,
    ACTOR_TYPE_GRABBER_LOOKOUT,
    ACTOR_TYPE_GRAZING_CRITTER,
    ACTOR_TYPE_GUARD_CAPTAIN,
    ACTOR_TYPE_GUARD_LOOKOUT,
    ACTOR_TYPE_GUARD_PAIR,
    ACTOR_TYPE_GUNNER,
    ACTOR_TYPE_HATCH_CARRIER,
    ACTOR_TYPE_HOPPING_CRITTER,
    ACTOR_TYPE_HUMMING_BELL,
    ACTOR_TYPE_LOB_GUNNER,
    ACTOR_TYPE_LOOT_CRITTER,
    ACTOR_TYPE_LUNGER,
    ACTOR_TYPE_LUNGING_GUARD,
    ACTOR_TYPE_LURKER,
    ACTOR_TYPE_MOUNT,
    ACTOR_TYPE_PARTNER_BOUNCER,
    ACTOR_TYPE_PATH_CHARGER,
    ACTOR_TYPE_PATH_ENEMY,
    ACTOR_TYPE_PATH_GUARD,
    ACTOR_TYPE_PATH_PATROLLER,
    ACTOR_TYPE_PATH_RUNNER,
    ACTOR_TYPE_PATH_RUNNER + 1,
    ACTOR_TYPE_PATH_SNOWBALL_THROWER,
    ACTOR_TYPE_PATH_SNOWBALL_THROWER + 1,
    ACTOR_TYPE_PATH_WALKER,
    ACTOR_TYPE_PATROL_WARD,
    ACTOR_TYPE_POST_GRABBER,
    ACTOR_TYPE_POST_GUARD,
    ACTOR_TYPE_REARING_CRITTER,
    ACTOR_TYPE_ROAMING_CRITTER,
    ACTOR_TYPE_ROAMING_RAM,
    ACTOR_TYPE_ROAMING_RAM_QUIET,
    ACTOR_TYPE_ROCK_THROWER,
    ACTOR_TYPE_ROUSED_SENTRY,
    ACTOR_TYPE_RUNNER_SPAWNER,
    ACTOR_TYPE_SENTINEL,
    ACTOR_TYPE_SENTRY,
    ACTOR_TYPE_SHEMP_GUARD,
    ACTOR_TYPE_SHEMP_LOOKOUT,
    ACTOR_TYPE_SHEPHERD,
    ACTOR_TYPE_SHOOTER,
    ACTOR_TYPE_SOLDIER,
    ACTOR_TYPE_SOLDIER_B,
    ACTOR_TYPE_SORCERER,
    ACTOR_TYPE_SPINNER,
    ACTOR_TYPE_SWEEP_GUNNER,
    ACTOR_TYPE_SWOOPER,
    ACTOR_TYPE_TETHERED_GUARD,
    ACTOR_TYPE_TETHER_KEEPER,
    ACTOR_TYPE_TOUGH_RAM,
    ACTOR_TYPE_TWO_PATH_RUNNER,
    ACTOR_TYPE_VILLAGER,
    ACTOR_TYPE_WANDERING_CRITTER,
    ACTOR_TYPE_WANDERING_CRITTER_B,
    ACTOR_TYPE_WANDERING_CRITTER_C,
    ACTOR_TYPE_WAR_DRUM,
    ACTOR_TYPE_OVERHEAD_THROWER,
    ACTOR_TYPE_SINGING_PATH_WALKER,
    ACTOR_TYPE_CANNON,
    ACTOR_TYPE_BLASTABLE_PATH_SMOKER,
};
#define N_TYPES ((int)(sizeof(s_types) / sizeof(s_types[0])))

#define MAX_WORDS 40
#define MAX_PATHS 2
#define MOB_MAX (6 + 4 * MAX_WORDS + MAX_PATHS * 12)
#define MP_MOB_EVERY 6    /* frames between looks at a state that only ticks */
#define MP_MOB_REFRESH 30 /* frames before an unchanged one goes out again */
/* Frames a mode change made here holds off states still in the mode left. */
#define MP_MOB_AHEAD 20
/* Frames a defeat in the runner's game waits for the hit to do it here. */
#define MP_MOB_DEFEAT 12
/* Not every end is a defeat the game notes (a ram a barrel blew up): one that
   is gone from its runner's game is said to be, this many times over, and
   goes here once its own end has had this long to play. */
#define MP_MOB_GONE_SENDS 5
#define MP_MOB_GONE (3 * 30)

/* --- the lengths of the state blocks -------------------------------------- */

#define MAX_TARGETS 8192
static unsigned int s_targets[MAX_TARGETS];
static int s_n_targets;
static unsigned char s_words[256]; /* per loaded actor, 0: not shared */

int MpIsMob(int type) {
  int i;

  for (i = 0; i < N_TYPES; i++) {
    if (s_types[i] == type) {
      return 1;
    }
  }
  return 0;
}

/* Hooks: BuildLoadedLevelRuntime, before it turns the level's offsets into
   pointers, and for each one. */
void MpBeginReloc(void) {
  s_n_targets = 0;
}

void MpNoteReloc(unsigned int to) {
  if (s_n_targets < MAX_TARGETS) {
    s_targets[s_n_targets++] = to;
  }
}

/* Hook: the level's actors were just loaded (MpScanLevel, progress.c). */
void MpMeasureMobs(void) {
  int i, k;
  Actor *a;

  for (i = 0; i < 256; i++) {
    s_words[i] = 0;
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a->mode != ACTOR_MODE_END;
       i++, a++) {
    unsigned int st = (unsigned int)a->state, end = st + 4 * MAX_WORDS;

    if (st == 0 || !MpIsMob(a->type)) {
      continue;
    }
    for (k = 0; k < s_n_targets; k++) {
      if (s_targets[k] > st && s_targets[k] < end) {
        end = s_targets[k];
      }
    }
    s_words[i] = (unsigned char)((end - st) >> 2);
  }
}

static int IsTarget(unsigned int p) {
  int k;

  for (k = 0; k < s_n_targets; k++) {
    if (s_targets[k] == p) {
      return 1;
    }
  }
  return 0;
}

/* Loaded actor IDX was defeated in this visit. */
static int Killed(int idx) {
  return (g_anLiveKillBitmap[idx >> 5] >> (idx & 31)) & 1;
}

static int IsPointer(unsigned int v) {
  return v >= 0x80000000u && v < 0x80200000u;
}

/* The word is a path of this level: a count, a place in it and a step. */
static int IsPath(unsigned int v) {
  const PathData *p = (const PathData *)v;

  return IsPointer(v) && (v & 3) == 0 && p->count > 0 && p->cur < p->count &&
         p->dir >= -1 && p->dir <= 1 && IsTarget(v);
}

/* --- out and in ----------------------------------------------------------- */

static int s_level = -1;
static int s_clock;
static unsigned char s_mode[256];  /* as last seen here */
static unsigned char s_left[256];  /* the mode before it */
static int s_change_at[256];
static unsigned char s_first[256]; /* the mode a run of quick changes began in */
static int s_first_at[256];
static unsigned char s_ran[256];  /* alive and run here a frame ago */
static unsigned char s_gone_left[256]; /* times still to say it is gone */
static int s_gone_at[256];   /* when its runner said it was, 0 not */
static int s_hit_at[256];    /* when a hit began to wait for its update, 0 none */
static int s_killed_at[256]; /* when its defeat elsewhere was heard of, 0 none */
static unsigned char s_seen[256];
static unsigned char s_sent[256][MOB_MAX];
static unsigned char s_sent_len[256];
static int s_sent_at[256];

/* Hook: the level's actors are loaded again (spawned.c). */
void MpMobsReloaded(void) {
  s_level = -1;
}

/* type u16, mode, sub-mode, words, paths (and MOB_KILLED); the words; the
   paths (their address, then the first 8 bytes). */
#define MOB_KILLED 0x80
static int Build(const Actor *a, int idx, unsigned char *out) {
  const unsigned int *st = (const unsigned int *)a->state;
  int n = s_words[idx], k, o = 6, paths = 0;

  out[0] = (unsigned char)(a->type & 0xFF);
  out[1] = (unsigned char)(a->type >> 8);
  out[2] = a->mode;
  out[3] = a->subMode;
  out[4] = (unsigned char)n;
  __builtin_memcpy(out + o, st, 4 * (unsigned)n);
  o += 4 * n;
  for (k = 0; k < n && paths < MAX_PATHS; k++) {
    if (IsPath(st[k])) {
      __builtin_memcpy(out + o, &st[k], 4);
      __builtin_memcpy(out + o + 4, (const void *)st[k], 8);
      o += 12;
      paths++;
    }
  }
  out[5] = (unsigned char)(paths | (Killed(idx) ? MOB_KILLED : 0));
  return o;
}

/* This game updates the actor: one too far from its dragon stands still. */
int MpIsActive(const Actor *a) {
  Actor **p = g_apActiveActorList;

  while (*p != 0) {
    if (*p++ == a) {
      return 1;
    }
  }
  return 0;
}

static void Apply(Actor *a, int idx, const unsigned char *in, int len) {
  unsigned int *st = (unsigned int *)a->state;
  int n = in[4], paths = in[5] & ~MOB_KILLED, k, o = 6;

  if (n != s_words[idx] || len != 6 + 4 * n + 12 * paths) {
    return;
  }
  /* A defeat is played by each game from the hit itself, which leaves its
     gems: not taken from the mode, unless the hit did not do it here. */
  if ((a->flags & ACTOR_HIT_BY_SPYRO) != 0) {
    if (s_hit_at[idx] == 0) {
      s_hit_at[idx] = s_clock;
    }
    if (s_clock - s_hit_at[idx] < MP_MOB_DEFEAT) {
      return;
    }
    a->flags &= ~ACTOR_HIT_BY_SPYRO; /* not updated here: too late for it */
  }
  s_hit_at[idx] = 0;
  if (((in[5] & MOB_KILLED) != 0) != Killed(idx)) {
    if (Killed(idx)) {
      return; /* defeated here, its runner is yet to hear */
    }
    if (s_killed_at[idx] == 0) {
      s_killed_at[idx] = s_clock;
    }
    if (s_clock - s_killed_at[idx] < MP_MOB_DEFEAT || !MpIsActive(a)) {
      return; /* out of sight, it just goes (kills.c) */
    }
    MpTakeDefeat(a, idx);
  }
  if (in[2] != a->mode &&
      ((in[2] == s_left[idx] &&
        s_clock - s_change_at[idx] < MP_MOB_AHEAD) ||
       (in[2] == s_first[idx] &&
        s_clock - s_first_at[idx] < MP_MOB_AHEAD))) {
    return; /* from before a change this game just made */
  }
  for (k = 0; k < n; k++, o += 4) {
    unsigned int v;

    __builtin_memcpy(&v, in + o, 4);
    if (!IsPointer(v) && !IsPointer(st[k])) {
      st[k] = v;
    }
  }
  for (k = 0; k < paths; k++, o += 12) {
    unsigned int p;

    __builtin_memcpy(&p, in + o, 4);
    if (IsPath(p) && *(const unsigned char *)p == in[o + 4]) {
      __builtin_memcpy((void *)p, in + o + 4, 8);
    }
  }
  if (in[2] != a->mode) {
    s_left[idx] = in[2]; /* not this game's change: nothing to hold off */
  }
  a->mode = in[2];
  a->subMode = in[3];
  s_mode[idx] = in[2];
}

/* Hook: each gameplay frame, after the actors' update and once the runners'
   positions are in (actors.c). */
void MpSyncMobs(void) {
  static unsigned char buf[MOB_MAX];
  int i, n, idx, me = host_mp_my_id();
  Actor *a;

  if (g_nActiveLevelId != s_level) {
    s_level = g_nActiveLevelId;
    for (i = 0; i < 256; i++) {
      s_seen[i] = 0;
      s_sent_len[i] = 0;
      s_killed_at[i] = 0;
      s_hit_at[i] = 0;
      s_gone_at[i] = 0;
      s_ran[i] = 0;
      s_gone_left[i] = 0;
    }
  }
  s_clock++;
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    if (s_words[i] == 0) {
      continue;
    }
    if (!s_seen[i]) {
      s_seen[i] = 1;
      s_first_at[i] = s_clock - MP_MOB_AHEAD;
      s_mode[i] = s_left[i] = a->mode;
      s_change_at[i] = -MP_MOB_AHEAD;
    } else if (a->mode != s_mode[i]) {
      if (s_clock - s_first_at[i] >= MP_MOB_AHEAD) {
        s_first[i] = s_mode[i];
        s_first_at[i] = s_clock;
      }
      s_left[i] = s_mode[i];
      s_mode[i] = a->mode;
      s_change_at[i] = s_clock;
    }
  }
  while ((n = host_mp_mob_in(&idx, buf, MOB_MAX)) > 0) {
    a = &g_pActorListBase[idx];
    if (idx < 0 || idx >= 256 || a >= g_pActorPoolDynBase || s_words[idx] == 0 ||
        a->mode >= ACTOR_MODE_DORMANT || a->state == 0 ||
        a->type != (short)(buf[0] | buf[1] << 8)) {
      continue;
    }
    if (buf[2] >= ACTOR_MODE_DORMANT) {
      if (s_gone_at[idx] == 0) {
        s_gone_at[idx] = s_clock;
      }
      continue;
    }
    s_gone_at[idx] = 0;
    Apply(a, idx, buf, n);
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    int changed;

    if (s_words[i] == 0) {
      continue;
    }
    if (a->mode >= ACTOR_MODE_DORMANT) {
      /* A defeat goes with the defeated ones (kills.c). */
      if (s_ran[i] && !Killed(i)) {
        s_gone_left[i] = MP_MOB_GONE_SENDS;
      }
      s_ran[i] = 0;
      s_gone_at[i] = 0;
      if (s_gone_left[i] > 0 && (s_clock + i) % MP_MOB_EVERY == 0) {
        buf[0] = (unsigned char)(a->type & 0xFF);
        buf[1] = (unsigned char)(a->type >> 8);
        buf[2] = ACTOR_MODE_DORMANT;
        buf[3] = buf[4] = buf[5] = 0;
        host_mp_mob_out(i, buf, 6);
        s_gone_left[i]--;
      }
    } else if (s_gone_at[i] != 0 && s_clock - s_gone_at[i] > MP_MOB_GONE) {
      printf("mp: enemy %d gone as in its runner's game\n", i);
      s_gone_at[i] = 0;
      DespawnActorRecord(a);
    }
    s_ran[i] = a->mode < ACTOR_MODE_DORMANT && host_mp_owner(i) == me;
    if ( a->mode >= ACTOR_MODE_DORMANT || a->state == 0 ||
        host_mp_owner(i) != me) {
      s_sent_len[i] = 0;
      continue;
    }
    changed = s_sent_len[i] == 0 || s_sent[i][2] != a->mode ||
              s_sent[i][3] != a->subMode;
    if (!changed && (s_clock + i) % MP_MOB_EVERY != 0) {
      continue;
    }
    n = Build(a, i, buf);
    if (!changed && n == s_sent_len[i] &&
        __builtin_memcmp(buf, s_sent[i], (unsigned)n) == 0 &&
        s_clock - s_sent_at[i] < MP_MOB_REFRESH) {
      continue;
    }
    if (host_mp_mob_out(i, buf, n)) {
      __builtin_memcpy(s_sent[i], buf, (unsigned)n);
      s_sent_len[i] = (unsigned char)n;
      s_sent_at[i] = s_clock;
    }
  }
}
