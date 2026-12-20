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
 * the other games. */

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

static int IsGem(const Actor *a) {
  return a->type >= ACTOR_TYPE_GEM_1 && a->type <= ACTOR_TYPE_GEM_25;
}

/* Hook: after g_pfnLevelUpdateActors, in gameplay. */
void MpAfterActorsUpdate(void) {
  static MpActorRec recs[MP_BATCH];
  static int pools[MP_BATCH];
  int n, i;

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
          (a->gridCell < 0 && a->cullRadius == ACTOR_CULL_HIDDEN)) {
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
}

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
  /* The hits this player's dragon landed this frame. */
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    int bits = a->flags & ACTOR_HIT_BY_SPYRO;

    if (bits != 0 && !reported[i] && a->mode < ACTOR_MODE_DORMANT) {
      host_mp_hit_out(i, bits);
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
    a->flags |= hits[2 * i + 1];
    reported[idx] = 1; /* not this player's to report */
  }
}

/* Hook: CollectPickupActor, for gems an enemy dropped. */
void MpOnPickup(Actor *a) {
  if (a >= g_pActorPoolDynBase && IsGem(a) && host_mp_active()) {
    host_mp_pickup_out(a->poolIndex);
  }
}
