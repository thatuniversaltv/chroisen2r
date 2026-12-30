/* Build with -O2 -DC2R_HOST_SDL=3 -Iport/host -Iport/launcher and SDL3 (headers and library).
   Use the real overlay and substitute an empty canvas with a stack of hit rectangles. */
#include "../app/app-overlay.c"
#include <assert.h>

static struct Area { int x, y, w, h, id; } areas[64];
static int count;
void app_native_area(int x,int y,int w,int h,int id) {
    assert(count < 64);
    areas[count++] = (struct Area){x,y,w,h,id};
}
int app_native_hit(int x,int y) {
    for (int i = count; i--;) {
        struct Area a = areas[i];
        if (x >= a.x && x < a.x+a.w && y >= a.y && y < a.y+a.h) return a.id;
    }
    return -1;
}
static void tap(int x,int y) {
    SDL_Event e;
    SDL_zero(e);
    e.button.x = x;
    e.button.y = y;
    e.button.button = SDL_BUTTON_LEFT;
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    assert(app_overlay_event(&e));
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    assert(app_overlay_event(&e));
}
int main(void) {
    menuOpen = loaded = 1;
    for (nmods = 1; nmods <= APP_MAX_MODS; nmods++) {
        memset(mods,0,sizeof mods);
        build_rows();
        for (int i = 0; i < nmods; i++) {
            mods[i].nsettings = 1;
            scroll = i;
            count = 0;
            draw_mods(175,20);
            int y = 101 + (i-scroll)*LIST_PITCH;
            tap(550,y);
            assert(selected == i && modal == -1 && mods[i].enabled);
            tap(490,y);
            assert(selected == i && modal == i && mods[i].enabled);
            modal = -1;
        }
    }
    puts("all switches and gears passed");
    return 0;
}

int port_width(void) { return 800; }
const char *getDocumentFolder(void) { return "."; }
const char *launcher_self(const char *s) { return s; }
const char *app_mods_dir(const char *s) { return NULL; }
int app_mods_load_saves(const char *a,const char *b,int (*c)(const char *),AppMod *d,int n) { return 0; }
int app_mods_save_saves(const char *a,const AppMod *b,int c,char *d,size_t n) { return 1; }
void app_saves_open(const char *s) {}
int app_saves_event(const SDL_Event *e) { return 0; }
void app_native_begin(void) {}
void app_native_end(void) {}
void app_native_box(int x,int y,int w,int h,int s) {}
void app_native_fill(int x,int y,int w,int h,unsigned c,int a) {}
void app_native_text(const char *s,int x,int y,unsigned c,int f,int a) {}
int app_native_text_width(const char *s,int f) { return 0; }
void app_native_fit(const char *s,int f,int w,char *o,size_t n) { *o=0; }
void app_native_chevron(int x,int y,unsigned c) {}
void app_native_button(const char *s,int x,int y,int w,int h,int a,int b,int id) {}
int app_native_frame(int blur) { return 0; }
