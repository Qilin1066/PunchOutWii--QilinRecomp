// The settings menu over the game, as the other Qilin recomps have it: F1 or
// Escape (a controller: Back and Start together, which alone are the Wii
// Remote's - and +) open and close it. It has Controls, Display and Game
// pages; while it's open the game is paused (os.hpp), and closing it saves
// the settings. A hint says how to open it for the first seconds of a run.
//
// Controls are set by pressing them: Add on a Wii Remote button's row, then
// the key, the pad's button or a click. The picture's settings show at once
// (Look at the picture hides the menu until any key or button); the
// internal resolution and the graphics device wait for the next start.
//
// F3 switches the frame times, top left. F9 captures the next frames shown
// for a report: the pictures as PNG, the log and the settings, in one tar in
// the data folder's captures/ (from Mario Kart: Double Dash!!'s and Ridge
// Racer 7's).
//
// Dear ImGui (MIT) with its SDL3 backend for input and its Vulkan backend
// drawing over the picture (display.hpp's overlay). Everything here runs on
// the main thread. Runtime code: no std::format.
#pragma once

#include "qilin/host/menu_shortcut.hpp"
#include "qilin/host/menu_preview_input.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "qilin/host/display.hpp"
#include "settings.hpp"
#include "pad_news.hpp"
#include "restart_wait.hpp"
#include "save_history.hpp"

// A phone or tablet: the menu without what only a computer has (a window, screens to choose, F keys).
// Defined by hand too, to draw that menu in a test (menu_layout_test.cpp).
#if (defined(QILIN_IOS) || defined(QILIN_ANDROID)) && !defined(QILIN_MENU_HANDHELD)
#define QILIN_MENU_HANDHELD 1
#endif

namespace punchout {

class Menu {
public:
    // Without a window there is no menu (ok() is false); the game runs as before.
    Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }
    // Open and showing: the main loop shows the paused picture under it
    // (present_again) and gives the game no input.
    bool is_open() const { return open_; }
    // Open, and nothing new was drawn at the last tick (untouched for a moment): there is nothing to present.
    bool resting() const { return open_ && !built_; }
    // Open and untouched for ten seconds: the sound device may stop.
    bool left_alone() const;
    // Open, or opening once the game parks (Android: the overlay hides at once).
    bool is_active() const { return open_ || opening_; }
    // Opens or closes it as its keys do (Android: the app's Settings button).
    void request_toggle() {
        if (ok_) toggle();
    }
    // Closed at once, its changes kept and the game free to go on (the device was lost: main.cpp makes another menu).
    // (Or the program is about to end: a restart waiting for the game's save is given up, its restore done at the next start.)
    void close_now();
    // Whether the disc's folder is away, once a pass: said for as long as it is, again once another notice is over.
    void disc_away(bool away);
    // A restart waits for the game to finish its save, the menu closed meanwhile.
    bool restarting() const { return restart_wait_.on(); }
    // Once per pass of the main loop, after the display's poll: opens once
    // the game has parked, builds the menu's (or the hint's) drawing.
    void tick();
    bool quit_requested() const { return quit_; }
    // The settings as changed so far, the menu still open (the window closing over it).
    void save_if_open() {
        if (open_) save();
    }
    // The Pause key's pause (no menu): the main loop keeps the last picture up meanwhile.
    bool player_paused() const { return player_paused_; }
    // Whether the controls changed since the last call (the main loop's
    // table of them is rebuilt).
    bool take_controls_changed();
    // Whether Reload was pressed under texture packs since the last call (the load folder read again).
    bool take_reload_textures();
    // Said in the hint's place for a while, and in the menu (the settings file's mistakes at start).
    void notify(const std::string& text, uint64_t ms = 20000);
    // Why the game stands still, beside such a notice and until the next call; "": it goes on.
    void pause_note(const std::string& why) { pause_note_ = why; }
    // The internal resolution the game runs at (a change waits for the next start).
    void set_running_scale(unsigned scale) { running_scale_ = scale; }
    // Lines under the frame-time graph (where the time goes), from the main loop.
    void set_frame_details(std::vector<std::string> lines) { frame_details_ = std::move(lines); }
    bool frame_times_shown() const;
    // The player's key or button for it: the sound off, or back at the volume it had. Kept in the settings.
    void toggle_mute();
    // ... louder or quieter, the frame times, the game stopped where it is and on again.
    void step_volume(int percent);
    void toggle_frame_times();
    void toggle_rest();
    // The whole game slower (Settings::practice_speed), for learning an opponent's moves. Off at every start.
    void toggle_practice();
    bool practising() const { return practising_; }
    // The players' controls as the game has them now, for input_display.
    void set_held(uint32_t one, uint32_t two, bool second) { held_[0] = one, held_[1] = two, second_ = second; }
    void screenshot();  // F12
    // Nothing done in the menu since it opened (pad_news.hpp, MenuUse).
    bool untouched() const { return use_.untouched(); }
    // The seconds before the game goes on are being counted ([controls] count_down); stop_count: the menu, or the pause,
    // is there again.
    bool counting() const { return count_until_ != 0; }
    void stop_count() { count_until_ = 0; }
    // F9's capture for a report (captures/capture-<date>-<time>.tar in the
    // data folder: the next frames as PNG, the log so far, the settings and
    // what the program knows of the machine). The source gives the game's
    // last picture as RGBA8, or false when there is none yet; the main loop
    // calls frame_shown() after each new one is shown.
    void set_frame_source(std::function<bool(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height)> source) {
        frame_source_ = std::move(source);
    }
    void frame_shown();

    void finish_pending_capture();

private:
    friend struct MenuLayoutTest;
    qilin::MenuShortcut menu_shortcut_;
    std::string details_note_;  // what "Copy details for a report" came to
    qilin::MenuPreviewInput preview_input_;
    bool handle(const void* sdl_event);
    void toggle();
    void close(bool at_once = false);
    int count_left();  // the seconds still to count; 0: done, or none
    void draw_count(int left);
    void save();  // the settings, with the window's full screen as it is now
    void draw_menu();
    void controls_page();
    void live_input();     // the Controls page: what each controller is sending
    void sound_choices();  // ... the volume and what goes with it
    void colour_choices();  // the Display page
    void display_page();
    void game_page();
    void draw_hint();
    void draw_frame_times();
    void draw_held();
    void begin_capture(int control);
    void end_capture(uint32_t release_buttons);
    bool capture_ready();
    void bind(const Binding& b);
    bool take_capture_frame();
    void finish_capture(bool exiting = false);
    std::string drop_save(const std::filesystem::path& file);  // a save dropped on the window (what to say)
    std::string export_save();               // the Game page's copy of the save (what to say)
    bool key_bound(const char* name) const;  // a key the player has as a control (then not the program's)

    // What the file worker's jobs (a settings save, an F9 archive) have to say, said by tick() on this
    // thread; shared, so a job finishing after the menu is gone has somewhere to put it.
    struct Mailbox {
        void post(std::string text, uint64_t ms);
        std::vector<std::pair<std::string, uint64_t>> take();
        std::mutex lock;
        std::vector<std::pair<std::string, uint64_t>> notices;
    };
    std::shared_ptr<Mailbox> mailbox_ = std::make_shared<Mailbox>();

    qilin::host::Display& display_;
    Settings& s_;
    std::filesystem::path folder_;
    bool ok_ = false, opening_ = false, open_ = false, quit_ = false, close_asked_ = false;
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    bool sdl_backend_ = false, vulkan_backend_ = false;
    float dpi_ = 1.0f;  // the display's scale the menu is drawn at
    unsigned size_ = 100, menu_size_picked_ = 100;  // ... and the player's own (menu_size); the slider's while it is held
    bool menu_size_held_ = false;
    uint64_t active_ms_ = 0;  // the last input or window event, in SDL ticks (the open menu is built anew after one)
    uint64_t built_ms_ = 0;   // when the open menu's drawing was last built,
    bool built_ = false;      // and whether that was in this tick
    bool hint_ = false, drawn_ = false, peek_ = false, controls_changed_ = false, reload_textures_ = false;
    std::vector<std::string> frame_details_;
    uint64_t hint_until_ = 0;  // SDL ticks (ms)
    bool no_controls_ = false;   // iPadOS: neither a controller nor a keyboard is connected (said in the hint's place)
    std::string banner_;         // said in the hint's place for a while (notify)
    uint64_t banner_until_ = 0;
    std::string pause_note_;     // (pause_note)
    // Setting a control by pressing it.
    int capture_ = -1;          // the Control being set, or -1
    uint64_t capture_until_ = 0;
    uint32_t capture_held_ = 0;  // held inputs to ignore during capture, or wait for after it
    bool wait_release_ = false;  // after a pad button was taken: gamepad navigation back once it's let go
    bool testing_pads_ = false, tested_pads_ = false;  // "Test the controllers" is open (in this drawing, in the last)
    uint64_t test_b_since_ = 0;                        // B held there since (SDL_GetTicks; 0: not)
    std::string note_;           // said under the table (what moved where)
    bool restore_pending_ = false;
    bool disc_away_ = false;     // said that the disc's folder is away
    RestartWait restart_wait_;   // "Restore and restart" with the game in the middle of a save
    void restart_when_saved();
    std::string at_start_;      // read_at_start() as the program started
    std::string read_at_start() const;
    void restart_game();
    void offer_restart(const char* where);
    bool change_places(bool really);
    std::string restore_note_;   // said under Previous saves (why a restore wasn't queued)
    bool history_loaded_ = false;
    std::vector<std::string> sound_devices_;  // the playback devices, asked once when the page is first shown
    bool sound_devices_loaded_ = false;
    std::vector<SaveBackup> save_history_;
    unsigned running_scale_ = 1;
    // F9: the frames still to take, and those taken (PNG); where the capture
    // went is said as notify() says things.
    std::function<bool(std::vector<uint8_t>&, uint32_t&, uint32_t&)> frame_source_;
    unsigned frames_wanted_ = 0;
    // The captured frames as read back, made into PNGs by the file worker when the capture ends: encoding
    // one (deflate) takes up to a few hundred ms at 1080p, which between captured frames held the game up.
    struct CapturedFrame {
        std::vector<uint8_t> rgba;
        uint32_t width = 0, height = 0;
    };
    std::vector<CapturedFrame> frames_;
    // When F9 was pressed, and the frames shown by then: with no new frame a
    // second later (the game stuck), the picture as it is, once.
    uint64_t capture_last_frame_ms_ = 0, capture_last_picture_ms_ = 0, frames_shown_ = 0;
    bool capture_stuck_ = false;
    bool player_paused_ = false;  // the Pause key
    bool practising_ = false, second_ = false;
    uint32_t held_[2] = {};
    uint64_t count_until_ = 0;    // (SDL ticks; 0: nothing is counted)
    MenuUse use_;
    int page_ = 0;
    bool at_rest_ = true;  // nothing in use, no question or list open, at the end of the last drawing
    std::string export_note_;     // said under the save's copy
};

}  // namespace punchout
