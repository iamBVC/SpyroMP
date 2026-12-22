/* scenes.c — multiplayer: the scenes one player starts play for everyone.

   Three kinds start in the actors' update (a gameplay frame) and change the
   game while they run, so every player in the level plays them too:
     SC_RESCUE  a freed dragon (GS_DRAGON_RESCUE): the statue goes, its
                checkpoint arms, Spyro is placed before it;
     SC_TALK    a talking dragon's dialogue (GS_ACTOR_CUTSCENE), with its
                page and the worlds' balloonist state;
     SC_ENDING  Gnasty Gnorc's or Gnasty's Loot's ending (GS_CUTSCENE).
   MpSyncScenes runs right after the actors' update: a scene this game just
   started goes to the others, and otherwise one another player started is
   started here the way the game starts it, at the same point of the frame.
   One that comes while this player is elsewhere (another scene, the pause
   menu) waits until it is back in play.

   Counters are shared by progress (mp_net.c), so a dragon freed here for
   another player is not counted again. A dialogue another player started is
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
void MpLifeFrame(void); /* life.c */
void MpLifeGameplayFrame(void);
void MpCheckEggs(void); /* actors.c */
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
static int s_rescues[8];     /* statues freed elsewhere, from progress */
static int s_n_rescues;
/* Where this player's dragon stood when another player's rescue began: put
   back when it ends (MpRescueEnd), as the scene moves it before the statue. */
static int s_rescue_saved;
static int s_rescue_pos[3];
static unsigned char s_rescue_euler[3];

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

/* As the statue's own touch does (the overlays' ACTOR_TYPE_DRAGON_STATUE). */
static int PlayRescue(int idx) {
  Actor *a = &g_pActorListBase[idx];
  DragonStatueState *st;
  int rotZ;

  if (idx < 0 || a >= g_pActorPoolDynBase || a->type != ACTOR_TYPE_DRAGON_STATUE ||
      a->mode >= ACTOR_MODE_DORMANT || a->mode == STATUE_RESCUING) {
    return 0;
  }
  st = a->state;
  rotZ = st->partner != -1 ? g_pActorListBase[st->partner].rotZ : st->facing;
  CommitActorKillGems(0, a);
  SetSpawnAnchorFromActor(a, rotZ);
  if (st->reward != -1 || st->cutsceneId == st->reward) {
    /* A statue with no rescue scene: it just goes. */
    if (st->partner != -1) {
      g_pActorListBase[st->partner].mode = CHECKPT_ARMED;
    }
    DespawnActorRecord(a);
    return 1;
  }
  CopyVector(s_rescue_pos, g_anSpyroWorldPos);
  /* The body's angles (what is drawn), as the reset rebuilds them. */
  s_rescue_euler[0] = (unsigned char)(g_nSpyroBodyPitch >> 4);
  s_rescue_euler[1] = (unsigned char)(g_nSpyroBodyRoll >> 4);
  s_rescue_euler[2] = (unsigned char)(g_nSpyroBodyYaw >> 4);
  s_rescue_saved = 1;
  a->mode = STATUE_RESCUING;
  a->rotX = st->rotX;
  a->rotY = st->rotY;
  a->posZ = st->restZ;
  BeginDragonRescue(a);
  /* The player who freed it counts it; progress brings that count here. */
  g_nTotalDragonsRescued--;
  g_anLevelDragonsRescued[g_nLevelIndex]--;
  ZeroVector(MP_SPY_HEAD_LOOK);
  g_dwSpyroRequestMask = (SPYRO_RQ_PENDING | SPYRO_RQ_VEL_X | SPYRO_RQ_VEL_Y |
                     SPYRO_RQ_VEL_Z | SPYRO_RQ_RAW_VELOCITY |
                     SPYRO_RQ_FORCE_STATE | SPYRO_RQ_FREEZE_INPUT);
  if (g_nSpyroAirborneFrames != 0) {
    g_nSpyroRequestState = SPYRO_ST_FALL;
    g_anSpyroRequestVelocity[0] = g_anSpyroMotionVec[0] >> 8;
    g_anSpyroRequestVelocity[1] = g_anSpyroMotionVec[1] >> 8;
    g_anSpyroRequestVelocity[2] = g_anSpyroMotionVec[2] > 0 ? 0 : g_anSpyroMotionVec[2] >> 6;
  } else {
    g_nSpyroRequestState = SPYRO_ST_STOP;
    CopyVector(g_anSpyroRequestVelocity, g_anSpyroMotionVec);
    RShiftVector3(g_anSpyroRequestVelocity, 6);
    g_anSpyroRequestVelocity[2] = 0;
    if (g_anSpyroRequestVelocity[0] != 0 || g_anSpyroRequestVelocity[1] != 0) {
      ScaleVector3ByRatio(g_anSpyroRequestVelocity,
                          VectorLength(g_anSpyroRequestVelocity, VEC_LEN_XY), 0x60);
    }
    g_anSpyroRequestVelocity[2] = 0;
  }
  return 1;
}

/* Called by EndDragonRescueToWorld before it resets Spyro and puts the
   camera back on him: after another player's rescue, this player's dragon
   goes back where it stood (the player who freed the dragon stays before
   the statue, as in the game). */
void MpRescueEnd(void) {
  if (!s_rescue_saved) {
    return;
  }
  s_rescue_saved = 0;
  printf("mp: back where this dragon stood before the rescue (from %d %d %d "
         "to %d %d %d)\n",
         g_anSpyroWorldPos[0], g_anSpyroWorldPos[1], g_anSpyroWorldPos[2],
         s_rescue_pos[0], s_rescue_pos[1], s_rescue_pos[2]);
  CopyVector(g_anSpyroWorldPos, s_rescue_pos);
  g_abSpyroPersistentEuler[0] = s_rescue_euler[0];
  g_abSpyroPersistentEuler[1] = s_rescue_euler[1];
  g_abSpyroPersistentEuler[2] = s_rescue_euler[2];
}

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

/* Called by native_mp_despawn (progress.c) for a statue another player freed:
   its rescue plays at the next MpSyncScenes. */
void MpRemoteRescue(int idx) {
  int i;

  for (i = 0; i < s_n_rescues; i++) {
    if (s_rescues[i] == idx) {
      return;
    }
  }
  if (s_n_rescues < 8) {
    s_rescues[s_n_rescues++] = idx;
  }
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
  MpCheckEggs();
  MpLifeGameplayFrame();
  if (g_nGamestate != GS_GAMEPLAY) {
    return; /* respawned: nobody was left alive */
  }
  /* A scene started below is another player's: not sent back. */
  s_was_in_play = 0;
  while (s_n_rescues > 0) {
    int idx = s_rescues[0], started;

    s_n_rescues--;
    for (int i = 0; i < s_n_rescues; i++) {
      s_rescues[i] = s_rescues[i + 1];
    }
    started = PlayRescue(idx);
    if (started && g_nGamestate != GS_GAMEPLAY) {
      return;
    }
  }
  while (host_mp_scene_next(ev)) {
    int started = 0;

    switch (ev[0]) {
    case SC_RESCUE:
      started = PlayRescue((int)ev[1]);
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
   here the way the game does, so it goes to the others. KIND 2: the level's
   first talking dragon, at page ARG; KIND 3: ending ARG. 1 if it started. */
__attribute__((export_name("native_mp_test_scene"))) int
native_mp_test_scene(int kind, int arg) {
  int i, started = 0;

  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  if (kind == SC_TALK) {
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

/* --- the pause menu, for everyone --------------------------------------------- */

static int s_prev_gs = -1; /* the gamestate MpSyncPause last left */
static int s_shared_pause; /* the menu open came from pausing (here or not) */
static int s_close_wanted; /* another player closed it; done once it is drawn */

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

/* Called at the top of GamestateUpdate. Pausing from play opens the pause
   menu for everyone in play; leaving it and its inventory page (back to the
   game, or out of the level) closes it for everyone. */
void MpSyncPause(void) {
  int gs = g_nGamestate, v;

  if (gs == GS_RESPAWN || gs == GS_GAME_OVER) {
    MpLevelReloaded(); /* once back in play */
  }
  MpLifeFrame();
  if (s_prev_gs == GS_GAMEPLAY && gs == GS_PAUSE_MENU) {
    host_mp_menu_out(1);
    s_shared_pause = 1;
    s_close_wanted = 0;
  } else if (s_shared_pause && InPauseMenus(s_prev_gs) && !InPauseMenus(gs)) {
    if (!s_close_wanted) {
      host_mp_menu_out(0); /* closed here, not for another player */
    }
    s_shared_pause = 0;
    s_close_wanted = 0;
  } else if (!InPauseMenus(gs)) {
    s_shared_pause = 0;
    s_close_wanted = 0;
  }

  v = host_mp_menu_next();
  if (MpSyncFlightResults(s_prev_gs, v)) {
    v = -1; /* a flight results choice, not the pause menu's */
  }
  if (v == 1 && gs == GS_GAMEPLAY && g_nCinematicActive == 0) {
    EnterPauseMenu(1);
    s_shared_pause = 1;
    s_close_wanted = 0;
  } else if (v == 0 && s_shared_pause && InPauseMenus(gs)) {
    s_close_wanted = 1;
  }
  /* Closing waits until the menu has been drawn: the frozen game picture it
     puts back is taken then. */
  if (s_close_wanted && InPauseMenus(g_nGamestate) && g_nMenuDrawFrames >= 5) {
    ClosePauseMenus();
  }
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
