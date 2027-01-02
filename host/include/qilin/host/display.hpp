// The window and what's shown in it: SDL3 for the window and its events,
// Vulkan to present. Headless, it draws into an image of its own instead, for
// tests and for machines without a display.
//
// The picture is drawn into the window through a look (plain, or a CRT
// television), at a size the settings choose, after anti-aliasing and
// upscaling where they ask for them (SMAA, FSR 1), and anything drawn over
// it (the settings menu) after. F11 or Alt+Enter switch borderless full screen.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "qilin/host/pad.hpp"
#include "qilin/host/frame_times.hpp"
#include "qilin/host/picture.hpp"
#include "qilin/host/vulkan.hpp"

namespace qilin::host {

class Display {
public:
    struct Options {
        const char* title = "Punch-Out!!";
        uint32_t width = 1280, height = 720;  // the window's, or the headless target's, size
        // The window's place on the desktop (its top left corner), as last left; kCentered: centred
        // on its display. A place no display shows any more (a monitor unplugged) is centred too.
        static constexpr int kCentered = -32768;
        int x = kCentered, y = kCentered;
        bool maximized = false;
        bool headless = false;
        bool never_shown = false;             // tests: a window that stays hidden, and is presented to all the same
        bool fullscreen = false;              // borderless, at the desktop's mode
        std::string monitor;                  // the display's name; empty or missing: the main one
        Picture picture;
        std::filesystem::path controller_history;
    };
    explicit Display(const Options& options);
    ~Display();
    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;

    // Handle the window's events. False once the player has closed it.
    bool poll();
    // The held keys, buttons, sticks and mouse button read again from the devices, without
    // handling events (they wait for the next poll): straight after a present, which with vsync
    // waits up to a refresh, so a press made meanwhile reaches the game a pass sooner. Start, Back
    // and Guide newly pressed wait for the poll (the menu's shortcut). False, nothing read, when
    // the window isn't focused or an event the poll must handle first is waiting.
    bool resample();
    // Every controller SDL lists is opened (the first listed can be a virtual
    // pad or a wheel's base, with the player's real one after it).
    // The buttons held on all of them together and the mouse's left button
    // (PadButton bits), as of the last poll.
    uint32_t buttons() const;
    // Of those held, the ones let go and pressed again since the look before: a press of their own, which a look at what
    // is held alone doesn't show. Of a place's controller, and a key.
    uint32_t again() const;
    uint32_t pad_again(int place) const;
    bool key_again(int code) const;
    // Physical mouse input also remains available to the settings controls.
    uint32_t buttons_for_menu() const;
    // For more than one player: the controllers in the order each first had a
    // button pressed (a controller nobody touches never joins; one unplugged
    // leaves its slot reserved, so the other player does not change places). How many have joined, and one's
    // buttons now (0 for a place nobody has).
    int joined_pads() const;
    struct Controller { std::string key, name; uint32_t id; };
    std::vector<Controller> controllers() const;
    void set_player_controllers(const std::string& first, const std::string& second);
    // Just before this display goes and another is made in its place (after a lost graphics device): the
    // controllers stay open, each with its id and its player's place, and the next display takes them over.
    void leave_pads();
    // After a lost graphics device, once all else that draws is gone (the renderer, the menu): lets go
    // of the device and waits until a card can be drawn with again, however long that takes; the
    // window stays, answers, and can be closed. `step` is run some hundred times a second, with how
    // often no card was there yet, and ends the wait by giving false. Without a window, which nobody
    // could close, 90 seconds at most. After it this display only goes (leave_pads, its destructor).
    enum class CardWait { Back, Closed, None };
    CardWait wait_for_card(const std::function<bool(unsigned none_yet)>& step);
    void reset_player_order();
    bool pad_connected(int place) const;
    std::string player_controller_name(int place) const;
    uint32_t pad_id(int place) const;  // that controller's connection (SDL's id), 0: nobody there
    // That controller's battery in percent, -1 if it isn't on its battery or doesn't say (on a
    // cable, charging, or nobody at that place); place -1: the lowest of every controller's.
    int pad_battery(int place) const;
    bool focused() const;
    // iPadOS and iOS: the app isn't in front (the system's "will enter the
    // background" until "did enter the foreground", as of the last poll).
    // Nothing is presented meanwhile (the system allows no GPU work there);
    // the caller should stop its own drawing too. Always false elsewhere.
    bool in_background() const;
    // Run as the app leaves the front, or the system ends it, before the system may stop it (which it does without another
    // word): what is only in memory is written there. Inside poll().
    void set_background_step(std::function<void()> step);
    // Whether the system has said that it is short of memory since the last call.
    bool take_low_memory();
    // Android: the window has another surface; the next picture goes to it. From any thread, as the window itself is told.
    // (SDL's events don't say it for sure: a pause and its end between two polls cancel each other out.)
    static void surface_renewed();
    unsigned surfaces_made() const;  // how often another was made in the first one's place (tests)
    void lose_surfaces_for_test(int n);  // the next `n` made are lost again at once
    void set_input_thresholds(unsigned stick, unsigned trigger, unsigned pointer);
    void set_rumble_strength(unsigned percent);
    // Whether the left stick presses the cross pad's directions (pad:Up ...) as well as the D-pad.
    void set_players(int first, int second);  // the players (from 0) whose the two places' controllers are, for their lights
    void set_stick_as_cross(bool on, bool one_way = false);  // one_way: a direction at a time (stick_direction)
    // The system's mouse cursor hidden over the window (or shown again).
    void set_cursor_hidden(bool hidden);
    bool cursor_hidden() const;
    uint32_t pad_buttons(int place) const;
    // That controller's right stick (as right_stick, which is whichever controller's is pushed furthest).
    void pad_right_stick(int place, float& x, float& y) const;
    // A key by its SDL name ("X", "Space", "Left Shift"): a code for key_down,
    // or -1 if there's no such key. Whether it's held, as of the last poll
    // (never, headless).
    int key_code(const char* name) const;
    bool key_down(int code) const;
    // Every key at once, by code: the keyboard as of the last poll, or null without the focus
    // (or headless), when no key is held. For a caller looking at many keys each pass, as
    // key_down asks for the window's focus each time.
    const bool* keys_down(int& count) const;
    // The right stick, -1 to 1 each way (y up), dead zone removed.
    void right_stick(float& x, float& y) const;
    // If the mouse moved over the window since the last poll: where, over the
    // picture last presented, -1 to 1 each way (y up; beyond 1 off the picture).
    // One that left the window points past the edge it left by (mouse_off_window).
    bool mouse_moved(float& x, float& y) const;
    // Rumble, on or off: on every controller, or on the one at a place.
    void rumble(bool on);
    void rumble_pad(int place, bool on);
    // Show a frame of RGBA8 pixels, at `aspect` (displayed width / height);
    // `lines`: the console picture's height in its own pixels (whole
    // multiples and the CRT's raster go by it). Black around it.
    // False when the frame could not be presented or drawn headless.
    bool present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines);
    // Show an image drawn on this display's GPU (in TRANSFER_SRC_OPTIMAL
    // layout, with sampled usage and a colour view, its work submitted to the
    // same queue before this call), the same way. It's left as it was given.
    // The display keeps the handles for present_again: the image must stay
    // alive, in that layout, until the next present or present_image.
    bool present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines);
    // Show the last picture again (for a menu over a paused game). Not
    // counted in frame_times().
    void present_again();
    // The intervals between new pictures presented (present and
    // present_image), over the last 20 s (frame_times.hpp).
    const FrameTimes& frame_times() const;
    // Fullscreen's mode, when it isn't the desktop's (or why it couldn't be
    // even): for the log. Empty otherwise.
    const std::string& mode_note() const;
    // Since the last call: frames presented and the time spent waiting to
    // present them (for the previous one to reach the screen, and for a
    // swapchain image): with vsync, mostly the wait for the display.
    struct PresentStats {
        uint32_t presents = 0;
        double wait_ms = 0;  // in all
    };
    PresentStats take_present_stats();
    Gpu& gpu();
    // The game's pipeline cache, kept on disk, for the pipelines made from now on for the window (the looks,
    // SMAA, FSR 1, the menu's). Null before it is destroyed.
    void set_pipeline_cache(VkPipelineCache cache);
    VkPipelineCache pipeline_cache() const;
    // Waits up to `ms` for the player: the keyboard, the mouse and the window end it at once, a controller
    // within 8 ms. For a still picture (an open menu left alone).
    void rest(unsigned ms);
    // Headless: the last frame presented, as RGBA8 at the target's size.
    std::vector<uint8_t> read_back();
    const std::string& device_name() const;
    // FSR 1 needs compute shaders on the queue that draws.
    bool fsr_available() const;

    // The picture's settings, from the next present.
    void set_picture(const Picture& p);
    const Picture& picture() const;
    bool fullscreen() const;
    // The window as it is now, for the next start: false (nothing set) without a window, in full
    // screen or minimized (then its size isn't the one to keep).
    bool window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const;
    void set_fullscreen(bool on);
    // True once after the window entered or left full screen, however it did
    // (F11, Alt+Enter, the menu, the window manager): for saving the setting.
    bool take_fullscreen_changed();
    // The displays connected, by name, and moving the window to one (empty: the main one).
    std::vector<std::string> monitors() const;
    void move_to(const std::string& monitor);

    // For a UI drawn over the picture: the SDL window (SDL_Window*), the
    // window images' format and count. Null and 0 when headless.
    void* sdl_window() const;
    VkFormat swap_format() const;
    uint32_t swap_image_count() const;
    // Called with every SDL event (an SDL_Event*) before the display's own
    // handling; true: taken, the display ignores it.
    void set_event_hook(std::function<bool(const void* sdl_event)> hook);
    // What the game gets of a controller's buttons (its SDL id, its buttons as held): the settings menu
    // keeps back the Back and Start that open it (menu_shortcut.hpp). The menu itself sees them all.
    void set_pad_filter(std::function<uint32_t(uint32_t id, uint32_t buttons)> filter);
    // Linux: controllers that are connected but that this account may not read, by name (looked for
    // again at most every three seconds). None elsewhere.
    const std::vector<std::string>& refused_pads();
    // Called while the window is being moved or resized where the system holds the message pump
    // meanwhile (Windows: poll doesn't return until the mouse is let go), about every 10 ms, to
    // keep drawing and presenting then. Never re-entered.
    void set_live_resize(std::function<void()> step);
    // Called inside each present's drawing (dynamic rendering into the window
    // image, after the picture), to draw over it.
    void set_overlay(std::function<void(VkCommandBuffer)> overlay);

private:
    void sample_held(bool resampling);  // (poll's last part, and resample's)
    void fullscreen_on(bool on, uint32_t display);  // (set_fullscreen and move_to: the mode chosen on that display)
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Before SDL starts (the display does this with the program's folder): a gamecontrollerdb.txt in
// `folder` (a UTF-8 path ending in its separator, as SDL_GetBasePath gives) is read as SDL starts.
// Its lines (SDL_GameControllerDB's, or a mapping tool's) give controllers SDL has no layout for
// one, so they can play. SDL_GAMECONTROLLERCONFIG_FILE in the environment, if set, wins. True if
// there is one.
bool use_controller_db(const char* folder);

// The window's pixel format, of those its surface offers: one that stores the picture's values as they
// are (UNORM: the picture is gamma-encoded already, and an _SRGB format would encode it again) in
// sRGB's colour space; 8 bits a channel where offered, else 10 or 16 (a display offering only those);
// failing those, the first in sRGB's colour space, else the first. UNDEFINED if none is offered.
VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats);
// The present mode for the settings, of those a surface offers (AV-Flipper's).
VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync, bool variable_refresh);
// A window of this size on a display with so much free (less the taskbar or the menu bar): at most nine
// tenths of it, its shape kept, 320x240 at least. As asked where the free area isn't known. (Wii Sports'.)
struct WindowSize {
    uint32_t width, height;
};
WindowSize first_window(uint32_t width, uint32_t height, int free_w, int free_h);
// The images' size for a window drawn unturned on a surface whose own size is the screen's other way
// round (Android): the window's way round where the surface allows it.
VkExtent2D turned_extent(VkExtent2D extent, int window_w, int window_h, VkSurfaceTransformFlagBitsKHR current, const VkExtent2D& most);

// A controller's key (controllers() and the settings' choice), from `family` (its kind and serial,
// or its name where it has none) and a number telling identical ones apart: the number it had when
// last opened at the same SDL path (`path`: its USB port, where SDL gives one) if none of those
// `open` has it; else, where only one of its family is remembered and it is free, that one's number
// (the same controller on another port); else the lowest free (one without a serial, or among several
// remembered, skipping the remembered numbers). So two identical controllers without serials, unplugged
// and plugged in again in the other order, keep their places. `last_paths`: each key's path when last opened.
std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths);

// The mouse left a w x h window (pixels) from (x, y): it's taken to point past the window's edge
// nearest that, by a quarter of the picture's size (pic_w x pic_h) more, so off the picture
// however it's placed, as a Wii Remote pointed away from the screen.
void mouse_off_window(float& x, float& y, float w, float h, float pic_w, float pic_h);
// Whether a poll reports the mouse as moved (`moved`: it moved or left in this poll). A poll
// without the focus reports nothing but keeps it (`kept`) for the next poll with the focus.
bool mouse_report(bool focused, bool moved, bool& kept);

}  // namespace qilin::host
