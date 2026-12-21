/* src/native/game/mp/progress.c — multiplayer: shared progress, game side.
 *
 * The host side (src/native/host/mp_net.c) merges every player's progress
 * (the per-level kill bitmaps and the gem / dragon / egg counters) straight in
 * RAM. What it can't do from outside is take a gem another player just
 * picked up out of the level this player is standing in: that is this. */

#include "actor_modes.h"
#include "actor_states.h"
#include "actor_type.h"
#include "camera.h"
#include "cd_stream.h"
#include "emit_record.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"
#include "memcard.h"
#include "save_game.h"

void MpRemoteRescue(int idx); /* scenes.c */

/* Called by the host for each kill-bitmap bit of the current level that
   another player set. Despawns loaded actor IDX when it is a gem still in
   the level (enemies wait for the enemy sync), or has a freed dragon's
   statue go or play its rescue (MAY_PLAY); 1 if it did. */
__attribute__((export_name("native_mp_despawn"))) int
native_mp_despawn(int idx, int may_play) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY || idx < 0 || idx >= 256) {
    return 0;
  }
  a = &g_pActorListBase[idx];
  if (a >= g_pActorPoolDynBase || a->mode >= ACTOR_MODE_DORMANT) {
    return 0;
  }
  if (a->type == ACTOR_TYPE_DRAGON_STATUE && a->mode != STATUE_RESCUING) {
    /* Another player freed this dragon: its rescue plays here too (scenes.c,
       at the point of the frame the game starts one). Taking the group's
       progress on joining, it just goes, as when the statue holds a dragon
       already freed: its checkpoint arms and the statue goes. */
    DragonStatueState *st = a->state;

    if (may_play) {
      MpRemoteRescue(idx);
      return 1;
    }

    if (st->partner != -1) {
      g_pActorListBase[st->partner].mode = CHECKPT_ARMED;
    }
    g_pfnLevelEmitParticles(6, EMIT_ACTOR_SPARK, a, 0xffffff);
    DespawnActorRecord(a);
    return 1;
  }
  if (a->type < ACTOR_TYPE_GEM_1 || a->type > ACTOR_TYPE_GEM_25) {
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
/* Test hook (SPYROMP_TEST_DRAGON): frees the level's first dragon statue the
   way the statue does for a dragon already freed, without the cutscene.
   Returns the statue's actor index, -1 when there is none. */
__attribute__((export_name("native_mp_test_dragon"))) int
native_mp_test_dragon(void) {
  Actor *a;

  if (g_nGamestate != GS_GAMEPLAY) {
    return -1;
  }
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != 0xFF; a++) {
    DragonStatueState *st;

    if (a->type != ACTOR_TYPE_DRAGON_STATUE || a->mode >= ACTOR_MODE_DORMANT) {
      continue;
    }
    st = a->state;
    CommitActorKillGems(0, a);
    g_anLevelDragonsRescued[g_nLevelIndex]++;
    g_nTotalDragonsRescued++;
    if (st->partner != -1) {
      g_pActorListBase[st->partner].mode = CHECKPT_ARMED;
    }
    DespawnActorRecord(a);
    return a - g_pActorListBase;
  }
  return -1;
}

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

/* Called by the host to send this player after the group: leaves the level
   the way a portal or going home does (BeginWorldHubReturn), with the flight
   out and the gem tally, for LEVEL instead of the world's home. 1 once
   started, 0 while not in gameplay (the host retries). */
__attribute__((export_name("native_mp_follow"))) int native_mp_follow(int level) {
  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  InitLightVectorConstants();
  g_nCdStreamState = LSTREAM_PRESERVE;
  g_nLevelTransitionPhase = 0;
  g_nCameraNextMode = (CAM_HELD | CAM_MODE_LEVEL_TRANSITION);
  g_nEnteredPortalIdx = -1;
  /* As a portal does: a home world keeps the level last left, so the player
     comes back out of that one's portal. */
  if (LEVEL_IN_WORLD(g_nActiveLevelId) != LEVEL_HOME_SLOT) {
    g_nReturnPortalLevelId = g_nActiveLevelId;
  }
  g_nGamestate = GS_LEVEL_LOAD;
  g_nPortalTransitionActive = 1;
  g_nLevelTransitionTallyActive = 1;
  g_nSkipGamestateDraw = 1;
  g_nNextLevelId = level;
  return 1;
}

/* --- the client's save ---------------------------------------------------- */

extern int MemCardCreateFile(int chan, char *name, int blocks);
extern int g_nSaveSlotLoaded; /* main_shared.h */
extern int ReadRootCounter2(void);
extern unsigned char g_abSaveFileHeaderTemplate[512]; /* main data, 0x8006f494 */

/* Called by the host once a joining game has taken the group's progress:
   saves it to this player's own card (a multiplayer card, see native_card_path
   in main.c), in the slot this game loaded, or else in slot 1 of the save file
   (made as the title screen makes it when the card has none). Later saves
   from the save menu go to the same slot. 1 when saved. */
__attribute__((export_name("native_mp_save_progress"))) int
native_mp_save_progress(void) {
  static MemCardSaveFile file;
  int cmd, res = McErrNone;

  if (g_nSaveSlotLoaded == 0) {
    int tag;

    MemCardRead(0, g_szMemCardSaveName, &file.header, 0, sizeof(file.header));
    MemCardSync(1, &cmd, &res);
    if (res == McErrNone) {
      tag = file.header.clut[15];
    } else {
      if (MemCardCreateFile(0, g_szMemCardSaveName, 1) != McErrNone) {
        return 0;
      }
      CopyWords(&file, g_abSaveFileHeaderTemplate,
                sizeof(g_abSaveFileHeaderTemplate));
      tag = ReadRootCounter2() & 0xFFFF;
      file.header.clut[15] = (unsigned short)tag;
      for (int i = 0; i < 3; i++) {
        BuildSaveGameBuffer((unsigned char *)&file.saves[i]);
      }
      MemCardWrite(0, g_szMemCardSaveName, &file, 0, sizeof(file));
      MemCardSync(1, &cmd, &res);
      if (res != McErrNone) {
        return 0;
      }
    }
    g_nSaveSlotLoaded = 1;
    g_nSaveSlotSelected = 0; /* port A */
    g_nSaveSlotIndex = 0;
    g_nSaveFileTag = tag;
  }
  BuildSaveGameBuffer((unsigned char *)&file.saves[0]);
  MemCardWrite(g_nSaveSlotSelected, g_szMemCardSaveName, &file.saves[0],
               MEMCARD_SAVE_OFFSET(g_nSaveSlotIndex), SAVE_IMAGE_BYTES);
  MemCardSync(1, &cmd, &res);
  return res == McErrNone;
}
