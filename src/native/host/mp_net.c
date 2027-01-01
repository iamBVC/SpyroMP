/* src/native/host/mp_net.c — online co-op transport (mp_net.h).
 *
 * UDP, star-shaped: clients talk only to the host, which relays. Packets
 * (little-endian):
 *
 *   header   "SPMP", version u8, type u8
 *   HELLO    c->h  name[24], build[16]            until WELCOME arrives
 *   WELCOME  h->c  id u8                          answer to every HELLO
 *   FULL     h->c  -                              no free slot
 *   REFUSED  h->c  build[16]                      a different version: the
 *                  host's build id (type 0xFE, read whatever the version)
 *   LEVEL    both  id u8, level i16, the level's changes since it loaded
 *                  (src/native/game/mp/level_state.c builds and reads them)
 *   SPAWNED  both  id u8, level i16, the loaded actors this player runs
 *                  and the spawned actors it runs for them
 *                  (src/native/game/mp/spawned.c), every game frame
 *   GEMS     both  id u8, level i16, the dropped gems this player has and
 *                  where they lie (src/native/game/mp/gems.c)
 *   PING     c->h  stamp u32                      every MP_PING_MS
 *   PONG     h->c  stamp u32                      the PING's, at once
 *   STATE    both  id u8, seq u32, level i16, gamestate u8, health u8,
 *                  lives u8, ping u16, name[24], len u16, block (zero-run
 *                  coded)
 *   BYE      both  id u8                          leaving
 *   PROGRESS c->h  counters u16[90] (0 for a level not loaded here), len u16,
 *                  flags (coded)
 *   AUTH     h->c  group level i16, counters u16[90], len u16, flags (coded)
 *   TRAVEL   c->h  level i16                      this player left for it
 *   ACTORS   both  id u8, level i16, n u8, n x 56-byte actor records
 *   EVENTS   both  id u8, level i16, n u8, n x (eid u16, kind u8, idx u8,
 *                  bits u32): hits (on loaded or spawned actors) and
 *                  dropped-gem pickups, each sent for
 *                  MP_EVENT_RESEND_MS in every packet, applied once
 *
 * Player 0 is the host. A peer silent for MP_TIMEOUT_MS is dropped. This
 * file keeps winsock away from PsyZ's headers, whose u_long it redefines.
 *
 * Shared progress: what counts is what was taken, not how often. The per-level
 * kill bitmaps (one bit per gem, dragon and egg) and the flight levels'
 * bonuses are ORed together by the host and sent back to everyone, and each
 * game works out its counters from them (src/native/game/mp/progress.c knows
 * what each bit of a level is worth once it has loaded it). So a gem two
 * players pick up at once, or a packet that comes twice, counts once. For a
 * level a game has not loaded, a client takes the host's counters, and the
 * host the ones of a client that has been there.
 *
 * Levels: the host keeps the group's level. A player that leaves for another
 * level (a portal, a balloonist, going home) tells it, and every player in
 * gameplay somewhere else is sent there. */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET mp_socket;
#define MP_BAD_SOCKET INVALID_SOCKET
#define mp_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int mp_socket;
#define MP_BAD_SOCKET (-1)
#define mp_close close
#endif

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL3/SDL.h>

#include "mp_net.h"
#include "native_host.h"
#include "voice.h"

#define MP_VERSION 16
#define MP_TIMEOUT_MS 5000
#define MP_STALE_MS 1000 /* a remote dragon older than this is not drawn */
/* Sound events: each STATE carries the sender's last few (MP_SND_RING), as
   long as they are MP_SND_SEND_FRAMES old at most, so a lost packet loses
   none; a received one older than MP_SND_MAX_AGE_MS is not played. */
#define MP_SND_RING 8
#define MP_SND_SEND_FRAMES 20
#define MP_SND_QUEUE 32
#define MP_SND_MAX_AGE_MS 300
#define MP_HELLO_MS 500
#define MP_PING_MS 1000
#define MP_NO_ANSWER_MS 10000 /* joining: no answer this long, say so */
#define MP_BUILD_LEN 16       /* the build id's bytes in HELLO and REFUSED */
#define PK_REFUSED 0xFE       /* the same in every protocol version */
#define MP_PING_NONE 0xFFFF
#define MP_SEND_EVERY 2 /* VSyncs between state packets: ~30 a second */
#define MP_PACKET_MAX 2048
#define MP_PROGRESS_EVERY 15 /* VSyncs between progress packets */
#define MP_TRAVEL_RETRY_MS 200
#define MP_TRAVEL_GIVE_UP_MS 3000
#define MP_EVENT_RESEND_MS 300
#define MP_ACTOR_FRESH 15   /* VSyncs a remote actor record is applied for */
#define MP_ACTOR_REFRESH 30 /* VSyncs before an unchanged owned actor is resent */

/* The game's globals (include/globals.h, config/symbol_addrs.txt). */
#define ADDR_SPYRO_BLOCK 0x80078a58u
/* The flame breath's state, g_anSpyroFlameAnchorPos .. g_anSpyroFlameSlotPrevPos
   (g_bSpyroFlameActive at +0x98): what DrawSpyroFlameTrails reads. */
#define ADDR_FLAME 0x800786c8u
#define ADDR_GAMESTATE 0x800757d8u
#define ADDR_LEVEL 0x8007596cu
#define ADDR_SPARX_HEALTH 0x80078bbcu
#define ADDR_EXTRA_LIVES 0x8007582cu
#define ADDR_LEVEL_INDEX 0x80075964u   /* 0..35, every per-level table's */
#define ADDR_NEXT_LEVEL 0x800758b4u    /* g_nNextLevelId */
#define ADDR_KILL_TABLE 0x80077908u    /* g_anLevelKillBitmapTable[36 * 8] */
#define ADDR_GEMS 0x80077420u          /* g_anLevelGemsCollected[36] */
#define ADDR_DRAGONS 0x800772d8u       /* g_anLevelDragonsRescued[36] */
#define ADDR_EGGS 0x80076fe8u          /* g_anLevelEggsRecovered[18] */
#define ADDR_VISITED 0x80078e78u       /* g_abLevelVisitedFlag[36] */
#define ADDR_EXITED 0x8007a6a8u        /* g_abLevelExited[36] */
#define ADDR_BONUS 0x80078680u         /* g_abFlightBonusPaid[5 * 5] */
#define ADDR_TOTAL_GEMS 0x80075860u    /* g_nTotalTreasureCollected */
#define ADDR_TOTAL_DRAGONS 0x80075750u /* g_nTotalDragonsRescued */
#define ADDR_TOTAL_EGGS 0x80075810u    /* g_nTotalEggsRecovered */
#define ADDR_ACTOR_LIST 0x80075828u    /* g_pActorListBase */
#define ADDR_ACTOR_DYN 0x80075890u     /* g_pActorPoolDynBase */

/* Actor records (include/actor_type.h). */
#define ACTOR_SIZE 0x58
#define ACTOR_TYPE_GEM_1 0x53
#define ACTOR_TYPE_GEM_25 0x57
#define ACTOR_MODE_DORMANT 0x80
#define ACTOR_MODE_END 0xFF
#define MP_MAX_ACTORS 256
#define MP_ACTOR_REC 56 /* src/native/game/mp/actors.c MpActorRec */

#define GS_GAMEPLAY 0
#define GS_LEVEL_LOAD 1
#define GS_PAUSE_MENU 2
#define GS_INVENTORY 3
#define GS_RESPAWN 4
#define GS_GAME_OVER 5
#define GS_DRAGON_RESCUE 8
#define GS_SAVE_MENU 11
#define GS_ACTOR_CUTSCENE 12
#define GS_TITLE 13

/* The progress counters, one array: gems [0, 36), dragons [36, 72), eggs
   [72, 90); and the bytes merged by OR: kill bitmaps, then the visited and
   exited flags. */
enum {
  N_LEVELS = 36,
  C_GEMS = 0,
  C_DRAGONS = 36,
  C_EGGS = 72,
  N_COUNTERS = 90,
  N_KILL_BYTES = 36 * 8 * 4,
  F_VISITED = N_KILL_BYTES,
  F_EXITED = F_VISITED + 36,
  F_BONUS = F_EXITED + 36,
  N_BONUS = 25, /* flight levels' bonuses paid: 5 levels, 5 each */
  N_FLAG_BYTES = F_BONUS + N_BONUS,
};

enum {
  PK_HELLO = 1,
  PK_WELCOME,
  PK_FULL,
  PK_STATE,
  PK_BYE,
  PK_PROGRESS,
  PK_AUTH,
  PK_TRAVEL,
  PK_ACTORS,
  PK_EVENTS,
  PK_FLIGHT,
  PK_BOSS,
  PK_KILLS,
  PK_PING,
  PK_PONG,
  PK_LEVEL,
  PK_SPAWNED,
  PK_VOICE,
  PK_GEMS,
  PK_MOBS
};
enum { MODE_OFF, MODE_HOST, MODE_JOIN };

/* In a STATE's gamestate byte: a bot's. */
#define MP_BOT_BIT 0x80

static int bot_on;
static uint32_t bot_pad = 0x80800000u;

typedef struct Player {
  int used;
  struct sockaddr_in addr; /* host only: where the client is */
  uint64_t last_ms;        /* last packet from it */
  uint32_t seq;            /* last state's sequence number */
  int have_state;
  char name[MP_NAME_LEN];
  int level, gamestate, health, lives;
  int bot;  /* plays by itself (bot.c) */
  int ping; /* ms to the host, MP_PING_NONE not known yet */
  unsigned char block[MP_SPYRO_BLOCK];
  unsigned char flame[MP_FLAME_BYTES];
  /* Its sound events: the local player's last MP_SND_RING (seq, packed sound,
     frame made); on a received one, the ones parsed from its last STATE. */
  uint16_t snd_head; /* the seq of the newest; 0 = none yet */
  uint16_t snd_seq[MP_SND_RING];
  uint32_t snd_ev[MP_SND_RING];
  uint32_t snd_frame[MP_SND_RING];
  int snd_n;
  /* Receiving: the newest seq queued, and the queue for the game to play. */
  int snd_started;
  uint16_t snd_seen;
  uint32_t snd_q[MP_SND_QUEUE];
  uint64_t snd_q_ms[MP_SND_QUEUE];
  int snd_q_n;
} Player;

static int mode;
static mp_socket sock = MP_BAD_SOCKET;
static int my_id = -1; /* host: 0; client: from WELCOME */
static char my_name[MP_NAME_LEN];
static struct sockaddr_in host_addr; /* client: the host */
static uint64_t last_hello_ms, host_last_ms;
static uint32_t my_seq;
static int frame_count;
static int full_refused;
/* Versions: this build's id (build_id.c, from tools/build_id.py), and the
   host's when it refused this one. */
extern const char mp_build_id[];
static char my_build[MP_BUILD_LEN];
static int version_refused;
static char host_build[MP_BUILD_LEN + 1];
static uint64_t join_since_ms; /* joining: when the first HELLO went */
static char refused_note[64];  /* hosting: the last player refused */
static uint64_t refused_note_ms;
/* Ping (joining): the round trip to the host, smoothed; MP_PING_NONE until
   the first PONG. */
static int my_ping = MP_PING_NONE;
static uint64_t last_ping_ms;
static Player players[MP_MAX_PLAYERS];
static char status[128];

/* Shared progress and levels (see the top of the file). */
static int adopted;               /* progress is being shared */
static int prev_gamestate = -1;
static int prev_level;            /* travel(): the level a frame ago */
static int group_level;           /* 0 until known */
static int travel_target;         /* a level this player left for, unconfirmed */
static uint64_t travel_since_ms, travel_sent_ms;
/* Host only. */
static uint16_t client_counters[N_COUNTERS]; /* the largest its clients had */
static unsigned char merged_flags[N_FLAG_BYTES];
static int auth_now;              /* send AUTH this frame */
/* Actors (see src/native/game/mp/actors.c). */
static int actor_level = -1;                /* the level these are for */
static signed char owner[MP_MAX_ACTORS];    /* player id, -1 none */
static unsigned char sent[MP_MAX_ACTORS][MP_ACTOR_REC];
static int sent_frame[MP_MAX_ACTORS];
static unsigned char remote[MP_MAX_ACTORS][MP_ACTOR_REC];
static int remote_frame[MP_MAX_ACTORS];     /* frame_count when it came, 0 none */
static int actor_cursor;                    /* mp_actor_in's position */
enum { EV_HIT = 1, EV_PICKUP = 2, EV_SCENE = 3, EV_MENU = 4, EV_CLAIM = 5,
       EV_OWNER = 6, EV_SPAWN_HIT = 7 };

/* A boss's inner state (src/native/game/mp/boss.c builds and reads the
   bytes), from the game that runs it: the latest one per actor, handed to
   the game once. */
#define MP_BOSS_MAX 512
#define MP_BOSS_SLOTS 4
#define MP_CLAIM_MS 3000 /* a player who hits a boss runs it at least this long */
static struct {
  int idx; /* -1 free */
  int len;
  int fresh;
  unsigned char data[MP_BOSS_MAX];
  uint64_t ms; /* when it came */
} boss_in[MP_BOSS_SLOTS];
/* One not read in time (this game took the boss over just then) is no news
   any more once another player runs the boss again. */
#define MP_BOSS_FRESH_MS 300
/* The inner state of the enemies (src/native/game/mp/mobs.c), from the games
   that run them: several to a packet, the latest per actor kept. */
#define MP_MOB_MAX 255
#define MP_MOB_FRESH_MS 300
#define MP_MOB_PACKET 1300
static struct {
  int len; /* 0: none, or taken */
  uint64_t ms;
  unsigned char data[MP_MOB_MAX];
} mob_in[256];
static int mob_cursor;
static unsigned char mob_out[MP_MOB_PACKET + 16];
static int mob_out_len; /* 0: nothing waiting */
static uint16_t mob_seq;
static uint16_t mob_seq_in[MP_MAX_PLAYERS];
static uint64_t mob_ms_in[MP_MAX_PLAYERS];
static uint64_t claim_until[256];
static unsigned char is_boss[256]; /* boss.c sends its state each frame */
/* When each player's level was last loaded, as this game sees it: at once
   after a respawn a game has the boss as the level starts, and would undo the
   fight if it ran it. It first takes the state the others kept. */
#define MP_BOSS_SETTLE_MS 1500
#define MP_BACK_SETTLE_MS 500 /* back from a pause: the same, sooner */
static unsigned char away[MP_MAX_PLAYERS]; /* it was last (is_away) */
static uint64_t loaded_ms[MP_MAX_PLAYERS]; /* 0: not in play here yet */

/* The level's live kill bitmap (g_anLiveKillBitmap: the loaded actors
   defeated in this visit) of each player, sent every MP_KILLS_EVERY VSyncs
   while in play; src/native/game/mp/kills.c takes the union of the others'. */
#define ADDR_LIVE_KILLS 0x800778b8u
#define MP_KILLS_EVERY 30
#define MP_KILLS_FRESH_MS 2000
static struct {
  int level;
  uint64_t ms;
  uint32_t bits[8];
} kills_in[MP_MAX_PLAYERS];

/* Each player's latest level changes (level_state.c), from PK_LEVEL. */
#define MP_LEVEL_MAX 1400
static struct {
  int level;
  int len;
  uint64_t ms;
  unsigned char data[MP_LEVEL_MAX];
} level_in[MP_MAX_PLAYERS];

/* Each player's spawned actors it runs (spawned.c), from PK_SPAWNED: sent
   every game frame, so taken while younger than MP_SPAWNED_FRESH_MS. */
#define MP_SPAWNED_MAX 1400
#define MP_SPAWNED_FRESH_MS 300
static struct {
  int level;
  int len;
  uint64_t ms;
  unsigned char data[MP_SPAWNED_MAX];
} spawned_in[MP_MAX_PLAYERS];
/* Each player's dropped gems (gems.c), from PK_GEMS: read once. */
#define MP_GEMS_MAX 1400
static struct {
  int level;
  int len; /* 0 read already */
  uint64_t ms;
  unsigned char data[MP_GEMS_MAX];
} gems_in[MP_MAX_PLAYERS];
/* The flight results choice another player last made, -1 when none came; older than MP_MENU_MAX_AGE_MS, dropped. */
#define MP_MENU_MAX_AGE_MS 3000
static int menu_in = -1;
static uint64_t menu_in_ms;
/* Scenes other players started (src/native/game/mp/scenes.c plays them when
   this game is next in play); a dialogue older than MP_SCENE_MAX_AGE_MS is
   dropped. */
#define MP_SCENE_QUEUE 64
#define MP_SCENE_MAX_AGE_MS 20000
static struct {
  int type;
  uint32_t bits;
  uint64_t ms;
} scenes_in[MP_SCENE_QUEUE];
static int n_scenes_in;
typedef struct MpEvent {
  uint16_t eid;
  unsigned char kind, idx;
  uint32_t bits;
  uint64_t ms; /* when it was made */
} MpEvent;
static MpEvent out_events[32];
static int n_out_events;
static uint16_t next_eid = 1;
static uint16_t last_eid[MP_MAX_PLAYERS]; /* the newest applied, per sender */
static int hits_in[64][2], n_hits_in;
static int pickups_in[64], n_pickups_in;
static int spawn_hits_in[64][3], n_spawn_hits_in; /* sender, root, bits */

/* Name tags: where each remote dragon was last drawn. */
static struct {
  int frame; /* native_frames_run() then; 0 = never */
  int x, y;
} tags[MP_MAX_PLAYERS];
/* Client only: the latest AUTH. */
static int have_auth;
static uint16_t auth_counters[N_COUNTERS];
static unsigned char auth_flags[N_FLAG_BYTES];

/* --- little helpers ------------------------------------------------------ */

static uint64_t now_ms(void) { return SDL_GetTicks(); }

static unsigned char *psx(uint32_t addr) {
  return (unsigned char *)psx_ptr(native_memory(), addr);
}

static int read_int(uint32_t addr) {
  int v;

  memcpy(&v, psx(addr), sizeof(v));
  return v;
}

static void set_name(char *dst, const char *src) {
  size_t n = 0;

  /* Printable ASCII only: it is drawn by the overlay and sent to others. */
  for (; src != NULL && *src != '\0' && n < MP_NAME_LEN - 1; src++) {
    if ((unsigned char)*src >= 0x20 && (unsigned char)*src < 0x7f) {
      dst[n++] = *src;
    }
  }
  if (n == 0) {
    memcpy(dst, "Player", 7);
    n = 6;
  }
  dst[n] = '\0';
}

static int same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b) {
  return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static void send_now(const struct sockaddr_in *to, const unsigned char *buf,
                     int len) {
  sendto(sock, (const char *)buf, len, 0, (const struct sockaddr *)to,
         (int)sizeof(*to));
}

/* Network simulation for tests (SPYROMP_NET_SIM=delay:jitter:loss): every
   packet this game sends leaves DELAY ms later, give or take up to JITTER ms
   (so some arrive out of order), and LOSS percent of them never leave. */
#define MP_SIM_QUEUE 1024
static struct {
  int on, delay, jitter, loss;
  uint32_t rng;
  int n;
  struct {
    uint64_t at;
    struct sockaddr_in to;
    int len;
    unsigned char data[MP_PACKET_MAX];
  } q[MP_SIM_QUEUE];
} sim;

static uint32_t sim_rand(void) {
  sim.rng = sim.rng * 1664525u + 1013904223u;
  return sim.rng >> 8;
}

static void sim_init(void) {
  const char *v = getenv("SPYROMP_NET_SIM");

  if (v != NULL &&
      sscanf(v, "%d:%d:%d", &sim.delay, &sim.jitter, &sim.loss) == 3) {
    sim.on = 1;
    sim.rng = 12345u;
    printf("mp: simulating the network: %d ms (+/- %d), %d%% lost\n",
           sim.delay, sim.jitter, sim.loss);
  }
}

/* The simulated packets whose time has come (all of them when ALL). */
static void sim_flush(int all) {
  uint64_t now = now_ms();
  int k = 0;

  for (int i = 0; i < sim.n; i++) {
    if (all || sim.q[i].at <= now) {
      send_now(&sim.q[i].to, sim.q[i].data, sim.q[i].len);
    } else {
      if (k != i) {
        sim.q[k] = sim.q[i];
      }
      k++;
    }
  }
  sim.n = k;
}

static void send_to(const struct sockaddr_in *to, const unsigned char *buf,
                    int len) {
  int j;

  if (!sim.on) {
    send_now(to, buf, len);
    return;
  }
  if ((int)(sim_rand() % 100) < sim.loss) {
    return;
  }
  if (sim.n == MP_SIM_QUEUE || len > MP_PACKET_MAX) {
    send_now(to, buf, len);
    return;
  }
  j = sim.jitter > 0 ? (int)(sim_rand() % (unsigned)(2 * sim.jitter + 1)) -
                           sim.jitter
                     : 0;
  sim.q[sim.n].at = now_ms() + (uint64_t)(sim.delay + j > 0 ? sim.delay + j : 0);
  sim.q[sim.n].to = *to;
  sim.q[sim.n].len = len;
  memcpy(sim.q[sim.n].data, buf, (size_t)len);
  sim.n++;
}

static int put_header(unsigned char *buf, int type) {
  memcpy(buf, "SPMP", 4);
  buf[4] = MP_VERSION;
  buf[5] = (unsigned char)type;
  return 6;
}

/* Zero runs coded as (zeros u8, literals u8, literal bytes...): most of the
   block is zero or unchanged padding. Returns the coded length. */
static int rle_encode(const unsigned char *src, int n, unsigned char *dst,
                      int cap) {
  int i = 0, o = 0;

  while (i < n) {
    int z = 0, l = 0;

    while (i + z < n && src[i + z] == 0 && z < 255) {
      z++;
    }
    while (i + z + l < n && l < 255 &&
           !(src[i + z + l] == 0 && i + z + l + 1 < n &&
             src[i + z + l + 1] == 0)) {
      l++;
    }
    if (o + 2 + l > cap) {
      return -1;
    }
    dst[o++] = (unsigned char)z;
    dst[o++] = (unsigned char)l;
    memcpy(dst + o, src + i + z, (size_t)l);
    o += l;
    i += z + l;
  }
  return o;
}

/* 0 unless SRC (LEN bytes) decodes to exactly N bytes. */
static int rle_decode(const unsigned char *src, int len, unsigned char *dst,
                      int n) {
  int i = 0, o = 0;

  while (i + 2 <= len) {
    int z = src[i], l = src[i + 1];

    i += 2;
    if (o + z + l > n || i + l > len) {
      return 0;
    }
    memset(dst + o, 0, (size_t)z);
    o += z;
    memcpy(dst + o, src + i, (size_t)l);
    o += l;
    i += l;
  }
  return i == len && o == n;
}

/* --- packets ------------------------------------------------------------- */

static int build_state(unsigned char *buf, int id, uint32_t seq,
                       const Player *p) {
  int o = put_header(buf, PK_STATE), n;
  int16_t level = (int16_t)p->level;

  buf[o++] = (unsigned char)id;
  memcpy(buf + o, &seq, 4);
  o += 4;
  memcpy(buf + o, &level, 2);
  o += 2;
  buf[o++] = (unsigned char)(p->gamestate | (p->bot ? MP_BOT_BIT : 0));
  buf[o++] = (unsigned char)p->health;
  buf[o++] = (unsigned char)(p->lives < 0 ? 0 : p->lives > 255 ? 255 : p->lives);
  {
    uint16_t ping = (uint16_t)(p->ping < 0 || p->ping > MP_PING_NONE
                                   ? MP_PING_NONE
                                   : p->ping);

    memcpy(buf + o, &ping, 2);
    o += 2;
  }
  memcpy(buf + o, p->name, MP_NAME_LEN);
  o += MP_NAME_LEN;
  {
    unsigned char both[MP_SPYRO_BLOCK + MP_FLAME_BYTES];

    memcpy(both, p->block, MP_SPYRO_BLOCK);
    memcpy(both + MP_SPYRO_BLOCK, p->flame, MP_FLAME_BYTES);
    n = rle_encode(both, (int)sizeof(both), buf + o + 2, MP_PACKET_MAX - o - 2);
  }
  if (n < 0) {
    return -1;
  }
  {
    uint16_t len = (uint16_t)n;

    memcpy(buf + o, &len, 2);
  }
  o += 2 + n;
  /* The recent sound events, oldest first: u8 count, then (u16 seq, u32
     event) each. */
  {
    int at = o++, count = 0;

    for (int k = p->snd_n - 1; k >= 0; k--) {
      if ((uint32_t)frame_count - p->snd_frame[k] > MP_SND_SEND_FRAMES ||
          o + 6 > MP_PACKET_MAX) {
        continue;
      }
      memcpy(buf + o, &p->snd_seq[k], 2);
      memcpy(buf + o + 2, &p->snd_ev[k], 4);
      o += 6;
      count++;
    }
    buf[at] = (unsigned char)count;
  }
  return o;
}

/* Parses a STATE into *P; the sender's id, or -1 if malformed. */
static int parse_state(const unsigned char *buf, int len, Player *p,
                       uint32_t *seq) {
  int o = 6, id;
  int16_t level;
  uint16_t blen;

  if (len < o + 1 + 4 + 2 + 3 + 2 + MP_NAME_LEN + 2) {
    return -1;
  }
  id = buf[o++];
  memcpy(seq, buf + o, 4);
  o += 4;
  memcpy(&level, buf + o, 2);
  o += 2;
  p->level = level;
  p->bot = (buf[o] & MP_BOT_BIT) != 0;
  p->gamestate = buf[o++] & ~MP_BOT_BIT;
  p->health = buf[o++];
  p->lives = buf[o++];
  {
    uint16_t ping;

    memcpy(&ping, buf + o, 2);
    o += 2;
    p->ping = ping;
  }
  {
    char raw[MP_NAME_LEN + 1];

    memcpy(raw, buf + o, MP_NAME_LEN);
    raw[MP_NAME_LEN] = '\0';
    set_name(p->name, raw);
  }
  o += MP_NAME_LEN;
  memcpy(&blen, buf + o, 2);
  o += 2;
  {
    unsigned char both[MP_SPYRO_BLOCK + MP_FLAME_BYTES];

    if (id >= MP_MAX_PLAYERS || o + blen + 1 > len ||
        !rle_decode(buf + o, blen, both, (int)sizeof(both))) {
      return -1;
    }
    memcpy(p->block, both, MP_SPYRO_BLOCK);
    memcpy(p->flame, both + MP_SPYRO_BLOCK, MP_FLAME_BYTES);
  }
  o += blen;
  p->snd_n = buf[o++];
  if (p->snd_n > MP_SND_RING || o + p->snd_n * 6 != len) {
    return -1;
  }
  for (int k = 0; k < p->snd_n; k++, o += 6) {
    memcpy(&p->snd_seq[k], buf + o, 2);
    memcpy(&p->snd_ev[k], buf + o + 2, 4);
  }
  return id;
}

/* Takes the parsed state into slot ID, unless it is older than what is
   there (UDP may reorder). */
static void store_state(int id, const Player *in, uint32_t seq) {
  Player *p = &players[id];

  /* Its sound events first, whatever order the packet came in: the ones
     newer than any seen go in the queue for the game. A slot taken by a new
     player starts its numbering afresh. */
  if (!p->have_state) {
    p->snd_started = 0;
    p->snd_q_n = 0;
  }
  for (int k = 0; k < in->snd_n; k++) {
    uint16_t sq = in->snd_seq[k];

    if (p->snd_started && (int16_t)(sq - p->snd_seen) <= 0) {
      continue;
    }
    p->snd_started = 1;
    p->snd_seen = sq;
    if (p->snd_q_n == MP_SND_QUEUE) {
      memmove(p->snd_q, p->snd_q + 1, sizeof(p->snd_q[0]) * (MP_SND_QUEUE - 1));
      memmove(p->snd_q_ms, p->snd_q_ms + 1,
              sizeof(p->snd_q_ms[0]) * (MP_SND_QUEUE - 1));
      p->snd_q_n--;
    }
    p->snd_q[p->snd_q_n] = in->snd_ev[k];
    p->snd_q_ms[p->snd_q_n] = now_ms();
    p->snd_q_n++;
  }

  if (p->have_state && (int32_t)(seq - p->seq) <= 0) {
    p->last_ms = now_ms();
    return;
  }
  p->used = 1;
  p->have_state = 1;
  p->seq = seq;
  p->last_ms = now_ms();
  memcpy(p->name, in->name, MP_NAME_LEN);
  p->level = in->level;
  p->gamestate = in->gamestate;
  p->bot = in->bot;
  p->health = in->health;
  p->lives = in->lives;
  p->ping = in->ping;
  memcpy(p->block, in->block, MP_SPYRO_BLOCK);
  memcpy(p->flame, in->flame, MP_FLAME_BYTES);
}

static void read_local(Player *p) {
  p->used = 1;
  p->have_state = 1;
  p->bot = bot_on;
  memcpy(p->name, my_name, MP_NAME_LEN);
  p->level = read_int(ADDR_LEVEL);
  p->gamestate = read_int(ADDR_GAMESTATE);
  {
    static int was_dead;
    int dead = w2c_spyro_native_mp_is_dead(native_instance()) != 0;

    if (dead != was_dead) {
      if (dead) {
        printf("mp: died: waiting for the group to leave the level\n");
      } else {
        printf("mp: back in the game with %d spare lives\n",
               read_int(ADDR_EXTRA_LIVES));
      }
      was_dead = dead;
    }
    if (dead && p->gamestate == GS_GAMEPLAY) {
      p->gamestate = MP_GS_DEAD; /* waiting for the group (life.c) */
    }
  }
  p->health = read_int(ADDR_SPARX_HEALTH);
  p->lives = read_int(ADDR_EXTRA_LIVES);
  p->ping = mode == MODE_HOST ? 0 : my_ping;
  memcpy(p->block, psx(ADDR_SPYRO_BLOCK), MP_SPYRO_BLOCK);
  memcpy(p->flame, psx(ADDR_FLAME), MP_FLAME_BYTES);
}

/* --- shared progress ----------------------------------------------------- */

static uint32_t counter_addr(int i) {
  return i < C_DRAGONS  ? ADDR_GEMS + 4u * (uint32_t)i
         : i < C_EGGS   ? ADDR_DRAGONS + 4u * (uint32_t)(i - C_DRAGONS)
                        : ADDR_EGGS + 4u * (uint32_t)(i - C_EGGS);
}

static uint32_t total_addr(int i) {
  return i < C_DRAGONS ? ADDR_TOTAL_GEMS
         : i < C_EGGS  ? ADDR_TOTAL_DRAGONS
                       : ADDR_TOTAL_EGGS;
}

static void write_int(uint32_t addr, int v) { memcpy(psx(addr), &v, sizeof(v)); }

static void read_flags(unsigned char *f) {
  memcpy(f, psx(ADDR_KILL_TABLE), N_KILL_BYTES);
  memcpy(f + F_VISITED, psx(ADDR_VISITED), 36);
  memcpy(f + F_EXITED, psx(ADDR_EXITED), 36);
  memcpy(f + F_BONUS, psx(ADDR_BONUS), N_BONUS);
}

/* Sets counter I to V, moving its game-wide total by the same amount. */
static void set_counter(int i, int v) {
  int cur = read_int(counter_addr(i));

  if (v != cur) {
    write_int(counter_addr(i), v);
    write_int(total_addr(i), read_int(total_addr(i)) + (v - cur));
  }
}

/* ORs F into the game's bitmaps and flags (EXACT: copies them, for a game
   that joins; what it had picked up here for itself is then counted, and
   there, again once it loads the level again). Another player's pickups in the level
   this one is in leave it at once. */
static void apply_flags(const unsigned char *f, int exact) {
  unsigned char *kill = psx(ADDR_KILL_TABLE);
  unsigned char *visited = psx(ADDR_VISITED), *exited = psx(ADDR_EXITED);
  int row = read_int(ADDR_LEVEL_INDEX);
  /* The level being played only takes bits while it runs, so each one's gem
     can leave at once (mid-load, its actors are not there yet). */
  int live = read_int(ADDR_GAMESTATE) == GS_GAMEPLAY;

  for (int w = 0; w < N_KILL_BYTES / 4; w++) {
    uint32_t cur, add, next;

    if (w / 8 == row && !live) {
      continue;
    }

    memcpy(&cur, kill + 4 * w, 4);
    memcpy(&add, f + 4 * w, 4);
    next = exact ? add : cur | add;
    if (next == cur) {
      continue;
    }
    memcpy(kill + 4 * w, &next, 4);
    if (w / 8 == row) {
      for (int b = 0; b < 32; b++) {
        if ((next & ~cur) >> b & 1 &&
            w2c_spyro_native_mp_despawn(native_instance(),
                                        (u32)((w % 8) * 32 + b)) != 0) {
          printf("mp: actor %d taken by another player\n", (w % 8) * 32 + b);
        }
      }
    }
  }
  for (int i = 0; i < 36; i++) {
    visited[i] = exact ? f[F_VISITED + i] : (visited[i] | f[F_VISITED + i]);
    exited[i] = exact ? f[F_EXITED + i] : (exited[i] | f[F_EXITED + i]);
  }
  for (int i = 0; i < N_BONUS; i++) {
    unsigned char *paid = psx(ADDR_BONUS + (uint32_t)i);

    *paid = exact ? f[F_BONUS + i] : (*paid | f[F_BONUS + i]);
  }
}

/* What counter I is by the bits and bonuses taken, -1 when this game has not
   loaded its level yet. */
static int count_taken(int i) {
  int what = i < C_DRAGONS ? 0 : i < C_EGGS ? 1 : 2;
  int row = i - (what == 0 ? C_GEMS : what == 1 ? C_DRAGONS : C_EGGS);

  return (int)w2c_spyro_native_mp_count(native_instance(), (u32)row, (u32)what);
}

/* Sets the counters: by what was taken where this game knows it, and by
   OTHERS (the host's word, or its clients') elsewhere. */
static void set_counters(const uint16_t *others) {
  for (int i = 0; i < N_COUNTERS; i++) {
    int v = count_taken(i), cur = read_int(counter_addr(i));

    if (v < 0) {
      v = mode == MODE_HOST && others[i] < cur ? cur : others[i];
    }
    if (v != cur) {
      int row = i < C_DRAGONS ? i : i < C_EGGS ? i - C_DRAGONS : i - C_EGGS;

      if (v < cur) {
        printf("mp: %d %s in level slot %d, not %d\n", v,
               i < C_DRAGONS ? "gems" : i < C_EGGS ? "dragons" : "eggs", row,
               cur);
      }
      set_counter(i, v);
    }
  }
}

static int valid_level(int level) {
  return level / 10 >= 1 && level / 10 <= 6 && level % 10 <= 5;
}

/* The game is in a level, or between levels: not the title screen, where a
   new game or a loaded save rewrites everything, nor the boot before it
   (gamestate 0, level 0). */
static int in_game(int gs) {
  return gs != GS_TITLE && gs >= 0 && gs <= 15 &&
         valid_level(read_int(ADDR_LEVEL));
}

/* Counters then the coded flags, after the header and FIRST bytes. */
static int put_progress(unsigned char *buf, int o, const uint16_t *counters,
                        const unsigned char *flags) {
  int n;
  uint16_t len;

  memcpy(buf + o, counters, 2 * N_COUNTERS);
  o += 2 * N_COUNTERS;
  n = rle_encode(flags, N_FLAG_BYTES, buf + o + 2, MP_PACKET_MAX - o - 2);
  if (n < 0) {
    return -1;
  }
  len = (uint16_t)n;
  memcpy(buf + o, &len, 2);
  return o + 2 + n;
}

static int get_progress(const unsigned char *buf, int len, int o,
                        uint16_t *counters, unsigned char *flags) {
  uint16_t flen;

  if (len < o + 2 * N_COUNTERS + 2) {
    return 0;
  }
  memcpy(counters, buf + o, 2 * N_COUNTERS);
  o += 2 * N_COUNTERS;
  memcpy(&flen, buf + o, 2);
  o += 2;
  return o + flen == len && rle_decode(buf + o, flen, flags, N_FLAG_BYTES);
}

static void send_auth_to(const struct sockaddr_in *to) {
  unsigned char buf[MP_PACKET_MAX];
  uint16_t t[N_COUNTERS];
  int16_t gl = (int16_t)group_level;
  int o = put_header(buf, PK_AUTH);

  memcpy(buf + o, &gl, 2);
  o += 2;
  for (int i = 0; i < N_COUNTERS; i++) {
    t[i] = (uint16_t)read_int(counter_addr(i));
  }
  o = put_progress(buf, o, t, merged_flags);
  if (o > 0) {
    send_to(to, buf, o);
  }
}

/* Host, each frame once the session's progress exists. */
static void host_progress(int gs) {
  unsigned char f[N_FLAG_BYTES];

  if (!adopted) {
    if (gs != GS_GAMEPLAY || !in_game(gs)) {
      return;
    }
    /* The session starts from the host's save as it is now. */
    memset(client_counters, 0, sizeof(client_counters));
    read_flags(merged_flags);
    group_level = read_int(ADDR_LEVEL);
    adopted = 1;
    auth_now = 1;
    printf("mp: sharing progress, group in level %d\n", group_level);
  }
  if (!in_game(gs)) {
    return;
  }
  read_flags(f);
  for (int i = 0; i < N_FLAG_BYTES; i++) {
    merged_flags[i] |= f[i];
  }
  apply_flags(merged_flags, 0);
  set_counters(client_counters);
  if (auth_now || frame_count % MP_PROGRESS_EVERY == 0) {
    for (int i = 1; i < MP_MAX_PLAYERS; i++) {
      if (players[i].used) {
        send_auth_to(&players[i].addr);
      }
    }
    auth_now = 0;
  }
}

/* Client, each frame. */
static void client_progress(int gs) {
  unsigned char buf[MP_PACKET_MAX];
  unsigned char f[N_FLAG_BYTES];
  int o;

  if (!in_game(gs) || !have_auth) {
    return;
  }
  if (!adopted) {
    if (gs != GS_GAMEPLAY) {
      return;
    }
    /* Joining takes the host's progress in place of this player's own. */
    apply_flags(auth_flags, 1);
    set_counters(auth_counters);
    adopted = 1;
    printf("mp: took the host's progress\n");
    /* ... and keeps it on this player's own (multiplayer) card. */
    if (w2c_spyro_native_mp_save_progress(native_instance()) != 0) {
      printf("mp: saved the group's progress on this player's card\n");
    } else {
      printf("mp: could not save the group's progress on the card\n");
    }
  }
  apply_flags(auth_flags, 0);
  set_counters(auth_counters);
  if (frame_count % MP_PROGRESS_EVERY == 0) {
    uint16_t c[N_COUNTERS];

    for (int i = 0; i < N_COUNTERS; i++) {
      int v = count_taken(i);

      c[i] = (uint16_t)(v < 0 ? 0 : v);
    }
    o = put_header(buf, PK_PROGRESS);
    read_flags(f);
    o = put_progress(buf, o, c, f);
    if (o > 0) {
      send_to(&host_addr, buf, o);
    }
  }
}

/* Both: notices this player leaving for another level, and sends it to the
   group's when it is somewhere else. */
static void travel(int gs) {
  uint64_t now = now_ms();
  int active = read_int(ADDR_LEVEL), next = read_int(ADDR_NEXT_LEVEL);

  if (!adopted) {
    prev_gamestate = gs;
    prev_level = active;
    return;
  }
  /* The balloon loads the next world behind its own scene, without the
     gamestate a portal goes through. */
  if (gs == GS_ACTOR_CUTSCENE && active != prev_level) {
    next = active;
  }
  if (((gs == GS_LEVEL_LOAD && prev_gamestate != GS_LEVEL_LOAD &&
        next != active) ||
       (gs == GS_ACTOR_CUTSCENE && active != prev_level)) &&
      valid_level(next) && next != group_level) {
    printf("mp: leaving for level %d\n", next);
    if (mode == MODE_HOST) {
      group_level = next;
      auth_now = 1;
    } else {
      travel_target = next;
      travel_since_ms = now;
      travel_sent_ms = 0;
    }
  }
  prev_gamestate = gs;
  prev_level = active;
  if (bot_on) {
    travel_target = 0; /* it never decides where the group goes */
  }
  if (travel_target != 0) {
    if (group_level == travel_target ||
        now - travel_since_ms > MP_TRAVEL_GIVE_UP_MS) {
      travel_target = 0;
    } else if (now - travel_sent_ms >= MP_TRAVEL_RETRY_MS) {
      unsigned char buf[16];
      int16_t lv = (int16_t)travel_target;
      int o = put_header(buf, PK_TRAVEL);

      memcpy(buf + o, &lv, 2);
      send_to(&host_addr, buf, o + 2);
      travel_sent_ms = now;
    }
    return; /* not sent back while the host hasn't heard */
  }
  if (gs == GS_GAMEPLAY && valid_level(group_level) && active != group_level &&
      w2c_spyro_native_mp_follow(native_instance(), (u32)group_level) != 0) {
    printf("mp: following the group to level %d\n", group_level);
  }
}

/* --- actors -------------------------------------------------------------- */

static uint32_t actor_addr(int i) {
  return (uint32_t)read_int(ADDR_ACTOR_LIST) + (uint32_t)(i * ACTOR_SIZE);
}

/* The loaded actors: up to the pool's end mark or its spawned part. */
static int actor_count(void) {
  uint32_t base = (uint32_t)read_int(ADDR_ACTOR_LIST);
  uint32_t dyn = (uint32_t)read_int(ADDR_ACTOR_DYN);
  int n = 0;

  if (base < 0x80000000u || base >= 0x80200000u || dyn < base ||
      dyn >= 0x80200000u) {
    return 0;
  }
  while (n < MP_MAX_ACTORS && base + (uint32_t)(n * ACTOR_SIZE) < dyn &&
         psx(base + (uint32_t)(n * ACTOR_SIZE))[0x48] != ACTOR_MODE_END) {
    n++;
  }
  return n;
}

static void build_actor_rec(int i, unsigned char *r) {
  const unsigned char *a = psx(actor_addr(i));

  memset(r, 0, MP_ACTOR_REC);
  r[0] = (unsigned char)i;
  memcpy(r + 2, a + 0x36, 2);  /* type */
  memcpy(r + 4, a + 0x0C, 12); /* pos */
  memcpy(r + 16, a + 0x20, 20); /* mtx */
  memcpy(r + 36, a + 0x1C, 4); /* groundCode */
  memcpy(r + 40, a + 0x4C, 4); /* tint */
  memcpy(r + 44, a + 0x44, 3); /* rotX..rotZ */
  r[47] = a[0x57];             /* scale */
  memcpy(r + 48, a + 0x3C, 7); /* anim .. animFlags */
}

/* Flight levels run on the host's clock: the time left (and its bonus
   counter) and the run clock, sent by the host every frame and taken by each
   client in the same flight level while in play. */
#define ADDR_FLIGHT_BONUS 0x80075908u /* g_nFlightTimeBonus: ends the run */
#define ADDR_FLIGHT_LEFT 0x80075840u  /* g_nFlightTimeRemaining: the HUD's */
#define ADDR_FLIGHT_CLOCK 0x800758f4u /* g_nFlightRunClock */
#define MP_FLIGHT_MAX_AGE_MS 500
static struct {
  int16_t level;
  int32_t v[3];
  uint64_t ms;
} flight_in;

static void send_all(const unsigned char *buf, int len);

static int is_flight_level(int level) {
  return valid_level(level) && level % 10 == 5;
}

static void flight_frame(int gs) {
  int level = read_int(ADDR_LEVEL);
  static const uint32_t addr[3] = {ADDR_FLIGHT_BONUS, ADDR_FLIGHT_LEFT,
                                   ADDR_FLIGHT_CLOCK};

  if (!is_flight_level(level) || gs != GS_GAMEPLAY) {
    return;
  }
  if (mode == MODE_HOST) {
    unsigned char buf[32];
    int o = put_header(buf, PK_FLIGHT);
    int16_t lv = (int16_t)level;

    memcpy(buf + o, &lv, 2);
    o += 2;
    for (int k = 0; k < 3; k++) {
      int32_t v = read_int(addr[k]);

      memcpy(buf + o, &v, 4);
      o += 4;
    }
    send_all(buf, o);
  } else if (flight_in.level == level &&
             now_ms() - flight_in.ms <= MP_FLIGHT_MAX_AGE_MS) {
    for (int k = 0; k < 3; k++) {
      write_int(addr[k], flight_in.v[k]);
    }
  }
}

static void take_flight(const unsigned char *buf, int len) {
  if (len < 6 + 2 + 12) {
    return;
  }
  memcpy(&flight_in.level, buf + 6, 2);
  memcpy(flight_in.v, buf + 8, 12);
  flight_in.ms = now_ms();
}

static void actor_reset(int level) {
  actor_level = level;
  memset(owner, -1, sizeof(owner));
  memset(sent_frame, 0, sizeof(sent_frame));
  memset(remote_frame, 0, sizeof(remote_frame));
  memset(claim_until, 0, sizeof(claim_until));
  memset(is_boss, 0, sizeof(is_boss));
  for (int i = 0; i < 256; i++) {
    mob_in[i].len = 0;
  }
  mob_out_len = 0;
  for (int k = 0; k < MP_BOSS_SLOTS; k++) {
    boss_in[k].idx = -1;
    boss_in[k].fresh = 0;
  }
  n_hits_in = n_pickups_in = n_spawn_hits_in = 0;
  n_scenes_in = 0; /* a scene is for the level it was started in */
}

static void add_event(int kind, int idx, uint32_t bits);

/* Who runs each actor: the player in this level nearest to it, kept while
   another is not clearly nearer, so it does not flip back and forth. */
static int is_reloading(int gs) {
  return gs == GS_RESPAWN || gs == GS_GAME_OVER || gs == GS_LEVEL_LOAD ||
         gs == GS_TITLE;
}

/* Stopped while the others play on: in the pause menu or its inventory, at a
   fairy's save menu, or watching the dragon it freed. Its level stays loaded, as it was. */
static int is_away(int gs) {
  return gs == GS_PAUSE_MENU || gs == GS_INVENTORY || gs == GS_SAVE_MENU ||
         gs == GS_DRAGON_RESCUE;
}

/* Each frame, in any gamestate. */
static void loaded_frame(void) {
  int level = read_int(ADDR_LEVEL);

  for (int p = 0; p < MP_MAX_PLAYERS; p++) {
    const Player *pl = &players[p];

    if (!pl->used || !pl->have_state || pl->level != level ||
        is_reloading(pl->gamestate)) {
      loaded_ms[p] = 0;
      away[p] = 0;
    } else if (is_away(pl->gamestate)) {
      loaded_ms[p] = 0; /* what it knows of the level gets old */
      away[p] = 1;
    } else if (loaded_ms[p] == 0 && pl->gamestate == GS_GAMEPLAY) {
      loaded_ms[p] = now_ms();
      if (away[p] && loaded_ms[p] > MP_BOSS_SETTLE_MS) {
        loaded_ms[p] -= MP_BOSS_SETTLE_MS - MP_BACK_SETTLE_MS;
      }
      away[p] = 0;
    }
  }
}

/* Whether this game may run a boss: not just after loading the level, when
   someone else there knows how far the fight is. */
static int may_run_boss(void) {
  int level = read_int(ADDR_LEVEL);

  if (loaded_ms[my_id] != 0 && now_ms() - loaded_ms[my_id] > MP_BOSS_SETTLE_MS) {
    return 1;
  }
  for (int p = 0; p < MP_MAX_PLAYERS; p++) {
    if (p != my_id && players[p].used && players[p].level == level &&
        now_ms() - players[p].last_ms <= MP_STALE_MS && loaded_ms[p] != 0 &&
        now_ms() - loaded_ms[p] > MP_BOSS_SETTLE_MS) {
      return 0;
    }
  }
  return 1;
}

static void update_owners(int n) {
  double px[MP_MAX_PLAYERS], py[MP_MAX_PLAYERS], pz[MP_MAX_PLAYERS];
  int ids[MP_MAX_PLAYERS], np = 0, level = read_int(ADDR_LEVEL);
  int settled[MP_MAX_PLAYERS], n_settled = 0;

  for (int p = 0; p < MP_MAX_PLAYERS; p++) {
    const Player *pl = &players[p];
    int pos[3];

    if (!pl->used || !pl->have_state || pl->level != level ||
        pl->gamestate != GS_GAMEPLAY ||
        (p != my_id && now_ms() - pl->last_ms > MP_STALE_MS)) {
      continue;
    }
    memcpy(pos, pl->block, sizeof(pos));
    px[np] = pos[0];
    py[np] = pos[1];
    pz[np] = pos[2];
    settled[np] = loaded_ms[p] != 0 && now_ms() - loaded_ms[p] > MP_BOSS_SETTLE_MS;
    n_settled += settled[np];
    ids[np++] = p;
  }
  for (int i = 0; i < n; i++) {
    const unsigned char *a = psx(actor_addr(i));
    int ax, ay, az, best = -1, cur = -1;
    double best_d = 0, cur_d = 0;
    short type;

    int16_t cell;

    memcpy(&type, a + 0x36, 2);
    memcpy(&cell, a + 0x34, 2);
    /* Not gems (shared progress has those), nor helpers nobody sees or
       touches (out of the grid, cull radius 0), such as the ones that ride
       along with each player's own dragon. */
    if (a[0x48] >= ACTOR_MODE_DORMANT ||
        (type >= ACTOR_TYPE_GEM_1 && type <= ACTOR_TYPE_GEM_25) ||
        (cell < 0 && a[0x50] == 0)) {
      owner[i] = -1;
      continue;
    }
    if (owner[i] >= 0 && now_ms() < claim_until[i]) {
      continue; /* a player who just hit it keeps it a while */
    }
    if (is_boss[i] && mode != MODE_HOST) {
      continue; /* the host says who runs a boss (EV_OWNER) */
    }
    memcpy(&ax, a + 0x0C, 4);
    memcpy(&ay, a + 0x10, 4);
    memcpy(&az, a + 0x14, 4);
    for (int k = 0; k < np; k++) {
      double dx = px[k] - ax, dy = py[k] - ay, dz = pz[k] - az;
      double d = dx * dx + dy * dy + dz * dz;

      if (n_settled > 0 && !settled[k]) {
        continue; /* just loaded the level: the others know how it stands */
      }
      if (best < 0 || d < best_d) {
        best = ids[k];
        best_d = d;
      }
      if (ids[k] == owner[i]) {
        cur = ids[k];
        cur_d = d;
      }
    }
    /* 1.5^2: the nearest takes over once 1.5 times nearer. */
    {
      int was = owner[i];

      owner[i] = (signed char)(cur >= 0 && cur_d < best_d * 2.25 ? cur : best);
      /* The host tells everyone who runs a boss: when that changes, and
         every second for whoever missed it. */
      if (is_boss[i] && owner[i] >= 0 &&
          (owner[i] != was || frame_count % 60 == 0)) {
        if (owner[i] != was) {
          printf("mp: %s runs boss %d\n", players[owner[i]].name, i);
        }
        add_event(EV_OWNER, i, (uint32_t)owner[i]);
      }
    }
  }
}

static void send_all(const unsigned char *buf, int len) {
  if (mode == MODE_HOST) {
    for (int i = 1; i < MP_MAX_PLAYERS; i++) {
      if (players[i].used) {
        send_to(&players[i].addr, buf, len);
      }
    }
  } else {
    send_to(&host_addr, buf, len);
  }
}

/* The host passes a client's actor or event packet on to the others. */
static void relay(int from_id, const unsigned char *buf, int len) {
  for (int i = 1; i < MP_MAX_PLAYERS; i++) {
    if (i != from_id && players[i].used) {
      send_to(&players[i].addr, buf, len);
    }
  }
}

static int packet_level_ok(const unsigned char *buf, int len) {
  int16_t lv;

  if (len < 10) {
    return 0;
  }
  memcpy(&lv, buf + 7, 2);
  return lv == read_int(ADDR_LEVEL) && lv == actor_level &&
         read_int(ADDR_GAMESTATE) == GS_GAMEPLAY;
}

static void take_actors(const unsigned char *buf, int len) {
  int n, sender = buf[6];

  if (!packet_level_ok(buf, len) || sender == my_id) {
    return;
  }
  n = buf[9];
  if (len != 10 + n * MP_ACTOR_REC) {
    return;
  }
  for (int k = 0; k < n; k++) {
    const unsigned char *r = buf + 10 + k * MP_ACTOR_REC;

    /* Not one this game runs itself. */
    if (owner[r[0]] != my_id) {
      memcpy(remote[r[0]], r, MP_ACTOR_REC);
      remote_frame[r[0]] = frame_count;
    }
  }
}

static void take_events(const unsigned char *buf, int len) {
  int n, sender = buf[6], in_play;
  int16_t lv;

  /* Events come in any gamestate (a scene waits for this game to be back in
     play), as long as the level is this one. */
  if (len < 10 || sender == my_id || sender >= MP_MAX_PLAYERS) {
    return;
  }
  memcpy(&lv, buf + 7, 2);
  if (lv != read_int(ADDR_LEVEL) || lv != actor_level) {
    return;
  }
  in_play = read_int(ADDR_GAMESTATE) == GS_GAMEPLAY;
  n = buf[9];
  if (len != 10 + n * 8) {
    return;
  }
  for (int k = 0; k < n; k++) {
    const unsigned char *e = buf + 10 + k * 8;
    uint16_t eid;
    uint32_t bits;

    memcpy(&eid, e, 2);
    memcpy(&bits, e + 4, 4);
    if ((int16_t)(eid - last_eid[sender]) <= 0) {
      continue; /* applied already */
    }
    if (!in_play &&
        (e[2] == EV_HIT || e[2] == EV_PICKUP || e[2] == EV_SPAWN_HIT)) {
      if (!is_away(read_int(ADDR_GAMESTATE))) {
        break; /* for the actors: taken from a copy resent once back in play */
      }
      last_eid[sender] = eid; /* paused for who knows how long: too late then */
      continue;
    }
    last_eid[sender] = eid;
    if (e[2] == EV_HIT && n_hits_in < 64) {
      printf("mp: %s hit actor %d\n", players[sender].name, e[3]);
      hits_in[n_hits_in][0] = e[3];
      hits_in[n_hits_in][1] = (int)bits;
      n_hits_in++;
    } else if (e[2] == EV_SPAWN_HIT && n_spawn_hits_in < 64) {
      printf("mp: %s hit spawned actor %u of actor %d\n", players[sender].name,
             (unsigned)(bits >> 8), e[3]);
      spawn_hits_in[n_spawn_hits_in][0] = sender;
      spawn_hits_in[n_spawn_hits_in][1] = e[3];
      spawn_hits_in[n_spawn_hits_in][2] = (int)bits;
      n_spawn_hits_in++;
    } else if (e[2] == EV_PICKUP && n_pickups_in < 64) {
      printf("mp: %s picked up a gem dropped by actor %d\n",
             players[sender].name, e[3]);
      pickups_in[n_pickups_in++] = e[3];
    } else if (e[2] == EV_OWNER) {
      if (bits < MP_MAX_PLAYERS && now_ms() >= claim_until[e[3]]) {
        if (owner[e[3]] != (signed char)bits) {
          printf("mp: %s runs boss %d\n", players[bits].name, e[3]);
        }
        owner[e[3]] = (signed char)bits;
      }
    } else if (e[2] == EV_CLAIM) {
      printf("mp: %s runs boss %d\n", players[sender].name, e[3]);
      owner[e[3]] = (signed char)sender;
      claim_until[e[3]] = now_ms() + MP_CLAIM_MS;
    } else if (e[2] == EV_MENU) {
      printf("mp: %s %s\n", players[sender].name,
             e[3] == 2 ? "flies the course again" : "leaves the flight level");
      menu_in = e[3];
      menu_in_ms = now_ms();
    } else if (e[2] == EV_SCENE && n_scenes_in < MP_SCENE_QUEUE) {
      printf("mp: %s started scene %d (0x%x)\n", players[sender].name, e[3],
             (unsigned)bits);
      scenes_in[n_scenes_in].type = e[3];
      scenes_in[n_scenes_in].bits = bits;
      scenes_in[n_scenes_in].ms = now_ms();
      n_scenes_in++;
    }
  }
}

static void add_event(int kind, int idx, uint32_t bits) {
  MpEvent *e;

  if (n_out_events == 32) {
    memmove(out_events, out_events + 1, sizeof(out_events[0]) * 31);
    n_out_events--;
  }
  e = &out_events[n_out_events++];
  e->eid = next_eid++;
  e->kind = (unsigned char)kind;
  e->idx = (unsigned char)idx;
  e->bits = bits;
  e->ms = now_ms();
}

/* Each frame in gameplay: owners, then this game's actors and events out. */
static void flush_mobs(void);

static void actors_frame(int gs) {
  unsigned char buf[MP_PACKET_MAX];
  int level = read_int(ADDR_LEVEL), n, o, count, may_run;
  int16_t lv = (int16_t)level;
  uint64_t now = now_ms();

  if (level != actor_level) {
    actor_reset(level);
  }
  if (!valid_level(level)) {
    return;
  }

  /* This game's events, each resent for a while: in any gamestate, as one
     that starts a scene leaves gameplay the same frame. */
  while (n_out_events > 0 && now - out_events[0].ms > MP_EVENT_RESEND_MS) {
    memmove(out_events, out_events + 1, sizeof(out_events[0]) * 31);
    n_out_events--;
  }
  if (n_out_events > 0) {
    o = put_header(buf, PK_EVENTS);
    buf[o++] = (unsigned char)my_id;
    memcpy(buf + o, &lv, 2);
    o += 2;
    buf[o++] = (unsigned char)n_out_events;
    for (int k = 0; k < n_out_events; k++) {
      memcpy(buf + o, &out_events[k].eid, 2);
      buf[o + 2] = out_events[k].kind;
      buf[o + 3] = out_events[k].idx;
      memcpy(buf + o + 4, &out_events[k].bits, 4);
      o += 8;
    }
    send_all(buf, o);
  }
  flush_mobs(); /* after the hits that changed them */
  loaded_frame();
  if (gs != GS_GAMEPLAY) {
    if (mode == MODE_HOST && is_away(gs)) {
      update_owners(actor_count()); /* the others' bosses still need a runner */
    }
    return;
  }
  n = actor_count();
  update_owners(n);
  may_run = may_run_boss();

  /* The actors this game runs that changed (or not resent for a while). */
  if (frame_count % MP_SEND_EVERY != 0) {
    return;
  }
  o = 0;
  count = 0;
  for (int i = 0; i <= n; i++) {
    unsigned char r[MP_ACTOR_REC];
    int flush = i == n || count == (MP_PACKET_MAX - 16) / MP_ACTOR_REC;

    if (flush && count > 0) {
      buf[9] = (unsigned char)count;
      send_all(buf, o);
      count = 0;
    }
    if (i == n) {
      break;
    }
    if (owner[i] != my_id || (is_boss[i] && !may_run)) {
      continue;
    }
    build_actor_rec(i, r);
    if (sent_frame[i] != 0 && memcmp(r, sent[i], MP_ACTOR_REC) == 0 &&
        frame_count - sent_frame[i] < MP_ACTOR_REFRESH) {
      continue;
    }
    if (count == 0) {
      o = put_header(buf, PK_ACTORS);
      buf[o++] = (unsigned char)my_id;
      memcpy(buf + o, &lv, 2);
      o += 2;
      o++; /* count, at 9 */
    }
    memcpy(buf + o, r, MP_ACTOR_REC);
    o += MP_ACTOR_REC;
    memcpy(sent[i], r, MP_ACTOR_REC);
    sent_frame[i] = frame_count;
    count++;
  }
}

int mp_actor_in(void *dst, int max) {
  int k = 0;

  if (actor_level != read_int(ADDR_LEVEL)) {
    return 0;
  }
  /* The latest record of each actor another player runs, every frame while
     it is fresh; the game asks again until a short batch. */
  while (actor_cursor < MP_MAX_ACTORS && k < max) {
    int i = actor_cursor++;

    if (remote_frame[i] != 0 && owner[i] != my_id &&
        frame_count - remote_frame[i] <= MP_ACTOR_FRESH) {
      memcpy((unsigned char *)dst + k * MP_ACTOR_REC, remote[i], MP_ACTOR_REC);
      k++;
    }
  }
  if (k < max) {
    actor_cursor = 0;
  }
  return k;
}

void mp_hit_out(int idx, int bits) {
  if (mode != MODE_OFF && my_id >= 0) {
    printf("mp: hit actor %d (0x%x)\n", idx, bits);
    add_event(EV_HIT, idx, (uint32_t)bits);
  }
}

int mp_hits_in(int *dst, int max) {
  int n = n_hits_in < max ? n_hits_in : max;

  for (int i = 0; i < n; i++) {
    dst[2 * i] = hits_in[i][0];
    dst[2 * i + 1] = hits_in[i][1];
  }
  memmove(hits_in, hits_in + n, sizeof(hits_in[0]) * (size_t)(n_hits_in - n));
  n_hits_in -= n;
  return n;
}

void mp_claim(int idx) {
  if (mode == MODE_OFF || my_id < 0 || idx < 0 || idx >= MP_MAX_ACTORS ||
      !may_run_boss()) {
    return;
  }
  claim_until[idx] = now_ms() + MP_CLAIM_MS;
  if (owner[idx] != my_id) {
    printf("mp: running boss %d (hit it)\n", idx);
    owner[idx] = (signed char)my_id;
    add_event(EV_CLAIM, idx, 0);
  }
}

void mp_boss_out(int idx, const void *data, int len) {
  unsigned char buf[16 + MP_BOSS_MAX];
  int16_t lv = (int16_t)read_int(ADDR_LEVEL);
  uint16_t l16 = (uint16_t)len;
  int o;

  if (mode != MODE_OFF && idx >= 0 && idx < MP_MAX_ACTORS) {
    is_boss[idx] = 1;
  }
  if (mode == MODE_OFF || my_id < 0 || idx < 0 || idx >= MP_MAX_ACTORS ||
      owner[idx] != my_id || len <= 0 || len > MP_BOSS_MAX ||
      lv != actor_level || !may_run_boss()) {
    return;
  }
  o = put_header(buf, PK_BOSS);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, &lv, 2);
  o += 2;
  buf[o++] = (unsigned char)idx;
  memcpy(buf + o, &l16, 2);
  o += 2;
  memcpy(buf + o, data, (size_t)len);
  send_all(buf, o + len);
}

static void flush_mobs(void) {
  if (mob_out_len > 0) {
    send_all(mob_out, mob_out_len);
    mob_out_len = 0;
  }
}

int mp_mob_out(int idx, const void *data, int len) {
  int16_t lv = (int16_t)read_int(ADDR_LEVEL);

  if (mode == MODE_OFF || my_id < 0 || idx < 0 || idx >= MP_MAX_ACTORS ||
      (owner[idx] != my_id && owner[idx] >= 0) || len <= 0 ||
      len > MP_MOB_MAX ||
      lv != actor_level || !may_run_boss()) {
    return 0;
  }
  if (mob_out_len + 2 + len > MP_MOB_PACKET) {
    flush_mobs();
  }
  if (mob_out_len == 0) {
    int o = put_header(mob_out, PK_MOBS);

    mob_out[o++] = (unsigned char)my_id;
    memcpy(mob_out + o, &lv, 2);
    mob_seq++;
    memcpy(mob_out + o + 2, &mob_seq, 2);
    mob_out_len = o + 4;
  }
  mob_out[mob_out_len] = (unsigned char)idx;
  mob_out[mob_out_len + 1] = (unsigned char)len;
  memcpy(mob_out + mob_out_len + 2, data, (size_t)len);
  mob_out_len += 2 + len;
  return 1;
}

static void take_mobs(const unsigned char *buf, int len) {
  int sender = buf[6], o = 11;
  uint64_t now = now_ms();
  uint16_t seq;

  if (!packet_level_ok(buf, len) || len < 11 || sender == my_id ||
      sender >= MP_MAX_PLAYERS) {
    return;
  }
  memcpy(&seq, buf + 9, 2);
  if (now - mob_ms_in[sender] < 1000 &&
      (int16_t)(seq - mob_seq_in[sender]) <= 0) {
    return; /* overtaken on the way */
  }
  mob_seq_in[sender] = seq;
  mob_ms_in[sender] = now;
  while (o + 2 <= len) {
    int idx = buf[o], n = buf[o + 1];

    if (n == 0 || o + 2 + n > len) {
      return;
    }
    if (owner[idx] != my_id) {
      mob_in[idx].len = n;
      mob_in[idx].ms = now;
      memcpy(mob_in[idx].data, buf + o + 2, (size_t)n);
    }
    o += 2 + n;
  }
}

int mp_mob_in(int *idx, void *dst, int max) {
  if (mode != MODE_OFF && my_id >= 0 && actor_level == read_int(ADDR_LEVEL)) {
    while (mob_cursor < 256) {
      int i = mob_cursor++, n = mob_in[i].len;

      mob_in[i].len = 0;
      if (n > 0 && n <= max && owner[i] != my_id &&
          now_ms() - mob_in[i].ms <= MP_MOB_FRESH_MS) {
        *idx = i;
        memcpy(dst, mob_in[i].data, (size_t)n);
        return n;
      }
    }
  }
  mob_cursor = 0;
  return 0;
}

int mp_boss_target(int idx, int *out) {
  const Player *pl;

  if (mode == MODE_OFF || my_id < 0 || idx < 0 || idx >= MP_MAX_ACTORS ||
      owner[idx] < 0 || owner[idx] == my_id) {
    return 0;
  }
  pl = &players[owner[idx]];
  if (!pl->used || !pl->have_state || pl->level != read_int(ADDR_LEVEL) ||
      pl->gamestate != GS_GAMEPLAY || now_ms() - pl->last_ms > MP_STALE_MS) {
    return 0;
  }
  memcpy(out, pl->block, 16);
  return 1;
}

static void kills_frame(int gs) {
  unsigned char buf[16 + 32];
  int level = read_int(ADDR_LEVEL), o;
  int16_t lv = (int16_t)level;

  if (gs != GS_GAMEPLAY || !valid_level(level) || my_id < 0 ||
      frame_count % MP_KILLS_EVERY != 0) {
    return;
  }
  o = put_header(buf, PK_KILLS);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, &lv, 2);
  o += 2;
  memcpy(buf + o, psx(ADDR_LIVE_KILLS), 32);
  send_all(buf, o + 32);
}

static void take_kills(const unsigned char *buf, int len) {
  int sender = buf[6];
  int16_t lv;

  if (len != 9 + 32 || sender == my_id || sender >= MP_MAX_PLAYERS) {
    return;
  }
  memcpy(&lv, buf + 7, 2);
  kills_in[sender].level = lv;
  kills_in[sender].ms = now_ms();
  memcpy(kills_in[sender].bits, buf + 9, 32);
}

void mp_level_out(const void *data, int len) {
  unsigned char buf[16 + MP_LEVEL_MAX];
  int level = read_int(ADDR_LEVEL), o;
  int16_t lv = (int16_t)level;

  if (mode == MODE_OFF || my_id < 0 || len <= 0 || len > MP_LEVEL_MAX ||
      !valid_level(level)) {
    return;
  }
  o = put_header(buf, PK_LEVEL);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, &lv, 2);
  o += 2;
  memcpy(buf + o, data, (size_t)len);
  send_all(buf, o + len);
}

static void take_level(const unsigned char *buf, int len) {
  int sender = buf[6], n = len - 9;
  int16_t lv;

  if (sender == my_id || sender >= MP_MAX_PLAYERS || n <= 0 ||
      n > MP_LEVEL_MAX) {
    return;
  }
  memcpy(&lv, buf + 7, 2);
  level_in[sender].level = lv;
  level_in[sender].len = n;
  level_in[sender].ms = now_ms();
  memcpy(level_in[sender].data, buf + 9, (size_t)n);
}

int mp_level_in(int slot, void *out, int max) {
  int level = read_int(ADDR_LEVEL);
  const Player *pl;

  if (mode == MODE_OFF || my_id < 0 || slot < 0 || slot >= MP_MAX_PLAYERS ||
      slot == my_id) {
    return 0;
  }
  pl = &players[slot];
  if (!pl->used || level_in[slot].level != level || pl->level != level ||
      pl->gamestate != GS_GAMEPLAY || level_in[slot].len > max ||
      now_ms() - level_in[slot].ms > MP_KILLS_FRESH_MS) {
    return 0;
  }
  memcpy(out, level_in[slot].data, (size_t)level_in[slot].len);
  return level_in[slot].len;
}

void mp_spawned_out(const void *data, int len) {
  unsigned char buf[16 + MP_SPAWNED_MAX];
  int level = read_int(ADDR_LEVEL), o;
  int16_t lv = (int16_t)level;

  if (mode == MODE_OFF || my_id < 0 || len <= 0 || len > MP_SPAWNED_MAX ||
      level != actor_level || !valid_level(level)) {
    return;
  }
  o = put_header(buf, PK_SPAWNED);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, &lv, 2);
  o += 2;
  memcpy(buf + o, data, (size_t)len);
  send_all(buf, o + len);
}

static void take_spawned(const unsigned char *buf, int len) {
  int sender = buf[6], n = len - 9;
  int16_t lv;

  if (sender == my_id || sender >= MP_MAX_PLAYERS || n <= 0 ||
      n > MP_SPAWNED_MAX) {
    return;
  }
  memcpy(&lv, buf + 7, 2);
  spawned_in[sender].level = lv;
  spawned_in[sender].len = n;
  spawned_in[sender].ms = now_ms();
  memcpy(spawned_in[sender].data, buf + 9, (size_t)n);
}

int mp_spawned_in(int slot, void *out, int max) {
  int level = read_int(ADDR_LEVEL);
  const Player *pl;

  if (mode == MODE_OFF || my_id < 0 || slot < 0 || slot >= MP_MAX_PLAYERS ||
      slot == my_id) {
    return 0;
  }
  pl = &players[slot];
  if (!pl->used || spawned_in[slot].level != level || pl->level != level ||
      pl->gamestate != GS_GAMEPLAY || spawned_in[slot].len > max ||
      now_ms() - spawned_in[slot].ms > MP_SPAWNED_FRESH_MS) {
    return 0;
  }
  memcpy(out, spawned_in[slot].data, (size_t)spawned_in[slot].len);
  return spawned_in[slot].len;
}

void mp_gems_out(const void *data, int len) {
  unsigned char buf[16 + MP_GEMS_MAX];
  int level = read_int(ADDR_LEVEL), o;
  int16_t lv = (int16_t)level;

  if (mode == MODE_OFF || my_id < 0 || len <= 0 || len > MP_GEMS_MAX ||
      !valid_level(level)) {
    return;
  }
  o = put_header(buf, PK_GEMS);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, &lv, 2);
  o += 2;
  memcpy(buf + o, data, (size_t)len);
  send_all(buf, o + len);
}

static void take_gems(const unsigned char *buf, int len) {
  int sender = buf[6], n = len - 9;
  int16_t lv;

  if (sender == my_id || sender >= MP_MAX_PLAYERS || n <= 0 ||
      n > MP_GEMS_MAX) {
    return;
  }
  memcpy(&lv, buf + 7, 2);
  gems_in[sender].level = lv;
  gems_in[sender].len = n;
  gems_in[sender].ms = now_ms();
  memcpy(gems_in[sender].data, buf + 9, (size_t)n);
}

int mp_gems_in(int slot, void *out, int max) {
  int level = read_int(ADDR_LEVEL), n;
  const Player *pl;

  if (mode == MODE_OFF || my_id < 0 || slot < 0 || slot >= MP_MAX_PLAYERS ||
      slot == my_id) {
    return 0;
  }
  pl = &players[slot];
  n = gems_in[slot].len;
  if (!pl->used || gems_in[slot].level != level || pl->level != level ||
      pl->gamestate != GS_GAMEPLAY || n > max ||
      now_ms() - gems_in[slot].ms > MP_SPAWNED_FRESH_MS) {
    return 0;
  }
  gems_in[slot].len = 0;
  memcpy(out, gems_in[slot].data, (size_t)n);
  return n;
}

int mp_owner(int idx) {
  if (mode == MODE_OFF || my_id < 0 || idx < 0 || idx >= MP_MAX_ACTORS ||
      actor_level != read_int(ADDR_LEVEL)) {
    return -1;
  }
  return owner[idx];
}

int mp_my_id(void) {
  return mode == MODE_OFF ? -1 : my_id;
}

void mp_spawn_hit_out(int root, int seq, int bits) {
  if (mode != MODE_OFF && my_id >= 0 && root >= 0 && root < MP_MAX_ACTORS) {
    printf("mp: hit spawned actor %d of actor %d (0x%x)\n", seq, root, bits);
    add_event(EV_SPAWN_HIT, root,
              ((uint32_t)(seq & 0xFFFF) << 8) | (uint32_t)(bits & 0xFF));
  }
}

int mp_spawn_hits_in(int *dst, int max) {
  int n = n_spawn_hits_in < max ? n_spawn_hits_in : max;

  for (int i = 0; i < n; i++) {
    dst[3 * i] = spawn_hits_in[i][0];
    dst[3 * i + 1] = spawn_hits_in[i][1];
    dst[3 * i + 2] = spawn_hits_in[i][2];
  }
  memmove(spawn_hits_in, spawn_hits_in + n,
          sizeof(spawn_hits_in[0]) * (size_t)(n_spawn_hits_in - n));
  n_spawn_hits_in -= n;
  return n;
}

int mp_kills_union(uint32_t *out) {
  int level = read_int(ADDR_LEVEL), n = 0;

  memset(out, 0, 32);
  if (mode == MODE_OFF || my_id < 0) {
    return 0;
  }
  for (int p = 0; p < MP_MAX_PLAYERS; p++) {
    const Player *pl = &players[p];

    if (p == my_id || !pl->used || kills_in[p].level != level ||
        now_ms() - kills_in[p].ms > MP_KILLS_FRESH_MS || pl->level != level ||
        pl->gamestate != GS_GAMEPLAY) {
      continue;
    }
    for (int w = 0; w < 8; w++) {
      out[w] |= kills_in[p].bits[w];
    }
    n++;
  }
  return n;
}

static void take_boss(const unsigned char *buf, int len) {
  int idx, n, slot = -1, sender = buf[6];
  uint16_t l16;

  if (!packet_level_ok(buf, len) || sender == my_id || len < 12) {
    return;
  }
  idx = buf[9];
  memcpy(&l16, buf + 10, 2);
  n = l16;
  if (n <= 0 || n > MP_BOSS_MAX || len != 12 + n || owner[idx] == my_id) {
    return;
  }
  for (int k = 0; k < MP_BOSS_SLOTS; k++) {
    if (boss_in[k].idx == idx) {
      slot = k;
      break;
    }
    if (slot < 0 && boss_in[k].idx < 0) {
      slot = k;
    }
  }
  if (slot < 0) {
    return;
  }
  boss_in[slot].idx = idx;
  boss_in[slot].len = n;
  boss_in[slot].fresh = 1;
  boss_in[slot].ms = now_ms();
  memcpy(boss_in[slot].data, buf + 12, (size_t)n);
}

int mp_boss_in(int *idx, void *dst, int max) {
  for (int k = 0; k < MP_BOSS_SLOTS; k++) {
    if (now_ms() - boss_in[k].ms > MP_BOSS_FRESH_MS) {
      boss_in[k].fresh = 0;
    }
    if (boss_in[k].idx >= 0 && boss_in[k].fresh &&
        owner[boss_in[k].idx] != my_id && boss_in[k].len <= max &&
        actor_level == read_int(ADDR_LEVEL)) {
      boss_in[k].fresh = 0;
      *idx = boss_in[k].idx;
      memcpy(dst, boss_in[k].data, (size_t)boss_in[k].len);
      return boss_in[k].len;
    }
  }
  return 0;
}

void mp_scene_out(int type, uint32_t bits) {
  if (mode != MODE_OFF && my_id >= 0) {
    printf("mp: started scene %d (0x%x)\n", type, (unsigned)bits);
    add_event(EV_SCENE, type, bits);
  }
}

void mp_menu_out(int choice) {
  if (mode != MODE_OFF && my_id >= 0) {
    printf("mp: results choice %d for everyone\n", choice);
    add_event(EV_MENU, choice, 0);
  }
}

int mp_menu_next(void) {
  int v = menu_in;

  menu_in = -1;
  if (v >= 0 && now_ms() - menu_in_ms > MP_MENU_MAX_AGE_MS) {
    return -1;
  }
  return v;
}

int mp_scene_next(int *type, uint32_t *bits) {
  uint64_t now = now_ms();

  while (n_scenes_in > 0) {
    int fresh = scenes_in[0].type != 2 /* SC_TALK */ ||
                now - scenes_in[0].ms <= MP_SCENE_MAX_AGE_MS;

    *type = scenes_in[0].type;
    *bits = scenes_in[0].bits;
    memmove(scenes_in, scenes_in + 1,
            sizeof(scenes_in[0]) * (size_t)(n_scenes_in - 1));
    n_scenes_in--;
    if (fresh) {
      return 1;
    }
  }
  return 0;
}

void mp_pickup_out(int pool_index) {
  if (mode != MODE_OFF && my_id >= 0) {
    add_event(EV_PICKUP, pool_index, 0);
  }
}

int mp_pickups_in(int *dst, int max) {
  int n = n_pickups_in < max ? n_pickups_in : max;

  memcpy(dst, pickups_in, sizeof(int) * (size_t)n);
  memmove(pickups_in, pickups_in + n, sizeof(int) * (size_t)(n_pickups_in - n));
  n_pickups_in -= n;
  return n;
}

/* --- host ---------------------------------------------------------------- */

static int find_client(const struct sockaddr_in *from) {
  for (int i = 1; i < MP_MAX_PLAYERS; i++) {
    if (players[i].used && same_addr(&players[i].addr, from)) {
      return i;
    }
  }
  return -1;
}

/* --- versions ------------------------------------------------------------ */

/* A HELLO from a player on this protocol and this very build. */
static int hello_matches(const unsigned char *buf, int len) {
  return buf[4] == MP_VERSION && len >= 6 + MP_NAME_LEN + MP_BUILD_LEN &&
         memcmp(buf + 6 + MP_NAME_LEN, my_build, MP_BUILD_LEN) == 0;
}

/* Host: a player on another version asked to join. Told so (a REFUSED, laid
   out the same in every version), and logged once in a while. */
static void refuse(const unsigned char *buf, int len,
                   const struct sockaddr_in *from) {
  static struct sockaddr_in last;
  static uint64_t last_ms;
  unsigned char out[6 + MP_BUILD_LEN];
  uint64_t now = now_ms();

  memcpy(out, "SPMP", 4);
  out[4] = MP_VERSION;
  out[5] = PK_REFUSED;
  memcpy(out + 6, my_build, MP_BUILD_LEN);
  send_to(from, out, sizeof(out));
  if (!same_addr(&last, from) || now - last_ms > 30000) {
    char raw[MP_NAME_LEN + 1] = "?", name[MP_NAME_LEN];

    if (len >= 6 + MP_NAME_LEN) {
      memcpy(raw, buf + 6, MP_NAME_LEN);
      raw[MP_NAME_LEN] = '\0';
    }
    set_name(name, raw);
    printf("mp: %s (%s) runs a different version of the game: refused "
           "(they need the same spyro.exe as the host)\n",
           name, inet_ntoa(from->sin_addr));
    snprintf(refused_note, sizeof(refused_note),
             "Refused %s: different game version", name);
    refused_note_ms = now;
    last = *from;
    last_ms = now;
  }
}

/* Joining: the host runs another version. No more HELLOs: this copy can
   not join until it is the same build as the host's. */
static void refused(const unsigned char *buf, int len,
                    const struct sockaddr_in *from) {
  if (!same_addr(from, &host_addr) || version_refused) {
    return;
  }
  version_refused = 1;
  memset(host_build, 0, sizeof(host_build));
  if (len >= 6 + MP_BUILD_LEN) {
    memcpy(host_build, buf + 6, MP_BUILD_LEN);
    for (int i = 0; i < MP_BUILD_LEN; i++) {
      if (host_build[i] != '\0' && (host_build[i] < 0x20 || host_build[i] > 0x7E)) {
        host_build[i] = '?';
      }
    }
  }
  printf("mp: the host runs a different version of the game (host %s, this "
         "one %.*s): get the same spyro.exe as the host to join\n",
         host_build[0] ? host_build : "older", MP_BUILD_LEN, my_build);
}

/* --- voice chat (voice.c) --------------------------------------------------

   PK_VOICE: the speaker's id, then voice.c's payload. The host passes it on
   only to the players who can hear the speaker, so voices cost nothing
   between dragons far apart or in different levels. */

/* World units: a voice is at its loudest up to NEAR and gone at FAR. The host
   sends a little further, for a listener who is getting closer. */
#define VOICE_NEAR 5000.0
#define VOICE_FAR 40000.0
#define VOICE_SEND (VOICE_FAR * 1.15)
#define VOICE_STALE_MS 3000
#define ADDR_CAMERA_POS 0x80076df8u /* g_anCameraPos */
#define ADDR_CAMERA_YAW 0x80076e20u /* g_nCameraEulerYaw, 0x1000 a turn */

/* How far apart two players' dragons are; -1 when they are not in the same
   place (another level, the title screen, no news of one). */
static double voice_distance(int a, int b) {
  const Player *p = &players[a], *q = &players[b];
  uint64_t now = now_ms();
  double sum = 0;

  if (a == b || !p->used || !q->used || !p->have_state || !q->have_state ||
      p->level != q->level || p->gamestate == GS_TITLE ||
      q->gamestate == GS_TITLE ||
      (a != my_id && now - p->last_ms > VOICE_STALE_MS) ||
      (b != my_id && now - q->last_ms > VOICE_STALE_MS)) {
    return -1;
  }
  for (int i = 0; i < 3; i++) {
    int32_t u, v;

    memcpy(&u, p->block + 4 * i, 4);
    memcpy(&v, q->block + 4 * i, 4);
    sum += ((double)u - v) * ((double)u - v);
  }
  return sqrt(sum);
}

/* The host: SPEAKER's packet to the clients in earshot. */
static void voice_relay(int speaker, const unsigned char *buf, int len) {
  for (int i = 1; i < MP_MAX_PLAYERS; i++) {
    if (i != speaker && players[i].used) {
      double d = voice_distance(speaker, i);

      if (d >= 0 && d < VOICE_SEND) {
        send_to(&players[i].addr, buf, len);
      }
    }
  }
}

void mp_voice_out(const void *data, int len) {
  unsigned char buf[MP_PACKET_MAX];
  int o;

  if (mode == MODE_OFF || my_id < 0 || len > MP_PACKET_MAX - 16) {
    return;
  }
  o = put_header(buf, PK_VOICE);
  buf[o++] = (unsigned char)my_id;
  memcpy(buf + o, data, (size_t)len);
  if (mode == MODE_HOST) {
    voice_relay(my_id, buf, o + len);
  } else {
    send_to(&host_addr, buf, o + len);
  }
}

int mp_voice_gains(int slot, float *left, float *right) {
  int32_t pos[2], cam[2];
  int16_t yaw;
  double d, gain, side;

  *left = *right = 0;
  if (mode == MODE_OFF || my_id < 0 || slot < 0 || slot >= MP_MAX_PLAYERS ||
      (d = voice_distance(slot, my_id)) < 0 || d >= VOICE_FAR) {
    return 0;
  }
  gain = d <= VOICE_NEAR ? 1 : (VOICE_FAR - d) / (VOICE_FAR - VOICE_NEAR);
  gain *= gain;
  /* The bearing from the camera, as the game's own mixer takes it
     (ComputeVoicePanAndFalloff): a quarter turn up from the yaw is left. */
  memcpy(pos, players[slot].block, sizeof(pos));
  memcpy(cam, psx(ADDR_CAMERA_POS), sizeof(cam));
  memcpy(&yaw, psx(ADDR_CAMERA_YAW), sizeof(yaw));
  side = sin(atan2((double)pos[1] - cam[1], (double)pos[0] - cam[0]) -
             yaw * (6.283185307179586 / 4096));
  /* The far ear still hears a third of it. */
  *left = (float)(gain * (side < 0 ? 1 + side * 0.67 : 1));
  *right = (float)(gain * (side > 0 ? 1 - side * 0.67 : 1));
  return 1;
}

static void take_voice(const unsigned char *buf, int len) {
  if (len == 7 + VOICE_BYTES && buf[6] < MP_MAX_PLAYERS && buf[6] != my_id) {
    voice_receive(buf[6], buf + 7);
  }
}

static void host_packet(const unsigned char *buf, int len,
                        const struct sockaddr_in *from) {
  unsigned char out[16];
  int id = find_client(from), o;

  switch (buf[5]) {
  case PK_HELLO:
    if (id < 0) {
      for (int i = 1; i < MP_MAX_PLAYERS; i++) {
        if (!players[i].used) {
          id = i;
          break;
        }
      }
      if (id < 0) {
        o = put_header(out, PK_FULL);
        send_to(from, out, o);
        return;
      }
      memset(&players[id], 0, sizeof(players[id]));
      players[id].used = 1;
      players[id].addr = *from;
      if (len >= 6 + MP_NAME_LEN) {
        char raw[MP_NAME_LEN + 1];

        memcpy(raw, buf + 6, MP_NAME_LEN);
        raw[MP_NAME_LEN] = '\0';
        set_name(players[id].name, raw);
      }
      printf("mp: %s joined as player %d (%s:%d)\n", players[id].name, id + 1,
             inet_ntoa(from->sin_addr), ntohs(from->sin_port));
    }
    players[id].last_ms = now_ms();
    o = put_header(out, PK_WELCOME);
    out[o++] = (unsigned char)id;
    send_to(from, out, o);
    if (adopted) {
      send_auth_to(from);
    }
    break;
  case PK_STATE: {
    Player in;
    uint32_t seq;

    if (id < 0 || parse_state(buf, len, &in, &seq) != id) {
      return;
    }
    store_state(id, &in, seq);
    /* Relay to everybody else as it came. */
    for (int i = 1; i < MP_MAX_PLAYERS; i++) {
      if (i != id && players[i].used) {
        send_to(&players[i].addr, buf, len);
      }
    }
    break;
  }
  case PK_ACTORS:
  case PK_EVENTS:
  case PK_BOSS:
  case PK_KILLS:
  case PK_LEVEL:
  case PK_SPAWNED:
  case PK_GEMS:
  case PK_MOBS:
    if (id < 0 || len < 10 || buf[6] != id) {
      return;
    }
    relay(id, buf, len);
    if (buf[5] == PK_GEMS) {
      take_gems(buf, len);
    } else if (buf[5] == PK_MOBS) {
      take_mobs(buf, len);
    } else if (buf[5] == PK_SPAWNED) {
      take_spawned(buf, len);
    } else if (buf[5] == PK_LEVEL) {
      take_level(buf, len);
    } else if (buf[5] == PK_KILLS) {
      take_kills(buf, len);
    } else if (buf[5] == PK_ACTORS) {
      take_actors(buf, len);
    } else if (buf[5] == PK_BOSS) {
      take_boss(buf, len);
    } else {
      take_events(buf, len);
    }
    break;
  case PK_VOICE:
    if (id < 0 || len != 7 + VOICE_BYTES || buf[6] != id) {
      return;
    }
    voice_relay(id, buf, len);
    take_voice(buf, len);
    break;
  case PK_PROGRESS: {
    uint16_t c[N_COUNTERS];
    static unsigned char f[N_FLAG_BYTES];

    if (id < 0 || !adopted || !get_progress(buf, len, 6, c, f)) {
      return;
    }
    for (int i = 0; i < N_COUNTERS; i++) {
      if (c[i] > client_counters[i]) {
        client_counters[i] = c[i];
      }
    }
    for (int i = 0; i < N_FLAG_BYTES; i++) {
      merged_flags[i] |= f[i];
    }
    break;
  }
  case PK_TRAVEL: {
    int16_t lv;

    if (id < 0 || !adopted || len < 8) {
      return;
    }
    memcpy(&lv, buf + 6, 2);
    if (valid_level(lv) && lv != group_level) {
      printf("mp: %s leads the group to level %d\n", players[id].name, lv);
      group_level = lv;
    }
    auth_now = 1; /* also the answer when it was already the group's */
    break;
  }
  case PK_PING:
    if (id >= 0 && len >= 10) {
      o = put_header(out, PK_PONG);
      memcpy(out + o, buf + 6, 4);
      send_to(from, out, o + 4);
    }
    break;
  case PK_BYE:
    if (id >= 0) {
      printf("mp: %s left\n", players[id].name);
      voice_forget(id);
      players[id].used = 0;
      players[id].have_state = 0;
      /* Tell the others, so the dragon goes at once. */
      o = put_header(out, PK_BYE);
      out[o++] = (unsigned char)id;
      for (int i = 1; i < MP_MAX_PLAYERS; i++) {
        if (players[i].used) {
          send_to(&players[i].addr, out, o);
        }
      }
    }
    break;
  }
}

/* --- client -------------------------------------------------------------- */

static void client_packet(const unsigned char *buf, int len,
                          const struct sockaddr_in *from) {
  if (!same_addr(from, &host_addr)) {
    return;
  }
  host_last_ms = now_ms();
  switch (buf[5]) {
  case PK_WELCOME:
    if (len >= 7 && buf[6] > 0 && buf[6] < MP_MAX_PLAYERS && my_id != buf[6]) {
      my_id = buf[6];
      printf("mp: joined as player %d\n", my_id + 1);
    }
    break;
  case PK_PONG:
    if (len >= 10) {
      uint32_t stamp;
      int rtt;

      memcpy(&stamp, buf + 6, 4);
      rtt = (int)((uint32_t)now_ms() - stamp);
      if (rtt >= 0 && rtt < 60000) {
        static uint64_t logged_ms;

        my_ping = my_ping == MP_PING_NONE ? rtt : (my_ping * 3 + rtt) / 4;
        if (logged_ms == 0 || now_ms() - logged_ms >= 30000) {
          printf("mp: ping %d ms\n", my_ping);
          logged_ms = now_ms();
        }
      }
    }
    break;
  case PK_FULL:
    if (!full_refused) {
      printf("mp: the game is full\n");
    }
    full_refused = 1;
    break;
  case PK_STATE: {
    Player in;
    uint32_t seq;
    int id = parse_state(buf, len, &in, &seq);

    if (id >= 0 && id != my_id) {
      store_state(id, &in, seq);
    }
    break;
  }
  case PK_ACTORS:
    if (len >= 10) {
      take_actors(buf, len);
    }
    break;
  case PK_EVENTS:
    if (len >= 10) {
      take_events(buf, len);
    }
    break;
  case PK_FLIGHT:
    take_flight(buf, len);
    break;
  case PK_MOBS:
    if (len >= 11) {
      take_mobs(buf, len);
    }
    break;
  case PK_BOSS:
    if (len >= 10) {
      take_boss(buf, len);
    }
    break;
  case PK_KILLS:
    if (len >= 10) {
      take_kills(buf, len);
    }
    break;
  case PK_LEVEL:
    if (len >= 10) {
      take_level(buf, len);
    }
    break;
  case PK_SPAWNED:
    if (len >= 10) {
      take_spawned(buf, len);
    }
    break;
  case PK_GEMS:
    if (len >= 10) {
      take_gems(buf, len);
    }
    break;
  case PK_VOICE:
    take_voice(buf, len);
    break;
  case PK_AUTH: {
    int16_t gl;

    if (len >= 8) {
      memcpy(&gl, buf + 6, 2);
      if (get_progress(buf, len, 8, auth_counters, auth_flags)) {
        have_auth = 1;
        if (gl != group_level) {
          group_level = gl;
          printf("mp: group level %d\n", group_level);
        }
      }
    }
    break;
  }
  case PK_BYE:
    if (len >= 7 && buf[6] < MP_MAX_PLAYERS) {
      voice_forget(buf[6]);
      players[buf[6]].used = 0;
      players[buf[6]].have_state = 0;
    }
    break;
  }
}

/* --- public -------------------------------------------------------------- */

static int resolve(const char *address, int port, struct sockaddr_in *out) {
  char hostname[256];
  const char *colon = strrchr(address, ':');
  struct addrinfo hints, *res = NULL;

  snprintf(hostname, sizeof(hostname), "%s", address);
  if (colon != NULL) {
    hostname[colon - address] = '\0';
    port = atoi(colon + 1);
  }
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  if (port <= 0 || port > 65535 ||
      getaddrinfo(hostname, NULL, &hints, &res) != 0 || res == NULL) {
    return 0;
  }
  memcpy(out, res->ai_addr, sizeof(*out));
  out->sin_port = htons((unsigned short)port);
  freeaddrinfo(res);
  return 1;
}

void mp_init(int m, const char *address, int port, const char *name) {
  sim_init();
  struct sockaddr_in local;

  if (m != MODE_HOST && m != MODE_JOIN) {
    return;
  }
#ifdef _WIN32
  {
    WSADATA wsa;

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      fprintf(stderr, "mp: no network (WSAStartup)\n");
      return;
    }
  }
#endif
  if (name == NULL || name[0] == '\0') {
    name = getenv("USERNAME");
    if (name == NULL) {
      name = getenv("USER");
    }
  }
  set_name(my_name, name);
  memset(my_build, 0, sizeof(my_build));
  memcpy(my_build, mp_build_id,
         strlen(mp_build_id) < MP_BUILD_LEN ? strlen(mp_build_id)
                                            : MP_BUILD_LEN);
  if (getenv("SPYROMP_TEST_BUILD") != NULL) { /* test: pose as another build */
    memset(my_build, 0, sizeof(my_build));
    strncpy(my_build, getenv("SPYROMP_TEST_BUILD"), MP_BUILD_LEN);
  }
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock == MP_BAD_SOCKET) {
    fprintf(stderr, "mp: no UDP socket\n");
    return;
  }
#ifdef _WIN32
  {
    u_long on = 1;
    /* Off: Windows reports an ICMP "port unreachable" (a client not up yet)
       as an error on the next recvfrom. */
    BOOL off = FALSE;
    DWORD got;

    ioctlsocket(sock, FIONBIO, &on);
    WSAIoctl(sock, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off,
             sizeof(off), NULL, 0, &got, NULL, NULL);
  }
#else
  fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
#endif
  memset(&local, 0, sizeof(local));
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  local.sin_port = htons(m == MODE_HOST ? (unsigned short)port : 0);
  if (bind(sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
    fprintf(stderr, "mp: can't use UDP port %d (in use?)\n", port);
    mp_close(sock);
    sock = MP_BAD_SOCKET;
    snprintf(status, sizeof(status), "Port %d unavailable", port);
    return;
  }
  if (m == MODE_JOIN) {
    if (address == NULL || !resolve(address, port, &host_addr)) {
      fprintf(stderr, "mp: can't find host \"%s\"\n",
              address ? address : "(multiplayer.address unset)");
      mp_close(sock);
      sock = MP_BAD_SOCKET;
      return;
    }
    printf("mp: joining %s:%d as %s\n", inet_ntoa(host_addr.sin_addr),
           ntohs(host_addr.sin_port), my_name);
  } else {
    my_id = 0;
    printf("mp: hosting on UDP port %d as %s\n", port, my_name);
  }
  mode = m;
}

int mp_active(void) { return mode != MODE_OFF; }

/* Test: SPYROMP_TEST_DUMP=MS prints the loaded actors and the moving scenery
   at every multiple of MS on the PC's clock, the same instants in every game
   on this PC, to compare them. */
static void test_dump(int gs) {
  static int every = -1;
  static uint64_t last;
  uint64_t t;

  if (every < 0) {
    const char *v = getenv("SPYROMP_TEST_DUMP");

    every = v != NULL ? atoi(v) : 0;
  }
  if (every <= 0) {
    return;
  }
  t = (uint64_t)time(NULL) * 1000 / (uint64_t)every;
  if (t == last) {
    return;
  }
  last = t;
  t %= 100000;
  if (gs != GS_GAMEPLAY) {
    printf("D %d P %d\n", (int)t, gs); /* paused, or in a scene */
    return;
  }
  {
    int row = read_int(ADDR_LEVEL_INDEX);

    if (row >= 0 && row < N_LEVELS) {
      printf("D %d G %d %d %d of %d %d\n", (int)t, row,
             read_int(counter_addr(C_GEMS + row)),
             read_int(counter_addr(C_DRAGONS + row)), read_int(ADDR_TOTAL_GEMS),
             read_int(ADDR_TOTAL_DRAGONS));
    }
  }
  if (is_flight_level(read_int(ADDR_LEVEL))) {
    printf("D %d F %d %d %d\n", (int)t, read_int(ADDR_FLIGHT_BONUS),
           read_int(ADDR_FLIGHT_LEFT), read_int(ADDR_FLIGHT_CLOCK));
  }
  printf("D %d S %d %d %d\n", (int)t, read_int(ADDR_SPYRO_BLOCK),
         read_int(ADDR_SPYRO_BLOCK + 4), read_int(ADDR_SPYRO_BLOCK + 8));
  for (int i = 0, n = actor_count(); i < n; i++) {
    const unsigned char *a = psx(actor_addr(i));
    int p[3];
    short type;

    memcpy(&type, a + 0x36, 2);
    memcpy(p, a + 0x0C, 12);
    printf("D %d A %d %d %d %d %d %d %d %d %d\n", (int)t, i, type, a[0x48],
           a[0x49], p[0], p[1], p[2], owner[i], a[0x3D]);
  }
  {
    int n = 0;

    for (int i = 0; i < 24; i++) { /* g_aSpuVoiceRows */
      unsigned short flags;

      memcpy(&flags, psx(0x80075f30u + 0x1Cu * (uint32_t)i + 0x0Eu), 2);
      n += (flags & 0x101) == 0x101; /* in use, looping */
    }
    printf("D %d V %d\n", (int)t, n);
  }
  for (int k = 0; k < 9; k++) {
    int n = read_int(0x80078560u + 8u * (uint32_t)k);
    uint32_t list = (uint32_t)read_int(0x80078564u + 8u * (uint32_t)k);

    for (int i = 0; i < n && n < 1024 && list != 0; i++) {
      const unsigned char *e = psx((uint32_t)read_int(list + 4u * (uint32_t)i));

      printf("D %d C %d %d %d %d\n", (int)t, k, i, e[1], e[2]);
    }
  }
}

void mp_set_bot(void) { bot_on = 1; }
int mp_is_bot(void) { return bot_on; }
uint32_t mp_bot_pad(void) { return bot_pad; }

/* A line for whoever watches the bot's window, as well as for the log (where
   StartBot.bat sends everything else). */
static void bot_say(const char *fmt, ...) {
  static FILE *console;
  static int tried;
  va_list ap;

  if (!tried) {
    tried = 1;
#ifdef _WIN32
    console = fopen("CONOUT$", "w");
#endif
  }
  if (console != NULL) {
    va_start(ap, fmt);
    vfprintf(console, fmt, ap);
    va_end(ap);
    fputc('\n', console);
    fflush(console);
  }
  va_start(ap, fmt);
  printf("bot: ");
  vprintf(fmt, ap);
  va_end(ap);
  putchar('\n');
}

/* Whether joining just went wrong (another game version, a full game, no
   answer): once each time. */
static int bot_trouble(void) {
  static int was;
  int now = mp_status_error(), first = now && !was;

  was = now;
  return first;
}

/* The bot, each VSync: what it holds, and what it is up to. */
static void bot_frame(int gs) {
  static int was_doing = -1, was_level = -1, was_health = -1, was_gs = -1;
  static int was_won;
  enum { NEAR_IT = 1, ATTACK = 3, HUNT = 4, EAT = 5, WARP = 6, FLIGHT = 7 };
  int level = read_int(ADDR_LEVEL), health = read_int(ADDR_SPARX_HEALTH), doing;

  if (!bot_on || !adopted || !valid_level(level)) {
    bot_pad = 0x80800000u;
    return;
  }
  {
    /* Test: SPYROMP_TEST_HURT=N leaves it with little health at VSync N. */
    static int hurt = -1;

    if (hurt < 0) {
      const char *v = getenv("SPYROMP_TEST_HURT");

      hurt = v != NULL ? atoi(v) : 0;
    }
    if (hurt > 0 && native_frames_run() >= hurt && gs == GS_GAMEPLAY) {
      write_int(ADDR_SPARX_HEALTH, 1);
      hurt = 0;
    }
  }
  bot_pad = w2c_spyro_native_mp_bot(native_instance());
  doing = (int)w2c_spyro_native_mp_bot_doing(native_instance());
  if (doing >> 16 != was_won) {
    was_won = doing >> 16;
    bot_say("Defeated it (%d so far).", was_won);
  }
  doing &= 0xFFFF;
  if (level != was_level) {
    bot_say("In level %d with %s.", level, players[0].name);
    was_level = level;
  }
  if (gs == GS_RESPAWN && was_gs != GS_RESPAWN) {
    bot_say("Died: back at the checkpoint.");
  }
  if (is_flight_level(level)) {
    /* it cannot be hurt there */
  } else if (gs == GS_GAMEPLAY && was_gs == GS_GAMEPLAY &&
             health > was_health && was_health >= 0) {
    bot_say("Ate a butterfly: health %d of 3.", health);
  } else if (gs == GS_GAMEPLAY && was_gs == GS_GAMEPLAY &&
             health < was_health) {
    bot_say("Hit: health %d of 3.", health < 0 ? 0 : health);
  }
  was_health = health;
  was_gs = gs;
  if (doing != was_doing) {
    switch (doing & 0xFF) {
    case ATTACK:
      bot_say("Attacking enemy %d.", doing >> 8);
      break;
    case HUNT:
      bot_say("Hurt: after animal %d, for its butterfly.", doing >> 8);
      break;
    case EAT:
      bot_say("Going for a butterfly.");
      break;
    case WARP:
      bot_say("Lost or stuck: back next to the leader.");
      break;
    case FLIGHT:
      bot_say("Flying behind the leader.");
      break;
    }
    was_doing = doing;
  }
}

void mp_frame(void) {
  unsigned char buf[MP_PACKET_MAX];
  struct sockaddr_in from;
  uint64_t now;
  int n;

  if (mode == MODE_OFF) {
    return;
  }
  if (sim.on) {
    sim_flush(0);
  }
  if (bot_on && bot_trouble()) {
    bot_say("%s", mp_status());
  }
  for (;;) {
    socklen_t fl = sizeof(from);

    n = (int)recvfrom(sock, (char *)buf, sizeof(buf), 0,
                      (struct sockaddr *)&from, &fl);
    if (n <= 0) {
      break;
    }
    if (n < 6 || memcmp(buf, "SPMP", 4) != 0) {
      continue;
    }
    /* Versions first: HELLO and REFUSED keep their place in every one. */
    if (mode == MODE_HOST && buf[5] == PK_HELLO && !hello_matches(buf, n)) {
      refuse(buf, n, &from);
      continue;
    }
    if (mode == MODE_JOIN && buf[5] == PK_REFUSED) {
      refused(buf, n, &from);
      continue;
    }
    if (buf[4] != MP_VERSION) {
      continue;
    }
    if (mode == MODE_HOST) {
      host_packet(buf, n, &from);
    } else {
      client_packet(buf, n, &from);
    }
  }

  /* After the receive: a packet just taken may be stamped later than a time
     read before it, and these are unsigned. */
  now = now_ms();
  if (mode == MODE_HOST) {
    for (int i = 1; i < MP_MAX_PLAYERS; i++) {
      if (players[i].used && now - players[i].last_ms > MP_TIMEOUT_MS) {
        printf("mp: %s timed out\n", players[i].name);
        voice_forget(i);
        players[i].used = 0;
        players[i].have_state = 0;
      }
    }
  } else {
    if (my_id >= 0 && now - host_last_ms > MP_TIMEOUT_MS) {
      printf("mp: lost the host\n");
      if (bot_on) {
        bot_say("Lost the host: trying to join again.");
      }
      for (int i = 0; i < MP_MAX_PLAYERS; i++) {
        voice_forget(i);
      }
      my_id = -1;
      memset(players, 0, sizeof(players));
      have_auth = 0; /* keep adopted: the progress stays, re-sent on return */
    }
    if (my_id < 0 && !version_refused && now - last_hello_ms >= MP_HELLO_MS) {
      int o = put_header(buf, PK_HELLO);

      memcpy(buf + o, my_name, MP_NAME_LEN);
      memcpy(buf + o + MP_NAME_LEN, my_build, MP_BUILD_LEN);
      send_to(&host_addr, buf, o + MP_NAME_LEN + MP_BUILD_LEN);
      if (join_since_ms == 0) {
        join_since_ms = now;
      }
      last_hello_ms = now;
    }
    if (my_id < 0) {
      my_ping = MP_PING_NONE;
    } else if (now - last_ping_ms >= MP_PING_MS) {
      int o = put_header(buf, PK_PING);
      uint32_t stamp = (uint32_t)now;

      memcpy(buf + o, &stamp, 4);
      send_to(&host_addr, buf, o + 4);
      last_ping_ms = now;
    }
  }

  if (my_id >= 0) {
    int gs = read_int(ADDR_GAMESTATE);
    static int test_pickup = INT_MIN; /* SPYROMP_TEST_PICKUP: the VSync to pick
                                         up at, or -SECONDS */

    if (test_pickup == INT_MIN) {
      const char *v = getenv("SPYROMP_TEST_PICKUP");

      test_pickup = v != NULL ? atoi(v) : 0;
    }
    if (test_pickup < 0 && gs == GS_GAMEPLAY && native_frames_run() > 600) {
      /* At each multiple of that many seconds of the PC's clock: the same gem
         and dragon in every game on it, at the same moment. */
      static int last;
      int t = (int)(time(NULL) % 1000000) / -test_pickup;

      if (last != 0 && t != last) {
        printf("mp: test pickup of gem %d, dragon %d\n",
               (int)w2c_spyro_native_mp_test_pickup(native_instance()),
               (int)w2c_spyro_native_mp_test_dragon(native_instance()));
      }
      last = t;
    }
    if (test_pickup > 0 && native_frames_run() >= test_pickup && gs == GS_GAMEPLAY) {
      printf("mp: test pickup of gem %d\n",
             (int)w2c_spyro_native_mp_test_pickup(native_instance()));
      test_pickup = 0;
    }
    {
      static int test_dragon = -1; /* SPYROMP_TEST_DRAGON: the VSync to free one at */

      if (test_dragon < 0) {
        const char *v = getenv("SPYROMP_TEST_DRAGON");

        test_dragon = v != NULL ? atoi(v) : 0;
      }
      if (test_dragon > 0 && native_frames_run() >= test_dragon && gs == GS_GAMEPLAY) {
        printf("mp: test rescue of the dragon in actor %d\n",
               (int)w2c_spyro_native_mp_test_dragon(native_instance()));
        test_dragon = 0;
      }
    }

    {
      /* SPYROMP_TEST_POS=frame:dx:dy,...: from each VSync on, the dragon is
         held that far from where it stood at the first. */
      static int pos_init, pos_n, pos_at[8], pos_d[8][2], pos_from[3];

      if (!pos_init) {
        const char *v = getenv("SPYROMP_TEST_POS");

        pos_init = 1;
        while (v != NULL && pos_n < 8 &&
               sscanf(v, "%d:%d:%d", &pos_at[pos_n], &pos_d[pos_n][0],
                      &pos_d[pos_n][1]) == 3) {
          pos_n++;
          v = strchr(v, ',');
          v = v != NULL ? v + 1 : NULL;
        }
      }
      for (int k = pos_n - 1; k >= 0 && gs == GS_GAMEPLAY; k--) {
        if (native_frames_run() >= pos_at[k]) {
          int to[3];

          if (pos_from[0] == 0) {
            memcpy(pos_from, psx(ADDR_SPYRO_BLOCK), 12);
          }
          to[0] = pos_from[0] + pos_d[k][0];
          to[1] = pos_from[1] + pos_d[k][1];
          to[2] = pos_from[2];
          memcpy(psx(ADDR_SPYRO_BLOCK), to, 12);
          break;
        }
      }
    }
    {
      /* SPYROMP_TEST_FIGHT=frame:role:period (fight_test.c) */
      static int f_init, f_at, f_role, f_period;
      int f = native_frames_run();

      if (!f_init) {
        const char *v = getenv("SPYROMP_TEST_FIGHT");

        f_init = 1;
        if (v == NULL ||
            sscanf(v, "%d:%d:%d", &f_at, &f_role, &f_period) != 3 ||
            f_period <= 0) {
          f_at = 0;
        }
      }
      if (f_at > 0 && f >= f_at) {
        w2c_spyro_native_mp_test_fight(native_instance(), (u32)f_role,
                                       (u32)(f % f_period == 0), (u32)f);
      }
    }
    {
      static int test_scene = -1, scene_kind, scene_arg; /* SPYROMP_TEST_SCENE */

      if (test_scene < 0) {
        const char *v = getenv("SPYROMP_TEST_SCENE");

        test_scene = 0;
        if (v != NULL && sscanf(v, "%d:%d:%d", &test_scene, &scene_kind,
                                &scene_arg) != 3) {
          test_scene = 0;
        }
      }
      {
        static int near_at, near_d, near_init;

        if (!near_init) {
          const char *v = getenv("SPYROMP_TEST_NEAR");

          near_init = 1;
          near_at = 0;
          if (v == NULL || sscanf(v, "%d:%d", &near_at, &near_d) != 2) {
            near_at = 0;
          }
        }
        if (near_at > 0 && native_frames_run() >= near_at &&
            w2c_spyro_native_mp_test_boss(native_instance(),
                                          0x10000 + near_d)) {
          printf("mp: test: next to the boss\n");
          near_at = -2;
        } else if (near_at < -1) {
          if (near_at % 60 == -2) {
            int sp[3], b = (int)w2c_spyro_native_mp_test_boss(native_instance(), 13);
            int bp[3] = {0, 0, 0};

            memcpy(sp, psx(0x80078a58u), 12);
            if (b > 0) {
              memcpy(bp, psx(actor_addr((b - 1) >> 16)) + 0x0C, 12);
            }
            printf("mp: test: dragon %d %d %d boss %d %d %d gs %d\n", sp[0],
                   sp[1], sp[2], bp[0], bp[1], bp[2], gs);
          }
          near_at--;
        }
      }
      {
        /* SPYROMP_TEST_SPAWN=frame:op:type:arg,... (spawned.c), and the
           spawned actors' counts every 150 frames while it is set. */
        static int sp_init, sp_n, sp_at[8], sp_op[8], sp_type[8], sp_arg[8];

        if (!sp_init) {
          const char *v = getenv("SPYROMP_TEST_SPAWN");

          sp_init = 1;
          while (v != NULL && sp_n < 8 &&
                 sscanf(v, "%d:%d:%d:%d", &sp_at[sp_n], &sp_op[sp_n],
                        &sp_type[sp_n], &sp_arg[sp_n]) == 4) {
            sp_n++;
            v = strchr(v, ',');
            v = v != NULL ? v + 1 : NULL;
          }
        }
        for (int k = 0; k < sp_n; k++) {
          if (sp_at[k] > 0 && native_frames_run() >= sp_at[k] &&
              gs == GS_GAMEPLAY) {
            printf("mp: test: spawn op %d on type %d: actor %d\n", sp_op[k],
                   sp_type[k],
                   (int)w2c_spyro_native_mp_test_spawned(
                       native_instance(), (u32)sp_op[k], (u32)sp_type[k],
                       (u32)sp_arg[k]));
            sp_at[k] = 0;
          }
        }
        if (sp_n > 0 && native_frames_run() % 150 == 0 && gs == GS_GAMEPLAY) {
          int c = (int)w2c_spyro_native_mp_test_spawned(native_instance(), 0,
                                                         0, 0);

          printf("mp: test: frame %d spawned: %d ours, %d paired, %d made, "
                 "%d set aside\n",
                 native_frames_run(), c & 0xFF, (c >> 8) & 0xFF,
                 (c >> 16) & 0xFF, (c >> 24) & 0xFF);
        }
      }
      {
        /* SPYROMP_TEST_GEMS=1: where every dropped gem is (gems.c). */
        static int gems_log = -1;

        if (gems_log < 0) {
          gems_log = getenv("SPYROMP_TEST_GEMS") != NULL;
        }
        if (gems_log && native_frames_run() % 150 == 0) {
          w2c_spyro_native_mp_test_gems(native_instance(),
                                        (u32)native_frames_run());
        }
      }
      if (getenv("SPYROMP_TEST_SCENE") != NULL) {
        static int last_boss = -1;
        int b = (int)w2c_spyro_native_mp_test_boss(native_instance(), 13);

        if (b != last_boss) {
          if (b > 0) {
            b--;
            printf("mp: boss %d mode %d word0 %d (owner %d)\n", b >> 16,
                   (b >> 8) & 0xFF, b & 0xFF, owner[b >> 16]);
            b++;
          }
          last_boss = b;
        }
      }
      if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 17) {
        printf("mp: test: picked up the gem of actor %d\n",
               (int)w2c_spyro_native_mp_test_pick(native_instance()));
        test_scene = 0;
      }
      if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 21) {
        printf("mp: test: stood on %d switches\n",
               (int)w2c_spyro_native_mp_test_switches(native_instance()));
        test_scene = 0;
      }
      if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 20) {
        printf("mp: test: started %d chunk animations\n",
               (int)w2c_spyro_native_mp_test_level(native_instance()));
        test_scene = 0;
      }
      if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 16) {
        printf("mp: test: flamed %d actors\n",
               (int)w2c_spyro_native_mp_test_kills(native_instance(),
                                                   (u32)scene_arg));
        test_scene = 0;
      }
      if (scene_kind == 15) {
        w2c_spyro_native_mp_test_boss(native_instance(), 18);
      }
      if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 15) {
        /* Keep at the boss: next to it and a hit every SCENE_ARG frames. */
        if (w2c_spyro_native_mp_test_boss(native_instance(), 0x10000 + 1800) &&
            w2c_spyro_native_mp_test_boss(native_instance(), 12)) {
          printf("mp: test boss hit\n");
        }
        test_scene += scene_arg > 0 ? scene_arg : 300;
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 12) {
        if (w2c_spyro_native_mp_test_boss(native_instance(), 12)) {
          printf("mp: test boss hit\n");
          test_scene = 0;
        }
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind == 11) {
        if (w2c_spyro_native_mp_test_thief(native_instance())) {
          printf("mp: test thief\n");
          test_scene = 0;
        }
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
          (scene_kind == 9 || scene_kind == 10 || scene_kind == 19 ||
           scene_kind == 22)) {
        if (w2c_spyro_native_mp_test_life(native_instance(), (u32)scene_kind)) {
          printf("mp: test life %d\n", scene_kind);
          test_scene = 0;
        }
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
          scene_kind >= 6 && scene_kind <= 8) {
        if (w2c_spyro_native_mp_test_flight(native_instance(), (u32)scene_kind)) {
          printf("mp: test flight %d\n", scene_kind);
          if (scene_arg > 0 && scene_kind == 6) {
            scene_arg--; /* take ARG more, one a frame */
          } else {
            test_scene = 0;
          }
        }
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
          (scene_kind == 4 || scene_kind == 5)) {
        int done = (int)w2c_spyro_native_mp_test_pause(native_instance(),
                                                       (u32)(scene_kind == 4));

        if (done) {
          printf("mp: test pause %s\n", scene_kind == 4 ? "open" : "close");
          test_scene = 0;
        }
      } else if (test_scene > 0 && native_frames_run() >= test_scene &&
                 gs == GS_GAMEPLAY) {
        printf("mp: test scene %d (%d): %d\n", scene_kind, scene_arg,
               (int)w2c_spyro_native_mp_test_scene(native_instance(),
                                                   (u32)scene_kind,
                                                   (u32)scene_arg));
        test_scene = 0;
      }
    }

    test_dump(gs);
    bot_frame(gs);
    if (gs == GS_TITLE && adopted) {
      adopted = 0; /* a new game or another save: start sharing again */
      printf("mp: back on the title screen\n");
    }
    if (mode == MODE_HOST) {
      host_progress(gs);
    } else {
      client_progress(gs);
    }
    travel(gs);
    actors_frame(gs);
    flight_frame(gs);
    kills_frame(gs);
    {
      static int eggs = -1;
      int now_eggs = read_int(ADDR_TOTAL_EGGS);

      if (eggs >= 0 && now_eggs != eggs) {
        printf("mp: eggs recovered: %d\n", now_eggs);
      }
      eggs = now_eggs;
    }
  }
  if (my_id >= 0) {
    read_local(&players[my_id]);
    players[my_id].last_ms = now;
    if (++frame_count % MP_SEND_EVERY == 0 &&
        (n = build_state(buf, my_id, ++my_seq, &players[my_id])) > 0) {
      if (mode == MODE_HOST) {
        for (int i = 1; i < MP_MAX_PLAYERS; i++) {
          if (players[i].used) {
            send_to(&players[i].addr, buf, n);
          }
        }
      } else {
        send_to(&host_addr, buf, n);
      }
    }
  }
  voice_frame(); /* after the state: the dragons are where they are now */
}

void mp_shutdown(void) {
  unsigned char buf[16];
  int o;

  if (mode == MODE_OFF) {
    return;
  }
  if (my_id >= 0) {
    o = put_header(buf, PK_BYE);
    buf[o++] = (unsigned char)my_id;
    if (mode == MODE_HOST) {
      for (int i = 1; i < MP_MAX_PLAYERS; i++) {
        if (players[i].used) {
          send_to(&players[i].addr, buf, o);
        }
      }
    } else {
      send_to(&host_addr, buf, o);
    }
  }
  sim_flush(1); /* the goodbye goes now */
  mp_close(sock);
  sock = MP_BAD_SOCKET;
  mode = MODE_OFF;
#ifdef _WIN32
  WSACleanup();
#endif
}

int mp_remote_block(int slot, void *dst) {
  const Player *p;

  if (mode == MODE_OFF || slot < 0 || slot >= MP_MAX_PLAYERS ||
      slot == my_id || my_id < 0) {
    return 0;
  }
  p = &players[slot];
  if (!p->used || !p->have_state || now_ms() - p->last_ms > MP_STALE_MS ||
      (p->gamestate != GS_GAMEPLAY && !is_away(p->gamestate)) ||
      p->level != read_int(ADDR_LEVEL)) {
    return 0;
  }
  memcpy(dst, p->block, MP_SPYRO_BLOCK);
  if (is_away(p->gamestate)) {
    /* It stands where it was, its breath out. */
    memset((unsigned char *)dst + MP_SPYRO_BLOCK, 0, MP_FLAME_BYTES);
    return 2;
  }
  memcpy((unsigned char *)dst + MP_SPYRO_BLOCK, p->flame, MP_FLAME_BYTES);
  return 1;
}

void mp_sound_out(uint32_t ev) {
  Player *p;

  if (mode == MODE_OFF || my_id < 0) {
    return;
  }
  p = &players[my_id];
  if (p->snd_n == MP_SND_RING) {
    p->snd_n--;
  }
  memmove(p->snd_seq + 1, p->snd_seq, sizeof(p->snd_seq[0]) * (size_t)p->snd_n);
  memmove(p->snd_ev + 1, p->snd_ev, sizeof(p->snd_ev[0]) * (size_t)p->snd_n);
  memmove(p->snd_frame + 1, p->snd_frame,
          sizeof(p->snd_frame[0]) * (size_t)p->snd_n);
  if (++p->snd_head == 0) {
    p->snd_head = 1;
  }
  p->snd_seq[0] = p->snd_head;
  p->snd_ev[0] = ev;
  p->snd_frame[0] = (uint32_t)frame_count;
  p->snd_n++;
}

int mp_sound_in(int slot, uint32_t *out, int max) {
  Player *p;
  int n = 0;
  uint64_t now;

  if (mode == MODE_OFF || slot < 0 || slot >= MP_MAX_PLAYERS ||
      slot == my_id || my_id < 0) {
    return 0;
  }
  p = &players[slot];
  now = now_ms();
  for (int k = 0; k < p->snd_q_n; k++) {
    if (now - p->snd_q_ms[k] <= MP_SND_MAX_AGE_MS && n < max) {
      out[n++] = p->snd_q[k];
    }
  }
  p->snd_q_n = 0;
  return n;
}

void mp_set_tag(int slot, int x, int y, int depth) {
  if (slot < 0 || slot >= MP_MAX_PLAYERS) {
    return;
  }
  tags[slot].frame = depth > 0 ? native_frames_run() : 0;
  tags[slot].x = x;
  tags[slot].y = y;
}

int mp_tags(MpTag *out, int max) {
  int k = 0, now = native_frames_run();

  for (int i = 0; i < MP_MAX_PLAYERS && k < max; i++) {
    /* The game draws every other VSync or so: a tag lasts a few. */
    if (mode == MODE_OFF || !players[i].used || tags[i].frame == 0 ||
        now - tags[i].frame > 4) {
      continue;
    }
    out[k].slot = i;
    memcpy(out[k].name, players[i].name, MP_NAME_LEN);
    out[k].x = tags[i].x;
    out[k].y = tags[i].y;
    k++;
  }
  return k;
}

int mp_join_level(void) {
  if (mode != MODE_JOIN || my_id < 0 || !have_auth || !valid_level(group_level)) {
    return 0;
  }
  return group_level;
}

int mp_status_error(void) {
  if (mode == MODE_HOST) {
    return refused_note_ms != 0 && now_ms() - refused_note_ms < 15000;
  }
  return mode == MODE_JOIN &&
         (version_refused || (full_refused && my_id < 0) ||
          (my_id < 0 && join_since_ms != 0 &&
           now_ms() - join_since_ms > MP_NO_ANSWER_MS));
}

int mp_others(void) {
  for (int i = 0; mode != MODE_OFF && my_id >= 0 && i < MP_MAX_PLAYERS; i++) {
    if (i != my_id && players[i].used && !players[i].bot) {
      return 1;
    }
  }
  return 0;
}

int mp_alone(void) {
  for (int i = 1; i < MP_MAX_PLAYERS; i++) {
    if (players[i].used) {
      return 0; /* a bot is company enough for the player list */
    }
  }
  return mode == MODE_HOST;
}

const char *mp_status(void) {
  int n = 0;

  for (int i = 0; i < MP_MAX_PLAYERS; i++) {
    n += players[i].used;
  }
  if (mode == MODE_HOST) {
    if (mp_status_error()) {
      snprintf(status, sizeof(status), "%s", refused_note);
    } else {
      snprintf(status, sizeof(status), "Hosting - %d player%s", n,
               n == 1 ? "" : "s");
    }
  } else if (mode == MODE_JOIN) {
    if (version_refused) {
      snprintf(status, sizeof(status),
               "Different game version than the host: can't join");
    } else if (full_refused && my_id < 0) {
      snprintf(status, sizeof(status), "Game is full");
    } else if (my_id < 0 && join_since_ms != 0 &&
               now_ms() - join_since_ms > MP_NO_ANSWER_MS) {
      snprintf(status, sizeof(status),
               "No answer from %s:%d (address, port, or game version?)",
               inet_ntoa(host_addr.sin_addr), ntohs(host_addr.sin_port));
    } else if (my_id < 0) {
      snprintf(status, sizeof(status), "Connecting to %s:%d...",
               inet_ntoa(host_addr.sin_addr), ntohs(host_addr.sin_port));
    } else if (!have_auth) {
      snprintf(status, sizeof(status), "Waiting for the host to start...");
    } else {
      snprintf(status, sizeof(status), "Online - %d player%s", n,
               n == 1 ? "" : "s");
    }
  }
  return status;
}

int mp_living_others(void) {
  int n = 0, level = read_int(ADDR_LEVEL);
  uint64_t now = now_ms();

  if (mode == MODE_OFF || my_id < 0) {
    return -1;
  }
  for (int i = 0; i < MP_MAX_PLAYERS; i++) {
    const Player *p = &players[i];

    if (i == my_id || !p->used || !p->have_state || p->bot ||
        now - p->last_ms > MP_STALE_MS || p->level != level ||
        p->gamestate == MP_GS_DEAD || p->gamestate == GS_GAME_OVER ||
        p->gamestate == GS_TITLE) {
      continue;
    }
    n++;
  }
  return n;
}

int mp_playing_others(void) {
  int n = 0, level = read_int(ADDR_LEVEL);

  for (int i = 0; mode != MODE_OFF && my_id >= 0 && i < MP_MAX_PLAYERS; i++) {
    const Player *p = &players[i];

    n += i != my_id && p->used && p->have_state && p->level == level &&
         p->gamestate == GS_GAMEPLAY && now_ms() - p->last_ms <= MP_STALE_MS;
  }
  return n;
}

int mp_players(MpPlayerInfo *out, int max) {
  int k = 0;
  uint64_t now = now_ms();

  for (int i = 0; i < MP_MAX_PLAYERS && k < max; i++) {
    const Player *p = &players[i];

    if (!p->used || !p->have_state) {
      continue;
    }
    out[k].slot = i;
    memcpy(out[k].name, p->name, MP_NAME_LEN);
    out[k].local = i == my_id;
    out[k].host = i == 0;
    out[k].level = p->level;
    out[k].gamestate = p->gamestate;
    out[k].health = p->health;
    out[k].lives = p->lives;
    out[k].ping_ms = i == 0 ? 0 : p->ping == MP_PING_NONE ? -1 : p->ping;
    out[k].age_ms = i == my_id ? 0 : (int)(now - p->last_ms);
    k++;
  }
  return k;
}
