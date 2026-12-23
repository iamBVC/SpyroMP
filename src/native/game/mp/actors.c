/* src/native/game/mp/actors.c — multiplayer: enemies and other level actors.
 *
 * The game only runs the actors near Spyro, so every loaded actor has an
 * owner: the player nearest to it (src/native/host/mp_net.c works that out).
 * The owner's game runs it; the others take its position, rotation and
 * animation every frame, right after the level's own actor update, so it is
 * drawn and collided with where the owner has it.
 *
 * Hits: Spyro's flame or charge only raises ACTOR_HIT_* bits in an actor's
 * flags, which its update reacts to the next frame. Each game reports the
 * bits its Spyro raised, and raises the ones other players' dragons did, so
 * every game plays the same death (and drops the same gems).
 *
 * Gems an enemy drops are spawned actors, numbered differently in each game;
 * they carry the dropper's pool index, by which a pickup takes them out of
 * the other games. Where each one lands is gems.c's. */

#include "actor_type.h"
#include "emit_record.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_actor_in") int host_mp_actor_in(void *buf, int max);
MP_HOST("mp_hit_out") void host_mp_hit_out(int idx, int bits);
MP_HOST("mp_hits_in") int host_mp_hits_in(int *buf, int max);
MP_HOST("mp_pickup_out") void host_mp_pickup_out(int pool_index);
MP_HOST("mp_pickups_in") int host_mp_pickups_in(int *buf, int max);

/* One actor as the owner's game has it (mp_net.c builds the same bytes). */
typedef struct MpActorRec {
  unsigned char idx;     /* 0 loaded actor index */
  unsigned char pad0;    /* 1 */
  short type;            /* 2 must match: else not the same actor */
  int pos[3];            /* 4 */
  int mtx[5];            /* 16 */
  int groundCode;        /* 36 its shadow */
  unsigned char tint[4]; /* 40 */
  unsigned char rot[3];  /* 44 */
  unsigned char scale;   /* 47 */
  unsigned char anim[7]; /* 48 anim .. animFlags */
  unsigned char pad1;    /* 55 */
} MpActorRec;

#define MP_BATCH 32

int MpIsBoss(const Actor *a);   /* boss.c */
void MpClaimBoss(int idx);      /* boss.c */
int MpBossInStep(int idx);      /* boss.c */
void MpBossFrame(void);         /* boss.c */
void MpBossEnd(void);           /* boss.c */
void MpSyncKills(void);         /* kills.c */
void MpSyncLevel(void);         /* level_state.c */
void MpSyncSpawned(void);       /* spawned.c */
void MpSyncGems(void);          /* gems.c */
void MpGemHit(int idx, int mine); /* gems.c */
void MpTestFlames(void);        /* kills.c */

/* The hit bits a game shares for an actor: its dragon's, and for
   Metalhead's pods the blasts too (his own shots break them). */
static int SharedHitBits(const Actor *a) {
  if (a->type == ACTOR_TYPE_PLATFORM_POD) {
    return a->flags & (ACTOR_HIT_BY_SPYRO | ACTOR_HIT_BLAST);
  }
  return a->flags & ACTOR_HIT_BY_SPYRO;
}

static int IsGem(const Actor *a) {
  return a->type >= ACTOR_TYPE_GEM_1 && a->type <= ACTOR_TYPE_GEM_25;
}

/* Hook: after g_pfnLevelUpdateActors, in gameplay. */
void MpAfterActorsUpdate(void) {
  static MpActorRec recs[MP_BATCH];
  static int pools[MP_BATCH];
  int n, i;

  MpBossEnd(); /* the boss levels' last actor may have been the boss */
  if (g_nGamestate != GS_GAMEPLAY || !host_mp_active()) {
    return;
  }
  /* Gems dropped by an enemy that another player picked up. */
  n = host_mp_pickups_in(pools, MP_BATCH);
  for (i = 0; i < n; i++) {
    Actor *a;

    for (a = g_pActorPoolDynBase; a->mode != ACTOR_MODE_END; a++) {
      if (a->mode < ACTOR_MODE_DORMANT && IsGem(a) &&
          a->poolIndex == (unsigned char)pools[i]) {
        g_pfnLevelEmitParticles(6, EMIT_ACTOR_SPARK, a,
                                g_adwActorBurstColors[a->type]);
        DespawnActorRecord(a);
      }
    }
  }
  /* The actors other players own. */
  do {
    n = host_mp_actor_in(recs, MP_BATCH);
    for (i = 0; i < n; i++) {
      const MpActorRec *r = &recs[i];
      Actor *a = &g_pActorListBase[r->idx];

      if (a >= g_pActorPoolDynBase || a->mode >= ACTOR_MODE_DORMANT ||
          a->type != r->type ||
          (a->gridCell < 0 && a->cullRadius == ACTOR_CULL_HIDDEN) ||
          (MpIsBoss(a) && !MpBossInStep(r->idx))) {
        continue;
      }
      a->posX = r->pos[0];
      a->posY = r->pos[1];
      a->posZ = r->pos[2];
      a->mtx[0] = r->mtx[0];
      a->mtx[1] = r->mtx[1];
      a->mtx[2] = r->mtx[2];
      a->mtx[3] = r->mtx[3];
      a->mtx[4] = r->mtx[4];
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
      if (a->gridCell >= 0) {
        RefreshActorDerivedState(a, ACTOR_REFRESH_GRID);
      }
    }
  } while (n == MP_BATCH);
  MpBossFrame();
  MpSyncKills();
  MpSyncLevel();
  MpSyncSpawned();
  MpSyncGems();
}

/* Egg thieves this player's dragon hit, by actor index: the frame (of
   s_egg_clock) it happened, 0 for none. See MpCheckEggs. */
static int s_thief_hit[256];
static int s_egg_clock;

/* Hook: after TickSpyroGameplayFrame, in gameplay. */
void MpAfterSpyroTick(void) {
  static unsigned char reported[256];
  static int level = -1;
  static int hits[MP_BATCH * 2];
  Actor *a;
  int i, n;

  if (g_nGamestate != GS_GAMEPLAY || !host_mp_active()) {
    return;
  }
  if (level != g_nActiveLevelId) {
    level = g_nActiveLevelId;
    for (i = 0; i < 256; i++) {
      reported[i] = 0;
    }
  }
  MpTestFlames();
  /* The hits this player's dragon landed this frame. */
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    int bits = SharedHitBits(a);

    if (bits != 0 && !reported[i] && a->mode < ACTOR_MODE_DORMANT) {
      host_mp_hit_out(i, bits);
      MpGemHit(i, 1);
      if ((a->flags & ACTOR_HIT_BY_SPYRO) != 0 && MpIsBoss(a)) {
        MpClaimBoss(i); /* this game judges its own dragon's hit */
      }
      if (a->type == ACTOR_TYPE_EGG_THIEF) {
        s_thief_hit[i] = s_egg_clock + 1;
      }
    }
    reported[i] = bits != 0;
  }
  /* And the ones the other players' dragons did, as if this one had. */
  n = host_mp_hits_in(hits, MP_BATCH);
  for (i = 0; i < n; i++) {
    int idx = hits[2 * i];

    a = &g_pActorListBase[idx];
    if (idx < 0 || idx >= 256 || a >= g_pActorPoolDynBase ||
        a->mode >= ACTOR_MODE_DORMANT) {
      continue;
    }
    if (MpIsBoss(a)) {
      continue; /* the hitter's game runs the boss and judges it */
    }
    a->flags |= hits[2 * i + 1];
    MpGemHit(idx, 0);
    reported[idx] = 1; /* not this player's to report */
  }
}

/* Hook: CollectPickupActor, for gems an enemy dropped. */
void MpOnPickup(Actor *a) {
  if (a >= g_pActorPoolDynBase && IsGem(a) && host_mp_active()) {
    host_mp_pickup_out(a->poolIndex);
  }
}

/* An egg comes back in every game, as the thief's hit is everyone's, but it
   counts for the player who caught the thief: shared progress brings it to
   the others (as for a freed dragon). Called each gameplay frame after the
   actors' update (scenes.c): an egg counted here that this player's dragon
   did not win (no thief it hit in the last MP_EGG_WINDOW frames) is taken
   back before the progress sharing sees it. */
#define MP_EGG_WINDOW (20 * 60)
void MpCheckEggs(void) {
  static int last[18], last_total = -1, level = -1;
  int i;

  s_egg_clock++;
  if (level != g_nActiveLevelId || last_total < 0 ||
      g_nTotalEggsRecovered < last_total || !host_mp_active()) {
    level = g_nActiveLevelId;
    for (i = 0; i < 18; i++) {
      last[i] = g_anLevelEggsRecovered[i];
    }
    last_total = g_nTotalEggsRecovered;
    if (level != g_nActiveLevelId) {
      for (i = 0; i < 256; i++) {
        s_thief_hit[i] = 0;
      }
    }
    return;
  }
  for (i = 0; i < 18; i++) {
    while (g_anLevelEggsRecovered[i] > last[i]) {
      int t, won = 0;

      for (t = 0; t < 256; t++) {
        if (s_thief_hit[t] != 0 && s_egg_clock - s_thief_hit[t] < MP_EGG_WINDOW) {
          s_thief_hit[t] = 0; /* this one's egg */
          won = 1;
          break;
        }
      }
      if (won) {
        last[i]++;
      } else {
        g_anLevelEggsRecovered[i]--;
        g_nTotalEggsRecovered--;
      }
    }
    last[i] = g_anLevelEggsRecovered[i];
  }
  last_total = g_nTotalEggsRecovered;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:11:0): flames the level's first egg
   thief still there, as this player's dragon would. 1 when done. */
__attribute__((export_name("native_mp_test_thief"))) int
native_mp_test_thief(void) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (a->type == ACTOR_TYPE_EGG_THIEF && a->mode < ACTOR_MODE_DORMANT) {
      a->flags |= ACTOR_HIT_FLAME;
      return 1;
    }
  }
  return 0;
}
