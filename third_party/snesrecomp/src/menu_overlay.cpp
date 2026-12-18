/*
 * menu_overlay.cpp — Dear ImGui menu system for the SMK launcher.
 *
 * Modelled on sp00nznet/gb-recompiled's menu_gui: a persistent main menu bar
 * (File / Graphics / Sound / Controller / Multiplayer / Help) drawn over the
 * game via the SDL2 + SDLRenderer2 ImGui backends. Supports keyboard AND
 * gamepad (Xbox-style) bindings for both players. Config (settings + bindings)
 * saves to smk_config.ini.
 */

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/input.h"   /* SNES_BTN_IDX_* */
#include "snesrecomp/mp_session.h"

#define SMK_BTN_COUNT 12
#define SMK_CONFIG_PATH "smk_config.ini"
#define SMK_REPO_URL "https://github.com/sp00nznet/mk"

/* Button display names, indexed by SNES_BTN_IDX_* (B,Y,Select,Start,Up,Down,
 * Left,Right,A,X,L,R). */
static const char *kBtnNames[SMK_BTN_COUNT] = {
    "B", "Y", "Select", "Start", "Up", "Down",
    "Left", "Right", "A", "X", "L", "R"
};

struct MenuState {
    bool enabled        = false;
    bool quit_requested = false;

    /* Graphics */
    int  scale     = 6;
    int  vsync     = 1;
    int  filter    = 0;   /* 0=nearest, 1=linear */
    int  display_mode = 0; /* SnesDisplayMode: 0=borderless,1=fullscreen,2=windowed */
    int  aspect_mode  = 2; /* SnesAspectMode: 0=8:7,1=4:3,2=stretch */
    int  scanlines = 0;
    int  show_fps  = 0;

    /* Sound */
    float volume = 1.0f;
    float music_volume = 1.0f;
    float sound_volume = 1.0f;
    bool  enhanced_sound = true;
    bool  mute   = false;

    /* Controller bindings: [player 0..1][SNES button 0..11] */
    int  key[2][SMK_BTN_COUNT];   /* SDL_Scancode, -1 = unset */
    int  pad[2][SMK_BTN_COUNT];   /* SDL_GameControllerButton, -1 = unset */

    /* Windows */
    bool show_about      = false;
    bool show_controller = false;
    bool show_mp         = false;

    /* Multiplayer (netplay) connection fields. */
    char mp_ip[64] = "127.0.0.1";
    int  mp_port   = 7878;

    /* Rebind capture. rebind_btn = -1 when idle; otherwise awaiting input for
     * (rebind_player, rebind_btn); rebind_pad selects keyboard(0) vs gamepad(1). */
    int  rebind_player = 0;
    int  rebind_btn    = -1;
    int  rebind_pad    = 0;

    /* Height of the main menu bar in pixels (captured each frame). */
    int  menubar_h = 0;

    /* One-shot File-menu emulator requests (consumed by the host). */
    bool reset_req = false;
    bool save_req  = false;
    bool load_req  = false;
};

static MenuState g;

/* Standard SNES->Xbox face mapping: SNES B(bottom)=A, A(right)=B, Y(left)=X,
 * X(top)=Y; shoulders L/R; Back/Start; dpad. */
static void set_default_pad(MenuState &m, int p) {
    m.pad[p][SNES_BTN_IDX_B]      = SDL_CONTROLLER_BUTTON_A;
    m.pad[p][SNES_BTN_IDX_A]      = SDL_CONTROLLER_BUTTON_B;
    m.pad[p][SNES_BTN_IDX_Y]      = SDL_CONTROLLER_BUTTON_X;
    m.pad[p][SNES_BTN_IDX_X]      = SDL_CONTROLLER_BUTTON_Y;
    m.pad[p][SNES_BTN_IDX_L]      = SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    m.pad[p][SNES_BTN_IDX_R]      = SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    m.pad[p][SNES_BTN_IDX_SELECT] = SDL_CONTROLLER_BUTTON_BACK;
    m.pad[p][SNES_BTN_IDX_START]  = SDL_CONTROLLER_BUTTON_START;
    m.pad[p][SNES_BTN_IDX_UP]     = SDL_CONTROLLER_BUTTON_DPAD_UP;
    m.pad[p][SNES_BTN_IDX_DOWN]   = SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    m.pad[p][SNES_BTN_IDX_LEFT]   = SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    m.pad[p][SNES_BTN_IDX_RIGHT]  = SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
}

static void set_default_keys(MenuState &m) {
    /* Player 1 — WASD movement + mouse-focused default layout. */
    m.key[0][SNES_BTN_IDX_B]      = -1;
    m.key[0][SNES_BTN_IDX_Y]      = -1;
    m.key[0][SNES_BTN_IDX_SELECT] = SDL_SCANCODE_LCTRL;
    m.key[0][SNES_BTN_IDX_START]  = SDL_SCANCODE_TAB;
    m.key[0][SNES_BTN_IDX_UP]     = SDL_SCANCODE_W;
    m.key[0][SNES_BTN_IDX_DOWN]   = SDL_SCANCODE_S;
    m.key[0][SNES_BTN_IDX_LEFT]   = SDL_SCANCODE_A;
    m.key[0][SNES_BTN_IDX_RIGHT]  = SDL_SCANCODE_D;
    m.key[0][SNES_BTN_IDX_A]      = -1;
    m.key[0][SNES_BTN_IDX_X]      = -1;
    m.key[0][SNES_BTN_IDX_L]      = SDL_SCANCODE_Q;
    m.key[0][SNES_BTN_IDX_R]      = SDL_SCANCODE_E;
    /* Player 2 — right-hand cluster (gamepad is the expected P2 device). */
    m.key[1][SNES_BTN_IDX_B]      = SDL_SCANCODE_K;
    m.key[1][SNES_BTN_IDX_Y]      = SDL_SCANCODE_J;
    m.key[1][SNES_BTN_IDX_SELECT] = SDL_SCANCODE_RCTRL;
    m.key[1][SNES_BTN_IDX_START]  = SDL_SCANCODE_KP_ENTER;
    m.key[1][SNES_BTN_IDX_UP]     = SDL_SCANCODE_KP_8;
    m.key[1][SNES_BTN_IDX_DOWN]   = SDL_SCANCODE_KP_5;
    m.key[1][SNES_BTN_IDX_LEFT]   = SDL_SCANCODE_KP_4;
    m.key[1][SNES_BTN_IDX_RIGHT]  = SDL_SCANCODE_KP_6;
    m.key[1][SNES_BTN_IDX_A]      = SDL_SCANCODE_L;
    m.key[1][SNES_BTN_IDX_X]      = SDL_SCANCODE_I;
    m.key[1][SNES_BTN_IDX_L]      = SDL_SCANCODE_U;
    m.key[1][SNES_BTN_IDX_R]      = SDL_SCANCODE_O;
}

static void set_default_binds(MenuState &m) { set_default_keys(m); set_default_pad(m, 0); set_default_pad(m, 1); }

static void reset_defaults(MenuState &m) {
    m.scale = 6; m.vsync = 1; m.filter = 0;
    m.display_mode = 0; m.aspect_mode = 2;
    m.scanlines = 0; m.show_fps = 0;
    m.volume = 1.0f; m.music_volume = 1.0f; m.sound_volume = 1.0f;
    m.enhanced_sound = true; m.mute = false;
    set_default_binds(m);
}

/* Keep keyboard and gamepad bindings unique per player (latest wins), so one
 * key/button cannot fire multiple SNES buttons at once. */
static void assign_key_binding(int player, int btn, int scancode) {
    if (player < 0 || player > 1 || btn < 0 || btn >= SMK_BTN_COUNT) return;
    if (scancode >= 0) {
        for (int i = 0; i < SMK_BTN_COUNT; i++)
            if (i != btn && g.key[player][i] == scancode) g.key[player][i] = -1;
    }
    g.key[player][btn] = scancode;
}

static void assign_pad_binding(int player, int btn, int button) {
    if (player < 0 || player > 1 || btn < 0 || btn >= SMK_BTN_COUNT) return;
    if (button >= 0) {
        for (int i = 0; i < SMK_BTN_COUNT; i++)
            if (i != btn && g.pad[player][i] == button) g.pad[player][i] = -1;
    }
    g.pad[player][btn] = button;
}

/* ---- Config persistence (simple key=value ini) ---- */

static void config_save(void) {
    FILE *f = fopen(SMK_CONFIG_PATH, "w");
    if (!f) return;
    fprintf(f, "# Super Mario Kart - Static Recompilation settings\n");
    fprintf(f, "scale=%d\n",        g.scale);
    fprintf(f, "vsync=%d\n",        g.vsync);
    fprintf(f, "filter=%d\n",       g.filter);
    fprintf(f, "display_mode=%d\n", g.display_mode);
    fprintf(f, "aspect_mode=%d\n",  g.aspect_mode);
    fprintf(f, "scanlines=%d\n",    g.scanlines);
    fprintf(f, "show_fps=%d\n",  g.show_fps);
    fprintf(f, "volume=%d\n",    (int)(g.volume * 100.0f + 0.5f));
    fprintf(f, "music_volume=%d\n", (int)(g.music_volume * 100.0f + 0.5f));
    fprintf(f, "sound_volume=%d\n", (int)(g.sound_volume * 100.0f + 0.5f));
    fprintf(f, "enhanced_sound=%d\n", g.enhanced_sound ? 1 : 0);
    fprintf(f, "mute=%d\n",      g.mute ? 1 : 0);
    for (int p = 0; p < 2; p++)
        for (int i = 0; i < SMK_BTN_COUNT; i++) {
            fprintf(f, "p%d_key_%s=%d\n", p + 1, kBtnNames[i], g.key[p][i]);
            fprintf(f, "p%d_pad_%s=%d\n", p + 1, kBtnNames[i], g.pad[p][i]);
        }
    fclose(f);
}

static int btn_index_by_name(const char *name) {
    for (int i = 0; i < SMK_BTN_COUNT; i++)
        if (strcmp(name, kBtnNames[i]) == 0) return i;
    return -1;
}

static void config_load(void) {
    FILE *f = fopen(SMK_CONFIG_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char keybuf[80]; int val;
        if (sscanf(line, "%79[^=]=%d", keybuf, &val) != 2) continue;
        if      (!strcmp(keybuf, "scale"))     g.scale = val;
        else if (!strcmp(keybuf, "vsync"))     g.vsync = val ? 1 : 0;
        else if (!strcmp(keybuf, "filter"))    g.filter = val;
        else if (!strcmp(keybuf, "display_mode")) g.display_mode = val;
        else if (!strcmp(keybuf, "aspect_mode"))  g.aspect_mode = val;
        else if (!strcmp(keybuf, "scanlines")) g.scanlines = val ? 1 : 0;
        else if (!strcmp(keybuf, "show_fps"))  g.show_fps = val ? 1 : 0;
        else if (!strcmp(keybuf, "volume"))    g.volume = val / 100.0f;
        else if (!strcmp(keybuf, "music_volume")) g.music_volume = val / 100.0f;
        else if (!strcmp(keybuf, "sound_volume")) g.sound_volume = val / 100.0f;
        else if (!strcmp(keybuf, "enhanced_sound")) g.enhanced_sound = val != 0;
        else if (!strcmp(keybuf, "mute"))      g.mute = val != 0;
        else if (keybuf[0] == 'p' && (keybuf[1] == '1' || keybuf[1] == '2') && keybuf[2] == '_') {
            int p = keybuf[1] - '1';
            const char *rest = keybuf + 3;
            if      (!strncmp(rest, "key_", 4)) { int bi = btn_index_by_name(rest + 4); if (bi >= 0) assign_key_binding(p, bi, val); }
            else if (!strncmp(rest, "pad_", 4)) { int bi = btn_index_by_name(rest + 4); if (bi >= 0) assign_pad_binding(p, bi, val); }
        }
    }
    fclose(f);
    if (g.scale < 1) g.scale = 1;
    if (g.scale > 6) g.scale = 6;
    if (g.filter != 0 && g.filter != 1) g.filter = 0;
    if (g.display_mode < 0 || g.display_mode > 2) g.display_mode = 0;
    if (g.aspect_mode < 0 || g.aspect_mode > 2) g.aspect_mode = 2;
    if (g.volume < 0.0f) g.volume = 0.0f;
    if (g.volume > 1.0f) g.volume = 1.0f;
    if (g.music_volume < 0.0f) g.music_volume = 0.0f;
    if (g.music_volume > 1.0f) g.music_volume = 1.0f;
    if (g.sound_volume < 0.0f) g.sound_volume = 0.0f;
    if (g.sound_volume > 1.0f) g.sound_volume = 1.0f;
}

/* ---- Theme ---- */

static void apply_theme(void) {
    ImGui::StyleColorsDark();
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding = 4.0f;
    s.FrameRounding  = 3.0f;
    s.GrabRounding   = 3.0f;
    ImVec4 *c = s.Colors;
    c[ImGuiCol_MenuBarBg]     = ImVec4(0.10f, 0.12f, 0.16f, 1.00f);  /* opaque (matches frame clear) */
    c[ImGuiCol_Header]        = ImVec4(0.20f, 0.45f, 0.85f, 0.65f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.25f, 0.55f, 0.95f, 0.80f);
}

/* ================= public API ================= */

extern "C" void menu_overlay_init(struct SDL_Window *window, struct SDL_Renderer *renderer) {
    set_default_binds(g);
    if (getenv("SMK_HEADLESS") || getenv("SMK_SCRIPT") || getenv("SMK_MAX_FRAMES")) {
        g.enabled = false;
        return;
    }
    if (!window || !renderer) { g.enabled = false; return; }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;
    apply_theme();
    ImGui_ImplSDL2_InitForSDLRenderer((SDL_Window *)window, (SDL_Renderer *)renderer);
    ImGui_ImplSDLRenderer2_Init((SDL_Renderer *)renderer);

    config_load();
    g.enabled = true;
}

extern "C" void menu_overlay_shutdown(void) {
    if (!g.enabled) return;
    config_save();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    g.enabled = false;
}

extern "C" int menu_overlay_process_event(const void *sdl_event) {
    if (!g.enabled) return 0;
    const SDL_Event *ev = (const SDL_Event *)sdl_event;

    /* Rebind capture takes precedence so the menu doesn't swallow it first. */
    if (g.rebind_btn >= 0) {
        if (ev->type == SDL_KEYDOWN) {
            if (ev->key.keysym.scancode == SDL_SCANCODE_ESCAPE) g.rebind_btn = -1;
            else if (g.rebind_pad == 0) {
                assign_key_binding(g.rebind_player, g.rebind_btn,
                                   ev->key.keysym.scancode);
                g.rebind_btn = -1;
            }
            return 1;
        }
        if (ev->type == SDL_CONTROLLERBUTTONDOWN && g.rebind_pad == 1) {
            assign_pad_binding(g.rebind_player, g.rebind_btn, ev->cbutton.button);
            g.rebind_btn = -1;
            return 1;
        }
    }

    ImGui_ImplSDL2_ProcessEvent(ev);
    ImGuiIO &io = ImGui::GetIO();
    return (io.WantCaptureKeyboard || io.WantCaptureMouse) ? 1 : 0;
}

static void bind_button_row(int player, int btn) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::Text("%s", kBtnNames[btn]);

    /* Keyboard column */
    ImGui::TableNextColumn();
    bool kb_rebinding = (g.rebind_btn == btn && g.rebind_player == player && g.rebind_pad == 0);
    const char *kn = kb_rebinding ? "<press a key>" :
                     (g.key[player][btn] >= 0
                        ? SDL_GetScancodeName((SDL_Scancode)g.key[player][btn])
                        : NULL);
    if (!kn || !kn[0]) kn = "<unset>";
    char kl[64]; snprintf(kl, sizeof(kl), "%s##k%d_%d", kn, player, btn);
    if (ImGui::Button(kl, ImVec2(-1, 0))) { g.rebind_player = player; g.rebind_btn = btn; g.rebind_pad = 0; }

    /* Gamepad column */
    ImGui::TableNextColumn();
    bool pad_rebinding = (g.rebind_btn == btn && g.rebind_player == player && g.rebind_pad == 1);
    const char *pn = pad_rebinding ? "<press a pad button>"
                   : (g.pad[player][btn] >= 0 ? SDL_GameControllerGetStringForButton((SDL_GameControllerButton)g.pad[player][btn]) : "<unset>");
    if (!pn || !pn[0]) pn = "<unset>";
    char pl[64]; snprintf(pl, sizeof(pl), "%s##p%d_%d", pn, player, btn);
    if (ImGui::Button(pl, ImVec2(-1, 0))) { g.rebind_player = player; g.rebind_btn = btn; g.rebind_pad = 1; }
}

static void draw_player_tab(int player) {
    if (ImGui::BeginTable("binds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
        ImGui::TableSetupColumn("Button");
        ImGui::TableSetupColumn("Keyboard");
        ImGui::TableSetupColumn("Gamepad");
        ImGui::TableHeadersRow();
        for (int i = 0; i < SMK_BTN_COUNT; i++) bind_button_row(player, i);
        ImGui::EndTable();
    }
    ImGui::Spacing();
    char id[32]; snprintf(id, sizeof(id), "Reset P%d defaults", player + 1);
    if (ImGui::Button(id)) { set_default_keys(g); set_default_pad(g, player); }
}

static void draw_controller_window(void) {
    ImGui::SetNextWindowSize(ImVec2(440, 420), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Controller", &g.show_controller)) {
        int npads = 0;
        for (int i = 0; i < SDL_NumJoysticks(); i++) if (SDL_IsGameController(i)) npads++;
        ImGui::Text("Gamepads connected: %d", npads);
        ImGui::TextDisabled("Click a cell, then press a key / pad button. Esc cancels.");
        ImGui::Separator();
        if (ImGui::BeginTabBar("players")) {
            if (ImGui::BeginTabItem("Player 1")) { draw_player_tab(0); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Player 2")) { draw_player_tab(1); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        ImGui::Separator();
        if (ImGui::Button("Save")) config_save();
    }
    ImGui::End();
}

static void draw_multiplayer_window(void) {
    ImGui::SetNextWindowSize(ImVec2(380, 280), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Multiplayer (netplay)", &g.show_mp)) {
        ImGui::TextWrapped("Lockstep netplay over TCP. The host shares its game "
            "state, then both machines play in sync. Host = Player 1, "
            "client = Player 2. Pick 2-player in-game once connected.");
        ImGui::Separator();
        ImGui::Text("Status: %s", mp_status_text());
        ImGui::Separator();

        MpState st = mp_get_state();
        if (st == MP_IDLE || st == MP_DISCONNECTED) {
            int delay = mp_get_delay();
            ImGui::SetNextItemWidth(160);
            if (ImGui::SliderInt("Input delay (frames)", &delay, 0, 10)) mp_set_delay(delay);
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Higher absorbs more network lag but adds input delay.\n"
                                  "Host sets this; the client adopts it. ~2-3 for LAN.");
            ImGui::Separator();
            ImGui::SetNextItemWidth(120);
            ImGui::InputInt("Port", &g.mp_port);
            if (g.mp_port < 1)     g.mp_port = 1;
            if (g.mp_port > 65535) g.mp_port = 65535;
            if (ImGui::Button("Host  (Player 1)", ImVec2(-1, 0))) mp_host(g.mp_port);
            ImGui::Spacing();
            ImGui::SetNextItemWidth(200);
            ImGui::InputText("Host IP", g.mp_ip, sizeof(g.mp_ip));
            if (ImGui::Button("Join  (Player 2)", ImVec2(-1, 0))) mp_join(g.mp_ip, g.mp_port);
        } else {
            if (st == MP_HOSTING)    ImGui::TextDisabled("Waiting for a peer to connect...");
            if (st == MP_CONNECTING) ImGui::TextDisabled("Connecting...");
            if (st == MP_CONNECTED)  ImGui::TextColored(ImVec4(0.4f,1,0.4f,1), "Connected — playing in sync.");
            ImGui::Spacing();
            if (ImGui::Button("Disconnect", ImVec2(-1, 0))) mp_disconnect();
        }
    }
    ImGui::End();
}

static void draw_about_window(void) {
    ImGui::SetNextWindowSize(ImVec2(380, 270), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("About", &g.show_about)) {
        ImGui::Text("Super Mario Kart");
        ImGui::TextDisabled("Static Recompilation (SNES, 1992)");
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::BulletText("Backend: native_hw (in-tree SNES hardware layer)");
        ImGui::BulletText("CPU: WDC 65C816 + DSP-1");
        ImGui::BulletText("Developer: Nintendo (1992)");
        ImGui::Spacing();
        ImGui::TextUnformatted("Source repository:");
        ImGui::TextWrapped("%s", SMK_REPO_URL);
        if (ImGui::Button("Open repository in browser")) SDL_OpenURL(SMK_REPO_URL);
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("First SNES title in the sp00nznet portfolio.");
    }
    ImGui::End();
}

extern "C" void menu_overlay_render(struct SDL_Renderer *renderer) {
    if (!g.enabled) return;

    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    if (ImGui::BeginMainMenuBar()) {
        g.menubar_h = (int)(ImGui::GetWindowSize().y + 0.5f);
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New", "restart")) g.reset_req = true;
            if (ImGui::MenuItem("Save", "F5"))     g.save_req  = true;
            if (ImGui::MenuItem("Load", "F9"))     g.load_req  = true;
            ImGui::Separator();
            if (ImGui::BeginMenu("Settings")) {
                if (ImGui::MenuItem("Reset settings")) reset_defaults(g);
                if (ImGui::MenuItem("Save settings"))  config_save();
                if (ImGui::MenuItem("Load settings"))  config_load();
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Quit"))           g.quit_requested = true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Graphics")) {
            if (ImGui::BeginMenu("Window Scale")) {
                for (int s = 1; s <= 6; s++) {
                    char lbl[8]; snprintf(lbl, sizeof(lbl), "%dx", s);
                    if (ImGui::MenuItem(lbl, NULL, g.scale == s)) g.scale = s;
                }
                ImGui::EndMenu();
            }
            ImGui::MenuItem("V-Sync", NULL, (bool *)&g.vsync);
            if (ImGui::BeginMenu("Filter")) {
                if (ImGui::MenuItem("Nearest (sharp)", NULL, g.filter == 0)) g.filter = 0;
                if (ImGui::MenuItem("Linear (smooth)", NULL, g.filter == 1)) g.filter = 1;
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Scanlines", NULL, (bool *)&g.scanlines);
            ImGui::MenuItem("Show FPS",  NULL, (bool *)&g.show_fps);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Sound")) {
            ImGui::SetNextItemWidth(160);
            ImGui::SliderFloat("Music Volume", &g.music_volume, 0.0f, 1.0f, "%.2f");
            ImGui::SetNextItemWidth(160);
            ImGui::SliderFloat("Sound Volume", &g.sound_volume, 0.0f, 1.0f, "%.2f");
            ImGui::SetNextItemWidth(160);
            ImGui::SliderFloat("Master Volume", &g.volume, 0.0f, 1.0f, "%.2f");
            ImGui::MenuItem("Enhanced Sound", NULL, &g.enhanced_sound);
            ImGui::MenuItem("Mute", NULL, &g.mute);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Controller")) {
            ImGui::MenuItem("Configure (P1 / P2)...", NULL, &g.show_controller);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Multiplayer")) {
            ImGui::MenuItem("Connect (Host / Join)...", NULL, &g.show_mp);
            ImGui::Separator();
            ImGui::TextDisabled("%s", mp_status_text());
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            ImGui::MenuItem("About", NULL, &g.show_about);
            if (ImGui::MenuItem("Source repository")) SDL_OpenURL(SMK_REPO_URL);
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }

    if (g.show_controller) draw_controller_window();
    if (g.show_mp)         draw_multiplayer_window();
    if (g.show_about)      draw_about_window();

    if (g.show_fps) {
        ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 90, 24), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.35f);
        if (ImGui::Begin("##fps", NULL,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("%.0f FPS", io.Framerate);
        }
        ImGui::End();
    }

    ImGui::Render();
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), (SDL_Renderer *)renderer);
}

extern "C" int menu_overlay_is_active(void) {
    if (!g.enabled) return 0;
    ImGuiIO &io = ImGui::GetIO();
    return (g.rebind_btn >= 0 || io.WantCaptureKeyboard || io.WantCaptureMouse) ? 1 : 0;
}
extern "C" int   menu_overlay_get_menubar_height(void) { return g.enabled ? g.menubar_h : 0; }
extern "C" void  menu_overlay_get_bar_color(int *r, int *gg, int *b) {
    /* The MenuBarBg colour (so the platform can clear the frame to it — any strip
     * the menu bar doesn't paint then matches the menu instead of going black). */
    if (g.enabled) {
        ImVec4 c = ImGui::GetStyle().Colors[ImGuiCol_MenuBarBg];
        *r = (int)(c.x * 255 + 0.5f); *gg = (int)(c.y * 255 + 0.5f); *b = (int)(c.z * 255 + 0.5f);
    } else { *r = 0; *gg = 0; *b = 0; }
}
extern "C" int   menu_overlay_quit_requested(void) { return g.quit_requested; }
extern "C" int   menu_overlay_take_reset(void)      { int r = g.reset_req; g.reset_req = false; return r; }
extern "C" int   menu_overlay_take_save_state(void) { int r = g.save_req;  g.save_req  = false; return r; }
extern "C" int   menu_overlay_take_load_state(void) { int r = g.load_req;  g.load_req  = false; return r; }
extern "C" int   menu_overlay_get_scale(void)      { return g.enabled ? g.scale : 3; }
extern "C" int   menu_overlay_get_vsync(void)      { return g.vsync; }
extern "C" int   menu_overlay_get_filter(void)     { return g.filter; }
extern "C" int   menu_overlay_get_display_mode(void) { return g.display_mode; }
extern "C" int   menu_overlay_get_aspect_mode(void)  { return g.aspect_mode; }
extern "C" int   menu_overlay_get_scanlines(void)  { return g.scanlines; }
extern "C" int   menu_overlay_get_show_fps(void)   { return g.show_fps; }
extern "C" float menu_overlay_get_volume(void)     { return g.mute ? 0.0f : g.volume; }
extern "C" int menu_overlay_get_music_volume(void) {
    if (!g.enabled) return -1;
    return (int)(g.music_volume * 100.0f + 0.5f);
}
extern "C" int menu_overlay_get_sound_volume(void) {
    if (!g.enabled) return -1;
    return (int)(g.sound_volume * 100.0f + 0.5f);
}
extern "C" int menu_overlay_get_enhanced_sound(void) {
    if (!g.enabled) return -1;
    return g.enhanced_sound ? 1 : 0;
}
extern "C" void menu_overlay_set_audio_volumes(int music_percent, int sound_percent) {
    if (music_percent >= 0 && music_percent <= 100)
        g.music_volume = (float)music_percent / 100.0f;
    if (sound_percent >= 0 && sound_percent <= 100)
        g.sound_volume = (float)sound_percent / 100.0f;
}
extern "C" void menu_overlay_set_enhanced_sound(int enabled) {
    g.enhanced_sound = enabled != 0;
}

extern "C" void menu_overlay_set_graphics_settings(int scale, int filter,
                                                    int display_mode,
                                                    int aspect_mode) {
    if (scale >= 1 && scale <= 6) g.scale = scale;
    if (filter == 0 || filter == 1) g.filter = filter;
    if (display_mode >= 0 && display_mode <= 2) g.display_mode = display_mode;
    if (aspect_mode >= 0 && aspect_mode <= 2) g.aspect_mode = aspect_mode;
}

extern "C" int menu_overlay_is_enabled(void) { return g.enabled ? 1 : 0; }

extern "C" int menu_overlay_key_for_button(int player, int idx) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return -1;
    return g.key[player - 1][idx];
}
extern "C" int menu_overlay_pad_button_for_button(int player, int idx) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return -1;
    return g.pad[player - 1][idx];
}
extern "C" void menu_overlay_set_key_for_button(int player, int idx, int scancode) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return;
    assign_key_binding(player - 1, idx, scancode);
}
extern "C" void menu_overlay_set_pad_button_for_button(int player, int idx, int button) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return;
    assign_pad_binding(player - 1, idx, button);
}
extern "C" void menu_overlay_reset_bindings(int player) {
    if (player < 0 || player > 2) return;
    MenuState d;
    set_default_keys(d);
    set_default_pad(d, 0);
    set_default_pad(d, 1);
    int first = (player == 1) ? 0 : (player == 2) ? 1 : 0;
    int last  = (player == 1) ? 0 : 1;
    for (int p = first; p <= last; p++)
        for (int i = 0; i < SMK_BTN_COUNT; i++) {
            g.key[p][i] = d.key[p][i];
            g.pad[p][i] = d.pad[p][i];
        }
}
extern "C" void menu_overlay_save_bindings(void) { config_save(); }
