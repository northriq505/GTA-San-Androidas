// Android window layer. The game creates Win32 windows (user32.cpp); on
// Android they all present into the one SurfaceView surface the Activity
// hands over through android_bridge.h. Input arrives on the UI thread, is
// queued, and is delivered on the game thread in pump_events(), mirroring how
// window.mm dispatches AppKit events.
#include "platform/energy.hpp"
#include "window.hpp"

#include "android_bridge.h"

#include "../input/keys.hpp"

#include <atomic>
#include <android/keycodes.h>
#include <android/native_window.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <variant>

namespace {

struct KeyEvent {
    const ma::host::input::Key* key;
    bool down;
    bool repeat;
};
struct MoveEvent {
    int32_t x, y;
};
struct ButtonEvent {
    unsigned button;
    bool down;
};
struct WheelEvent {
    int32_t delta;
};
struct FocusEvent {
    bool active;
};
using Event = std::variant<KeyEvent, MoveEvent, ButtonEvent, WheelEvent, FocusEvent>;

struct WindowEntry {
    std::string title;
    uint32_t width = 0;
    uint32_t height = 0;
    bool shown = false;
};

struct State {
    std::mutex mutex;
    uint32_t display_width = 0;
    uint32_t display_height = 0;
    float density = 1;
    ANativeWindow* surface = nullptr;
    uint64_t surface_generation = 0;
    uint64_t renderer_generation = 0;
    std::condition_variable renderer_released;
    uint32_t surface_width = 0;
    uint32_t surface_height = 0;
    std::deque<Event> events;
    std::map<uint32_t, WindowEntry> windows;
    uint32_t focus_hwnd = 0;
    // Activity focus is state, not an event: onResume usually happens before
    // the game creates its window, and Windows games wait for activation.
    bool focused = false;
    bool focus_delivered = false;
    uint32_t focus_delivered_hwnd = 0;
};

State& state() {
    static State* s = new State;
    return *s;
}

ma::host::platform::PostFn g_post;
ma::host::platform::InputCallbacks g_input;
bool g_user_input = true;
bool g_cursor_hidden = false;

void queue(Event e) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.events.push_back(e);
}

std::string_view key_name(int32_t code) {
    if (code >= AKEYCODE_A && code <= AKEYCODE_Z) {
        static const char* letters[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
                                        "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"};
        return letters[code - AKEYCODE_A];
    }
    if (code >= AKEYCODE_0 && code <= AKEYCODE_9) {
        static const char* digits[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
        return digits[code - AKEYCODE_0];
    }
    if (code >= AKEYCODE_NUMPAD_0 && code <= AKEYCODE_NUMPAD_9) {
        static const char* nums[] = {"num0", "num1", "num2", "num3", "num4",
                                     "num5", "num6", "num7", "num8", "num9"};
        return nums[code - AKEYCODE_NUMPAD_0];
    }
    if (code >= AKEYCODE_F1 && code <= AKEYCODE_F12) {
        static const char* fn[] = {"f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12"};
        return fn[code - AKEYCODE_F1];
    }
    switch (code) {
    case AKEYCODE_SPACE: return "space";
    case AKEYCODE_ENTER: return "return";
    case AKEYCODE_NUMPAD_ENTER: return "numenter";
    case AKEYCODE_TAB: return "tab";
    case AKEYCODE_ESCAPE: return "escape";
    case AKEYCODE_DEL: return "backspace";
    case AKEYCODE_FORWARD_DEL: return "delete";
    case AKEYCODE_INSERT: return "insert";
    case AKEYCODE_MOVE_HOME: return "home";
    case AKEYCODE_MOVE_END: return "end";
    case AKEYCODE_PAGE_UP: return "pageup";
    case AKEYCODE_PAGE_DOWN: return "pagedown";
    case AKEYCODE_DPAD_UP: return "up";
    case AKEYCODE_DPAD_DOWN: return "down";
    case AKEYCODE_DPAD_LEFT: return "left";
    case AKEYCODE_DPAD_RIGHT: return "right";
    case AKEYCODE_SHIFT_LEFT: return "lshift";
    case AKEYCODE_SHIFT_RIGHT: return "rshift";
    case AKEYCODE_CTRL_LEFT: return "lctrl";
    case AKEYCODE_CTRL_RIGHT: return "rctrl";
    case AKEYCODE_ALT_LEFT: return "lalt";
    case AKEYCODE_ALT_RIGHT: return "ralt";
    case AKEYCODE_CAPS_LOCK: return "capslock";
    case AKEYCODE_COMMA: return "comma";
    case AKEYCODE_PERIOD: return "period";
    case AKEYCODE_GRAVE: return "grave";
    case AKEYCODE_MINUS: return "minus";
    case AKEYCODE_EQUALS: return "equals";
    case AKEYCODE_LEFT_BRACKET: return "lbracket";
    case AKEYCODE_RIGHT_BRACKET: return "rbracket";
    case AKEYCODE_BACKSLASH: return "backslash";
    case AKEYCODE_SEMICOLON: return "semicolon";
    case AKEYCODE_APOSTROPHE: return "apostrophe";
    case AKEYCODE_SLASH: return "slash";
    case AKEYCODE_NUMPAD_DIVIDE: return "numdivide";
    case AKEYCODE_NUMPAD_MULTIPLY: return "nummultiply";
    case AKEYCODE_NUMPAD_SUBTRACT: return "numminus";
    case AKEYCODE_NUMPAD_ADD: return "numplus";
    case AKEYCODE_NUMPAD_DOT: return "numdecimal";
    default: return {};
    }
}

}

extern "C" {

void ma_host_android_set_display(uint32_t width, uint32_t height, float density) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (width == s.display_width && height == s.display_height && density == s.density) {
        return;
    }
    s.display_width = width;
    s.display_height = height;
    s.density = density > 0 ? density : 1;
    std::fprintf(stderr, "[RES] display %ux%u density %.2f\n", width, height, static_cast<double>(s.density));
}

void ma_host_android_set_surface(ANativeWindow* window, uint32_t width, uint32_t height) {
    State& s = state();
    std::unique_lock lock(s.mutex);
    if (window && window == s.surface && width == s.surface_width && height == s.surface_height) {
        return;  // surfaceChanged with nothing new
    }
    uint64_t old = s.surface_generation;
    ++s.surface_generation;
    if (s.renderer_generation != 0 && s.renderer_generation == old) {
        // The renderer presents on the game thread at the next frame; bounded
        // so a stalled game cannot hang the UI thread (ANR).
        bool released = s.renderer_released.wait_for(lock, std::chrono::seconds(2),
                                                     [&] { return s.renderer_generation != old; });
        if (!released) {
            std::fprintf(stderr, "[WINDOW] renderer did not release surface generation %llu in 2 s\n",
                         static_cast<unsigned long long>(old));
        }
    }
    if (window) {
        ANativeWindow_acquire(window);
    }
    if (s.surface) {
        ANativeWindow_release(s.surface);
    }
    s.surface = window;
    s.surface_width = width;
    s.surface_height = height;
    // RES: the mode list follows the live surface, so a fold/unfold (or
    // rotation) that changes the surface offers the new native resolution.
    std::fprintf(stderr, "[RES] surface %s %ux%u (generation %llu)\n", window ? "attached" : "detached", width, height,
                 static_cast<unsigned long long>(s.surface_generation));
    ma::host::energy::set_window(window);  // display-rate hint re-apply (docs/modern/13)
    std::fprintf(stderr, "[WINDOW] surface %s %ux%u\n", window ? "attached" : "detached", width, height);
}

ANativeWindow* ma_host_android_acquire_surface(uint64_t* generation) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (generation) {
        *generation = s.surface_generation;
    }
    if (s.surface) {
        ANativeWindow_acquire(s.surface);
    }
    return s.surface;
}

void ma_host_android_surface_in_use(uint64_t generation) {
    State& s = state();
    {
        std::lock_guard lock(s.mutex);
        s.renderer_generation = generation;
    }
    s.renderer_released.notify_all();
}

void ma_host_android_set_focus(int focused) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.focused = focused != 0;
}

void ma_host_android_key(int32_t keycode, int down, int repeat) {
    std::string_view name = key_name(keycode);
    const ma::host::input::Key* key = name.empty() ? nullptr : ma::host::input::key_for_name(name);
    // CLEO Tahap 1.1 probe: log once per distinct key the first time it
    // reaches the host (Java dispatchKeyEvent -> nativeKey). This proves
    // whether a key (e.g. J/M from a scrcpy --otg HID keyboard) arrives at
    // all, before the queue / game-thread delivery below.
    if (!key) {
        static std::set<int32_t> seen_unmapped;
        if (down && seen_unmapped.insert(keycode).second) {
            std::fprintf(stderr, "[CLEO-INPUT] key android=%d name=? (unmapped, no vk)\n",
                         static_cast<int>(keycode));
        }
        return;
    }
    if (down && !repeat) {
        static std::set<int32_t> seen;
        if (seen.insert(keycode).second) {
            std::fprintf(stderr, "[CLEO-INPUT] key '%.*s' android=%d vk=0x%02X down\n",
                         static_cast<int>(name.size()), name.data(), static_cast<int>(keycode),
                         static_cast<unsigned>(key->vk));
        }
    }
    queue(KeyEvent{key, down != 0, repeat != 0});
}

void ma_host_android_mouse_move(int32_t x, int32_t y) { queue(MoveEvent{x, y}); }

void ma_host_android_mouse_button(uint32_t button, int down) { queue(ButtonEvent{button, down != 0}); }

void ma_host_android_mouse_wheel(int32_t delta) { queue(WheelEvent{delta}); }

}

namespace ma::host::platform {

std::vector<DisplayInfo> displays() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (s.display_width == 0 || s.display_height == 0) {
        return {};
    }
    return {{"Android display", s.display_width, s.display_height, s.density, true}};
}

DisplayMode display_pixels(uint32_t) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    // RES: the live surface is the panel the game presents to; on a
    // foldable it changes on fold/unfold while the display metrics do not.
    if (s.surface_width != 0 && s.surface_height != 0) {
        return {s.surface_width, s.surface_height};
    }
    if (s.display_width == 0 || s.display_height == 0) {
        return {};
    }
    return {s.display_width, s.display_height};
}

void set_post_callback(PostFn post) { g_post = std::move(post); }

void set_input_callbacks(InputCallbacks callbacks) { g_input = std::move(callbacks); }

void set_user_input(bool enabled) { g_user_input = enabled; }

// Android has no system cursor over a fullscreen game surface; the hidden
// flag is kept so a future mouse-pointer overlay can honour it.
void set_cursor_hidden(bool hidden) { g_cursor_hidden = hidden; }

// Pointer capture (View.requestPointerCapture) is not wired yet: mouse
// positions are absolute surface pixels and the cursor cannot be warped.
bool mouse_captured() { return false; }

void warp_cursor(uint32_t, int32_t, int32_t) {}

void create_window(uint32_t hwnd, const std::string& title, uint32_t width, uint32_t height) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.windows[hwnd] = {title, width, height, false};
    if (s.focus_hwnd == 0) {
        s.focus_hwnd = hwnd;
    }
    std::fprintf(stderr, "[WINDOW] create hwnd=0x%x \"%s\" %ux%u\n", hwnd, title.c_str(), width, height);
}

void destroy_window(uint32_t hwnd) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.windows.erase(hwnd);
    if (s.focus_hwnd == hwnd) {
        s.focus_hwnd = s.windows.empty() ? 0 : s.windows.begin()->first;
    }
}

void show_window(uint32_t hwnd, bool show) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (auto it = s.windows.find(hwnd); it != s.windows.end()) {
        it->second.shown = show;
        if (show) {
            s.focus_hwnd = hwnd;
        }
    }
}

void set_title(uint32_t hwnd, const std::string& title) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (auto it = s.windows.find(hwnd); it != s.windows.end()) {
        it->second.title = title;
    }
}

void set_client_pixels(uint32_t hwnd, uint32_t width, uint32_t height) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (auto it = s.windows.find(hwnd); it != s.windows.end()) {
        it->second.width = width;
        it->second.height = height;
    }
}

// The renderer's presentation target. On macOS this is the CAMetalLayer of
// the window; on Android every game window presents into the Activity's
// surface, returned as an ANativeWindow* (nullptr while it is detached).
void* metal_layer(uint32_t hwnd) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (!s.windows.contains(hwnd)) {
        return nullptr;
    }
    return s.surface;
}

void pump_events() {
    std::deque<Event> events;
    uint32_t hwnd = 0;
    bool focus_change = false;
    bool focused = false;
    {
        State& s = state();
        std::lock_guard lock(s.mutex);
        events.swap(s.events);
        hwnd = s.focus_hwnd;
        if (hwnd != 0 && (s.focused != s.focus_delivered || hwnd != s.focus_delivered_hwnd)) {
            focus_change = true;
            focused = s.focused;
            s.focus_delivered = s.focused;
            s.focus_delivered_hwnd = hwnd;
        }
    }
    if (hwnd == 0) {
        return;
    }
    if (focus_change && g_input.focus) {
        std::fprintf(stderr, "[WINDOW] focus %s -> hwnd 0x%x\n", focused ? "gained" : "lost", hwnd);
        g_input.focus(hwnd, focused);
    }
    for (const Event& e : events) {
        if (const auto* f = std::get_if<FocusEvent>(&e)) {
            if (g_input.focus) {
                g_input.focus(hwnd, f->active);
            }
            continue;
        }
        if (!g_user_input) {
            continue;
        }
        if (const auto* k = std::get_if<KeyEvent>(&e); k && g_input.key) {
            g_input.key(hwnd, *k->key, k->down, k->repeat);
        } else if (const auto* m = std::get_if<MoveEvent>(&e); m && g_input.move) {
            g_input.move(hwnd, m->x, m->y);
        } else if (const auto* b = std::get_if<ButtonEvent>(&e); b && g_input.button) {
            g_input.button(hwnd, b->button, b->down);
        } else if (const auto* w = std::get_if<WheelEvent>(&e); w && g_input.wheel) {
            g_input.wheel(hwnd, w->delta);
        }
    }
}

bool has_window_server() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    return s.display_width != 0;
}

}

namespace {
std::atomic<int> g_ui_request{0};
}

extern "C" void ma_host_android_request_ui(int request) { g_ui_request.store(request, std::memory_order_relaxed); }
extern "C" int ma_host_android_take_ui_request(void) { return g_ui_request.exchange(0, std::memory_order_relaxed); }
