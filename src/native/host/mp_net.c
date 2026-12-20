/* src/native/host/mp_net.c — online co-op transport (mp_net.h).
 *
 * UDP, star-shaped: clients talk only to the host, which relays. Packets
 * (little-endian):
 *
 *   header   "SPMP", version u8, type u8
 *   HELLO    c->h  name[24]                       until WELCOME arrives
 *   WELCOME  h->c  id u8                          answer to every HELLO
 *   FULL     h->c  -                              no free slot
 *   STATE    both  id u8, seq u32, level i16, gamestate u8, health u8,
 *                  lives u8, name[24], len u16, block (zero-run coded)
 *   BYE      both  id u8                          leaving
 *
 * Player 0 is the host. A peer silent for MP_TIMEOUT_MS is dropped. This
 * file keeps winsock away from PsyZ's headers, whose u_long it redefines. */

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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "mp_net.h"
#include "native_host.h"

#define MP_VERSION 1
#define MP_TIMEOUT_MS 5000
#define MP_STALE_MS 1000 /* a remote dragon older than this is not drawn */
#define MP_HELLO_MS 500
#define MP_SEND_EVERY 2 /* VSyncs between state packets: ~30 a second */
#define MP_PACKET_MAX 1400

/* The game's globals (include/globals.h, config/symbol_addrs.txt). */
#define ADDR_SPYRO_BLOCK 0x80078a58u
#define ADDR_GAMESTATE 0x800757d8u
#define ADDR_LEVEL 0x8007596cu
#define ADDR_SPARX_HEALTH 0x80078bbcu
#define ADDR_EXTRA_LIVES 0x8007582cu

enum { PK_HELLO = 1, PK_WELCOME, PK_FULL, PK_STATE, PK_BYE };
enum { MODE_OFF, MODE_HOST, MODE_JOIN };

typedef struct Player {
  int used;
  struct sockaddr_in addr; /* host only: where the client is */
  uint64_t last_ms;        /* last packet from it */
  uint32_t seq;            /* last state's sequence number */
  int have_state;
  char name[MP_NAME_LEN];
  int level, gamestate, health, lives;
  unsigned char block[MP_SPYRO_BLOCK];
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
static Player players[MP_MAX_PLAYERS];
static char status[128];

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

static void send_to(const struct sockaddr_in *to, const unsigned char *buf,
                    int len) {
  sendto(sock, (const char *)buf, len, 0, (const struct sockaddr *)to,
         (int)sizeof(*to));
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
  buf[o++] = (unsigned char)p->gamestate;
  buf[o++] = (unsigned char)p->health;
  buf[o++] = (unsigned char)(p->lives < 0 ? 0 : p->lives > 255 ? 255 : p->lives);
  memcpy(buf + o, p->name, MP_NAME_LEN);
  o += MP_NAME_LEN;
  n = rle_encode(p->block, MP_SPYRO_BLOCK, buf + o + 2,
                 MP_PACKET_MAX - o - 2);
  if (n < 0) {
    return -1;
  }
  {
    uint16_t len = (uint16_t)n;

    memcpy(buf + o, &len, 2);
  }
  return o + 2 + n;
}

/* Parses a STATE into *P; the sender's id, or -1 if malformed. */
static int parse_state(const unsigned char *buf, int len, Player *p,
                       uint32_t *seq) {
  int o = 6, id;
  int16_t level;
  uint16_t blen;

  if (len < o + 1 + 4 + 2 + 3 + MP_NAME_LEN + 2) {
    return -1;
  }
  id = buf[o++];
  memcpy(seq, buf + o, 4);
  o += 4;
  memcpy(&level, buf + o, 2);
  o += 2;
  p->level = level;
  p->gamestate = buf[o++];
  p->health = buf[o++];
  p->lives = buf[o++];
  {
    char raw[MP_NAME_LEN + 1];

    memcpy(raw, buf + o, MP_NAME_LEN);
    raw[MP_NAME_LEN] = '\0';
    set_name(p->name, raw);
  }
  o += MP_NAME_LEN;
  memcpy(&blen, buf + o, 2);
  o += 2;
  if (id >= MP_MAX_PLAYERS || o + blen != len ||
      !rle_decode(buf + o, blen, p->block, MP_SPYRO_BLOCK)) {
    return -1;
  }
  return id;
}

/* Takes the parsed state into slot ID, unless it is older than what is
   there (UDP may reorder). */
static void store_state(int id, const Player *in, uint32_t seq) {
  Player *p = &players[id];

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
  p->health = in->health;
  p->lives = in->lives;
  memcpy(p->block, in->block, MP_SPYRO_BLOCK);
}

static void read_local(Player *p) {
  p->used = 1;
  p->have_state = 1;
  memcpy(p->name, my_name, MP_NAME_LEN);
  p->level = read_int(ADDR_LEVEL);
  p->gamestate = read_int(ADDR_GAMESTATE);
  p->health = read_int(ADDR_SPARX_HEALTH);
  p->lives = read_int(ADDR_EXTRA_LIVES);
  memcpy(p->block, psx(ADDR_SPYRO_BLOCK), MP_SPYRO_BLOCK);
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
  case PK_BYE:
    if (id >= 0) {
      printf("mp: %s left\n", players[id].name);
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
  case PK_BYE:
    if (len >= 7 && buf[6] < MP_MAX_PLAYERS) {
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

void mp_frame(void) {
  unsigned char buf[MP_PACKET_MAX];
  struct sockaddr_in from;
  uint64_t now;
  int n;

  if (mode == MODE_OFF) {
    return;
  }
  for (;;) {
    socklen_t fl = sizeof(from);

    n = (int)recvfrom(sock, (char *)buf, sizeof(buf), 0,
                      (struct sockaddr *)&from, &fl);
    if (n <= 0) {
      break;
    }
    if (n < 6 || memcmp(buf, "SPMP", 4) != 0 || buf[4] != MP_VERSION) {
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
        players[i].used = 0;
        players[i].have_state = 0;
      }
    }
  } else {
    if (my_id >= 0 && now - host_last_ms > MP_TIMEOUT_MS) {
      printf("mp: lost the host\n");
      my_id = -1;
      memset(players, 0, sizeof(players));
    }
    if (my_id < 0 && now - last_hello_ms >= MP_HELLO_MS) {
      int o = put_header(buf, PK_HELLO);

      memcpy(buf + o, my_name, MP_NAME_LEN);
      send_to(&host_addr, buf, o + MP_NAME_LEN);
      last_hello_ms = now;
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
      p->gamestate != 0 /* GS_GAMEPLAY */ ||
      p->level != read_int(ADDR_LEVEL)) {
    return 0;
  }
  memcpy(dst, p->block, MP_SPYRO_BLOCK);
  return 1;
}

const char *mp_status(void) {
  int n = 0;

  for (int i = 0; i < MP_MAX_PLAYERS; i++) {
    n += players[i].used;
  }
  if (mode == MODE_HOST) {
    snprintf(status, sizeof(status), "Hosting - %d player%s", n,
             n == 1 ? "" : "s");
  } else if (mode == MODE_JOIN) {
    if (full_refused && my_id < 0) {
      snprintf(status, sizeof(status), "Game is full");
    } else if (my_id < 0) {
      snprintf(status, sizeof(status), "Connecting to %s:%d...",
               inet_ntoa(host_addr.sin_addr), ntohs(host_addr.sin_port));
    } else {
      snprintf(status, sizeof(status), "Online - %d player%s", n,
               n == 1 ? "" : "s");
    }
  }
  return status;
}

int mp_players(MpPlayerInfo *out, int max) {
  int k = 0;
  uint64_t now = now_ms();

  for (int i = 0; i < MP_MAX_PLAYERS && k < max; i++) {
    const Player *p = &players[i];

    if (!p->used || !p->have_state) {
      continue;
    }
    memcpy(out[k].name, p->name, MP_NAME_LEN);
    out[k].local = i == my_id;
    out[k].host = i == 0;
    out[k].level = p->level;
    out[k].gamestate = p->gamestate;
    out[k].health = p->health;
    out[k].lives = p->lives;
    out[k].age_ms = i == my_id ? 0 : (int)(now - p->last_ms);
    k++;
  }
  return k;
}
