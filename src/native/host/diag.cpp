/* src/native/host/diag.cpp — the diagnostics overlay (diag.h).
 *
 * A Dear ImGui panel with an ImPlot frame-time graph, drawn through PsyZ's
 * SDL_GPU overlay hooks. The panel takes no input; ImGui only draws. */

#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlgpu3.h"
#include "implot.h"

extern "C" {
#include "diag.h"
#include "diag_stats.h"
#include "mp_net.h"
#include "native_host.h"
#include "voice.h"

/* PsyZ's psyz/overlay*.h (its include/ shadows system headers, so it stays
   off this file's path). */
typedef void (*PsyzOverlayFrameCB)(void);
typedef void (*PsyzOverlayDestroyCB)(void);
typedef void (*PsyzOverlayEventCB_SDL3)(const SDL_Event *event);
typedef void (*PsyzOverlayInitCB_SDL3GPU)(SDL_Window *window,
                                          SDL_GPUDevice *device);
typedef void (*PsyzOverlayRenderCB_SDL3GPU)(SDL_GPUCommandBuffer *cmd,
                                            SDL_GPURenderPass *pass);
PsyzOverlayFrameCB Psyz_OverlayFrameCB(PsyzOverlayFrameCB cb);
PsyzOverlayDestroyCB Psyz_OverlayDestroyCB(PsyzOverlayDestroyCB cb);
PsyzOverlayEventCB_SDL3 Psyz_OverlayEvent_SDL3(PsyzOverlayEventCB_SDL3 cb);
PsyzOverlayInitCB_SDL3GPU
Psyz_OverlayInit_SDL3GPU(PsyzOverlayInitCB_SDL3GPU cb);
PsyzOverlayRenderCB_SDL3GPU
Psyz_OverlayRender_SDL3GPU(PsyzOverlayRenderCB_SDL3GPU cb);
void Psyz_SetTitle(const char *str);
unsigned Psyz_VideoGetInternalResolution(void);
}

/* The game's g_nGamestate and g_nActiveLevelId (include/globals.h). */
#define GAMESTATE_ADDR 0x800757d8u
#define ACTIVE_LEVEL_ADDR 0x8007596cu

static const float MARGIN = 8;     /* points from the game image's corner */
static const float FONT_SIZE = 12; /* the panel's text */
static const float GRAPH_FPS = 70; /* the graph's height, unless exceeded */
static const ImVec2 GRAPH_SIZE(170, 40); /* until the rows are measured */

/* The system's monospace font where there is one, else ImGui's own. */
static const char *const font_paths[] = {
    "/System/Library/Fonts/SFNSMono.ttf",
    "/System/Library/Fonts/Menlo.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
};

static int shown;
static DiagStats stats;
static SDL_Window *window;
static SDL_GPUDevice *device;
static int ready;      /* ImGui is up */
static int drawn;      /* ImGui built this frame's draw data */
static int title_mode; /* no ImGui: the numbers go in the window title */
static char base_title[256];

static void on_destroy(void) {
  if (!ready) {
    return;
  }
  ImGui_ImplSDLGPU3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImPlot::DestroyContext();
  ImGui::DestroyContext();
  ready = 0;
}

static void set_style(void) {
  ImGuiStyle &style = ImGui::GetStyle();
  ImPlotStyle &plot = ImPlot::GetStyle();

  ImGui::StyleColorsDark();
  style.WindowRounding = 8;
  style.WindowBorderSize = 0;
  style.WindowPadding = ImVec2(10, 8);
  style.ItemSpacing = ImVec2(6, 2);
  style.CellPadding = ImVec2(4, 1);
  style.Colors[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.06f, 0.08f, 0.8f);
  style.Colors[ImGuiCol_Text] = ImVec4(0.92f, 0.92f, 0.94f, 1);
  style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.56f, 0.62f, 1);
  style.FontSizeBase = FONT_SIZE;

  ImPlot::StyleColorsDark();
  plot.PlotPadding = ImVec2(0, 2);
  plot.PlotBorderSize = 0;
  plot.Colors[ImPlotCol_FrameBg] = ImVec4(0, 0, 0, 0);
  plot.Colors[ImPlotCol_PlotBg] = ImVec4(1, 1, 1, 0.04f);
  plot.Colors[ImPlotCol_AxisGrid] = ImVec4(1, 1, 1, 0.18f);
  plot.Colors[ImPlotCol_AxisText] = ImVec4(0.55f, 0.56f, 0.62f, 1);
}

static void on_init(SDL_Window *w, SDL_GPUDevice *d) {
  ImGui_ImplSDLGPU3_InitInfo info;

  window = w;
  device = d;
  snprintf(base_title, sizeof(base_title), "%s", SDL_GetWindowTitle(w));
  /* No swapchain (e.g. SDL_VIDEODRIVER=offscreen): the renderer would accept
     the invalid format in a Release build, so fall back here. */
  info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(d, w);
  if (info.ColorTargetFormat == SDL_GPU_TEXTUREFORMAT_INVALID) {
    fprintf(stderr, "native: diagnostics overlay: no swapchain\n");
    title_mode = 1;
    return;
  }
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImPlot::CreateContext();
  {
    ImGuiIO &io = ImGui::GetIO();

    io.IniFilename = NULL;
    io.LogFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard |
                      ImGuiConfigFlags_NoMouseCursorChange;
    ImFont *font = NULL;

    for (size_t i = 0;
         font == NULL && i < sizeof(font_paths) / sizeof(font_paths[0]); i++) {
      if (SDL_GetPathInfo(font_paths[i], NULL)) {
        font = io.Fonts->AddFontFromFileTTF(font_paths[i]);
      }
    }
    if (font == NULL) {
      io.Fonts->AddFontDefaultVector();
    }
  }
  set_style();
  info.Device = d;
  if (!ImGui_ImplSDL3_InitForSDLGPU(w)) {
    fprintf(stderr, "native: diagnostics overlay: no ImGui platform\n");
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    title_mode = 1;
    return;
  }
  if (!ImGui_ImplSDLGPU3_Init(&info)) {
    fprintf(stderr, "native: diagnostics overlay: no ImGui renderer\n");
    ImGui_ImplSDL3_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    title_mode = 1;
    return;
  }
  ready = 1;
}

static void update_title(void) {
  char title[512];

  if (!shown) {
    Psyz_SetTitle(base_title);
    return;
  }
  snprintf(title, sizeof(title), "%s - %.2f fps, frame %.2f ms (max %.2f)",
           base_title, stats.fps, stats.frame_ms, stats.frame_max_ms);
  Psyz_SetTitle(title);
}

static void toggle(void) {
  shown = !shown;
  if (title_mode) {
    update_title();
  }
}

/* The stick buttons held on the gamepad that last pressed one, from the
   events rather than SDL's live state: when L3 and R3 land in one poll, the
   live state already shows both at the first event, which would toggle
   twice. */
static SDL_JoystickID sticks_pad;
static unsigned sticks_held;

static unsigned stick_bit(Uint8 button) {
  switch (button) {
  case SDL_GAMEPAD_BUTTON_LEFT_STICK:
    return 1;
  case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
    return 2;
  default:
    return 0;
  }
}

static void on_event(const SDL_Event *e) {
  if (ready) {
    /* Only NewFrame drains ImGui's input queue, so it takes no events while
       hidden; the backend still sees them all. */
    ImGui::GetIO().SetAppAcceptingEvents(shown != 0);
    ImGui_ImplSDL3_ProcessEvent(e);
  }
  if (e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
    native_window_resized(e->window.data1, e->window.data2);
  }
  if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_GRAVE &&
      !e->key.repeat) {
    toggle();
  } else if (e->type == SDL_EVENT_KEY_DOWN &&
             e->key.scancode == SDL_SCANCODE_EQUALS && !e->key.repeat) {
    native_cycle_resolution_scale();
  } else if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
    voice_key((int)e->key.scancode);
  } else if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
             stick_bit(e->gbutton.button) != 0) {
    if (e->gbutton.which != sticks_pad) {
      sticks_pad = e->gbutton.which;
      sticks_held = 0;
    }
    sticks_held |= stick_bit(e->gbutton.button);
    if (sticks_held == 3) {
      toggle();
    }
  } else if (e->type == SDL_EVENT_GAMEPAD_BUTTON_UP &&
             e->gbutton.which == sticks_pad) {
    sticks_held &= ~stick_bit(e->gbutton.button);
  } else if (e->type == SDL_EVENT_GAMEPAD_REMOVED &&
             e->gdevice.which == sticks_pad) {
    sticks_held = 0;
  }
}

static int read_game_int(uint32_t addr) {
  int v;

  memcpy(&v, psx_ptr(native_memory(), addr), sizeof(v));
  return v;
}

/* Green at full speed, amber at half, red below. */
static ImVec4 rate_color(double fps) {
  if (fps >= 55) {
    return ImVec4(0.42f, 0.86f, 0.47f, 1);
  }
  if (fps >= 28) {
    return ImVec4(0.98f, 0.76f, 0.30f, 1);
  }
  return ImVec4(0.96f, 0.38f, 0.36f, 1);
}

static void row(const char *label, const char *fmt, ...) IM_FMTARGS(2);
static void row(const char *label, const char *fmt, ...) {
  va_list ap;

  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::TextDisabled("%s", label);
  ImGui::TableNextColumn();
  va_start(ap, fmt);
  ImGui::TextV(fmt, ap);
  va_end(ap);
}

/* The rows' width last frame, which the graph spans. */
static float rows_width = GRAPH_SIZE.x;

static void draw_graph(void) {
  static const double ticks[] = {30, 60};
  static const char *const tick_labels[] = {"30", "60"};
  /* Each frame's rate, oldest first. */
  static float fps[DIAG_HISTORY];
  int n = stats.history_len;
  int first = n == DIAG_HISTORY ? stats.history_pos : 0;
  float top = GRAPH_FPS;
  ImPlotSpec spec;

  for (int i = 0; i < n; i++) {
    float ms = stats.history[(first + i) % DIAG_HISTORY];

    fps[i] = ms > 0 ? 1000 / ms : 0;
    if (fps[i] > top) {
      top = fps[i];
    }
  }
  if (!ImPlot::BeginPlot("##frames", ImVec2(rows_width, GRAPH_SIZE.y),
                         ImPlotFlags_CanvasOnly | ImPlotFlags_NoInputs |
                             ImPlotFlags_NoFrame)) {
    return;
  }
  ImPlot::SetupAxis(ImAxis_X1, NULL, ImPlotAxisFlags_NoDecorations);
  ImPlot::SetupAxis(ImAxis_Y1, NULL,
                    ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_Opposite);
  ImPlot::SetupAxisLimits(ImAxis_X1, 0, DIAG_HISTORY - 1, ImPlotCond_Always);
  ImPlot::SetupAxisLimits(ImAxis_Y1, 0, top * 1.05, ImPlotCond_Always);
  ImPlot::SetupAxisTicks(ImAxis_Y1, ticks, 2, tick_labels);
  spec.LineColor = rate_color(stats.fps);
  spec.FillColor = spec.LineColor;
  spec.FillAlpha = 0.25f;
  spec.LineWeight = 1.5f;
  /* Newest frames at the right edge. */
  ImPlot::PlotShaded("##fps", fps, n, 0, 1, DIAG_HISTORY - n, spec);
  ImPlot::PlotLine("##fps", fps, n, 1, DIAG_HISTORY - n, spec);
  ImPlot::EndPlot();
}

/* The top-left corner of the game's picture inside the window, past PsyZ's
   bars and the game's own black top band. */
static ImVec2 game_origin(void) {
  ImVec2 win = ImGui::GetIO().DisplaySize;
  /* PsyZ fits the game to the window at the view's aspect, centred, with
     black bars on the other axis (FitGameToWindow / GetCanvasPresentRect). */
  float aspect = (float)native_view_aspect();
  /* The game's black top band, when the view shows it: the panel starts
     below it. */
  float band = (float)native_view_top_band();
  float h;

  if (win.x <= 0 || win.y <= 0) {
    return ImVec2(0, 0);
  }
  if (win.x / win.y > aspect) {
    return ImVec2((win.x - win.y * aspect) / 2, win.y * band);
  }
  h = win.x / aspect;
  return ImVec2(0, (win.y - h) / 2 + h * band);
}

static void draw_panel(void) {
  int gamestate = read_game_int(GAMESTATE_ADDR);
  ImVec2 origin = game_origin();

  ImGui::SetNextWindowPos(ImVec2(origin.x + MARGIN, origin.y + MARGIN));
  ImGui::Begin(
      "##diag", NULL,
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
  draw_graph();
  /* NoHostExtendX sizes the table to its columns, not the window, so the
     graph can follow it without feeding back into the window's width. */
  if (ImGui::BeginTable("##rows", 2,
                        ImGuiTableFlags_SizingFixedFit |
                            ImGuiTableFlags_NoHostExtendX)) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextDisabled("fps");
    ImGui::TableNextColumn();
    ImGui::TextColored(rate_color(stats.fps), "%.1f", stats.fps);
    row("frame", "%.2f ms (max %.2f)", stats.frame_ms, stats.frame_max_ms);
    row("game", "%.2f ms", stats.game_ms);
    row("vsync", "%d", native_frames_run());
    row("state", "%d (%s)", gamestate, diag_stats_gamestate_name(gamestate));
    row("level id", "%d", read_game_int(ACTIVE_LEVEL_ADDR));
    row("res scale", "%ux", Psyz_VideoGetInternalResolution());
    ImGui::EndTable();
    rows_width = ImGui::GetItemRectSize().x;
  }
  ImGui::End();
}

/* Sparx's colour by health: none, green, blue, gold. */
static ImVec4 health_color(int health) {
  switch (health) {
  case 3:
    return ImVec4(1.00f, 0.80f, 0.25f, 1);
  case 2:
    return ImVec4(0.40f, 0.62f, 1.00f, 1);
  case 1:
    return ImVec4(0.45f, 0.88f, 0.45f, 1);
  default:
    return ImVec4(0.55f, 0.56f, 0.62f, 1);
  }
}

/* The online text's size: it follows the window's height, as the game does. */
static float mp_font_size(void) {
  float s = ImGui::GetIO().DisplaySize.y / 38;

  return s < 16 ? 16 : s > 40 ? 40 : s;
}

/* The game's picture inside the window: top-left and size, in points. */
static void game_rect(ImVec2 *pos, ImVec2 *size) {
  ImVec2 win = ImGui::GetIO().DisplaySize;
  float aspect = (float)native_view_aspect();

  if (win.x / win.y > aspect) {
    *size = ImVec2(win.y * aspect, win.y);
    *pos = ImVec2((win.x - size->x) / 2, 0);
  } else {
    *size = ImVec2(win.x, win.x / aspect);
    *pos = ImVec2(0, (win.y - size->y) / 2);
  }
}

static const ImU32 VOICE_COLOR = IM_COL32(110, 225, 120, 255);

/* Voice chat's icon, a loudspeaker with its waves, in a SIZE-high square at
   (X, Y). */
static void draw_voice_icon(ImDrawList *dl, float x, float y, float size,
                            ImU32 color) {
  float cy = y + size / 2, line = size * 0.09f;

  dl->AddRectFilled(ImVec2(x + size * 0.08f, cy - size * 0.14f),
                    ImVec2(x + size * 0.26f, cy + size * 0.14f), color);
  dl->AddQuadFilled(ImVec2(x + size * 0.24f, cy - size * 0.14f),
                    ImVec2(x + size * 0.50f, cy - size * 0.34f),
                    ImVec2(x + size * 0.50f, cy + size * 0.34f),
                    ImVec2(x + size * 0.24f, cy + size * 0.14f), color);
  for (int i = 0; i < 2; i++) {
    dl->PathArcTo(ImVec2(x + size * 0.48f, cy), size * (0.22f + 0.2f * (float)i),
                  -0.8f, 0.8f);
    dl->PathStroke(color, line < 1 ? 1 : line);
  }
}

/* Online co-op: each remote dragon's name above its head. */
static void draw_name_tags(void) {
  static MpTag list[MP_MAX_PLAYERS];
  int n = mp_tags(list, MP_MAX_PLAYERS), sx, sy, ex, ey;
  ImDrawList *dl = ImGui::GetBackgroundDrawList();
  ImFont *font = ImGui::GetFont();
  float size = mp_font_size();
  ImVec2 pos, dim;

  native_view_rect(&sx, &sy, &ex, &ey);
  if (n == 0 || ex <= sx || ey <= sy) {
    return;
  }
  game_rect(&pos, &dim);
  for (int i = 0; i < n; i++) {
    float x = pos.x + (float)(list[i].x - sx) * dim.x / (float)(ex - sx);
    float y = pos.y + (float)(list[i].y - sy) * dim.y / (float)(ey - sy);
    ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, list[i].name);
    ImVec2 at(x - t.x / 2, y - t.y);

    if (x < pos.x || x > pos.x + dim.x || y < pos.y || y > pos.y + dim.y) {
      continue;
    }
    dl->AddRectFilled(ImVec2(at.x - size * 0.3f, at.y - size * 0.1f),
                      ImVec2(at.x + t.x + size * 0.3f, at.y + t.y + size * 0.1f),
                      IM_COL32(0, 0, 0, 120), size * 0.3f);
    dl->AddText(font, size, ImVec2(at.x + 1, at.y + 1), IM_COL32(0, 0, 0, 200),
                list[i].name);
    dl->AddText(font, size, at, IM_COL32(255, 255, 255, 255), list[i].name);
    if (voice_speaking(list[i].slot)) {
      draw_voice_icon(dl, x - size / 2, at.y - size * 1.15f, size, VOICE_COLOR);
    }
  }
}

/* Online co-op: every player down the left of the game's picture. Not drawn
   while hosting alone, unless there is an error to tell (a refused player). */
static void draw_players(void) {
  static MpPlayerInfo list[MP_MAX_PLAYERS];
  int n = mp_players(list, MP_MAX_PLAYERS);
  ImVec2 origin = game_origin();
  ImVec2 win = ImGui::GetIO().DisplaySize;
  float size = mp_font_size();

  if (mp_alone() && !mp_status_error()) {
    return;
  }
  ImGui::SetNextWindowPos(ImVec2(origin.x + MARGIN, win.y * 0.25f));
  ImGui::SetNextWindowBgAlpha(0.55f);
  ImGui::PushFont(NULL, size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(size * 0.7f, size * 0.5f));
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,
                      ImVec2(size * 0.35f, size * 0.12f));
  ImGui::Begin(
      "##players", NULL,
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
  ImGui::PushFont(NULL, size * 0.75f);
  if (mp_status_error()) {
    ImGui::TextColored(ImVec4(0.96f, 0.38f, 0.36f, 1), "%s", mp_status());
  } else {
    ImGui::TextDisabled("%s", mp_status());
  }
  if (voice_key_code() != 0) {
    const char *key = SDL_GetScancodeName((SDL_Scancode)voice_key_code());

    switch (voice_mic()) {
    case VOICE_MIC_ON:
      ImGui::TextColored(ImVec4(0.43f, 0.88f, 0.47f, 1), "Mic on (%s)", key);
      break;
    case VOICE_MIC_UNAVAILABLE:
      ImGui::TextColored(ImVec4(0.96f, 0.38f, 0.36f, 1),
                         "No microphone (%s to retry)", key);
      break;
    default:
      ImGui::TextDisabled("Mic off (%s)", key);
      break;
    }
  }
  ImGui::PopFont();
  if (n > 0 && ImGui::BeginTable("##plist", 5,
                                 ImGuiTableFlags_SizingFixedFit |
                                     ImGuiTableFlags_NoHostExtendX)) {
    for (int i = 0; i < n; i++) {
      const MpPlayerInfo *p = &list[i];
      int lagging = p->age_ms > 1000;

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(lagging ? ImVec4(0.96f, 0.38f, 0.36f, 1)
                         : p->local ? ImVec4(1, 1, 1, 1)
                                    : ImVec4(0.80f, 0.82f, 0.90f, 1),
                         "%s%s", p->name, p->host ? " *" : "");
      ImGui::TableNextColumn();
      if (p->gamestate == MP_GS_DEAD) {
        ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1), "DEAD");
      } else {
        ImGui::TextColored(health_color(p->health), "HP %d", p->health);
      }
      ImGui::TableNextColumn();
      ImGui::Text("x%d", p->lives);
      ImGui::TableNextColumn();
      if (!p->host && p->ping_ms >= 0) {
        ImGui::TextColored(p->ping_ms > 250   ? ImVec4(0.96f, 0.38f, 0.36f, 1)
                           : p->ping_ms > 120 ? ImVec4(0.95f, 0.80f, 0.35f, 1)
                                              : ImVec4(0.70f, 0.72f, 0.78f, 1),
                           "%d ms", p->ping_ms);
      }
      ImGui::TableNextColumn();
      {
        /* Its place is kept, so the panel does not move as people talk. */
        ImVec2 at = ImGui::GetCursorScreenPos();

        ImGui::Dummy(ImVec2(size, size));
        if (voice_speaking(p->local ? -1 : p->slot)) {
          draw_voice_icon(ImGui::GetWindowDrawList(), at.x, at.y, size,
                          VOICE_COLOR);
        }
      }
    }
    ImGui::EndTable();
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
}

/* Once per presented frame, before the overlay pass. */
static void on_frame(void) {
  SDL_GPUCommandBuffer *cmd;
  int players = mp_active();

  diag_stats_present(&stats, SDL_GetTicksNS());
  drawn = 0;
  if (!shown && !players) {
    return;
  }
  if (title_mode) {
    if (shown && stats.presents == 0) {
      update_title();
    }
    return;
  }
  if (!ready) {
    return;
  }
  ImGui_ImplSDLGPU3_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  ImGui::NewFrame();
  if (shown) {
    draw_panel();
  }
  if (players) {
    draw_name_tags();
    draw_players();
  }
  ImGui::Render();
  /* The vertex and texture uploads need a copy pass, which can't run inside
     PsyZ's overlay render pass: they go in a command buffer of their own,
     submitted ahead of the frame's. */
  cmd = SDL_AcquireGPUCommandBuffer(device);
  if (cmd != NULL) {
    ImGui_ImplSDLGPU3_PrepareDrawData(ImGui::GetDrawData(), cmd);
    SDL_SubmitGPUCommandBuffer(cmd);
    drawn = 1;
  }
}

static void on_render(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass) {
  if (!drawn) {
    return;
  }
  ImGui_ImplSDLGPU3_RenderDrawData(ImGui::GetDrawData(), cmd, pass);
}

void diag_init(int show) {
  shown = show;
  Psyz_OverlayInit_SDL3GPU(on_init);
  Psyz_OverlayEvent_SDL3(on_event);
  Psyz_OverlayFrameCB(on_frame);
  Psyz_OverlayRender_SDL3GPU(on_render);
  Psyz_OverlayDestroyCB(on_destroy);
}

void diag_vsync(uint64_t start, uint64_t end) {
  diag_stats_vsync(&stats, start, end);
}
