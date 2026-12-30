/* src/native/game/mp/fight_test.c — test hook: a player that fights a boss.
 *
 * SPYROMP_TEST_FIGHT=frame:role:period (src/native/host/mp_net.c) calls
 * native_mp_test_fight each VSync from FRAME on, in Toasty's, Doctor Shemp's,
 * Blowhard's, Metalhead's and Gnasty Gnorc's levels. It holds the dragon where the fight needs it and
 * raises the hit bits its flame or charge would, every PERIOD VSyncs; the
 * game's own rules then decide whether the hit counts. ROLE 1 fights, 2 only
 * stays where it is, 3 stays near the boss without hitting it. */

#include "actor_modes.h"
#include "actor_states.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "level_id.h"
#include "sparx.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_hit_out") void host_mp_hit_out(int idx, int bits);
MP_HOST("mp_claim") void host_mp_claim(int idx);
int MpIsBoss(const Actor *a); /* boss.c */
int printf(const char *fmt, ...);

/* Words and boxes of the bosses' state blocks (level_update_actors.h
   GuardState and ShempState, level_actor_states.h MetalheadState, Level33's GnastyState). */
#define ST_INT(a, off) (*(int *)((char *)(a)->state + (off)))
#define GUARD_STAGE 0x10
#define SHEMP_PHASE 0x1C
#define METALHEAD_PHASE 0x00
#define BLOWHARD_PHASE 0x44
#define GNASTY_PHASE 0x5C
#define GNASTY_DOOR_BOX 0x88
#define GNASTY_KEY2 0xBC
#define VORTEX_BOX 0x08
#define VORTEX_KEY 0x24
#define VORTEX_TARGET 0x28
#define SPY_YAW (*(unsigned char *)0x80078a66)

static int Alive(const Actor *a) {
  return a < g_pActorPoolDynBase && a->mode < ACTOR_MODE_DORMANT;
}

static Actor *Find(int type, int skip_mode) {
  Actor *a;

  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (a->type == type && Alive(a) && a->state != 0 && a->mode != skip_mode) {
      return a;
    }
  }
  return 0;
}

/* On the ground at DX, DY from POS, or at the angle nearest to that where the
   ground is about as high as POS (not over a drop or in the water around). */
static void Stand(const int *pos, int dx, int dy, int dz) {
  static const signed char turn[8][2] = {{1, 0}, {0, 1},  {-1, 0}, {0, -1},
                                         {1, 1}, {-1, 1}, {-1, -1}, {1, -1}};
  int d = dx != 0 ? dx : dy, k, p[3];

  if (d == 0) {
    k = g_anSpyroWorldPos[0] - pos[0];
    if (k > 0x40 || k < -0x40 || g_anSpyroWorldPos[1] - pos[1] > 0x40 ||
        g_anSpyroWorldPos[1] - pos[1] < -0x40) {
      g_anSpyroWorldPos[0] = pos[0];
      g_anSpyroWorldPos[1] = pos[1];
      p[0] = pos[0];
      p[1] = pos[1];
      p[2] = pos[2] + 0x400;
      k = FindGroundHeightBelow(p, 0x1000);
      g_anSpyroWorldPos[2] = (k != 0 ? k : pos[2]) + 0x180;
    }
    return;
  }
  for (k = 0; k < 8; k++) {
    int h;

    p[0] = pos[0] + d * turn[k][0];
    p[1] = pos[1] + d * turn[k][1];
    p[2] = pos[2] + 0x400;
    h = FindGroundHeightBelow(p, 0x1000);
    if (h != 0 && h > pos[2] - 0x400) {
      g_anSpyroWorldPos[0] = p[0];
      g_anSpyroWorldPos[1] = p[1];
      g_anSpyroWorldPos[2] = h + 0x166;
      return;
    }
  }
  g_anSpyroWorldPos[0] = pos[0] + dx;
  g_anSpyroWorldPos[1] = pos[1] + dy;
  g_anSpyroWorldPos[2] = pos[2] + dz;
}

static void Face(const Actor *a) {
  SPY_YAW = (unsigned char)ArcTan2(a->posX - g_anSpyroWorldPos[0],
                                   a->posY - g_anSpyroWorldPos[1], ATAN_ANGLE8);
}

static void Hit(Actor *a, int bits) {
  int idx = a - g_pActorListBase;

  a->flags |= bits;
  host_mp_hit_out(idx, bits);
  if (MpIsBoss(a)) {
    host_mp_claim(idx);
  }
}

/* The first actor of pickup group GROUP still there. */
static Actor *GroupActor(int group, int *left) {
  unsigned short *p;
  Actor *first = 0;

  *left = 0;
  if (group >= g_nLevelPickupTableCount) {
    return 0;
  }
  p = g_pLevelPickupTableEntries[group];
  do {
    Actor *a = &g_pActorListBase[*p & 0x7FFF];

    if (Alive(a)) {
      ++*left;
      if (first == 0) {
        first = a;
      }
    }
  } while ((short)*p++ >= 0);
  return first;
}

static void FightToasty(int role, int hit) {
  Actor *g = Find(ACTOR_TYPE_ALARM_POST_GUARD, APGUARD_HANDED_OFF), *t;
  int left;

  /* The visible one: the partner waits hidden until the hand-off. */
  if (g != 0 && g->cullRadius == ACTOR_CULL_HIDDEN) {
    Actor *o = g + 1;

    for (; o < g_pActorPoolDynBase && o->mode != ACTOR_MODE_END; o++) {
      if (o->type == ACTOR_TYPE_ALARM_POST_GUARD && Alive(o) &&
          o->cullRadius != ACTOR_CULL_HIDDEN && o->mode != APGUARD_HANDED_OFF) {
        g = o;
        break;
      }
    }
  }
  if (g == 0) {
    return;
  }
  Stand(&g->posX, role == 1 ? 0x500 : -0x900, 0, 0x100);
  Face(g);
  if (role != 1 || !hit) {
    return;
  }
  t = GroupActor(ST_INT(g, GUARD_STAGE), &left);
  if (g->mode == APGUARD_HOLD && t != 0) {
    Hit(t, ACTOR_HIT_FLAME);
  } else if (g->mode == APGUARD_WATCH || g->mode == APGUARD_SHOVE) {
    Hit(g, ACTOR_HIT_FLAME);
  }
}

/* In front of him, staying there while he attacks, and behind him for each
   hit. */
#define SHEMP_BEHIND_FRAMES 8
static void FightShemp(int role, int hit) {
  static int behind;
  Actor *b = Find(ACTOR_TYPE_DOCTOR_SHEMP, -1);
  int ang, d, p[3], h;

  if (b == 0) {
    return;
  }
  if (role == 1 && hit && b->mode < SHEMP_STUNNED) {
    behind = SHEMP_BEHIND_FRAMES;
  }
  if (behind == 0 && b->mode != SHEMP_IDLE && b->mode != SHEMP_RETREAT &&
      ApproxDist2D(&b->posX, g_anSpyroWorldPos) < 0x1400) {
    return;
  }
  ang = b->rotZ + (behind > 0 ? 0x80 : role == 1 ? 0 : 0x20);
  d = behind > 0 ? 0x500 : 0x900;
  p[0] = b->posX + ((g_anCosineLut[ang & 0xFF] * (d >> 4)) >> 8);
  p[1] = b->posY + ((g_anSineLut[ang & 0xFF] * (d >> 4)) >> 8);
  p[2] = b->posZ + 0x400;
  h = FindGroundHeightBelow(p, 0x1000);
  g_anSpyroWorldPos[0] = p[0];
  g_anSpyroWorldPos[1] = p[1];
  g_anSpyroWorldPos[2] =
      h != 0 && h > b->posZ - 0x800 ? h + 0x180 : b->posZ + 0x100;
  Face(b);
  if (behind > 0 && --behind == SHEMP_BEHIND_FRAMES / 2 &&
      b->mode < SHEMP_STUNNED) {
    Hit(b, ACTOR_HIT_FLAME);
  }
}

/* Where the gems on the ground are, and the ones the boss still holds. */
static void LogGems(void) {
  Actor *a;

  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (a->type == ACTOR_TYPE_GEM_HOLDER) {
      printf(" | holder %d mode %d at %d %d %d", (int)(a - g_pActorListBase),
             a->mode, a->posX, a->posY, a->posZ);
    }
  }
  for (a = g_pActorPoolDynBase; a->mode != ACTOR_MODE_END; a++) {
    if (a->mode < ACTOR_MODE_DORMANT && a->type >= ACTOR_TYPE_GEM_1 &&
        a->type <= ACTOR_TYPE_GEM_25) {
      printf(" | gem of %d at %d %d %d", a->poolIndex, a->posX, a->posY,
             a->posZ);
    }
  }
}

/* Near enough to wake him, in his sight. */
static void FightBlowhard(int role, int hit) {
  Actor *b = Find(ACTOR_TYPE_BLOWHARD, -1);

  if (b == 0) {
    return;
  }
  Stand(&b->posX, role == 1 ? 0x1200 : -0x1200, 0, 0x200);
  Face(b);
  if (role == 1 && hit &&
      (b->mode == BLOWHARD_P1_HOVER || b->mode == BLOWHARD_P1_DROP_RIDER ||
       (b->mode >= BLOWHARD_P2_PATROL && b->mode <= BLOWHARD_P2_WAIT) ||
       (b->mode >= BLOWHARD_P3_PATROL && b->mode <= BLOWHARD_P3_WAIT))) {
    Hit(b, ACTOR_HIT_FLAME);
  }
}

static void FightMetalhead(int role, int hit) {
  Actor *m = Find(ACTOR_TYPE_METALHEAD, -1), *t;
  int left;

  if (m == 0) {
    return;
  }
  t = GroupActor(ST_INT(m, METALHEAD_PHASE) + 2, &left);
  Stand(&m->posX, role == 1 ? 0x1800 : -0x1800, 0, 0x300);
  Face(m);
  if (role == 1 && hit && t != 0 && m->mode <= METALHEAD_LOB) {
    Hit(t, ACTOR_HIT_CHARGE);
  }
}

static void FightGnasty(int role, int hit) {
  Actor *g = Find(ACTOR_TYPE_GNASTY_GNORC, -1), *p;
  int phase, side = role == 1 ? 1 : -1;

  if (g == 0) {
    return;
  }
  phase = ST_INT(g, GNASTY_PHASE);
  if (phase < GNASTY_PHASE_MAIN) {
    /* The thieves one by one (the second shows once the first one's door
       is open), and the lock each one's key opens. */
    for (p = g_pActorListBase;
         p < g_pActorPoolDynBase && p->mode != ACTOR_MODE_END; p++) {
      if (role == 1 && p->type == ACTOR_TYPE_LOOT_VORTEX && Alive(p)) {
        Actor *key = &g_pActorListBase[ST_INT(p, VORTEX_KEY)];

        if (p->subMode == LVORTEX_SUB_SHUT && !Alive(key)) {
          Stand(&p->posX, 0, 0, 0);
          return;
        }
        if (p->subMode == LVORTEX_SUB_OPENED && g != 0 &&
            ST_INT(g, GNASTY_KEY2) != p - g_pActorListBase) {
          Stand(&ST_INT(p, VORTEX_BOX), 0, 0, 0);
          Face(&g_pActorListBase[ST_INT(p, VORTEX_TARGET)]);
          return;
        }
        if (p->subMode == LVORTEX_SUB_RIDING) {
          return;
        }
      }
    }
    for (p = g_pActorListBase;
         p < g_pActorPoolDynBase && p->mode != ACTOR_MODE_END; p++) {
      if (p->type == ACTOR_TYPE_LANE_PATROLLER && Alive(p) &&
          p->cullRadius != ACTOR_CULL_HIDDEN) {
        Stand(&p->posX, side * 0x400, 0, 0x100);
        if (role == 1 && hit && p->mode != LANEPAT_KNOCKED) {
          Hit(p, ACTOR_HIT_FLAME);
        }
        return;
      }
    }
    Stand(&g->posX, side * 0x1000, 0, 0x100);
    Face(g);
    return;
  }
  if (g->mode == GNASTY_AT_DOOR && role == 1) {
    Stand(&ST_INT(g, GNASTY_DOOR_BOX), 0, 0, 0x100);
    return;
  }
  Stand(&g->posX, side * 0x500, 0, 0x100);
  Face(g);
  if (role == 1 && hit && g->mode != GNASTY_FLAMED &&
      phase < GNASTY_PHASE_BEATEN) {
    Hit(g, ACTOR_HIT_FLAME);
  }
}

/* Any other level: from one enemy to the next, a few seconds each; ROLE 1
   flames it at last, 3 only stands there. */
int MpIsMob(int type); /* mobs.c */
static void FightTour(int role, int hit, int frame) {
  static int at = -1, since;
  int n = g_pActorPoolDynBase - g_pActorListBase, k;
  Actor *a = at >= 0 && at < n ? &g_pActorListBase[at] : 0;

  if (a == 0 || !Alive(a) || !MpIsMob(a->type) || frame - since > 300) {
    int from = at >= 0 ? at + 1 : role == 1 ? 0 : n / 2;

    for (k = 0; k < n; k++) {
      a = &g_pActorListBase[(from + k) % n];
      if (Alive(a) && MpIsMob(a->type) && a->cullRadius != ACTOR_CULL_HIDDEN) {
        break;
      }
    }
    if (k == n) {
      return;
    }
    at = a - g_pActorListBase;
    since = frame;
    Stand(&a->posX, 0x700, 0, 0x100);
  }
  if (ApproxDist2D(&a->posX, g_anSpyroWorldPos) > 0x1800) {
    Stand(&a->posX, 0x700, 0, 0x100);
  }
  Face(a);
  if (role == 1 && hit && frame - since > 200) {
    Hit(a, ACTOR_HIT_FLAME);
  }
}

static int Hash(int h, int v) { return h * 31 + v; }

__attribute__((export_name("native_mp_test_fight"))) int
native_mp_test_fight(int role, int hit, int frame) {
  static int last;
  static int last_frame;
  int left[4], k, h, chunks = 0;
  Actor *a;

  if (g_nGamestate == GS_GAMEPLAY) {
    g_nSparxHealth = SPARX_GOLD;
    if (role != 2) {
      if (g_nActiveLevelId == LEVEL_TOASTY) {
        FightToasty(role, hit);
      } else if (g_nActiveLevelId == LEVEL_DOCTOR_SHEMP) {
        FightShemp(role, hit);
      } else if (g_nActiveLevelId == LEVEL_BLOWHARD) {
        FightBlowhard(role, hit);
      } else if (g_nActiveLevelId == LEVEL_METALHEAD) {
        FightMetalhead(role, hit);
      } else if (g_nActiveLevelId == LEVEL_GNASTY_GNORC) {
        FightGnasty(role, hit);
      } else {
        FightTour(role, hit, frame);
      }
    }
  }
  if (g_nGamestate != GS_GAMEPLAY && g_nGamestate != GS_RESPAWN) {
    return 0; /* a scene may have the level's memory */
  }
  /* What this game has of the fight, whenever it changes. */
  h = Hash(g_nGamestate, g_bLevelBossDefeated);
  for (k = 0; k < 4; k++) {
    GroupActor(k, &left[k]);
    h = Hash(h, left[k]);
  }
  for (k = 0; k < 8; k++) {
    int s = GetWorldChunkAnimState(k);

    chunks |= ((s >> 8) & 0xF) << (4 * k);
  }
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (MpIsBoss(a)) {
      h = Hash(h, a->mode | a->cullRadius << 8);
    }
  }
  h = Hash(h, g_nCinematicActive * 2 + g_nSpyroDrawSuppressed);
  if (h == last && frame - last_frame < 300) {
    return 0;
  }
  last = h;
  last_frame = frame;
  printf("mp: fight: %d gs %d beaten %d groups %d %d %d %d chunks %08x cine %d "
         "hid %d fade %d me %d %d %d",
         frame, g_nGamestate, g_bLevelBossDefeated, left[0], left[1], left[2],
         left[3], chunks, g_nCinematicActive, g_nSpyroDrawSuppressed,
         g_nScreenFadeLevel, g_anSpyroWorldPos[0], g_anSpyroWorldPos[1],
         g_anSpyroWorldPos[2]);
  for (a = g_pActorListBase; a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       a++) {
    if (MpIsBoss(a)) {
      int phase = a->mode >= ACTOR_MODE_DORMANT ? -1
                  : g_nActiveLevelId == LEVEL_TOASTY ? ST_INT(a, GUARD_STAGE)
                  : g_nActiveLevelId == LEVEL_DOCTOR_SHEMP
                      ? ST_INT(a, SHEMP_PHASE)
                  : g_nActiveLevelId == LEVEL_BLOWHARD
                      ? ST_INT(a, BLOWHARD_PHASE)
                  : g_nActiveLevelId == LEVEL_METALHEAD
                      ? ST_INT(a, METALHEAD_PHASE)
                      : ST_INT(a, GNASTY_PHASE);

      printf(" | boss %d mode %d phase %d cull %d at %d %d %d",
             (int)(a - g_pActorListBase), a->mode, phase, a->cullRadius, a->posX,
             a->posY, a->posZ);
    }
  }
  if (g_nActiveLevelId == LEVEL_TOASTY || g_nActiveLevelId == LEVEL_DOCTOR_SHEMP ||
      g_nActiveLevelId == LEVEL_BLOWHARD) {
    LogGems();
  }
  printf(" end %d\n", frame);
  return 1;
}
