/* src/native/game/mp/gems.c — multiplayer: where dropped gems land.
 *
 * Every game plays an enemy's or a chest's defeat and drops its gem
 * (actors.c), but the throw and the bounces are random, so each would leave
 * it somewhere else. One game leads each dropped gem, and the others take
 * its flight and the place it comes to rest.
 *
 * A gem is known by its dropper's pool index, and carries a claim: how it
 * came to be and the player whose game threw it. The game whose dragon hit
 * the dropper leads; then any game that saw it drop; then one that dropped
 * it late, for a defeat it had missed (kills.c). Between equals, the lower
 * player id. A game that follows takes the claim along with the place, so
 * the gem stays put when its thrower leaves, and a player who comes later
 * finds it where the group has it.
 *
 * Some gems fly to the dragon instead (a charge, a chest): only in the game
 * whose dragon hit the dropper. In the others the gem follows that flight,
 * out of reach, until the pickup takes it (actors.c). */

#include "actor_states.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_my_id") int host_mp_my_id(void);
MP_HOST("mp_gems_out") void host_mp_gems_out(const void *data, int len);
MP_HOST("mp_gems_in") int host_mp_gems_in(int slot, void *buf, int max);
int printf(const char *fmt, ...);

#define MP_PLAYERS 16          /* mp_net.h MP_MAX_PLAYERS */
#define MP_GEM_RECS 34         /* records per packet (mp_net.c MP_GEMS_MAX) */
#define MP_GEM_HIT (20 * 30)   /* frames a hit counts as the drop's cause */
#define MP_GEM_EVERY 15        /* frames between sends of the resting gems */
#define MP_GEM_FAST 30         /* frames a gem is sent each frame once at rest */
#define MP_GEM_STALE (4 * 30)  /* frames without news before one is let go */
#define MP_GEM_SNAP 0x800      /* further than this, put there at once */

/* How a gem came to be here, the better claim higher. */
enum { CLAIM_NONE, CLAIM_LATE, CLAIM_SEEN, CLAIM_HIT };

typedef struct GemRec {
  unsigned char idx;    /* 0 its dropper's pool index */
  unsigned char claim;  /* 1 */
  unsigned char origin; /* 2 the player whose game threw it */
  unsigned char own;    /* 3 the sender is that game */
  unsigned char subMode;  /* 4 */
  unsigned char restMode; /* 5 */
  unsigned char bounces;  /* 6 */
  unsigned char rotZ;     /* 7 */
  int pos[3];             /* 8 */
  int vel[3];             /* 20 */
  unsigned char pitch;    /* 32 */
  unsigned char yaw;      /* 33 */
  short groundTri;        /* 34 */
  int groundCode;         /* 36 */
} GemRec;

/* This game's gem from each dropper. */
typedef struct Gem {
  Actor *a;              /* 0 none */
  unsigned char claim, origin, own;
  unsigned char follow;  /* goes where REC has it */
  unsigned char held;    /* made COLLECT_INERT here: it flies to another */
  int fast;              /* sent every frame until then */
  int heard;             /* when REC came */
  GemRec rec;            /* followed: the last news from a better claim */
} Gem;

static Gem s_gems[256];
static GemRec s_best[256];         /* the best claim heard for each */
static unsigned char s_from[256];  /* its sender */
static int s_heard[256];           /* when, 0 never */
static int s_mine[256], s_others[256]; /* the last hit on each actor */
static unsigned char s_late[256];
static int s_level = -1, s_clock, s_cursor;
int g_nMpTestFly; /* test: every new gem flies to the dragon (kills.c) */
static struct {
  int n;
  GemRec r[MP_GEM_RECS];
} s_buf;

/* A dragon hit loaded actor IDX: this player's, or another's (actors.c). */
void MpGemHit(int idx, int mine) {
  if (idx >= 0 && idx < 256) {
    (mine ? s_mine : s_others)[idx] = s_clock + 1;
  }
}

/* Loaded actor IDX leaves its gem here now, for a defeat this game missed. */
void MpGemLate(int idx) {
  if (idx >= 0 && idx < 256) {
    s_late[idx] = 1;
  }
}

static int IsDroppedGem(const Actor *a) {
  return a->mode < ACTOR_MODE_DORMANT && a->type >= ACTOR_TYPE_GEM_1 &&
         a->type <= ACTOR_TYPE_GEM_25 && a->state != 0;
}

/* Whether claim A, told by player FROM_A, goes before B, told by FROM_B. */
static int Before(int claim_a, int origin_a, int own_a, int from_a,
                  int claim_b, int origin_b, int own_b, int from_b) {
  if (claim_a != claim_b) {
    return claim_a > claim_b;
  }
  if (origin_a != origin_b) {
    return origin_a < origin_b;
  }
  if (own_a != own_b) {
    return own_a > own_b;
  }
  return from_a < from_b;
}

static int Recent(int at) {
  return at != 0 && s_clock - at < MP_GEM_HIT;
}

/* Whether the drop of loaded actor IDX comes from a recent hit in AT, on it
   or, for what a chest or an enemy carries, on its carrier. */
static int Caused(const int *at, int idx) {
  const Actor *a = &g_pActorListBase[idx];

  if (Recent(at[idx])) {
    return 1;
  }
  if (a < g_pActorPoolDynBase && a->type == ACTOR_TYPE_FOLLOWER &&
      a->state != 0) {
    int carrier = *(const int *)a->state; /* FollowState.parent */

    return carrier >= 0 && carrier < 256 && Recent(at[carrier]);
  }
  return 0;
}

/* A gem that has just appeared here. */
static void NewGem(int idx, Actor *a, int me) {
  Gem *g = &s_gems[idx];
  PickupState *st = a->state;
  int mine = Caused(s_mine, idx), others = Caused(s_others, idx);

  g->a = a;
  g->claim = s_late[idx] ? CLAIM_LATE : mine ? CLAIM_HIT : CLAIM_SEEN;
  g->origin = (unsigned char)me;
  g->own = 1;
  g->follow = g->held = 0;
  g->fast = s_clock + MP_GEM_FAST;
  s_late[idx] = 0;
  if (g_nMpTestFly) {
    CopyVector(st->vel, &a->posX);
    st->timer = 0;
    a->subMode = COLLECT_HOMING;
    a->updateDist = ACTOR_UPDATE_ALWAYS;
  }
  if (a->subMode == COLLECT_HOMING && others && !mine) {
    /* It is for the dragon that hit the dropper, not this one: it drops
       here until that game's news comes. */
    ZeroVector(st->vel);
    st->vel[2] = PICKUP_DROP_POP_VZ;
    st->restMode = COLLREST_SNAP;
    a->subMode = COLLECT_BOUNCE;
    printf("mp: the gem of actor %d goes to another player's dragon\n", idx);
  }
}

/* Finds this game's dropped gems again: the pool's slots are reused. */
static void Scan(int me) {
  static Actor *now[256];
  Actor *a;
  int i;

  for (i = 0; i < 256; i++) {
    now[i] = 0;
  }
  for (a = g_pActorPoolDynBase; a->mode != ACTOR_MODE_END; a++) {
    if (IsDroppedGem(a) && now[a->poolIndex] == 0) {
      now[a->poolIndex] = a;
    }
  }
  for (i = 0; i < 256; i++) {
    if (now[i] == 0) {
      s_gems[i].a = 0;
    } else if (s_gems[i].a != now[i]) {
      if (now[i]->subMode != COLLECT_INERT) { /* not a prize on display */
        NewGem(i, now[i], me);
      }
    }
  }
}

static void Hear(void) {
  int p, i;

  for (p = 0; p < MP_PLAYERS; p++) {
    int len = host_mp_gems_in(p, &s_buf, sizeof(s_buf));

    if (len < 4 || s_buf.n < 0 || s_buf.n > MP_GEM_RECS ||
        len != 4 + s_buf.n * (int)sizeof(GemRec)) {
      continue;
    }
    for (i = 0; i < s_buf.n; i++) {
      const GemRec *r = &s_buf.r[i];
      const GemRec *b = &s_best[r->idx];

      if (s_heard[r->idx] == 0 || s_from[r->idx] == p ||
          s_clock - s_heard[r->idx] > MP_GEM_STALE ||
          Before(r->claim, r->origin, r->own, p, b->claim, b->origin, b->own,
                 s_from[r->idx])) {
        s_best[r->idx] = *r;
        s_from[r->idx] = (unsigned char)p;
        s_heard[r->idx] = s_clock;
      }
    }
  }
}

/* A step of the way from *P to TO, all of it when near or far. */
static void Ease(int *p, const int *to) {
  int k, far = 0;

  for (k = 0; k < 3; k++) {
    int d = to[k] - p[k];

    far |= d > MP_GEM_SNAP || d < -MP_GEM_SNAP;
  }
  for (k = 0; k < 3; k++) {
    int d = to[k] - p[k];

    p[k] += far || (d < 8 && d > -8) ? d : d / 4;
  }
}

static void Follow(int idx, int me) {
  Gem *g = &s_gems[idx];
  const GemRec *b = &s_best[idx], *r = &g->rec;
  Actor *a = g->a;
  PickupState *st = a->state;
  int fresh;

  if (a->subMode == COLLECT_HOMING) {
    return; /* this game's dragon is taking it */
  }
  /* Only a better claim moves it: once its thrower has left, not the copy
     another game has just dropped. */
  if (s_heard[idx] != 0 && s_clock - s_heard[idx] <= MP_GEM_STALE &&
      Before(b->claim, b->origin, b->own, s_from[idx], g->claim, g->origin,
             g->own, me)) {
    g->claim = b->claim;
    g->origin = b->origin;
    g->own = 0;
    g->follow = 1;
    g->rec = *b;
    g->heard = s_heard[idx];
  }
  if (!g->follow) {
    return;
  }
  fresh = s_clock - g->heard <= MP_GEM_STALE;
  if (!fresh && r->subMode != COLLECT_REST) {
    /* Its game went quiet with the gem in the air: it comes down here. */
    g->follow = 0;
    if (g->held) {
      g->held = 0;
      ZeroVector(st->vel);
      st->restMode = COLLREST_SNAP;
      a->subMode = COLLECT_BOUNCE;
    }
    return;
  }
  if (r->subMode == COLLECT_HOMING) {
    a->subMode = COLLECT_INERT;
    g->held = 1;
  } else {
    if (r->subMode == COLLECT_REST && a->subMode == COLLECT_REST &&
        r->restMode >= COLLREST_ON_TRI && st->restMode == r->restMode) {
      return; /* on a moving piece of the level, the same here */
    }
    g->held = 0;
    a->subMode = r->subMode;
    CopyVector(st->vel, (int *)r->vel);
    st->bounces = r->bounces;
    st->restMode = r->restMode;
    st->groundTri = r->groundTri;
    st->pitch = r->pitch;
    st->yaw = r->yaw;
    a->rotZ = r->rotZ;
    a->groundCode = r->groundCode;
  }
  Ease(&a->posX, r->pos);
  if (a->gridCell >= 0) {
    RefreshActorDerivedState(a, ACTOR_REFRESH_GRID);
  }
}

static void Put(int idx) {
  const Gem *g = &s_gems[idx];
  const Actor *a = g->a;
  const PickupState *st = a->state;
  GemRec *r = &s_buf.r[s_buf.n++];

  if (g->follow) {
    *r = g->rec; /* where it goes, not where it is on the way */
  } else {
    r->subMode = a->subMode;
    r->restMode = st->restMode;
    r->bounces = st->bounces;
    r->rotZ = a->rotZ;
    CopyVector(r->pos, (int *)&a->posX);
    CopyVector(r->vel, (int *)st->vel);
    r->pitch = st->pitch;
    r->yaw = st->yaw;
    r->groundTri = st->groundTri;
    r->groundCode = a->groundCode;
  }
  r->idx = (unsigned char)idx;
  r->claim = g->claim;
  r->origin = g->origin;
  r->own = g->own;
}

static void Tell(void) {
  int i;

  s_buf.n = 0;
  /* The ones this game leads, while they move. */
  for (i = 0; i < 256 && s_buf.n < MP_GEM_RECS; i++) {
    Gem *g = &s_gems[i];

    if (g->a == 0 || g->follow || g->a->subMode == COLLECT_INERT) {
      continue;
    }
    if (g->a->subMode != COLLECT_REST) {
      g->fast = s_clock + MP_GEM_FAST;
    }
    if (s_clock < g->fast) {
      Put(i);
    }
  }
  /* And now and then the resting ones, a packet's worth at a time. */
  if (s_clock % MP_GEM_EVERY == 0) {
    for (i = 0; i < 256 && s_buf.n < MP_GEM_RECS; i++) {
      int k = s_cursor;
      const Gem *g = &s_gems[k];

      s_cursor = (s_cursor + 1) & 255;
      if (g->a != 0 && g->a->subMode == COLLECT_REST && s_clock >= g->fast &&
          (!g->follow || g->rec.subMode == COLLECT_REST)) {
        Put(k);
      }
    }
  }
  if (s_buf.n > 0) {
    host_mp_gems_out(&s_buf, 4 + s_buf.n * (int)sizeof(GemRec));
  }
}

/* Hook: each gameplay frame, after the actors' update and the defeats
   (actors.c). */
void MpSyncGems(void) {
  int me = host_mp_my_id(), i;

  if (s_level != g_nActiveLevelId) {
    s_level = g_nActiveLevelId;
    for (i = 0; i < 256; i++) {
      s_gems[i].a = 0;
      s_heard[i] = s_mine[i] = s_others[i] = 0;
      s_late[i] = 0;
    }
  }
  s_clock++;
  if (me < 0) {
    return;
  }
  Scan(me);
  Hear();
  for (i = 0; i < 256; i++) {
    if (s_gems[i].a != 0) {
      Follow(i, me);
    }
  }
  Tell();
}

/* Test hook (SPYROMP_TEST_GEMS=1): logs every dropped gem and its place. */
__attribute__((export_name("native_mp_test_gems"))) void
native_mp_test_gems(int frame) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY || s_level != g_nActiveLevelId) {
    return;
  }
  for (a = g_pActorPoolDynBase; a->mode != ACTOR_MODE_END; a++) {
    if (IsDroppedGem(a)) {
      const Gem *g = &s_gems[a->poolIndex];

      printf("mp: test: frame %d gem of %d type %d mode %d at %d %d %d "
             "(claim %d of player %d%s)\n",
             frame, a->poolIndex, a->type, a->subMode, a->posX, a->posY,
             a->posZ, g->claim, g->origin, g->follow ? ", followed" : "");
    }
  }
}
