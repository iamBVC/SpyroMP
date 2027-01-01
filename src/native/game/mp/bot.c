/* src/native/game/mp/bot.c — multiplayer: a player that plays by itself.
 *
 * spyro --bot joins a game as a companion (StartBot.bat). Each VSync the host
 * side (mp_net.c) asks native_mp_bot for the buttons and the left stick it
 * holds, and the game does the rest as for any player. It
 *   - follows the leader (the player who hosts) the way the leader went, by a
 *     trail of the places it stood at, jumping and gliding where it did, and
 *     is put next to it when it is lost or stuck;
 *   - attacks the enemies near them both, with the flame, then with a charge;
 *   - when hurt, hunts the animals that leave a butterfly, and runs to it.
 * In a flight level it has nothing to follow on foot: it is carried along
 * the leader's path, and never ends the run.
 *
 * What is one player's to start for everyone is left to the people: a bot
 * frees no dragons, talks to nobody, takes no keys and leaves no level
 * (MpBotIgnores; portals in triggers.c; travel() in mp_net.c). It is not one
 * of the living either (mp_living_others), and never runs out of lives. */

#include "actor_modes.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "pad_buttons.h"
#include "sparx.h"
#include "spyro_state.h"
#include "vecmath.h"

#define MP_HOST(name) __attribute__((import_module("host"), import_name(name)))

MP_HOST("mp_bot") int host_mp_bot(void);
MP_HOST("mp_my_id") int host_mp_my_id(void);
MP_HOST("mp_max_players") int host_mp_max_players(void);
MP_HOST("mp_remote_block") int host_mp_remote_block(int slot, void *dst);
int MpIsMob(int type);           /* mobs.c */
int MpIsBoss(const Actor *a);    /* boss.c */

/* What it is doing, for the host side to tell (mp_net.c bot_says). */
enum {
  BOT_ALONE,  /* the leader is not here, or not in play */
  BOT_NEAR,   /* stays by it */
  BOT_FOLLOW,
  BOT_ATTACK, /* ... actor ARG */
  BOT_HUNT,   /* an animal, for its butterfly: actor ARG */
  BOT_EAT,    /* to a butterfly */
  BOT_WARP,   /* was put next to the leader */
  BOT_FLIGHT
};
static int s_doing, s_arg, s_won;

/* World units (Spyro stands 0x164 above the floor). */
#define BOT_STOP 0x700     /* close enough: stands */
#define BOT_START 0xB00    /* follows again */
#define BOT_LEVEL 0x300    /* as high as: on the same floor */
#define BOT_LEASH 0x2400   /* this far from the leader, no fighting */
#define BOT_ENGAGE 0x1C00  /* enemies this near the leader are its business */
#define BOT_CHARGE 0x1800  /* follows at a charge from here */
#define BOT_LOST 0x6000    /* too far to walk */
#define BOT_FLAME_AT 0x4C0 /* flames from here */
#define BOT_CRUMB 0x180    /* between two places of the trail */
#define BOT_REACHED 0x240

/* VSyncs. */
#define BOT_STUCK_JUMP 60
#define BOT_STUCK_WARP 240
#define BOT_LOST_TIME 90
#define BOT_TARGET_TIME (9 * 60)  /* then it is left alone ... */
#define BOT_IGNORE_TIME (20 * 60) /* ... for this long */
#define BOT_FLAMES 3              /* that did nothing: charges */

#define BLOCK_STATE ((0x80078ad0 - 0x80078a58) / 4)
static int s_lead[(0x2A4 + 0x138) / 4]; /* host_mp_remote_block */
#define LEAD_STATE (s_lead[BLOCK_STATE])

typedef struct Crumb {
  int pos[3];
  int air; /* jumping, gliding or falling there */
} Crumb;
#define N_CRUMBS 256
static Crumb s_trail[N_CRUMBS];
static unsigned int s_head, s_tail; /* written, next to reach */
static int s_last[3];               /* the last one written */
static int s_ground[3];             /* where the leader last stood */
static int s_have_ground;

static int s_clock, s_level = -1;
static int s_following;
static int s_target = -1, s_target_at, s_flames, s_flame_at;
static int s_charging, s_charge_at;
static int s_ignore[256]; /* the clock until which an actor is left alone */
static int s_jump_at, s_press_until, s_air_press;
static int s_spot[3], s_spot_at; /* to notice it is stuck */
static int s_lost_at;

/* The pad this VSync. */
static unsigned int s_buttons;
static int s_lx, s_ly;

static int Abs(int v) { return v < 0 ? -v : v; }

static int InAir(int state) {
  return state == SPYRO_ST_JUMP || state == SPYRO_ST_FALL ||
         state == SPYRO_ST_GLIDE || state == SPYRO_ST_GLIDE_SLOW ||
         state == SPYRO_ST_GLIDE_DROP || state == SPYRO_ST_LIFT ||
         state == SPYRO_ST_CHARGE_AIR || state == SPYRO_ST_SUPERCHARGE_AIR;
}

static int Alive(const Actor *a) { return a->mode < ACTOR_MODE_DORMANT; }

/* Whether the bot leaves actor A alone: it then sees no dragon near
   (MpActorBegin, boss.c). */
int MpBotIgnores(const Actor *a) {
  return host_mp_bot() &&
         (a->type == ACTOR_TYPE_DRAGON_STATUE || a->type == ACTOR_TYPE_KEY ||
          a->type == ACTOR_TYPE_HOME_TALKER || a->type == ACTOR_TYPE_SAVE_HOST ||
          a->type == ACTOR_TYPE_LEVEL_EXIT);
}

/* --- moving --------------------------------------------------------------- */

/* The heading to POS, 0x1000 a turn. */
static int YawTo(const int *pos) {
  return ArcTan2(pos[0] - g_anSpyroWorldPos[0], pos[1] - g_anSpyroWorldPos[1],
                 ATAN_ANGLE12) &
         0xFFF;
}

/* How far off YAW Spyro faces. */
static int OffBy(int yaw) {
  int d = (yaw - g_nSpyroBodyYaw) & 0xFFF;

  return d > 0x800 ? 0x1000 - d : d;
}

/* The left stick, all the way (or MAG of 127) to heading YAW. */
static void Steer(int yaw, int mag) {
  int a = (yaw - g_nCameraEulerYaw) & 0xFFF;

  s_ly = 0x80 - ((LookupCosine(a) * mag) >> 12);
  s_lx = 0x80 - ((LookupSine(a) * mag) >> 12);
  s_lx = s_lx < 0 ? 0 : s_lx > 255 ? 255 : s_lx;
  s_ly = s_ly < 0 ? 0 : s_ly > 255 ? 255 : s_ly;
}

static void Jump(void) {
  if (s_clock - s_jump_at > 40 && !InAir(g_nSpyroState)) {
    s_jump_at = s_clock;
    s_press_until = s_clock + 16; /* held: as high as it goes */
  }
}

/* Floor, and no water or lava, a little way ahead at heading YAW. */
static int SafeAhead(int yaw) {
  int p[3], h, ok, surface = g_nGroundSurfaceType, normal[3];

  CopyVector(normal, g_anCollisionHitNormal);
  p[0] = g_anSpyroWorldPos[0] + ((LookupCosine(yaw) * 0x380) >> 12);
  p[1] = g_anSpyroWorldPos[1] + ((LookupSine(yaw) * 0x380) >> 12);
  p[2] = g_anSpyroWorldPos[2] + 0x300;
  h = FindGroundHeightBelow(p, 0xA00);
  ok = h != 0;
  if (ok && (g_nGroundSurfaceType & TRIGGER_REGION_MASK) < TRIGGER_REGION_NONE &&
      ((unsigned char **)g_pTriggerRegionTable)[g_nGroundSurfaceType &
                                                TRIGGER_REGION_MASK][0] ==
          TRIGGER_HAZARD) {
    ok = 0;
  }
  g_nGroundSurfaceType = surface;
  CopyVector(g_anCollisionHitNormal, normal);
  return ok;
}

/* --- the leader's trail --------------------------------------------------- */

static void ForgetTrail(void) { s_head = s_tail = 0; }

static void DropCrumb(void) {
  Crumb *c;
  int jump = ApproxDist2D(s_last, s_lead);

  if (LEAD_STATE == SPYRO_ST_HAZARD) {
    return;
  }
  if (jump < BOT_CRUMB && Abs(s_last[2] - s_lead[2]) < BOT_CRUMB) {
    return;
  }
  if (jump > 0x1800) {
    ForgetTrail(); /* it respawned, or was carried off */
  }
  c = &s_trail[s_head % N_CRUMBS];
  CopyVector(c->pos, s_lead);
  CopyVector(s_last, s_lead);
  c->air = InAir(LEAD_STATE);
  s_head++;
  if (s_head - s_tail > N_CRUMBS) {
    s_tail = s_head - N_CRUMBS;
  }
}

/* Next to the leader, once it stands somewhere; NOW: where it last stood. */
static void Warp(int now) {
  int d[3];

  if (!s_have_ground ||
      (!now && (InAir(LEAD_STATE) || LEAD_STATE == SPYRO_ST_HAZARD))) {
    return;
  }
  SubtractVector(d, s_ground, g_anSpyroWorldPos);
  CopyVector(g_anSpyroWorldPos, s_ground);
  g_anSpyroWorldPos[2] += 0x20;
  AddVector(g_anCameraPos, g_anCameraPos, d);
  ResetSpyroLinearMotion();
  /* Out of the water, or of whatever it was falling through. */
  g_dwSpyroTriggerEventFlags = 0;
  g_dwSpyroRequestMask = SPYRO_RQ_PENDING | SPYRO_RQ_FORCE_STATE;
  g_nSpyroRequestState = SPYRO_ST_FALL;
  ForgetTrail();
  CopyVector(s_spot, g_anSpyroWorldPos);
  s_spot_at = s_lost_at = s_clock;
  s_following = 0;
  s_target = -1;
  s_doing = BOT_WARP;
}

static void Follow(void) {
  const Crumb *c = 0;
  const int *to = s_lead;
  int yaw, d, dz, air = InAir(g_nSpyroState), lag;
  unsigned int k;

  /* The furthest place of the trail it is at already, and those before it. */
  for (k = s_head; k != s_tail; k--) {
    c = &s_trail[(k - 1) % N_CRUMBS];
    if (ApproxDist2D((int *)c->pos, g_anSpyroWorldPos) < BOT_REACHED &&
        (air || Abs(c->pos[2] - g_anSpyroWorldPos[2]) < BOT_LEVEL)) {
      s_tail = k;
      break;
    }
  }
  c = 0;
  if (s_tail != s_head) {
    c = &s_trail[s_tail % N_CRUMBS];
    to = c->pos;
  }
  yaw = YawTo(to);
  d = ApproxDist2D((int *)to, g_anSpyroWorldPos);
  dz = to[2] - g_anSpyroWorldPos[2];
  lag = ApproxDist2D(s_lead, g_anSpyroWorldPos);
  Steer(yaw, 127);
  if (!air) {
    if ((c != 0 && c->air && dz > 0x80) || (dz > 0x200 && d < 0x600)) {
      Jump();
    } else if (lag > BOT_CHARGE && OffBy(yaw) < 0xC0 && dz < 0x100) {
      s_buttons |= PAD_SQUARE;
    }
  } else if ((g_nSpyroState == SPYRO_ST_JUMP || g_nSpyroState == SPYRO_ST_FALL) &&
             g_anSpyroMotionVec[2] <= 0 && g_nSpyroGlideSpentFlag == 0 &&
             (d > 0x300 || dz > -0x200) &&
             g_anSpyroWorldPos[2] - g_nSpyroGroundHeightZ > 0x400 &&
             s_clock - s_air_press > 12) {
    s_air_press = s_clock; /* glides */
    s_press_until = s_clock + 3;
  }

  /* Getting nowhere? */
  if (ApproxDist2D(s_spot, g_anSpyroWorldPos) > 0x180 ||
      Abs(s_spot[2] - g_anSpyroWorldPos[2]) > 0x300) {
    CopyVector(s_spot, g_anSpyroWorldPos);
    s_spot_at = s_clock;
  } else if (s_clock - s_spot_at > BOT_STUCK_WARP) {
    Warp(0);
  } else if (s_clock - s_spot_at > BOT_STUCK_JUMP) {
    Jump();
  }
}

/* --- fighting ------------------------------------------------------------- */

/* An animal that leaves a butterfly. */
static int IsPrey(const Actor *a) {
  return (a->dropKind & 0x7F) == ACTOR_TYPE_BUTTERFLY && MpIsMob(a->type);
}

static int IsEnemy(const Actor *a) {
  return (MpIsMob(a->type) && !IsPrey(a) && a->type != ACTOR_TYPE_WAR_DRUM &&
          a->type != ACTOR_TYPE_CANNON && a->type != ACTOR_TYPE_HUMMING_BELL) ||
         MpIsBoss(a);
}

static int InReach(const Actor *a) {
  return Alive(a) && a->cullRadius != ACTOR_CULL_HIDDEN &&
         ApproxDist2D((int *)&a->posX, s_lead) < BOT_ENGAGE &&
         Abs(a->posZ - g_anSpyroWorldPos[2]) < 0x600;
}

/* The nearest thing to go for: -1 none. */
static int PickTarget(void) {
  int hurt = g_nSparxHealth < SPARX_GOLD, best = -1, best_d = 0, i;
  Actor *a;

  for (i = 0, a = g_pActorListBase;
       i < 256 && a < g_pActorPoolDynBase && a->mode != ACTOR_MODE_END;
       i++, a++) {
    int d;

    if (s_ignore[i] > s_clock || !InReach(a) ||
        !(hurt && IsPrey(a) ? 1 : IsEnemy(a))) {
      continue;
    }
    d = ApproxDist2D(&a->posX, g_anSpyroWorldPos);
    /* Hurt, an animal is worth a detour; with no Sparx left, much more. */
    if (IsPrey(a)) {
      d = g_nSparxHealth <= SPARX_GONE ? d / 4 : d / 2;
    }
    if (best < 0 || d < best_d) {
      best = i;
      best_d = d;
    }
  }
  return best;
}

static Actor *Butterfly(void) {
  Actor *a;

  if (g_nSparxHealth >= SPARX_GOLD) {
    return 0;
  }
  for (a = g_pActorListBase; a->mode != ACTOR_MODE_END; a++) {
    if (a->type == ACTOR_TYPE_BUTTERFLY && Alive(a) &&
        ApproxDist2D(&a->posX, g_anSpyroWorldPos) < BOT_ENGAGE &&
        Abs(a->posZ - g_anSpyroWorldPos[2]) < 0x800) {
      return a;
    }
  }
  return 0;
}

static void GiveUp(void) {
  s_ignore[s_target] = s_clock + BOT_IGNORE_TIME;
  s_target = -1;
}

static void Attack(Actor *a) {
  int yaw = YawTo(&a->posX), d = ApproxDist2D(&a->posX, g_anSpyroWorldPos);
  int off = OffBy(yaw);

  if (s_clock - s_target_at > BOT_TARGET_TIME) {
    GiveUp();
    return;
  }
  if (!InAir(g_nSpyroState) && d > 0x400 && !SafeAhead(yaw)) {
    GiveUp(); /* not worth a fall */
    return;
  }
  if (s_flames >= BOT_FLAMES) {
    /* The flame does nothing to it: a run-up, then a charge. */
    if (!s_charging) {
      s_charging = d < 0x900 ? 1 : 2;
      s_charge_at = s_clock;
    }
    if (s_charging == 1) {
      int away = (yaw + 0x800) & 0xFFF;

      if (d > 0xA00 || s_clock - s_charge_at > 60 || !SafeAhead(away)) {
        s_charging = 2;
        s_charge_at = s_clock;
      } else {
        Steer(away, 127);
        return;
      }
    }
    Steer(yaw, 127);
    if (off < 0x200) {
      s_buttons |= PAD_SQUARE;
    }
    if (s_clock - s_charge_at > 120) {
      s_charging = 0;
      s_flames = 0; /* the flame again */
    }
    return;
  }
  Steer(yaw, d < 0x280 && off < 0x100 ? 40 : 127);
  if (d < BOT_FLAME_AT && off < 0x140 && s_clock - s_flame_at > 30) {
    s_flame_at = s_clock;
    s_flames++;
  }
  if (s_clock - s_flame_at < 3) {
    s_buttons |= PAD_CIRCLE;
  }
  if (a->posZ - g_anSpyroWorldPos[2] > 0x280 && d < 0x500) {
    Jump();
  }
}

/* --- flight levels -------------------------------------------------------- */

#define FLY_DELAY 45
static int s_fly[FLY_DELAY][4]; /* where the leader was, and its heading */
static int s_fly_n;

static void Fly(int lead) {
  static int held[4];
  int *at;

  s_doing = BOT_FLIGHT;
  g_nSparxHealth = SPARX_GOLD;
  if (held[3] == 0) {
    CopyVector(held, g_anSpyroWorldPos); /* until the leader is on its way */
  }
  if (lead == 1) {
    at = s_fly[s_fly_n % FLY_DELAY];
    if (s_fly_n >= FLY_DELAY) {
      CopyVector(held, at);
      g_nSpyroBodyYaw = at[3];
      g_abSpyroPersistentEuler[2] = (unsigned char)(at[3] >> 4);
      held[3] = 1;
    }
    CopyVector(at, s_lead);
    at[3] = s_lead[(0x80078b74 - 0x80078a58) / 4];
    s_fly_n++;
  }
  CopyVector(g_anSpyroWorldPos, held);
  ResetSpyroLinearMotion();
  /* Nothing it is carried through can crash it, which would end the run. */
  g_dwSpyroRequestMask = SPYRO_RQ_PENDING | SPYRO_RQ_NO_CLIP;
  g_nSpyroInvulnFrames = 30;
}

/* --- each VSync ----------------------------------------------------------- */

static int s_reloaded = 1;

static void Play(void) {
  int lead = 0, d, slot, n = host_mp_max_players();

  /* The leader is the host, or the first player there when it is not. */
  for (slot = 0; slot < n && lead == 0; slot++) {
    lead = host_mp_remote_block(slot, s_lead);
  }
  if (g_nActiveLevelId != s_level || s_reloaded) {
    int i;

    s_level = g_nActiveLevelId;
    s_reloaded = 0;
    for (i = 0; i < 256; i++) {
      s_ignore[i] = 0;
    }
    ForgetTrail();
    s_have_ground = 0;
    s_target = -1;
    s_fly_n = 0;
    s_following = 0;
    s_lost_at = s_spot_at = s_clock;
  }
  if (g_nExtraLives < 1) {
    g_nExtraLives = 1;
  }
  if (g_nFlightLevelActive) {
    Fly(lead);
    return;
  }
  if (lead == 0) {
    s_doing = BOT_ALONE;
    return;
  }
  DropCrumb();
  if (!InAir(LEAD_STATE) && LEAD_STATE != SPYRO_ST_HAZARD) {
    CopyVector(s_ground, s_lead);
    s_have_ground = 1;
  }
  d = ApproxDist2D(s_lead, g_anSpyroWorldPos);

  /* Lost, falling off the world, or in the water. */
  if (d < BOT_LOST && Abs(s_lead[2] - g_anSpyroWorldPos[2]) < 0x2000) {
    s_lost_at = s_clock;
  }
  s_doing = BOT_FOLLOW;
  {
    int sinking = g_nSpyroState == SPYRO_ST_HAZARD ||
                  (InAir(g_nSpyroState) && s_have_ground &&
                   g_anSpyroWorldPos[2] < s_ground[2] - 0xC00 &&
                   g_anSpyroWorldPos[2] - g_nSpyroGroundHeightZ > 0xC00);

    if (sinking || s_clock - s_lost_at > BOT_LOST_TIME) {
      Warp(sinking);
      if (s_doing == BOT_WARP) {
        return;
      }
    }
  }
  if (LEAD_STATE == SPYRO_ST_HAZARD && !InAir(g_nSpyroState)) {
    s_doing = BOT_NEAR; /* no reason to jump in after it */
    s_spot_at = s_clock;
    return;
  }

  /* Something to fight or to eat, unless the leader is getting away. */
  if (d < BOT_LEASH) {
    Actor *a = Butterfly();

    if (a != 0 && SafeAhead(YawTo(&a->posX))) {
      s_doing = BOT_EAT;
      Steer(YawTo(&a->posX), 127);
      return;
    }
    if (s_target >= 0) {
      a = &g_pActorListBase[s_target];
      if (a < g_pActorPoolDynBase && !Alive(a) && s_flames > 0) {
        s_won++;
      }
      if (a >= g_pActorPoolDynBase || !InReach(a) ||
          (IsPrey(a) && g_nSparxHealth >= SPARX_GOLD)) {
        s_target = -1;
      }
    }
    if (s_target < 0 && (s_target = PickTarget()) >= 0) {
      s_target_at = s_clock;
      s_flames = 0;
      s_charging = 0;
    }
    if (s_target >= 0) {
      a = &g_pActorListBase[s_target];
      s_doing = IsPrey(a) ? BOT_HUNT : BOT_ATTACK;
      s_arg = s_target;
      s_following = 0;
      s_spot_at = s_clock;
      Attack(a);
      return;
    }
  } else {
    s_target = -1;
  }

  {
    /* Several bots do not stand in one another. */
    int apart = (host_mp_my_id() - 1) * 0x180;
    int level = Abs(s_lead[2] - g_anSpyroWorldPos[2]) < BOT_LEVEL;

    if (s_following ? d < BOT_STOP + apart && level
                    : d < BOT_START + apart && (level || InAir(LEAD_STATE))) {
      s_following = 0;
      s_tail = s_head;
      s_spot_at = s_clock;
      s_doing = BOT_NEAR;
      return;
    }
  }
  s_following = 1;
  s_doing = BOT_FOLLOW;
  Follow();
}

/* The pad this VSync: the buttons, then the left stick's x and y (0..255, up
   and left are low). */
__attribute__((export_name("native_mp_bot"))) unsigned int native_mp_bot(void) {
  s_clock++;
  s_buttons = 0;
  s_lx = s_ly = 0x80;
  if (g_nGamestate == GS_GAMEPLAY) {
    Play();
    if (s_clock < s_press_until) {
      s_buttons |= PAD_CROSS;
    }
  } else {
    if (g_nGamestate == GS_RESPAWN || g_nGamestate == GS_LEVEL_LOAD) {
      s_reloaded = 1;
    }
    s_doing = BOT_ALONE;
    if (s_clock % 40 < 4) {
      if (g_nGamestate == GS_ACTOR_CUTSCENE) {
        s_buttons = PAD_CROSS; /* the next line of a dialogue */
      } else if (g_nGamestate == GS_PAUSE_MENU) {
        s_buttons = PAD_START;
      }
    }
  }
  return s_buttons | (unsigned int)s_lx << 16 | (unsigned int)s_ly << 24;
}

/* What it is doing: BOT_, the actor it is after, then how many it defeated. */
__attribute__((export_name("native_mp_bot_doing"))) int
native_mp_bot_doing(void) {
  return s_doing | (s_arg & 0xFF) << 8 | s_won << 16;
}
