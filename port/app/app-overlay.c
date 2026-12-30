/* the in-game menu (see app-overlay.h). Host code, for SDL3 builds and the Android app.
   drawn into the game frame in the game's own style, like 0.1.32's Mods page:
   blurred frame, default_ui panel, one boxed row per mod with its ON/OFF switch and a settings
   button that opens the mod's settings window; the other tabs use the same panel, buttons and font
   (port/app/app-native.c). Keys, mouse and touch (SDL's touch-to-mouse) work on every page. */
#include "app-overlay.h"
#if C2R_HOST_SDL == 3 || defined(__ANDROID__) /* Android's SDL2 host too (app-sdl.h) */
#include "app.h"
#include "app-saves.h"
#include "backend.h"
#include "launcher.h"
#include "app-native.h"
#include "app-sdl.h"
#include <stdio.h>
#include <string.h>

extern const char *const appNews;
extern const char *getDocumentFolder(void);
int port_mods_is_supported(const char *id) __attribute__((weak));
int port_mods_store(const char *id, const char *setting, unsigned value, char *error, size_t size) __attribute__((weak));
int port_mods_running(const char *id) __attribute__((weak));
/* Quest Recovery (port/mods/game-recovery.h); weak so a build without it links. */
#include "../mods/game-recovery.h"
#pragma weak port_game_recovery_review
#pragma weak port_game_recovery_confirm
#pragma weak port_game_recovery_cancel

enum { TAB_MODS, TAB_CONTROLS, TAB_NEWS, TAB_RECOVERY, TAB_SAVES, TABS };
enum { H = 480 };
/* The Mods list geometry, kept from 0.1.32 (450 x 440 panel centred, six 408 x 50 rows, 53 apart). */
enum { LIST_ROWS = 6, LIST_TOP = 56, LIST_PITCH = 53, LIST_HEIGHT = 50, LIST_WIDTH = 408, SWITCH_WIDTH = 70,
       GEAR_WIDTH = 46, TEXT_ROWS = 15, TEXT_PITCH = 20 };
/* Reserve one ID per table slot, including rows outside the visible page. */
enum { AREA_TAB = 0, AREA_CLOSE = 5, AREA_PREV = 6, AREA_NEXT = 7, AREA_MODAL_CLOSE = 8, AREA_YES = 9, AREA_NO = 10,
       AREA_ROW = 20, AREA_SWITCH = AREA_ROW + APP_MAX_MODS, AREA_GEAR = AREA_SWITCH + APP_MAX_MODS,
       AREA_SET = AREA_GEAR + APP_MAX_MODS, AREA_LEFT = AREA_SET + APP_MAX_SETTINGS,
       AREA_RIGHT = AREA_LEFT + APP_MAX_SETTINGS };
enum { WHITE = NATIVE_WHITE, GREY = NATIVE_GREY, GOLD = NATIVE_TITLE, GREEN = NATIVE_ON, VALUE = NATIVE_VALUE };
int port_width(void); /* the canvas width (port/host/main.c; 800 unless the window is wider) */
#define W (port_width())
static const char *const tabNames[TABS] = {"Mods", "Controls", "News", "Recovery", "Saves"};

static int menuOpen = 0, tab, selected, scroll, loaded;
static AppMod mods[APP_MAX_MODS];
static int nmods;
/* Mods tab: one row per mod; modal >= 0 is the mod whose settings window is open, modalRow its selected setting. */
static int rows[APP_MAX_MODS];
static int nrows, modal = -1, modalRow;
/* the settings window scrolls when a mod has more settings than fit: modalScroll is its first shown row. */
static int modalScroll;
static char status[200];
/* Quest Recovery: reviewing (offer shown), offerOk (review returned 1: Yes enabled), done (confirmed). */
static int reviewing, offerOk, recoveryDone;
static char offer[400];
static const char *savesOverride;
/* pointer drag. A press remembers the area under it; moving more than DRAG_SLOP canvas pixels turns it into
   a drag that scrolls the list or text page with the finger (one row per row height moved, no momentum); a release
   without a drag is a tap on the remembered area, as long as the pointer is still on it. */
enum { DRAG_SLOP = 8 };
static int pointerDown, dragging, downX, downY, downId, downScroll;
static float wheel;

/* The game's saves folder (main.c's --saves), or the one a test set. */
static const char *saves_dir(void) { return savesOverride ? savesOverride : getDocumentFolder(); }
void app_overlay_saves(const char *dir) { savesOverride = dir; }

static void build_rows(void) {
    nrows = 0;
    for (int m = 0; m < nmods; m++)
        if (!mods[m].network) rows[nrows++] = m;
    if (selected >= nrows) selected = nrows ? nrows - 1 : 0;
}

static void load(void) {
    const char *dir = app_mods_dir(launcher_self(""));
    nmods = dir ? app_mods_load_saves(dir, saves_dir(), port_mods_is_supported, mods, APP_MAX_MODS) : 0;
    loaded = 1;
    build_rows();
}

/* Leaving the Quest Recovery tab (or the menu) without Yes cancels the reviewed offer. */
static void recovery_leave(void) {
    if (reviewing && !recoveryDone && port_game_recovery_cancel) port_game_recovery_cancel();
    reviewing = offerOk = recoveryDone = 0;
}

static void set_tab(int t) {
    if (tab == TAB_RECOVERY && t != TAB_RECOVERY) recovery_leave();
    tab = t, scroll = 0, selected = 0, modal = -1;
    status[0] = 0;
    if (t == TAB_SAVES) app_saves_open(saves_dir());
    if (t == TAB_RECOVERY && !reviewing) { /* review once when the recovery view opens (the field stays paused) */
        reviewing = 1, recoveryDone = 0, status[0] = 0;
        if (port_game_recovery_review) offerOk = port_game_recovery_review(offer, sizeof offer) == 1;
        else offerOk = 0, snprintf(offer, sizeof offer, "Quest Recovery is not part of this build.");
    }
}

void app_overlay_show(int t) {
    pointerDown = dragging = 0;
    if (t < 0 && menuOpen) recovery_leave(), app_native_end();
    if (t >= 0 && !menuOpen) app_native_begin(); /* keep the paused game's last frame */
    menuOpen = t >= 0;
    if (menuOpen) tab = -1, status[0] = 0, load(), set_tab(t < TABS ? t : 0);
}

static void recovery_answer(int yes) {
    if (tab != TAB_RECOVERY || !reviewing || recoveryDone) return;
    if (yes && offerOk && port_game_recovery_confirm) {
        int ok = port_game_recovery_confirm(offer, sizeof offer);
        recoveryDone = 1, offerOk = 0;
        snprintf(status, sizeof status, "%s", ok ? "Quest Recovery confirmed." : "Quest Recovery did not complete.");
    } else if (!yes) {
        recovery_leave();
        reviewing = 1, recoveryDone = 1; /* answered No: shown until the tab is left */
        snprintf(offer, sizeof offer, "No change was made.");
    }
}

int app_overlay_active(void) { return menuOpen; }

/* Stores one change through the loader (so its own later writes keep it); falls back to writing mods.dat. */
static void store(AppMod *m, AppModSetting *s, int value) {
    char error[200] = "";
    int ok;
    if (s) s->value = value, s->stored = 1;
    else m->enabled = value, m->stored = 1;
    ok = port_mods_store ? port_mods_store(m->id, s ? s->name : NULL, (unsigned)value, error, sizeof error) : 0;
    if (!ok) ok = app_mods_save_saves(saves_dir(), mods, nmods, error, sizeof error); /* loader off */
    if (!ok) snprintf(status, sizeof status, "Not saved: %s", error);
    else if (!s) snprintf(status, sizeof status, "%s %s: takes effect the next time the game starts.", m->name, value ? "on" : "off");
    else snprintf(status, sizeof status, "%s: %s%s.", s->label[0] ? s->label : s->name, "saved",
                  port_mods_running && port_mods_running(m->id) ? ", in effect now" : "");
    build_rows();
}

/* Mods tab: toggle the selected mod (setting < 0) or change one of its settings: dir -1/+1 (Left/Right), 0 (Enter/
   click: toggle or next choice). */
static void change(int setting, int dir) {
    AppMod *m;
    AppModSetting *s;
    if (tab != TAB_MODS || selected >= nrows) return;
    m = &mods[rows[selected]];
    if (setting < 0) {
        store(m, NULL, !m->enabled);
        return;
    }
    if (setting >= m->nsettings) return;
    s = &m->settings[setting];
    if (s->type == 0) store(m, s, !s->value);
    else if (s->type == 1) {
        int v = s->value + (dir ? dir : 1) * s->step;
        if (!dir && v > s->max) v = s->min;
        store(m, s, v < s->min ? s->min : v > s->max ? s->max : v);
    } else if (s->nchoices) store(m, s, (s->value + (dir < 0 ? s->nchoices - 1 : 1)) % s->nchoices);
}

/* settings window geometry, shared by the drawing and the keys. Six rows fit at 480 high. */
enum { SET_WIDTH = 440, SET_ENTRY = 50, SET_GAP = 4, SET_PITCH = SET_ENTRY + SET_GAP };
static int modal_height(int n) {
    int height = 70 + n * SET_PITCH + 54;
    return height > H - 20 ? H - 20 : height;
}
static int modal_shown(int n) {
    int shown = (modal_height(n) - 117) / SET_PITCH; /* rows that end above the Close button */
    return shown > n ? n : shown < 1 ? 1 : shown;
}
static void modal_clamp(void) {
    int n = mods[rows[modal]].nsettings, shown = modal_shown(n);
    if (modalScroll > n - shown) modalScroll = n - shown;
    if (modalScroll < 0) modalScroll = 0;
}
/* keys move the selected row: scroll just enough to keep it in view */
static void modal_follow(void) {
    int shown = modal_shown(mods[rows[modal]].nsettings);
    if (modalRow < modalScroll) modalScroll = modalRow;
    if (modalRow >= modalScroll + shown) modalScroll = modalRow - shown + 1;
    modal_clamp();
}

static void clamp_scroll(int count, int shown) {
    if (scroll > count - shown) scroll = count - shown;
    if (scroll < 0) scroll = 0;
}

/* A press on a registered area (mouse, or touch through SDL's touch-to-mouse events). */
static void press(int id) {
    if (id < 0) return;
    if (id < TABS) set_tab(id);
    else if (id == AREA_CLOSE) app_overlay_show(-1);
    else if (id == AREA_MODAL_CLOSE) modal = -1;
    else if (id == AREA_PREV) scroll -= tab == TAB_MODS ? LIST_ROWS : TEXT_ROWS;
    else if (id == AREA_NEXT) scroll += tab == TAB_MODS ? LIST_ROWS : TEXT_ROWS;
    else if (id == AREA_YES) recovery_answer(1);
    else if (id == AREA_NO) recovery_answer(0);
    else if (id >= AREA_RIGHT) modalRow = id - AREA_RIGHT, change(modalRow, 1);
    else if (id >= AREA_LEFT) modalRow = id - AREA_LEFT, change(modalRow, -1);
    else if (id >= AREA_SET) modalRow = id - AREA_SET, change(modalRow, 0);
    else if (id >= AREA_GEAR)
        selected = id - AREA_GEAR, modal = mods[rows[selected]].nsettings ? selected : -1, modalRow = modalScroll = 0;
    else if (id >= AREA_SWITCH) selected = id - AREA_SWITCH, change(-1, 0);
    else if (id >= AREA_ROW) selected = id - AREA_ROW;
    if (scroll < 0) scroll = 0;
}

static void modal_key(SDL_Keycode key) {
    int n = mods[rows[modal]].nsettings;
    switch (key) {
    case SDLK_ESCAPE: case SDLK_BACKSPACE: modal = -1; break;
    case SDLK_UP: case SDLK_W: modalRow = (modalRow + n - 1) % n, modal_follow(); break;
    case SDLK_DOWN: case SDLK_S: modalRow = (modalRow + 1) % n, modal_follow(); break;
    case SDLK_PAGEUP: modalRow -= modal_shown(n), modalRow = modalRow < 0 ? 0 : modalRow, modal_follow(); break;
    case SDLK_PAGEDOWN: modalRow += modal_shown(n), modalRow = modalRow >= n ? n - 1 : modalRow, modal_follow(); break;
    case SDLK_LEFT: case SDLK_A: change(modalRow, -1); break;
    case SDLK_RIGHT: case SDLK_D: change(modalRow, 1); break;
    case SDLK_RETURN: case SDLK_SPACE: case SDLK_Z: change(modalRow, 0); break;
    default: break;
    }
}

/* Both SDL versions use the same ordering for the face buttons and D-pad. */
static SDL_Keycode pad_key(const SDL_Event *e) {
#if C2R_HOST_SDL == 3
    if (e->type != SDL_EVENT_GAMEPAD_BUTTON_DOWN) return 0;
    int b = e->gbutton.button;
    int first = SDL_GAMEPAD_BUTTON_DPAD_UP;
#else
    if (e->type != SDL_CONTROLLERBUTTONDOWN) return 0;
    int b = e->cbutton.button;
    int first = SDL_CONTROLLER_BUTTON_DPAD_UP;
#endif
    static const SDL_Keycode arrows[] = {SDLK_UP, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT};
    if (b >= first && b < first + 4) return arrows[b-first];
    if (b == 0) return SDLK_RETURN;
    if (b == 1) return SDLK_ESCAPE;
    if (b == 2) return SDLK_BACKSPACE;
    if (b == 3) return SDLK_TAB;
    return 0;
}

int app_overlay_event(const void *event) {
    const SDL_Event *e = event;
    SDL_Event mapped;
    SDL_Keycode pad = menuOpen ? pad_key(e) : 0;
    if (pad) {
        SDL_zero(mapped);
        mapped.type = SDL_EVENT_KEY_DOWN;
        APP_KEY(&mapped) = pad;
        e = &mapped;
    }
    if (menuOpen && tab == TAB_SAVES && app_saves_event(e)) return 1;
    if (e->type == SDL_EVENT_KEY_DOWN && APP_KEY(e) == SDLK_F4 && !e->key.repeat && !(APP_KMOD(e) & SDL_KMOD_ALT)) {
        if (menuOpen) set_tab(TAB_SAVES);
        else app_overlay_show(TAB_SAVES);
        return 1;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && APP_KEY(e) == SDLK_F10 && !e->key.repeat) { /* shortcut, the button is in SYSTEM */
        app_overlay_show(menuOpen ? -1 : TAB_MODS);
        return 1;
    }
    if (!menuOpen) return 0;
    if (e->type == SDL_EVENT_KEY_DOWN && tab == TAB_MODS && modal >= 0 && modal < nrows) {
        modal_key(APP_KEY(e));
    } else if (e->type == SDL_EVENT_KEY_DOWN) {
        switch (APP_KEY(e)) {
        case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_AC_BACK: app_overlay_show(-1); break;
        case SDLK_TAB: set_tab((tab + 1) % TABS); break;
        case SDLK_1: case SDLK_2: case SDLK_3: case SDLK_4: case SDLK_5: set_tab((int)(APP_KEY(e) - SDLK_1)); break;
        case SDLK_Y: recovery_answer(1); break;
        case SDLK_N: recovery_answer(0); break;
        case SDLK_UP: case SDLK_W:
            if (tab == TAB_MODS) selected -= selected > 0;
            else scroll -= scroll > 0;
            break;
        case SDLK_DOWN: case SDLK_S:
            if (tab == TAB_MODS) selected += selected + 1 < nrows;
            else scroll++;
            break;
        case SDLK_PAGEUP: press(AREA_PREV); break;
        case SDLK_PAGEDOWN: press(AREA_NEXT); break;
        case SDLK_LEFT: case SDLK_A: if (tab == TAB_MODS) change(-1, 0); break;
        case SDLK_RIGHT: case SDLK_D: /* the settings window, like the row's settings button */
            if (tab == TAB_MODS && selected < nrows && mods[rows[selected]].nsettings)
                modal = selected, modalRow = modalScroll = 0;
            break;
        case SDLK_RETURN: case SDLK_SPACE: case SDLK_Z:
            if (tab == TAB_RECOVERY) recovery_answer(1);
            else change(-1, 0);
            break;
        default: break;
        }
        if (tab == TAB_MODS) {
            if (selected < scroll) scroll = selected;
            if (selected >= scroll + LIST_ROWS) scroll = selected - LIST_ROWS + 1;
        }
    } else if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        /* fractional (touchpad) steps add up; one notch = one mod row or three text lines */
        int steps;
        wheel += (float)e->wheel.y * (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
        steps = (int)wheel;
        wheel -= (float)steps;
        if (tab == TAB_MODS && modal >= 0 && modal < nrows) modalScroll -= steps, modal_clamp();
        else {
            scroll -= steps * (tab == TAB_MODS ? 1 : 3);
            if (scroll < 0) scroll = 0;
        }
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        pointerDown = 1, dragging = 0, downX = (int)e->button.x, downY = (int)e->button.y;
        downScroll = tab == TAB_MODS && modal >= 0 ? modalScroll : scroll; /* the settings window drags too */
        downId = app_native_hit(downX, downY);
    } else if (e->type == SDL_EVENT_MOUSE_MOTION && pointerDown) {
        int dy = (int)e->motion.y - downY, dx = (int)e->motion.x - downX;
        if (!dragging && (dy > DRAG_SLOP || dy < -DRAG_SLOP || dx > DRAG_SLOP || dx < -DRAG_SLOP))
            dragging = 1; /* also a sideways slide: no tap fires when the finger moved off */
        if (dragging && tab == TAB_MODS && modal >= 0 && modal < nrows) {
            modalScroll = downScroll - (dy >= 0 ? dy + SET_PITCH / 2 : dy - SET_PITCH / 2) / SET_PITCH;
            modal_clamp();
        } else if (dragging && (tab == TAB_MODS ? modal < 0 : tab != TAB_SAVES && tab != TAB_RECOVERY)) {
            int pitch = tab == TAB_MODS ? LIST_PITCH : TEXT_PITCH;
            scroll = downScroll - (dy >= 0 ? dy + pitch / 2 : dy - pitch / 2) / pitch;
            if (scroll < 0) scroll = 0;
        }
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && e->button.button == SDL_BUTTON_LEFT) {
        int tap = pointerDown && !dragging && app_native_hit((int)e->button.x, (int)e->button.y) == downId;
        pointerDown = dragging = 0;
        /* The game's own back arrow stays drawn in the top-right corner under the menu, so a tap there works as
           Back: closes the settings window first, then the menu (same as Esc / Android Back). */
        if (tap && downId < 0 && downX >= W - 110 && downY < 100) {
            if (tab == TAB_MODS && modal >= 0) modal = -1;
            else app_overlay_show(-1);
        } else if (tap) press(downId);
    }
    /* Input goes to the menu while it is open (the game is paused); window events (quit, resize, focus) do not. */
    return e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP || e->type == SDL_EVENT_TEXT_INPUT ||
           e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP ||
           e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_WHEEL ||
           (e->type >= APP_GAMEPAD_FIRST && e->type <= APP_GAMEPAD_LAST) ||
           e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_MOTION;
}

/* The settings button: a thin "›" stroke in a small box (a filled arrow reads as a play button). */
static void chevron(int x, int y, unsigned ink) {
    app_native_fill(x + 2, y + 2, GEAR_WIDTH - 4, 30, 0x10a3, 255); /* readable on the selected row */
    app_native_box(x, y, GEAR_WIDTH, 34, 0);
    app_native_chevron(x + GEAR_WIDTH / 2, y + 17, ink); /* anti-aliased at the window's resolution */
}

static void arrow(int x, int y, int right, unsigned color) { app_native_arrow(x, y, right, color); }

static void scrollbar(int x, int y, int height, int first, int shown, int total) {
    int thumb, position;
    if (total <= shown) return;
    thumb = height * shown / total;
    if (thumb < 24) thumb = 24;
    position = y + (height - thumb) * first / (total - shown);
    app_native_fill(x, y, 6, height, 0x534d, 255);
    app_native_fill(x, position, 6, thumb, 0xdedb, 255);
}

/* One row of the Mods list: name, description, settings button and ON/OFF switch. */
static void mod_row(int slot, int index, int x, int top) {
    AppMod *m = &mods[rows[index]];
    int left = x + 12, nameX = left + 12, switchX = left + LIST_WIDTH - SWITCH_WIDTH - 8;
    int gearX = switchX - GEAR_WIDTH - 6, right = (m->nsettings ? gearX : switchX) - 8, descX = nameX;
    unsigned color = m->supported ? WHITE : GREY;
    char shown[256];
    app_native_box(left, top, LIST_WIDTH, LIST_HEIGHT, index == selected);
    app_native_fit(m->name, NATIVE_FONT_LARGE, right - nameX, shown, sizeof shown);
    app_native_text(shown, nameX, top + 1, color, NATIVE_FONT_LARGE, 0);
    if (m->nsettings) {
        char count[32];
        snprintf(count, sizeof count, "%d setting%s", m->nsettings, m->nsettings == 1 ? "" : "s");
        app_native_text(count, descX, top + 24, m->enabled ? VALUE : GREY, NATIVE_FONT_SMALL, 0);
        descX += app_native_text_width(count, NATIVE_FONT_SMALL) + 10;
    }
    app_native_fit(m->supported ? m->description : "Not available in this version yet.", NATIVE_FONT_SMALL,
                   right - descX, shown, sizeof shown);
    app_native_text(shown, descX, top + 24, color, NATIVE_FONT_SMALL, 0);
    /* a solid dark switch, so ON/OFF stays readable on the selected (cyan) row as on the others. */
    app_native_fill(switchX + 2, top + 10, SWITCH_WIDTH - 4, 30, 0x10a3, 255);
    app_native_box(switchX, top + 8, SWITCH_WIDTH, 34, 0);
    app_native_text(m->enabled ? "ON" : "OFF", switchX + SWITCH_WIDTH / 2, top + 14,
                    m->enabled && m->supported ? GREEN : GREY, NATIVE_FONT_LARGE, 1);
    if (m->nsettings) chevron(gearX, top + 8, m->enabled ? WHITE : 0xad55);
    if (modal >= 0) return;
    app_native_area(left, top, LIST_WIDTH, LIST_HEIGHT, AREA_ROW + index);
    app_native_area(switchX, top + 8, SWITCH_WIDTH, 34, AREA_SWITCH + index);
    if (m->nsettings) app_native_area(gearX, top + 8, GEAR_WIDTH, 34, AREA_GEAR + index);
    (void)slot;
}

/* The mod's settings window over the list. */
/* only the rows that fit are drawn (from modalScroll), with a small scrollbar on the right; swipe, wheel
   and Up/Down scroll it. Hit areas keep the setting's own index, so taps on arrows and values still hit the right one. */
static void settings_window(void) {
    enum { WIDTH = SET_WIDTH, ENTRY = SET_ENTRY, GAP = SET_GAP, CHOICE = 170, ARROW_BOX = 40 };
    AppMod *m = &mods[rows[modal]];
    int n = m->nsettings, height = modal_height(n), rowsShown = modal_shown(n), bar = rowsShown < n ? 10 : 0, x, y;
    char shown[256], value[64];
    modal_clamp();
    x = W / 2 - WIDTH / 2, y = H / 2 - height / 2;
    app_native_fill(0, 0, W, H, 0, 150);
    app_native_panel(x, y, WIDTH, height);
    app_native_fit(m->name, NATIVE_FONT_LARGE, WIDTH - 40, shown, sizeof shown);
    app_native_text(shown, x + 20, y + 14, GOLD, NATIVE_FONT_LARGE, 0);
    app_native_fit(m->enabled ? m->description : "This mod is off: settings apply once it is on.", NATIVE_FONT_SMALL,
                   WIDTH - 40, shown, sizeof shown);
    app_native_text(shown, x + 20, y + 40, m->enabled ? WHITE : GREY, NATIVE_FONT_SMALL, 0);
    for (int i = modalScroll; i < n && i < modalScroll + rowsShown; i++) {
        AppModSetting *s = &m->settings[i];
        int top = y + 66 + (i - modalScroll) * (ENTRY + GAP), left = x + 12, right = x + WIDTH - 12 - bar;
        int choice = right - 8 - CHOICE;
        unsigned color = m->enabled ? WHITE : GREY;
        app_native_box(left, top, right - left, ENTRY, i == modalRow);
        app_native_fit(s->label[0] ? s->label : s->name, NATIVE_FONT_LARGE, choice - left - 20, shown, sizeof shown);
        app_native_text(shown, left + 12, top + (s->description[0] ? 1 : 13), color, NATIVE_FONT_LARGE, 0);
        if (s->description[0]) {
            app_native_fit(s->description, NATIVE_FONT_SMALL, choice - left - 20, shown, sizeof shown);
            app_native_text(shown, left + 12, top + 24, color, NATIVE_FONT_SMALL, 0);
        }
        if (s->type == 0) snprintf(value, sizeof value, "%s", s->value ? "ON" : "OFF");
        else if (s->type == 1) snprintf(value, sizeof value, "%d", s->value);
        else snprintf(value, sizeof value, "%s", s->value < s->nchoices ? s->choices[s->value] : "?");
        app_native_box(choice, top + 8, ARROW_BOX, 34, 0);
        app_native_box(choice + CHOICE - ARROW_BOX, top + 8, ARROW_BOX, 34, 0);
        arrow(choice + ARROW_BOX / 2 - 3, top + 25, 0, m->enabled ? WHITE : 0xad55);
        arrow(choice + CHOICE - ARROW_BOX / 2 + 3, top + 25, 1, m->enabled ? WHITE : 0xad55);
        app_native_fit(value, NATIVE_FONT_LARGE, CHOICE - 2 * ARROW_BOX - 4, shown, sizeof shown);
        app_native_text(shown, choice + CHOICE / 2, top + 14, m->enabled ? (s->type == 0 && !s->value ? GREY : VALUE) : GREY,
                        NATIVE_FONT_LARGE, 1);
        app_native_area(left, top, right - left, ENTRY, AREA_SET + i);
        app_native_area(choice, top + 8, ARROW_BOX, 34, AREA_LEFT + i);
        app_native_area(choice + CHOICE - ARROW_BOX, top + 8, ARROW_BOX, 34, AREA_RIGHT + i);
    }
    scrollbar(x + WIDTH - 18, y + 66, rowsShown * (ENTRY + GAP) - GAP, modalScroll, rowsShown, n);
    if (bar) { /* "4-9 of 12" next to Close, like the Mods list */
        snprintf(value, sizeof value, "%d-%d of %d", modalScroll + 1, modalScroll + rowsShown, n);
        app_native_text(value, x + 20, y + height - 40, WHITE, NATIVE_FONT_SMALL, 0);
    }
    app_native_button("Close", x + WIDTH - 136, y + height - 52, 120, 40, 0, 1, AREA_MODAL_CLOSE);
}

static void draw_mods(int x, int y) {
    char line[64];
    if (!loaded || !nmods) {
        app_native_text("No mods found (mods/builtin).", x + 24, y + LIST_TOP, WHITE, NATIVE_FONT_LARGE, 0);
        return;
    }
    clamp_scroll(nrows, LIST_ROWS);
    if (nrows > LIST_ROWS) {
        snprintf(line, sizeof line, "%d-%d of %d", scroll + 1, scroll + LIST_ROWS < nrows ? scroll + LIST_ROWS : nrows, nrows);
        app_native_text(line, x + 286, y + 392, WHITE, NATIVE_FONT_SMALL, 1);
    }
    for (int slot = 0; slot < LIST_ROWS && scroll + slot < nrows; slot++)
        mod_row(slot, scroll + slot, x, y + LIST_TOP + slot * LIST_PITCH);
    scrollbar(x + 428, y + LIST_TOP, LIST_ROWS * LIST_PITCH - (LIST_PITCH - LIST_HEIGHT), scroll, LIST_ROWS, nrows);
    if (nrows > LIST_ROWS) {
        app_native_button("Prev", x + 12, y + 380, 110, 40, 0, scroll > 0, modal < 0 ? AREA_PREV : -1);
        app_native_button("Next", x + 128, y + 380, 110, 40, 0, scroll + LIST_ROWS < nrows, modal < 0 ? AREA_NEXT : -1);
    }
}

/* Text pages (Controls, News, Quest Recovery): word-wrapped lines in the game's small font, scrolled. */
static int draw_lines(const char *source, int x, int y, int width, int first, int rows, int draw) {
    char line[512];
    int index = 0;
    for (const char *at = source; *at; index++) {
        int heading = *at == '#';
        at = app_native_line(at, NATIVE_FONT_SMALL, width, line, sizeof line);
        if (draw && index >= first && index < first + rows)
            app_native_text(heading ? line + strspn(line, "# ") : line, x, y + (index - first) * TEXT_PITCH,
                            heading ? GOLD : WHITE, NATIVE_FONT_SMALL, 0);
    }
    return index;
}

static void draw_text_page(const char *source, int x, int y, int width) {
    int total = draw_lines(source, 0, 0, width - 48, 0, 0, 0);
    char line[64];
    clamp_scroll(total, TEXT_ROWS);
    draw_lines(source, x + 24, y + LIST_TOP + 4, width - 48, scroll, TEXT_ROWS, 1);
    scrollbar(x + width - 20, y + LIST_TOP, TEXT_ROWS * TEXT_PITCH, scroll, TEXT_ROWS, total);
    if (total > TEXT_ROWS) {
        snprintf(line, sizeof line, "%d-%d of %d", scroll + 1, scroll + TEXT_ROWS < total ? scroll + TEXT_ROWS : total, total);
        app_native_text(line, x + 286, y + 392, WHITE, NATIVE_FONT_SMALL, 1);
        app_native_button("Prev", x + 12, y + 380, 110, 40, 0, scroll > 0, AREA_PREV);
        app_native_button("Next", x + 128, y + 380, 110, 40, 0, scroll + TEXT_ROWS < total, AREA_NEXT);
    }
}

#ifdef __ANDROID__
int port_input_pad_enabled(void) __attribute__((weak)); /* port/mods/input-host.c (controller_support) */
/* a game controller plugged in or paired right now (SDL2 on Android). */
static int pad_connected(void) {
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i)) return 1;
    return 0;
}
#endif

static int keyboard_lines(char *text, size_t size) {
    static const char *const names[BIND_ACTIONS] = {"Up", "Down", "Left", "Right", "Attack / confirm", "Back"};
    char keys[BIND_ACTIONS][BIND_KEYS][32];
    int n = 0;
    host_bindings(hostSettings.bindings, keys);
    for (int a = 0; a < BIND_ACTIONS; a++) {
        n += snprintf(text + n, size - (size_t)n, "%s: ", names[a]);
        for (int k = 0; k < BIND_KEYS && keys[a][k][0]; k++)
            n += snprintf(text + n, size - (size_t)n, "%s%s", k ? ", " : "", keys[a][k]);
        n += snprintf(text + n, size - (size_t)n, "\n");
    }
    return n;
}

static void draw_controls(int x, int y, int width) {
    char text[3000];
    int n = 0;
#ifdef __ANDROID__
    /* on the phone touch comes first, then the controller (only with one connected), keyboard last. */
    n += snprintf(text + n, sizeof text - (size_t)n,
                  "# Touch\nDirection pad: walk; double-tap a direction to dash\n"
                  "Right-hand buttons: attack and skills; the arrows switch skill bars\n"
                  "HUD icons: menus, maps and Save; HP/MP opens Character\n"
                  "Menus: tap to select, tap again to confirm\nTop-right arrow or phone Back: back\n"
                  "SYSTEM > Mods: this menu (the game pauses; Back closes it)\n"
                  "Title screen: NEWS and SAVES open News and Saves\nHold LOAD GAME on the title: crash report\n");
    if (pad_connected()) {
        n += snprintf(text + n, sizeof text - (size_t)n, "\n# Controller (default layout)\n");
        if (port_input_pad_enabled && !port_input_pad_enabled())
            n += snprintf(text + n, sizeof text - (size_t)n, "Turn on Game controllers in Mods, then restart the game\n");
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "Left stick / D-pad: walk / navigate; double-tap: dash\n"
                      "A: attack / confirm   B: skill 3 / back / skip\n"
                      "X / Y / R1 / R2: skills 1 / 2 / 4 / 5   L1: skill bar\n"
                      "Select: inventory (hold: journal)   Start: menu (hold: controls)\n"
                      "L3: save (hold: equip)   R3: map (hold: skills)\n"
                      "controller.cfg in the saves folder changes the layout\n");
    }
    n += snprintf(text + n, sizeof text - (size_t)n, "\n# Keyboard (if one is plugged in)\n");
    keyboard_lines(text + n, sizeof text - (size_t)n);
#else
    n = keyboard_lines(text, sizeof text);
    snprintf(text + n, sizeof text - (size_t)n,
             "\nMouse / touch: the original touch controls\nSYSTEM > Mods, F10: this menu (the game pauses; Esc closes it)\n"
             "F11, Alt+Enter: fullscreen\nF4: Saves (also on the title screen)");
#endif
    draw_text_page(text, x, y, width);
}

static void draw_recovery(int x, int y, int width) {
    draw_lines(offer, x + 24, y + LIST_TOP + 4, width - 48, 0, 8, 1);
    if (recoveryDone) return;
    app_native_button("Yes (Y)", x + 24, y + 240, 130, 40, 0, offerOk, offerOk ? AREA_YES : -1);
    app_native_button("No (N)", x + 170, y + 240, 130, 40, 0, 1, AREA_NO);
}

void app_overlay_draw(void *renderer) {
    SDL_Renderer *r = renderer;
    int width, x, y = H / 2 - 220, tabW;
    if (!menuOpen || !app_native_frame(1)) return;
    /* Mods keeps 0.1.32's 450-wide page; the text and Saves pages use the screen width (up to 760). */
    width = tab == TAB_MODS ? 450 : tab == TAB_SAVES || W - 48 < 760 ? W - 48 : 760;
    x = W / 2 - width / 2;
    if (tab == TAB_SAVES) x = 24, width = W - 48; /* app-saves.c lays out from the left edge */
    app_native_panel(x, y - 10, width, 460);
    tabW = (width - 24 - 4 * (TABS - 1)) / TABS;
    for (int t = 0; t < TABS; t++) {
        app_native_box(x + 12 + t * (tabW + 4), y + 8, tabW, 34, t == tab);
        app_native_text(tabNames[t], x + 12 + t * (tabW + 4) + tabW / 2, y + 11, t == tab ? GOLD : WHITE, /* centred */
                        NATIVE_FONT_SMALL, 1);
        app_native_area(x + 12 + t * (tabW + 4), y + 8, tabW, 34, AREA_TAB + t);
    }
    if (tab == TAB_MODS) draw_mods(x, y);
    else if (tab == TAB_CONTROLS) draw_controls(x, y, width);
    else if (tab == TAB_RECOVERY) draw_recovery(x, y, width);
    else if (tab == TAB_SAVES) app_saves_draw(r, W);
    else draw_text_page(appNews, x, y, width);
    if (status[0] && tab != TAB_SAVES) {
        char shown[256];
        app_native_fit(status, NATIVE_FONT_SMALL, width - 40, shown, sizeof shown);
        app_native_text(shown, x + 20, y + 426, GREEN, NATIVE_FONT_SMALL, 0);
    }
    app_native_button("Back", x + width - 132, y + 380, 120, 40, 0, 1, AREA_CLOSE);
    if (tab == TAB_MODS && modal >= 0 && modal < nrows) settings_window();
    app_native_present(r);
}
#else
void app_overlay_saves(const char *dir) { (void)dir; }
int app_overlay_event(const void *event) { return (void)event, 0; }
int app_overlay_active(void) { return 0; }
void app_overlay_draw(void *renderer) { (void)renderer; }
void app_overlay_show(int tab) { (void)tab; }
#endif
