/* src/native/game/mp/kills.c — multiplayer: the level's defeated actors.
 *
 * The game keeps the loaded actors defeated in this visit of the level in
 * g_anLiveKillBitmap (one bit per actor). Each player sends theirs
 * (src/native/host/mp_net.c), and an actor another player in the level has
 * defeated goes from this game too: so a player who joins, arrives later or
 * respawns finds the level as the group left it.
 *
 * A defeat seen together (a shared hit, actors.c) plays here as well, with
 * its death and its drop: an actor is only taken out once another player's
 * bit has stood for MP_KILL_WAIT frames and this game still has it. */

#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_kills_union") int host_mp_kills_union(unsigned int *out);
int printf(const char *fmt, ...);

int MpIsBoss(const Actor *a); /* boss.c: their defeat is the boss sync's */

#define MP_KILL_WAIT (5 * 60) /* frames another player's defeat waits */
#define MP_KILL_CHECK 15      /* frames between looks */

static int s_level = -1;
static int s_clock;
static int s_since[256]; /* frame another player's bit was first seen, 0 none */

static int IsFlightLevel(int level) {
  return level % 10 == 5 && level >= 10 && level < 70;
}

/* Hook: each gameplay frame, after the actors' update (actors.c). */
void MpSyncKills(void) {
  unsigned int others[8];
  Actor *a;
  int i, taken = 0;

  if (g_nActiveLevelId != s_level) {
    s_level = g_nActiveLevelId;
    for (i = 0; i < 256; i++) {
      s_since[i] = 0;
    }
  }
  s_clock++;
  /* Flight levels share their targets their own way (flight.c). */
  if (!host_mp_active() || IsFlightLevel(g_nActiveLevelId) ||
      s_clock % MP_KILL_CHECK != 0) {
    return;
  }
  if (host_mp_kills_union(others) <= 0) {
    for (i = 0; i < 256; i++) {
      s_since[i] = 0;
    }
    return;
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    int bit = 1 << (i & 31);

    if ((others[i >> 5] & bit) == 0 ||
        (g_anLiveKillBitmap[i >> 5] & bit) != 0) {
      s_since[i] = 0; /* not another's, or this game's already */
      continue;
    }
    if (s_since[i] == 0) {
      s_since[i] = s_clock;
      continue;
    }
    if (s_clock - s_since[i] < MP_KILL_WAIT) {
      continue;
    }
    s_since[i] = 0;
    MarkActorLiveKill(a);
    if (a->mode < ACTOR_MODE_DORMANT && !MpIsBoss(a)) {
      DespawnActorRecord(a);
      taken++;
    }
  }
  if (taken > 0) {
    printf("mp: %d actors the group defeated are gone here too\n", taken);
  }
}

/* Test hook (SPYROMP_TEST_SCENE=frame:16:0): flames every loaded actor that
   is not a gem, as this game's dragon would; how many. */
__attribute__((export_name("native_mp_test_kills"))) int
native_mp_test_kills(void) {
  Actor *a;
  int n = 0;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (a->mode < ACTOR_MODE_DORMANT &&
        (a->type < ACTOR_TYPE_GEM_1 || a->type > ACTOR_TYPE_GEM_25)) {
      a->flags |= ACTOR_HIT_FLAME;
      n++;
    }
  }
  return n;
}
