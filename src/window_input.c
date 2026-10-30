#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__linux__)
#include <dlfcn.h>
#endif

// Only the GLFW ABI used here; the installed raylib archive supplies it.
// No headers or build products from a Til development checkout are needed.
typedef struct GLFWwindow GLFWwindow;
typedef struct GLFWmonitor GLFWmonitor;
typedef void (*EditorKeyCallback)(GLFWwindow *, int, int, int, int);
typedef void (*WindowCharModsCallback)(GLFWwindow *, unsigned int, int);
typedef void (*EditorCloseCallback)(GLFWwindow *);
typedef void (*EditorScrollCallback)(GLFWwindow *, double, double);
extern GLFWwindow *glfwGetCurrentContext(void);
extern EditorKeyCallback glfwSetKeyCallback(GLFWwindow *, EditorKeyCallback);
extern WindowCharModsCallback glfwSetCharModsCallback(GLFWwindow *, WindowCharModsCallback);
extern EditorCloseCallback glfwSetWindowCloseCallback(GLFWwindow *, EditorCloseCallback);
extern void glfwSetWindowShouldClose(GLFWwindow *, int);
extern GLFWmonitor **glfwGetMonitors(int *);
extern void glfwGetMonitorWorkarea(GLFWmonitor *, int *, int *, int *, int *);
extern void glfwGetWindowFrameSize(GLFWwindow *, int *, int *, int *, int *);
extern EditorScrollCallback glfwSetScrollCallback(GLFWwindow *, EditorScrollCallback);
extern int glfwGetKey(GLFWwindow *, int);
extern int glfwGetKeyScancode(int);
extern int glfwGetPlatform(void);
extern void glfwGetCursorPos(GLFWwindow *, double *, double *);

// Window-system facts for host placement; the sizing policy lives in Til.
void window_placement_data(int32_t monitor, int32_t *x, int32_t *y,
                           int32_t *width, int32_t *height, int32_t *left,
                           int32_t *top, int32_t *right, int32_t *bottom)
{
    int count = 0;
    GLFWmonitor **monitors = glfwGetMonitors(&count);
    if (monitor < 0 || monitor >= count) {
        fputs("Tiled: invalid monitor for window placement\n", stderr);
        abort();
    }
    glfwGetMonitorWorkarea(monitors[monitor], x, y, width, height);
    glfwGetWindowFrameSize(glfwGetCurrentContext(), left, top, right, bottom);
}

typedef struct { int key, mods, action; float x, y, dx, dy; } EditorKeyEvent;
static EditorKeyCallback raylib_key_callback;
static WindowCharModsCallback previous_char_mods_callback;
static EditorCloseCallback previous_close_callback;
static EditorScrollCallback previous_scroll_callback;
static EditorKeyEvent current_event;
static EditorKeyEvent *events;
static size_t count, capacity, cursor;

#if defined(__linux__)
typedef struct { int max_keypermod; unsigned char *modifiermap; } EditorModifierMap;
static void *modifier_library, *modifier_display;
static EditorModifierMap *(*modifier_map)(void *);
static int (*modifier_map_free)(EditorModifierMap *);
static unsigned int (*modifier_keysym)(void *, unsigned long);
static int (*modifier_display_close)(void *);
static int (*modifier_pending)(void *);
static int (*modifier_next_event)(void *, void *);
static int (*modifier_refresh)(void *);
static int editor_x11_modifiers(GLFWwindow *window)
{
    if (glfwGetPlatform() != 0x00060004) return -1; /* GLFW_PLATFORM_X11 */
    if (!modifier_library) {
        modifier_library = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        if (!modifier_library) return -1;
        void *(*open_display)(const char *) = (void *(*)(const char *))dlsym(modifier_library, "XOpenDisplay");
        modifier_map = (EditorModifierMap *(*)(void *))dlsym(modifier_library, "XGetModifierMapping");
        modifier_map_free = (int (*)(EditorModifierMap *))dlsym(modifier_library, "XFreeModifiermap");
        modifier_keysym = (unsigned int (*)(void *, unsigned long))dlsym(modifier_library, "XkbKeysymToModifiers");
        modifier_display_close = (int (*)(void *))dlsym(modifier_library, "XCloseDisplay");
        modifier_pending = (int (*)(void *))dlsym(modifier_library, "XPending");
        modifier_next_event = (int (*)(void *, void *))dlsym(modifier_library, "XNextEvent");
        modifier_refresh = (int (*)(void *))dlsym(modifier_library, "XRefreshKeyboardMapping");
        if (open_display && modifier_map && modifier_map_free && modifier_keysym && modifier_display_close && modifier_pending && modifier_next_event && modifier_refresh) modifier_display = open_display(NULL);
    }
    if (!modifier_display) return -1;
    while (modifier_pending(modifier_display) > 0) {
        long event[24]; /* XEvent's public ABI is a 24-long union. */
        modifier_next_event(modifier_display, event);
        if (*(int *)event == 34) modifier_refresh(event); /* MappingNotify */
    }
    EditorModifierMap *map = modifier_map(modifier_display);
    if (!map) return -1;
    unsigned int mask = 0;
    // GLFW tokens track physical keys; the current X modifier map supplies
    // their logical roles. Query client key state here to preserve event order,
    // including a Control release already queued after this wheel event.
    for (int key = 32; key <= 348; ++key) {
        if (glfwGetKey(window, key) != 1) continue;
        int code = glfwGetKeyScancode(key);
        for (int mod = 0; mod < 8; ++mod)
            for (int i = 0; i < map->max_keypermod; ++i)
                if (map->modifiermap[mod * map->max_keypermod + i] == code) mask |= 1u << mod;
    }
    modifier_map_free(map);
    unsigned int alt = modifier_keysym(modifier_display, 0xffe9) | modifier_keysym(modifier_display, 0xffea);
    unsigned int super = modifier_keysym(modifier_display, 0xffeb) | modifier_keysym(modifier_display, 0xffec);
    return ((mask & 1u) ? 1 : 0) | ((mask & 4u) ? 2 : 0) |
           ((mask & alt) ? 4 : 0) | ((mask & super) ? 8 : 0);
}
#endif

static int editor_wheel_modifiers(GLFWwindow *window)
{
#if defined(__linux__)
    int mapped = editor_x11_modifiers(window);
    if (mapped >= 0) return mapped;
#endif
    int mods = 0;
    for (int bit = 0; bit < 4; ++bit)
        if (glfwGetKey(window, 340 + bit) == 1 || glfwGetKey(window, 344 + bit) == 1) mods |= 1 << bit;
    return mods;
}

static void editor_push_event(int key, int mods, int action)
{
    if (count == capacity) {
        size_t next_capacity = capacity ? capacity * 2 : 32;
        EditorKeyEvent *next = realloc(events, next_capacity * sizeof(*events));
        if (!next) { fputs("Tiled: keyboard queue allocation failed\n", stderr); abort(); }
        events = next;
        capacity = next_capacity;
    }
    events[count++] = (EditorKeyEvent){.key = key, .mods = mods, .action = action};
}

static void editor_scroll_callback(GLFWwindow *window, double dx, double dy)
{
    if (previous_scroll_callback) previous_scroll_callback(window, dx, dy);
    double x, y;
    glfwGetCursorPos(window, &x, &y);
    editor_push_event(1, editor_wheel_modifiers(window), 6);
    events[count - 1].x = (float)x; events[count - 1].y = (float)y;
    events[count - 1].dx = (float)dx; events[count - 1].dy = (float)dy;
}

static void editor_key_callback(GLFWwindow *window, int key, int scancode,
                                int action, int mods)
{
    raylib_key_callback(window, key, scancode, action, mods);
    if (action == 0 || key <= 0) return;
    editor_push_event(key, mods, action);
}

static void window_char_callback(GLFWwindow *window, unsigned int codepoint, int mods)
{
    if (previous_char_mods_callback) previous_char_mods_callback(window, codepoint, mods);
    // Action 3 distinguishes text from GLFW press/repeat. Retaining callback
    // order keeps a prompt's opening key, typed text and Enter unambiguous.
    // Unlike the plain char callback, this also delivers Alt-modified text.
    // Raylib's original plain callback remains installed for its own queue.
    editor_push_event((int)codepoint, mods, 3);
}

static void editor_window_close_callback(GLFWwindow *window)
{
    // GLFW allows no close callback. Its close flag is set before this call;
    // defer that decision until earlier queued text has reached the buffers.
    if (previous_close_callback) previous_close_callback(window);
    glfwSetWindowShouldClose(window, 0);
    editor_push_event(1, 0, 4);
}

void window_init_input(void)
{
    GLFWwindow *window = glfwGetCurrentContext();
    if (!window) { fputs("Tiled: no GLFW window\n", stderr); abort(); }
    raylib_key_callback = glfwSetKeyCallback(window, editor_key_callback);
    if (!raylib_key_callback) { fputs("Tiled: no raylib key callback\n", stderr); abort(); }
    previous_char_mods_callback = glfwSetCharModsCallback(window, window_char_callback);
    previous_close_callback = glfwSetWindowCloseCallback(window, editor_window_close_callback);
    previous_scroll_callback = glfwSetScrollCallback(window, editor_scroll_callback);
}

int32_t window_next_event(int32_t *mods, int32_t *action)
{
    if (cursor == count) { cursor = count = 0; *mods = *action = 0; return 0; }
    EditorKeyEvent event = events[cursor++];
    current_event = event;
    *mods = event.mods;
    *action = event.action;
    return event.key;
}

void window_event_pointer(float *x, float *y, float *dx, float *dy)
{
    *x = current_event.x; *y = current_event.y;
    *dx = current_event.dx; *dy = current_event.dy;
}

void window_close_input(void)
{
    glfwSetKeyCallback(glfwGetCurrentContext(), raylib_key_callback);
    glfwSetCharModsCallback(glfwGetCurrentContext(), previous_char_mods_callback);
    glfwSetWindowCloseCallback(glfwGetCurrentContext(), previous_close_callback);
    glfwSetScrollCallback(glfwGetCurrentContext(), previous_scroll_callback);
    free(events);
#if defined(__linux__)
    if (modifier_display) modifier_display_close(modifier_display);
    if (modifier_library) dlclose(modifier_library);
    modifier_display = modifier_library = NULL;
#endif
    events = NULL;
    cursor = count = capacity = 0;
}
