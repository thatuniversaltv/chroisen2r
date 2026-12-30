/* the camera hooks that camera_zoom uses (host code, not recovered).

   The original has three camera distances (200, 150 and 100 percent). What the hooks add:
   - every scope computation runs the vanilla ChangeScope rule, then "scene_scope" and the "camera_scale"
     filter, which may replace the percent (the scoped view size follows: (size * 100 + p - 1) / p);
   - in the options menus (10, 11) a scope change first raises "options_changed";
   - each tick, before input, "scene_ready" lets the mod reconcile option byte and scope (it calls
     c2r_game_scope), and an option save requested by it is written when "options_write" allows;
   - the HUD zoom button raises "camera_control" (presets) instead of cycling the three original
     distances when the mod handles it; the mouse wheel raises it with notches;
   - the world view is scaled by "scene_scale" for percents other than 100/150/200.

   Here: ChangeScope (decomp/module-01/change-scope.c), Touch_Press (decomp/module-21/touch-press.c, HUD button 17) and
   DrawImageScale_MyInterpolation (decomp/module-24/color-change0.c) are link-time wraps (tools/src/port-build.ts
   DEFINITION_WRAPS renames the original definitions to C2R_orig_<name>); every caller is in another unit.
   The matched source is not edited. With no mod enabled each wrapper calls the original;
   with mods enabled and the camera filter returning the vanilla percent, ChangeScope is the original too.
   The wrappers and the C2R_orig_ references are weak: without the wrap list this file is dead code. */
#include "port-mods.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define C2R_PORT 1
#include "../../decomp/include/port-integer.h"
#include "../../decomp/include/frame-buffer.h"
#include "../../decomp/include/dungeon.h"
#include "../../decomp/include/geometry.h"
#include "../../decomp/include/graphics-state.h"
#include "../../decomp/include/map.h"
#include "../../decomp/include/options.h"

#define WEAK __attribute__((weak))

extern WEAK void C2R_orig_ChangeScope(int scope);
extern WEAK void C2R_orig_Touch_Press(int x, int y);
extern WEAK int port_menu_title_touch(int x, int y); /* port/mods/menu-title.c */
extern WEAK void C2R_orig_DrawImageScale_MyInterpolation(ScreenImage *image, int scale, ScreenImage *screen);
extern int GetMenuStateVal(int depth);
extern FrameBuffer *MC_grpCreateOffScreenFrameBuffer(int width, int height);
extern void DecideRelPos(void);
extern void SaveOption(void);

static int inTouchPress, touchOption, touchHandled;
static int saveRequest;   /* C2rGameView.option_save_request, kept between events */
static int opened;

/* ChangeScope's own rule, without side effects. */
static unsigned vanilla_percent(int menu, unsigned option) {
    if (menu == 3) return 150;
    if (option == 0) return 200;
    if (option == 1) return 150;
    if (option == 2) return ScreenSize.values[0] > cumap.width * 20 ? 150 : 100;
    return (unsigned)m_ScopeRate;
}

/* the map facts the mod needs to tell a room from the outdoors.
   LoadMap fills the image sets with the tiles, so they match cumap's size. */
static C2rMapFacts map_facts(void) {
    C2rMapFacts map;
    memset(&map, 0, sizeof map);
    map.known = cumap.width > 0 && cumap.height > 0;
    map.id = cumap.id;
    map.kind = cumap.kind;
    map.dungeon = MyDungeon.active == 1;
    memcpy(map.sets, cumap.imageSets, sizeof map.sets);
    return map;
}

/* The percent after "scene_scope" and the "camera_scale" filter; the vanilla percent when no mod changes it. */
static unsigned filtered_percent(unsigned percent, int menu, unsigned option) {
    C2rScope scope;
    C2rSceneEvent event;
    int extra[4], filtered;
    int width = ScreenSize.values[0], height = ScreenSize.values[1];
    scope.percent = percent;
    scope.width = (width * 100 + (int)percent - 1) / (int)percent;
    scope.height = (height * 100 + (int)percent - 1) / (int)percent;
    memset(&event, 0, sizeof event);
    event.operation = C2R_SCENE_SCOPE;
    event.scope = &scope;
    event.width = width;
    event.height = height;
    event.menu = menu;
    event.option = option;
    /* the world is drawn inside the tick, right after LoadMap's ChangeScope. The scope computation
       hands the mod the current map (refresh_map), so the first frame of a new map already has that map's
       fit clamp instead of the previous map's. */
    event.refresh_map = cumap.width > 0 && cumap.height > 0;
    event.columns = cumap.width;
    event.rows = cumap.height;
    event.map = map_facts();
    port_mods_event("scene_scope", &event);
    extra[0] = width;
    extra[1] = height;
    extra[2] = menu;
    extra[3] = (int)option;
    filtered = port_mods_filter_int("camera_scale", (int)scope.percent, 4, extra);
    if (filtered > 0 && filtered <= 10000) return (unsigned)filtered;
    return scope.percent;
}

/* ChangeScope's tail at a chosen percent (same statements as the original). */
static void apply_rate(unsigned percent) {
    m_ScopeRate = (int)percent;
    ScreenSize_Scoped.values[0] = (ScreenSize.values[0] * 100 + m_ScopeRate - 1) / m_ScopeRate;
    ScreenSize_Scoped.values[1] = (ScreenSize.values[1] * 100 + m_ScopeRate - 1) / m_ScopeRate;
    offScreenBuffer_Scoped.buffer = MC_grpCreateOffScreenFrameBuffer(ScreenSize_Scoped.values[0], ScreenSize_Scoped.values[1]);
    pOffScreenBuffer_Scoped.width = ScreenSize_Scoped.values[0];
    pOffScreenBuffer_Scoped.pixels = offScreenBuffer_Scoped.buffer->pixels;
    pOffScreenBuffer_Scoped.height = ScreenSize_Scoped.values[1];
    DecideRelPos();
}

static C2rGameView game_view(void) {
    C2rGameView view;
    int menu = GetMenuStateVal(0);
    memset(&view, 0, sizeof view);
    view.width = ScreenSize.values[0];
    view.height = ScreenSize.values[1];
    view.menu = menu;
    view.loaded = menu == 2 || menu == 3 || menu == 7 || menu == 16;
    view.world_loaded = view.loaded && cumap.width > 0;
    view.columns = cumap.width;
    view.rows = cumap.height;
    view.camera_option = MyOption.record.zoomLevel;
    view.option_save_request = saveRequest;
    view.scope.percent = (unsigned)m_ScopeRate;
    view.scope.width = ScreenSize_Scoped.values[0];
    view.scope.height = ScreenSize_Scoped.values[1];
    view.map = map_facts();
    return view;
}

static void apply_view(const C2rGameView *view) {
    MyOption.record.zoomLevel = (unsigned char)view->camera_option;
    saveRequest = view->option_save_request != 0;
}

static void scope_now(void);

/* c2r_game_scope (installed by port-mods.c): apply the mod's option byte, then rerun the scope. */
int port_draw_game_scope(C2rGameView *view) {
    if (!view) return 0;
    apply_view(view);
    scope_now();
    *view = game_view();
    view->error[0] = 0;
    return 1;
}

/* c2r_game_default_scope: the vanilla rule on a public scope. */
int port_draw_default_scope(C2rScope *scope, int width, int height, unsigned columns, int menu, unsigned option) {
    unsigned percent;
    if (!scope || width < 1 || height < 1) return 0;
    if (menu == 3 || option == 1) percent = 150;
    else if (option == 0) percent = 200;
    else if (option == 2) percent = (unsigned)width > columns * 20 ? 150 : 100;
    else percent = scope->percent;
    if (!percent) return 0;
    scope->percent = percent;
    scope->width = (width * 100 + (int)percent - 1) / (int)percent;
    scope->height = (height * 100 + (int)percent - 1) / (int)percent;
    return 1;
}

/* One scope computation: "options_changed" in the options menus, the vanilla rule, the camera filter, then
   the original ChangeScope (unchanged percent) or its tail at the new percent. */
static void scope_now(void) {
    static int trace = -1;
    int menu = GetMenuStateVal(0);
    unsigned option = MyOption.record.zoomLevel, vanilla, percent;
    if (menu == 10 || menu == 11) {
        C2rSceneEvent event;
        memset(&event, 0, sizeof event);
        event.operation = C2R_OPTIONS_CHANGED;
        event.result = 1;
        port_mods_event("options_changed", &event);
    }
    vanilla = vanilla_percent(menu, option);
    percent = filtered_percent(vanilla, menu, option);
    /* Both paths replace the scoped descriptor and its pixel pointer on every map.
       Retire the previous pair only after both globals point to the new buffer.
       The main canvas and the second offscreen buffer have separate lifetimes. */
    FrameBuffer *previous = offScreenBuffer_Scoped.buffer;
    if (percent == vanilla) C2R_orig_ChangeScope((int)option);
    else apply_rate(percent);
    if (previous && previous != offScreenBuffer_Scoped.buffer &&
        previous->pixels != pOffScreenBuffer_Scoped.pixels) {
        free(previous->pixels);
        free(previous);
    }
    if (trace < 0) trace = getenv("C2R_MODS_TRACE") != NULL;
    if (trace) fprintf(stderr, "mods trace: scope menu %d option %u vanilla %u -> %d\n", menu, option, vanilla, m_ScopeRate);
}

static void dispatch_scene(const char *name, C2rSceneEvent *event) {
    C2rGameView view = game_view();
    event->game = &view;
    port_mods_event(name, event);
    apply_view(&view);
}

/* The save folder for "settings_loaded", which port_draw_before_tick raises once. */
static char saveDirectory[4096];
void port_draw_open(const char *saveDir) {
    snprintf(saveDirectory, sizeof saveDirectory, "%s", saveDir ? saveDir : "");
    opened = 0;
}

/* 1 when the camera is at a distance the original does not have. */
static int custom_rate(void) { return m_ScopeRate != 100 && m_ScopeRate != 150 && m_ScopeRate != 200; }

/* Opt-in trace (C2R_MODS_TRACE): one line whenever the camera distance or menu changes. */
static void trace_rate(const char *where) {
    static int trace = -1, lastRate = -1, lastMenu = -1, lastOption = -1;
    int menu = GetMenuStateVal(0);
    if (trace < 0) trace = getenv("C2R_MODS_TRACE") != NULL;
    if (!trace || (m_ScopeRate == lastRate && menu == lastMenu && MyOption.record.zoomLevel == lastOption)) return;
    lastRate = m_ScopeRate, lastMenu = menu, lastOption = MyOption.record.zoomLevel;
    fprintf(stderr, "camera trace (%s): menu %d option %u rate %d map %dx%d mods %d\n", where, menu,
            (unsigned)MyOption.record.zoomLevel, m_ScopeRate, (int)cumap.width, (int)cumap.height, port_mods_active());
}

/* Before each tick: "settings_loaded" once, "scene_ready", then a requested option save. */
void port_draw_before_tick(void) {
    C2rSceneEvent event;
    trace_rate("before");
    if (!port_mods_active()) {
        /* Mods switched off at run time: go back from a custom distance to the option's own. */
        if (custom_rate() && GetMenuStateVal(0) == 2) C2R_orig_ChangeScope(MyOption.record.zoomLevel);
        return;
    }
    if (!opened) {
        opened = 1;
        memset(&event, 0, sizeof event);
        event.operation = C2R_SETTINGS_LOADED;
        event.directory = saveDirectory;
        event.result = 1;
        port_mods_event("settings_loaded", &event);
    }
    memset(&event, 0, sizeof event);
    event.operation = C2R_SCENE_READY;
    event.result = 1;
    dispatch_scene("scene_ready", &event);
    /* No mod handled it (camera_zoom is off, and the port never calls a disabled mod): drop a custom distance. */
    if (!event.handled && custom_rate() && GetMenuStateVal(0) == 2) scope_now();
    if (port_mods_filter_int("options_write", 0, 0, NULL) && saveRequest) {
        SaveOption();
        saveRequest = 0;
    }
    trace_rate("after");
}

/* The mouse wheel, for the SDL backends: notches > 0 (wheel up) zooms in, as in 0.1.32. */
int port_draw_camera_wheel(float notches) {
    C2rSceneEvent event;
    if (!port_mods_active()) return 1;
    memset(&event, 0, sizeof event);
    event.operation = C2R_CAMERA_CONTROL;
    event.wheel = 1;
    event.notches = notches;
    event.result = 1;
    dispatch_scene("camera_control", &event);
    return event.result;
}

WEAK void ChangeScope(int scope) {
    if (!port_mods_active()) {
        C2R_orig_ChangeScope(scope);
        return;
    }
    if (inTouchPress) {
        /* Touch_Press case 17: the HUD zoom button already stepped zoomLevel. Put the old value back and
           offer "camera_control"; when no mod handles it the original step is applied again. */
        C2rSceneEvent event;
        unsigned char stepped = MyOption.record.zoomLevel;
        MyOption.record.zoomLevel = (unsigned char)touchOption;
        memset(&event, 0, sizeof event);
        event.operation = C2R_CAMERA_CONTROL;
        dispatch_scene("camera_control", &event);
        if (event.handled) {
            touchHandled = 1;
            return;
        }
        MyOption.record.zoomLevel = stepped;
    }
    scope_now();
}

WEAK void Touch_Press(int x, int y) {
    if (port_menu_title_touch && port_menu_title_touch(x, y)) return; /* the title's NEWS and SAVES */
    if (!port_mods_active()) {
        C2R_orig_Touch_Press(x, y);
        return;
    }
    inTouchPress = 1;
    touchHandled = 0;
    touchOption = MyOption.record.zoomLevel;
    C2R_orig_Touch_Press(x, y);
    inTouchPress = 0;
    /* The button's SaveOption() already wrote the mod's option byte. */
    if (touchHandled) saveRequest = 0;
}

WEAK void DrawImageScale_MyInterpolation(ScreenImage *image, int scale, ScreenImage *screen) {
    if (port_mods_active() && image == &pOffScreenBuffer_Scoped && custom_rate() && screen) {
        C2rImage from, to;
        C2rSceneEvent event;
        from.width = image->width;
        from.height = image->height;
        from.pixels = image->pixels;
        to.width = screen->width;
        to.height = screen->height;
        to.pixels = screen->pixels;
        memset(&event, 0, sizeof event);
        event.operation = C2R_SCENE_SCALE;
        event.source = &from;
        event.screen = &to;
        event.value = (unsigned)m_ScopeRate;
        port_mods_event("scene_scale", &event);
        if (event.handled && event.result) return;
    }
    C2R_orig_DrawImageScale_MyInterpolation(image, scale, screen);
}
