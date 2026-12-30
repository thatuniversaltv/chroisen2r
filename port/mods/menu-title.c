/* the title screen's NEWS and SAVES buttons, as in 0.1.32 (host code, not recovered).

   After the original title menu (menu 6) two boxes are drawn at the top left, over the original's Google
   Play Games ribbon. NEWS is I_TouchUI[50]'s size at (m_scale * 10, m_scale * 10): an opaque
   0x1082 backing, the I_Default24[8] frame (DrawUIBox24 mode 2), I_MainUI24[4] (the Quest scroll) scaled smoothly
   and centred 6 px below the top, and "NEWS" 30 px above the bottom. SAVES sits m_scale * 6 below it, as wide and
   max(m_scale * 22, 44) high, with the same backing and frame and "SAVES" centred. A press on either opens its
   page unless the save-slot list (title states 8 and 9) is up. Neither moves with the screen width: both stay
   anchored at the top left.

   With the buttons, as in 0.1.33: the version line "Chroisen2R <version>" at the bottom right and no touch HUD
   on the title (port_menu_title_hud). Android gets SAVES too (0.1.32 Android had NEWS only), for phones
   without F4.

   The buttons are shortcuts into the port's in-game menu: NEWS opens it on its News tab and SAVES on its Saves
   tab (desktop: port/app/app-overlay.c app_overlay_show; Android: port/android/jni/android-menu.c
   C2R_AndroidOpenTitlePage). DrawTitleMenu is a link-time wrap (tools/src/port-build.ts
   DEFINITION_WRAPS renames the selected definition to C2R_orig_DrawTitleMenu); the matched source is not edited.
   The wrapper and the C2R_orig_ reference are weak, so a build without the wrap list keeps the matched
   definition. Presses arrive through the existing Touch_Press wrapper (port/mods/draw-camera.c), the L key and
   the pad's Select button through port/mods/input-host.c. With the loader off (--no-mods) nothing is drawn and
   every input goes to the game unchanged. */
#include <stdio.h>
#include <string.h>
#define C2R_PORT 1
#include "../../decomp/include/port-integer.h"
#include "../../decomp/include/wine-drawing.h"
#include "../../decomp/include/geometry.h"
#include "../../decomp/include/graphics-globals.h"
#include "../../decomp/include/image.h"
#include "../../decomp/include/frame-buffer.h"
#include "port-mods.h"

#define WEAK __attribute__((weak))

enum {
    BACKING = 0x1082,  /* the boxes' opaque backing colour */
    WHITE = 0xffff,    /* TextDraw colour 1 */
    NO_OUTLINE = 0xf81f,
    FONT_LABEL = 3,    /* TextDraw font kind */
    LABEL_BAND = 30,
    VERSION_GAP = 2,          /* between the version line and the original's version digits */
    VERSION_TEXT_HEIGHT = 24,
    SCROLL_SIZE = 40,  /* I_MainUI24[4] is 40 x 40 */
    ICON_MAX = 80,
    TAB_NEWS = 2,      /* app-overlay.h: 2 News, 4 Saves */
    TAB_SAVES = 4,
    PAGE_SAVES = 1,    /* C2R_AndroidOpenTitlePage */
    PAGE_NEWS = 2
};

extern WEAK void C2R_orig_DrawTitleMenu(void);
extern WEAK int port_mods_loader_on(void);
extern WEAK void app_overlay_show(int tab);
extern WEAK void C2R_AndroidOpenTitlePage(int page);
extern WEAK void port_event(int event, int x, int y);             /* port/host/main.c */
extern WEAK unsigned long long port_virtual_ms(void);
extern WEAK void app_saves_crash_report(void);                     /* port/app/app-saves.c (desktop) */
extern WEAK void C2R_AndroidCrashReport(void);                     /* port/android/jni/android-menu.c */
extern int GetTouchArea(int x, int y);
extern unsigned char MyOption[150];
#if defined(C2R_APP_SHELL) || defined(__ANDROID__)
/* port/app/app-cli.c (desktop app shell): C2R_RELEASE_VERSION when the build passes it, else "0.3.5-dev".
   Android: port/android/jni/android-menu.c, linked into the same library (one version string there). */
extern const char *app_version(void);
#else
#ifndef C2R_RELEASE_VERSION
#define C2R_RELEASE_VERSION "0.3.5" /* a build without the app shell */
#endif
static const char *app_version(void) { return C2R_RELEASE_VERSION; }
#endif

extern Image24 I_Default24[100];
extern Image24 I_MainUI24[139];
extern Image24 I_TouchUI[51];
extern int GetMenuStateVal(int);
extern int GetMenuStateDepth(void);
extern void DrawUIBox24(Image24 *, int, int, int, int, int);
extern void TextDraw(const char *, int, int, int, int, int, int);

static int loader_on(void) { return port_mods_loader_on && port_mods_loader_on(); }

static void open_page(int tab, int page) {
    if (C2R_AndroidOpenTitlePage) C2R_AndroidOpenTitlePage(page);
    else if (app_overlay_show) app_overlay_show(tab);
}

void port_menu_title_news(void) { open_page(TAB_NEWS, PAGE_NEWS); }

/* DrawUI's touch controls on the title (GetDpadFuncVal(6) = 0x1c000: the pad at touchPositions[19] 0x4000 and the
   buttons at [20] 0x8000 and [21] 0x10000). 0.1.32 and 0.1.33 showed no touch HUD on the title (desktop and
   Android), so with the loader on DrawUI draws none of them there. Only the drawing changes
   (port/mods/input-host.c C2R_GetDpadFuncValHud); the touch areas stay as the original sets them.
   Android keeps the top-right back arrow (0x10000). Its touch area is live on every title screen and
   Android has no ESC/BACKSPACE key hints, so hiding it left an invisible but working back button. */
#ifdef __ANDROID__
#define TITLE_HUD_HIDDEN (0x4000 | 0x8000)
#else
#define TITLE_HUD_HIDDEN (0x4000 | 0x8000 | 0x10000)
#endif
int port_menu_title_hud(int funcs) { return loader_on() ? funcs & ~TITLE_HUD_HIDDEN : funcs; }

/* The NEWS box, and the SAVES box below it. */
static void news_rect(int *x, int *y, int *w, int *h) {
    *x = m_scale * 10;
    *y = m_scale * 10;
    *w = I_TouchUI[50].width > 0 ? I_TouchUI[50].width : m_scale * 48;
    *h = I_TouchUI[50].height > 0 ? I_TouchUI[50].height : m_scale * 48;
}
static void saves_rect(int *x, int *y, int *w, int *h) {
    int cornerH;
    news_rect(x, y, w, &cornerH);
    *y += cornerH + m_scale * 6;
    *h = m_scale * 22 > 44 ? m_scale * 22 : 44;
}
static int inside(int px, int py, int x, int y, int w, int h) { return px >= x && px < x + w && py >= y && py < y + h; }

static void cover(ScreenImage *screen, int x, int y, int w, int h) {
    unsigned short *pixels = screen->pixels;
    int row, col;
    for (row = 0; row < h; row++)
        if (y + row >= 0 && y + row < screen->height)
            for (col = 0; col < w; col++)
                if (x + col >= 0 && x + col < screen->width) pixels[(y + row) * screen->width + x + col] = BACKING;
}

/* The Quest scroll (I_MainUI24[4]) scaled bilinearly to size x size and blended into the screen with the original
   Image24 blitter's 1/32 alpha steps. Port Image24: width * height palette indices, then width * height alpha bytes. */
static void scroll_icon(ScreenImage *screen, int x, int y, int size) {
    const Image24 *scroll = &I_MainUI24[4];
    const unsigned char *index = (const unsigned char *)scroll->pixels, *alpha;
    unsigned short *pixels = screen->pixels;
    int row, col, k;
    if (!index || !scroll->palette || scroll->width != SCROLL_SIZE || scroll->height != SCROLL_SIZE) return;
    alpha = index + SCROLL_SIZE * SCROLL_SIZE;
    for (row = 0; row < size; row++)
        for (col = 0; col < size; col++) {
            int fx = ((col * 2 + 1) * SCROLL_SIZE * 128) / (size * 2) - 64;
            int fy = ((row * 2 + 1) * SCROLL_SIZE * 128) / (size * 2) - 64;
            int x0, y0, ax, ay, x1, y1, idx[4], wt[4], r = 0, g = 0, b = 0, a = 0, level;
            unsigned out, dst, blend;
            if (fx < 0) fx = 0;
            if (fy < 0) fy = 0;
            x0 = fx >> 7, y0 = fy >> 7, ax = fx & 127, ay = fy & 127;
            x1 = x0 < SCROLL_SIZE - 1 ? x0 + 1 : SCROLL_SIZE - 1, y1 = y0 < SCROLL_SIZE - 1 ? y0 + 1 : SCROLL_SIZE - 1;
            idx[0] = y0 * SCROLL_SIZE + x0, idx[1] = y0 * SCROLL_SIZE + x1;
            idx[2] = y1 * SCROLL_SIZE + x0, idx[3] = y1 * SCROLL_SIZE + x1;
            wt[0] = (128 - ax) * (128 - ay), wt[1] = ax * (128 - ay), wt[2] = (128 - ax) * ay, wt[3] = ax * ay;
            for (k = 0; k < 4; k++) {
                unsigned c = scroll->palette[index[idx[k]]];
                int w = wt[k] * alpha[idx[k]];
                r += (int)((c >> 11) & 31) * w, g += (int)((c >> 5) & 63) * w, b += (int)(c & 31) * w, a += w;
            }
            if (a <= 0 || x + col < 0 || x + col >= screen->width || y + row < 0 || y + row >= screen->height)
                continue;
            out = (unsigned)((r / a) << 11 | (g / a) << 5 | (b / a));
            level = (a / (128 * 128)) >> 3;
            if (!level) continue;
            dst = pixels[(y + row) * screen->width + x + col];
            blend = ((dst | dst << 16) & 0x07e0f81f) * (unsigned)(32 - level) + (unsigned)level * ((out | out << 16) & 0x07e0f81f);
            blend >>= 5;
            pixels[(y + row) * screen->width + x + col] = (unsigned short)((blend & 0xf81f) | ((blend & 0x07e00000) >> 16));
        }
}

/* "Chroisen2R <version>" in font kind 3, white, right-aligned on the original
   version digits' right edge (width - m_scale * 51 + m_scale * 40 + 14) and 2 + 24 px above their top
   (height - m_scale * 14). Drawn on the title menu only; 0.1.33 also faded it in on the title before the menu,
   which is not reproduced. */
static void version_label(const ScreenImage *screen) {
    char label[64];
    const char *version = app_version();
    int right = screen->width - m_scale * 51 + m_scale * 40 + 14;
    int top = screen->height - m_scale * 14;
    snprintf(label, sizeof label, "Chroisen2R %s", version);
    if (screen->width < screen->height) return; /* the port's canvas is always landscape */
    TextDraw(label, right, top - VERSION_GAP - VERSION_TEXT_HEIGHT, WHITE, NO_OUTLINE, FONT_LABEL, 2);
}

/* CONTINUE held for HOLD_MS exports a crash report ZIP (saves + logs); a shorter press
   is the normal Continue. The press on CONTINUE (title states 6/7, touch area 1, no popup) is held back in the
   host's pointer seam (port/mods/input-host.c port_input_pointer); each DrawTitleMenu frame checks the time; at
   the release a short press is replayed through port_event(23) at the press position just before the release
   goes on, so the game sees press + release as before. Loader on only. */
enum { HOLD_MS = 1000, AREA_CONTINUE = 1, KEY_SELECT = -5, STATE_LOAD_GAME = 7 };
static int holding, holdFired, holdX, holdY;
static unsigned long long holdStart;
/* the same hold with the key or pad button that selects LOAD GAME (KeyTitleMenu: KEY_SELECT at menu
   depth 1, value 7 = LOAD GAME highlighted, which exists only with a save). Kept apart from the pointer hold. */
static int keyHolding, keyFired;
static unsigned long long keyStart;

static void crash_report(void) {
    if (C2R_AndroidCrashReport) C2R_AndroidCrashReport();
    else if (app_overlay_show && app_saves_crash_report) app_overlay_show(TAB_SAVES), app_saves_crash_report();
}

static void continue_hold_tick(void) {
    if (keyHolding && !keyFired && port_virtual_ms && port_virtual_ms() - keyStart >= HOLD_MS) {
        keyFired = 1;
        crash_report();
    }
    if (!holding || holdFired || !port_virtual_ms || port_virtual_ms() - holdStart < HOLD_MS) return;
    holdFired = 1;
    crash_report();
}

static int exporter_linked(void) { return C2R_AndroidCrashReport || (app_overlay_show && app_saves_crash_report); }

static int on_continue(int px, int py) {
    PortGameState s;
    int state, x = px, y = py;
    if (!loader_on() || !port_event || !port_virtual_ms) return 0;
    if (!exporter_linked()) return 0;
    port_game_state(&s);
    if (s.menu != 6 || s.popup) return 0;
    state = GetMenuStateVal(1);
    if (state != 6 && state != 7) return 0;
    if (MyOption[103] == 1) x = py, y = FullScreenSize.values[1] - px; /* port_event's rotation */
    return GetTouchArea(x, y) == AREA_CONTINUE;
}

/* Events 23 press, 24 release, 25 move (raw host coordinates). Returns 1 when the event is used here. */
int port_menu_title_pointer(int event, int x, int y) {
    if (event == 23) {
        if (!on_continue(x, y)) return 0;
        holding = 1, holdFired = 0, holdX = x, holdY = y, holdStart = port_virtual_ms();
        return 1;
    }
    if (!holding) return 0;
    if (event == 25) return 1;
    if (event != 24) return 0;
    holding = 0;
    if (holdFired) return 1;
    port_event(23, holdX, holdY);
    return 0;
}

/* keypad events 2 (down) / 3 (up) on their way to port_event (keyboard through the SDL backends, the pad
   through port/mods/input-host.c). A KEY_SELECT down with LOAD GAME highlighted is held back; at the up a short press
   is replayed as event 2 just before the caller passes the up on, so KeyTitleMenu sees down + up as before. Returns
   1 when the event is used here. Only with the loader on and a crash report exporter linked. */
int port_menu_title_key(int event, int code) {
    PortGameState s;
    if (code != KEY_SELECT) return 0;
    if (event == 2) {
        keyHolding = 0;
        if (!loader_on() || !port_event || !port_virtual_ms || !exporter_linked()) return 0;
        port_game_state(&s);
        if (s.menu != 6 || s.popup || GetMenuStateDepth() != 1 || GetMenuStateVal(1) != STATE_LOAD_GAME) return 0;
        keyHolding = 1, keyFired = 0, keyStart = port_virtual_ms();
        return 1;
    }
    if (event != 3 || !keyHolding) return 0;
    keyHolding = 0;
    if (keyFired) return 1;
    port_event(2, KEY_SELECT, 0);
    return 0;
}

/* The original title menu, then the hold timer, the NEWS and SAVES boxes and the version line. */
WEAK void DrawTitleMenu(void) {
    ScreenImage *screen;
    int x, y, w, h, icon;
    C2R_orig_DrawTitleMenu();
    continue_hold_tick();
    if (!loader_on() || !(screen = getOffScreen()) || !screen->pixels) return;
    news_rect(&x, &y, &w, &h);
    cover(screen, x, y, w, h);
    if (I_Default24[8].pixels) DrawUIBox24(&I_Default24[8], x, y, w, h, 2);
    icon = h - LABEL_BAND - 6 < w - 16 ? h - LABEL_BAND - 6 : w - 16;
    if (icon > ICON_MAX) icon = ICON_MAX;
    if (icon >= 20) scroll_icon(screen, x + (w - icon) / 2, y + 6, icon);
    TextDraw("NEWS", x + w / 2, y + h - LABEL_BAND, WHITE, NO_OUTLINE, FONT_LABEL, 1);
    saves_rect(&x, &y, &w, &h);
    cover(screen, x, y, w, h);
    if (I_Default24[8].pixels) DrawUIBox24(&I_Default24[8], x, y, w, h, 2);
    TextDraw("SAVES", x + w / 2, y + h / 2 - 12, WHITE, NO_OUTLINE, FONT_LABEL, 1);
    version_label(screen);
}

/* A press on NEWS or SAVES at the title (no popup up, not in the save-slot list, states 8 and 9) opens its
   page and is not passed on to the game.
   Called first by the Touch_Press wrapper (port/mods/draw-camera.c): the original Touch_Press resolves its HUD
   touch areas before it reaches TouchTitleMenu, and one of them covers the SAVES box. Returns 1 when used. */
int port_menu_title_touch(int px, int py) {
    PortGameState s;
    int x, y, w, h, state;
    if (!loader_on()) return 0;
    port_game_state(&s);
    if (s.menu != 6 || s.popup) return 0;
    state = GetMenuStateVal(1);
    if (state == 8 || state == 9) return 0;
    news_rect(&x, &y, &w, &h);
    if (inside(px, py, x, y, w, h)) {
        open_page(TAB_NEWS, PAGE_NEWS);
        return 1;
    }
    saves_rect(&x, &y, &w, &h);
    if (inside(px, py, x, y, w, h)) {
        open_page(TAB_SAVES, PAGE_SAVES);
        return 1;
    }
    return 0;
}
