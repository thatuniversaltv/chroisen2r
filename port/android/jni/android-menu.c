/* Android entry points of the in-game menu. Android draws the same game-styled menu as the desktop
   (port/app/app-overlay.c, app-native.c, app-saves.c on the SDL2 backend; port/host/backend-sdl.c pauses the game
   while it is open and Back closes it). Its Saves tab exports and imports through
   SaveManagerActivity's document picker and writes crash reports through CrashReportActivity, both started here by
   class name, so SDL's thread never needs FindClass for an app class. Everything runs on SDL's thread. */
#include <SDL2/SDL.h>
#include <jni.h>
#include <stdio.h>

extern void app_overlay_show(int tab);
enum { TAB_MODS = 0, TAB_NEWS = 2, TAB_SAVES = 4 };

/* The desktop menu's News text (port/app/changelog.inc; desktop: port/app/app-cli.c). */
const char *const appNews =
#include "../../app/changelog.inc"
    ;

#ifndef C2R_RELEASE_VERSION
#define C2R_RELEASE_VERSION "0.3.5"
#endif
const char *app_version(void) { return C2R_RELEASE_VERSION; }

/* Deleting a slot (app-saves.c) restarts the game, as on the desktop: the game stops after the backup, then
   android-main.c lets go of the profile lock and opens RestartActivity, which waits for this process to end and
   brings the launcher back up fresh, so the title reads the saves again. */
static int restart;
void app_request_restart(void) {
    SDL_Event quit;
    SDL_zero(quit);
    quit.type = SDL_QUIT;
    restart = 1;
    SDL_PushEvent(&quit);
}
int app_restart_requested(void) { return restart; }

/* the SYSTEM tab's Mods button (port/mods/menu-system.c), on SDL's thread inside the game tick. */
void C2R_AndroidOpenMods(void) { app_overlay_show(TAB_MODS); }

/* the title's NEWS and SAVES buttons (port/mods/menu-title.c): page 1 = Saves, 2 = News. */
void C2R_AndroidOpenTitlePage(int page) { app_overlay_show(page == 1 ? TAB_SAVES : TAB_NEWS); }

/* Starts io.github.chroisen2r.exact.<name> with an optional intent action. */
static void start_activity(const char *name, const char *action) {
    JNIEnv *env = SDL_AndroidGetJNIEnv();
    jobject activity, intent, package, cls, verb;
    jclass intentClass, contextClass;
    jmethodID init, setClassName, setAction, getPackageName, start;
    char full[128];
    if (!env || !(activity = (jobject)SDL_AndroidGetActivity())) return;
    intentClass = (*env)->FindClass(env, "android/content/Intent");
    contextClass = (*env)->FindClass(env, "android/content/Context");
    if (!intentClass || !contextClass) goto done;
    init = (*env)->GetMethodID(env, intentClass, "<init>", "()V");
    setClassName = (*env)->GetMethodID(env, intentClass, "setClassName",
                                       "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
    setAction = (*env)->GetMethodID(env, intentClass, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;");
    getPackageName = (*env)->GetMethodID(env, contextClass, "getPackageName", "()Ljava/lang/String;");
    start = (*env)->GetMethodID(env, contextClass, "startActivity", "(Landroid/content/Intent;)V");
    if (!init || !setClassName || !setAction || !getPackageName || !start) goto done;
    snprintf(full, sizeof full, "io.github.chroisen2r.exact.%s", name);
    intent = (*env)->NewObject(env, intentClass, init);
    package = (*env)->CallObjectMethod(env, activity, getPackageName);
    cls = (*env)->NewStringUTF(env, full);
    if (intent && package && cls) {
        (*env)->CallObjectMethod(env, intent, setClassName, package, cls);
        if (action && (verb = (*env)->NewStringUTF(env, action))) (*env)->CallObjectMethod(env, intent, setAction, verb);
        (*env)->CallVoidMethod(env, activity, start, intent);
    }
done:
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, activity);
}

/* the Saves tab's Export / Import rows: SaveManagerActivity (the document-picker save manager) with
   ACTION_CREATE_DOCUMENT (export) or ACTION_OPEN_DOCUMENT (import). */
void C2R_AndroidSaveManager(int import) {
    start_activity("SaveManagerActivity",
                   import ? "android.intent.action.OPEN_DOCUMENT" : "android.intent.action.CREATE_DOCUMENT");
}

/* hold LOAD GAME on the title (port/mods/menu-title.c) and the Saves tab's crash report row = crash report
   with saves: CrashReportActivity brings up the document picker and writes the ZIP. */
void C2R_AndroidCrashReport(void) { start_activity("CrashReportActivity", NULL); }

/* The interactive SDL2 backend polls through here (CMakeLists.txt); the menu itself no longer needs a hook. */
int C2R_AndroidPollEvent(SDL_Event *event) { return SDL_PollEvent(event); }
