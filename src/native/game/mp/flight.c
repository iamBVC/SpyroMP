/* flight.c — multiplayer: flight levels are flown together.

   - A target (ring, arch, boat, plane, chest...) one player takes is taken
     for everyone: it goes from every game and counts once in every tally,
     with its time bonus. The overlays' TallyFlightTarget calls come here
     (MpTallyFlightTarget); another player's come from scenes.c.
   - The clock is the host's (mp_net.c flight_frame), the same for all.
   - The run ends for everyone when it ends for one player (time up, a fall,
     the end of the victory lap, Exit in the pause menu): all see the same
     results. The choice made there (try again, or leave) is everyone's. */

#include "actor.h"
#include "actor_modes.h"
#include "actor_type.h"
#include "emit_record.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"

__attribute__((import_module("host"), import_name("mp_scene_out")))
void host_mp_scene_out(int type, unsigned int bits);
#define MP_PAUSED_TIME_LEFT 120 /* frames: 2 s */
__attribute__((import_module("host"), import_name("mp_playing_others")))
int host_mp_playing_others(void);
__attribute__((import_module("host"), import_name("mp_menu_out")))
void host_mp_menu_out(int value);

extern int g_anFlightTargetTally[4];
void TallyFlightTarget(int cls); /* src/main/actor/groups.c */
extern int g_nFlightTimeBonus;
extern int g_nFlightTimeRemaining;
extern int g_nFlightRunClock;

#define SC_FLIGHT_TARGET 4 /* scenes.c's numbering */
#define FLIGHT_CLASSES 4
#define FLIGHT_CLASS_TARGETS 8
#define MENU_FLIGHT_RETRY 2 /* mp_menu_out values */
#define MENU_FLIGHT_LEAVE 3

static unsigned char s_taken[1024 / 8]; /* targets tallied, by actor index */

static int Taken(int idx) { return s_taken[idx >> 3] >> (idx & 7) & 1; }
static void Take(int idx) { s_taken[idx >> 3] |= (unsigned char)(1 << (idx & 7)); }

static int IsFlightTarget(int type) {
  return type == ACTOR_TYPE_FLIGHT_TARGET ||
         type == ACTOR_TYPE_RIDING_FLIGHT_TARGET ||
         type == ACTOR_TYPE_FLIGHT_CHEST ||
         type == ACTOR_TYPE_BANKING_FLIGHT_TARGET;
}

/* The overlays' TallyFlightTarget(cls), for the target ACTOR. */
void MpTallyFlightTarget(Actor *actor, int cls) {
  int idx = actor - g_pActorListBase;

  if (idx < 0 || idx >= 1024 || actor >= g_pActorPoolDynBase) {
    TallyFlightTarget(cls); /* not one of the level's: not shared */
    return;
  }
  if (Taken(idx)) {
    return; /* another player's, counted already */
  }
  Take(idx);
  TallyFlightTarget(cls);
  host_mp_scene_out(SC_FLIGHT_TARGET, (unsigned int)idx | (unsigned int)cls << 10);
}

/* Another player took target IDX of class CLS (scenes.c). */
int MpTakeRemoteFlightTarget(unsigned int bits) {
  int idx = (int)(bits & 0x3FF), cls = (int)(bits >> 10 & 3);
  Actor *a = &g_pActorListBase[idx];

  if (!g_nFlightLevelActive || Taken(idx)) {
    return 0;
  }
  Take(idx);
  TallyFlightTarget(cls);
  if (a < g_pActorPoolDynBase && IsFlightTarget(a->type) &&
      a->mode < ACTOR_MODE_DORMANT) {
    if (a->type == ACTOR_TYPE_FLIGHT_TARGET) {
      /* A ring's time bonus (TargetState.helper, +0x10) is paid out. */
      Actor *bonus = *(Actor **)((char *)a->state + 0x10);

      if (bonus != 0) {
        bonus->mode = TIMEBONUS_COLLECT;
      }
    }
    g_pfnLevelEmitParticles(6, EMIT_ACTOR_SPARK, a, 0xffffff);
    DespawnActorRecord(a);
  }
  return 1;
}

/* Called each gameplay frame (scenes.c): a run starting again (its tallies
   back to 0) forgets the targets taken. */
void MpFlightFrame(void) {
  int i;

  if (!g_nFlightLevelActive) {
    return;
  }
  for (i = 0; i < FLIGHT_CLASSES; i++) {
    if (g_anFlightTargetTally[i] != 0) {
      return;
    }
  }
  for (i = 0; i < (int)sizeof(s_taken); i++) {
    s_taken[i] = 0;
  }
}

/* Called each frame this game is paused (scenes.c): the run goes on for the
   others, so its clock does here too (the host's is everyone's). The time
   left stops short of the end: targets they took may have added to it, which
   is known once back in play. */
void MpFlightPausedFrame(void) {
  int i, taken = 0;

  if (!g_nFlightLevelActive || host_mp_playing_others() <= 0) {
    return;
  }
  for (i = 0; i < FLIGHT_CLASSES; i++) {
    taken += g_anFlightTargetTally[i];
  }
  if (taken >= FLIGHT_CLASSES * FLIGHT_CLASS_TARGETS) {
    return;
  }
  if (g_anFlightClearTimes[g_nActiveWorldIndex] == 0 &&
      g_nFlightTimeBonus > MP_PAUSED_TIME_LEFT) {
    g_nFlightTimeBonus -= g_nFrameStep;
    g_nFlightTimeRemaining -= g_nFrameStep;
  }
  g_nFlightRunClock += g_nFrameStep;
}

/* --- the end of a run and the results ------------------------------------- */

static int s_remote_end;    /* this run's end came from another player */
static int s_choice_wanted; /* another player's choice, waiting for results */
static int s_choice_frames; /* how long it has waited */

/* Ends this run as another player's ended (scenes.c, SC_FLIGHT_END). */
int MpEndRemoteFlightRun(void) {
  if (!g_nFlightLevelActive || g_nGamestate != GS_GAMEPLAY) {
    return 0;
  }
  s_remote_end = 1;
  g_pfnLevelEndFlightRun();
  return 1;
}

/* Closes the results as the results menu does for CHOICE. The player who
   chose is the one paid the course bonuses (shared progress brings the
   gems); here they are only marked paid, as they would be. */
static void ApplyFlightChoice(int choice) {
  int w = g_nActiveWorldIndex, total = 0, i;

  for (i = 0; i < FLIGHT_CLASSES; i++) {
    total += g_anFlightTargetTally[i];
    if (g_anFlightTargetTally[i] >= FLIGHT_CLASS_TARGETS) {
      g_abFlightBonusPaid[w * 5 + i] = 1;
    }
  }
  if (total >= FLIGHT_CLASSES * FLIGHT_CLASS_TARGETS) {
    g_abFlightBonusPaid[w * 5 + 4] = 1;
  }
  if (choice == MENU_FLIGHT_RETRY) {
    g_pfnLevelHandleFlightResults(1);
    LoadAndStartLevelFromCd();
  } else {
    g_pfnLevelHandleFlightResults(0);
    BeginPauseToMenuTransition();
  }
}

/* Called from MpBeginFrame (scenes.c) each frame with the gamestate the last
   frame ended in, and another player's menu value (or -1). Returns 1 when the
   value was a flight choice (taken here). */
int MpSyncFlightResults(int prev_gs, int menu_value) {
  int gs = g_nGamestate;

  /* Transitions this game made itself (one made below for another player is
     never seen: the caller takes the gamestate after it as the last one). */
  if ((prev_gs == GS_GAMEPLAY || prev_gs == GS_PAUSE_MENU) &&
      gs == GS_FLIGHT_RESULTS) {
    if (!s_remote_end) {
      host_mp_scene_out(5 /* SC_FLIGHT_END */, 0);
    }
    s_remote_end = 0;
  } else if (prev_gs == GS_FLIGHT_RESULTS && gs != GS_FLIGHT_RESULTS) {
    host_mp_menu_out(gs == GS_MENU_TRANSITION ? MENU_FLIGHT_LEAVE
                                              : MENU_FLIGHT_RETRY);
  }

  if (menu_value == MENU_FLIGHT_RETRY || menu_value == MENU_FLIGHT_LEAVE) {
    s_choice_wanted = menu_value;
    s_choice_frames = 0;
  }
  if (s_choice_wanted != 0) {
    if (gs == GS_FLIGHT_RESULTS) {
      int c = s_choice_wanted;

      s_choice_wanted = 0;
      ApplyFlightChoice(c);
    } else if (gs == GS_PAUSE_MENU || gs == GS_INVENTORY) {
      /* paused: once back in play */
    } else if (++s_choice_frames > 20 * 60 || !g_nFlightLevelActive) {
      s_choice_wanted = 0; /* this game never got to the results */
    }
  }
  return menu_value == MENU_FLIGHT_RETRY || menu_value == MENU_FLIGHT_LEAVE;
}

/* Test hook (SPYROMP_TEST_SCENE=frame:kind:0): 6 takes the level's first
   flight target still there, as flying through it does; 7 ends the run;
   8 chooses "try again" on the results. 1 when done. */
__attribute__((export_name("native_mp_test_flight"))) int
native_mp_test_flight(int kind) {
  int i;

  if (!g_nFlightLevelActive) {
    return 0;
  }
  if (kind == 6 && g_nGamestate == GS_GAMEPLAY) {
    for (i = 0; &g_pActorListBase[i] < g_pActorPoolDynBase; i++) {
      Actor *a = &g_pActorListBase[i];

      if (a->type == ACTOR_TYPE_FLIGHT_TARGET && a->mode < ACTOR_MODE_DORMANT &&
          !Taken(i)) {
        Actor *bonus = *(Actor **)((char *)a->state + 0x10);

        MpTallyFlightTarget(a, *(int *)((char *)a->state + 0x18));
        if (bonus != 0) {
          bonus->mode = TIMEBONUS_COLLECT;
        }
        DespawnActorRecord(a);
        return 1;
      }
    }
    return 0;
  }
  if (kind == 7 && g_nGamestate == GS_GAMEPLAY) {
    g_pfnLevelEndFlightRun();
    return 1;
  }
  if (kind == 8 && g_nGamestate == GS_FLIGHT_RESULTS) {
    g_pfnLevelHandleFlightResults(1);
    LoadAndStartLevelFromCd();
    return 1;
  }
  return 0;
}
