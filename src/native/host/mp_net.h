/* src/native/host/mp_net.h — online co-op (not in the original game).
 *
 * One player hosts (multiplayer.mode = "host"), the others join it over UDP
 * (multiplayer.mode = "join", multiplayer.address). Every player sends its
 * dragon's state block (0x2A4 bytes at 0x80078a58) plus a few counters about
 * 30 times a second; the host relays each one to everybody else. The game
 * side draws the dragons that are in the same level
 * (src/native/game/mp/remote.c), and the overlay lists every player
 * (diag.cpp). */

#ifndef SPYROMP_MP_NET_H
#define SPYROMP_MP_NET_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  MP_MAX_PLAYERS = 16,
  MP_NAME_LEN = 24, /* bytes, NUL included */
  MP_SPYRO_BLOCK = 0x2A4,
  MP_FLAME_BYTES = 0x138, /* the flame breath, after the block in packets */
};

typedef struct MpPlayerInfo {
  int slot;      /* its player id */
  char name[MP_NAME_LEN];
  int local;     /* this computer's player */
  int host;      /* the player hosting the game */
  int level;     /* level id (world * 10 + n) */
  int gamestate; /* g_nGamestate */
  int health;    /* Sparx: 0 none .. 3 gold */
  int lives;     /* extra lives */
  int ping_ms;   /* round trip to the host; 0 for the host, -1 not known */
  int age_ms;    /* since its last state arrived (0 for the local player) */
} MpPlayerInfo;

/* Starts hosting or joining as cfg says; no-op when multiplayer is off.
   MODE: 1 host, 2 join. */
void mp_init(int mode, const char *address, int port, const char *name);
/* Before mp_init: this game is played by a bot (src/native/game/mp/bot.c). */
void mp_set_bot(void);
int mp_is_bot(void);
/* The pad the bot holds: the buttons (pad_buttons.h), then the left stick's
   x and y, 0..255, in the two high bytes. */
uint32_t mp_bot_pad(void);
/* Once per VSync: reads the local state, sends and receives. */
void mp_frame(void);
void mp_shutdown(void);
int mp_active(void);

/* For the game's draw (imports.c): copies remote slot SLOT's dragon block
   and then its flame state (MP_SPYRO_BLOCK + MP_FLAME_BYTES bytes) into DST and returns 1 when it should be drawn this frame (fresh, in
   gameplay, in the local player's level), 2 when it stands still there (that
   player paused, is saving or is freeing a dragon); else 0. */
int mp_remote_block(int slot, void *dst);

/* A client that is connected and has heard from the host in play: the
   group's level, which a client waiting at boot starts in; else 0. */
int mp_join_level(void);

/* A player waiting for the group after dying (src/native/game/mp/life.c),
   reported in place of its gamestate. */
#define MP_GS_DEAD 0x40

/* Players other than this one in its level and alive, bots not counted: -1 when not in a
   multiplayer game. */
int mp_living_others(void);
/* ... and in play right now: not paused, nor in a scene or a menu. */
int mp_playing_others(void);

/* The choice on a flight level's results, everyone's (flight.c): mp_menu_out
   tells the others this player's; mp_menu_next gives what another player last
   chose, or -1. */
void mp_menu_out(int choice);
int mp_menu_next(void);

/* Scenes (dialogues, a freed dragon, the endings; src/native/game/mp/scenes.c):
   mp_scene_out tells the others this game started one; mp_scene_next hands
   over, oldest first, one another player started in this level (1), or 0.
   TYPE and BITS are scenes.c's. */
/* Bosses (src/native/game/mp/boss.c): mp_claim makes this game the one that
   runs actor IDX for a while (its dragon hit it); mp_boss_out sends its inner
   state when this game runs it; mp_boss_in hands over, once each, the latest
   one another player sent (its length, 0 for none). */
void mp_claim(int idx);
/* The union of the live kill bitmaps (8 words) of the other players in this
   level and in play; how many there are. */
int mp_kills_union(uint32_t *out);
void mp_boss_out(int idx, const void *data, int len);
int mp_boss_in(int *idx, void *dst, int max);
/* The dragon the boss in actor IDX goes after when another game runs it:
   that player's position and facing (16 bytes of its Spyro block), 1; 0
   when this game runs it or that player is not in play here. */
int mp_boss_target(int idx, int *out);

/* Enemies (src/native/game/mp/mobs.c): the inner state of actor IDX, which
   this game runs (0: not taken, try again); and the latest one of each actor
   another game runs, once (its length, 0 when there are no more). */
int mp_mob_out(int idx, const void *data, int len);
int mp_mob_in(int *idx, void *dst, int max);

void mp_scene_out(int type, uint32_t bits);
int mp_scene_next(int *type, uint32_t *bits);

/* Sound events (src/native/game/mp/sound.c packs them: kind << 16 | sample).
   mp_sound_out queues one the local dragon made for the next STATEs;
   mp_sound_in hands over (up to MAX) the ones remote slot SLOT made since the
   last call, oldest first, and returns how many. */
void mp_sound_out(uint32_t ev);
int mp_sound_in(int slot, uint32_t *out, int max);

/* From the game's draw: remote slot SLOT's name tag goes at framebuffer pixel
   (X, Y), DEPTH in front of the camera (<= 0: behind it). */
void mp_set_tag(int slot, int x, int y, int depth);

typedef struct MpTag {
  int slot; /* the player's id */
  char name[MP_NAME_LEN];
  int x, y; /* framebuffer pixels */
} MpTag;
/* The name tags of the dragons drawn in the latest frame. */
int mp_tags(MpTag *out, int max);

/* Actors (src/native/game/mp/actors.c): records of the actors other players
   run (56 bytes each) into DST, up to MAX; the game calls until it gets
   fewer. Hits this player's dragon landed, and the other players' hits as
   (index, bits) pairs. Gems an enemy dropped, by its pool index. */
int mp_actor_in(void *dst, int max);
void mp_hit_out(int idx, int bits);
int mp_hits_in(int *dst, int max);
void mp_pickup_out(int pool_index);
int mp_pickups_in(int *dst, int max);

/* For the player list: one line of status, and the players in id order. */
/* Level changes (src/native/game/mp/level_state.c): this game's, sent to
   the others; and player SLOT's latest, when fresh and in this level (its
   length, else 0). */
void mp_level_out(const void *data, int len);
int mp_level_in(int slot, void *out, int max);
/* Dropped gems (src/native/game/mp/gems.c): this game's blob out, and player
   SLOT's latest, once. */
void mp_gems_out(const void *data, int len);
int mp_gems_in(int slot, void *out, int max);
/* Spawned actors (src/native/game/mp/spawned.c): this game's blob out, and
   player SLOT's latest while fresh; who runs loaded actor IDX (-1 none) and
   this game's player id; hits on spawned actors (sender, root, seq<<8|bits). */
void mp_spawned_out(const void *data, int len);
int mp_spawned_in(int slot, void *out, int max);
int mp_owner(int idx);
int mp_my_id(void);
void mp_spawn_hit_out(int root, int seq, int bits);
int mp_spawn_hits_in(int *dst, int max);

/* Voice chat (voice.c): sends a packet of this player's voice to the players
   near it. mp_voice_gains: how loud player SLOT is heard in each ear (0..1),
   by how far its dragon is from this one and its bearing from the camera;
   0 (and silence) when it is out of earshot. */
void mp_voice_out(const void *data, int len);
int mp_voice_gains(int slot, float *left, float *right);

const char *mp_status(void);
/* 1 when the status line is a problem: a different game version, a full
   game, no answer from the host (or, hosting, a player just refused). */
int mp_status_error(void);
/* Whether there is anybody else in the game (none before this game joins). */
int mp_others(void);
/* Hosting with nobody else in the game: there is no list to show. */
int mp_alone(void);
int mp_players(MpPlayerInfo *out, int max);

#ifdef __cplusplus
}
#endif

#endif
