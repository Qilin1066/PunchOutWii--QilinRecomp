// The window and presentation (display.hpp).
//
// Each present draws into the window's image (or, headless, the target)
// with dynamic rendering: black, then the picture through its look in the
// rectangle the scaling gives, then the overlay. Before that, the passes on the
// picture itself (post.hpp: SMAA, FSR 1), where the settings ask for them. One present is in flight at
// a time (the fence is waited for before the next is recorded), so the one
// descriptor set is rewritten for each.
#include "qilin/host/display.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/show_watch.hpp"
#include "qilin/host/surface_losses.hpp"
#include "qilin/host/refresh_rate.hpp"
#include "qilin/host/rumble.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/controller_history.hpp"
#include "qilin/host/analog.hpp"
#include <array>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <string_view>
#include <thread>
#include <utility>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "post.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/player_light.hpp"
#include "qilin/host/viewport.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/host/driver_ahead.hpp"
#include "shaders.inc"

#if defined(__linux__) && !defined(__ANDROID__)
#include <cerrno>
#include <optional>
#include <unistd.h>
#endif

namespace qilin::host {

namespace {
struct GamepadButton {
    SDL_GamepadButton sdl;
    uint32_t bit;
};
static constexpr GamepadButton kGamepadButtons[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, kPadUp},         {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kPadDown},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kPadLeft},     {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kPadRight},
    {SDL_GAMEPAD_BUTTON_SOUTH, kPadA},            {SDL_GAMEPAD_BUTTON_EAST, kPadB},
    {SDL_GAMEPAD_BUTTON_WEST, kPadX},             {SDL_GAMEPAD_BUTTON_NORTH, kPadY},
    {SDL_GAMEPAD_BUTTON_START, kPadStart},        {SDL_GAMEPAD_BUTTON_BACK, kPadBack},
    {SDL_GAMEPAD_BUTTON_GUIDE, kPadGuide},        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kPadLB},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kPadRB},  {SDL_GAMEPAD_BUTTON_LEFT_STICK, kPadL3},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kPadR3},
    {SDL_GAMEPAD_BUTTON_MISC1, kPadMisc},         {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, kPadP1},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, kPadP2},    {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, kPadP3},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, kPadP4},    {SDL_GAMEPAD_BUTTON_TOUCHPAD, kPadTouchpad},
};

// The pad bits of this pad's face buttons (south, east, west, north), by the
// letters SDL says are printed on them (pad.hpp, face_buttons).
std::array<uint32_t, 4> face_bits(SDL_Gamepad* pad) {
    const auto label = [pad](SDL_GamepadButton b) {
        switch (SDL_GetGamepadButtonLabel(pad, b)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return FaceLabel::a;
        case SDL_GAMEPAD_BUTTON_LABEL_B: return FaceLabel::b;
        case SDL_GAMEPAD_BUTTON_LABEL_X: return FaceLabel::x;
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return FaceLabel::y;
        case SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN: return FaceLabel::unknown;
        default: return FaceLabel::other;
        }
    };
    return face_buttons({label(SDL_GAMEPAD_BUTTON_SOUTH), label(SDL_GAMEPAD_BUTTON_EAST),
                         label(SDL_GAMEPAD_BUTTON_WEST), label(SDL_GAMEPAD_BUTTON_NORTH)});
}

// Keep a completed squeeze for one update; a trigger still held uses
// the current pressure instead of the highest pressure seen this poll.
int sampled_trigger(SDL_Gamepad* pad, SDL_GamepadAxis axis, int peak) {
    const int current = SDL_GetGamepadAxis(pad, axis);
    return current > 0 ? current : peak;
}

bool accepts_event(const SDL_Event& event, SDL_WindowID window) {
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
        return event.window.windowID == window;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return event.key.windowID == window;
    case SDL_EVENT_TEXT_INPUT: return event.text.windowID == window;
    case SDL_EVENT_TEXT_EDITING: return event.edit.windowID == window;
    case SDL_EVENT_TEXT_EDITING_CANDIDATES: return event.edit_candidates.windowID == window;
    case SDL_EVENT_MOUSE_MOTION: return event.motion.windowID == window;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return event.button.windowID == window;
    case SDL_EVENT_MOUSE_WHEEL: return event.wheel.windowID == window;
    default: return true;
    }
}

constexpr VkFormat kFrameFormat = VK_FORMAT_R8G8B8A8_UNORM;

// The window has another surface to draw on than the one it was made with (Display::surface_renewed).
std::atomic<bool> g_new_surface{false};

#if !defined(QILIN_IOS)
VkSurfaceKHR make_sdl_surface(VkInstance instance, void* window) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(window), instance, nullptr, &s))
        die("cannot create a Vulkan surface for the window: %s", SDL_GetError());
    return s;
}
#else
// iPadOS and iOS: the window is a Metal one, and its surface is made from its
// layer here, so SDL never looks for a Vulkan library of its own (MoltenVK
// is linked in, and SDL's search would find volk's names first). A surface
// made again (recreate_surface) is the same view's.
SDL_MetalView g_metal_view = nullptr;
VkSurfaceKHR make_metal_surface(VkInstance instance, void* window) {
    if (!g_metal_view) g_metal_view = SDL_Metal_CreateView(static_cast<SDL_Window*>(window));
    if (!g_metal_view) die("cannot make a Metal view for the window: %s", SDL_GetError());
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = static_cast<const CAMetalLayer*>(SDL_Metal_GetLayer(g_metal_view));
    if (!ci.pLayer) die("the window's Metal view has no layer: %s", SDL_GetError());
    VkSurfaceKHR s = VK_NULL_HANDLE;
    check(vkCreateMetalSurfaceEXT(instance, &ci, nullptr, &s), "vkCreateMetalSurfaceEXT");
    return s;
}
#endif

void need_format(const Gpu& gpu, VkFormat f, VkFormatFeatureFlags want, const char* what) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(gpu.physical, f, &p);
    if ((p.optimalTilingFeatures & want) != want) die("%s: the GPU can't use format %d for that", what, static_cast<int>(f));
}

struct Push {
    float lines[2];
    float scanlines, mask;
    std::array<std::array<float, 4>, 3> colours;  // (picture.hpp's Colours)
    float power;
};

VkShaderModule module(const Gpu& gpu, const uint32_t* words, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = words;
    VkShaderModule m;
    check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// What the console says about controllers, so a player can see what SDL found.
void say(const char* format, ...) {
    va_list a;
    va_start(a, format);
    std::fputs("punchout: ", stderr);
    std::vfprintf(stderr, format, a);
    std::fputc('\n', stderr);
    va_end(a);
    std::fflush(stderr);
}

// Every joystick SDL sees, and whether it knows its layout (a gamepad).
void list_controllers() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (n == 0) say("controllers: none found (keyboard and mouse only). One plugged in later is picked up.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        say("controllers: \"%s\" (vendor %04x, product %04x)%s", name ? name : "?", SDL_GetJoystickVendorForID(ids[i]),
            SDL_GetJoystickProductForID(ids[i]),
            SDL_IsGamepad(ids[i]) ? "" : ": SDL doesn't know its button layout, so it can't be used as a pad (its line in a "
                                         "gamecontrollerdb.txt next to the program gives it one)");
    }
    SDL_free(ids);
}

// Every display with its name as the settings keep it: SDL's, and where displays share one (two
// monitors of the same model), " (2)", " (3)" ... after the second's and later ones', so that each
// can be chosen (by its name alone, the first was always the one taken).
std::vector<std::pair<SDL_DisplayID, std::string>> named_displays() {
    std::vector<std::pair<SDL_DisplayID, std::string>> out;
    std::vector<std::string> plain;  // SDL's names of those so far
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n; ++i) {
            const char* name = SDL_GetDisplayName(ids[i]);
            if (!name) continue;
            const auto same = std::count(plain.begin(), plain.end(), name);
            plain.push_back(name);
            out.emplace_back(ids[i], same ? std::string(name) + " (" + std::to_string(same + 1) + ")" : std::string(name));
        }
        SDL_free(ids);
    }
    return out;
}

SDL_DisplayID display_named(const std::string& name) {
    if (name.empty()) return SDL_GetPrimaryDisplay();
    SDL_DisplayID found = 0;
    for (const auto& [id, named] : named_displays())
        if (!found && named == name) found = id;
    if (!found) {
        SDL_Log("the settings' display \"%s\" isn't connected: using the main one", name.c_str());
        return SDL_GetPrimaryDisplay();
    }
    return found;
}
}  // namespace

struct Display::Impl {
    std::array<bool, SDL_SCANCODE_COUNT> tapped_keys{};
    std::array<bool, SDL_SCANCODE_COUNT> consumed_keys{};
    SDL_MouseButtonFlags consumed_mouse = 0;
    SDL_MouseButtonFlags menu_mouse_buttons = 0;
    uint32_t menu_pad_buttons = 0;
    std::function<uint32_t(uint32_t, uint32_t)> pad_filter;
    std::vector<std::string> refused;  // (Linux: refused_pads)
    uint64_t refused_at = 0;
    std::array<bool, SDL_SCANCODE_COUNT> game_keys{};
    SDL_MouseButtonFlags polled_clicks = 0;  // the presses the last poll saw (kept for a resample)
    // Let go and pressed again since the look before (again, pad_again, keys_again); a press a resample saw before its
    // event was taken isn't one.
    std::array<bool, SDL_SCANCODE_COUNT> again_keys{}, early_keys{};
    uint32_t again = 0, early_mouse = 0;

    Options options;
    Picture picture;
    SDL_Window* window = nullptr;
    Gpu gpu;
    Post post;  // SMAA and FSR 1 before the look
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkSemaphore> rendered;  // one per swapchain image
    // Gpu::present_fences: each image's last present's fence, so that its `rendered` semaphore is
    // signalled again, or destroyed with the old swapchain, only once that present is done with it.
    // Without them (or once one doesn't come: bounded, then off) the device's idleness stands in.
    std::vector<VkFence> presented;
    bool present_fences = false;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    Buffer staging;
    Image frame;      // the uploaded frame
    Image target;     // headless: what's presented
    bool need_rebuild = false;
    bool fullscreen_changed = false;  // (take_fullscreen_changed)
    bool vsync_built = true;  // the present mode the swapchain has
    bool vrr_built = false;   // ... and the variable-refresh setting it was chosen for (present_mode)
    // iPadOS: the app isn't in front (in the background, or the system's view
    // over it). Nothing is drawn or submitted then (in_background).
    bool background = false;
    // The system's word on the app itself (app_event_watch), and what is done as it goes (set_background_step).
    std::atomic<bool> low_memory{false};  // (take_low_memory)
    unsigned surfaces_made = 0;  // (the tests')
    int lose_surfaces = 0;       // (the tests')
    std::thread::id loop_thread;  // the one that made the window: SDL's events come on it, inside poll
    bool app_watched = false;
    std::function<void()> on_background;
    static bool SDLCALL app_event_watch(void* user, SDL_Event* event);
    void finish_submitted();
    // Rebuilds for a suboptimal swapchain since the window last changed size:
    // a few, then it is used as it is (a surface that stays suboptimal would
    // otherwise cost a rebuild, with a wait for the GPU, every frame).
    unsigned suboptimal_rebuilds = 0;
    SurfaceLosses surfaces_lost;  // in a row, without a present between
    FailingFor swapchain_refused;
    ShowWatch show_watch;         // no frame reaching the window for seconds: said in the log
    const char* not_shown = nullptr;  // why show_now's last picture didn't reach the window (null: nothing to show it on)
    std::chrono::steady_clock::time_point hidden_next{};  // minimised: the next present's time
    bool acquire_stuck = false;  // the last acquire got no image in time (show)
    // With vsync and VK_KHR_present_wait: each present has an id, and the next
    // frame waits until the one before is on screen, so at most one waits in
    // the queue (a frame less latency than a full FIFO queue). 0: none yet on
    // this swapchain.
    uint64_t present_id = 0, waitable_id = 0;
    PresentStats present_stats;
    uint32_t buttons = 0;
    struct Pad {
        PlayerLight light;
        SDL_Gamepad* pad = nullptr;
        SDL_JoystickID id = 0;
        std::string key;
        uint32_t tapped = 0;
        int trigger_tap_l = 0, trigger_tap_r = 0;
        uint32_t analog_held = 0;
        RumbleOutput rumble;
        uint32_t buttons = 0;
        uint32_t again = 0, early = 0;  // (Impl::again_keys)
        float stick_x = 0, stick_y = 0;
        bool awaiting_release = false;
        bool pressed = false;  // a button seen since it was opened (said once; it has joined)
        uint32_t consumed_buttons = 0, menu_tapped = 0;
        // kPadA..kPadY for its south, east, west and north buttons (face_bits).
        std::array<uint32_t, 4> faces{kPadA, kPadB, kPadX, kPadY};
    };
    // The pad bit of an SDL button on this pad: the face buttons by its labels.
    static uint32_t bit_for(const Pad& pad, SDL_GamepadButton button, uint32_t bit) {
        switch (button) {
        case SDL_GAMEPAD_BUTTON_SOUTH: return pad.faces[0];
        case SDL_GAMEPAD_BUTTON_EAST: return pad.faces[1];
        case SDL_GAMEPAD_BUTTON_WEST: return pad.faces[2];
        case SDL_GAMEPAD_BUTTON_NORTH: return pad.faces[3];
        default: return bit;
        }
    }
    std::vector<Pad> pads;                // every controller, as opened
    uint64_t next_pad_scan = 0;
    bool pad_topology_changed = false;
    // Controllers SDL lists but can't open (held by another program, say): tried again at each
    // scan, a second apart, but said once, not every second.
    std::vector<SDL_JoystickID> unopenable;
    unsigned stick_threshold = 50, trigger_threshold = 50, pointer_deadzone = 25, rumble_strength = 100;
    int player_of[2] = {0, 1};  // whose light the controllers at the two places show
    bool stick_one_way = false;  // ... one direction at a time
    bool stick_as_cross = true;  // the left stick presses Up/Down/Left/Right too
    bool cursor_hidden = false;
    std::array<std::string, 2> selected;
    std::vector<std::string> joined;   // in the order each first had a button pressed
    ControllerPaths last_paths;
    // The controllers from a display to the one made in its place (Display::leave_pads).
    struct KeptPads {
        std::vector<Pad> pads;
        std::vector<std::string> joined;
        ControllerPaths last_paths;
        decltype(Impl::selected) selected;
    };
    static std::optional<KeptPads>& kept_pads() {
        static std::optional<KeptPads> kept;
        return kept;
    }
    bool pads_left = false;  // left for the next display: SDL's gamepads aren't stopped with this one
    void let_go_of_card();
    bool controller_history_warned = false;
    bool log_input = false;    // PUNCHOUT_INPUT_LOG: every change of the buttons
    uint32_t logged = 0;

    std::vector<std::string> left_rumbling;  // the controllers that went away while they rumbled (their keys)
    // Every controller is played with: the first SDL lists can be a virtual pad or a wheel's base.
    void open_pad(SDL_JoystickID id) {
        for (const Pad& p : pads)
            if (p.id == id) return;
        SDL_Gamepad* pad = SDL_OpenGamepad(id);
        if (!pad) {
            if (std::find(unopenable.begin(), unopenable.end(), id) == unopenable.end()) {
                unopenable.push_back(id);
                say("controllers: can't open \"%s\": %s", SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "?", SDL_GetError());
            }
            return;
        }
        std::erase(unopenable, id);
        char guid[33]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
        const char* identity = SDL_GetGamepadSerial(pad);
        std::string key = std::string(guid) + ":s:";
        if (!identity || !*identity) { identity = SDL_GetGamepadName(pad); key = std::string(guid) + ":n:"; }
        // Hex keeps serials/paths safe in the ini format, including #, commas and spaces.
        constexpr char hex[] = "0123456789abcdef";
        if (identity) for (const unsigned char* at = reinterpret_cast<const unsigned char*>(identity); *at; ++at) {
            key += hex[*at >> 4]; key += hex[*at & 15];
        }
        std::vector<std::string> open;
        for (const Pad& existing : pads) open.push_back(existing.key);
        const char* path = SDL_GetGamepadPath(pad);
        const std::string token = path && *path ? controller_path_fingerprint(path) : std::string();
        key = controller_key(key, token.c_str(), open, last_paths);
        if (!token.empty()) last_paths[key] = token;
        Pad entry;
        entry.pad = pad; entry.id = id; entry.key = key;
        entry.faces = face_bits(pad);
        entry.pressed = std::find(joined.begin(), joined.end(), key) != joined.end();
        // Gone in the middle of a rumble (its battery, the cable, out of range) it wasn't told to stop, and may
        // still be at it. (SDL sends nothing for a value it holds already: the faintest one first.)
        if (std::erase(left_rumbling, key)) (void)SDL_RumbleGamepad(pad, 1, 1, 1), (void)SDL_RumbleGamepad(pad, 0, 0, 0);
        pads.push_back(std::move(entry));
        pad_topology_changed = true;
        const char* name = SDL_GetGamepadName(pad);
        say("controllers: \"%s\" connected (press a button to check it)", name ? name : "a controller");
    }
    void close_pad(SDL_JoystickID id) {
        std::erase(unopenable, id);  // unplugged before it could be opened: forget it
        for (size_t i = 0; i < pads.size(); ++i)
            if (pads[i].id == id) {
                const char* name = SDL_GetGamepadName(pads[i].pad);
                say("controllers: \"%s\" disconnected", name ? name : "the controller");
                if (!pads[i].rumble.is_stopped() && std::find(left_rumbling.begin(), left_rumbling.end(), pads[i].key) == left_rumbling.end())
                    left_rumbling.push_back(pads[i].key);
                SDL_RumbleGamepad(pads[i].pad, 0, 0, 0);
                SDL_CloseGamepad(pads[i].pad);
                pads.erase(pads.begin() + static_cast<std::ptrdiff_t>(i));
                pad_topology_changed = true;
                return;
            }
    }
    void close_disconnected_pads() {
        for (size_t i = pads.size(); i > 0;) {
            --i;
            if (!SDL_GamepadConnected(pads[i].pad)) close_pad(pads[i].id);
        }
    }

    void remember_bound_controllers() {
        if (options.controller_history.empty()) return;
        for (const Pad& pad : pads) {
            if (std::find(selected.begin(), selected.end(), pad.key) == selected.end()) continue;
            const auto remembered = last_paths.find(pad.key);
            if (remembered == last_paths.end()) continue;
            if (!remember_controller_path(options.controller_history, pad.key, remembered->second) && !controller_history_warned) {
                say("controllers: could not save the controller binding history");
                controller_history_warned = true;
            }
        }
    }

    void refresh_gamepads(bool force_scan) {
        close_disconnected_pads();
        if (force_scan || SDL_GetTicks() >= next_pad_scan) open_all_pads();
        // A remove and add can describe the same controller changing modes.
        // Give it a chance to reclaim its identity before filling vacancies.
        if (!pad_topology_changed) return;
        pad_topology_changed = false;
        remember_bound_controllers();
        fill_automatic_places();
    }

    void open_all_pads() {
        next_pad_scan = SDL_GetTicks() + 1000;
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            // An id SDL no longer lists is gone for good (SDL doesn't reuse them), even if its
            // removal event was missed.
            std::erase_if(unopenable, [&](SDL_JoystickID id) { return std::find(ids, ids + n, id) == ids + n; });
            for (int i = 0; i < n; ++i) open_pad(ids[i]);
            SDL_free(ids);
        }
    }
    void fill_automatic_places() {
        const auto automatic = [&](const std::string& key) {
            return std::find(selected.begin(), selected.end(), key) == selected.end();
        };
        const auto find_pad = [&](const std::string& key) {
            return std::find_if(pads.begin(), pads.end(), [&](const Pad& pad) { return pad.key == key; });
        };
        auto places = std::count(selected.begin(), selected.end(), std::string{});
        size_t first_waiting = 0;
        while (first_waiting != joined.size() && places > 0) {
            if (automatic(joined[first_waiting])) --places;
            ++first_waiting;
        }
        // Keep connected pads in place, and give each hole to the first waiting pad.
        for (size_t slot = 0; slot < first_waiting; ++slot) {
            if (!automatic(joined[slot]) || find_pad(joined[slot]) != pads.end()) continue;
            const auto waiting = std::find_if(joined.begin() + first_waiting, joined.end(), [&](const std::string& key) {
                return automatic(key) && find_pad(key) != pads.end();
            });
            if (waiting == joined.end()) break;
            joined[slot] = std::move(*waiting);
            joined.erase(waiting);
        }
    }

    size_t join_pad(const Pad& pad) {
        if (std::find(joined.begin(), joined.end(), pad.key) == joined.end()) joined.push_back(pad.key);
        fill_automatic_places();
        return static_cast<size_t>(std::find(joined.begin(), joined.end(), pad.key) - joined.begin());
    }
    Pad* pad_at(int place) {
        if (place < 0 || place > 1) return nullptr;
        const std::string* key = &selected[static_cast<size_t>(place)];  // (not a copy: a pass asks for each place twice)
        // Saved bindings can contain duplicates. The first explicit port owns the pad.
        if (!key->empty() && std::find(selected.begin(), selected.begin() + place, *key) != selected.begin() + place)
            return nullptr;
        if (key->empty()) {
            int automatic = place == 1 && selected[0].empty() ? 1 : 0;
            for (const std::string& joined_key : joined) {
                if ((!selected[0].empty() && joined_key == selected[0]) ||
                    (!selected[1].empty() && joined_key == selected[1])) continue;
                if (automatic-- == 0) { key = &joined_key; break; }
            }
        }
        if (key->empty()) return nullptr;
        for (Pad& pad : pads) if (pad.key == *key) return &pad;
        return nullptr;
    }

    float stick_x = 0, stick_y = 0;
    bool moved = false;
    bool moved_unfocused = false;  // (seen while another window had the focus: reported when it's back)
    float mouse_x = 0, mouse_y = 0;  // window pixels
    float pic_x = 0, pic_y = 0, pic_w = 0, pic_h = 0;  // the picture's place, last present
    bool pointer_reproject = false;

    void set_pointer_picture(const VkRect2D& rect) {
        const float x = float(rect.offset.x), y = float(rect.offset.y);
        const float w = float(rect.extent.width), h = float(rect.extent.height);
        pointer_reproject |= x != pic_x || y != pic_y || w != pic_w || h != pic_h;
        pic_x = x; pic_y = y; pic_w = w; pic_h = h;
    }
    std::function<bool(const void*)> hook;
    // set_live_resize's step, and whether it is running (never re-entered: it presents, and a
    // present may pump the window's messages).
    std::function<void()> live_step;
    bool in_live_step = false;
    SDL_EventFilter live_watch = nullptr;  // set_live_resize's event watch, once added
    std::function<void(VkCommandBuffer)> overlay;

    // The picture's drawing.
    VkShaderModule vert = VK_NULL_HANDLE, plain = VK_NULL_HANDLE, crt = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
    VkFormat pipeline_format = VK_FORMAT_UNDEFINED;
    VkPipeline pipelines[4] = {};  // by Look, and 2 on with the player's own colours (made when first asked for)

    // What was shown last, for present_again.
    VkImage last_image = VK_NULL_HANDLE;  // null: the uploaded frame
    VkImageView last_view = VK_NULL_HANDLE;
    uint32_t last_w = 0, last_h = 0, last_lines = 0;
    float last_aspect = 16.0f / 9.0f;
    bool shown_any = false;
    bool headless_pixels_ready = false;
    FrameTimes times;
    std::string mode_note;  // what fullscreen chose, and why (even_mode)
    // What full screen's mode was last chosen for (fullscreen_on): the display, and its desktop mode
    // then. A window taken to another display (the system's own shortcut, a display unplugged) or a
    // desktop mode changed under it (another refresh rate) has it chosen again.
    SDL_DisplayID mode_display = 0;
    int mode_desk_w = 0, mode_desk_h = 0;
    float mode_desk_hz = 0, mode_desk_density = 0;
    std::chrono::steady_clock::time_point last_new{};  // when the last new picture was presented
    bool counting = false;                            // last_new is set
    void count_new() {  // a new picture was presented
        const auto now = std::chrono::steady_clock::now();
        if (counting) times.add(std::chrono::duration<double, std::milli>(now - last_new).count());
        last_new = now, counting = true;
    }

    bool show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines);
    bool show_now(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines);

    void make_drawing() {
        vert = module(gpu, kPresentVert, sizeof kPresentVert);
        plain = module(gpu, kPlainFrag, sizeof kPlainFrag);
        crt = module(gpu, kCrtFrag, sizeof kCrtFrag);
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange pr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &set_layout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &layout), "vkCreatePipelineLayout");
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &size;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &dpool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "vkAllocateDescriptorSets");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &linear), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest), "vkCreateSampler");
    }

    void destroy_pipelines() {
        for (VkPipeline& p : pipelines) {
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
    }

    // The two looks' pipelines, for the format drawn into.
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;  // (set_pipeline_cache)
    void make_pipelines(VkFormat format) {
        if (format == pipeline_format) return;
        destroy_pipelines();
        pipeline_format = format;
        make_look_pipelines(false);
    }
    void make_look_pipelines(bool graded) {
        const VkFormat format = pipeline_format;
        VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &ds;
        pci.layout = layout;
        const VkShaderModule frags[2] = {plain, crt};
        const VkBool32 yes = VK_TRUE;
        const VkSpecializationMapEntry entry{0, 0, sizeof yes};
        const VkSpecializationInfo with_colours{1, &entry, sizeof yes, &yes};
        for (int i = 0; i < 2; ++i) {
            stages[1].module = frags[i];
            stages[1].pSpecializationInfo = graded ? &with_colours : nullptr;
            check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &pipelines[i + (graded ? 2 : 0)]), "vkCreateGraphicsPipelines");
        }
    }

    void destroy_views() {
        for (VkImageView v : swap_views) vkDestroyImageView(gpu.device, v, nullptr);
        swap_views.clear();
    }

    // The window's surface is gone (the display driver restarted, the window
    // moved to a display another adapter drives): a new one, and a swapchain
    // on it at the next present.
    // Waits for `fences` (some of `presented`) to be signalled: false, and the fences no longer used,
    // if they aren't within a second (a driver that never signals them).
    bool wait_presented(const VkFence* fences, uint32_t n) {
        if (!present_fences || n == 0) return false;
        const VkResult r = vkWaitForFences(gpu.device, n, fences, VK_TRUE, 1'000'000'000);
        if (r == VK_SUCCESS) return true;
        if (r == VK_ERROR_DEVICE_LOST) return false;  // (no present will end; the next call that draws says it)
        if (r != VK_TIMEOUT) check(r, "vkWaitForFences");
        present_fences = false;
        say("display: a present's fence never came: presents are no longer fenced");
        return false;
    }
    // Every present done with its semaphores (before they or the swapchain go).
    void wait_all_presented() { wait_presented(presented.data(), uint32_t(presented.size())); }
    // One signalled fence for each of `n` images.
    void make_present_fences(size_t n) {
        if (!present_fences) return;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (; presented.size() > n; presented.pop_back()) vkDestroyFence(gpu.device, presented.back(), nullptr);
        while (presented.size() < n) check(vkCreateFence(gpu.device, &fi, nullptr, &presented.emplace_back()), "vkCreateFence");
    }

    void recreate_surface() {
        not_shown = "the window's surface was lost";
        const auto next = surfaces_lost.lost(std::chrono::steady_clock::now());
        if (next == SurfaceLosses::Next::give_up)
            die("the window's Vulkan surface was lost again and again for half a minute: the display driver may have stopped");
        if (next == SurfaceLosses::Next::wait) std::this_thread::sleep_for(std::chrono::milliseconds(100));  // (the display needs its time)
        check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before surface recreation");
        wait_all_presented();
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        if (surface) vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
        need_rebuild = true;
        waitable_id = 0;
        g_new_surface.store(false);  // (before it is asked for: one that comes meanwhile is told of again)
        ++surfaces_made;
#if defined(QILIN_IOS)
        surface = make_metal_surface(gpu.instance, window);
#else
        // (None to be had while a driver restarts: asked again at the next picture, build_swapchain.)
        if (!SDL_Vulkan_CreateSurface(window, gpu.instance, nullptr, &surface)) {
            surface = VK_NULL_HANDLE;
            if (surfaces_lost.in_a_row() == 1) note("display: the window's surface can't be made yet: %s", SDL_GetError());
            return;
        }
#endif
        VkBool32 can = VK_FALSE;
        const VkResult asked = lose_surfaces > 0 ? (--lose_surfaces, VK_ERROR_SURFACE_LOST_KHR)
                                                 : vkGetPhysicalDeviceSurfaceSupportKHR(gpu.physical, gpu.family, surface, &can);
        if (asked == VK_ERROR_SURFACE_LOST_KHR) {  // (gone again already, an app left as it comes back: the next picture asks anew)
            vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
            surface = VK_NULL_HANDLE;
            return;
        }
        check(asked, "vkGetPhysicalDeviceSurfaceSupportKHR");
        if (!can) die("%s can't show the window any more (it is on a display another graphics adapter drives?)", gpu.name.c_str());
        need_rebuild = true;
        suboptimal_rebuilds = 0;
        waitable_id = 0;
        if (surfaces_lost.in_a_row() <= 5) note("display: the window's surface was lost: made again");
        else if (surfaces_lost.in_a_row() == 6) note("display: the window's surface keeps being lost: trying for half a minute");
    }

    // Minimised, nothing is shown and a present returns at once: wait as a
    // 59.94 Hz display would, so the main loop doesn't spin (the menu is
    // otherwise paced by the display).
    void wait_hidden() {
        constexpr auto kPeriod = std::chrono::nanoseconds(16'683'350);
        const auto now = std::chrono::steady_clock::now();
        hidden_next += kPeriod;
        if (hidden_next <= now) hidden_next = now + kPeriod;  // do not burst through missed ticks
        std::this_thread::sleep_until(hidden_next);
    }

    bool surface_ready(VkResult result, const char* operation) {
        if (result == VK_ERROR_SURFACE_LOST_KHR) {
            recreate_surface();
            return false;
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_INCOMPLETE) {
            need_rebuild = true;
            return false;
        }
        check(result, operation);
        return true;
    }

    bool build_swapchain() {
        need_rebuild = true;
        if (g_new_surface.load() || !surface) {
            recreate_surface();
            if (!surface) return false;
        }
        VkSurfaceCapabilitiesKHR caps;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps),
                           "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) die("the window's surface can't be drawn into");
        uint32_t n = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format");
        std::vector<VkSurfaceFormatKHR> formats(n);
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format");
        formats.resize(n);
        VkSurfaceFormatKHR chosen = choose_surface_format(formats);
        // Keep the overlay format when available to avoid rebuilding its pipeline.
        if (overlay && swap_format != VK_FORMAT_UNDEFINED && chosen.format != swap_format) {
            const auto current = std::find_if(formats.begin(), formats.end(), [&](const auto& format) {
                return format.format == swap_format;
            });
            if (current != formats.end()) chosen = *current;
        }
        swap_format = chosen.format;
        need_format(gpu, swap_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, "the window's pixel format");
        int w = 0, h = 0;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return false;
        const auto within = [](int v, uint32_t least, uint32_t most) { return std::clamp(static_cast<uint32_t>(v), least, most); };
        extent = caps.currentExtent.width != UINT32_MAX
                     ? caps.currentExtent
                     : VkExtent2D{within(w, caps.minImageExtent.width, caps.maxImageExtent.width),
                                  within(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
        if (!extent.width || !extent.height) return false;  // minimised
        uint32_t mn = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, nullptr), "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        std::vector<VkPresentModeKHR> modes(mn);
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, modes.data()), "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        modes.resize(mn);
        const VkPresentModeKHR mode = present_mode(modes, picture.vsync, picture.variable_refresh);
        vsync_built = picture.vsync, vrr_built = picture.variable_refresh;
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface;
        sci.minImageCount = caps.minImageCount;
        if (sci.minImageCount < (caps.maxImageCount ? caps.maxImageCount : UINT32_MAX)) ++sci.minImageCount;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        // Android's compositor turns the picture to the screen (an identity
        // pre-transform): the game doesn't draw it rotated, and with the
        // surface's own currentTransform (a phone's 90 degrees in landscape)
        // it was shown sideways and stretched. The desktops' is identity.
        sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                               : caps.currentTransform;
        // A pre-transform other than the surface's own makes Android answer every acquire and
        // present with VK_SUBOPTIMAL_KHR: it is what is wanted, so that answer asks for no
        // rebuild (each one waits for the GPU: three hitches after every rotation or resume).
        if (sci.preTransform != caps.currentTransform) suboptimal_rebuilds = 3;
        // Android gives a turned surface's size as the screen's own (a phone's portrait) way round: drawn
        // unturned, the images are the window's way round (landscape), or the compositor squeezes a
        // portrait picture into the landscape window. Which way the window is decides, so a system that
        // already gives it turned is left as it is.
        if (sci.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            sci.imageExtent = extent = turned_extent(extent, w, h, caps.currentTransform, caps.maxImageExtent);
        // Opaque, where the surface has it (not every one does: some Android ones only inherit).
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
            for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                                  VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
                if (caps.supportedCompositeAlpha & a) {
                    sci.compositeAlpha = a;
                    break;
                }
        sci.presentMode = mode;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = swapchain;
        check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before swapchain recreation");
        VkSwapchainKHR next = VK_NULL_HANDLE;
        const VkResult made = vkCreateSwapchainKHR(gpu.device, &sci, nullptr, &next);
        wait_all_presented();
        // oldSwapchain is retired even when vkCreateSwapchainKHR fails.
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        waitable_id = 0;
        // Some drivers refuse one while the screen changes mode or another program holds it full screen,
        // or have no memory for a larger window's images just now: this picture isn't shown, and the next
        // asks again, for ten seconds without a break before that ends the game.
        if (made == VK_ERROR_INITIALIZATION_FAILED || made == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR ||
            made == VK_ERROR_OUT_OF_DEVICE_MEMORY || made == VK_ERROR_OUT_OF_HOST_MEMORY) {
            not_shown = "the driver refused the window's images";
            const auto refused_for = swapchain_refused.failed(std::chrono::steady_clock::now());
            if (refused_for.count() == 0) note("display: vkCreateSwapchainKHR: %s: trying again", result_name(made));
            if (refused_for > std::chrono::seconds(10)) check(made, "vkCreateSwapchainKHR");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));  // (nothing else paces the main loop meanwhile)
#if defined(__ANDROID__)
            // (There it is the window itself that is gone: a surface for the new one.)
            if (made == VK_ERROR_INITIALIZATION_FAILED || made == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) recreate_surface();
#endif
            return false;
        }
        if (!surface_ready(made, "vkCreateSwapchainKHR")) return false;
        swapchain_refused.worked();
        swapchain = next;
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, nullptr), "vkGetSwapchainImagesKHR")) return false;
        if (!n) return false;
        swap_images.resize(n);
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, swap_images.data()), "vkGetSwapchainImagesKHR")) return false;
        if (!n) return false;
        swap_images.resize(n);
        for (VkImage im : swap_images) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = swap_format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v;
            check(vkCreateImageView(gpu.device, &vci, nullptr, &v), "vkCreateImageView");
            swap_views.push_back(v);
        }
        for (VkSemaphore s : rendered) vkDestroySemaphore(gpu.device, s, nullptr);
        rendered.resize(n);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : rendered) check(vkCreateSemaphore(gpu.device, &si, nullptr, &s), "vkCreateSemaphore");
        make_present_fences(n);
        make_pipelines(swap_format);
        acquire_stuck = false;
        need_rebuild = false;
        return true;
    }

    // The picture's place in a target this size: see Scaling.
    VkRect2D place(VkExtent2D size, float aspect, uint32_t lines) const {
        if (picture.scaling == Scaling::stretch) return {{0, 0}, size};
        const auto r = picture_viewport(size.width, size.height, aspect, picture.scaling == Scaling::integer ? lines : 0);
        return {{static_cast<int32_t>(r.x), static_cast<int32_t>(r.y)}, {r.w, r.h}};
    }

    // Before a frame's commands, with nothing in flight: the passes before the
    // look made ready for this picture and size, and the look's source set.
    void prepare(VkImageView view, uint32_t sw, uint32_t sh, VkExtent2D dst_size, float aspect, uint32_t lines) {
        const VkRect2D r = place(dst_size, aspect, lines);
        // FSR where the picture is shown larger than it is: at whole multiples its pixels are the point.
        const bool fsr = picture.fsr && picture.scaling != Scaling::integer &&
                         post.fsr_upscales(sw, sh, r.extent.width, r.extent.height);
        const Post::Result shown = post.prepare(view, sw, sh, picture.smaa, fsr, r.extent.width, r.extent.height, picture.sharpness);
        VkDescriptorImageInfo ii{picture.smooth || picture.look == Look::crt ? linear : nearest, shown.view,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr.pImageInfo = &ii;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
    }

    // Record: the source ready to sample (uploading the frame if it's ours),
    // the passes on it, then the drawing into dst, left in final_layout.
    VkRect2D record(VkImage dst, VkImageView dst_view, VkExtent2D dst_size, VkImageLayout final_layout, float aspect, uint32_t lines,
                VkImage src) {
        if (src == VK_NULL_HANDLE) {
            transition(cmd, frame.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {frame.width, frame.height, 1};
            vkCmdCopyBufferToImage(cmd, staging.buffer, frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transition(cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {  // drawn by the caller: wait for it
            transition(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        post.record(cmd);
        transition(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = dst_view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, dst_size};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        const VkRect2D r = place(dst_size, aspect, lines);
        const Colours colours = colours_of(picture);
        if (colours.any && !pipelines[2]) make_look_pipelines(true);
        const VkViewport vp{float(r.offset.x), float(r.offset.y), float(r.extent.width), float(r.extent.height), 0, 1};
        const VkRect2D whole{{0, 0}, dst_size};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &whole);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[(picture.look == Look::crt ? 1 : 0) + (colours.any ? 2 : 0)]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        const Push p{{lines ? static_cast<float>(std::clamp(rounded_raster_width(lines, aspect), 1.0, double{UINT32_MAX})) : vp.width, lines ? float(lines) : vp.height}, picture.scanlines, picture.mask, colours.rows, colours.power};
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        if (overlay) {
            const VkViewport full{0, 0, float(dst_size.width), float(dst_size.height), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &full);
            overlay(cmd);
        }
        vkCmdEndRendering(cmd);
        transition(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout);
        if (src != VK_NULL_HANDLE)  // back as the caller gave it
            transition(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        return r;
    }
};

VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats) {
    const auto rank = [](const VkSurfaceFormatKHR& f) {
        if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return 0;
        switch (f.format) {
            case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM: return 4;
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return 3;
            case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return 1;  // (pale)
            default: return 2;
        }
    };
    VkSurfaceFormatKHR chosen{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    int best = -1;
    for (const VkSurfaceFormatKHR& f : formats)
        if (const int r = rank(f); r > best || (r == best && r == 4)) chosen = f, best = r;  // (8-bit: the last listed, as before)
    return chosen;
}

VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync, bool variable_refresh) {
    const auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    if (vsync) return VK_PRESENT_MODE_FIFO_KHR;  // (every driver has it; a variable-refresh display follows it)
    // Off on a variable-refresh display: immediate, which keeps the display following each picture
    // (mailbox turns that off on the desktop drivers, the display back at its fixed rate and frames
    // shown unevenly). Otherwise mailbox, which doesn't tear, else immediate.
    if (variable_refresh && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (has(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
    if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}

WindowSize first_window(uint32_t width, uint32_t height, int free_w, int free_h) {
    if (free_w <= 0 || free_h <= 0 || !width || !height) return {width, height};
    const double fit = std::min({1.0, 0.9 * free_w / double(width), 0.9 * free_h / double(height)});
    if (fit >= 1.0) return {width, height};
    return {uint32_t(std::max(320.0, std::floor(width * fit))), uint32_t(std::max(240.0, std::floor(height * fit)))};
}

VkExtent2D turned_extent(VkExtent2D extent, int window_w, int window_h, VkSurfaceTransformFlagBitsKHR current, const VkExtent2D& most) {
    constexpr VkSurfaceTransformFlagsKHR kTurned = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR |
                                                   VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR |
                                                   VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR;
    if ((current & kTurned) && window_w > 0 && window_h > 0 && (window_w > window_h) != (extent.width > extent.height) &&
        extent.height <= most.width && extent.width <= most.height)
        std::swap(extent.width, extent.height);
    return extent;
}

bool use_controller_db(const char* folder) {
    if (!folder) return false;
    const std::string path = std::string(folder) + "gamecontrollerdb.txt";
    if (!SDL_GetPathInfo(path.c_str(), nullptr)) return false;
    if (SDL_getenv("SDL_GAMECONTROLLERCONFIG_FILE")) return true;  // (the environment's, which SDL reads itself)
    SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE, path.c_str());
    say("controllers: layouts from %s too", path.c_str());
    return true;
}

void mouse_off_window(float& x, float& y, float w, float h, float pic_w, float pic_h) {
    const float left = x, right = w - x, top = y, bottom = h - y;
    const float nearest = std::min({left, right, top, bottom});
    // (Dragged out with a button held, SDL followed it outside: it stays as far as it went.)
    if (nearest == left) x = std::min(x, -pic_w / 4);
    else if (nearest == right) x = std::max(x, w + pic_w / 4);
    else if (nearest == top) y = std::min(y, -pic_h / 4);
    else y = std::max(y, h + pic_h / 4);
}

bool mouse_report(bool focused, bool moved, bool& kept) {
    if (!focused) {
        kept = kept || moved;
        return false;
    }
    const bool report = moved || kept;
    kept = false;
    return report;
}

std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths) {
    const auto unused = [&](const std::string& key) { return std::find(open.begin(), open.end(), key) == open.end(); };
    const auto key_family = [](std::string_view key) -> std::string_view {
        const auto split = key.rfind(':');
        if (split == key.npos) return {};
        const auto index = key.substr(split + 1);
        if (index.empty() || index.find_first_not_of("0123456789") != index.npos) return {};
        return key.substr(0, split);
    };
    const auto model_end = family.find(':');
    const auto model = std::string_view(family).substr(0, model_end == family.npos ? 0 : model_end + 1);
    const auto identity = std::string_view(family).substr(model.size());
    const auto anonymous = [&](std::string_view identifier) {
        return identifier.starts_with("n:") || (model == "wii:" && identifier.starts_with("p:"));
    };
    const bool known_serial = identity.starts_with("s:");
    const std::string* remembered = nullptr;
    unsigned remembered_count = 0;
    for (const auto& [key, last] : last_paths) {
        if (key_family(key) == family) {
            remembered = &key;
            ++remembered_count;
        }
    }
    if (path && *path) {
        const auto same_path = [path](std::string_view last) {
#if defined(_WIN32)
            // SDL's Windows HID paths can vary in ASCII case. Preserve case on POSIX.
            const std::string_view current(path);
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            return std::equal(last.begin(), last.end(), current.begin(), current.end(),
                              [&](char a, char b) { return lower(a) == lower(b); });
#else
            return last == path;
#endif
        };
        const auto other_serial = [&](const auto& entry) {
            const auto saved = key_family(entry.first);
            return saved != family && saved.starts_with(model) && saved.substr(model.size()).starts_with("s:") &&
                   same_path(entry.second);
        };
        const bool allow_compatible = !model.empty() &&
            (!known_serial || !std::any_of(last_paths.begin(), last_paths.end(), other_serial));
        const std::string* match = nullptr;
        unsigned best_rank = 0;
        unsigned matches = 0;
        for (const auto& [key, last] : last_paths) {
            const auto saved = key_family(key);
            if (saved.empty() || !same_path(last)) continue;
            unsigned rank = 0;
            if (saved == family) {
                rank = last == path ? 3 : 2;
            } else if (allow_compatible && saved.starts_with(model) &&
                       (anonymous(identity) || anonymous(saved.substr(model.size())))) {
                rank = 1;
            }
            if (rank == 0 || rank < best_rank) continue;
            if (rank > best_rank) {
                best_rank = rank;
                matches = 0;
            }
            match = &key;
            ++matches;
        }
        // Equal matches cannot identify a device. An occupied match also
        // cannot be reassigned to a different controller on the same path.
        if (matches == 1 && unused(*match)) return *match;
    }

    // The only remembered controller of its family keeps its key on a new port or Bluetooth path, even
    // if its saved slot number is not zero: a player's chosen controller still matches. With a serial that
    // is the same device; without one it is, unless a twin arrives first while the remembered one is away,
    // and then the two keep their own numbers (and paths) from the next time on.
    if (remembered_count == 1 && unused(*remembered)) return *remembered;

    // Unknown paths among several remembered twins, and duplicate serials, get an unreserved key.
    const bool reserve_paths = anonymous(identity) || remembered_count > 1;
    const std::string numbered = family + ":";
    for (unsigned index = 0;; ++index) {
        std::string key = numbered + std::to_string(index);
        if (unused(key) && (!reserve_paths || !last_paths.contains(key))) return key;
    }
}

Display::Display(const Options& options) : impl_(std::make_unique<Impl>()) {
#if defined(__ANDROID__)
    // The whole screen, always: SDL lays the system's bars over the picture otherwise.
    [[maybe_unused]] const bool full_screen = true;
#else
    [[maybe_unused]] const bool full_screen = options.fullscreen || steam_game_mode();
#endif
    Impl& d = *impl_;
    d.options = options;
    set_picture(options.picture);
    if (options.headless) {
        d.gpu = Gpu::create({}, false);
        d.target = Image::create(d.gpu, options.width, options.height, kFrameFormat,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    } else {
        driver_ahead::begin();  // (loaded while the window is made)
        // Controllers work whichever window has the focus (the game is often
        // started from a console, which may keep it).
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_APP_NAME, "Punch-Out!!");  // what the system's sound mixer and the like call it
        use_controller_db(SDL_GetBasePath());
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) die("SDL can't start: %s", SDL_GetError());
        d.log_input = std::getenv("PUNCHOUT_INPUT_LOG") != nullptr;
        list_controllers();
        d.last_paths = load_controller_paths(options.controller_history);
        if (auto kept = std::exchange(Impl::kept_pads(), std::nullopt)) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);  // (counted twice now: once is this display's)
            d.pads = std::move(kept->pads), d.joined = std::move(kept->joined), d.last_paths = std::move(kept->last_paths);
            d.selected = std::move(kept->selected);
            d.pad_topology_changed = true;  // (the players' lights and places)
        }
        d.open_all_pads();  // those already connected (not only the ones SDL announces later)
        const SDL_DisplayID on = display_named(options.monitor);
        // Where it was last left, if a display still shows that corner and the window's middle, and
        // the monitor setting doesn't name another display; else centred on the display.
        bool placed = false;
        if (options.x != Options::kCentered && options.y != Options::kCentered) {
            const SDL_Point corner{options.x, options.y};
            const SDL_Point middle{options.x + int(options.width / 2), options.y + int(options.height / 2)};
            const SDL_DisplayID at = SDL_GetDisplayForPoint(&corner);
            placed = at != 0 && at == SDL_GetDisplayForPoint(&middle) && (options.monitor.empty() || at == on);
        }
        // The window at its size, or smaller where the display can't hold it (a 1366x768 laptop at 125%
        // or 150%, whose desktop is 1093x614 or 911x512 in the window's units): it was made 1280x720
        // there, its title bar and an edge off the screen. Not where the player left it on that display.
        WindowSize size{options.width, options.height};
        if (SDL_Rect free_area{}; !placed && SDL_GetDisplayUsableBounds(on, &free_area))
            size = first_window(options.width, options.height, free_area.w, free_area.h);
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, size.width);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, size.height);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, placed ? options.x : int(SDL_WINDOWPOS_CENTERED_DISPLAY(on)));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, placed ? options.y : int(SDL_WINDOWPOS_CENTERED_DISPLAY(on)));
#if defined(QILIN_IOS)
        // The whole screen, always (the status bar hidden with it), its
        // surface from a Metal layer (make_metal_surface).
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#else
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, options.never_shown);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, full_screen);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MAXIMIZED_BOOLEAN, options.maximized && !full_screen);
#endif
        d.window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!d.window) die("can't open a window: %s", SDL_GetError());
        g_new_surface.store(false);  // (the one it begins with)
        d.loop_thread = std::this_thread::get_id();
        d.app_watched = SDL_AddEventWatch(Impl::app_event_watch, &d);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        // No smaller than half the console's picture: a window dragged down to a few pixels left the
        // settings menu unusable in it and the picture nothing to see.
        SDL_SetWindowMinimumSize(d.window, 320, 240);
#endif
#if defined(QILIN_IOS)
        static const char* const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
        d.gpu = Gpu::create(ext, true, make_metal_surface, d.window, &d.surface);
#else
        Uint32 n = 0;
        const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
        if (!ext) die("SDL has no Vulkan surface support here: %s", SDL_GetError());
        driver_ahead::wait();
        d.gpu = Gpu::create(std::span(ext, n), true, make_sdl_surface, d.window, &d.surface);
#endif
    }
    need_format(d.gpu, kFrameFormat, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT,
                "frames");
    d.make_drawing();
    d.post.create(d.gpu);
    d.present_fences = d.window && d.gpu.present_fences;
    if (d.window) {
        // An overlay still needs a format when there is no drawable extent.
        for (int attempt = 0; attempt < 3 && d.swap_format == VK_FORMAT_UNDEFINED; ++attempt)
            d.build_swapchain();
        if (d.swap_format == VK_FORMAT_UNDEFINED) die("the window's surface did not provide a pixel format");
    }
    else d.make_pipelines(kFrameFormat);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = d.gpu.family;
    check(vkCreateCommandPool(d.gpu.device, &pci, nullptr, &d.pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = d.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(d.gpu.device, &cai, &d.cmd), "vkAllocateCommandBuffers");
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    check(vkCreateSemaphore(d.gpu.device, &si, nullptr, &d.acquired), "vkCreateSemaphore");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    check(vkCreateFence(d.gpu.device, &fi, nullptr, &d.done), "vkCreateFence");
#if !defined(QILIN_IOS)  // (iPadOS: the whole screen, always)
    if (d.window && full_screen) set_fullscreen(true);  // created borderless: now the mode that shows frames evenly
#endif
}

// Everything of the graphics device, and it: the window stays.
void Display::Impl::let_go_of_card() {
    Impl& d = *this;
    if (d.gpu.device) {
        vkDeviceWaitIdle(d.gpu.device);
        d.staging.destroy(d.gpu);
        d.frame.destroy(d.gpu);
        d.target.destroy(d.gpu);
        d.post.destroy();
        d.destroy_pipelines();
        vkDestroySampler(d.gpu.device, d.linear, nullptr);
        vkDestroySampler(d.gpu.device, d.nearest, nullptr);
        vkDestroyDescriptorPool(d.gpu.device, d.dpool, nullptr);
        vkDestroyPipelineLayout(d.gpu.device, d.layout, nullptr);
        vkDestroyDescriptorSetLayout(d.gpu.device, d.set_layout, nullptr);
        for (VkShaderModule m : {d.vert, d.plain, d.crt}) vkDestroyShaderModule(d.gpu.device, m, nullptr);
        d.wait_all_presented();
        for (VkFence f : d.presented) vkDestroyFence(d.gpu.device, f, nullptr);
        for (VkSemaphore s : d.rendered) vkDestroySemaphore(d.gpu.device, s, nullptr);
        vkDestroySemaphore(d.gpu.device, d.acquired, nullptr);
        vkDestroyFence(d.gpu.device, d.done, nullptr);
        vkDestroyCommandPool(d.gpu.device, d.pool, nullptr);
        d.destroy_views();
        if (d.swapchain) vkDestroySwapchainKHR(d.gpu.device, d.swapchain, nullptr);
    }
    if (d.surface) vkDestroySurfaceKHR(d.gpu.instance, d.surface, nullptr);
    d.surface = VK_NULL_HANDLE;
#if defined(QILIN_IOS)
    if (g_metal_view) SDL_Metal_DestroyView(g_metal_view);
    g_metal_view = nullptr;
#endif
    d.gpu.destroy();
}

Display::~Display() {
    Impl& d = *impl_;
    if (d.app_watched) SDL_RemoveEventWatch(Impl::app_event_watch, &d);
    d.let_go_of_card();
    while (!d.pads.empty()) d.close_pad(d.pads.back().id);
    if (d.window) {
        if (d.live_watch) SDL_RemoveEventWatch(d.live_watch, &d);
        SDL_DestroyWindow(d.window);
        // Only what this display started: SDL_Quit would also end the sound
        // output's audio subsystem, which it owns and quits itself.
        SDL_QuitSubSystem(d.pads_left ? SDL_INIT_VIDEO : SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
}

bool Display::poll() {
    Impl& d = *impl_;
    if (!d.window) return true;
    d.menu_pad_buttons = 0;
    for (Impl::Pad& pad : d.pads) pad.menu_tapped = 0;
    d.menu_mouse_buttons = 0;
    d.tapped_keys.fill(false);
    const SDL_WindowID keyboard_window = SDL_GetWindowID(d.window);
    bool accepts_keys = focused();
    SDL_Event e;
    d.moved = false;
    const SDL_WindowID window_id = SDL_GetWindowID(d.window);
    SDL_MouseButtonFlags mouse_pressed = 0;
    bool accepts_presses = focused();
    for (Impl::Pad& pad : d.pads) pad.tapped = pad.trigger_tap_l = pad.trigger_tap_r = 0;
    const auto clear_focus_input = [&] {
        for (Impl::Pad& pad : d.pads) pad.tapped = pad.trigger_tap_l = pad.trigger_tap_r = 0;
        mouse_pressed = 0;
        d.buttons = d.again = 0; d.stick_x = d.stick_y = 0;
        d.again_keys.fill(false);
        for (Impl::Pad& pad : d.pads) { pad.buttons = pad.analog_held = pad.again = 0; pad.stick_x = pad.stick_y = 0; }
        rumble(false);
        d.moved = false;
    };
    const auto update_mouse = [&](float x, float y, [[maybe_unused]] bool activity = true) {
        const float density = SDL_GetWindowPixelDensity(d.window);
        const float pixel_x = x * density, pixel_y = y * density;
        if (!std::isfinite(pixel_x) || !std::isfinite(pixel_y)) return;
        d.mouse_x = pixel_x;
        d.mouse_y = pixel_y;
        d.moved = true;
    };
    bool refresh_pads = false;
    [[maybe_unused]] bool rechoose_mode = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND ||
            (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && e.window.windowID == keyboard_window)) {
            d.tapped_keys.fill(false);
            d.menu_mouse_buttons = 0;
            for (Impl::Pad& pad : d.pads) pad.menu_tapped = 0;
            accepts_keys = false;
        } else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND ||
                   (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED && e.window.windowID == keyboard_window)) {
            accepts_keys = focused();
        }
        if (!accepts_event(e, window_id)) continue;
        // No present may have been attempted during the visibility gap.
        // Reset here even if hide and show are delivered in the same poll.
        if (e.type == SDL_EVENT_WINDOW_HIDDEN || e.type == SDL_EVENT_WINDOW_SHOWN ||
            e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_RESTORED ||
            e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            d.counting = false;
            d.hidden_next = {};
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            refresh_pads = true;
        // Clear input even when focus returns before this poll drains the queue.
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND)
            accepts_presses = false;
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) clear_focus_input();
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return false;
        const bool fullscreen_event = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
        const bool display_event = e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || e.type == SDL_EVENT_DISPLAY_ORIENTATION;
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
            e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED || e.type == SDL_EVENT_WINDOW_RESTORED || fullscreen_event ||
            (display_event && e.display.displayID == SDL_GetDisplayForWindow(d.window)))
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED) rechoose_mode = true;
#endif
        if (fullscreen_event) d.fullscreen_changed = !steam_game_mode();  // (the setting is the desktop's there)
        // The app out of the front, and in it again (app_event_watch has seen to the picture): the controls are let go.
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
            clear_focus_input();
        }
        if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which)) list_controllers();  // say why it isn't used
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            accepts_presses = focused();
        if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
            // Free stale identities before a reconnected controller gets its key.
            d.close_disconnected_pads();
            if (e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
                for (Impl::Pad& pad : d.pads) {
                    if (pad.id != e.gdevice.which) continue;
                    // Buffered presses and hysteresis belong to the old mapping.
                    pad.consumed_buttons = pad.menu_tapped = 0;
                    pad.tapped = pad.trigger_tap_l = pad.trigger_tap_r = 0;
                    pad.analog_held = 0;
                    pad.faces = face_bits(pad.pad);  // (the labels may have changed with it)
                    break;
                }
            }
            d.open_pad(e.gdevice.which);
        }
        if (e.type == SDL_EVENT_GAMEPAD_REMOVED) d.close_pad(e.gdevice.which);
        const bool local_key = (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
            e.key.windowID == keyboard_window && e.key.scancode > SDL_SCANCODE_UNKNOWN && e.key.scancode < SDL_SCANCODE_COUNT;
        // A non-repeating down starts a new press even if focus changes hid
        // the preceding release. Repeats keep the original press's owner.
        if (local_key && (e.type == SDL_EVENT_KEY_UP || !e.key.repeat))
            d.consumed_keys[e.key.scancode] = false;
        // Full screen, whatever else is going on.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
            (e.key.key == SDLK_F11 || ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)))) {
            if (local_key) d.consumed_keys[e.key.scancode] = true;
            set_fullscreen(!fullscreen());
            continue;
        }
        const SDL_MouseButtonFlags mouse_button = [&] {
            if ((e.type != SDL_EVENT_MOUSE_BUTTON_DOWN && e.type != SDL_EVENT_MOUSE_BUTTON_UP) ||
                e.button.windowID != keyboard_window) return SDL_MouseButtonFlags{0};
            switch (e.button.button) {
            case SDL_BUTTON_LEFT: return SDL_BUTTON_LMASK;
            case SDL_BUTTON_RIGHT: return SDL_BUTTON_RMASK;
            case SDL_BUTTON_MIDDLE: return SDL_BUTTON_MMASK;
            case SDL_BUTTON_X1: return SDL_BUTTON_X1MASK;
            case SDL_BUTTON_X2: return SDL_BUTTON_X2MASK;
            default: return SDL_MouseButtonFlags{0};
            }
        }();
        // A press starts fresh, and a release clears any menu ownership.
        d.consumed_mouse &= ~mouse_button;
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE && e.window.windowID == keyboard_window)
            d.menu_mouse_buttons = 0;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_keys) d.menu_mouse_buttons |= mouse_button;
        const bool handled = d.hook && d.hook(&e);
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            for (Impl::Pad& pad : d.pads) {
                if (pad.id != e.gbutton.which) continue;
                for (const auto& mapping : kGamepadButtons) {
                    if (mapping.sdl != e.gbutton.button) continue;
                    const uint32_t bit = Impl::bit_for(pad, mapping.sdl, mapping.bit);
                    pad.consumed_buttons &= ~bit;
                    if (handled && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                        pad.consumed_buttons |= bit;
                        if (accepts_keys) pad.menu_tapped |= bit;
                    }
                }
                break;
            }
        }
        if (handled) {
            if (local_key && e.type == SDL_EVENT_KEY_DOWN) d.consumed_keys[e.key.scancode] = true;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) d.consumed_mouse |= mouse_button;
            continue;
        }
        // SDL's held state is already up for a press and release in this poll.
        if (local_key && e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && accepts_keys)
            d.tapped_keys[e.key.scancode] = true;
        const bool button_down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const bool trigger_motion = e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
            (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        if (accepts_presses && (button_down || trigger_motion)) {
            const SDL_JoystickID id = button_down ? e.gbutton.which : e.gaxis.which;
            const auto pad = std::find_if(d.pads.begin(), d.pads.end(), [id](const Impl::Pad& item) { return item.id == id; });
            if (pad != d.pads.end()) {
                if (button_down) {
                    for (const auto& m : kGamepadButtons)
                        if (m.sdl == e.gbutton.button) pad->tapped |= Impl::bit_for(*pad, m.sdl, m.bit);
                } else {
                    int& peak = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? pad->trigger_tap_l : pad->trigger_tap_r;
                    peak = std::max(peak, static_cast<int>(e.gaxis.value));
                }
            }
        }
        if (e.type == SDL_EVENT_MOUSE_MOTION && e.motion.windowID == window_id) {
            update_mouse(e.motion.x, e.motion.y);
        } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_presses) {
            const SDL_MouseButtonFlags button = e.button.button >= SDL_BUTTON_LEFT && e.button.button <= SDL_BUTTON_X2 ? SDL_BUTTON_MASK(e.button.button) : 0;
            if (button) {
                // A button event includes its own aim even without motion.
                // Keep a press that is already released when we read the
                // held buttons at the end of the event queue.
                update_mouse(e.button.x, e.button.y);
                mouse_pressed |= button;
            }
        } else if (e.type == SDL_EVENT_WINDOW_MOUSE_ENTER && SDL_GetMouseFocus() == d.window) {
            float x = 0, y = 0;
            SDL_GetMouseState(&x, &y);
            update_mouse(x, y);
        }
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            mouse_pressed = 0;  // (its motion stopped at the edge: the pointer would stay on there)
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(d.window, &w, &h);
            mouse_off_window(d.mouse_x, d.mouse_y, float(w), float(h), d.pic_w, d.pic_h);
            // A queued focus-lost event can clear ordinary motion before the leave is reported.
            d.moved_unfocused = true;
            d.moved = true;
        }
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // Full screen's mode chosen again for the display the window is on now, or for its new desktop
    // mode: it kept the old display's mode (taking the window back there) or a choice made for a
    // refresh rate the desktop no longer has (uneven frames, or a switch no longer needed).
    if (rechoose_mode && fullscreen()) {
        const SDL_DisplayID now_on = SDL_GetDisplayForWindow(d.window);
        const SDL_DisplayMode* desk = now_on ? SDL_GetDesktopDisplayMode(now_on) : nullptr;
        if (desk && (now_on != d.mode_display || desk->w != d.mode_desk_w || desk->h != d.mode_desk_h ||
                     desk->refresh_rate != d.mode_desk_hz || desk->pixel_density != d.mode_desk_density))
            fullscreen_on(true, now_on);
    }
#endif
    // (A leave as a click on another window took the focus would otherwise be lost: the pointer
    // stayed where it was until the mouse moved again.)
    if (d.pointer_reproject && focused()) {
        d.pointer_reproject = false;
        if (SDL_GetMouseFocus() == d.window) {
            float x = 0, y = 0;
            SDL_GetMouseState(&x, &y);
            update_mouse(x, y, false);
        }
    }
    d.moved = mouse_report(focused(), d.moved, d.moved_unfocused);
    d.refresh_gamepads(refresh_pads);
    if (!focused()) {
        clear_focus_input();
        return true;
    }
    d.polled_clicks = mouse_pressed;
    sample_held(false);
    return true;
}

// The mouse's buttons as the game's bits.
static uint32_t mouse_bits(SDL_MouseButtonFlags m) {
    return (m & SDL_BUTTON_LMASK ? kPadClick : 0u) | (m & SDL_BUTTON_RMASK ? kPadMouseRight : 0u) | (m & SDL_BUTTON_MMASK ? kPadMouseMiddle : 0u) |
           (m & SDL_BUTTON_X1MASK ? kPadMouseBack : 0u) | (m & SDL_BUTTON_X2MASK ? kPadMouseForward : 0u);
}

// The held state (keys, every pad's buttons, sticks and triggers, the mouse's button) as the
// devices have it now. After a poll, and again from resample(): SDL's state is current once its
// events are pumped, though they wait in the queue for the next poll.
void Display::sample_held(bool resampling) {
    Impl& d = *impl_;
    int key_count = 0;
    const bool* held_keys = SDL_GetKeyboardState(&key_count);
    for (int i = 0; i < SDL_SCANCODE_COUNT; ++i) {
        const bool before = d.game_keys[i];
        d.game_keys[i] = d.tapped_keys[i] || (held_keys && i < key_count && held_keys[i] && !d.consumed_keys[i]);
        d.again_keys[i] = !resampling && before && d.tapped_keys[i] && !d.early_keys[i];
        d.early_keys[i] = resampling && !before && d.game_keys[i];
    }
    const SDL_MouseButtonFlags mouse_pressed = d.polled_clicks;
    uint32_t b = 0;
    d.again = 0;
    d.stick_x = d.stick_y = 0;
    const Impl::Pad* const first = d.pad_at(0);
    const Impl::Pad* const second = d.pad_at(1);
    for (Impl::Pad& pad : d.pads) {
        pad.light.show(pad.pad, &pad == first ? d.player_of[0] : &pad == second ? d.player_of[1] : -1);
        SDL_Gamepad* p = pad.pad;
        uint32_t held = pad.tapped;
        uint32_t physical_buttons = 0;
        for (const auto& m : kGamepadButtons)
            if (SDL_GetGamepadButton(p, m.sdl)) physical_buttons |= Impl::bit_for(pad, m.sdl, m.bit);
        pad.consumed_buttons &= physical_buttons;
        d.menu_pad_buttons |= pad.menu_tapped | pad.consumed_buttons;
        // (Resampling, Start, Back and Guide count only once a poll has seen them: the poll gives
        // the menu's shortcut, Back and Start together, its chance to take them first.)
        constexpr uint32_t kShortcutButtons = kPadStart | kPadBack | kPadGuide;
        if (resampling) physical_buttons &= pad.buttons | ~kShortcutButtons;
        uint32_t to_game = physical_buttons & ~pad.consumed_buttons;
        if (d.pad_filter) {
            constexpr uint32_t kFiltered = kPadStart | kPadBack;
            to_game = d.pad_filter(SDL_GetGamepadID(p), to_game);
            held &= ~kFiltered;  // (a tap between two polls: the filter gives it, once it may)
        }
        held |= to_game;
        uint32_t analog = 0;
        const auto axis_button = [&](int value, unsigned threshold, uint32_t bit) {
            if (axis_pressed(value, threshold, (pad.analog_held & bit) != 0)) analog |= bit;
        };
        axis_button(sampled_trigger(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, pad.trigger_tap_l), d.trigger_threshold, kPadLT);
        axis_button(sampled_trigger(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, pad.trigger_tap_r), d.trigger_threshold, kPadRT);
        const int x = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTY);
        if (d.stick_as_cross) analog |= (d.stick_one_way ? stick_direction : stick_directions)(x, y, d.stick_threshold, pad.analog_held, StickBits{kPadLeft, kPadRight, kPadUp, kPadDown});
        pad.analog_held = analog;
        held |= analog;
        pointer_stick(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTX), SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTY), d.pointer_deadzone,
                      pad.stick_x, pad.stick_y);
        pad.stick_y = -pad.stick_y;
        // No right stick (a NES or SNES controller's shape, an arcade stick): the cross pad points too. The game's menus
        // are pointed at, and such a player couldn't choose anything in them.
        if (!SDL_GamepadHasAxis(p, SDL_GAMEPAD_AXIS_RIGHTX)) cross_stick(held, StickBits{kPadLeft, kPadRight, kPadUp, kPadDown}, pad.stick_x, pad.stick_y);
        // The right stick is whichever controller's is pushed furthest.
        if (pad.stick_x * pad.stick_x + pad.stick_y * pad.stick_y > d.stick_x * d.stick_x + d.stick_y * d.stick_y)
            d.stick_x = pad.stick_x, d.stick_y = pad.stick_y;
        pad.again = resampling ? 0 : pad.tapped & pad.buttons & held & ~pad.early;
        pad.early = resampling ? held & ~pad.buttons : 0;
        d.again |= pad.again;
        pad.buttons = held;
        b |= held;
        const bool join_pressed = held;
        if (!join_pressed) pad.awaiting_release = false;
        if (!pad.pressed && !pad.awaiting_release && join_pressed) {
            pad.pressed = true;
            d.join_pad(pad);
            say("controllers: \"%s\" works (buttons 0x%x)", SDL_GetGamepadName(p) ? SDL_GetGamepadName(p) : "the controller", held);
        }
    }
    if (SDL_GetMouseFocus() == d.window) {
        const uint32_t pressed = mouse_bits(mouse_pressed), now = mouse_bits(SDL_GetMouseState(nullptr, nullptr) & ~d.consumed_mouse) | pressed;
        if (!resampling) d.again |= pressed & d.buttons & ~d.early_mouse;
        d.early_mouse = resampling ? now & ~d.buttons : 0;
        b |= now;
    }
    if (d.log_input && b != d.logged) say("input: buttons 0x%05x", b);
    d.logged = b;
    if (SDL_GetMouseFocus() == d.window)
        d.menu_mouse_buttons |= SDL_GetMouseState(nullptr, nullptr);
    else
        d.menu_mouse_buttons = 0;
    d.buttons = b;
}

bool Display::resample() {
    Impl& d = *impl_;
    if (!d.window || !focused()) return false;
    SDL_PumpEvents();  // (the events stay queued for the next poll; the devices' state is brought up to date)
    // Something the next poll must see first (the window closing, focus going): nothing read now.
    if (SDL_HasEvents(SDL_EVENT_WINDOW_FIRST, SDL_EVENT_WINDOW_LAST) || SDL_HasEvent(SDL_EVENT_QUIT) ||
        SDL_HasEvents(SDL_EVENT_GAMEPAD_ADDED, SDL_EVENT_GAMEPAD_REMAPPED) || !focused())
        return false;
    sample_held(true);
    return true;
}

bool Display::window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const {
    SDL_Window* w = impl_->window;
    if (!w) return false;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)) return false;
    maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    int px = 0, py = 0, pw = 0, ph = 0;
    if (!SDL_GetWindowPosition(w, &px, &py) || !SDL_GetWindowSize(w, &pw, &ph) || pw <= 0 || ph <= 0) return false;
    // Maximized: its place and size aren't the ones to come back to when it's restored, so only
    // the flag changes (the kept size is the restored window's, from before).
    if (!maximized) x = px, y = py, width = uint32_t(pw), height = uint32_t(ph);
    return true;
}

uint32_t Display::buttons() const { return impl_->buttons; }
uint32_t Display::buttons_for_menu() const {
    uint32_t buttons = impl_->buttons | impl_->menu_pad_buttons;
    return buttons | mouse_bits(impl_->menu_mouse_buttons);
}
uint32_t Display::again() const { return impl_->again; }
uint32_t Display::pad_again(int place) const {
    const Impl::Pad* p = impl_->pad_at(place);
    return p ? p->again : 0;
}
bool Display::key_again(int code) const { return focused() && code >= 0 && code < SDL_SCANCODE_COUNT && impl_->again_keys[size_t(code)]; }
int Display::key_code(const char* name) const {
    const SDL_Scancode sc = SDL_GetScancodeFromName(name);
    return sc == SDL_SCANCODE_UNKNOWN ? -1 : static_cast<int>(sc);
}
bool Display::key_down(int code) const {
    int n = 0;
    const bool* k = keys_down(n);
    return k && code >= 0 && code < n && k[code];
}
const bool* Display::keys_down(int& count) const {
    count = focused() ? SDL_SCANCODE_COUNT : 0;
    return count ? impl_->game_keys.data() : nullptr;
}
void Display::right_stick(float& x, float& y) const {
    x = impl_->stick_x;
    y = impl_->stick_y;
}
bool Display::mouse_moved(float& x, float& y) const {
    const Impl& d = *impl_;
    if (!d.moved || d.pic_w <= 0 || d.pic_h <= 0) return false;
    x = (d.mouse_x - d.pic_x) / d.pic_w * 2.0f - 1.0f;
    y = 1.0f - (d.mouse_y - d.pic_y) / d.pic_h * 2.0f;
    return true;
}

int Display::joined_pads() const { return static_cast<int>(std::count_if(impl_->pads.begin(), impl_->pads.end(), [](const Impl::Pad& pad) { return pad.pressed; })); }
#if defined(QILIN_IOS)
// The app's only window has the input whenever the app is in front.
bool Display::focused() const { return impl_->window && !impl_->background; }
#else
// (Android's too: the other app in split screen, the notifications and a call's screen take it. The keyboard on the
// screen and the touch controls don't.)
bool Display::focused() const { return impl_->window && !impl_->background && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_INPUT_FOCUS); }
#endif
bool Display::in_background() const { return impl_->background; }
std::vector<Display::Controller> Display::controllers() const {
    std::vector<Controller> out;
    for (const Impl::Pad& pad : impl_->pads) {
        const char* name = SDL_GetGamepadName(pad.pad);
        out.push_back({pad.key, name ? name : "Controller", pad.id});
    }
    return out;
}
void Display::set_player_controllers(const std::string& first, const std::string& second) {
    if (impl_->selected[0] == first && impl_->selected[1] == second) return;
    rumble(false);
    impl_->selected = {first, second};
    impl_->remember_bound_controllers();
    impl_->fill_automatic_places();
}
Display::CardWait Display::wait_for_card(const std::function<bool(unsigned none_yet)>& step) {
    using clock = std::chrono::steady_clock;
    Impl& d = *impl_;
    const bool software = d.gpu.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    d.let_go_of_card();
    const auto from = clock::now();
    auto look = from + std::chrono::seconds(1);  // (a driver starting again needs a moment)
    for (unsigned none = 0;;) {
        if (!poll() || !step(none)) return CardWait::Closed;
        if (clock::now() >= look) {
            if (Gpu::offered(software)) return CardWait::Back;
            if (++none == 1 && d.window)
                SDL_SetWindowTitle(d.window, (std::string(SDL_GetWindowTitle(d.window)) + " (waiting for the graphics driver)").c_str());
            if (!d.window && clock::now() - from > std::chrono::seconds(90)) return CardWait::None;
            look = clock::now() + std::chrono::seconds(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
void Display::leave_pads() {
    Impl& d = *impl_;
    if (!d.window || d.pads_left) return;
    rumble(false);
    Impl::KeptPads kept;
    kept.pads = std::exchange(d.pads, {}), kept.joined = std::exchange(d.joined, {}), kept.last_paths = d.last_paths;
    kept.selected = d.selected;
    Impl::kept_pads() = std::move(kept);
    d.pads_left = true;
}
void Display::reset_player_order() {
    rumble(false);
    impl_->joined.clear();
    for (auto& pad : impl_->pads) {
        pad.pressed = false;
        pad.awaiting_release = pad.buttons != 0;
    }
}
bool Display::pad_connected(int place) const { return impl_->pad_at(place) != nullptr; }
int Display::pad_battery(int place) const {
    const auto battery = [](SDL_Gamepad* pad) {
        int percent = -1;
        return pad && SDL_GetGamepadPowerInfo(pad, &percent) == SDL_POWERSTATE_ON_BATTERY && percent >= 0 ? percent : -1;
    };
    if (place >= 0) {
        const Impl::Pad* pad = impl_->pad_at(place);
        return pad ? battery(pad->pad) : -1;
    }
    int lowest = -1, count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; ++i)
            if (const int p = battery(SDL_GetGamepadFromID(ids[i])); p >= 0 && (lowest < 0 || p < lowest)) lowest = p;
        SDL_free(ids);
    }
    return lowest;
}
uint32_t Display::pad_id(int place) const {
    const Impl::Pad* pad = impl_->pad_at(place);
    return pad ? pad->id : 0;
}
std::string Display::player_controller_name(int place) const {
    const Impl::Pad* pad = impl_->pad_at(place);
    const char* name = pad ? SDL_GetGamepadName(pad->pad) : nullptr;
    return name ? name : "Disconnected";
}
void Display::set_input_thresholds(unsigned stick, unsigned trigger, unsigned pointer) {
    impl_->stick_threshold = std::clamp(stick, 5u, 95u);
    impl_->trigger_threshold = std::clamp(trigger, 5u, 95u);
    impl_->pointer_deadzone = std::min(pointer, 95u);
}
void Display::set_players(int first, int second) { impl_->player_of[0] = first, impl_->player_of[1] = second; }
void Display::set_stick_as_cross(bool on, bool one_way) { impl_->stick_as_cross = on, impl_->stick_one_way = one_way; }
bool Display::cursor_hidden() const { return impl_->cursor_hidden; }
void Display::set_cursor_hidden(bool hidden) {
    Impl& d = *impl_;
    if (!d.window || hidden == d.cursor_hidden) return;
    if (hidden ? SDL_HideCursor() : SDL_ShowCursor()) d.cursor_hidden = hidden;
}
void Display::set_rumble_strength(unsigned percent) {
    percent = std::min(percent, 100u);
    if (percent != impl_->rumble_strength) { rumble(false); impl_->rumble_strength = percent; }
}
uint32_t Display::pad_buttons(int place) const {
    const Impl::Pad* p = impl_->pad_at(place);
    return p ? p->buttons : 0;
}

void Display::pad_right_stick(int place, float& x, float& y) const {
    const Impl::Pad* p = impl_->pad_at(place);
    x = p ? p->stick_x : 0.0f;
    y = p ? p->stick_y : 0.0f;
}

void Display::rumble(bool on) {
    const auto now = SDL_GetTicks();
    const auto strength = static_cast<Uint16>(on && focused() ? 65535u * impl_->rumble_strength / 100u : 0);
    for (auto& pad : impl_->pads)
        pad.rumble.update(now, strength, strength, [&](Uint16 low, Uint16 high) {
            return SDL_RumbleGamepad(pad.pad, low, high, low || high ? 250 : 0);
        });
}
void Display::rumble_pad(int place, bool on) {
    auto* pad = impl_->pad_at(place);
    if (!pad) return;
    const auto strength = static_cast<Uint16>(on && focused() ? 65535u * impl_->rumble_strength / 100u : 0);
    pad->rumble.update(SDL_GetTicks(), strength, strength, [&](Uint16 low, Uint16 high) {
        return SDL_RumbleGamepad(pad->pad, low, high, low || high ? 250 : 0);
    });
}

bool Display::Impl::show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines) {
    not_shown = nullptr;
    const bool shown = show_now(src, view, sw, sh, aspect, lines);
    if (!window) return shown;
    const auto now = std::chrono::steady_clock::now();
    std::string line;
    if (shown) {
        line = show_watch.shown(now);
    } else if (not_shown && !(SDL_GetWindowFlags(window) & SDL_WINDOW_OCCLUDED)) {
        line = show_watch.missed(now, not_shown);
        if (show_watch.remake(now)) need_rebuild = true;
    } else {
        show_watch.idle();  // (minimised, covered or in the background: nothing is to be shown)
    }
    if (!line.empty()) note("display: %s", line.c_str());
    return shown;
}

bool Display::Impl::show_now(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines) {
    Impl& d = *this;
    aspect = picture_aspect(aspect, sw, sh);
    last_image = src, last_view = view, last_w = sw, last_h = sh, last_aspect = aspect, last_lines = lines, shown_any = true;
    VkImage dst;
    VkImageView dst_view;
    VkExtent2D dst_size;
    uint32_t index = 0;
    bool acquire_suboptimal = false;
    if (d.window) {
        if (d.background || (!d.options.never_shown && (SDL_GetWindowFlags(d.window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)))) {
            if (!d.background) d.wait_hidden();
            return false;
        }
        // Drivers don't all say that the old one is gone, and some refuse it with an error of their own.
        if (g_new_surface.load()) d.need_rebuild = true, d.suboptimal_rebuilds = 0;
        if ((d.need_rebuild || d.vsync_built != d.picture.vsync || (!d.picture.vsync && d.vrr_built != d.picture.variable_refresh) ||
             !d.swapchain) && !d.build_swapchain()) {
            int ww = 0, wh = 0;
            if (!d.not_shown && SDL_GetWindowSizeInPixels(d.window, &ww, &wh) && ww > 0 && wh > 0) d.not_shown = "the window's images can't be made";
            d.wait_hidden();
            return false;
        }
        if (d.extent.width == 0 || d.extent.height == 0 || !d.swapchain) {  // minimised, or no height (build_swapchain stops at either)
            d.wait_hidden();
            return false;
        }
        const auto waited_from = std::chrono::steady_clock::now();
        bool present_timed_out = false;
        if (d.gpu.present_wait && d.vsync_built && d.picture.low_latency && d.waitable_id && !d.acquire_stuck) {
            // Bounded: a display that stops refreshing (asleep, covered) only costs 50 ms.
            const VkResult w = vkWaitForPresentKHR(d.gpu.device, d.swapchain, d.waitable_id, 50'000'000);
            if (w == VK_ERROR_OUT_OF_DATE_KHR) {
                d.not_shown = "the window's images are out of date";
                d.need_rebuild = true;
                return false;
            }
            if (w == VK_ERROR_SURFACE_LOST_KHR) {
                d.recreate_surface();
                return false;
            }
            present_timed_out = w == VK_TIMEOUT;
            if (!present_timed_out && w != VK_SUBOPTIMAL_KHR) check(w, "vkWaitForPresentKHR");
        }
        // Bounded too: a compositor that stops releasing images (a covered window on some
        // Wayland ones, a display asleep) drops this picture instead of stopping the game. Once
        // one has timed out, the next ones only ask (no wait, and no wait for the last present,
        // which isn't shown either) until an image comes again, paced as a minimised window is:
        // the quarter second is paid once, not by every picture (4 a second, the game crawling).
        const VkResult r =
            vkAcquireNextImageKHR(d.gpu.device, d.swapchain, d.acquire_stuck || present_timed_out ? 0 : 250'000'000, d.acquired, VK_NULL_HANDLE, &index);
        const bool was_stuck = std::exchange(d.acquire_stuck, r == VK_TIMEOUT || r == VK_NOT_READY);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            d.not_shown = "the window's images are out of date";
            d.need_rebuild = true;
            return false;
        }
        if (r == VK_ERROR_SURFACE_LOST_KHR) {
            d.recreate_surface();
            return false;
        }
        if (d.acquire_stuck) {  // (the semaphore wasn't signalled: nothing to undo)
            d.not_shown = "the display gives no image back";
            if (was_stuck) d.wait_hidden();
            return false;
        }
        acquire_suboptimal = r == VK_SUBOPTIMAL_KHR;
        if (!acquire_suboptimal) check(r, "vkAcquireNextImageKHR");
        // This image's last present done with its semaphore, before it is signalled again (at once:
        // the image came back), and its fence ready for this one.
        if (d.present_fences && d.wait_presented(&d.presented[index], 1))
            check(vkResetFences(d.gpu.device, 1, &d.presented[index]), "vkResetFences");
        d.present_stats.wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waited_from).count();
        dst = d.swap_images[index];
        dst_view = d.swap_views[index];
        dst_size = d.extent;
    } else {
        dst = d.target.image;
        dst_view = d.target.view;
        dst_size = {d.target.width, d.target.height};
    }
    // The source, through the passes and the sampler the settings ask for
    // (the fence was waited for: the sets aren't in use).
    d.prepare(src ? view : d.frame.view, sw, sh, dst_size, aspect, lines);

    check(vkResetFences(d.gpu.device, 1, &d.done), "vkResetFences");
    check(vkResetCommandBuffer(d.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(d.cmd, &bi), "vkBeginCommandBuffer");
    const auto picture_rect = d.record(dst, dst_view, dst_size,
                                       d.window ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       aspect, lines, src);
    check(vkEndCommandBuffer(d.cmd), "vkEndCommandBuffer");

    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = d.cmd;
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = d.acquired;
    // (The image given back is needed only where the window is drawn into: the frame's upload, SMAA and
    // FSR before it don't wait for the display. The first barrier on the image, record()'s, starts from
    // every stage, so it follows this one.)
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    if (d.window) {
        signal.semaphore = d.rendered[index];
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wait;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
    }
    queue_submit(d.gpu, si, d.done);
    if (!d.window) d.headless_pixels_ready = true;
    if (d.window) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &d.rendered[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &d.swapchain;
        pi.pImageIndices = &index;
        const uint64_t id = ++d.present_id;
        VkPresentIdKHR pid{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
        pid.swapchainCount = 1;
        pid.pPresentIds = &id;
        if (d.gpu.present_wait) pi.pNext = &pid;
        VkSwapchainPresentFenceInfoEXT fenced{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
        if (d.present_fences) {
            fenced.swapchainCount = 1;
            fenced.pFences = &d.presented[index];
            fenced.pNext = pi.pNext;
            pi.pNext = &fenced;
        }
        const VkResult r = vkQueuePresentKHR(d.gpu.queue, &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) d.need_rebuild = true;
        else if (r == VK_SUBOPTIMAL_KHR || (r == VK_SUCCESS && acquire_suboptimal)) {
            if (d.suboptimal_rebuilds < 3) {
                ++d.suboptimal_rebuilds;
                d.need_rebuild = true;
            }
        }
        else if (r == VK_ERROR_SURFACE_LOST_KHR) d.recreate_surface();
        else {
            check(r, "vkQueuePresentKHR");
            d.suboptimal_rebuilds = 0;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            if (!d.not_shown) d.not_shown = "the display took no picture (out of date)";
            return false;
        }
        d.waitable_id = id;
        d.surfaces_lost.shown();
        d.hidden_next = {};
        ++d.present_stats.presents;
        d.set_pointer_picture(picture_rect);
    }
    return true;
}

bool Display::present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    if (!rgba || !picture_size_fits(width, height, d.gpu.properties.limits.maxImageDimension2D)) {
        d.counting = false;
        return false;
    }
    if (d.background) {  // no uploads or GPU waits while the app is suspended
        d.counting = false;
        return false;
    }
    wait_fence(d.gpu.device, d.done, "the window's picture");
    const VkDeviceSize bytes = VkDeviceSize{width} * height * 4;
    if (d.staging.size < bytes) {
        d.staging.destroy(d.gpu);
        d.staging = Buffer::try_mapped(d.gpu, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
        if (!d.staging.size) {  // no memory for it just now: this picture is left out, the next tries again
            if (!d.last_image) d.shown_any = false;  // (nothing left to show again)
            d.counting = false;
            return false;
        }
    }
    if (d.frame.width != width || d.frame.height != height) {
        d.frame.destroy(d.gpu);
        d.frame = Image::try_create(d.gpu, width, height, kFrameFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!d.frame.image) {
            d.frame = {};
            if (!d.last_image) d.shown_any = false;
            d.counting = false;
            return false;
        }
    }
    std::memcpy(d.staging.mapped, rgba, bytes);
    const bool shown = d.show(VK_NULL_HANDLE, VK_NULL_HANDLE, width, height, aspect, lines);
    if (shown) d.count_new();
    else d.counting = false;
    return shown;
}

bool Display::present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    if (!image || !view || !picture_size_fits(width, height, d.gpu.properties.limits.maxImageDimension2D)) {
        d.counting = false;
        return false;
    }
    if (d.background) {  // no uploads or GPU waits while the app is suspended
        d.counting = false;
        return false;
    }
    wait_fence(d.gpu.device, d.done, "the window's picture");
    const bool shown = d.show(image, view, width, height, aspect, lines);
    if (shown) d.count_new();
    else d.counting = false;
    return shown;
}

Display::PresentStats Display::take_present_stats() {
    const PresentStats s = impl_->present_stats;
    impl_->present_stats = {};
    return s;
}
const FrameTimes& Display::frame_times() const { return impl_->times; }

void Display::present_again() {
    Impl& d = *impl_;
    d.counting = false;  // the pause isn't a frame time
    if (d.background) {
        d.counting = false;
        return;
    }
    wait_fence(d.gpu.device, d.done, "the window's picture");
    if (!d.shown_any) {  // nothing yet: black
        static const uint8_t black[4] = {0, 0, 0, 255};
        present(1, 1, black, 16.0f / 9.0f, 0);
        d.counting = false;  // the startup placeholder is not a game frame
        return;
    }
    d.show(d.last_image, d.last_view, d.last_w, d.last_h, d.last_aspect, d.last_lines);
}

Gpu& Display::gpu() { return impl_->gpu; }
void Display::set_pipeline_cache(VkPipelineCache cache) {
    impl_->pipeline_cache = cache;
    impl_->post.set_pipeline_cache(cache);
}
VkPipelineCache Display::pipeline_cache() const { return impl_->pipeline_cache; }
void Display::rest(unsigned ms) {
    Impl& d = *impl_;
    // With a controller open SDL's own wait looks at it (and at every window message) a thousand times a second.
    // Looked at here, every 8 ms; the keyboard, the mouse and the window end the wait at once as ever.
    if (std::none_of(d.pads.begin(), d.pads.end(), [](const Impl::Pad& pad) { return pad.pad != nullptr; })) {
        SDL_WaitEventTimeout(nullptr, int(ms));
        return;
    }
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
    for (const uint64_t end = SDL_GetTicks() + ms;;) {
        SDL_UpdateGamepads();
        const uint64_t now = SDL_GetTicks();
        if (now >= end || SDL_WaitEventTimeout(nullptr, int(std::min<uint64_t>(end - now, 8)))) break;
    }
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "1");
}
bool Display::fsr_available() const { return impl_->post.fsr_available(); }

std::vector<uint8_t> Display::read_back() {
    Impl& d = *impl_;
    if (d.window) die("read_back is for headless displays");
    if (!d.headless_pixels_ready) return {};
    wait_fence(d.gpu.device, d.done, "the window's picture");
    Buffer out = Buffer::host_readable(d.gpu, VkDeviceSize{d.target.width} * d.target.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    check(vkResetFences(d.gpu.device, 1, &d.done), "vkResetFences");
    check(vkResetCommandBuffer(d.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(d.cmd, &bi), "vkBeginCommandBuffer");
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {d.target.width, d.target.height, 1};
    vkCmdCopyImageToBuffer(d.cmd, d.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &region);
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &host;
    vkCmdPipelineBarrier2(d.cmd, &dep);
    check(vkEndCommandBuffer(d.cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = d.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    queue_submit(d.gpu, si, d.done);
    wait_fence(d.gpu.device, d.done, "the window's picture");
    const auto* p = static_cast<const uint8_t*>(out.mapped);
    std::vector<uint8_t> pixels(p, p + out.size);
    out.destroy(d.gpu);
    return pixels;
}

const std::string& Display::device_name() const { return impl_->gpu.name; }

void Display::set_picture(const Picture& p) {
    const Picture defaults;
    const auto strength = [](float value, float fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    impl_->picture = p;
    impl_->picture.scanlines = strength(p.scanlines, defaults.scanlines);
    impl_->picture.mask = strength(p.mask, defaults.mask);
    impl_->picture.sharpness = strength(p.sharpness, defaults.sharpness);
}
const Picture& Display::picture() const { return impl_->picture; }

#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
bool Display::fullscreen() const { return impl_->window != nullptr; }  // the whole screen, always
#else
bool Display::fullscreen() const { return impl_->window && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_FULLSCREEN) != 0; }
#endif
// The fullscreen mode for even frames: the desktop's (borderless) when its
// refresh is a whole multiple of 60 Hz (or of 59.94) within 0.5%, or with
// variable refresh; else the highest mode at the same size that is, if any.
// On display `id`.
static const SDL_DisplayMode* even_mode(SDL_DisplayID id, const Picture& p, std::string& why) {
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(id);
    if (!desk || p.variable_refresh || !p.match_refresh || !p.vsync) return nullptr;
    const auto even = [](const SDL_DisplayMode& m) {  // the same test the retraces lock by (pacing.hpp)
        return even_refresh(display_refresh(m.refresh_rate_numerator, m.refresh_rate_denominator, m.refresh_rate).hz());
    };
    if (even(*desk)) return nullptr;
    int n = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &n);
    const SDL_DisplayMode* best = nullptr;
    for (int i = 0; modes && i < n; ++i)
        // (At the desktop's pixel density too: a Retina desktop's 1x mode of the same size is a quarter of its pixels.)
        if (modes[i]->w == desk->w && modes[i]->h == desk->h && modes[i]->pixel_density == desk->pixel_density && even(*modes[i]) &&
            (!best || modes[i]->refresh_rate > best->refresh_rate))
            best = modes[i];
    char line[320];
    if (best)
        std::snprintf(line, sizeof line, "fullscreen at %dx%d %.2f Hz: the desktop's %.2f Hz isn't a multiple of 60 Hz (frames would be uneven)",
                      best->w, best->h, double(best->refresh_rate), double(desk->refresh_rate));
    else
        std::snprintf(line, sizeof line, "the desktop's %.2f Hz isn't a multiple of 60 Hz and the display has no mode at %dx%d that is: "
                      "frames are uneven (variable refresh, if the display has it, shows them evenly)",
                      double(desk->refresh_rate), desk->w, desk->h);
    why = line;
    static SDL_DisplayMode chosen;  // SDL keeps a pointer to the mode it's given only for the call
    if (best) chosen = *best;
    SDL_free(modes);
    return best ? &chosen : nullptr;
}

bool Display::take_fullscreen_changed() { return std::exchange(impl_->fullscreen_changed, false); }

void Display::set_fullscreen(bool on) {
    if (!impl_->window) return;
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    (void)on;
    return;  // the whole screen, always: no modes to choose
#else
    // (In Steam's game mode over the whole screen whatever is asked: a smaller window would be blurred up to it.)
    fullscreen_on(on || steam_game_mode(), SDL_GetDisplayForWindow(impl_->window));
#endif
}
// A mode is its display's: SDL takes the window to the display of the mode it's given.
void Display::fullscreen_on(bool on, uint32_t display) {
    std::string why;
    // (Steam's game mode has the screen itself and only pretends to change its mode.)
    const SDL_DisplayMode* mode = on && !steam_game_mode() ? even_mode(display, impl_->picture, why) : nullptr;
    impl_->mode_note = why;
    impl_->mode_display = display;
    if (const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(display)) {
        impl_->mode_desk_w = desk->w, impl_->mode_desk_h = desk->h;
        impl_->mode_desk_hz = desk->refresh_rate, impl_->mode_desk_density = desk->pixel_density;
    }
    SDL_SetWindowFullscreenMode(impl_->window, mode);  // nullptr: borderless, at the desktop's mode
    SDL_SetWindowFullscreen(impl_->window, on);
}
const std::string& Display::mode_note() const { return impl_->mode_note; }

std::vector<std::string> Display::monitors() const {
    std::vector<std::string> out;
    if (!impl_->window) return out;
    for (auto& display : named_displays()) out.push_back(std::move(display.second));
    return out;
}
void Display::move_to(const std::string& monitor) {
    SDL_Window* w = impl_->window;
    if (!w) return;
    const SDL_DisplayID id = display_named(monitor);
    const bool full = fullscreen();
    // (SDL's window changes are asynchronous on X11, Wayland and macOS: each waited for, or full
    // screen came back on the window's old display, which it hadn't left yet.)
    if (full) SDL_SetWindowFullscreen(w, false), SDL_SyncWindow(w);
    // (Made to fit the new display as the first window is: one brought from a large display to a small
    // one was centred there larger than it, its title bar off the screen and out of reach.)
    if (SDL_Rect free_area{}; SDL_GetDisplayUsableBounds(id, &free_area)) {
        int ww = 0, wh = 0;
        if (SDL_GetWindowSize(w, &ww, &wh) && ww > 0 && wh > 0)
            if (const WindowSize fit = first_window(uint32_t(ww), uint32_t(wh), free_area.w, free_area.h); fit.width != uint32_t(ww) || fit.height != uint32_t(wh))
                SDL_SetWindowSize(w, int(fit.width), int(fit.height));
    }
    const int at = int(SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    SDL_SetWindowPosition(w, at, at);
    SDL_SyncWindow(w);
    // (Not the mode chosen before: that is the old display's, and would take the window back there.)
    if (full) fullscreen_on(true, id);
}

void* Display::sdl_window() const { return impl_->window; }
VkFormat Display::swap_format() const { return impl_->window ? impl_->swap_format : VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return static_cast<uint32_t>(impl_->swap_images.size()); }
void Display::set_event_hook(std::function<bool(const void*)> hook) { impl_->hook = std::move(hook); }
void Display::set_pad_filter(std::function<uint32_t(uint32_t, uint32_t)> filter) { impl_->pad_filter = std::move(filter); }
const std::vector<std::string>& Display::refused_pads() {
    Impl& d = *impl_;
#if defined(__linux__) && !defined(__ANDROID__)
    if (const uint64_t now = SDL_GetTicks(); d.refused_at && now - d.refused_at < 3000) return d.refused;
    d.refused_at = std::max<uint64_t>(SDL_GetTicks(), 1);
    d.refused.clear();
    std::string list;
    if (std::FILE* const f = std::fopen("/proc/bus/input/devices", "r")) {  // (no size to read it by)
        char part[4096];
        for (size_t got; (got = std::fread(part, 1, sizeof part, f)) > 0;) list.append(part, got);
        std::fclose(f);
    }
    for (const ListedPad& pad : listed_pads(list))
        if (access(("/dev/input/" + pad.event).c_str(), R_OK) != 0 && errno == EACCES &&
            std::find(d.refused.begin(), d.refused.end(), pad.name) == d.refused.end())
            d.refused.push_back(pad.name);
    if (d.refused.empty()) return d.refused;
    // (One SDL reads another way, through its hidraw device, is there all the same.)
    int count = 0;
    SDL_JoystickID* const sticks = SDL_GetJoysticks(&count);
    if (count > 0) d.refused.clear();
    SDL_free(sticks);
#endif
    return d.refused;
}
// The system's word on the app itself (iPadOS, Android): SDL queues none of these events, it only tells its event watches,
// as the system may stop the app the moment they return. poll looked for them in the queue, where they never came, so the
// game and its sound went on behind the home screen.
bool Display::Impl::app_event_watch(void* user, SDL_Event* event) {
    Impl& d = *static_cast<Impl*>(user);
    switch (event->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
    case SDL_EVENT_TERMINATING:
        if (std::this_thread::get_id() != d.loop_thread) break;
        // iPadOS allows no GPU work in the background, and Android takes the window's surface away: from "will enter the
        // background" (the app no longer in front: Control Centre, a call, the home screen) nothing is presented, and what
        // was submitted is let finish. The caller stops its own drawing too (in_background).
        if (!std::exchange(d.background, true)) {
            d.finish_submitted();
            say("the app is in the background: the game is paused");
            if (d.on_background) d.on_background();
        }
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        if (std::this_thread::get_id() != d.loop_thread) break;
        // The window's images are made again (they may have changed size, or be out of date).
        if (std::exchange(d.background, false)) {
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
            say("the app is in front again: the game goes on");
        }
        break;
    case SDL_EVENT_LOW_MEMORY: d.low_memory.store(true, std::memory_order_relaxed); break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND: break;
    default: return true;
    }
    // Into the queue, for poll and the menu, in its place among the others. (Not SDL_PushEvent, which would come back here.)
    if (!event->common.timestamp) event->common.timestamp = SDL_GetTicksNS();
    (void)SDL_PeepEvents(event, 1, SDL_ADDEVENT, 0, 0);
    return true;
}
// Everything submitted so far finished, two seconds at the most: vkDeviceWaitIdle has no limit, and the system ends an app
// that keeps it waiting as it leaves the front. (A device that is lost is found out by the next picture.)
void Display::Impl::finish_submitted() {
    if (!gpu.device) return;
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence all = VK_NULL_HANDLE;
    if (vkCreateFence(gpu.device, &fi, nullptr, &all) != VK_SUCCESS) return;
    VkResult r = vkQueueSubmit2(gpu.queue, 0, nullptr, all);
    if (r == VK_SUCCESS && (r = vkWaitForFences(gpu.device, 1, &all, VK_TRUE, 2'000'000'000)) == VK_TIMEOUT) {
        say("the graphics card hasn't finished the last pictures in two seconds: left to it");
        return;  // (the fence too: it is still the card's)
    }
    vkDestroyFence(gpu.device, all, nullptr);
}
void Display::surface_renewed() { g_new_surface.store(true); }
void Display::lose_surfaces_for_test(int n) { impl_->lose_surfaces = n; }
unsigned Display::surfaces_made() const { return impl_->surfaces_made; }
bool Display::take_low_memory() { return impl_->low_memory.exchange(false, std::memory_order_relaxed); }
void Display::set_background_step(std::function<void()> step) { impl_->on_background = std::move(step); }

// Windows runs a window's move and resize in a loop of its own, inside the message pump: poll's
// SDL_PollEvent didn't return until the mouse was let go, so nothing took the game's frames, the
// GPU thread waited for the main thread and the game for the GPU thread, and the game, its
// pictures and its sound stood still for as long as the window was held. SDL ticks that loop
// (every 10 ms or so) with an expose event marked as a live resize, which an event watch sees as it
// is sent: set_live_resize's step runs then.
void Display::set_live_resize(std::function<void()> step) {
    Impl& d = *impl_;
    d.live_step = std::move(step);
    if (d.live_watch || !d.window) return;
    const SDL_EventFilter watch = [](void* user, SDL_Event* e) -> bool {
        Impl& w = *static_cast<Impl*>(user);
        if (e->type != SDL_EVENT_WINDOW_EXPOSED || e->window.data1 != 1 || !w.window || e->window.windowID != SDL_GetWindowID(w.window))
            return true;
        if (!w.live_step || w.in_live_step) return true;
        w.in_live_step = true;
        w.live_step();
        w.in_live_step = false;
        return true;
    };
    if (SDL_AddEventWatch(watch, &d)) d.live_watch = watch;
}
void Display::set_overlay(std::function<void(VkCommandBuffer)> overlay) { impl_->overlay = std::move(overlay); }

}  // namespace qilin::host
