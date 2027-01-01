/* scenes.c — multiplayer: the scenes one player starts, and the others.

   They start in the actors' update (a gameplay frame). Two kinds change the
   game while they run, so every player in the level plays them too:
     SC_TALK    a talking dragon's dialogue (GS_ACTOR_CUTSCENE), with its
                page and the worlds' balloonist state;
     SC_ENDING  Gnasty Gnorc's or Gnasty's Loot's ending (GS_CUTSCENE).
   The third plays only for the player who started it:
     SC_RESCUE  a freed dragon (GS_DRAGON_RESCUE): for the others its statue
                goes at once (progress.c MpFreeStatue) and they play on.
   MpSyncScenes runs right after the actors' update: a scene this game just
   started goes to the others, and otherwise one another player started is
   started here the way the game starts it, at the same point of the frame.
   One that comes while this player is elsewhere (another scene, the pause
   menu) waits until it is back in play.

   A dialogue another player started is
   only watched: at the balloonist's travel menus it closes, so only the
   player who talked chooses where the group flies. */

#include "actor.h"
#include "actor_cutscene.h"
#include "actor_modes.h"
#include "actor_states.h"
#include "actor_type.h"
#include "cutscene_id.h"
#include "cutscene_path.h"
#include "dragon_rescue.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "spyro_block.h"
#include "spyro_state.h"
#include "vecmath.h"

__attribute__((import_module("host"), import_name("mp_scene_out")))
void host_mp_scene_out(int type, unsigned int bits);
__attribute__((import_module("host"), import_name("mp_scene_next")))
int host_mp_scene_next(unsigned int *out);
__attribute__((import_module("host"), import_name("mp_menu_out")))
void host_mp_menu_out(int open);
__attribute__((import_module("host"), import_name("mp_menu_next")))
int host_mp_menu_next(void);

int printf(const char *fmt, ...);
extern int g_nActorCutsceneDialogPage;
extern int g_nActorCutsceneDialogVariant;
extern struct Actor *g_pActorCutsceneActor;
extern int g_anDragonRescueBlock[];

enum {
  SC_RESCUE = 1,
  SC_TALK = 2,
  SC_ENDING = 3,
  SC_FLIGHT_TARGET = 4, /* flight.c */
  SC_FLIGHT_END = 5
};
int MpTakeRemoteFlightTarget(unsigned int bits); /* flight.c */
int MpEndRemoteFlightRun(void);
void MpFlightFrame(void);
int MpSyncFlightResults(int prev_gs, int menu_value);
void MpFlightPausedFrame(void);
int MpFreeStatue(int idx); /* progress.c */
void MpLifeFrame(void); /* life.c */
void MpLifeGameplayFrame(void);
void MpLevelReloaded(void); /* spawned.c */
/* Spyro's head-look vector (the Spyro block's +0x1A4, SpyroObj.headLook). */
#define MP_SPY_HEAD_LOOK ((int *)(0x80078a58 + 0x1A4))
/* SC_TALK's bits: the talker's actor index, the page, then 2 bits per world
   of g_abWorldBalloonistState. */
#define TALK_IDX(b) ((int)((b) & 0x3FF))
#define TALK_PAGE(b) ((int)(((b) >> 10) & 0xFF))
#define TALK_STATE(b, w) ((int)(((b) >> (18 + 2 * (w))) & 3))

static int s_remote_talk;    /* the dialogue running is another player's */
static int s_was_in_play;    /* the last MpSyncScenes found this game in play */
/* --- this game's scenes, out ------------------------------------------------ */

static void ReportLocalScene(void) {
  if (g_nGamestate == GS_DRAGON_RESCUE) {
    Actor *a = (Actor *)g_anDragonRescueBlock[DRW_SOURCE_ACTOR];

    host_mp_scene_out(SC_RESCUE, (unsigned int)(a - g_pActorListBase));
  } else if (g_nGamestate == GS_ACTOR_CUTSCENE && g_pActorCutsceneActor != 0) {
    unsigned int bits =
        (unsigned int)(g_pActorCutsceneActor - g_pActorListBase) & 0x3FF;
    int w;

    bits |= (unsigned int)(g_nActorCutsceneDialogPage & 0xFF) << 10;
    for (w = 0; w < 6; w++) {
      bits |= (unsigned int)(g_abWorldBalloonistState[w] & 3) << (18 + 2 * w);
    }
    host_mp_scene_out(SC_TALK, bits);
  } else if (g_nGamestate == GS_CUTSCENE &&
             (g_nCutsceneId == CUTSCENE_GNASTY_ENDING ||
              g_nCutsceneId == CUTSCENE_LOOT_ENDING)) {
    host_mp_scene_out(SC_ENDING, (unsigned int)g_nCutsceneId);
  }
}

/* --- another player's scenes, played here ------------------------------------ */

/* As the talking dragon's own trigger does, with the sender's page. */
static int PlayTalk(unsigned int bits) {
  int idx = TALK_IDX(bits), w;
  Actor *a = &g_pActorListBase[idx];

  if (a >= g_pActorPoolDynBase || a->type != ACTOR_TYPE_HOME_TALKER ||
      a->mode >= ACTOR_MODE_DORMANT || g_pfnLevelBeginActorCutscene == 0) {
    return 0;
  }
  a->mode = TALKER_REARM;
  g_dwSpyroRequestMask = (SPYRO_RQ_PENDING | SPYRO_RQ_FREEZE_INPUT);
  ResetSpyroLinearMotion();
  ZeroVector(MP_SPY_HEAD_LOOK);
  g_pfnLevelBeginActorCutscene(a);
  for (w = 0; w < 6; w++) {
    if (TALK_STATE(bits, w) > g_abWorldBalloonistState[w]) {
      g_abWorldBalloonistState[w] = (unsigned char)TALK_STATE(bits, w);
    }
  }
  g_nActorCutsceneDialogPage = TALK_PAGE(bits);
  if (g_nActorCutsceneDialogPage == BPAGE_ROSTER) {
    g_nActorCutsceneDialogVariant = (int)GetRandomU32() % 3;
  }
  s_remote_talk = 1;
  return 1;
}

/* As Gnasty Gnorc's fade-out and the loot's lift-off end their levels. */
static int PlayEnding(unsigned int id) {
  if (id != CUTSCENE_GNASTY_ENDING && id != CUTSCENE_LOOT_ENDING) {
    return 0;
  }
  g_abLevelExited[g_nLevelIndex] = 1;
  if (id == CUTSCENE_GNASTY_ENDING) {
    g_nCreditsPageIndex = 0;
  }
  g_nCutsceneId = (int)id;
  g_nGamestate = GS_CUTSCENE;
  g_nSkipGamestateDraw = 1;
  g_nCinematicActive = 0;
  g_nSpyroDrawSuppressed = 0;
  g_pPathTableHead->frame = 0;
  return 1;
}

/* Called from GamestateUpdate right after the actors' update. */
void MpSyncScenes(void) {
  unsigned int ev[2];

  if (g_nGamestate != GS_GAMEPLAY) {
    if (s_was_in_play) {
      ReportLocalScene(); /* the actors just started one */
    }
    s_was_in_play = 0;
    return;
  }
  s_remote_talk = 0;
  MpFlightFrame();
  MpLifeGameplayFrame();
  if (g_nGamestate != GS_GAMEPLAY) {
    return; /* respawned: nobody was left alive */
  }
  /* A scene started below is another player's: not sent back. */
  s_was_in_play = 0;
  while (host_mp_scene_next(ev)) {
    int started = 0;

    switch (ev[0]) {
    case SC_RESCUE:
      MpFreeStatue((int)ev[1]);
      break;
    case SC_TALK:
      started = PlayTalk(ev[1]);
      break;
    case SC_ENDING:
      started = PlayEnding(ev[1]);
      break;
    case SC_FLIGHT_TARGET:
      MpTakeRemoteFlightTarget(ev[1]);
      break;
    case SC_FLIGHT_END:
      started = MpEndRemoteFlightRun();
      break;
    }
    if (started && g_nGamestate != GS_GAMEPLAY) {
      return;
    }
  }
  s_was_in_play = 1;
}

/* Called at the top of ActorCutscene_Update: a dialogue only watched closes
   at the balloonist's travel menus. 1 when it did (skip the frame's update). */
int MpCloseWatchedTalk(void) {
  int page = g_nActorCutsceneDialogPage;

  if (!s_remote_talk || g_nActorCutsceneSubstate != ACS_DIALOGUE ||
      (page != BPAGE_ROSTER && page != BPAGE_CONFIRM_NEXT &&
       page != BPAGE_CONFIRM_HINT)) {
    return 0;
  }
  s_remote_talk = 0;
  g_pfnLevelOnSaveMenuExit();
  return 1;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:kind:arg in mp_net.c): starts a scene
   here the way the game does, so it goes to the others. KIND 1: puts Spyro
   at the level's first dragon statue, which then frees it itself; KIND 2: the level's
   first talking dragon, at page ARG; KIND 3: ending ARG. 1 if it started. */
__attribute__((export_name("native_mp_test_scene"))) int
native_mp_test_scene(int kind, int arg) {
  int i, started = 0;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  if (kind == SC_RESCUE) {
    for (i = 0; &g_pActorListBase[i] < g_pActorPoolDynBase; i++) {
      Actor *a = &g_pActorListBase[i];

      if (a->type == ACTOR_TYPE_DRAGON_STATUE && a->mode == STATUE_IDLE) {
        CopyVector(g_anSpyroWorldPos, &a->posX);
        return 1;
      }
    }
  } else if (kind == SC_TALK) {
    for (i = 0; &g_pActorListBase[i] < g_pActorPoolDynBase; i++) {
      if (g_pActorListBase[i].type == ACTOR_TYPE_HOME_TALKER &&
          g_pActorListBase[i].mode < ACTOR_MODE_DORMANT) {
        unsigned int bits = (unsigned int)i | (unsigned int)(arg & 0xFF) << 10;
        int w;

        for (w = 0; w < 6; w++) {
          bits |= (unsigned int)(g_abWorldBalloonistState[w] & 3) << (18 + 2 * w);
        }
        started = PlayTalk(bits);
        break;
      }
    }
  } else if (kind == SC_ENDING) {
    started = PlayEnding((unsigned int)arg);
  }
  s_remote_talk = 0;
  if (started) {
    ReportLocalScene();
  }
  return started;
}

/* --- every frame, and the pause menu ------------------------------------------ */

static int s_prev_gs = -1; /* the gamestate MpBeginFrame last left */

static int InPauseMenus(int gs) {
  return gs == GS_PAUSE_MENU || gs == GS_INVENTORY; /* inventory: from pause */
}

static void ClosePauseMenus(void) {
  if (g_nGamestate == GS_PAUSE_MENU) {
    ExitPauseMenuToGame(1);
  } else {
    ExitSubMenuToTitle(); /* the inventory's own way back to the game */
  }
}

/* Called at the top of GamestateUpdate. Pausing stops only this game: the
   others play on (mp_net.c's is_away), and a flight level's clock with them. */
void MpBeginFrame(void) {
  int gs = g_nGamestate;

  if (gs == GS_RESPAWN || gs == GS_GAME_OVER) {
    MpLevelReloaded(); /* once back in play */
  }
  MpLifeFrame();
  if (InPauseMenus(gs)) {
    MpFlightPausedFrame();
  }
  MpSyncFlightResults(s_prev_gs, host_mp_menu_next());
  s_prev_gs = g_nGamestate;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:4:0 opens, frame:5:0 closes): as
   pressing Start in play, or choosing Continue in the pause menu. */
__attribute__((export_name("native_mp_test_pause"))) int
native_mp_test_pause(int open) {
  if (open && g_nGamestate == GS_GAMEPLAY) {
    EnterPauseMenu(1);
    return 1;
  }
  if (!open && InPauseMenus(g_nGamestate) && g_nMenuDrawFrames >= 5) {
    ClosePauseMenus();
    return 1;
  }
  return 0;
}
