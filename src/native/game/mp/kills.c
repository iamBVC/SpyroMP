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
 * bit has stood for MP_KILL_WAIT frames and this game still has it. One
 * taken out leaves its gems here too, unless the group already has them, so
 * any player can pick them up (a pickup takes them out of the other games,
 * actors.c, and counts for the group). */

#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "actor_states.h"
#include "level_actor_states.h"
#include "level_id.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_active") int host_mp_active(void);
MP_HOST("mp_kills_union") int host_mp_kills_union(unsigned int *out);
int printf(const char *fmt, ...);

int MpIsBoss(const Actor *a);     /* boss.c: their defeat is the boss sync's, */
int MpBossRunsElsewhere(int idx); /* while another game still runs them */
void MpGemLate(int idx);          /* gems.c */
extern int g_nMpTestFly;          /* gems.c */

#define MP_KILL_WAIT (5 * 60) /* frames another player's defeat waits */
#define MP_KILL_CHECK 15      /* frames between looks */

static int s_level = -1;
static int s_clock;
static int s_since[256]; /* frame another player's bit was first seen, 0 none */

/* Leaves the gems a defeated actor drops, when it has some the group has
   not picked up yet (the level's kill table has that bit once they are). */
static int DropGems(Actor *a, int idx) {
  int kind = a->dropKind & 0x7F;

  if (kind < ACTOR_TYPE_GEM_1 || kind > ACTOR_TYPE_GEM_25 ||
      (a->killGroup & ACTOR_KILL_DROPPED) != 0 ||
      (g_anLevelKillBitmapTable[g_nLevelIndex * 8 + (idx >> 5)] &
       (1 << (idx & 31))) != 0) {
    return 0;
  }
  MpGemLate(idx);
  return SpawnActorDeathDrop(a, DROP_HOP, 0, 0) != 0;
}

/* Metalhead's pods are his health, but the game does not count them among
   the defeated actors: a broken one is added here, so it goes from the games
   that were too far to see it break, or that load the level again. */
static void NotePods(void) {
  static unsigned char standing[256];
  Actor *a;
  int i;

  if (g_nActiveLevelId != LEVEL_METALHEAD) {
    return;
  }
  for (i = 0, a = g_pActorListBase; i < 256 && a < g_pActorPoolDynBase &&
                                    a->mode != ACTOR_MODE_END;
       i++, a++) {
    if (a->type != ACTOR_TYPE_PLATFORM_POD) {
      standing[i] = 0;
    } else if (a->mode < ACTOR_MODE_DORMANT) {
      standing[i] = 1;
      g_anLiveKillBitmap[i >> 5] &= ~(1 << (i & 31)); /* loaded again */
    } else if (standing[i]) {
      standing[i] = 0;
      MarkActorLiveKill(a);
    }
  }
}

/* A pod goes with the platforms it raised, as when it breaks. */
static void RemovePod(Actor *a) {
  PlatformPodState *st = a->state;
  int k;

  if (st == 0) {
    return;
  }
  if (st->init != 0 && st->counter != 0) {
    (*st->counter)--;
  }
  for (k = 0; k < 4; k++) {
    if (st->kids[k] != 0) {
      DespawnActorRecord(st->kids[k]);
      st->kids[k] = 0;
    }
  }
}

static int IsFlightLevel(int level) {
  return level % 10 == 5 && level >= 10 && level < 70;
}

/* Hook: each gameplay frame, after the actors' update (actors.c). */
void MpSyncKills(void) {
  unsigned int others[8];
  Actor *a;
  int i, taken = 0, gems = 0;

  if (g_nActiveLevelId != s_level) {
    s_level = g_nActiveLevelId;
    for (i = 0; i < 256; i++) {
      s_since[i] = 0;
    }
  }
  s_clock++;
  NotePods();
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
    if (MpIsBoss(a) && MpBossRunsElsewhere(i)) {
      continue; /* its end is still playing there: later */
    }
    s_since[i] = 0;
    MarkActorLiveKill(a);
    if (a->mode < ACTOR_MODE_DORMANT) {
      if (a->type == ACTOR_TYPE_PLATFORM_POD) {
        RemovePod(a);
      }
      gems += DropGems(a, i);
      DespawnActorRecord(a);
      taken++;
    }
  }
  if (taken > 0) {
    printf("mp: %d actors the group defeated are gone here too (%d left "
           "their gems)\n",
           taken, gems);
  }
}

static int s_test_bits;  /* the hit it gives */
static int s_test_flame; /* the next loaded actor to flame, plus 1 */

/* Hook: with this game's own hits (actors.c), for the test below: one actor
   a frame, as the hits sent to the others wait in a short queue. */
void MpTestFlames(void) {
  while (s_test_flame > 0) {
    Actor *a = &g_pActorListBase[s_test_flame - 1];

    if (a >= g_pActorPoolDynBase || a->mode == ACTOR_MODE_END) {
      s_test_flame = 0;
      return;
    }
    s_test_flame++;
    if (a->mode < ACTOR_MODE_DORMANT &&
        (a->type < ACTOR_TYPE_GEM_1 || a->type > ACTOR_TYPE_GEM_25)) {
      a->flags |= s_test_bits;
      return;
    }
  }
}

/* Test hook (SPYROMP_TEST_SCENE=frame:16:HOW): hits every loaded actor that
   is not a gem, one a frame, as this game's dragon would; how many. HOW: 0
   flames, 1 charges, 2 flames, with every gem dropped from then on
   flying to the dragon; 3 only sets that, for the other game. */
__attribute__((export_name("native_mp_test_kills"))) int
native_mp_test_kills(int how) {
  Actor *a;
  int n = 0;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (a->mode < ACTOR_MODE_DORMANT &&
        (a->type < ACTOR_TYPE_GEM_1 || a->type > ACTOR_TYPE_GEM_25)) {
      n++;
    }
  }
  g_nMpTestFly = how >= 2;
  s_test_flame = how != 3;
  s_test_bits = how == 1 ? ACTOR_HIT_CHARGE : ACTOR_HIT_FLAME;
  return n;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:17:0): picks up the first gem an enemy
   dropped, as this game's dragon would; its dropper's index, or -1. */
__attribute__((export_name("native_mp_test_pick"))) int
native_mp_test_pick(void) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY) {
    return -1;
  }
  for (a = g_pActorPoolDynBase; a->mode != ACTOR_MODE_END; a++) {
    if (a->mode < ACTOR_MODE_DORMANT && a->type >= ACTOR_TYPE_GEM_1 &&
        a->type <= ACTOR_TYPE_GEM_25) {
      int dropper = a->poolIndex;

      CollectPickupActor(a);
      DespawnActorRecord(a);
      return dropper;
    }
  }
  return -1;
}
