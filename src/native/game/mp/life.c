/* life.c — multiplayer: a player who dies waits for the others.

   In a level (not a flight level, see flight.c), a player who dies while
   another player in the same level is alive does not respawn: Spyro is
   hidden and held where he last stood, and the game goes on around him
   (mp_net.c reports him dead, so the others do not draw him and he runs no
   actors). When the group leaves the level he comes back, with 1 spare life.
   If nobody in the level is left alive, he respawns at the checkpoint as the
   game does, without losing a life.

   There is no game over: a player who would get one (the last in the level
   to die, with no spare life left) respawns at the checkpoint with 1 spare
   life, and so does a waiting one with none left. */

#include "actor.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "sparx.h"
#include "spyro_state.h"

__attribute__((import_module("host"), import_name("mp_living_others")))
int host_mp_living_others(void);
__attribute__((import_module("host"), import_name("mp_others_respawning")))
int host_mp_others_respawning(void);

/* Nobody alive this long (the others dead, or gone): respawn too. */
#define MP_ALL_DEAD_FRAMES 60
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
  if (s_respawning || g_nFlightLevelActive) {
    return 0;
  }
  if (host_mp_living_others() <= 0) {
    if (host_mp_living_others() == 0 && g_nExtraLives == 0) {
      /* The last in the level, with no life left: no game over in a group
         game, the respawn leaves 1. */
      printf("mp: out of lives: back at the checkpoint with %d\n",
             MP_REVIVED_LIVES);
      g_nExtraLives = MP_REVIVED_LIVES + 1;
    }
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

/* Called at the top of every frame (scenes.c MpSyncPause). */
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
  /* The last one alive died and respawns (or is gone): everyone does. */
  if (host_mp_others_respawning() > 0) {
    s_alone_frames = MP_ALL_DEAD_FRAMES;
  } else if (host_mp_living_others() > 0) {
    s_alone_frames = 0;
  } else {
    s_alone_frames++;
  }
  if (s_alone_frames >= MP_ALL_DEAD_FRAMES) {
    /* Nobody left: back at the checkpoint, the life it costs given back
       (and 1, if there was none left). */
    Revive((g_nExtraLives > MP_REVIVED_LIVES ? g_nExtraLives
                                             : MP_REVIVED_LIVES) +
           1);
    s_respawning = 1;
    TriggerRespawnOrGameOver();
    s_respawning = 0;
    printf("mp: nobody left alive: back at the checkpoint with %d spare "
           "lives\n",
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

/* Test hook (SPYROMP_TEST_SCENE=frame:9:0 dies, frame:19:0 dies with no
   spare life left, frame:10:0 leaves the level for its world's home as its
   exit does). 1 when done. */
__attribute__((export_name("native_mp_test_life"))) int
native_mp_test_life(int kind) {
  if (g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  if (kind == 9 || kind == 19) {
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
