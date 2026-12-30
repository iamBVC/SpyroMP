/* src/native/game/mp/spawned.c — multiplayer: actors spawned during play.
 *
 * Most actors a level spawns while it runs are effects, shots and debris
 * that last a moment: each game keeps its own. A few matter to the game
 * (s_kinds: rim riders, boulders thrown, Metalhead's platforms, mines and
 * barrels, swoopers): every game should have the same ones in the same
 * places. Each is tied to the loaded actor at the root of its spawn chain
 * (its spawner, or its spawner's spawner), and the game that runs that root
 * (actors.c: the player nearest to it) runs them too: it numbers each one
 * from that root (seq) and sends them all every frame, with their position
 * and animation (and mode, for the kinds that take it), and the roots it
 * runs: another game follows it for a root only once it says so, as the
 * games settle who runs what a moment apart.
 *
 * Another game pairs its own spawns from that root with the runner's,
 * oldest with oldest, and takes the runner's state for them after the
 * level's own actor update, so they are drawn and touch its dragon where the
 * runner has them. One of the runner's with no partner here is spawned here
 * (boulders and platforms, set up as their spawner would). One of its own
 * the runner does not have (or no longer has) is set aside: hidden and moved
 * far below the level, never despawned here, as its spawner may still hold
 * it and free it later; what it spawns is hidden too. A hit on one, from any
 * game, goes to every game by its root and the runner's seq.
 *
 * Every spawn goes through MpSpawnActor (the level's spawn hook, wrapped
 * when a level loads), which notes each new actor's parent and root. */

#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_spawned_out") void host_mp_spawned_out(const void *data, int len);
MP_HOST("mp_spawned_in") int host_mp_spawned_in(int slot, void *buf, int max);
MP_HOST("mp_owner") int host_mp_owner(int idx);
MP_HOST("mp_my_id") int host_mp_my_id(void);
MP_HOST("mp_spawn_hit_out") void host_mp_spawn_hit_out(int root, int seq,
                                                        int bits);
MP_HOST("mp_spawn_hits_in") int host_mp_spawn_hits_in(int *buf, int max);
int printf(const char *fmt, ...);

#define MP_SLOTS 1024    /* spawned actor slots tracked */
#define MP_PLAYERS 16    /* mp_net.h MP_MAX_PLAYERS */
#define MP_REC 60        /* bytes per record */
#define MP_RECS 22       /* records per blob (mp_net.c MP_SPAWNED_MAX) */
#define MP_HEAD 33       /* the blob's head: the roots it runs, the count */
#define MP_REMOTE_MAX (MP_RECS * 4)
#define MP_EXTRA_WAIT 20 /* frames one of ours the runner lacks stays */
#define MP_MAKE_WAIT 10  /* frames one of the runner's waits for a partner */
#define MP_DEAD_HOLD 90  /* frames a partner that died here is not remade */
#define MP_PARK_DZ 0x100000   /* how far below an actor set aside goes */
#define MP_PARKED_Z (-0x80000) /* below this, it is down there already */
#define MP_LOG_EVERY (10 * 30)

/* Boulder states (level_actor_states.h BoulderState, BobbingPlatformState). */
typedef struct BoulderSt {
  short vx, vy, vz, pad06, pad08, life;
  unsigned char spin[3], heading;
} BoulderSt;
typedef struct PlatformSt {
  int z, spawned, period, baseZ;
} PlatformSt;
#define BOULDER_WHOLE 0
#define BOULDER_SHARD 1
#define PLATFORM_PERIOD 0x3B6 /* level 22 PPOD_OPEN */
#define PLATFORM_OT_BIAS 6

/* What a kind does in a game that does not run its root. */
#define K_MODE 1 /* takes the runner's mode and sub-mode */
#define K_MAKE 2 /* spawned here when this game has no partner */

typedef struct Kind {
  short level;
  short type;
  short flags;
  short onlyMode; /* the one mode shared, -1 any */
  void (*setup)(Actor *a, int made); /* after the runner's state is taken */
} Kind;

/* A boulder here follows the runner's: it does not move or run out of its
   own (it still bursts on this game's dragon, which it hurts). */
static void BoulderSetup(Actor *a, int made) {
  BoulderSt *st = a->state;

  if (made) {
    st->pad06 = st->pad08 = 0;
    st->spin[0] = st->spin[1] = st->spin[2] = 0;
    st->heading = 0;
  }
  st->vx = st->vy = st->vz = 0;
  st->life = 0;
}

/* A platform made here, as the pod that spawns it sets it up. */
static void PlatformSetup(Actor *a, int made) {
  PlatformSt *st = a->state;

  if (made) {
    st->z = 0;
    st->spawned = 1;
    st->period = PLATFORM_PERIOD;
    st->baseZ = a->posZ;
    a->otBias = PLATFORM_OT_BIAS;
  }
}

static const Kind s_kinds[] = {
    /* Blowhard's riders: each game's Blowhard drops its own (the fight is
       shared, boss.c), paired here. */
    {LEVEL_BLOWHARD, ACTOR_TYPE_RIM_RIDER, K_MODE, -1, 0},
    /* Boulders thrown (their shards stay each game's own). */
    {LEVEL_TREE_TOPS, ACTOR_TYPE_ROLLING_BOULDER, K_MODE | K_MAKE,
     BOULDER_WHOLE, BoulderSetup},
    {LEVEL_METALHEAD, ACTOR_TYPE_ROLLING_BOULDER, K_MODE | K_MAKE,
     BOULDER_WHOLE, BoulderSetup},
    /* The platforms Metalhead's pods put out. */
    {LEVEL_METALHEAD, ACTOR_TYPE_BOBBING_PLATFORM, K_MODE | K_MAKE, -1,
     PlatformSetup},
    /* Mines and barrels from hatches and their carriers. */
    {LEVEL_GNORC_COVE, ACTOR_TYPE_FLOATING_MINE, 0, -1, 0},
    {LEVEL_GNORC_COVE, ACTOR_TYPE_FLOATING_BARREL, 0, -1, 0},
    /* The swooper a knocked brawler lets go. */
    {LEVEL_DRY_CANYON, ACTOR_TYPE_SWOOPER, 0, -1, 0},
};
#define MP_N_KINDS ((int)(sizeof(s_kinds) / sizeof(s_kinds[0])))

/* One spawned actor as its runner has it. */
typedef struct Rec {
  unsigned char root;    /* 0 the loaded actor its chain started from */
  unsigned char mode;    /* 1 */
  short type;            /* 2 */
  unsigned short seq;    /* 4 the runner's number for it, per root */
  unsigned char subMode; /* 6 */
  unsigned char pad0;    /* 7 */
  int pos[3];            /* 8 */
  int mtx[5];            /* 20 */
  int groundCode;        /* 40 */
  unsigned char tint[4]; /* 44 */
  unsigned char rot[3];  /* 48 */
  unsigned char scale;   /* 51 */
  unsigned char anim[7]; /* 52 anim .. animFlags */
  unsigned char pad1;    /* 59 */
} Rec;

typedef struct Remote {
  Rec r;
  unsigned char from; /* the player who runs it */
  unsigned char paired;
  short slot; /* its partner here, -1 none */
} Remote;

static Actor *(*s_spawn)(int type, Actor *parent); /* the level's own */

static int s_level = -1;
static int s_clock;
static short s_root[MP_SLOTS];            /* -1 not known */
static short s_parent[MP_SLOTS];          /* spawned parent's slot, -1 */
static unsigned short s_pserial[MP_SLOTS]; /* ... and its serial then */
static unsigned short s_serial[MP_SLOTS]; /* spawn order, oldest first */
static unsigned short s_next_serial;
static unsigned short s_seq[MP_SLOTS];    /* ours (we run it), 0 none */
static unsigned short s_next_seq[256];
static signed char s_from[MP_SLOTS];      /* paired: the runner, -1 none */
static unsigned short s_pseq[MP_SLOTS];   /* paired: the runner's seq */
static int s_alone[MP_SLOTS];             /* frame first seen unpaired */
static unsigned char s_live[MP_SLOTS];    /* a shared kind, live last frame */
static unsigned char s_made[MP_SLOTS];    /* spawned here for the runner's */
static unsigned char s_aside[MP_SLOTS];   /* set aside */
static unsigned char s_cull[MP_SLOTS];    /* its cull radius before */
static unsigned char s_reported[MP_SLOTS];

/* The runner's records waiting for a partner here: when first seen. */
static struct {
  unsigned char from, root;
  unsigned short seq;
  int since;
} s_wait[64];
static int s_nwait;

/* Partners that died here: not made again while the runner's plays out. */
static struct {
  unsigned char from, root;
  unsigned short seq;
  int at;
} s_dead[32];
static int s_ndead;

static Remote s_remote[MP_REMOTE_MAX];
static int s_nremote;
static unsigned int s_heard; /* players whose blob came lately */
static unsigned char s_claim[MP_PLAYERS][32]; /* the roots each runs */
static unsigned char s_blob[MP_HEAD + MP_RECS * MP_REC];
static int s_npaired, s_nmade, s_naside, s_ntaken, s_log_at;

static int Slot(const Actor *a) {
  int k;

  if (a == 0 || a < g_pActorPoolDynBase) {
    return -1;
  }
  k = (int)(a - g_pActorPoolDynBase);
  return k < MP_SLOTS ? k : -1;
}

static Actor *SlotActor(int k) {
  return &g_pActorPoolDynBase[k];
}

static void ClearSlot(int k) {
  s_root[k] = -1;
  s_parent[k] = -1;
  s_seq[k] = 0;
  s_from[k] = -1;
  s_alone[k] = 0;
  s_live[k] = 0;
  s_made[k] = 0;
  s_aside[k] = 0;
  s_reported[k] = 0;
}

/* Actors nothing points at and nobody misses. */
static int IsExpendable(int type) {
  static const short range[][2] = {
      {ACTOR_TYPE_POD_SHOT, 1},          {ACTOR_TYPE_SEED_POD_SHARD, 3},
      {ACTOR_TYPE_GROUND_BOUNCE_SHARD, 1}, {ACTOR_TYPE_RUBBLE_SHARD, 1},
      {ACTOR_TYPE_BOULDER_DEBRIS, 3},    {ACTOR_TYPE_STATUE_SHARD, 1},
      {ACTOR_TYPE_WOOD_CHEST_SHARD, 3},  {ACTOR_TYPE_BOUNCE_DEBRIS, 1},
      {ACTOR_TYPE_SPARKLE_SHARD, 1},     {ACTOR_TYPE_WOOD_SHARD, 2},
      {ACTOR_TYPE_FALLING_DEBRIS, 1},    {ACTOR_TYPE_TUMBLE_SHARD, 1},
      {ACTOR_TYPE_HAZARD1_ENTER_FX, 2},  {ACTOR_TYPE_HAZARD0_DEATH_FX, 1},
      {ACTOR_TYPE_LIFE_CHEST_SHARD, 3},  {ACTOR_TYPE_HAZARD0_ENTER_FX, 1},
      {ACTOR_TYPE_HAZARD2_ENTER_FX, 2},
  };
  int k;

  for (k = 0; k < (int)(sizeof(range) / sizeof(range[0])); k++) {
    if (type >= range[k][0] && type < range[k][0] + range[k][1]) {
      return 1;
    }
  }
  return 0;
}

/* Metalhead's spray, with his pods', can put out more than the level's memory
   has room for (91 actors), and the game does not check: the last ones would
   write over the others' state, and crash it. Short of room, a new actor
   takes the place of the oldest shot, shard or splash. */
#define MP_SHOT_ROOM 8
#define MP_SPAWN_ROOM 4
static void MakeRoom(int type) {
  int k, oldest = -1;

  if (g_nActorPoolCapacity - g_nActorPoolLiveCount >=
      (type == ACTOR_TYPE_POD_SHOT ? MP_SHOT_ROOM : MP_SPAWN_ROOM)) {
    return;
  }
  for (k = 0; k < MP_SLOTS && SlotActor(k)->mode != ACTOR_MODE_END; k++) {
    Actor *a = SlotActor(k);

    if (a->mode < ACTOR_MODE_DORMANT && IsExpendable(a->type) &&
        (oldest < 0 || (short)(s_serial[k] - s_serial[oldest]) < 0)) {
      oldest = k;
    }
  }
  if (oldest >= 0) {
    DespawnActorRecord(SlotActor(oldest));
  }
}

/* The level's spawn hook, wrapped: notes the parent and root of each new
   actor. */
static Actor *MpSpawnActor(int type, Actor *parent) {
  Actor *a;
  int k, root = -1, pk = Slot(parent);

  MakeRoom(type);
  a = s_spawn(type, parent);
  k = Slot(a);

  if (k >= 0) {
    if (parent != 0 && parent >= g_pActorListBase &&
        parent < g_pActorPoolDynBase) {
      root = (int)(parent - g_pActorListBase);
      if (root >= 256) {
        root = -1;
      }
    } else if (pk >= 0) {
      root = s_root[pk];
    }
    ClearSlot(k);
    s_root[k] = (short)root;
    s_parent[k] = (short)pk;
    s_pserial[k] = pk >= 0 ? s_serial[pk] : 0;
    s_serial[k] = ++s_next_serial;
  }
  return a;
}

void MpBossReloaded(void); /* boss.c */
void MpMobsReloaded(void); /* mobs.c */
void MpLevelStateReloaded(void); /* level_state.c */
void MpKillsReloaded(void); /* kills.c */

/* The level's actors are loaded again: on arrival, or after a death
   (scenes.c, as a respawn does not set the level's hooks again). */
void MpLevelReloaded(void) {
  s_level = -1; /* the pool is new */
  MpBossReloaded();
  MpMobsReloaded();
  MpLevelStateReloaded();
  MpKillsReloaded();
}

/* Hook: the end of ApplyPerLevelGlobalsTable (the level's hooks are set). */
void MpWrapLevelSpawn(void) {
  if (g_pfnLevelSpawnActor != MpSpawnActor) {
    s_spawn = g_pfnLevelSpawnActor;
    g_pfnLevelSpawnActor = MpSpawnActor;
  }
  MpLevelReloaded();
}

static const Kind *KindOfType(int type) {
  int k;

  for (k = 0; k < MP_N_KINDS; k++) {
    if (s_kinds[k].level == g_nActiveLevelId && s_kinds[k].type == type) {
      return &s_kinds[k];
    }
  }
  return 0;
}

static const Kind *KindOf(const Actor *a) {
  const Kind *d;

  if (a->mode >= ACTOR_MODE_DORMANT || (d = KindOfType(a->type)) == 0 ||
      (d->onlyMode >= 0 && a->mode != d->onlyMode)) {
    return 0;
  }
  return d;
}

static void Reset(void) {
  int k;

  s_level = g_nActiveLevelId;
  for (k = 0; k < MP_SLOTS; k++) {
    ClearSlot(k);
    s_serial[k] = 0;
  }
  for (k = 0; k < 256; k++) {
    s_next_seq[k] = 0;
  }
  s_nwait = s_ndead = s_nremote = 0;
}

static void ToRec(const Actor *a, int root, int seq, Rec *r) {
  unsigned char *p = (unsigned char *)r;
  int i;

  for (i = 0; i < MP_REC; i++) {
    p[i] = 0;
  }
  r->root = (unsigned char)root;
  r->mode = a->mode;
  r->type = a->type;
  r->seq = (unsigned short)seq;
  r->subMode = a->subMode;
  r->pos[0] = a->posX;
  r->pos[1] = a->posY;
  r->pos[2] = a->posZ;
  for (i = 0; i < 5; i++) {
    r->mtx[i] = a->mtx[i];
  }
  r->groundCode = a->groundCode;
  r->tint[0] = a->tint0;
  r->tint[1] = a->tint1;
  r->tint[2] = a->tint2;
  r->tint[3] = a->tintMode;
  r->rot[0] = a->rotX;
  r->rot[1] = a->rotY;
  r->rot[2] = a->rotZ;
  r->scale = a->scale;
  r->anim[0] = a->anim;
  r->anim[1] = a->nextAnim;
  r->anim[2] = a->frame;
  r->anim[3] = a->nextFrame;
  r->anim[4] = a->frameProgress;
  r->anim[5] = a->frameRate;
  r->anim[6] = a->animFlags;
}

static void FromRec(Actor *a, const Rec *r, const Kind *d, int made) {
  int i;

  if ((d->flags & K_MODE) != 0) {
    a->mode = r->mode;
    a->subMode = r->subMode;
  }
  a->posX = r->pos[0];
  a->posY = r->pos[1];
  a->posZ = r->pos[2];
  for (i = 0; i < 5; i++) {
    a->mtx[i] = r->mtx[i];
  }
  a->groundCode = r->groundCode;
  a->tint0 = r->tint[0];
  a->tint1 = r->tint[1];
  a->tint2 = r->tint[2];
  a->tintMode = r->tint[3];
  a->rotX = r->rot[0];
  a->rotY = r->rot[1];
  a->rotZ = r->rot[2];
  a->scale = r->scale;
  a->anim = r->anim[0];
  a->nextAnim = r->anim[1];
  a->frame = r->anim[2];
  a->nextFrame = r->anim[3];
  a->frameProgress = r->anim[4];
  a->frameRate = r->anim[5];
  a->animFlags = r->anim[6];
  if (d->setup != 0) {
    d->setup(a, made);
  }
  if (a->gridCell >= 0) {
    RefreshActorDerivedState(a, ACTOR_REFRESH_GRID);
  }
}

/* Set aside (hidden, far below the level) or back. */
static void SetAside(int k, int on) {
  Actor *a = SlotActor(k);

  if (on) {
    if (!s_aside[k]) {
      s_aside[k] = 1;
      s_cull[k] = a->cullRadius;
      s_naside++;
    }
    if (a->posZ > MP_PARKED_Z) {
      a->posZ -= MP_PARK_DZ;
    }
    a->cullRadius = ACTOR_CULL_HIDDEN;
  } else if (s_aside[k]) {
    s_aside[k] = 0;
    if (a->posZ <= MP_PARKED_Z) {
      a->posZ += MP_PARK_DZ;
    }
    a->cullRadius = s_cull[k];
  }
}

static int RootLive(int root) {
  Actor *a = &g_pActorListBase[root];

  return a < g_pActorPoolDynBase && a->mode < ACTOR_MODE_DORMANT;
}

/* Whether player P, heard from lately, runs ROOT as it sees it. */
static int Claims(int p, int root) {
  return p >= 0 && p < MP_PLAYERS && (s_heard & (1u << p)) != 0 &&
         (s_claim[p][root >> 3] & (1 << (root & 7))) != 0;
}

/* The runner's records from every other player in this level. */
static void ReadRemote(int me) {
  static unsigned char buf[MP_HEAD + MP_RECS * MP_REC];
  int p, i;

  s_nremote = 0;
  s_heard = 0;
  for (p = 0; p < MP_PLAYERS; p++) {
    int len, n;

    if (p == me) {
      continue;
    }
    len = host_mp_spawned_in(p, buf, sizeof(buf));
    if (len < MP_HEAD) {
      continue;
    }
    n = buf[MP_HEAD - 1];
    if (len != MP_HEAD + n * MP_REC) {
      continue;
    }
    s_heard |= 1u << p;
    for (i = 0; i < 32; i++) {
      s_claim[p][i] = buf[i];
    }
    for (i = 0; i < n && s_nremote < MP_REMOTE_MAX; i++) {
      Remote *q = &s_remote[s_nremote];
      unsigned char *dst = (unsigned char *)&q->r;
      int b;

      for (b = 0; b < MP_REC; b++) {
        dst[b] = buf[MP_HEAD + i * MP_REC + b];
      }
      /* Only the player who runs its root, as this game sees it. */
      if (host_mp_owner(q->r.root) != p || !Claims(p, q->r.root) ||
          KindOfType(q->r.type) == 0) {
        continue;
      }
      q->from = (unsigned char)p;
      q->paired = 0;
      q->slot = -1;
      s_nremote++;
    }
  }
}

static Remote *FindRemote(int from, int root, int seq) {
  int i;

  for (i = 0; i < s_nremote; i++) {
    Remote *q = &s_remote[i];

    if (q->from == from && q->r.root == root && q->r.seq == seq) {
      return q;
    }
  }
  return 0;
}

static int DiedHere(int from, int root, int seq) {
  int i;

  for (i = 0; i < s_ndead; i++) {
    if (s_dead[i].from == from && s_dead[i].root == root &&
        s_dead[i].seq == seq && s_clock - s_dead[i].at < MP_DEAD_HOLD) {
      return 1;
    }
  }
  return 0;
}

static void NoteDead(int from, int root, int seq) {
  int i;

  for (i = 0; i < s_ndead; i++) {
    if (s_clock - s_dead[i].at >= MP_DEAD_HOLD) {
      break;
    }
  }
  if (i == s_ndead) {
    if (s_ndead == 32) {
      i = 0; /* the oldest, near enough */
    } else {
      s_ndead++;
    }
  }
  s_dead[i].from = (unsigned char)from;
  s_dead[i].root = (unsigned char)root;
  s_dead[i].seq = (unsigned short)seq;
  s_dead[i].at = s_clock;
}

/* Hits other games landed on spawned actors: on the one this game has for
   that root and the runner's seq. */
static void TakeHits(int me) {
  static int hits[3 * 32];
  int n, i, k;

  n = host_mp_spawn_hits_in(hits, 32);
  for (i = 0; i < n; i++) {
    int root = hits[3 * i + 1], seq = (hits[3 * i + 2] >> 8) & 0xFFFF;
    int bits = (hits[3 * i + 2] & 0xFF) << 16;
    int runner = host_mp_owner(root);

    for (k = 0; k < MP_SLOTS; k++) {
      Actor *a = SlotActor(k);

      if (a->mode == ACTOR_MODE_END) {
        break;
      }
      if (!s_live[k] || s_root[k] != root || s_aside[k]) {
        continue;
      }
      if (((runner == me || runner < 0) && s_seq[k] == seq) ||
          (runner >= 0 && runner != me && s_from[k] == runner &&
           s_pseq[k] == seq)) {
        a->flags |= bits;
        s_reported[k] = 1; /* not this player's to report */
        break;
      }
    }
  }
}

/* Whether this game's unpaired one can take the runner's Q: free, or held
   by one made here (this game's own spawn takes its place). */
static int Free(const Remote *q) {
  return !q->paired || (q->slot >= 0 && s_made[q->slot]);
}

/* Pairs this game's unpaired ones with the runner's, oldest with oldest. */
static void Pair(void) {
  for (;;) {
    int best = -1, bi = -1, k, i, r;

    for (k = 0; k < MP_SLOTS; k++) {
      Actor *a = SlotActor(k);

      if (a->mode == ACTOR_MODE_END) {
        break;
      }
      if (!s_live[k] || s_alone[k] == 0 || s_aside[k] ||
          (best >= 0 && (short)(s_serial[k] - s_serial[best]) >= 0)) {
        continue;
      }
      r = host_mp_owner(s_root[k]);
      for (i = 0; i < s_nremote; i++) {
        if (Free(&s_remote[i]) && s_remote[i].from == r &&
            s_remote[i].r.root == s_root[k] &&
            s_remote[i].r.type == a->type &&
            !DiedHere(r, s_root[k], s_remote[i].r.seq)) {
          best = k;
          break;
        }
      }
    }
    if (best < 0) {
      return;
    }
    r = host_mp_owner(s_root[best]);
    for (i = 0; i < s_nremote; i++) {
      Remote *q = &s_remote[i];

      if (Free(q) && q->from == r && q->r.root == s_root[best] &&
          q->r.type == SlotActor(best)->type &&
          !DiedHere(r, q->r.root, q->r.seq) &&
          (bi < 0 || (!q->paired && s_remote[bi].paired) ||
           (q->paired == s_remote[bi].paired &&
            (short)(q->r.seq - s_remote[bi].r.seq) < 0))) {
        bi = i;
      }
    }
    if (s_remote[bi].paired) {
      int m = s_remote[bi].slot; /* made here: this game's own replaces it */

      DespawnActorRecord(SlotActor(m));
      ClearSlot(m);
      s_ntaken++;
    }
    s_remote[bi].paired = 1;
    s_remote[bi].slot = (short)best;
    s_from[best] = (signed char)r;
    s_pseq[best] = s_remote[bi].r.seq;
    s_alone[best] = 0;
    s_npaired++;
    FromRec(SlotActor(best), &s_remote[bi].r, KindOf(SlotActor(best)), 0);
  }
}

/* Spawns here the runner's that have had no partner for a while. */
static void Make(void) {
  int w, i;

  for (w = 0; w < s_nwait;) {
    Remote *q = FindRemote(s_wait[w].from, s_wait[w].root, s_wait[w].seq);

    if (q == 0 || q->paired) {
      s_wait[w] = s_wait[--s_nwait];
    } else {
      w++;
    }
  }
  for (i = 0; i < s_nremote; i++) {
    Remote *q = &s_remote[i];
    const Kind *d = KindOfType(q->r.type);
    int found = -1;

    if (q->paired || d == 0 || (d->flags & K_MAKE) == 0 ||
        (d->onlyMode >= 0 && q->r.mode != d->onlyMode) ||
        DiedHere(q->from, q->r.root, q->r.seq)) {
      continue;
    }
    for (w = 0; w < s_nwait; w++) {
      if (s_wait[w].from == q->from && s_wait[w].root == q->r.root &&
          s_wait[w].seq == q->r.seq) {
        found = w;
        break;
      }
    }
    if (found < 0) {
      if (s_nwait < 64) {
        s_wait[s_nwait].from = q->from;
        s_wait[s_nwait].root = q->r.root;
        s_wait[s_nwait].seq = q->r.seq;
        s_wait[s_nwait].since = s_clock;
        s_nwait++;
      }
      continue;
    }
    if (s_clock - s_wait[found].since < MP_MAKE_WAIT ||
        !RootLive(q->r.root) || ACTOR_POOL_LOW()) {
      continue;
    }
    {
      Actor *a = MpSpawnActor(q->r.type, &g_pActorListBase[q->r.root]);
      int k = Slot(a);

      s_wait[found] = s_wait[--s_nwait];
      if (k < 0) {
        if (a != 0) {
          DespawnActorRecord(a); /* past what is tracked: not kept */
        }
        continue;
      }
      q->paired = 1;
      q->slot = (short)k;
      s_live[k] = 1;
      s_made[k] = 1;
      s_from[k] = (signed char)q->from;
      s_pseq[k] = q->r.seq;
      a->mode = q->r.mode;
      a->subMode = q->r.subMode;
      FromRec(a, &q->r, d, 1);
      s_nmade++;
    }
  }
}

/* Hook: each gameplay frame, after the actors' update (actors.c). */
void MpSyncSpawned(void) {
  int me, k, n = 0;

  if (g_nActiveLevelId != s_level) {
    Reset();
  }
  s_clock++;
  if (!host_mp_active() || s_spawn == 0 || (me = host_mp_my_id()) < 0 ||
      g_pfnLevelSpawnActor != MpSpawnActor) {
    return;
  }
  ReadRemote(me);
  TakeHits(me);

  for (k = 0; k < MP_SLOTS; k++) {
    Actor *a = SlotActor(k);
    const Kind *d;
    int root, runner;

    if (a->mode == ACTOR_MODE_END) {
      break;
    }
    if (a->mode >= ACTOR_MODE_DORMANT) {
      /* Gone: if it was a partner, it died here. */
      if (s_live[k] && s_from[k] >= 0) {
        NoteDead(s_from[k], s_root[k], s_pseq[k]);
      }
      ClearSlot(k);
      continue;
    }
    /* What one set aside spawns is hidden too. */
    if (s_parent[k] >= 0 && s_aside[s_parent[k]] &&
        s_serial[s_parent[k]] == s_pserial[k]) {
      a->cullRadius = ACTOR_CULL_HIDDEN;
    }
    d = s_root[k] >= 0 ? KindOf(a) : 0;
    if (d == 0) {
      if (s_live[k] && s_from[k] >= 0) {
        NoteDead(s_from[k], s_root[k], s_pseq[k]);
      }
      s_live[k] = 0;
      s_from[k] = -1;
      continue;
    }
    s_live[k] = 1;
    root = s_root[k];
    runner = host_mp_owner(root);

    /* This game's dragon hit it: every game hears of it. */
    if ((a->flags & ACTOR_HIT_BY_SPYRO) != 0 && !s_aside[k]) {
      int seq = runner == me || runner < 0 ? s_seq[k]
                : s_from[k] == runner      ? s_pseq[k]
                                           : 0;

      if (!s_reported[k] && seq != 0) {
        host_mp_spawn_hit_out(root, seq,
                              (a->flags & ACTOR_HIT_BY_SPYRO) >> 16);
      }
      s_reported[k] = 1;
    } else {
      s_reported[k] = 0;
    }

    if (runner < 0 || runner == me) {
      /* Ours to run: numbered and sent. */
      SetAside(k, 0);
      s_from[k] = -1;
      s_alone[k] = 0;
      if (s_seq[k] == 0) {
        s_seq[k] = ++s_next_seq[root];
        if (s_seq[k] == 0) {
          s_seq[k] = ++s_next_seq[root];
        }
      }
      if (runner == me && n < MP_RECS) {
        ToRec(a, root, s_seq[k], (Rec *)(s_blob + MP_HEAD + n * MP_REC));
        n++;
      }
      continue;
    }
    s_seq[k] = 0; /* the runner numbers it */
    if (!Claims(runner, root)) {
      /* Nothing from the runner lately, or it does not see itself running
         this root yet (the games settle who runs what a moment apart):
         left to itself, as one game's. */
      SetAside(k, 0);
      s_alone[k] = 0;
      continue;
    }
    if (s_aside[k]) {
      SetAside(k, 1);
      continue;
    }
    if (s_from[k] >= 0 && s_from[k] != runner) {
      s_from[k] = -1; /* another runner now: paired again */
    }
    if (s_from[k] >= 0) {
      Remote *q = FindRemote(runner, root, s_pseq[k]);

      if (q != 0 && q->r.type == a->type) {
        q->paired = 1;
        q->slot = (short)k;
        FromRec(a, &q->r, d, 0);
        continue;
      }
      /* The runner's is gone: one made here goes, our own is set aside. */
      if (s_made[k]) {
        DespawnActorRecord(a);
        ClearSlot(k);
        continue;
      }
      s_from[k] = -1;
      SetAside(k, 1);
      continue;
    }
    if (s_alone[k] == 0) {
      s_alone[k] = s_clock;
    }
  }

  Pair();

  /* Ours the runner still lacks after a while: set aside. */
  for (k = 0; k < MP_SLOTS; k++) {
    if (SlotActor(k)->mode == ACTOR_MODE_END) {
      break;
    }
    if (s_live[k] && s_alone[k] != 0 && s_from[k] < 0 && !s_aside[k] &&
        s_seq[k] == 0 && s_clock - s_alone[k] >= MP_EXTRA_WAIT) {
      if (s_made[k]) {
        DespawnActorRecord(SlotActor(k));
        ClearSlot(k);
      } else {
        SetAside(k, 1);
      }
    }
  }

  Make();

  if (s_clock - s_log_at >= MP_LOG_EVERY &&
      (s_npaired > 0 || s_nmade > 0 || s_naside > 0)) {
    printf("mp: spawned actors: %d paired with the runner's (%d in place of "
           "one made here), %d made as it has them, %d set aside\n",
           s_npaired, s_ntaken, s_nmade, s_naside);
    s_npaired = s_nmade = s_naside = s_ntaken = 0;
    s_log_at = s_clock;
  }
  for (k = 0; k < 32; k++) {
    s_blob[k] = 0;
  }
  for (k = 0; k < 256 && &g_pActorListBase[k] < g_pActorPoolDynBase; k++) {
    if (g_pActorListBase[k].mode == ACTOR_MODE_END) {
      break;
    }
    if (host_mp_owner(k) == me) {
      s_blob[k >> 3] |= (unsigned char)(1 << (k & 7));
    }
  }
  s_blob[MP_HEAD - 1] = (unsigned char)n;
  host_mp_spawned_out(s_blob, MP_HEAD + n * MP_REC);
}

/* Test hook (SPYROMP_TEST_SPAWN): OP 0 counts the shared kinds here (ours |
   paired << 8 | made here << 16 | set aside << 24); 1 puts this dragon ARG
   units east of the first loaded actor of TYPE; 2 flames it and 3 charges
   it, as this game's dragon would (actors.c shares the hit). */
MP_HOST("mp_hit_out") void host_mp_hit_out(int idx, int bits);
__attribute__((export_name("native_mp_test_spawned"))) int
native_mp_test_spawned(int op, int type, int arg) {
  Actor *a;
  int i;

  if (g_nGamestate != GS_GAMEPLAY) {
    return -1;
  }
  if (op == 0) {
    int own = 0, paired = 0, made = 0, aside = 0;

    for (i = 0; i < MP_SLOTS; i++) {
      if (SlotActor(i)->mode == ACTOR_MODE_END) {
        break;
      }
      if (!s_live[i]) {
        continue;
      }
      if (s_aside[i]) {
        aside++;
      } else if (s_made[i]) {
        made++;
      } else if (s_from[i] >= 0) {
        paired++;
      } else {
        own++;
      }
    }
    return (own & 0xFF) | (paired & 0xFF) << 8 | (made & 0xFF) << 16 |
           (aside & 0xFF) << 24;
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    if (a->type != type || a->mode >= ACTOR_MODE_DORMANT) {
      continue;
    }
    if (op == 1) {
      g_anSpyroWorldPos[0] = a->posX + arg;
      g_anSpyroWorldPos[1] = a->posY;
      g_anSpyroWorldPos[2] = a->posZ + 0x200;
    } else {
      int bits = op == 2 ? ACTOR_HIT_FLAME : ACTOR_HIT_CHARGE;

      a->flags |= bits;
      host_mp_hit_out(i, bits);
    }
    return i;
  }
  return -1;
}
