// The settings file: punchout.ini in the game's data folder (host/paths.hpp),
// as the other Qilin recomps keep theirs: [display], [controls] and
// [console] sections, written with every key and its comments the first time
// the game runs. The settings menu (F1 or Esc in the game) changes them and
// saves them back; the file can be edited by hand too. A preset sets the
// enhancements' defaults and any key after it overrides one. A line that
// can't be read stops the program, naming the line, rather than being
// ignored. Up to v0.17.0 the file was settings.ini: it's read once and
// replaced.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <memory>
#include <filesystem>
#include <string>
#include <vector>

#include "qilin/host/audio.hpp"
#include "qilin/host/picture.hpp"

namespace punchout {

// The Wii Remote's buttons, held sideways, as the player sees them: up is
// the player's up (the remote's cross pad turned a quarter, wpad.cpp).
enum Control : unsigned {
    kCtlUp, kCtlDown, kCtlLeft, kCtlRight, kCtlOne, kCtlTwo, kCtlA, kCtlPlus, kCtlMinus, kCtlHome, kControlCount,
    // Not the Wii Remote's: the sound off and on (Settings::muted), louder, quieter, a screenshot, the frame times, the
    // game stopped and on again, the settings menu, the practice speed. Beside the others in the file and the menu; the game never sees them.
    kCtlMute = kControlCount, kCtlLouder, kCtlQuieter, kCtlPicture, kCtlTimes, kCtlRest, kCtlMenu, kCtlPractice,
    // Two of the game's at once: a punch to the face, up with 1 or 2 (moves_of).
    kCtlHighLeft, kCtlHighRight, kBindingCount
};
// The game's own controls that a mask of bindings presses: the high punches are up and a punch.
constexpr uint32_t moves_of(uint32_t bindings) {
    uint32_t game = bindings & ((1u << kControlCount) - 1);
    if (bindings & (1u << kCtlHighLeft)) game |= 1u << kCtlUp | 1u << kCtlOne;
    if (bindings & (1u << kCtlHighRight)) game |= 1u << kCtlUp | 1u << kCtlTwo;
    return game;
}
const char* control_name(Control c);   // as the file names it: "one"
const char* control_label(Control c);  // as the menu shows it: "1 (left punch)"

// One input that presses a control.
struct Binding {
    enum Kind { kPad, kKey, kMouse } kind = kPad;
    uint32_t pad = 0;  // kPad: a qilin::host::PadButton bit
    std::string key;   // kKey: the key's name, as SDL names keys ("X", "Space", "Left")
    bool operator==(const Binding& o) const { return kind == o.kind && pad == o.pad && key == o.key; }
};
// As the file writes it ("pad:A", "key:Space", "mouse"), and as the menu
// shows it ("Pad A", "Space", "Mouse").
std::string binding_text(const Binding& b);
std::string binding_label(const Binding& b);
// The pad buttons that can be bound, by the file's names.
const char* pad_button_name(uint32_t bit);  // null if it isn't one
// Keys kept for the program: Escape and F1 (the menu), F3 (frame times), F9 (a capture for a report), F11 (full screen).
bool key_reserved(const std::string& name);
// The second player's keys on the number pad: the `n`th key's name and its control, null past the last.
const char* number_pad_key(unsigned n, Control& c);

// The HUD where the picture is wider than the console's own shape: at the
// screen's edges, in the middle (where the console's picture would be), or
// stretched with the picture.
enum class Hud : uint8_t { edges, middle, stretched };
// Where the HUD's corners are: where the game puts them, or moved in from the screen's edges by
// Settings::hud_inset_x and hud_inset_y (after Simpsons Road Rage's; hud.hpp's set_insets).
enum class HudPlacement : uint8_t { original, custom };
// Pictures a second: the game's own 60 (each frame shown as it comes), the
// display's refresh rate, or as many as the computer draws. Above the game's
// own they are pictures drawn between its frames (interp.hpp).
// custom: a number of the player's own (Settings::frame_rate_hz).
enum class FrameRate : uint8_t { original, display, unlimited, custom };
inline constexpr unsigned kFrameRateLeast = 61, kFrameRateMost = 1000;
inline constexpr unsigned kMenuSizeLeast = 75, kMenuSizeMost = 200;  // percent
// AMD FSR 3 (docs/enhancements.md, C): the 3D scene smoothed over frames at the internal
// resolution (native), or drawn 1.5, 1.7 or 2 times smaller and made whole (quality, balanced,
// performance).
enum class Fsr3 : uint8_t { off, native, quality, balanced, performance };
// How many times smaller FSR 3 draws the scene (1: off and native).
inline float fsr3_ratio(Fsr3 f) {
    return f == Fsr3::quality ? 1.5f : f == Fsr3::balanced ? 1.7f : f == Fsr3::performance ? 2.0f : 1.0f;
}
// The least internal_scale a mode is offered at: what FSR 3 is given (the internal resolution
// over its ratio) at least twice the console's 640x528 (2x native, 3x quality, 4x balanced and
// performance). Below it the mode is off, and msaa is the anti-aliasing as ever.
inline unsigned fsr3_least_scale(Fsr3 f) {
    return f == Fsr3::off ? 0u : f == Fsr3::native ? 2u : f == Fsr3::quality ? 3u : 4u;
}
inline bool fsr3_allowed(Fsr3 f, unsigned scale) { return f != Fsr3::off && scale >= fsr3_least_scale(f); }

// The system's mouse cursor over the window while the game plays (the game draws its own pointer):
// hidden after two seconds without moving (idle), always hidden, or never.
enum class HideCursor : uint8_t { idle, always, never };

// Settings::window_x and window_y for a window centred on its display.
inline constexpr int kWindowCentered = -32768;

// [display] menu_language's names (menu_text.hpp's languages).
inline constexpr const char* kMenuLanguages[] = {"english", "german", "french", "spanish", "italian"};

struct Settings {
    // [display]
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    bool fullscreen = false;          // borderless, at the desktop's mode (F11 or Alt+Enter switch it)
    std::string monitor;              // the display's name (empty: the main one)
    // The picture's shape, width:height (from 4:3 to 4:1): wider than the console's
    // own (16:9, or 4:3 with [console] widescreen off) shows more at the sides in a
    // fight (enhance.hpp); 0:0 is the console's own; aspect_auto: the screen's.
    unsigned aspect_w = 0, aspect_h = 0;
    bool aspect_auto = false;
    Hud hud = Hud::edges;
    HudPlacement hud_placement = HudPlacement::original;
    unsigned hud_inset_x = 0, hud_inset_y = 0;  // custom: percent of the screen's width and height, 0-25
    qilin::host::Scaling scaling = qilin::host::Scaling::fit;
    bool smooth = true;               // bilinear; off: nearest pixel
    bool smaa = false;                // SMAA 1x anti-aliasing
    bool fsr = false;                 // AMD FSR 1 where the picture is shown larger than it's drawn
    unsigned sharpness = 80;          // FSR's sharpening, 0-100
    qilin::host::Look look = qilin::host::Look::plain;
    unsigned scanlines = 60;          // CRT: the gaps between raster lines, 0-100 (percent dark)
    unsigned mask = 30;               // CRT: the phosphor stripes, 0-100
    // The player's own colours, percent (100: the game's): 50-150, 50-150, 50-200, 0-200; and the aid for eyes weak
    // in red, green or blue, with its strength (picture.hpp).
    unsigned brightness = 100, contrast = 100, gamma = 100, saturation = 100;
    qilin::host::ColourAid colour_aid = qilin::host::ColourAid::none;
    unsigned colour_aid_strength = 100;
    unsigned scale = 1;               // internal_scale: the EFB at 1-8x the console's 640x528; 0: auto (main.cpp)
    unsigned anisotropy = 1;          // texture filtering: 1 (the console's), 2, 4, 8 or 16
    unsigned msaa = 1;                // multisampling, samples a pixel: 1 (off, the console's), 2, 4 or 8
    Fsr3 fsr3 = Fsr3::off;            // AMD FSR 3 in place of msaa, where the internal resolution allows (fsr3_allowed)
    bool fsr3_frame_generation = false;  // with FSR 3 and frame_rate above 60: its made frames are the pictures between
    int lod_bias = 0;                 // texture_lod_bias in quarters (-8 to 8: -2 to +2), added to each mipmapped texture's own
    bool true_color = true;           // 24-bit colour; false: the console's 18 bits, dithered (Original comparison)
    bool vsync = true;                // at the display's refresh (no tearing); off: the lowest latency
    bool input_display = false;      // the remote's buttons over the picture, lit as they are held
    bool keep_speed = true;          // pictures left out where the graphics card is too slow for all of them (picture_skip.hpp)
    bool late_read = true;           // the game reads the controls as late in its frame as its work allows (prompt.hpp)
    bool low_latency = true;          // with vsync: at most one frame waiting for the display
    FrameRate frame_rate = FrameRate::original;  // above 60: pictures between the game's frames (off by default)
    unsigned frame_rate_hz = 120;     // custom: pictures a second (the file's frame_rate = 144)
    unsigned menu_size = 100;         // the menu's and its overlay's size, percent
    unsigned menu_language = 0;       // the settings menu's own words: 0 the system's language, else 1 + its place in kMenuLanguages
    std::string gpu;                  // the graphics device's name (empty: the best one)
    bool performance_overlay = false; // frame rate, 1% and 0.1% lows and frame times in a corner (F3 switches it)
    bool match_refresh = true;        // fullscreen: a refresh that's a multiple of 60 Hz when the desktop's isn't
    bool variable_refresh = false;    // a G-Sync/FreeSync/VRR display: no mode switch, no locking to the refresh
    bool texture_dump = false;        // texture packs: every texture the game draws saved to textures/dump in the data folder
    bool texture_load = true;         // ... the replacements in textures/load drawn in their place
    bool texture_dump_mips = false;   // ... every mip level dumped (<name>_mip<n>.png), not only the first
    bool texture_preload = false;     // ... every replacement read at the start, so none comes late
    // The window as last left (not in full screen): size (0: 1280x720), place (kWindowCentered:
    // centred on its display) and whether it's maximized.
    unsigned window_width = 0, window_height = 0;
    int window_x = kWindowCentered, window_y = kWindowCentered;
    bool window_maximized = false;
#if defined(__ANDROID__)
    bool pause_unfocused = true;      // the game paused while another app has the focus (split screen, the notifications, a call's screen)
#else
    bool pause_unfocused = false;     // the game paused while another window has the focus
#endif
    HideCursor hide_cursor = HideCursor::idle;  // the system's cursor over the window while the game plays
    // [controls]
    std::string controller1, controller2;  // device identity; empty: automatic assignment
    unsigned stick_threshold = 50, trigger_threshold = 50, pointer_deadzone = 25, rumble_strength = 100;
    unsigned volume = 100;
    bool muted = false;               // no sound; the volume stays as it is set
    bool mono = false;                // the same sound in both ears
    unsigned balance = 100;           // 0 (left only) to 200 (right only); the file has -100 to 100
    bool night_mode = false;          // loud moments quieter, quiet ones louder
    bool mute_unfocused = false;
    bool pause_on_disconnect = true;  // the settings menu opens (pausing) when a playing controller is unplugged
    unsigned practice_speed = 70;     // percent, 50-95: how fast the game runs while practising (menu.hpp; never kept on)
    unsigned count_down = 0;          // seconds counted on the picture before the game goes on after the menu or the Pause key, 0-5
    bool pause_asleep = true;         // ... and when the computer has slept (sleep_watch.hpp)
    bool stick_one_way = true;        // ... one direction at a time: an "up" a little off is no dodge
    bool stick_as_cross = true;       // the left stick presses the cross pad too (off: the D-pad alone)
    // A Nunchuk in the Wii Remote: the game's "Wii Remote and Nunchuk" controls (the cross pad its
    // stick, the punch buttons thrusts of the Nunchuk and the remote: wpad.cpp).
    bool nunchuk = false;
    // A Wii Balance Board on the fourth channel: the cross pad leans (left, right) and presses down
    // on it (wpad.cpp), for the game's Balance Board controls.
    bool balance_board = false;
    unsigned pointer_speed = 100;     // the right stick's pointer: percent of a screen's width a second at full push, 25-400
    std::string sound_device;  // a playback device by name (Billy Hatcher's); empty: the system's default. From the next start.
    unsigned sound_latency_ms = qilin::host::AudioOut::kDefaultLatencyMs;  // queued ahead of the device, 10-200 (raised to what it can be kept fed with). From the next start.
    bool rumble = true;  // the Wii Remote's rumble on the controller
    bool phone_rumble = false;  // Android: ... on the phone itself while playing by touch
    // A second player's Wii Remote (Head-to-Head): 0 none, every controller plays the first remote;
    // 1 the second controller to have a button pressed, the first playing the first remote with the
    // keyboard and mouse; 2 the first controller, player one on the keyboard and mouse alone; 3 the
    // keyboard's number pad (number_pad_key), the controllers all player one's.
    unsigned second_player = 0;
    bool speaker = true;  // the Wii Remote speaker's sounds, from the PC's speakers
    std::vector<Binding> controls[kBindingCount];
    // [console]: what the game reads as the Wii's own settings
    unsigned language = 1;   // 1 English, 2 German, 3 French, 4 Spanish, 5 Italian (the PAL disc's)
    bool widescreen = true;  // 16:9 rather than 4:3
    unsigned sound = 1;      // 0 mono, 1 stereo

    // Session state, never written to the INI. A failed recovery must not
    // let a later menu save or autosave discard the original file.
    bool save_allowed = true;
    bool first_start = false;  // no settings file was there: the menu says how it is opened
};

Settings default_settings();
// The pad's punches set together (the menu's Controls page), the keys and the mouse left as they are:
// standard (B left punch, A right, X or Y the Star Punch: the defaults), shoulders (LB or LT left,
// RB or RT right, any face button the Star Punch) or sides (the left face button, X, left; the right
// one, B, right; A or Y the Star Punch). A pad button the layout uses leaves any other control.
enum class PadLayout : uint8_t { standard, shoulders, sides };
bool apply_pad_layout(Settings& s, PadLayout layout);
// One control's inputs as they come, taken from whichever other control has them now.
void default_control(Settings& s, Control c);
// The enhancements' presets (the menu's buttons, and the file's old preset key): original (the
// console's picture, 1x), low-end (the same with 24-bit colour) or desktop (auto resolution, 16x
// anisotropic filtering, 4x MSAA). Only those settings change. False for another name.
bool apply_preset(Settings& s, const std::string& name);
void set_original_display(Settings& s, bool original);
// The least time from a press to the picture: no vsync (it may tear), the display's queue one frame at most, no
// picture held back for ones made between frames, the sound 20 ms ahead of its device.
void least_delay(Settings& s);
// The colours as the game draws them.
void plain_colours(Settings& s);
bool own_colours(const Settings& s);
// The picture as the display takes it.
qilin::host::Picture picture_of(const Settings& s);
// The console's own picture shape: 16:9 with [console] widescreen, else 4:3.
float console_aspect(const Settings& s);
// The picture's shape to show the game at (width over height), on a screen of
// shape `screen`: the aspect setting's, never narrower than the console's own
// nor wider than 4:1.
float aspect_ratio(const Settings& s, float screen);
// The same against the console shape the game was started with (`console`): Widescreen ticked in
// the menu is read at the next start, so the picture doesn't widen before the game does.
float aspect_ratio(const Settings& s, float screen, float console);

// Read settings from text. On a problem: false, with `error` saying what
// and where ("line 12: ..."). `legacy`: v0.17.0's settings.ini ([video]
// scale; Escape bound to Home is moved to H, Escape now opening the menu).
bool parse_settings(const std::string& text, Settings& out, std::string& error, bool legacy = false);
// The same, past its mistakes: every line that reads is taken, each that
// doesn't is said in `errors` ("line 12: ...") and left at its default.
Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors, bool legacy = false);

// The file's text for the given settings, with comments explaining each part.
std::string settings_text(const Settings& s);

// punchout.ini in `folder`: read it, or write the defaults there if it's
// missing (from v0.17.0's settings.ini, if that's there). A file with
// mistakes doesn't stop the program: the lines that read are kept, the file
// as it was is copied to punchout.ini.bad and written again clean, and what
// went wrong is added to `problems` (for the player; the log has it all).
Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems = nullptr);
// Write it back (through a temporary file, so a failure leaves the old one);
// false if it can't be written. Left alone when it holds just that already; one
// edited since it was read is kept beside it as punchout.ini.edited.
bool save_settings(const std::filesystem::path& folder, const Settings& s);
std::filesystem::path settings_file(const std::filesystem::path& folder);
// The settings that aren't the defaults', "section.key = value", for the log and a report: a device's
// or a screen's own name is only "(set)".
std::vector<std::string> changed_settings(const Settings& s);

}  // namespace punchout
