/* src/native/game/autosave.c — saves the game by itself when the player is
 * back in a home world (level 10, 20, .. 60) from one of its levels.
 *
 * It writes what the save menu would, to the slot this game was started or
 * loaded from. Without one (a new game with no memory card, or a level started
 * straight from the settings) nothing is saved, as in the save menu. Online,
 * each player's game saves on that player's own card. */

#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"
#include "main_shared.h"
#include "memcard.h"

int printf(const char *fmt, ...);

/* Frames in play after the arrival: online, what the others collected on the
   way out has come in by then. */
#define AUTOSAVE_DELAY 60

static int Save(void) {
  static MemCardSaveFile file;
  int cmd, res = McErrNone;

  /* Only to the save file the slot is from, as the save menu checks. */
  MemCardRead(g_nSaveSlotSelected, g_szMemCardSaveName, &file.header, 0,
              sizeof(file.header));
  MemCardSync(1, &cmd, &res);
  if (res != McErrNone || file.header.clut[15] != g_nSaveFileTag) {
    return 0;
  }
  BuildSaveGameBuffer((unsigned char *)&file.saves[0]);
  MemCardWrite(g_nSaveSlotSelected, g_szMemCardSaveName, &file.saves[0],
               MEMCARD_SAVE_OFFSET(g_nSaveSlotIndex), SAVE_IMAGE_BYTES);
  MemCardSync(1, &cmd, &res);
  return res == McErrNone;
}

/* Called at the top of every frame (GamestateUpdate). The save waits for play:
   the save menu may be using the card. */
void AutosaveFrame(void) {
  static int level; /* the last one played, 0 none since the title screen */
  static int wait;

  if (g_nGamestate == GS_TITLE) {
    level = wait = 0;
    return;
  }
  if (g_nGamestate != GS_GAMEPLAY) {
    return;
  }
  if (g_nActiveLevelId != level) {
    wait = level != 0 && LEVEL_IN_WORLD(level) != LEVEL_HOME_SLOT &&
                   LEVEL_IN_WORLD(g_nActiveLevelId) == LEVEL_HOME_SLOT
               ? AUTOSAVE_DELAY
               : 0;
    level = g_nActiveLevelId;
  }
  if (wait == 0 || --wait > 0 || g_nSaveSlotLoaded == 0) {
    return;
  }
  if (Save()) {
    printf("native: autosaved in slot %d, back in level %d\n",
           g_nSaveSlotIndex + 1, level);
  } else {
    printf("native: could not autosave in slot %d\n", g_nSaveSlotIndex + 1);
  }
}
