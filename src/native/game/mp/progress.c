/* src/native/game/mp/progress.c — multiplayer: shared progress, game side.
 *
 * The host side (src/native/host/mp_net.c) merges every player's progress
 * (the per-level kill bitmaps and the gem / dragon / egg counters) straight in
 * RAM. What it can't do from outside is take a gem another player just
 * picked up out of the level this player is standing in: that is this. */

#include "actor_type.h"
#include "emit_record.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"

/* Called by the host for each kill-bitmap bit of the current level that
   another player set. Despawns loaded actor IDX when it is a gem still in
   the level (enemies wait for the enemy sync); 1 if it did. */
__attribute__((export_name("native_mp_despawn"))) int native_mp_despawn(int idx) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY || idx < 0 || idx >= 256) {
    return 0;
  }
  a = &g_pActorListBase[idx];
  if (a >= g_pActorPoolDynBase || a->mode >= ACTOR_MODE_DORMANT ||
      a->type < ACTOR_TYPE_GEM_1 || a->type > ACTOR_TYPE_GEM_25) {
    return 0;
  }
  g_pfnLevelEmitParticles(6, EMIT_ACTOR_SPARK, a,
                          g_adwActorBurstColors[a->type]);
  MarkActorLiveKill(a);
  DespawnActorRecord(a);
  return 1;
}

/* Test hook (SPYROMP_TEST_PICKUP on the host): picks up the loaded gem
   nearest to Spyro the way the game does, then takes it out of the level.
   Returns its pool index, or -1 when there is none. */
__attribute__((export_name("native_mp_test_pickup"))) int
native_mp_test_pickup(void) {
  Actor *a, *best = 0;
  unsigned int best_d = 0xffffffffu;
  int i;

  if (g_nGamestate != GS_GAMEPLAY) {
    return -1;
  }
  for (i = 0, a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != 0xFF;
       i++, a++) {
    int dx, dy;
    unsigned int d;

    if (a->mode >= ACTOR_MODE_DORMANT || a->type < ACTOR_TYPE_GEM_1 ||
        a->type > ACTOR_TYPE_GEM_25) {
      continue;
    }
    dx = (a->posX - g_anSpyroWorldPos[0]) >> 4;
    dy = (a->posY - g_anSpyroWorldPos[1]) >> 4;
    d = (unsigned int)(dx * dx + dy * dy);
    if (d < best_d) {
      best_d = d;
      best = a;
    }
  }
  if (best == 0) {
    return -1;
  }
  CollectPickupActor(best);
  DespawnActorRecord(best);
  return best - g_pActorListBase;
}
