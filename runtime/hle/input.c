// Controller input: SDL keyboard/gamepad -> nn::hid Npad state.
//
// Both go through the player's bindings (runtime/hle/bindings.c, defaults there: keyboard Enter / Esc / X / Y = A / B /
// X / Y, Q/E = L/R, 1/3 = ZL/ZR, Tab / A = Plus / Minus, arrows d-pad, H / C / V left stick up / left / right, numpad
// 8/4/5/6 right stick; controller by position, Switch A = east). (EVERMAIDEN) Q = Plus now, W / E = L / R.
#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../nvn/nvn.h"
#include "../nvn/renderer.h"
#include "../settings.h"
#include "../pc.h"
#include "../input_bind.h"
#include "../rumble.h"
#include "../led.h"
#include "../ui/menu.h"

enum {
    BTN_A = 0, BTN_B, BTN_X, BTN_Y, BTN_LSTICK, BTN_RSTICK, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_PLUS, BTN_MINUS,
    BTN_LEFT, BTN_UP, BTN_RIGHT, BTN_DOWN
};

_Static_assert(BTN_DOWN == BIND_DOWN && BTN_ZL == BIND_ZL, "bindings follow the button bits");

static _Atomic uint64_t key_buttons, pad_buttons;
static _Atomic int32_t key_lx, key_ly, key_rx, key_ry, pad_lx, pad_ly, pad_rx, pad_ry;
static uint8_t keys_down[SDL_SCANCODE_COUNT];
static SDL_Gamepad *pad;
static _Atomic int64_t sampling;
static bool host_test;  // scripted runs must not vibrate the user's controller

// Guest IPC threads publish values; only the UI thread touches SDL's pad.
// The lock also makes paired value snapshots consistent with permission/reset.
static SDL_SpinLock rumble_lock;
static RumbleValue rumble_values[2];
static bool rumble_allowed = true;
static _Atomic uint64_t rumble_frame_ms;
static uint16_t rumble_last_lo, rumble_last_hi;
static uint64_t rumble_last_ms;
static bool rumble_warned;

static void rumble_clear(void) {
    SDL_LockSpinlock(&rumble_lock);
    memset(rumble_values, 0, sizeof rumble_values);
    SDL_UnlockSpinlock(&rumble_lock);
}
void input_rumble_send(uint32_t h, const RumbleValue *v) {
    int side = rumble_side(h);
    SDL_LockSpinlock(&rumble_lock);
    if (side < 0) { SDL_UnlockSpinlock(&rumble_lock); return; }
    if (rumble_allowed) rumble_values[side] = *v;
    SDL_UnlockSpinlock(&rumble_lock);
}
RumbleValue input_rumble_get(uint32_t h) {
    RumbleValue v = {0, 160, 0, 320};
    int side = rumble_side(h);
    SDL_LockSpinlock(&rumble_lock);
    if (side >= 0 && rumble_allowed) v = rumble_values[side];
    SDL_UnlockSpinlock(&rumble_lock);
    return v;  // requested value, not physical motor feedback
}
void input_rumble_permit(bool allowed) {
    SDL_LockSpinlock(&rumble_lock);
    rumble_allowed = allowed;
    if (!allowed) memset(rumble_values, 0, sizeof rumble_values);
    SDL_UnlockSpinlock(&rumble_lock);
}
bool input_rumble_permitted(void) {
    SDL_LockSpinlock(&rumble_lock);
    bool allowed = rumble_allowed;
    SDL_UnlockSpinlock(&rumble_lock);
    return allowed;
}
void input_rumble_poll(void) {
    uint64_t now = SDL_GetTicks();
    uint64_t last_frame = atomic_load(&rumble_frame_ms);
    uint16_t lo = 0, hi = 0;
    // Switch values are latched until changed: they contain no duration.
    // Renew SDL's 250 ms effect every 100 ms while frames are progressing.
    // A stalled render/UI thread therefore cannot leave an infinite effect.
    // This watchdog is a host policy, not a duration supplied by the game.
    bool suppress = (now > last_frame && now - last_frame > 250) || !pad || host_test || !g_settings.rumble || menu_is_open() ||
                    !SDL_GetKeyboardFocus();
    SDL_LockSpinlock(&rumble_lock);
    if (suppress) memset(rumble_values, 0, sizeof rumble_values);
    else if (rumble_allowed) {
        rumble_mix(rumble_values, &lo, &hi);
        int pct = g_settings.rumble_strength;  // (Controls tab: Intensity)
        if (pct > 0 && pct < 100) lo = (uint16_t)(lo * pct / 100), hi = (uint16_t)(hi * pct / 100);
    }
    SDL_UnlockSpinlock(&rumble_lock);
    if (pad && (lo != rumble_last_lo || hi != rumble_last_hi ||
                ((lo || hi) && now - rumble_last_ms >= 100))) {
        if (!SDL_RumbleGamepad(pad, lo, hi, (lo || hi) ? 250 : 0) && !rumble_warned) {
            LOG("[rumble] unavailable: %s\n", SDL_GetError());
            rumble_warned = true;  // keyboard/non-rumble pads are still usable
        }
        rumble_last_ms = now;
    }
    rumble_last_lo = lo; rumble_last_hi = hi;
}
void input_rumble_stop(void) {  // UI thread: also called before normal app exit
    rumble_clear();
    atomic_store(&rumble_frame_ms, 0);
    if (pad) SDL_RumbleGamepad(pad, 0, 0, 0);
    rumble_last_lo = rumble_last_hi = 0;
}
RT_ON_RESET(input_rumble_reset) {
    input_rumble_stop();
    input_rumble_permit(true);
}

// Controller light (runtime/led.h): the light bar of the game's controller shows Link's health. UI thread only.
// While the option is off (or nothing is in play) SDL_SetGamepadLED is never called: the one call that hands the
// light back is made when we stop owning it.
int game_in_play(void);                // hle/warp.c
int cheats_link_health(int *max);      // ui/cheats.mm
static SDL_JoystickID led_pad_id;      // the pad the state below is about
static bool led_capable, led_lit;      // it has an RGB light / we set its colour
static LedColor led_last;
static uint64_t led_last_ms, led_log_ms, led_hurt_ms;
static int led_prev_hp = -1, led_prev_max;

static void led_forget(void) { led_lit = false, led_prev_hp = -1, led_pad_id = 0; }
static void led_restore(const char *why) {
    if (led_lit && pad) {
        LedColor c = led_default_color(SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS4, SDL_GetGamepadPlayerIndex(pad));
        SDL_SetGamepadLED(pad, c.r, c.g, c.b);
        LOG("[led] %s: controller colour restored\n", why);
    }
    led_lit = false, led_prev_hp = -1;
}
void input_led_stop(void) { led_restore("quit"); }  // before exit / teardown
static void led_atexit(void) { led_restore("exit"); }
RT_ON_RESET(input_led_reset) { led_restore("reset"); }

void input_led_poll(void) {
    if (!pad || host_test) { led_forget(); return; }
    SDL_JoystickID id = SDL_GetGamepadID(pad);
    if (id != led_pad_id) {
        led_forget();
        led_pad_id = id;
        led_capable = SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
        if (led_capable) LOG("[led] %s has a light\n", SDL_GetGamepadName(pad));
    }
    if (!led_capable) return;
    if (!g_settings.controller_light) { led_restore("off"); return; }
    int max = 0, hp = game_in_play() ? cheats_link_health(&max) : -1;
    if (hp < 0 || max <= 0) { led_restore("not in play"); return; }
    uint64_t now = SDL_GetTicks();
    if (led_prev_hp >= 0 && hp < led_prev_hp && max == led_prev_max) led_hurt_ms = now;
    if (led_prev_hp < 0) led_hurt_ms = 0;  // (entering play: no flash)
    led_prev_hp = hp, led_prev_max = max;
    LedColor c = led_health_color(hp, max, now, led_hurt_ms ? now - led_hurt_ms : UINT64_MAX);
    if (led_lit && (led_equal(c, led_last) || now - led_last_ms < LED_MIN_INTERVAL_MS)) return;
    if (!SDL_SetGamepadLED(pad, c.r, c.g, c.b)) {
        LOG("[led] unavailable: %s\n", SDL_GetError());
        led_capable = false;
        return;
    }
    static bool registered;
    if (!registered) registered = true, atexit(led_atexit);
    if (!led_lit || now - led_log_ms >= 1000) {  // (the pulse changes it all the time: one line a second at most)
        LOG("[led] %d,%d,%d (health %d/%d quarter-hearts%s)\n", c.r, c.g, c.b, hp, max,
            led_hurt_ms && now - led_hurt_ms < LED_FLASH_MS ? ", hurt" : "");
        led_log_ms = now;
    }
    led_lit = true, led_last = c, led_last_ms = now;
}

// Host keys / buttons held by a test script (LARECOMP_HOST_INPUT, input_frame): they go through the bindings
static uint8_t test_keys[SDL_SCANCODE_COUNT];
static _Atomic uint32_t test_pad;
static _Atomic int32_t test_lx, test_ly;  // (a resting stick's drift: "lstick" in LARECOMP_HOST_INPUT)

static int held_key(int sc) { return sc > 0 && sc < SDL_SCANCODE_COUNT && (keys_down[sc] || test_keys[sc]); }

// (EVERMAIDEN) Mouse: the left button touches the screen (the Switch version takes touch), the right one is B, the middle
// one is left stick up, the side ones are B (back) / Y (forward: the system menu).
static _Atomic int32_t touch_x, touch_y;
static _Atomic int touch_down;
static _Atomic uint64_t touch_seq;  // presses so far (a new touch's Start attribute)
static _Atomic int touch_latch;      // polls a press still shows after a release (a click shorter than a frame)
static bool mouse_a, mouse_b, mouse_menu, mouse_mid, mouse_x1, mouse_x2;
static _Atomic uint64_t wheel_inject;  // a wheel notch routed by the current screen
static int eaten_key;  // (EVERMAIDEN) a key taken by the auto rate / auto off: not the game's while it is held
// (EVERMAIDEN) Esc pressed on the story screen with nothing over it opens the system menu (Y) while held, as in PC visual
// novels (the user's request: "Esc로도 메뉴 열기"); elsewhere - menus, backlog, title, movies - it stays B (back /
// close). Only while Esc is B's key; Backspace and right click are B everywhere (the story's "whole sentence at once").
static bool esc_menu;
// (EVERMAIDEN) Ctrl or Shift held on its own fast-forwards (the game's R held: "while held" is its default) once it has been
// down 0.2 s (fill_state). Another key with it (Ctrl+C, Win+Shift+S) cancels that until the modifiers are all released.
static _Atomic uint64_t skip_since;  // SDL_GetTicks() when Ctrl / Shift went down alone (0: not)
static bool skip_spoiled;

static bool skip_modifier(int sc) {
    return sc == SDL_SCANCODE_LCTRL || sc == SDL_SCANCODE_RCTRL || sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT;
}

// Through the bindings (runtime/hle/bindings.c: g_bind_key), read on every key event, so a rebind applies at once.
static void recompute_keyboard(void) {
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (held_key(g_bind_key[i]) && g_bind_key[i] != eaten_key && !(esc_menu && g_bind_key[i] == SDL_SCANCODE_ESCAPE))
            b |= 1ull << i;
    if (esc_menu && held_key(SDL_SCANCODE_ESCAPE)) b |= 1ull << BTN_Y;
    // (EVERMAIDEN) visual-novel keys beside the bindings: Space / Z / keypad Enter advance (A), Backspace / right click /
    // the back button cancel (B), Page Up opens the backlog (X), the forward button the system menu (Y)
    if (held_key(SDL_SCANCODE_SPACE) || held_key(SDL_SCANCODE_Z) || held_key(SDL_SCANCODE_KP_ENTER)) b |= 1ull << BTN_A;
    if ((held_key(SDL_SCANCODE_BACKSPACE) && eaten_key != SDL_SCANCODE_BACKSPACE) || mouse_b || mouse_x1) b |= 1ull << BTN_B;
    extern bool vn_backlog_up(void);
    if (held_key(SDL_SCANCODE_PAGEUP) && !vn_backlog_up()) b |= 1ull << BTN_X;  // (in it: 10 lines up)
    if (held_key(SDL_SCANCODE_TAB)) {  // the native Plus modifier, or the next options tab (Shift: previous)
        extern bool vn_options_up(void);  // as the game's R / L: the user 11-10 「탭키랑 휠로도 상단 탭을 이동」)
        if (!vn_options_up()) b |= 1ull << BTN_PLUS;
        else b |= 1ull << (held_key(SDL_SCANCODE_LSHIFT) || held_key(SDL_SCANCODE_RSHIFT) ? BTN_L : BTN_R);
    }
    if (mouse_x2 || mouse_menu) b |= 1ull << BTN_Y;
    if (mouse_a) b |= 1ull << BTN_A;
    int ls_up = held_key(g_bind_key[BIND_LS_UP]) || mouse_mid;
    // Alt+Enter is fullscreen, Alt+Tab another window: nothing reaches the game while Alt is down
    bool alt = held_key(SDL_SCANCODE_LALT) || held_key(SDL_SCANCODE_RALT);
    key_buttons = alt ? 0 : b;
    key_lx = alt ? 0 : (held_key(g_bind_key[BIND_LS_RIGHT]) - held_key(g_bind_key[BIND_LS_LEFT])) * 32767;
    key_ly = alt ? 0 : (ls_up - held_key(g_bind_key[BIND_LS_DOWN])) * 32767;
    key_rx = alt ? 0 : (held_key(g_bind_key[BIND_RS_RIGHT]) - held_key(g_bind_key[BIND_RS_LEFT])) * 32767;
    key_ry = alt ? 0 : (held_key(g_bind_key[BIND_RS_UP]) - held_key(g_bind_key[BIND_RS_DOWN])) * 32767;
    bool mods = false, other = false;
    for (int sc = 1; sc < SDL_SCANCODE_COUNT; sc++)
        if (held_key(sc)) *(skip_modifier(sc) ? &mods : &other) = true;
    if (!mods) skip_spoiled = false, skip_since = 0;
    else if (other) skip_spoiled = true, skip_since = 0;
    else if (!skip_spoiled && !skip_since && g_pc.hold_skip) skip_since = SDL_GetTicks() + 1;  // (PC settings switch)
}

// Controller buttons (and the triggers as buttons) -> Switch buttons through g_bind_pad; the sticks stay the sticks.
static void recompute_pad(void) {
    uint32_t host = test_pad;
    if (pad && !host_test) {
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
            if (SDL_GetGamepadButton(pad, (SDL_GamepadButton)i)) host |= 1u << i;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) host |= 1u << PADB_LTRIGGER;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000) host |= 1u << PADB_RTRIGGER;
    }
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (g_bind_pad[i] >= 0 && g_bind_pad[i] < PADB_HOST_COUNT && (host >> g_bind_pad[i] & 1)) b |= 1ull << i;
    pad_buttons = b;
    if (!pad || host_test) { pad_lx = test_lx, pad_ly = test_ly, pad_rx = pad_ry = 0; return; }
    pad_lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    pad_ly = -SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
    pad_rx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    pad_ry = -SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
}

// Every press reaches the game, however short. recompute_pad reads the pad as it is now, so a quick tap whose press
// and release SDL hands over together (a Bluetooth pad's reports often come batched), or that fell between two of the
// game's polls, never showed: the game's menus took a second press now and then. A press the game hasn't polled yet
// that is released is still given to the game's next polls (fill_state). UI thread: note_press; game thread: the rest.
static _Atomic uint64_t press_unseen;  // pressed (events), not yet in a state the game polled
static _Atomic uint64_t tap_buttons;   // released while unseen: the game's next poll gets them
static uint64_t pad_bits(int host) {   // the game buttons bound to host button `host` (SDL button / PADB_*TRIGGER)
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (g_bind_pad[i] == host) b |= 1ull << i;
    return b;
}
static void note_press(uint64_t down, uint64_t up) {
    if (down) press_unseen |= down;
    if (up) {
        uint64_t u = atomic_fetch_and(&press_unseen, ~up) & up;
        if (u) tap_buttons |= u;
    }
}

// Forget held keys (the menu took focus); the gamepad is re-read on its next event.
void input_reset(void) {
    press_unseen = 0, tap_buttons = 0;
    // The overlay consumes releases, including a mouse-up for a press that began in the game.
    touch_down = 0;
    touch_latch = 0;
    wheel_inject = 0;
    eaten_key = 0;
    esc_menu = false;
    rumble_clear();
    memset(keys_down, 0, sizeof keys_down);
    mouse_a = mouse_b = mouse_menu = mouse_mid = mouse_x1 = mouse_x2 = false;
    recompute_keyboard();
}

volatile int g_debug_frame_request;  // F9: dump the next frame's passes (build/pass_*.png) + draw log

// Events a test pushes (LARECOMP_HOST_INPUT type: / sdlkey: / sdlpad: / mouse:) carry this device id: they go the whole way, menu first.
#define TEST_DEVICE 0x7E57u
static bool test_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: return e->key.which == TEST_DEVICE;
    case SDL_EVENT_TEXT_INPUT: return e->text.windowID == TEST_DEVICE;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: return e->gbutton.which == TEST_DEVICE;
    case SDL_EVENT_MOUSE_MOTION: return e->motion.which == TEST_DEVICE;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: return e->button.which == TEST_DEVICE;
    case SDL_EVENT_MOUSE_WHEEL: return e->wheel.which == TEST_DEVICE;
    default: return false;
    }
}

// Scripted test runs ignore the user's own input (a key or stick touched while a test drives Link spoils it):
// LARECOMP_NO_USER_INPUT=1, on by default whenever LARECOMP_INPUT / LARECOMP_DOORJUMP_TEST / LARECOMP_PLACE is set
// (or LARECOMP_HOST_INPUT / LARECOMP_BIND_TEST; LARECOMP_NO_USER_INPUT=0 lets it through again).
bool input_user_blocked(const SDL_Event *e) {
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("LARECOMP_NO_USER_INPUT");
        on = v ? atoi(v) != 0 : (getenv("LARECOMP_INPUT") || getenv("LARECOMP_DOORJUMP_TEST") || getenv("LARECOMP_PLACE") ||
                                 getenv("LARECOMP_HOST_INPUT") || getenv("LARECOMP_BIND_TEST"));
        if (on) LOG("[input] scripted run: keyboard, mouse and controllers ignored\n");
    }
    if (!on) return false;
    if (test_event(e)) return false;  // (LARECOMP_HOST_INPUT type: / sdlkey: / sdlpad: - the test's own presses)
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT: case SDL_EVENT_TEXT_EDITING:
    case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_AXIS_MOTION: case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_JOYSTICK_ADDED: case SDL_EVENT_JOYSTICK_AXIS_MOTION:
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN: case SDL_EVENT_JOYSTICK_BUTTON_UP:
        return true;
    default:
        return false;
    }
}

// The mouse cursor during play: hidden as soon as a controller (a button, a stick or trigger past a small deadzone) or
// a key is used, shown again only when the mouse moves (a few points, so a bumped desk doesn't count), clicks or
// scrolls. Every window mode and platform: SDL hides it over our window only. Main thread (the event loops: the
// game's ui_run and the start screen).
static bool cursor_hidden;  // (the start screen keeps ImGui's backend from showing it again meanwhile)
bool input_cursor_hidden(void) { return cursor_hidden; }
void input_cursor_event(const SDL_Event *e) {
    static float moved;  // (points the mouse moved since the cursor was hidden)
    bool hide = false, show = false;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:  // (a modifier alone - Cmd / Alt for switching apps - isn't play)
        hide = !e->key.repeat && !(e->key.scancode >= SDL_SCANCODE_LCTRL && e->key.scancode <= SDL_SCANCODE_RGUI);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: hide = true; break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: hide = abs(e->gaxis.value) > 12000; break;  // (stick drift stays below)
    case SDL_EVENT_MOUSE_MOTION:
        moved += fabsf(e->motion.xrel) + fabsf(e->motion.yrel);
        show = moved > 6;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_WHEEL: show = true; break;
    default: break;
    }
    if (hide && !cursor_hidden) {
        SDL_HideCursor();
        cursor_hidden = true, moved = 0;
        LOG("[cursor] hidden (%s): SDL cursor visible=%d\n", e->type == SDL_EVENT_KEY_DOWN ? "key" : "controller",
            SDL_CursorVisible());
    } else if (show && cursor_hidden) {
        SDL_ShowCursor();
        cursor_hidden = false;
        LOG("[cursor] shown (mouse %s): SDL cursor visible=%d\n",
            e->type == SDL_EVENT_MOUSE_MOTION ? "moved" : e->type == SDL_EVENT_MOUSE_WHEEL ? "wheel" : "button",
            SDL_CursorVisible());
    }
}

// "Allow background inputs" (Controls tab, off by default): controllers keep working while the window isn't in front.
// SDL drops controller events without keyboard focus unless this hint is set; it reads the hint live. (On macOS the
// hint makes the system ask for Input Monitoring - reading HID input for a background app - so it was taken out as a
// default there; the player opts in here.)
SDL_JoystickID input_active_pad(void) { return pad ? SDL_GetGamepadID(pad) : 0; }
void input_apply_background(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, g_settings.bg_input ? "1" : "0");
}

// A controller SDL has no mapping for (on macOS e.g. a generic Bluetooth HID pad, such as a phone app posing as one)
// is only a joystick to SDL, and the game reads gamepads only. gamecontrollerdb.txt in the data root holds the
// player's own mappings, in SDL's format (lines for other platforms are skipped, so SDL_GameControllerDB's file works
// as is). Called right after SDL_Init: a pad already connected becomes a gamepad then (SDL sends GAMEPAD_ADDED).
void input_load_user_mappings(void) {
    if (!SDL_GetPathInfo("gamecontrollerdb.txt", NULL)) return;
    int n = SDL_AddGamepadMappingsFromFile("gamecontrollerdb.txt");
    if (n < 0) LOG("[input] gamecontrollerdb.txt: %s\n", SDL_GetError());
    else LOG("[input] gamecontrollerdb.txt: %d controller mapping(s) added\n", n);
}

// Controller family for the button prompts (runtime/nvn/texpatch.c) and our menus' layout: 0 Nintendo / none, 1 Xbox
// (and every other pad SDL labels like one: generic / third-party pads with A on the bottom), 2 PlayStation.
// LARECOMP_PAD_TYPE=xbox|playstation|nintendo pretends one is attached (tests).
// By SDL's own face-button labels for the type: the bottom button reads B on Nintendo pads, A on Xbox-style ones,
// Cross on PlayStation ones.
int input_family_of_type(int type) {
    switch (SDL_GetGamepadButtonLabelForType((SDL_GamepadType)type, SDL_GAMEPAD_BUTTON_SOUTH)) {
    case SDL_GAMEPAD_BUTTON_LABEL_B: return 0;
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return 2;
    default: return 1;
    }
}
static _Atomic int pad_family;
static void note_family(void) {
    int f = pad ? input_family_of_type(SDL_GetGamepadType(pad)) : 0;
    if (f != pad_family) LOG("[input] button prompts: %s controller\n", f == 1 ? "Xbox" : f == 2 ? "PlayStation" : "Nintendo");
    pad_family = f;
}
int input_pad_family(void) {
    static int env = -2;
    if (env == -2) {
        const char *e = getenv("LARECOMP_PAD_TYPE");
        env = !e ? -1 : !strcmp(e, "xbox") ? 1 : !strcmp(e, "playstation") || !strcmp(e, "ps") ? 2 : 0;
    }
    return env >= 0 ? env : pad_family;
}

// Our menus' face buttons: the family whose button names they show, and (Confirm button = Controller convention, #172)
// whose layout they use - Nintendo (0): the right button confirms, the bottom one goes back; Xbox / PlayStation
// (1 / 2): the bottom one confirms, the right one goes back (runtime/ui/pad_nav.mm). "Button icons"
// forced to a style wins (icons and menus agree); Auto: the controller `which` that pressed (0, or not a connected
// gamepad - a test's pushed press: the game's controller / the first connected one, else Nintendo).
int input_menu_family(SDL_JoystickID which) {
    switch (g_settings.prompts) {
    case PROMPTS_NINTENDO: return 0;
    case PROMPTS_XBOX: return 1;
    case PROMPTS_PLAYSTATION: return 2;
    default: break;
    }
    if (getenv("LARECOMP_PAD_TYPE")) return input_pad_family();
    if (which && SDL_IsGamepad(which)) return input_family_of_type(SDL_GetGamepadTypeForID(which));
    return bind_label_family();
}

// The game reads one controller: the one the player is using (#455: a two-port adapter is two gamepads, and the
// working controller may be in port 2). Every connected gamepad is open, so its events arrive; a button press on
// another one makes it the game's, and so does a stick or trigger pushed well past drift while the game's own is at
// rest (a noisy idle stick can't take it from a player who's playing). The light and rumble go with it.
static bool pad_at_rest(void) {
    int32_t lx = pad_lx, ly = pad_ly, rx = pad_rx, ry = pad_ry;
    return !pad_buttons && abs(lx) < 8000 && abs(ly) < 8000 && abs(rx) < 8000 && abs(ry) < 8000;
}
static void use_pad(SDL_JoystickID id, const char *why) {
    SDL_Gamepad *g = SDL_GetGamepadFromID(id);
    if (!g || g == pad) return;
    if (pad) {
        led_restore("controller changed");
        SDL_RumbleGamepad(pad, 0, 0, 0);
        rumble_last_lo = rumble_last_hi = 0, rumble_warned = false;  // (the next poll starts it on the new one)
    }
    pad = g;
    LOG("[input] gamepad: %s%s\n", SDL_GetGamepadName(pad), why);
    note_family();
    recompute_pad();
}
static void open_pad(SDL_JoystickID id) {
    if (!SDL_GetGamepadFromID(id)) SDL_OpenGamepad(id);
    if (!pad) use_pad(id, "");
}

void input_handle_event(const SDL_Event *e) {
    static bool scanned;  // pads present at startup: their ADDED event may have gone to the start screen's loop
    if (!scanned) {
        scanned = true;
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        for (int i = 0; ids && i < n; i++) open_pad(ids[i]);
        SDL_free(ids);
    }
    switch (e->type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST: {  // (EVERMAIDEN) another window: the system menu's fast-forward stops (auto goes on;
        extern void vn_blur(void);
        vn_blur();
        input_reset();
        skip_since=0;
        skip_spoiled=true;
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        // (EVERMAIDEN, 11-10 by the screen - the user: in the gallery, the options, the manual and the CG view a notch was
        // A, a click): the story - up the backlog (Y), down the next line (A); the backlog - a line; the options - the
        // tabs (L / R, as the game's own ◀ ▶); choices - the cursor (up / down, nothing picked); a movie - nothing (A
        // would skip it); the manual - its pages (L / R: ←→ go from link to link there); every other screen (title,
        // gallery, its CG view, save / load) - the cursor left / right, never A. (Ctrl + wheel in the CG view is the zoom: runtime/ui/pc_ui.cpp takes it before this.)
        extern bool vn_backlog_up(void), vn_options_up(void), vn_story_alone(void), vn_manual_up(void), vn_cg_view_up(void);
        extern void vn_backlog_key(int which);
        extern int vn_choice_count(void), vn_list_up(void);
        int list;
        extern _Atomic uint64_t g_vn_movie_ns;
        extern uint64_t plat_now_ns(void);
        if (!e->wheel.y) break;
        bool up = e->wheel.y > 0;
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) up = !up;
        if (vn_backlog_up()) { vn_backlog_key(up ? 4 : 5); break; }  // (a line up / down)
        if (plat_now_ns() - g_vn_movie_ns < 1000000000ull) break;
        if (vn_options_up()) wheel_inject = 1ull << (up ? BTN_L : BTN_R);
        else if (vn_manual_up()) wheel_inject = 1ull << (up ? BTN_L : BTN_R);  // (its pages: ←→ go from link to link)
        else if (vn_cg_view_up()) { extern void vn_cg_step(int dir); vn_cg_step(up ? -1 : 1); }  // (the next CG)
        else if ((list = vn_list_up()) != 0) {
            // (11-10) the gallery's CGs, the music room, the movie room: cell by cell in order (vn_adapter.c), over
            // the page bar (the bottom strip) a page at a time; the flowchart: ↑↓ over the chart, its tabs (the top
            // strip, the faces) L / R. Where the pointer is, in the game's 1280x720.
            extern SDL_Window *ui_window(void);
            extern void vn_list_step(int step);
            int ww = 0, wh = 0;
            SDL_GetWindowSize(ui_window(), &ww, &wh);
            float s = ww > 0 && wh > 0 ? fminf(ww / 1280.0f, wh / 720.0f) : 1;
            float gy = (e->wheel.mouse_y - (wh - 720 * s) / 2) / s;
            if (list == 4) wheel_inject = 1ull << (gy < 90 ? (up ? BTN_L : BTN_R) : (up ? BTN_UP : BTN_DOWN));
            else vn_list_step(gy >= 676 ? (up ? -2 : 2) : (up ? -1 : 1));
        }
        else if (vn_choice_count() > 0) wheel_inject = 1ull << (up ? BTN_UP : BTN_DOWN);
        else if (vn_story_alone()) wheel_inject = 1ull << (up ? BTN_X : BTN_A);
        else wheel_inject = 1ull << (up ? BTN_LEFT : BTN_RIGHT);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_MOTION: {
        // window position -> the game's 1280x720 touch panel (the image fills the window: its 16:9 shape kept)
        extern SDL_Window *ui_window(void);
        int ww = 0, wh = 0;
        SDL_GetWindowSize(ui_window(), &ww, &wh);
        float mx = e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.x : e->button.x;
        float my = e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.y : e->button.y;
        int x=touch_x, y=touch_y;
        if (ww > 0 && wh > 0) {
            float s = fminf(ww / 1280.0f, wh / 720.0f), ox = (ww - 1280 * s) / 2, oy = (wh - 720 * s) / 2;
            x=(int)floorf((mx-ox)/s); y=(int)floorf((my-oy)/s);
            touch_x = x < 0 ? 0 : x > 1279 ? 1279 : x;
            touch_y = y < 0 ? 0 : y > 719 ? 719 : y;
        }
        extern bool em_music_mouse(int,int,int);
        if ((e->type==SDL_EVENT_MOUSE_MOTION || e->button.button==SDL_BUTTON_LEFT) &&
            em_music_mouse(touch_x,touch_y,e->type==SDL_EVENT_MOUSE_MOTION ? 1 : e->type==SDL_EVENT_MOUSE_BUTTON_DOWN ? 0 : 2)) break;
        extern bool vn_panel_mouse(int,int,int), vn_backlog_mouse(int,int,int);
        if ((e->type==SDL_EVENT_MOUSE_MOTION || (e->button.button==SDL_BUTTON_LEFT && !mouse_a && !touch_down)) &&
            vn_panel_mouse(x,y,e->type==SDL_EVENT_MOUSE_MOTION ? 1 : e->type==SDL_EVENT_MOUSE_BUTTON_DOWN ? 0 : 2)) break;
        if (e->type==SDL_EVENT_MOUSE_MOTION && vn_backlog_mouse(touch_x,touch_y,1)) break;
        if (e->type != SDL_EVENT_MOUSE_MOTION) {
            bool down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (e->button.button==SDL_BUTTON_LEFT && vn_backlog_mouse(touch_x,touch_y,down?0:2)) break;
            if (down) { extern void vn_user_input(bool); vn_user_input(false); }  // (the menu's held fast-forward stops)
            if (e->button.button == SDL_BUTTON_LEFT) {
                extern bool vn_story_alone(void), vn_menu_up(void);
                if (mouse_a || (down && vn_story_alone())) {
                    uint64_t before=key_buttons;
                    mouse_a=down;
                    recompute_keyboard();
                    note_press(key_buttons & ~before,before & ~key_buttons);
                } else if (!vn_menu_up()) {
                    if (down && !touch_down) touch_seq++, touch_latch=3;
                    touch_down=down;
                }
            } else if (e->button.button == SDL_BUTTON_RIGHT) {
                extern bool vn_story_alone(void);
                uint64_t before=key_buttons;
                if (down) { mouse_menu=vn_story_alone(); mouse_b=!mouse_menu; }
                else mouse_menu=mouse_b=false;
                recompute_keyboard();
                note_press(key_buttons & ~before,before & ~key_buttons);
            } else if (e->button.button == SDL_BUTTON_MIDDLE ||
                       e->button.button == SDL_BUTTON_X1 || e->button.button == SDL_BUTTON_X2) {
                uint64_t before = key_buttons;
                *(e->button.button == SDL_BUTTON_MIDDLE ? &mouse_mid :
                  e->button.button == SDL_BUTTON_X1 ? &mouse_x1 : &mouse_x2) = down;
                recompute_keyboard();
                note_press(key_buttons & ~before, before & ~key_buttons);
            }
        }
        break;
    }
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F9 && !e->key.repeat) g_debug_frame_request = 1;
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
            extern void vn_user_input(bool);
            vn_user_input(e->key.scancode==SDL_SCANCODE_ESCAPE);
        }
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && !(e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
            extern bool vn_key_save(void), vn_key_load(void), vn_key_quick(void);  // (EVERMAIDEN) runtime/vn_adapter.c
            if (e->key.scancode == SDL_SCANCODE_ESCAPE) {
                extern bool vn_story_alone(void), vn_escape_auto(bool);
                bool menu_binding=g_bind_key[BIND_B]==SDL_SCANCODE_ESCAPE;
                if (vn_escape_auto(menu_binding)) {
                    esc_menu=false;
                    eaten_key=SDL_SCANCODE_ESCAPE;
                } else esc_menu=menu_binding && vn_story_alone();
            }
            extern bool vn_menu_up(void);
            extern void vn_menu_action(int which);
            if (vn_menu_up() && (e->key.scancode == g_bind_key[BIND_L] || e->key.scancode == g_bind_key[BIND_R])) {
                vn_menu_action(e->key.scancode == g_bind_key[BIND_R]);
                eaten_key = e->key.scancode;
            }
            if ((e->key.scancode == SDL_SCANCODE_S && vn_key_save()) ||
                (e->key.scancode == SDL_SCANCODE_L && vn_key_load()) ||
                (e->key.scancode == SDL_SCANCODE_Q && vn_key_quick()))
                eaten_key = e->key.scancode;
            extern bool vn_backlog_up(void);
            extern void vn_backlog_key(int which);
            if (vn_backlog_up()) {  // the backlog: Page Up / Down 10 lines, Home / End to the top / bottom
                SDL_Scancode k = e->key.scancode;
                int w = k == SDL_SCANCODE_PAGEUP ? 0 : k == SDL_SCANCODE_PAGEDOWN ? 1 : k == SDL_SCANCODE_HOME ? 2 :
                        k == SDL_SCANCODE_END ? 3 : -1;
                if (w >= 0) { vn_backlog_key(w); break; }
            }
            // (EVERMAIDEN) auto mode on: its key (Minus's) steps the rate x2..x5..x1 instead of turning it off, and
            // Backspace (the cancel key) turns it off - neither reaches the game as itself while held
            extern bool vn_auto_on(void);
            extern void vn_auto_cycle(void), vn_auto_off(void);
            extern bool vn_key_auto(void);
            bool auto_alias=e->key.scancode==SDL_SCANCODE_A && g_bind_key[BIND_MINUS]==SDL_SCANCODE_A;
            if (vn_auto_on() && (e->key.scancode==g_bind_key[BIND_L] || auto_alias)) {
                vn_auto_cycle(); eaten_key=e->key.scancode;
            } else if (auto_alias && vn_key_auto()) eaten_key=e->key.scancode;
            else if (vn_auto_on() && e->key.scancode == SDL_SCANCODE_BACKSPACE) { vn_auto_off(); eaten_key = e->key.scancode; }
            // (EVERMAIDEN) choices up: 1..9 pick that choice (a touch on its bar); the key isn't the game's then
            extern bool vn_choice_pick(int n);
            if (e->key.scancode >= SDL_SCANCODE_1 && e->key.scancode <= SDL_SCANCODE_9 &&
                vn_choice_pick(e->key.scancode - SDL_SCANCODE_1 + 1))
                eaten_key = e->key.scancode;
            else if (e->key.scancode >= SDL_SCANCODE_KP_1 && e->key.scancode <= SDL_SCANCODE_KP_9 &&
                     vn_choice_pick(e->key.scancode - SDL_SCANCODE_KP_1 + 1))
                eaten_key = e->key.scancode;
        }
        if (e->type == SDL_EVENT_KEY_UP && e->key.scancode == eaten_key) eaten_key = 0;
        if (e->type == SDL_EVENT_KEY_UP && e->key.scancode == SDL_SCANCODE_ESCAPE) esc_menu = false;
        if (e->key.scancode < SDL_SCANCODE_COUNT) keys_down[e->key.scancode] = e->type == SDL_EVENT_KEY_DOWN;
        uint64_t before = key_buttons;
        recompute_keyboard();
        uint64_t now = key_buttons;
        note_press(now & ~before, before & ~now);
        break;
    }
    case SDL_EVENT_GAMEPAD_ADDED:
        open_pad(e->gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED: {
        SDL_Gamepad *g = SDL_GetGamepadFromID(e->gdevice.which);
        if (g && g == pad) {
            SDL_RumbleGamepad(pad, 0, 0, 0);
            pad = NULL;
            led_forget();  // (gone: it shows its own colour when it comes back)
            rumble_clear(); rumble_last_lo = rumble_last_hi = 0; rumble_warned = false;
        }
        if (g) SDL_CloseGamepad(g);
        if (!pad) {  // another one still connected takes over
            int n = 0;
            SDL_JoystickID *ids = SDL_GetGamepads(&n);
            for (int i = 0; ids && i < n && !pad; i++)
                if (ids[i] != e->gdevice.which) open_pad(ids[i]);
            SDL_free(ids);
            note_family();
        }
        recompute_pad();
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e->gbutton.down && e->gbutton.which != TEST_DEVICE && !host_test) use_pad(e->gbutton.which, " (switched)");
        if (pad && e->gbutton.which != TEST_DEVICE && e->gbutton.which != SDL_GetGamepadID(pad)) break;  // (another pad)
        if (!host_test || e->gbutton.which == TEST_DEVICE) {  // (the press as the event has it, before reading the pad)
            uint64_t b = pad_bits(e->gbutton.button);
            note_press(e->gbutton.down ? b : 0, e->gbutton.down ? 0 : b);
        }
        recompute_pad();
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (!host_test && abs(e->gaxis.value) > 24000 && pad_at_rest()) use_pad(e->gaxis.which, " (switched)");
        if (pad && e->gaxis.which != SDL_GetGamepadID(pad)) break;  // (another pad's stick: not the game's)
        if ((e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) &&
            !host_test) {  // (the triggers as buttons: past half way)
            static bool trig[2];
            int t = e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            bool on = e->gaxis.value > 16000;
            if (on != trig[t]) {
                uint64_t b = pad_bits(PADB_LTRIGGER + t);
                note_press(on ? b : 0, on ? 0 : b);
                trig[t] = on;
            }
        }
        recompute_pad();
        break;
    }
}

// Scripted input for testing: LARECOMP_INPUT="frame:BUTTON:frames,..." (BUTTON = A,B,X,Y,L,R,ZL,ZR,PLUS,
// MINUS,LEFT,UP,RIGHT,DOWN, or STICK_UP/DOWN/LEFT/RIGHT, RSTICK_UP/DOWN/LEFT/RIGHT, STICK_<degrees>: full tilt at
// that angle, 0 = right, 90 = up).
static _Atomic uint64_t script_buttons;
static _Atomic int32_t script_lx, script_ly, script_rx, script_ry;

// Tests of the bindings, through them like a real player:
// LARECOMP_HOST_INPUT="frame:key:<SDL key name>:frames,frame:pad:<button>:frames,..." holds a host key / controller
//   button (names as in larecomp.ini's bind_* lines: "Z", "Keypad 0", "south", "ltrigger"...);
//   "frame:lstick:<x>/<y>:frames" holds the controller's left stick there (raw SDL units, y up: a drifting stick).
// "frame:type:<text>" types <text> as real key events (down, text, up per character), through the overlay menu / name
//   entry first like a player's typing; "{Escape}" (any SDL key name) presses that key. No ',' or ':' in <text>.
// "frame:sdlpad:<button>:frames" / "frame:sdlkey:<key>:frames" hold a controller button / key as real events (down
//   at frame, up `frames` later): they reach menus and the on-screen keyboard first, as a player's would.
// "frame:mouse:<dx>/<dy>" moves the mouse by that many points, "frame:mouse:click" clicks it (real events).
// "frame:shot:<name>" saves the window (game + menus) to build/<name>.png.
// "frame:resize:<W>x<H>" resizes the window to W x H points (menu_apply_window_requests: the main thread).
// LARECOMP_BIND_TEST="frame:pad|key:<input>:<host>,..." starts a rebind capture of <input> (bind_* name: a, zl,
//   ls_up...) at that frame (the Controls tab shows it waiting) and presses <host> 90 frames later ("esc" cancels,
//   "wait" lets it time out); "frame:reset:pad|key" resets to the defaults.
static void push_key(SDL_Scancode sc, SDL_Keymod mod, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.which = TEST_DEVICE, e.key.scancode = sc, e.key.mod = mod, e.key.down = down;
    e.key.key = SDL_GetKeyFromScancode(sc, mod, false);
    SDL_PushEvent(&e);
}
uint32_t g_window_resize_request;  // (W << 16 | H: menu_apply_window_requests applies it)
static void test_push(uint64_t frame, unsigned long start, unsigned long len, const char *dev, const char *arg) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    if (!strcmp(dev, "quit")) {  // (EVERMAIDEN) "frame:quit:x": the window is closed, as a player closes it
        if (frame == start) { e.type = SDL_EVENT_QUIT; SDL_PushEvent(&e); }
        return;
    }
    if (!strcmp(dev, "resize")) {
        unsigned w = 0, h = 0;
        if (frame == start && sscanf(arg, "%ux%u", &w, &h) == 2 && w && h && w < 65536 && h < 65536) {
            LOG("[input] test: window to %ux%u\n", w, h);
            __atomic_store_n(&g_window_resize_request, w << 16 | h, __ATOMIC_RELAXED);
        }
        return;
    }
    if (!strcmp(dev, "shot")) {
        extern char g_window_shot_request[256];  // runtime/hle/hookshot.c
        if (frame == start)  // (a name with ".bmp": saved uncompressed - fast enough not to slow the frame much)
            snprintf(g_window_shot_request, sizeof g_window_shot_request, strchr(arg, '.') ? "build/%s" : "build/%s.png", arg);
        return;
    }
    static bool test_at;  // (EVERMAIDEN) "frame:mouse:@x/y": the pointer to window point x, y (later clicks there)
    static float test_mx, test_my;
    if (!strcmp(dev, "wheel")) {  // (EVERMAIDEN) "frame:wheel:up" / "frame:wheel:down": one notch (a real event)
        if (frame != start) return;
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.which = TEST_DEVICE, e.wheel.y = !strcmp(arg, "up") ? 1.0f : -1.0f;
        if (test_at) e.wheel.mouse_x = test_mx, e.wheel.mouse_y = test_my;  // (where the pointer is)
        else SDL_GetMouseState(&e.wheel.mouse_x, &e.wheel.mouse_y);
        SDL_PushEvent(&e);
        return;
    }
    if (!strcmp(dev, "mouse")) {
        // (EVERMAIDEN) "frame:mouse:left|right|middle|x1|x2:frames": that button held `frames` frames ("@x/y" steps
        // meanwhile drag it: a touch flick)
        int held = !strcmp(arg, "left") ? SDL_BUTTON_LEFT : !strcmp(arg, "right") ? SDL_BUTTON_RIGHT :
                   !strcmp(arg, "middle") ? SDL_BUTTON_MIDDLE : !strcmp(arg, "x1") ? SDL_BUTTON_X1 :
                   !strcmp(arg, "x2") ? SDL_BUTTON_X2 : 0;
        if (held) {
            if (frame != start && frame != start + len) return;
            e.type = frame == start ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.which = TEST_DEVICE, e.button.button = (Uint8)held, e.button.down = frame == start;
            if (test_at) e.button.x = test_mx, e.button.y = test_my;
            else SDL_GetMouseState(&e.button.x, &e.button.y);
            SDL_PushEvent(&e);
            return;
        }
        if (frame != start) return;
        float mx, my, dx = 0, dy = 0;
        SDL_GetMouseState(&mx, &my);
        if (arg[0] == '@') {
            if (sscanf(arg + 1, "%f/%f", &test_mx, &test_my) != 2) return;
            test_at = true;
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.which = TEST_DEVICE, e.motion.x = test_mx, e.motion.y = test_my;
            SDL_PushEvent(&e);
            return;
        }
        if (test_at) mx = test_mx, my = test_my;
        if (!strcmp(arg, "click") || !strcmp(arg,"double")) {
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.which = TEST_DEVICE; e.button.button = SDL_BUTTON_LEFT; e.button.down = true;
            e.button.clicks = !strcmp(arg,"double") ? 2 : 1;
            e.button.x = mx, e.button.y = my;
            SDL_PushEvent(&e);
            e.type = SDL_EVENT_MOUSE_BUTTON_UP, e.button.down = false;
        } else {
            sscanf(arg, "%f/%f", &dx, &dy);
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.which = TEST_DEVICE, e.motion.x = mx + dx, e.motion.y = my + dy, e.motion.xrel = dx, e.motion.yrel = dy;
        }
        SDL_PushEvent(&e);
        return;
    }
#ifdef EVERMAIDEN_QA_INPUT
    if (!strcmp(dev,"focus")) {
        if (frame!=start) return;
        e.type=!strcmp(arg,"lost")?SDL_EVENT_WINDOW_FOCUS_LOST:SDL_EVENT_WINDOW_FOCUS_GAINED;
        SDL_PushEvent(&e);
        return;
    }
#endif
    if (!strcmp(dev, "sdlkey")) {
        if (frame == start || frame == start + len) push_key(SDL_GetScancodeFromName(arg), SDL_KMOD_NONE, frame == start);
        return;
    }
    if (!strcmp(dev, "sdlpad")) {
        int b = bind_pad_from_name(arg);
        if (b < 0 || b >= SDL_GAMEPAD_BUTTON_COUNT || (frame != start && frame != start + len)) return;
        e.type = frame == start ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        e.gbutton.which = TEST_DEVICE, e.gbutton.button = (Uint8)b, e.gbutton.down = frame == start;
        SDL_PushEvent(&e);
        return;
    }
    if (frame != start) return;
    LOG("[input] test: typing \"%s\"\n", arg);
    static char ascii[128][2];  // (a text event keeps a pointer to its text: these live on)
    for (const char *p = arg; *p; p++) {
        if (*p == '{' && strchr(p, '}')) {  // a named key
            char nm[32];
            size_t n = (size_t)(strchr(p, '}') - p - 1);
            snprintf(nm, sizeof nm, "%.*s", (int)(n < sizeof nm ? n : sizeof nm - 1), p + 1);
            SDL_Scancode sc = SDL_GetScancodeFromName(nm);
            push_key(sc, SDL_KMOD_NONE, true), push_key(sc, SDL_KMOD_NONE, false);
            p += n + 1;
            continue;
        }
        SDL_Keymod mod = SDL_KMOD_NONE;
        SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode)tolower((unsigned char)*p), &mod);
        if (isupper((unsigned char)*p)) mod |= SDL_KMOD_LSHIFT;
        push_key(sc, mod, true);
        int c = *p & 0x7f;
        ascii[c][0] = (char)c;
        memset(&e, 0, sizeof e);
        e.type = SDL_EVENT_TEXT_INPUT, e.text.windowID = TEST_DEVICE, e.text.text = ascii[c];
        SDL_PushEvent(&e);
        push_key(sc, mod, false);
    }
}

static void host_test_frame(uint64_t frame) {
    static const char *hspec, *bspec;
    static int init;
    if (!init) { init = 1; hspec = getenv("LARECOMP_HOST_INPUT"); bspec = getenv("LARECOMP_BIND_TEST"); host_test = hspec; }
    static char *buf;  // (a copy to cut up; as long as the longest spec: a long scripted run is thousands of steps)
    static size_t cap;
    size_t need = 2048;
    if (hspec && strlen(hspec) + 1 > need) need = strlen(hspec) + 1;
    if (bspec && strlen(bspec) + 1 > need) need = strlen(bspec) + 1;
    if (need > cap) { free(buf); buf = malloc(need); cap = need; }
    if (hspec) {
        uint8_t keys[SDL_SCANCODE_COUNT] = {0};
        uint32_t padm = 0;
        int32_t sx = 0, sy = 0;
        snprintf(buf, cap, "%s", hspec);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            unsigned long start = 0, len = 10;
            char dev[8] = "", name[400] = "";
            if (sscanf(tok, "%lu:%7[a-z]:%399[^:]:%lu", &start, dev, name, &len) < 3) continue;
            if (!strcmp(dev, "type") || !strcmp(dev, "sdlpad") || !strcmp(dev, "sdlkey") || !strcmp(dev, "shot") ||
                !strcmp(dev, "focus") || !strcmp(dev, "resize") || !strcmp(dev, "mouse") || !strcmp(dev, "wheel") || !strcmp(dev, "quit")) {
                test_push(frame, start, len, dev, name);
                continue;
            }
            if (frame < start || frame >= start + len) continue;
            if (!strcmp(dev, "key")) { SDL_Scancode sc = SDL_GetScancodeFromName(name); if (sc) keys[sc] = 1; }
            else if (!strcmp(dev, "lstick")) sscanf(name, "%d/%d", &sx, &sy);
            else { int h = bind_pad_from_name(name); if (h >= 0) padm |= 1u << h; }
        }
        bool kch = memcmp(keys, test_keys, sizeof keys) != 0, pch = padm != test_pad || sx != test_lx || sy != test_ly;
        memcpy(test_keys, keys, sizeof keys);
        test_pad = padm;
        test_lx = sx, test_ly = sy;
        if (kch) recompute_keyboard();
        if (pch) recompute_pad();
    }
    if (bspec) {
        snprintf(buf, cap, "%s", bspec);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            unsigned long start = 0;
            char dev[8] = "", in[16] = "", host[40] = "";
            if (sscanf(tok, "%lu:%7[a-z]:%15[a-z_]:%39[^:]", &start, dev, in, host) < 3) continue;
            if (!strcmp(dev, "reset")) { if (frame == start) bind_reset(!strcmp(in, "key") ? BIND_DEV_KEY : BIND_DEV_PAD); continue; }
            int d = !strcmp(dev, "key") ? BIND_DEV_KEY : BIND_DEV_PAD;
            if (frame == start) {
                LOG("[input] test: capture %s %s\n", dev, in);
                bind_capture_begin(d, bind_slot_from_name(in));
            }
            if (frame == start + 90 && strcmp(host, "wait")) {
                SDL_Event e;
                memset(&e, 0, sizeof e);
                if (!strcmp(host, "esc") || d == BIND_DEV_KEY) {
                    e.type = SDL_EVENT_KEY_DOWN;
                    e.key.scancode = !strcmp(host, "esc") ? SDL_SCANCODE_ESCAPE : SDL_GetScancodeFromName(host);
                } else {
                    int h = bind_pad_from_name(host);
                    if (h >= PADB_LTRIGGER) {
                        e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
                        e.gaxis.axis = h == PADB_LTRIGGER ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
                        e.gaxis.value = 32767;
                    } else {
                        e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                        e.gbutton.button = (Uint8)h;
                    }
                }
                bind_capture_event(&e);
            }
        }
    }
}

static uint64_t g_pad_obj;
volatile int g_inject_plus;  // frames to hold Plus for the game (movie.c: A/B skip the opening on rando seeds)
RT_ON_RESET(input_reboot_reset) { g_pad_obj = 0; g_inject_plus = 0; }  // (reboot: the controller object was guest memory)
void input_frame(uint64_t frame) {
    atomic_store(&rumble_frame_ms, SDL_GetTicks());
    if (g_pad_obj && getenv("LARECOMP_DUMP_PAD") && frame % 600 == 0) {
        const uint8_t *m = (const uint8_t *)(uintptr_t)(g_pad_obj - 0x98);
        LOG("[pad] mgr %llx 4e0=%u 4e4=%u 4e8=%u 548=%#x 54c..=%02x %02x %02x 56c=%02x\n", g_pad_obj - 0x98,
            *(uint32_t *)(m + 0x4e0), *(uint32_t *)(m + 0x4e4), *(uint32_t *)(m + 0x4e8), *(uint32_t *)(m + 0x548),
            m[0x54c], m[0x54d], m[0x54e], m[0x56c]);
        for (int i = 0; i < 9; i++) {
            const uint8_t *o = m + 0x98 + 0x48 * i;
            uint64_t player = *(uint64_t *)(m + 0x10 * i);
            LOG("[pad]  ctl%d id %#x style %#x btn %#x conn %d %d | player %llx [8]=%u\n", i, *(uint32_t *)(o + 8),
                *(uint32_t *)(o + 0xc), *(uint32_t *)(o + 0x14), o[0x44], o[0x45], player,
                player ? *(uint32_t *)(uintptr_t)(player + 8) : 0);
        }
    }
    extern void watch_arm(void);
    watch_arm();
    host_test_frame(frame);
    const char *spec = getenv("LARECOMP_INPUT");
    if (!spec) return;
    static const char *const names[] = {"A", "B", "X", "Y", "LSTICK", "RSTICK", "L", "R", "ZL", "ZR", "PLUS",
                                        "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
    uint64_t b = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    static char buf[16384];  // (long scripted sessions: the perf walk is ~4 KB)
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        unsigned long start = 0, len = 10;
        char name[32] = "";
        if (sscanf(tok, "%lu:%31[A-Z_0-9]:%lu", &start, name, &len) < 2) continue;
        if (frame < start || frame >= start + len) continue;
        if (!strcmp(name, "STICK_UP")) ly = 32767;
        else if (!strcmp(name, "STICK_DOWN")) ly = -32767;
        else if (!strcmp(name, "STICK_LEFT")) lx = -32767;
        else if (!strcmp(name, "STICK_RIGHT")) lx = 32767;
        else if (!strcmp(name, "RSTICK_UP")) ry = 32767;
        else if (!strcmp(name, "RSTICK_DOWN")) ry = -32767;
        else if (!strcmp(name, "RSTICK_LEFT")) rx = -32767;
        else if (!strcmp(name, "RSTICK_RIGHT")) rx = 32767;
        else if (!strncmp(name, "STICK_", 6) && name[6] >= '0' && name[6] <= '9') {
            double r = atoi(name + 6) * 3.14159265358979 / 180;
            lx = (int32_t)lround(cos(r) * 32767), ly = (int32_t)lround(sin(r) * 32767);
        }
        for (int i = 0; i < 16; i++) if (!strcmp(name, names[i])) b |= 1ull << i;
    }
    {  // test hooks steering the stick (runtime/hle/doorjump.c LARECOMP_DOORJUMP_TEST)
        extern int32_t g_test_lx, g_test_ly;
        extern uint64_t g_test_stick_until;
        if (frame < g_test_stick_until) { lx = g_test_lx; ly = g_test_ly; }
        extern uint64_t g_test_buttons, g_test_buttons_until;  // (LARECOMP_PLACE action script)
        if (frame < g_test_buttons_until) b |= g_test_buttons;
    }
#ifdef EVERMAIDEN_QA_INPUT
    extern uint64_t qa_choice_buttons(uint64_t frame);
    b|=qa_choice_buttons(frame);
#endif
    script_buttons = b;
    script_lx = lx;
    script_ly = ly;
    script_rx = rx;
    script_ry = ry;
}

extern bool menu_input_captured(void);  // runtime/ui/menu.mm: overlay menu or name entry up (it has the keys / pad)

// Buttons held right now (keyboard, gamepad, test script), independent of whether the game polls (movies).
uint64_t input_buttons_now(void) { return (menu_input_captured() ? 0 : key_buttons | pad_buttons) | script_buttons; }

static int32_t clamp_axis(int32_t v) { return v > 32767 ? 32767 : v < -32767 ? -32767 : v; }

// NpadFullKeyState / NpadHandheldState / NpadJoy*State share this layout (0x28 bytes):
// {int64 sampling, u64 buttons, AnalogStick L {x,y}, AnalogStick R {x,y}, u32 attributes}
static void fill_state(Cpu *c) {
    uint8_t *s = (uint8_t *)(uintptr_t)c->x[0];
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[1];
    memset(s, 0, 0x28);
    *(int64_t *)s = ++sampling;
    static int nlog;
    if (nlog < 6 && (sampling % 600) == 1) { nlog++; LOG("[input] GetNpadState id %#x lr %llx\n", id, c->x[30]); }
    if (id != 0) return;  // docked: only player 1 (FullKey); Handheld stays disconnected
    extern void warp_game_tick(Cpu *c);
    warp_game_tick(c);  // game main thread, once per frame: apply a queued warp
    { extern void give_item_tick(Cpu *c, uint64_t frame); extern uint64_t renderer_present_count(void);
      give_item_tick(c, renderer_present_count());
      extern void chamber_game_tick(Cpu *c, uint64_t frame);
      chamber_game_tick(c, renderer_present_count());
      extern void digs_game_tick(Cpu *c, uint64_t frame);
      digs_game_tick(c, renderer_present_count());
      extern void pot_bush_game_tick(Cpu *c, uint64_t frame);
      pot_bush_game_tick(c, renderer_present_count());
      extern void shell_spots_tick(Cpu *c, uint64_t frame);
      shell_spots_tick(c, renderer_present_count());
      extern void qol_tick(void);
      qol_tick();
      extern void vn_game_tick(Cpu *c);
      vn_game_tick(c);  // (EVERMAIDEN) runtime/vn_adapter.c: S / L, the screens
      extern void run_timer_tick(void);
      run_timer_tick();  // (run timer / LiveSplit: runtime/hle/run_timer.c)
      extern void pets_game_tick(Cpu *c);
      pets_game_tick(c); }
    extern uint64_t g_watch_lo, g_watch_hi;
    if (id == 0 && !g_pad_obj) g_pad_obj = c->x[1] - 8;
    if (id == 0 && !g_watch_lo && getenv("LARECOMP_WATCH_PAD")) {
        unsigned lo = 0x98 + 0x10, hi = 0x98 + 0x48;  // offsets from the controller manager
        sscanf(getenv("LARECOMP_WATCH_PAD"), "%x,%x", &lo, &hi);
        g_watch_lo = c->x[1] - 8 - 0x98 + lo;
        g_watch_hi = c->x[1] - 8 - 0x98 + hi;
        LOG("[input] watching controller object %llx\n", c->x[1] - 8);
    }
    bool menu = menu_input_captured();  // the overlay menu / name entry has the controls (typing there isn't for the game)
    uint64_t held = key_buttons | pad_buttons;
    atomic_fetch_and(&press_unseen, ~held);  // (the game sees these now)
    static uint64_t tap, tap_frame;  // (pressed and released since the last poll: held for the rest of this frame)
    {
        extern uint64_t renderer_present_count(void);
        uint64_t t = atomic_exchange(&tap_buttons, 0), f = renderer_present_count();
        if (t) {
            tap |= t, tap_frame = f;
            if (getenv("LARECOMP_INPUT")) LOG("[input] short press %#llx\n", (unsigned long long)t);
        } else if (f > tap_frame) tap = 0;
    }
    uint64_t b = menu ? script_buttons : held | tap | script_buttons;
    {
        extern uint64_t vn_held_skip_buttons(bool held);
        uint64_t since=atomic_load(&skip_since), now=SDL_GetTicks()+1;
        bool held_skip=!menu && since && now>=since && now-since>=200;
        b|=vn_held_skip_buttons(held_skip);
    }
    {   // injected Plus: held for ~10 presented frames (the game polls several times per frame)
        extern uint64_t renderer_present_count(void);
        static uint64_t until;
        if (g_inject_plus > 0) { until = renderer_present_count() + 10; g_inject_plus = 0; }
        if (renderer_present_count() < until) b |= 1ull << BTN_PLUS;
    }
    if (!menu) {  // (EVERMAIDEN) buttons pressed for the player (runtime/vn_adapter.c: L opens the load screen)
        extern uint64_t vn_injected_buttons(void);
        b |= vn_injected_buttons();
    }
    if (!menu) {  // (EVERMAIDEN) a wheel notch: its button held 6 presented frames, then at least 4 released (separate presses)
        extern uint64_t renderer_present_count(void);
        static uint64_t until, bits;
        uint64_t now = renderer_present_count(), w = atomic_exchange(&wheel_inject, 0);
        if (w && now >= until + 4) bits = w, until = now + 6;
        if (now < until) b |= bits;
    }
    if (!menu) {  // (EVERMAIDEN) the options' 언어 row with a third choice: left / right there are its (runtime/vn_adapter.c)
        extern uint64_t vn_lang_filter_buttons(uint64_t b);
        b = vn_lang_filter_buttons(b);
    }
    {   // (EVERMAIDEN) what the game is given now (runtime/vn_adapter.c: R held = fast-forward, no text-with-voice then)
        extern _Atomic uint64_t g_vn_buttons;
        g_vn_buttons = b;
    }
    int32_t lx = clamp_axis((menu ? 0 : key_lx + pad_lx) + script_lx), ly = clamp_axis((menu ? 0 : key_ly + pad_ly) + script_ly);
    int32_t rx = clamp_axis((menu ? 0 : key_rx + pad_rx) + script_rx), ry = clamp_axis((menu ? 0 : key_ry + pad_ry) + script_ry);
    extern bool mirror_input(void);  // mirror mode, the world on screen (runtime/hle/mirror.c): left and right swap
    bool mirrored = !menu && mirror_input();
    if (mirrored) {
        lx = -lx;
        uint64_t l = (b >> BTN_LEFT) & 1, r = (b >> BTN_RIGHT) & 1;
        b = (b & ~((1ull << BTN_LEFT) | (1ull << BTN_RIGHT))) | (l << BTN_RIGHT) | (r << BTN_LEFT);
    }
    // d-pad / arrow keys walk (setting) while the stick is at rest. "At rest" has a dead zone: a controller's stick
    // never reads exactly 0 (a DualSense rests at a few hundred), which used to turn the d-pad off altogether.
    if (!menu && g_settings.dpad_move && (int64_t)lx * lx + (int64_t)ly * ly < 8000ll * 8000) {
        uint64_t d = key_buttons | pad_buttons | script_buttons;
        int dx = (int)((d >> BTN_RIGHT) & 1) - (int)((d >> BTN_LEFT) & 1);
        if (mirrored) dx = -dx;
        int dy = (int)((d >> BTN_UP) & 1) - (int)((d >> BTN_DOWN) & 1);
        int32_t m = dx && dy ? 23170 : 32767;  // diagonals: same speed (32767 / sqrt 2)
        if (dx || dy) lx = dx * m, ly = dy * m;
    }
    {   // (EVERMAIDEN) left / right taken by the options' 언어 row: not as the stick either
        extern bool vn_lang_took_horizontal(void);
        if (!menu && vn_lang_took_horizontal()) lx = 0;
    }
    {   // door jumps stop Link for a moment before moving him (runtime/hle/doorjump.c): stick + d-pad released
        extern int32_t g_stick_lx, g_stick_ly;  // (what the player holds, before that: doorjump.c reads it)
        g_stick_lx = lx, g_stick_ly = ly;
        extern uint64_t g_stick_freeze_until;
        extern uint64_t renderer_present_count(void);
        if (renderer_present_count() < g_stick_freeze_until) {
            lx = ly = 0;
            b &= ~(0xfull << 12);
        }
    }
    // stick directions also appear as buttons (bits 16-23)
    if (lx < -16000) b |= 1ull << 16;
    if (ly > 16000) b |= 1ull << 17;
    if (lx > 16000) b |= 1ull << 18;
    if (ly < -16000) b |= 1ull << 19;
    if (rx < -16000) b |= 1ull << 20;
    if (ry > 16000) b |= 1ull << 21;
    if (rx > 16000) b |= 1ull << 22;
    if (ry < -16000) b |= 1ull << 23;
    {   // the pause menu's companion slot (runtime/hle/pets.c) takes the d-pad / sticks / A while the cursor is on it
        extern uint64_t pets_menu_input(uint64_t b, int32_t st[4]);
        int32_t st[4] = {lx, ly, rx, ry};
        b = pets_menu_input(b, st);
        // the check tracker drives the Map page in randomizer seeds (runtime/ui/tracker_overlay.mm): its cursor takes
        // the d-pad / left stick / A / Y (and B while one of its panels is open)
        extern uint64_t tracker_map_input(uint64_t b, int32_t st[4]);
        b = tracker_map_input(b, st);
        lx = st[0], ly = st[1], rx = st[2], ry = st[3];
    }
    *(uint64_t *)(s + 8) = b;
    static uint64_t last_b;
    if (b != last_b && (getenv("LARECOMP_INPUT") || host_test)) LOG("[input] id %#x buttons %#llx (sampling %lld, lr %llx)\n", id, (unsigned long long)b, (long long)sampling, c->x[30]);
    last_b = b;
    *(int32_t *)(s + 16) = lx;
    *(int32_t *)(s + 20) = ly;
    { extern void input_note_rstick(int32_t ry); input_note_rstick(ry); }
    *(int32_t *)(s + 24) = rx;
    *(int32_t *)(s + 28) = ry;
    *(uint32_t *)(s + 32) = 1;  // IsConnected
}

// (EVERMAIDEN) Touch screen from the mouse. TouchScreenState<16>: sampling number, count, reserved, then 16 TouchStates
// {delta time, attributes (1 start, 2 end), finger id, x, y, diameter x, diameter y, rotation, reserved}.
static void fill_touch(uint8_t *out, uint64_t sampling) {
    static uint64_t seen_seq;
    memset(out, 0, 0x290);
    *(int64_t *)out = (int64_t)sampling;
    if (menu_input_captured() || (!touch_down && touch_latch <= 0)) return;
    if (touch_latch > 0) touch_latch--;
    *(int32_t *)(out + 8) = 1;
    uint8_t *t = out + 0x10;
    uint64_t seq = touch_seq;
    *(uint32_t *)(t + 8) = seq != seen_seq ? 1 : 0;  // Start on the first sample of a press
    seen_seq = seq;
    *(int32_t *)(t + 0xC) = 0;
    *(int32_t *)(t + 0x10) = touch_x;
    *(int32_t *)(t + 0x14) = touch_y;
    *(int32_t *)(t + 0x18) = 15;
    *(int32_t *)(t + 0x1C) = 15;
}
// (EVERMAIDEN) A tap at panel point x, y (1280x720) for the PC conveniences (the choice number keys: runtime/vn_adapter.c):
// a press the game's next 6 touch polls see, then released - as a quick click there
void input_touch_tap(int x, int y) {
    if (menu_input_captured()) return;
    touch_x = x < 0 ? 0 : x > 1279 ? 1279 : x;
    touch_y = y < 0 ? 0 : y > 719 ? 719 : y;
    touch_seq++;
    touch_latch = 6;
}
static _Atomic uint64_t touch_sampling;
HLE_FUNC("_ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE", hid_touch_state) {
    fill_touch(AP(0), ++touch_sampling);
}
HLE_FUNC("_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi", hid_touch_states) {
    int n = (int)c->x[1];
    if (n > 0) fill_touch(AP(0), ++touch_sampling);
    c->x[0] = n > 0 ? 1 : 0;  // (newest first: one sample)
}

HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", hid_state_fullkey) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", hid_state_dual) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj", hid_state_left) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", hid_state_handheld) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj", hid_state_right) { fill_state(c); }

// Array form used by SDK 14 clients. Return the one current host sample; the
// count is the number of valid entries, not the caller's requested capacity.
static void fill_states(Cpu *c, bool handheld) {
    int capacity = (int32_t)c->x[1];
    if (capacity <= 0 || handheld || *(uint32_t *)(uintptr_t)c->x[2] != 0) {
        c->x[0] = 0;
        return;
    }
    c->x[1] = c->x[2];
    fill_state(c);
    c->x[0] = 1;
}
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", hid_states_fullkey) { fill_states(c, false); }
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", hid_states_handheld) { fill_states(c, true); }

// The desktop input adapter exposes buttons, sticks, touch and rumble. It has no motion samples.
typedef struct {
    uint64_t delta_time, sampling_number;
    float acceleration[3], angular_velocity[3], angle[3], direction[3][3];
    uint32_t attributes, reserved;
} SixAxisState;
_Static_assert(sizeof(SixAxisState) == 0x60, "Switch six-axis state size");

HLE_FUNC("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", hid_motion_states) {
    SixAxisState *states = AP(0);
    int capacity = (int32_t)c->x[1];
    // v0 consumes its button sample count even when zero motion samples were returned.
    // Initialize the slots it may inspect to disconnected, stationary, identity orientation.
    const SixAxisState idle = {.direction = {{1,0,0},{0,1,0},{0,0,1}}};
    for (int i = 0; states && i < capacity && i < 17; ++i) states[i] = idle;
    c->x[0] = 0;
}

// FullKey for player 1 only (we report docked mode, where Handheld is unavailable)
HLE_FUNC("_ZN2nn3hid15GetNpadStyleSetERKj", hid_style_set) {
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[0];
    static int nlog;
    if (nlog++ < 4) LOG("[input] GetNpadStyleSet id %#x\n", id);
    c->x[0] = id == 0 ? 1 : 0;  // docked: no handheld controller
}

// BindNpadStyleSetUpdateEvent(id, SystemEventType*, clear mode): signaled once so the game sees a
// controller connected.
#include "../kernel.h"
HLE_FUNC("_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", hid_bind_style_event) {
    uint32_t w, r;
    KEvent *ev = kernel_create_event_pair(&w, &r);
    pthread_mutex_lock(&g_klock);
    kernel_signal(ev);
    pthread_mutex_unlock(&g_klock);
    uint64_t clear_mode = c->x[2];
    c->x[0] = c->x[1];
    c->x[1] = r;
    c->x[2] = 0;
    c->x[3] = clear_mode;
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
    LOG("[input] style set update event bound\n");
}

// The SDK vibration node graph stays recompiled; HID IPC 201/206 sends its
// output to rumble.h / SDL using the native-layout handles below.
HLE_FUNC("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", hid_init_vibration) { (void)c; }
HLE_FUNC("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_vibration_handles) {
    uint32_t *out = (uint32_t *)(uintptr_t)c->x[0];
    int n = (int)c->x[1] < 2 ? (int)c->x[1] : 2;
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[2];
    // Native wire layout is style, player, device index, padding (one byte each).
    // The old synthetic handles placed the style byte in padding.
    for (int i = 0; i < n; i++) out[i] = 3u | ((id & 0xFF) << 8) | ((uint32_t)i << 16);
    c->x[0] = (uint64_t)n;
}
HLE_FUNC("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", hid_vibration_info) {
    uint32_t *info = (uint32_t *)(uintptr_t)c->x[0];
    uint32_t h = *(uint32_t *)(uintptr_t)c->x[1];
    info[0] = 1;        // VibrationDeviceType_LinearResonantActuator
    int side = rumble_side(h);
    info[1] = side < 0 ? 0 : (uint32_t)side + 1;  // None=0, Left=1, Right=2
}
