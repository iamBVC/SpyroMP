/* src/native/game/mp/boss.c — multiplayer: the bosses.
 *
 * A boss is a level actor like the others (actors.c): the game of the player
 * nearest to it runs it, so it goes after that player, and the other games
 * take its position and animation. Its fight lives in more than that,
 * though: its mode, its state block (phase, timers, the stage reached) and
 * the progress along its path. The game that runs it sends those too, and
 * the others take them, so every game is at the same point of the fight.
 * The host decides which game runs each boss (mp_net.c), so two games never
 * both think they do.
 *
 * Every game still runs the boss's update: that is what plays its camera
 * shots, spawns its shots and rocks and hurts a dragon in reach. In the
 * games that do not run it, the boss sees the dragon of the player who does
 * (the nearest) in place of the local one, for its own update only
 * (MpActorBegin / MpBossEnd, called by the levels' actor loops): so it
 * makes the same choices and goes after that player in every game. What it
 * did to the dragon it saw is undone unless the local one is next to it. A
 * state in the mode this game's boss has just left is an old one still on
 * its way: it is not taken (that would play the change twice).
 *
 * Hits: whether one counts often depends on where the dragon stands (behind
 * Doctor Shemp, in Blowhard's sight), so the game of the player who hit the
 * boss judges it: it takes the boss over for a while (mp_claim), and the
 * others do not apply that hit themselves. */

#include "actor_modes.h"
#include "actor_states.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"
#include "sparx.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_claim") void host_mp_claim(int idx);
MP_HOST("mp_hit_out") void host_mp_hit_out(int idx, int bits);
MP_HOST("mp_boss_out") void host_mp_boss_out(int idx, const void *data, int len);
MP_HOST("mp_boss_in") int host_mp_boss_in(int *idx, void *buf, int max);
MP_HOST("mp_boss_target") int host_mp_boss_target(int idx, int *out);

int MpIsMob(int type); /* mobs.c */
int MpBotIgnores(const Actor *a); /* bot.c */

#define MP_BOSS_MAX 512
/* Frames a mode change holds off states still in the mode left. */
#define MP_BOSS_AHEAD 30

typedef struct BossDesc {
  short level;
  short type;
  short len;           /* state block bytes shared */
  short paths[6];      /* PathData pointers in the state block, -1 ends */
  short keep[3];       /* fields (4 bytes) each game keeps its own, -1 ends */
  int *globals[2];     /* level words that go with the fight */
  short gems;          /* field with the next gem holder a hit releases (an
                          actor index, -1 none), 0 when it has none */
} BossDesc;

static const BossDesc s_bosses[] = {
    /* Toasty: GuardState; the stage is its health. */
    {LEVEL_TOASTY, ACTOR_TYPE_ALARM_POST_GUARD, 0x2C,
     {0x00, 0x04, -1}, {-1}, {0, 0}, 0x28},
    /* Doctor Shemp: ShempState; cam points at level data. */
    {LEVEL_DOCTOR_SHEMP, ACTOR_TYPE_DOCTOR_SHEMP, 0x48,
     {0x20, -1}, {0x24, -1}, {0, 0}, 0x3C},
    /* Blowhard: BlowhardState up to its sound box; minion is a spawned
       rider, each game's own. The progress words bring the phase back after
       a respawn. */
    {LEVEL_BLOWHARD, ACTOR_TYPE_BLOWHARD, 0x74,
     {0x14, 0x30, 0x34, 0x38, 0x3C, 0x40}, {0x48, -1},
     {&g_nLevelProgress, &g_nLevelProgressCheckpoint}, 0x64},
    /* Metalhead: MetalheadState; his pods are his health (actors.c). */
    {LEVEL_METALHEAD, ACTOR_TYPE_METALHEAD, 0x54, {0x04, -1}, {-1}, {0, 0}},
    /* Jacques: JacquesState; the rock in hand is each game's own. */
    {LEVEL_JACQUES, ACTOR_TYPE_JACQUES, 0x58, {0x00, -1}, {0x3C, 0x44, -1},
     {0, 0}},
    /* Gnasty Gnorc: GnastyState up to the bomb trails (each game's own). */
    {LEVEL_GNASTY_GNORC, ACTOR_TYPE_GNASTY_GNORC, 0xE0,
     {0x00, 0x04, 0x08, -1}, {0xC8, -1}, {0, 0}},
};
#define MP_N_BOSSES ((int)(sizeof(s_bosses) / sizeof(s_bosses[0])))

/* The blob: type, mode, subMode, how far it shows and runs, two spare bytes,
   the state block, each path's head (cur .. dir), the level words. */
#define MP_PATH_HEAD 7

static int s_level = -1;
static int s_clock;
static unsigned char s_seen[256];
static unsigned char s_mode[256];
static unsigned char s_left[256]; /* the mode before s_mode */
static int s_change_at[256];
static unsigned char s_first[256]; /* the mode a run of quick changes began in */
static int s_first_at[256];
static int s_got_at[256]; /* when another game last sent its state */
static unsigned char s_in_step[256]; /* ... and it was taken */
static int s_reloaded;    /* the level was loaded (again) since */

static const BossDesc *FindBoss(int type) {
  int k;

  for (k = 0; k < MP_N_BOSSES; k++) {
    if (s_bosses[k].level == g_nActiveLevelId && s_bosses[k].type == type) {
      return &s_bosses[k];
    }
  }
  return 0;
}

/* Used by actors.c: a boss's hits are judged by the hitter's game. */
int MpIsBoss(const Actor *a) {
  return FindBoss(a->type) != 0;
}

/* Hook: the level's actors were just loaded, on arrival or after a death: the
   boss is as the level starts, and that is not a change of its mode. */
void MpBossReloaded(void) {
  s_reloaded = 1;
}

/* Used by actors.c: this game's boss IDX is in the mode its runner has it in,
   so its animation can be taken. Out of step, this game's own code would blend
   it with one of another model (Toasty has three), which reads past them. */
int MpBossInStep(int idx) {
  return s_in_step[idx];
}

/* Used by kills.c: another game is still running boss IDX. */
#define MP_BOSS_RUNNING 120 /* frames without a state */
int MpBossRunsElsewhere(int idx) {
  return s_got_at[idx] != 0 && s_clock - s_got_at[idx] < MP_BOSS_RUNNING;
}

/* actors.c: this game's dragon hit actor IDX, a boss. */
void MpClaimBoss(int idx) {
  host_mp_claim(idx);
}

static int IsKept(const BossDesc *d, int off) {
  int k;

  for (k = 0; k < 3 && d->keep[k] >= 0; k++) {
    if (off >= d->keep[k] && off < d->keep[k] + 4) {
      return 1;
    }
  }
  for (k = 0; k < 6 && d->paths[k] >= 0; k++) {
    if (off >= d->paths[k] && off < d->paths[k] + 4) {
      return 1;
    }
  }
  return 0;
}

static int NumPaths(const BossDesc *d) {
  int k = 0;

  while (k < 6 && d->paths[k] >= 0) {
    k++;
  }
  return k;
}

static int BlobLen(const BossDesc *d) {
  return 8 + d->len + NumPaths(d) * (4 + MP_PATH_HEAD) + 2 * 4;
}

static int Build(const BossDesc *d, const Actor *a, int idx,
                 unsigned char *out) {
  const unsigned char *st = (const unsigned char *)a->state;
  int o = 8, k;

  out[0] = (unsigned char)(a->type & 0xFF);
  out[1] = (unsigned char)(a->type >> 8);
  out[2] = a->mode;
  out[3] = a->subMode;
  /* Toasty's partner is hidden until the hand-off shows it. */
  out[4] = a->cullRadius;
  out[5] = a->updateDist;
  out[6] = out[7] = 0;
  __builtin_memcpy(out + o, st, (unsigned)d->len);
  o += d->len;
  for (k = 0; k < NumPaths(d); k++) {
    const unsigned char *path = *(unsigned char *const *)(st + d->paths[k]);

    __builtin_memcpy(out + o, st + d->paths[k], 4);
    if (path != 0) {
      __builtin_memcpy(out + o + 4, path + 1, MP_PATH_HEAD);
    } else {
      __builtin_memset(out + o + 4, 0, MP_PATH_HEAD);
    }
    o += 4 + MP_PATH_HEAD;
  }
  for (k = 0; k < 2; k++) {
    int v = d->globals[k] != 0 ? *d->globals[k] : 0;

    __builtin_memcpy(out + o, &v, 4);
    o += 4;
  }
  return o;
}

/* The holders the runner's hits released since the last state, from OLD up to
   NEXT, come to the boss as they do there: their gems then drop where he was
   hit once the holders go from this game (kills.c), not where the level keeps
   them. */
static void MoveGems(const Actor *boss, int old, int next) {
  int n = g_pActorPoolDynBase - g_pActorListBase, k;

  for (k = 0; k < 8 && old != next && old >= 0 && old < n; k++) {
    Actor *h = &g_pActorListBase[old];

    if (h->type != ACTOR_TYPE_GEM_HOLDER || h->state == 0) {
      return;
    }
    if (h->mode < ACTOR_MODE_DORMANT) {
      h->posX = boss->posX;
      h->posY = boss->posY;
      h->posZ = boss->posZ;
    }
    old = ((const GemHolderState *)h->state)->next;
  }
}

static void Apply(const BossDesc *d, Actor *a, int idx,
                  const unsigned char *in) {
  unsigned char *st = (unsigned char *)a->state;
  unsigned char *local[6];
  int o = 8, k, n = NumPaths(d);

  s_in_step[idx] = 0;
  if (in[2] != a->mode &&
      ((in[2] == s_left[idx] &&
        s_clock - s_change_at[idx] < MP_BOSS_AHEAD) ||
       (in[2] == s_first[idx] &&
        s_clock - s_first_at[idx] < MP_BOSS_AHEAD))) {
    return; /* from before a change this game just made */
  }
  if (d->gems != 0) {
    int next;

    __builtin_memcpy(&next, in + o + d->gems, 4);
    MoveGems(a, *(const int *)(st + d->gems), next);
  }
  for (k = 0; k < n; k++) {
    local[k] = *(unsigned char **)(st + d->paths[k]);
  }
  for (k = 0; k < d->len; k++) {
    if (!IsKept(d, k)) {
      st[k] = in[o + k];
    }
  }
  o += d->len;
  /* The paths: the same level data in every game, so a pointer the sender
     has is one of this game's (Gnasty swaps his escape paths). */
  for (k = 0; k < n; k++) {
    unsigned char *want;
    int j;

    __builtin_memcpy(&want, in + o, 4);
    for (j = 0; j < n; j++) {
      if (local[j] == want) {
        *(unsigned char **)(st + d->paths[k]) = want;
        break;
      }
    }
    if (j < n && want != 0) {
      __builtin_memcpy(want + 1, in + o + 4, MP_PATH_HEAD);
    }
    o += 4 + MP_PATH_HEAD;
  }
  for (k = 0; k < 2; k++) {
    if (d->globals[k] != 0) {
      __builtin_memcpy(d->globals[k], in + o, 4);
    }
    o += 4;
  }
  if (in[2] != a->mode) {
    s_change_at[idx] = s_clock - MP_BOSS_AHEAD; /* not this game's change */
  }
  a->mode = in[2];
  a->subMode = in[3];
  a->cullRadius = in[4];
  a->updateDist = in[5];
  if (a->type == ACTOR_TYPE_ALARM_POST_GUARD && a->mode == APGUARD_HANDED_OFF) {
    a->collision = 0; /* as his hand-off leaves him */
  }
  s_mode[idx] = in[2];
  s_in_step[idx] = 1;
}

/* Spyro's block as the actors read it (SpyroObj), up to its camera path. */
#define MP_SPY_BYTES 0x24C
#define MP_SPY_ROT 0x0E   /* bodyRotZ */
#define MP_NEAR_XY 0x1400 /* the local dragon shares what the boss does to */
#define MP_NEAR_Z 0x1000  /* the one it sees when this close to it */

static int s_swapped;
static int s_mob; /* the actor that sees another dragon is no boss */
static int s_seen_pos[3];
static unsigned char s_spy_saved[MP_SPY_BYTES];
static int s_cinematic_saved; /* g_nCinematicActive before the boss ran */
/* Gnasty's defeat hides the dragon that beat him and puts a stand-in there:
   that of the player who did, not the local one. What he sees as hidden
   stays set for him, or he would make a stand-in every frame. */
static int s_hidden_saved; /* g_nSpyroDrawSuppressed before the boss ran */
static int s_hidden_seen;  /* and as he left it */

/* Hook: the levels' actor loops, before each actor and after the last
   (and actors.c before its own work). Puts the local dragon back. */
void MpBossEnd(void) {
  unsigned char *spy = (unsigned char *)g_anSpyroWorldPos;
  const int *mine = (const int *)s_spy_saved;
  int dx, dy, dz;

  if (!s_swapped) {
    return;
  }
  s_swapped = 0;
  s_hidden_seen = g_nSpyroDrawSuppressed;
  g_nSpyroDrawSuppressed = s_hidden_saved;
  dx = mine[0] - s_seen_pos[0];
  dy = mine[1] - s_seen_pos[1];
  dz = mine[2] - s_seen_pos[2];
  if (dx < 0) dx = -dx;
  if (dy < 0) dy = -dy;
  if (dz < 0) dz = -dz;
  if (!s_mob && dx < MP_NEAR_XY && dy < MP_NEAR_XY && dz < MP_NEAR_Z) {
    /* Next to it: hit, pushed and filmed alike. */
    __builtin_memcpy(spy, s_spy_saved, 12);
    spy[MP_SPY_ROT] = s_spy_saved[MP_SPY_ROT];
  } else {
    /* Far: none of it, camera shots and frozen controls included (the
       requests live in the block, the shot's flag next to it). */
    __builtin_memcpy(spy, s_spy_saved, MP_SPY_BYTES);
    g_nCinematicActive = s_cinematic_saved;
  }
}

/* An enemy sees this game's dragon this near, whoever runs it. */
#define MP_MOB_NEAR 0x800

/* Hook: the levels' actor loops, before each actor's update. */
void MpActorBegin(Actor *a) {
  unsigned char *spy = (unsigned char *)g_anSpyroWorldPos;
  int seen[4], mob;

  MpBossEnd();
  mob = 1;
  if (MpBotIgnores(a)) {
    /* Nobody is near it. */
    seen[0] = a->posX + 0x40000;
    seen[1] = a->posY;
    seen[2] = a->posZ;
    seen[3] = 0;
  } else if (a < g_pActorListBase || a >= g_pActorPoolDynBase ||
      a->mode >= ACTOR_MODE_DORMANT ||
      (!(mob = MpIsMob(a->type)) && FindBoss(a->type) == 0) ||
      (mob && ApproxDist2D(&a->posX, g_anSpyroWorldPos) < MP_MOB_NEAR) ||
      !host_mp_boss_target((int)(a - g_pActorListBase), seen)) {
    return;
  }
  __builtin_memcpy(s_spy_saved, spy, MP_SPY_BYTES);
  s_cinematic_saved = g_nCinematicActive;
  s_hidden_saved = g_nSpyroDrawSuppressed;
  g_nSpyroDrawSuppressed =
      a->type == ACTOR_TYPE_GNASTY_GNORC && a->mode == GNASTY_DEFEATED
          ? s_hidden_seen
          : 0;
  __builtin_memcpy(s_seen_pos, seen, 12);
  __builtin_memcpy(spy, seen, 12);
  spy[MP_SPY_ROT] = ((const unsigned char *)seen)[MP_SPY_ROT];
  s_swapped = 1;
  s_mob = mob;
}

/* Hook: each gameplay frame, after the actors' update (actors.c). */
void MpBossFrame(void) {
  static unsigned char buf[MP_BOSS_MAX];
  Actor *a;
  int i, n, idx;

  if (g_nActiveLevelId != s_level || s_reloaded) {
    s_level = g_nActiveLevelId;
    s_reloaded = 0;
    for (i = 0; i < 256; i++) {
      s_seen[i] = 0;
      s_got_at[i] = 0;
      s_in_step[i] = 0;
    }
  }
  s_clock++;
  if (!host_mp_active()) {
    return;
  }
  /* This game's own mode changes. */
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    if (a->state == 0 || FindBoss(a->type) == 0) {
      continue;
    }
    if (!s_seen[i]) {
      s_seen[i] = 1;
      s_first_at[i] = s_clock - MP_BOSS_AHEAD;
      s_mode[i] = a->mode;
    } else if (a->mode != s_mode[i]) {
      if (s_clock - s_first_at[i] >= MP_BOSS_AHEAD) {
        s_first[i] = s_mode[i];
        s_first_at[i] = s_clock;
      }
      s_left[i] = s_mode[i];
      s_mode[i] = a->mode;
      s_change_at[i] = s_clock;
    }
  }
  /* The states another player's game sent. */
  while ((n = host_mp_boss_in(&idx, buf, MP_BOSS_MAX)) > 0) {
    const BossDesc *d;
    int type = buf[0] | buf[1] << 8;

    if (idx < 0 || idx >= 256) {
      continue;
    }
    s_got_at[idx] = s_clock;
    a = &g_pActorListBase[idx];
    d = FindBoss((short)type);
    if (a >= g_pActorPoolDynBase || d == 0 || a->type != type ||
        a->state == 0 || a->mode >= ACTOR_MODE_DORMANT || n != BlobLen(d)) {
      continue;
    }
    Apply(d, a, idx, buf);
  }
  /* The ones this game runs (the host sends only those; it also learns
     from this which actors are bosses). */
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    const BossDesc *d = FindBoss(a->type);

    if (d != 0 && a->state != 0 && a->mode < ACTOR_MODE_DORMANT) {
      host_mp_boss_out(i, buf, Build(d, a, i, buf));
    }
  }
}

/* Test hooks (src/native/host/mp_net.c, SPYROMP_TEST_SCENE=frame:12:0):
   KIND 12 flames the level's boss as this game's dragon would (1 when
   done); KIND 0x10000 + D puts this game's dragon D units east of it
   (SPYROMP_TEST_NEAR=frame:D); KIND 13 gives its index << 16 | mode << 8 | first state word's low
   byte, plus 1 (0 for none). */
__attribute__((export_name("native_mp_test_boss"))) int
native_mp_test_boss(int kind) {
  Actor *a;
  int i;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  if (kind == 18) { /* keeps the test dragon alive */
    g_nSparxHealth = SPARX_GOLD;
    return 1;
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    if (a->mode >= ACTOR_MODE_DORMANT || a->state == 0 ||
        FindBoss(a->type) == 0) {
      continue;
    }
    if (kind >= 0x10000) { /* puts this dragon KIND - 0x10000 units east */
      g_anSpyroWorldPos[0] = a->posX + (kind - 0x10000);
      g_anSpyroWorldPos[1] = a->posY;
      g_anSpyroWorldPos[2] = a->posZ + 0x200;
      return 1;
    }
    if (kind == 12) {
      a->flags |= ACTOR_HIT_FLAME;
      host_mp_hit_out(i, ACTOR_HIT_FLAME);
      host_mp_claim(i);
      return 1;
    }
    return (i << 16 | a->mode << 8 | (*(int *)a->state & 0xFF)) + 1;
  }
  return 0;
}
