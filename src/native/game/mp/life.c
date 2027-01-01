/* life.c — multiplayer: a player out of lives waits for the others.

   A player who dies with a spare life left respawns at the checkpoint and
   loses it, as the game does. One with none left gets no game over: in a
   level (not a flight level, see flight.c) Spyro is hidden and held where he
   last stood, and the game goes on around him (mp_net.c reports him dead, so
   the others do not draw him and he runs no actors). When the group leaves
   the level he comes back, with 1 spare life. When nobody in the level is
   left alive, everyone there respawns at the start of the level with 1
   spare life. */

#include "actor.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "sparx.h"
#include "spyro_state.h"

__attribute__((import_module("host"), import_name("mp_living_others")))
int host_mp_living_others(void);

/* Nobody alive this long: the group respawns. Past MP_ALL_DEAD_SURE frames
   it is decided, even if another waiting player respawns first. */
#define MP_ALL_DEAD_FRAMES 60
#define MP_ALL_DEAD_SURE 10
#define MP_REVIVED_LIVES 1

int printf(const char *fmt, ...);

extern int g_nSpyroAirborneFrames;

static int s_dead;         /* waiting for the group */
static int s_dead_level;   /* the level it happened in */
static int s_pos[3];       /* where Spyro is held */
static int s_safe_pos[3];  /* the last place he stood on the ground */
static int s_alone_frames; /* frames with nobody alive in the level */
static int s_respawning;   /* TriggerRespawnOrGameOver called from here */

__attribute__((export_name("native_mp_is_dead"))) int native_mp_is_dead(void) {
  return s_dead;
}

/* Called at the top of TriggerRespawnOrGameOver: 1 when this death waits for
   the group instead (the respawn is skipped). */
int MpOnDeath(void) {
  if (s_dead) {
    return 1; /* held already: a hazard or fall check firing again */
  }
  /* A spare life left (or a game alone): the game's own respawn. */
  if (s_respawning || g_nFlightLevelActive || g_nExtraLives > 0 ||
      host_mp_living_others() < 0) {
    return 0;
  }
  s_dead = 1;
  s_dead_level = g_nActiveLevelId;
  s_alone_frames = 0;
  s_pos[0] = s_safe_pos[0];
  s_pos[1] = s_safe_pos[1];
  s_pos[2] = s_safe_pos[2];
  return 1;
}

static void Revive(int lives) {
  s_dead = 0;
  g_nExtraLives = lives;
  g_nSparxHealth = SPARX_GOLD;
  g_nSparxHealthStash = SPARX_GOLD;
  g_nSpyroDrawSuppressed = 0;
  g_dwSpyroRequestMask = 0;
}

/* Called at the top of every frame (scenes.c MpBeginFrame). */
void MpLifeFrame(void) {
  if (!s_dead) {
    return;
  }
  /* The group left: a level load (or any other level) brings him back. */
  if (g_nGamestate == GS_LEVEL_LOAD || g_nActiveLevelId != s_dead_level ||
      g_nGamestate == GS_TITLE) {
    Revive(MP_REVIVED_LIVES);
  }
}

/* Called each gameplay frame after the actors' update, before Spyro's tick
   (scenes.c MpSyncScenes). */
void MpLifeGameplayFrame(void) {
  if (!s_dead) {
    if (g_nSpyroAirborneFrames == 0 && g_nSparxHealth >= SPARX_GONE) {
      s_safe_pos[0] = g_anSpyroWorldPos[0];
      s_safe_pos[1] = g_anSpyroWorldPos[1];
      s_safe_pos[2] = g_anSpyroWorldPos[2];
    }
    return;
  }
  if (host_mp_living_others() > 0 && s_alone_frames < MP_ALL_DEAD_SURE) {
    s_alone_frames = 0;
  } else if (++s_alone_frames >= MP_ALL_DEAD_FRAMES) {
    /* Nobody left: everyone back at the start of the level (no checkpoint,
       no return portal), with 1 spare life once the respawn takes its own. */
    Revive(MP_REVIVED_LIVES + 1);
    g_nSpawnAnchorValid = 0;
    g_nReturnPortalLevelId = 0;
    g_nPortalTransitionActive = 0;
    s_respawning = 1;
    TriggerRespawnOrGameOver();
    s_respawning = 0;
    printf("mp: nobody left alive: back at the start of the level with %d "
           "spare life\n",
           g_nExtraLives);
    return;
  }
  g_anSpyroWorldPos[0] = s_pos[0];
  g_anSpyroWorldPos[1] = s_pos[1];
  g_anSpyroWorldPos[2] = s_pos[2];
  g_anSpyroMotionVec[0] = g_anSpyroMotionVec[1] = g_anSpyroMotionVec[2] = 0;
  g_nSparxHealth = SPARX_GONE;
  g_nSpyroDrawSuppressed = 1;
  g_dwSpyroRequestMask = SPYRO_RQ_PENDING | SPYRO_RQ_FREEZE_INPUT |
                         SPYRO_RQ_FORCE_STATE | SPYRO_RQ_NO_CLIP;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:9:0 dies, frame:22:0 dies just after
   saving a checkpoint where it is, frame:19:0 dies with no
   spare life left, frame:10:0 leaves the level for its world's home as its
   exit does). 1 when done. */
__attribute__((export_name("native_mp_test_life"))) int
native_mp_test_life(int kind) {
  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  if (kind == 9 || kind == 19 || kind == 22) {
    if (kind == 22) {
      static Actor here;

      CopyVector(&here.posX, g_anSpyroWorldPos);
      here.posZ -= SPYRO_RADIUS;
      SetSpawnAnchorFromActor(&here, 0);
    }
    if (kind == 19) {
      g_nExtraLives = 0;
    }
    g_nSparxHealth = SPARX_GONE;
    TriggerRespawnOrGameOver();
    return 1;
  }
  if (kind == 10) {
    g_abLevelExited[g_nLevelIndex] = 1;
    BeginWorldHubReturn();
    return 1;
  }
  return 0;
}
