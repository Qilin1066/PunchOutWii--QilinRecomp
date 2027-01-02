#include "settings.hpp"
#include "qilin/host/settings_storage.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <locale>
#include <iterator>
#include <map>
#include <mutex>
#include <string_view>
#include <system_error>

#include "qilin/host/pad.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/path.hpp"
#include <set>

namespace punchout {
namespace host = qilin::host;

namespace {

constexpr const char* kControlNames[kBindingCount] = {"up", "down", "left", "right", "one",
                                                      "two", "a", "plus", "minus", "home", "mute",
                                                      "louder", "quieter", "screenshot", "frame_times", "rest", "menu", "practice", "high_one", "high_two"};
constexpr const char* kControlLabels[kBindingCount] = {
    "Up (block)", "Down (duck)", "Left (dodge)", "Right (dodge)", "1 (left punch)",
    "2 (right punch)", "A (Star Punch, OK)", "+ (pause)", "- (back)", "Home", "Sound off and on",
    "Louder", "Quieter", "A screenshot", "Frame times", "Pause without the menu", "This menu", "Practice speed on and off",
    "Up + 1 (high left punch)", "Up + 2 (high right punch)"};
constexpr const char* kColourAids[] = {"none", "red-weak", "green-weak", "blue-weak"};  // (picture.hpp's ColourAid)
struct PadName {
    const char* name;   // in the file
    const char* label;  // in the menu
    uint32_t bit;
};
constexpr PadName kPadNames[] = {
    {"Up", "Pad Up", host::kPadUp},       {"Down", "Pad Down", host::kPadDown},  {"Left", "Pad Left", host::kPadLeft},
    {"Right", "Pad Right", host::kPadRight}, {"A", "Pad A", host::kPadA},           {"B", "Pad B", host::kPadB},
    {"X", "Pad X", host::kPadX},          {"Y", "Pad Y", host::kPadY},           {"Start", "Pad Start", host::kPadStart},
    {"Back", "Pad Back", host::kPadBack}, {"Guide", "Pad Guide", host::kPadGuide},
    {"LB", "Pad LB", host::kPadLB},       {"RB", "Pad RB", host::kPadRB},        {"LT", "Pad LT", host::kPadLT},
    {"RT", "Pad RT", host::kPadRT},       {"L3", "Pad L3", host::kPadL3},        {"R3", "Pad R3", host::kPadR3},
    {"Misc", "Pad Share", host::kPadMisc},  {"P1", "Pad paddle P1", host::kPadP1}, {"P2", "Pad paddle P2", host::kPadP2},
    {"P3", "Pad paddle P3", host::kPadP3},  {"P4", "Pad paddle P4", host::kPadP4}, {"Touchpad", "Pad touchpad", host::kPadTouchpad},
};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// A list of inputs split at its commas. The comma key is written key:, (the settings menu binds it
// by its SDL name): a "key:" that a comma ends, with nothing but spaces before the next comma or
// the end, takes that comma as its name. So does "key:Keypad" (the keypad's comma is "Keypad ,").
std::vector<std::string> input_items(const std::string& value) {
    std::vector<std::string> items;
    for (size_t at = 0;;) {
        size_t comma = value.find(',', at);
        std::string item = value.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (comma != std::string::npos && (lower(trim(item)) == "key:" || lower(trim(item)) == "key:keypad")) {
            const size_t next = value.find(',', comma + 1);
            if (trim(value.substr(comma + 1, next == std::string::npos ? std::string::npos : next - comma - 1)).empty())
                item += ',', comma = next;
        }
        items.push_back(std::move(item));
        if (comma == std::string::npos) return items;
        at = comma + 1;
    }
}

// The mouse's buttons by the file's names and the menu's. The left one alone is "mouse", as ever.
struct MouseName {
    const char* name;
    const char* label;
    uint32_t bit;
};
constexpr MouseName kMouseNames[] = {{"left", "Mouse", 0},
                                     {"right", "Mouse right", host::kPadMouseRight},
                                     {"middle", "Mouse wheel pressed", host::kPadMouseMiddle},
                                     {"back", "Mouse back", host::kPadMouseBack},
                                     {"forward", "Mouse forward", host::kPadMouseForward}};

bool parse_binding(const std::string& text, Binding& b, std::string& why) {
    const std::string t = trim(text);
    const std::string l = lower(t);
    if (l == "mouse") {
        b = {Binding::kMouse, 0, {}};
        return true;
    }
    const size_t colon = t.find(':');
    if (colon == std::string::npos) {
        why = "'" + t + "' isn't an input: write pad:<button>, key:<key> or mouse";
        return false;
    }
    const std::string kind = lower(trim(t.substr(0, colon))), name = trim(t.substr(colon + 1));
    if (kind == "pad") {
        for (const PadName& p : kPadNames)
            if (lower(name) == lower(p.name)) {
                b = {Binding::kPad, p.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a pad button (Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3 Misc P1 P2 P3 P4 Touchpad)";
        return false;
    }
    if (kind == "mouse") {
        for (const MouseName& m : kMouseNames)
            if (lower(name) == m.name) {
                b = {Binding::kMouse, m.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a mouse button (left right middle back forward)";
        return false;
    }
    if (kind == "key") {
        if (name.empty()) {
            why = "key: needs a key's name";
            return false;
        }
        if (key_reserved(name)) {
            why = "key:" + name + " is kept for the program (Escape and F1 open the settings menu, F3 the frame times, F9 a capture for a report, F11 is full screen)";
            return false;
        }
        b = {Binding::kKey, 0, name};
        return true;
    }
    why = "'" + kind + "' isn't a kind of input (pad, key, mouse)";
    return false;
}

Binding pad(uint32_t bit) { return {Binding::kPad, bit, {}}; }
Binding key(const char* name) { return {Binding::kKey, 0, name}; }

const char* scaling_name(host::Scaling s) {
    switch (s) {
        case host::Scaling::integer: return "integer";
        case host::Scaling::stretch: return "stretch";
        case host::Scaling::fit: break;
    }
    return "fit";
}

const char* fsr3_name(Fsr3 f) {
    switch (f) {
        case Fsr3::native: return "native";
        case Fsr3::quality: return "quality";
        case Fsr3::balanced: return "balanced";
        case Fsr3::performance: return "performance";
        case Fsr3::off: break;
    }
    return "off";
}

}  // namespace

const char* control_name(Control c) { return kControlNames[c]; }
const char* control_label(Control c) { return kControlLabels[c]; }

const char* pad_button_name(uint32_t bit) {
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.name;
    return nullptr;
}

const char* number_pad_key(unsigned n, Control& c) {
    static constexpr std::pair<const char*, Control> kKeys[] = {
        {"Keypad 8", kCtlUp}, {"Keypad 5", kCtlDown}, {"Keypad 2", kCtlDown}, {"Keypad 4", kCtlLeft}, {"Keypad 6", kCtlRight},
        {"Keypad 7", kCtlOne}, {"Keypad 9", kCtlTwo}, {"Keypad 0", kCtlA}, {"Keypad Enter", kCtlPlus}, {"Keypad -", kCtlMinus}};
    if (n >= std::size(kKeys)) return nullptr;
    c = kKeys[n].second;
    return kKeys[n].first;
}

bool key_reserved(const std::string& name) {
    const std::string l = lower(trim(name));
    return l == "escape" || l == "f1" || l == "f3" || l == "f9" || l == "f11";
}

std::string binding_text(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse:
            for (const MouseName& m : kMouseNames)
                if (b.pad && m.bit == b.pad) return std::string("mouse:") + m.name;
            return "mouse";
        case Binding::kKey: return "key:" + b.key;
        case Binding::kPad:
            if (const char* n = pad_button_name(b.pad)) return std::string("pad:") + n;
    }
    return "?";
}

std::string binding_label(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse:
            for (const MouseName& m : kMouseNames)
                if (m.bit == b.pad) return m.label;
            return "Mouse";
        case Binding::kKey: return b.key;
        case Binding::kPad:
            for (const PadName& p : kPadNames)
                if (p.bit == b.pad) return p.label;
    }
    return "?";
}

Settings default_settings() {
    Settings s;
    s.controls[kCtlUp] = {pad(host::kPadUp), key("Up")};
    s.controls[kCtlDown] = {pad(host::kPadDown), key("Down")};
    s.controls[kCtlLeft] = {pad(host::kPadLeft), key("Left")};
    s.controls[kCtlRight] = {pad(host::kPadRight), key("Right")};
    s.controls[kCtlOne] = {pad(host::kPadB), key("Z")};
    s.controls[kCtlTwo] = {pad(host::kPadA), key("X")};
    s.controls[kCtlA] = {pad(host::kPadX), pad(host::kPadY), {Binding::kMouse, 0, {}}, key("C"), key("Space")};
    s.controls[kCtlPlus] = {pad(host::kPadStart), key("Return")};
    s.controls[kCtlMinus] = {pad(host::kPadBack), key("Backspace")};
    s.controls[kCtlHome] = {pad(host::kPadGuide), key("H")};
    s.controls[kCtlHighLeft] = {pad(host::kPadLB), key("A")};
    s.controls[kCtlHighRight] = {pad(host::kPadRB), key("S")};
    return s;
}

void default_control(Settings& s, Control c) {
    s.controls[c] = default_settings().controls[c];
    for (unsigned other = 0; other < kBindingCount; ++other)
        if (other != c)
            std::erase_if(s.controls[other], [&](const Binding& b) { return std::find(s.controls[c].begin(), s.controls[c].end(), b) != s.controls[c].end(); });
}

bool apply_pad_layout(Settings& s, PadLayout layout) {
    std::vector<uint32_t> one, two, star;
    switch (layout) {
        case PadLayout::standard: one = {host::kPadB}, two = {host::kPadA}, star = {host::kPadX, host::kPadY}; break;
        case PadLayout::shoulders:
            one = {host::kPadLB, host::kPadLT}, two = {host::kPadRB, host::kPadRT}, star = {host::kPadA, host::kPadB, host::kPadX, host::kPadY};
            break;
        case PadLayout::sides: one = {host::kPadX}, two = {host::kPadB}, star = {host::kPadA, host::kPadY}; break;
        default: return false;
    }
    // The pad buttons the layout gives out leave whatever control had them (one input, one control),
    // and the three controls' own pad buttons go; their keys and the mouse stay as they were.
    std::vector<uint32_t> all = one;
    all.insert(all.end(), two.begin(), two.end());
    all.insert(all.end(), star.begin(), star.end());
    for (unsigned c = 0; c < kBindingCount; ++c)
        std::erase_if(s.controls[c], [&](const Binding& b) {
            if (b.kind != Binding::kPad) return false;
            if (c == kCtlOne || c == kCtlTwo || c == kCtlA) return true;
            return std::find(all.begin(), all.end(), b.pad) != all.end();
        });
    const auto give = [&](Control c, const std::vector<uint32_t>& pads) {
        std::vector<Binding> list;
        for (uint32_t p : pads) list.push_back(pad(p));
        list.insert(list.end(), s.controls[c].begin(), s.controls[c].end());
        s.controls[c] = std::move(list);
    };
    give(kCtlOne, one), give(kCtlTwo, two), give(kCtlA, star);
    return true;
}

void least_delay(Settings& s) {
    s.vsync = false;
    s.low_latency = true;  // (for when vsync is put back)
    s.late_read = true;
    s.sound_latency_ms = std::min(s.sound_latency_ms, 20u);  // (a device that can't be fed so closely is given more: audio.hpp)
    s.frame_rate = FrameRate::original;
    s.fsr3_frame_generation = false;
}

void plain_colours(Settings& s) {
    const Settings d;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid, s.colour_aid_strength = d.colour_aid_strength;
}
bool own_colours(const Settings& s) {
    return s.brightness != 100 || s.contrast != 100 || s.gamma != 100 || s.saturation != 100 || s.colour_aid != host::ColourAid::none;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        if (s.scaling == host::Scaling::stretch) s.scaling = host::Scaling::fit;
        s.anisotropy = 1;
        s.smaa = false;
        s.fsr = false;
        s.smooth = false;
        const auto aid = s.colour_aid;  // (kept: who needs it can't compare without)
        const auto strength = s.colour_aid_strength;
        plain_colours(s);
        s.colour_aid = aid, s.colour_aid_strength = strength;
        s.look = qilin::host::Look::plain;
        s.scale = 1;
        s.msaa = 1;
        s.fsr3 = Fsr3::off;
        s.fsr3_frame_generation = false;
        s.true_color = false;
        s.lod_bias = 0;
        s.frame_rate = FrameRate::original;
        s.texture_load = false;
        s.aspect_w = 0;
        s.aspect_h = 0;
        s.aspect_auto = false;
        s.hud_placement = Settings{}.hud_placement;
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.scaling = enhanced->scaling;
    s.anisotropy = enhanced->anisotropy;
    s.smaa = enhanced->smaa;
    s.fsr = enhanced->fsr;
    s.smooth = enhanced->smooth;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast, s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
    s.look = enhanced->look;
    s.scale = enhanced->scale;
    s.msaa = enhanced->msaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_frame_generation = enhanced->fsr3_frame_generation;
    s.true_color = enhanced->true_color;
    s.lod_bias = enhanced->lod_bias;
    s.frame_rate = enhanced->frame_rate;
    s.texture_load = enhanced->texture_load;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.aspect_auto = enhanced->aspect_auto;
    s.hud_placement = enhanced->hud_placement;
}

// Expand preset keys from older settings files (and the menu's preset buttons: apply_preset).
static bool read_legacy_preset(Settings& s, const std::string& name) {
    if (name == "original" || name == "low-end") {  // the console's picture: 1x, its filtering (a Pi 4 does exactly this)
        // No SMAA (a full-screen pass of three, each reading the picture again) and no FSR (two more).
        s.scale = 1, s.anisotropy = 1, s.msaa = 1, s.smaa = false, s.fsr = false;
        s.true_color = name == "low-end";  // original: the console's 18-bit colour and its dither; low-end: 24 bits (no cost)
    } else if (name == "desktop") {  // a desktop GPU: 3x (1920x1584 frame buffer), 16x anisotropic, 4x MSAA
        s.scale = 0, s.anisotropy = 16, s.msaa = 4;  // scale: auto (the screen's height); vsync stays as the player has it
        s.true_color = true;
    } else {
        return false;
    }
    return true;
}

bool apply_preset(Settings& s, const std::string& name) {
    if (!read_legacy_preset(s, name)) return false;
    if (name != "desktop") {  // (pictures between the game's frames or FSR 3 chosen before went on as extra work for a slow machine)
        s.aspect_w = s.aspect_h = 0, s.aspect_auto = false;
        s.frame_rate = FrameRate::original;
        s.fsr3 = Fsr3::off, s.fsr3_frame_generation = false;
        s.lod_bias = 0;
    }
    return true;
}

host::Picture picture_of(const Settings& s) {
    host::Picture p;
    p.scaling = s.scaling;
    p.smooth = s.smooth;
    p.smaa = s.smaa;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.look = s.look;
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.brightness = uint8_t(s.brightness), p.contrast = uint8_t(s.contrast), p.gamma = uint8_t(s.gamma), p.saturation = uint8_t(s.saturation);
    p.colour_aid = s.colour_aid, p.colour_aid_strength = uint8_t(s.colour_aid_strength);
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    p.match_refresh = s.match_refresh;
    p.variable_refresh = s.variable_refresh;
    return p;
}

float console_aspect(const Settings& s) { return s.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f; }

float aspect_ratio(const Settings& s, float screen) { return aspect_ratio(s, screen, console_aspect(s)); }

float aspect_ratio(const Settings& s, float screen, float console) {
    if (!(console > 0.0f)) console = console_aspect(s);
    const float wanted = s.aspect_auto ? screen : s.aspect_w && s.aspect_h ? float(s.aspect_w) / float(s.aspect_h) : console;
    return wanted > console ? (wanted < 4.0f ? wanted : 4.0f) : console;
}

namespace {

// The HUD's places, in Hud's order.
constexpr const char* kHuds[] = {"edges", "middle", "stretched"};
// A LOD bias in quarters as the file writes it: "0", "-0.5", "1.25".
std::string lod_text(int quarters) {
    char text[16];
    std::snprintf(text, sizeof text, "%g", quarters / 4.0);
    return text;
}
// The frame rates, in FrameRate's order.
constexpr const char* kFrameRates[] = {"original", "display", "unlimited"};  // (custom: its number)

// Every line; a bad one stops it, or with keep_going is said and skipped (the rest still read).
// The file as an editor may have saved it, as UTF-8 with \n line ends: UTF-16 with its byte order
// mark (Notepad's "Unicode", either order) and line ends of a lone CR (old Mac editors) read as the
// same settings. Before, each was one unreadable line or NULs: the whole file was set aside as
// .bad and every setting went back to its default.
std::string plain_text(const std::string& raw) {
    std::string text;
    const bool le = raw.starts_with("\xFF\xFE"), be = raw.starts_with("\xFE\xFF");
    if (le || be) {
        const auto unit = [&](size_t at) {
            const auto a = static_cast<unsigned char>(raw[at]), b = static_cast<unsigned char>(raw[at + 1]);
            return static_cast<char32_t>(le ? (b << 8 | a) : (a << 8 | b));
        };
        for (size_t at = 2; at + 1 < raw.size(); at += 2) {
            char32_t c = unit(at);
            if (c >= 0xD800 && c <= 0xDBFF && at + 3 < raw.size() && unit(at + 2) >= 0xDC00 && unit(at + 2) <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (unit(at + 2) - 0xDC00);
                at += 2;
            } else if (c >= 0xD800 && c <= 0xDFFF) {
                c = 0xFFFD;
            }
            if (c < 0x80) {
                text += static_cast<char>(c);
            } else if (c < 0x800) {
                text += static_cast<char>(0xC0 | c >> 6), text += static_cast<char>(0x80 | (c & 0x3F));
            } else if (c < 0x10000) {
                text += static_cast<char>(0xE0 | c >> 12), text += static_cast<char>(0x80 | (c >> 6 & 0x3F)), text += static_cast<char>(0x80 | (c & 0x3F));
            } else {
                text += static_cast<char>(0xF0 | c >> 18), text += static_cast<char>(0x80 | (c >> 12 & 0x3F));
                text += static_cast<char>(0x80 | (c >> 6 & 0x3F)), text += static_cast<char>(0x80 | (c & 0x3F));
            }
        }
    } else {
        text = raw;
    }
    for (size_t at = 0; at < text.size(); ++at)
        if (text[at] == '\r' && (at + 1 == text.size() || text[at + 1] != '\n')) text[at] = '\n';
    return text;
}

bool parse_lines(const std::string& raw, Settings& out, std::vector<std::string>& errors, bool legacy, bool keep_going) {
    Settings s = default_settings();
    std::istringstream in(plain_text(raw));
    std::string line, section;
    std::set<std::string> seen;
    for (int n = 1; std::getline(in, line); ++n) {
        if (section == "?" && !trim(line).starts_with('[')) continue;
        auto new_key = seen.end();
      const auto one = [&]() -> bool {
        const auto fail = [&](const std::string& why) {
            errors.push_back("line " + std::to_string(n) + ": " + why);
            return false;
        };
        if (line.find('\0') != std::string::npos) return fail("a setting contains a NUL character");
        if (n == 1 && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        // A # starts a comment, except inside a value written in double quotes (a display or a
        // graphics device can be called "Monitor #2"); there, "" is a quote.
        std::string value;
        if (const size_t hash = line.find('#'), eq = line.find('='); eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
            const std::string rest = trim(line.substr(eq + 1));
            if (!rest.empty() && rest.front() == '"') {
                size_t at = 1;
                for (;; ++at) {
                    if (at >= rest.size()) return fail("a value that opens with a quote needs its closing quote");
                    if (rest[at] != '"') value += rest[at];
                    else if (at + 1 < rest.size() && rest[at + 1] == '"') value += '"', ++at;
                    else break;
                }
                const std::string after = trim(rest.substr(at + 1));
                if (!after.empty() && after.front() != '#') return fail("unexpected text after the closing quote");
            } else {
                value = trim(rest.substr(0, rest.find('#')));
            }
            line.erase(eq + 1);
        } else if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == '[') {
            if (line.back() != ']') return fail("a section is written [name]");
            section = lower(trim(line.substr(1, line.size() - 2)));
            if (section != "display" && section != "controls" && section != "console" && !(legacy && section == "video"))
                return fail("there's no section [" + section + "] (display, controls, console)");
            return true;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected name = value");
        const std::string name = lower(trim(line.substr(0, eq)));
        if (section.empty()) return fail("'" + name + "' comes before any [section]");
        const auto [key, inserted] = seen.insert(section + "." + name);
        if (!inserted) return fail("'" + name + "' is set twice");
        new_key = key;
        const std::string v = lower(value);
        bool ok = true;
        const auto boolean = [&](bool& to) {
            if (v == "true") to = true;
            else if (v == "false") to = false;
            else ok = false;
            return ok ? true : fail(name + " is true or false");
        };
        const auto number = [&](unsigned& to, unsigned lo, unsigned hi) {
            unsigned x = 0;
            ok = !v.empty() && v.size() <= 4;
            for (char ch : v) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x < lo || x > hi) return fail(name + " is a whole number from " + std::to_string(lo) + " to " + std::to_string(hi));
            to = x;
            return true;
        };
        if (section == "video") {  // v0.17.0's
            if (name != "scale") return fail("[video] has no '" + name + "' (scale)");
            if (!number(s.scale, 1, 8)) return false;
            return true;
        }
        if (section == "display") {
            if (name == "preset") {
                if (!read_legacy_preset(s, v)) return fail("the presets are original, low-end and desktop");
            } else if (name == "fullscreen") {
                if (!boolean(s.fullscreen)) return false;
            } else if (name == "monitor") {
                s.monitor = value;
            } else if (name == "aspect") {
                if (v == "console") {
                    s.aspect_w = s.aspect_h = 0, s.aspect_auto = false;
                } else if (v == "auto") {
                    s.aspect_w = s.aspect_h = 0, s.aspect_auto = true;
                } else {
                    // W:H, whole numbers of up to four digits; from 4:3 to 4:1 (as Mario Kart's).
                    const size_t colon = v.find(':');
                    unsigned w = 0, h = 0;
                    bool good = colon != std::string::npos && colon >= 1 && colon <= 4 && v.size() >= colon + 2 && v.size() <= colon + 5;
                    for (size_t i = 0; good && i < v.size(); ++i) {
                        if (i == colon) continue;
                        good = std::isdigit(static_cast<unsigned char>(v[i])) != 0;
                        unsigned& part = i < colon ? w : h;
                        if (good) part = part * 10 + unsigned(v[i] - '0');
                    }
                    if (!good || w == 0 || h == 0 || w * 3 < h * 4 || w > h * 4)
                        return fail("aspect is console, auto or width:height, from 4:3 to 4:1 (16:9, 21:9, 32:9)");
                    if (w * 27 == h * 64 || w * 18 == h * 43) w = 21, h = 9;  // (what 21:9 was written as before)
                    s.aspect_w = w, s.aspect_h = h, s.aspect_auto = false;
                }
            } else if (name == "hud_placement") {
                if (v == "original") s.hud_placement = HudPlacement::original;
                else if (v == "custom") s.hud_placement = HudPlacement::custom;
                else return fail("hud_placement is original or custom");
            } else if (name == "hud_inset_x") {
                if (!number(s.hud_inset_x, 0, 25)) return false;
            } else if (name == "hud_inset_y") {
                if (!number(s.hud_inset_y, 0, 25)) return false;
            } else if (name == "hud") {
                unsigned pick = 0;
                while (pick < 3 && v != kHuds[pick]) ++pick;
                if (pick == 3) return fail("hud is edges, middle or stretched");
                s.hud = Hud(pick);
            } else if (name == "scaling") {
                if (v == "integer") s.scaling = host::Scaling::integer;
                else if (v == "fit") s.scaling = host::Scaling::fit;
                else if (v == "stretch") s.scaling = host::Scaling::stretch;
                else return fail("scaling is integer, fit or stretch");
            } else if (name == "smooth") {
                if (!boolean(s.smooth)) return false;
            } else if (name == "smaa") {
                if (!boolean(s.smaa)) return false;
            } else if (name == "fsr") {
                if (!boolean(s.fsr)) return false;
            } else if (name == "sharpness") {
                if (!number(s.sharpness, 0, 100)) return false;
            } else if (name == "look") {
                if (v == "plain") s.look = host::Look::plain;
                else if (v == "crt") s.look = host::Look::crt;
                else return fail("look is plain or crt");
            } else if (name == "scanlines") {
                if (!number(s.scanlines, 0, 100)) return false;
            } else if (name == "mask") {
                if (!number(s.mask, 0, 100)) return false;
            } else if (name == "brightness") {
                if (!number(s.brightness, 50, 150)) return false;
            } else if (name == "contrast") {
                if (!number(s.contrast, 50, 150)) return false;
            } else if (name == "gamma") {
                if (!number(s.gamma, 50, 200)) return false;
            } else if (name == "saturation") {
                if (!number(s.saturation, 0, 200)) return false;
            } else if (name == "colour_aid") {
                size_t i = 0;
                while (i < std::size(kColourAids) && v != kColourAids[i]) ++i;
                if (i == std::size(kColourAids)) return fail("colour_aid is none, red-weak, green-weak or blue-weak");
                s.colour_aid = host::ColourAid(i);
            } else if (name == "colour_aid_strength") {
                if (!number(s.colour_aid_strength, 0, 100)) return false;
            } else if (name == "internal_scale") {
                if (v == "auto" || v == "0") s.scale = 0;  // auto
                else if (!number(s.scale, 1, 8)) return false;
            } else if (name == "anisotropy") {
                unsigned level = 0;  // (stored only once it is a power of two: a rejected value leaves nothing behind)
                if (!number(level, 1, 16)) return false;
                if (level & (level - 1)) return fail("anisotropy is 1, 2, 4, 8 or 16");
                s.anisotropy = level;
            } else if (name == "msaa") {
                unsigned m = 1;  // (kept only once it has passed, as anisotropy)
                if (v != "off") {
                    const size_t said = errors.size();
                    const bool whole = number(m, 1, 8);
                    errors.resize(said);  // (number's own words: this setting has its own)
                    if (!whole || (m & (m - 1))) return fail("msaa is off, 2, 4 or 8");
                }
                s.msaa = m;
            } else if (name == "fsr3") {
                if (v == "off") s.fsr3 = Fsr3::off;
                else if (v == "native") s.fsr3 = Fsr3::native;
                else if (v == "quality") s.fsr3 = Fsr3::quality;
                else if (v == "balanced") s.fsr3 = Fsr3::balanced;
                else if (v == "performance") s.fsr3 = Fsr3::performance;
                else return fail("fsr3 is off, native, quality, balanced or performance");
            } else if (name == "fsr3_frame_generation") {
                if (!boolean(s.fsr3_frame_generation)) return false;
            } else if (name == "texture_lod_bias") {
                // A decimal in quarters, -2 to +2: "-0.5", "1", "0.25" (as Billy Hatcher's).
                std::istringstream input(v);
                input.imbue(std::locale::classic());
                double bias = 0;
                const bool parsed = static_cast<bool>(input >> bias) && input.peek() == std::char_traits<char>::eof();
                const double q = bias * 4.0;
                if (!parsed || !(q >= -8.0 && q <= 8.0) || q != std::floor(q))
                    return fail("texture_lod_bias is -2 to 2, in quarters (-0.5, 0, 0.25, 1)");
                s.lod_bias = int(q);
            } else if (name == "true_color") {
                if (!boolean(s.true_color)) return false;
            } else if (name == "vsync") {
                if (!boolean(s.vsync)) return false;
            } else if (name == "keep_speed") {
                if (!boolean(s.keep_speed)) return false;
            } else if (name == "late_read") {
                if (!boolean(s.late_read)) return false;
            } else if (name == "low_latency") {
                if (!boolean(s.low_latency)) return false;
            } else if (name == "frame_rate") {
                unsigned pick = 0;
                while (pick < 3 && v != kFrameRates[pick]) ++pick;
                if (pick < 3) {
                    s.frame_rate = FrameRate(pick);
                } else {
                    unsigned hz = 0;
                    const auto [end, bad] = std::from_chars(v.data(), v.data() + v.size(), hz);
                    if (bad != std::errc{} || end != v.data() + v.size() || hz < kFrameRateLeast || hz > kFrameRateMost)
                        return fail("frame_rate is original, display, unlimited or a number of pictures a second from " +
                                    std::to_string(kFrameRateLeast) + " to " + std::to_string(kFrameRateMost));
                    s.frame_rate = FrameRate::custom, s.frame_rate_hz = hz;
                }
            } else if (name == "menu_language") {
                bool known = v == "system";
                if (known) s.menu_language = 0;
                for (unsigned i = 0; i < std::size(kMenuLanguages); ++i)
                    if (v == kMenuLanguages[i]) s.menu_language = i + 1, known = true;
                if (!known) return fail("menu_language is system, english, german, french, spanish or italian");
            } else if (name == "menu_size") {
                if (!number(s.menu_size, kMenuSizeLeast, kMenuSizeMost)) return false;
            } else if (name == "gpu") {
                s.gpu = value;
            } else if (name == "input_display") {
                if (!boolean(s.input_display)) return false;
            } else if (name == "performance_overlay") {
                if (!boolean(s.performance_overlay)) return false;
            } else if (name == "match_refresh") {
                if (!boolean(s.match_refresh)) return false;
            } else if (name == "variable_refresh") {
                if (!boolean(s.variable_refresh)) return false;
            } else if (name == "texture_dump") {
                if (!boolean(s.texture_dump)) return false;
            } else if (name == "texture_load") {
                if (!boolean(s.texture_load)) return false;
            } else if (name == "texture_dump_mips") {
                if (!boolean(s.texture_dump_mips)) return false;
            } else if (name == "texture_preload") {
                if (!boolean(s.texture_preload)) return false;
            } else if (name == "window_width" || name == "window_height") {
                unsigned& to = name == "window_width" ? s.window_width : s.window_height;
                unsigned x = 0;
                if (v != "0" && !number(x, 320, 9999)) return false;
                to = x;
            } else if (name == "window_x" || name == "window_y") {
                int& to = name == "window_x" ? s.window_x : s.window_y;
                if (v == "center") {
                    to = kWindowCentered;
                } else {
                    // A whole number, maybe negative (a display left of or above the main one).
                    const bool negative = !v.empty() && v.front() == '-';
                    const std::string digits = negative ? v.substr(1) : v;
                    bool good = !digits.empty() && digits.size() <= 5;
                    int x = 0;
                    for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + (ch - '0');
                    if (!good || x > 32767) return fail(name + " is center or a whole number from -32767 to 32767");
                    to = negative ? -x : x;
                }
            } else if (name == "window_maximized") {
                if (!boolean(s.window_maximized)) return false;
            } else if (name == "pause_unfocused") {
                if (!boolean(s.pause_unfocused)) return false;
            } else if (name == "hide_cursor") {
                if (v == "idle") s.hide_cursor = HideCursor::idle;
                else if (v == "always") s.hide_cursor = HideCursor::always;
                else if (v == "never") s.hide_cursor = HideCursor::never;
                else return fail("hide_cursor is idle, always or never");
            } else {
                return fail("[display] has no '" + name +
                            "' (fullscreen monitor aspect hud hud_placement hud_inset_x hud_inset_y scaling smooth smaa fsr sharpness look scanlines mask brightness contrast gamma saturation colour_aid colour_aid_strength internal_scale anisotropy msaa fsr3 fsr3_frame_generation texture_lod_bias true_color vsync low_latency late_read keep_speed frame_rate menu_size menu_language gpu "
                            "performance_overlay input_display match_refresh variable_refresh texture_dump texture_load texture_dump_mips texture_preload window_width "
                            "window_height window_x window_y window_maximized pause_unfocused hide_cursor)");
            }
            return true;
        }
        if (section == "console") {
            if (name == "language") {
                if (!number(s.language, 1, 5)) {
                    errors.pop_back();  // (number's own sentence: this one says what the numbers are)
                    return fail("language is 1 (English), 2 (German), 3 (French), 4 (Spanish) or 5 (Italian)");
                }
            } else if (name == "widescreen") {
                if (!boolean(s.widescreen)) return false;
            } else if (name == "sound") {
                if (v == "mono") s.sound = 0;
                else if (v == "stereo") s.sound = 1;
                else return fail("sound is mono or stereo");
            } else {
                return fail("[console] has no '" + name + "' (language widescreen sound)");
            }
            return true;
        }
        // [controls]
        if (name == "controller1") { s.controller1 = value; return true; }
        if (name == "controller2") { s.controller2 = value; return true; }
        if (name == "stick_threshold") { if (!number(s.stick_threshold, 5, 95)) return false; return true; }
        if (name == "trigger_threshold") { if (!number(s.trigger_threshold, 5, 95)) return false; return true; }
        if (name == "pointer_deadzone") { if (!number(s.pointer_deadzone, 0, 95)) return false; return true; }
        if (name == "rumble_strength") { if (!number(s.rumble_strength, 0, 100)) return false; return true; }
        if (name == "volume") { if (!number(s.volume, 0, 100)) return false; return true; }
        if (name == "phone_rumble") return boolean(s.phone_rumble);
        if (name == "muted") return boolean(s.muted);
        if (name == "mono") return boolean(s.mono);
        if (name == "night_mode") return boolean(s.night_mode);
        if (name == "balance") {
            const bool left = v.starts_with('-');
            const std::string size = left ? v.substr(1) : v;
            unsigned x = 0;
            ok = !size.empty() && size.size() <= 3;
            for (char ch : size) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x > 100) return fail("balance is a whole number from -100 (left only) to 100 (right only)");
            s.balance = left ? 100 - x : 100 + x;
            return true;
        }
        if (name == "mute_unfocused") { if (!boolean(s.mute_unfocused)) return false; return true; }
        if (name == "pause_on_disconnect") { if (!boolean(s.pause_on_disconnect)) return false; return true; }
        if (name == "practice_speed") { if (!number(s.practice_speed, 50, 95)) return false; return true; }
        if (name == "count_down") { if (!number(s.count_down, 0, 5)) return false; return true; }
        if (name == "pause_asleep") { if (!boolean(s.pause_asleep)) return false; return true; }
        if (name == "stick_one_way") { if (!boolean(s.stick_one_way)) return false; return true; }
        if (name == "stick_as_cross") { if (!boolean(s.stick_as_cross)) return false; return true; }
        if (name == "nunchuk") { if (!boolean(s.nunchuk)) return false; return true; }
        if (name == "balance_board") { if (!boolean(s.balance_board)) return false; return true; }
        if (name == "pointer_speed") { if (!number(s.pointer_speed, 25, 400)) return false; return true; }
        if (name == "sound_device") { s.sound_device = value; return true; }
        if (name == "sound_latency") {
            if (!number(s.sound_latency_ms, qilin::host::AudioOut::kLeastLatencyMs, qilin::host::AudioOut::kMostLatencyMs)) return false;
            return true;
        }
        if (name == "rumble") {
            if (!boolean(s.rumble)) return false;
            return true;
        }
        if (name == "speaker") {
            if (!boolean(s.speaker)) return false;
            return true;
        }
        if (name == "second_player") {
            if (v == "off") s.second_player = 0;
            else if (v == "second controller") s.second_player = 1;
            else if (v == "first controller") s.second_player = 2;
            else if (v == "number pad") s.second_player = 3;
            else return fail("second_player is off, second controller, first controller or number pad");
            return true;
        }
        unsigned c = 0;
        while (c < kBindingCount && name != kControlNames[c]) ++c;
        if (c == kBindingCount)
            return fail("'" + name + "' isn't a Wii Remote button (up down left right one two a plus minus home), mute or a [controls] setting "
                        "(controller1 controller2 stick_threshold trigger_threshold pointer_deadzone rumble_strength volume muted mono balance night_mode "
                        "mute_unfocused pause_on_disconnect count_down practice_speed pause_asleep stick_as_cross stick_one_way nunchuk balance_board pointer_speed sound_device sound_latency rumble phone_rumble speaker second_player)");
        std::vector<Binding> list;  // (built aside and moved in whole: a bad item leaves the control as it was)
        for (std::string item : input_items(value)) {
            if (trim(item).empty()) continue;
            if (legacy && lower(trim(item)) == "key:escape") item = "key:H";  // Escape opens the menu now
            Binding b;
            std::string why;
            if (!parse_binding(item, b, why)) return fail(why);
            list.push_back(b);
        }
        s.controls[c] = std::move(list);
        return true;
      };
        if (!one()) {
            if (!keep_going) return false;
            if (new_key != seen.end()) seen.erase(new_key);  // a failed value does not block a valid later line
            // (A section that isn't one: what follows it belongs to none, until the next.)
            if (trim(line).starts_with('[')) section = "?";
        }
    }
    // A file from before a control: its own inputs are its default's, but for those the file gives to others.
    for (const Control c : {kCtlHighLeft, kCtlHighRight}) {
        if (seen.contains(std::string("controls.") + kControlNames[c])) continue;
        std::erase_if(s.controls[c], [&](const Binding& b) {
            for (unsigned other = 0; other < kBindingCount; ++other)
                if (other != c && std::find(s.controls[other].begin(), s.controls[other].end(), b) != s.controls[other].end()) return true;
            return false;
        });
    }
    if (!s.controller1.empty() && s.controller1 == s.controller2) {
        errors.push_back("player one and player two cannot use the same explicit controller");
        if (!keep_going) return false;
        s.controller2.clear();  // (the second: automatic)
    }
    out = std::move(s);
    return errors.empty();
}

}  // namespace

bool parse_settings(const std::string& text, Settings& out, std::string& error, bool legacy) {
    std::vector<std::string> errors;
    Settings s;
    if (!parse_lines(text, s, errors, legacy, false)) {
        error = errors.empty() ? std::string("unreadable") : errors.front();
        return false;
    }
    error.clear();
    out = std::move(s);
    return true;
}

Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors, bool legacy) {
    errors.clear();
    Settings s;
    parse_lines(text, s, errors, legacy, true);
    return s;
}


std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    const auto b = [](bool v) { return v ? "true" : "false"; };
    // A value as the file holds it: in quotes where it has a # (else a comment), opens with a
    // quote, or begins or ends with white space (a tab too), which reading would trim. A line
    // break can't be kept in a line: a name with one (from a driver) is written with spaces.
    const auto q = [](std::string v) {
        std::replace_if(v.begin(), v.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        const auto space = [](char ch) { return std::isspace(static_cast<unsigned char>(ch)) != 0; };
        if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !space(v.front()) && !space(v.back())))) return v;
        std::string out = "\"";
        for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return out + "\"";
    };
    std::string t =
        "# Punch-Out!! QilinRecomp settings. The settings menu (F1 or Esc in the game) changes these and saves\n"
        "# them here; any text editor works too. Delete the file to get the defaults back.\n"
        "# Each line is name = value; # starts a comment. A value with a # in it is written in double\n"
        "# quotes (monitor = \"Monitor #2\"), and a quote inside those twice.\n"
        "\n"
        "[display]\n"
        "# Borderless full screen (F11 or Alt+Enter switch it), and on which display (its name; empty: the main one).\n"
        "fullscreen = " + std::string(b(s.fullscreen)) + "\n"
        "monitor = " + q(s.monitor) + "\n"
        "# The picture's shape: console (the Wii's own: 16:9, or 4:3 with [console] widescreen off), auto\n"
        "# (the screen's), or width:height from 4:3 to 4:1 (21:9, 32:9). Wider than the console's shows more\n"
        "# at the sides in a fight (menus and movies keep the console's shape); the game still decides what\n"
        "# it draws by the console's, so something at the far sides may be missing. hud: where the game's HUD\n"
        "# goes on a wider picture: edges, middle (where the console's picture would be) or stretched.\n"
        "aspect = " + (s.aspect_auto ? std::string("auto") : s.aspect_w && s.aspect_h ? std::to_string(s.aspect_w) + ":" + std::to_string(s.aspect_h) : std::string("console")) + "\n"
        "hud = " + kHuds[unsigned(s.hud)] + "\n"
        "# hud_placement: original (where the game puts it) or custom: the HUD's corners moved in from the\n"
        "# screen's edges by hud_inset_x and hud_inset_y, percent of its width and height (0 to 25). Parts at\n"
        "# the sides move in, those also at the top or bottom down or up; the middle stays.\n"
        "hud_placement = " + (s.hud_placement == HudPlacement::custom ? "custom" : "original") + "\n"
        "hud_inset_x = " + std::to_string(s.hud_inset_x) + "\n"
        "hud_inset_y = " + std::to_string(s.hud_inset_y) + "\n"
        "# The picture's size: integer (whole multiples of the console's, the sharpest), fit (the largest that\n"
        "# keeps its shape) or stretch (the whole window). smooth: filtered; false: nearest pixel.\n"
        "scaling = " + scaling_name(s.scaling) + "\n"
        "smooth = " + b(s.smooth) + "\n"
        "# smaa: SMAA anti-aliasing (smooths jagged edges). fsr: AMD FSR 1 upscaling where the picture is shown\n"
        "# larger than it's drawn (not at whole multiples), with its sharpening, 0 to 100.\n"
        "smaa = " + b(s.smaa) + "\n"
        "fsr = " + b(s.fsr) + "\n"
        "sharpness = " + std::to_string(s.sharpness) + "\n"
        "# Its look: plain, or crt (a CRT television: raster lines and phosphor stripes). For crt, how dark the\n"
        "# gaps between lines are and how strong the stripes, 0 to 100.\n"
        "look = " + (s.look == host::Look::crt ? "crt" : "plain") + "\n"
        "scanlines = " + std::to_string(s.scanlines) + "\n"
        "mask = " + std::to_string(s.mask) + "\n"
        "# The picture's colours in percent, 100 as the game draws them: brightness and contrast 50-150, gamma\n"
        "# 50-200 (above 100: lighter dark parts), saturation 0-200.\n"
        "brightness = " + std::to_string(s.brightness) + "\n"
        "contrast = " + std::to_string(s.contrast) + "\n"
        "gamma = " + std::to_string(s.gamma) + "\n"
        "saturation = " + std::to_string(s.saturation) + "\n"
        "# Colours that are hard to tell apart moved further apart: none, red-weak, green-weak or blue-weak, and\n"
        "# how strongly (0-100).\n"
        "colour_aid = " + std::string(kColourAids[size_t(s.colour_aid)]) + "\n"
        "colour_aid_strength = " + std::to_string(s.colour_aid_strength) + "\n"
        "# The game's resolution, as a multiple of the Wii's 640x528: 1 to 8, or auto (the smallest that fills\n"
        "# the screen line for line). Higher is sharper and needs a faster GPU: the GPU's work grows with the\n"
        "# square (8x is 64 times 1x's pixels). PUNCHOUT_SCALE in the environment overrides it.\n"
        "internal_scale = " + (s.scale ? std::to_string(s.scale) : std::string("auto")) + "\n"
        "# Texture filtering at an angle: 1 (the console's), 2, 4, 8 or 16.\n"
        "anisotropy = " + std::to_string(s.anisotropy) + "\n"
        "# Multisample anti-aliasing: off (the console's), 2, 4 or 8 samples a pixel, at most what the GPU has.\n"
        "# It smooths polygons' edges, for GPU time and memory (more at a high internal_scale).\n"
        "msaa = " + (s.msaa > 1 ? std::to_string(s.msaa) : std::string("off")) + "\n"
        "# AMD FSR 3 in its place: off; native (the 3D scene smoothed over frames); or quality, balanced or\n"
        "# performance (the scene drawn 1.5, 1.7 or 2 times smaller and made whole). Only where internal_scale\n"
        "# is at least 2 (native), 3 (quality) or 4 (balanced, performance); below that msaa is used.\n"
        "# fsr3_frame_generation: with frame_rate display or unlimited, FSR 3's frames made halfway between\n"
        "# the game's are the pictures between them.\n"
        "fsr3 = " + fsr3_name(s.fsr3) + "\n"
        "fsr3_frame_generation = " + b(s.fsr3_frame_generation) + "\n"
        "# Texture LOD bias, added to each mipmapped texture's own: -2 to 2 in quarters (0, the game's; below 0,\n"
        "# sharper in the distance and maybe shimmering; above, blurrier).\n"
        "texture_lod_bias = " + lod_text(s.lod_bias) + "\n"
        "# Colour depth: true, 24-bit colour (smooth gradients); false, the console's 18 bits with its dither\n"
        "# pattern, as on a Wii (the game draws fights that way).\n"
        "true_color = " + b(s.true_color) + "\n"
        "# vsync: true, no tearing; false, the lowest latency. low_latency: each picture as soon as it is done, and with vsync at most one frame\n"
        "# waiting for the display.\n"
        "vsync = " + b(s.vsync) + "\n"
        "low_latency = " + b(s.low_latency) + "\n"
        "# late_read: each frame's spare time passes before the game reads the controls, not after, so a punch is on\n"
        "# the screen sooner, and the game goes by the picture's own rate. false: as on the console.\n"
        "late_read = " + b(s.late_read) + "\n"
        "# keep_speed: where the graphics card can't draw all of the game's 60 pictures a second, some are left\n"
        "# out and the game keeps its speed. false: every picture is drawn and the game slows down.\n"
        "keep_speed = " + b(s.keep_speed) + "\n"
        "# Pictures a second: original (the game's own 60, each shown as it comes), display (pictures drawn\n"
        "# between the game's frames, one for each refresh of a faster display), unlimited (as fast as they\n"
        "# draw, without vsync) or a number of your own, 61-1000 (with vsync no more than the display's). All\n"
        "# but original show the game one frame (17 ms) later, and moving things between its frames may not all\n"
        "# be placed right: see docs/enhancements.md.\n"
        "frame_rate = " + (s.frame_rate == FrameRate::custom ? std::to_string(s.frame_rate_hz) : std::string(kFrameRates[unsigned(s.frame_rate)])) + "\n"
        "# The menu's own size, 75-200 percent.\n"
        "menu_size = " + std::to_string(s.menu_size) + "\n"
        "# The menu's own language: system, english, german, french, spanish or italian.\n"
        "menu_language = " + std::string(s.menu_language >= 1 && s.menu_language <= std::size(kMenuLanguages) ? kMenuLanguages[s.menu_language - 1] : "system") + "\n"
        "# The graphics device, by name (empty: the best one).\n"
        "gpu = " + q(s.gpu) + "\n"
        "# Frame rate, 1% and 0.1% lows and recent frame times in a corner (F3 switches it).\n"
        "performance_overlay = " + b(s.performance_overlay) + "\n"
        "# The Wii Remote's buttons over the picture, lit as they are held.\n"
        "input_display = " + b(s.input_display) + "\n"
        "# Fullscreen on a display whose refresh isn't a multiple of 60 Hz (75, 144, 165 Hz): switch to the\n"
        "# highest refresh at the same resolution that is (120 Hz on a 144 Hz monitor), so frames are even.\n"
        "match_refresh = " + b(s.match_refresh) + "\n"
        "# A G-Sync, FreeSync or VRR display with it on in its driver: no switch and no locking to the\n"
        "# refresh; the display follows the game's 60 frames a second.\n"
        "variable_refresh = " + b(s.variable_refresh) + "\n"
        "# Texture packs. texture_dump: save each texture the game draws, once, as a PNG file in textures/dump\n"
        "# in this folder (named <hash>_<format>_<width>x<height>.png). texture_load: draw each PNG file so\n"
        "# named in textures/load (or a folder inside it) in that texture's place, at any size. An empty\n"
        "# textures/load costs nothing.\n"
        "texture_dump = " + b(s.texture_dump) + "\n"
        "texture_load = " + b(s.texture_load) + "\n"
        "# texture_dump_mips: with texture_dump, each mip level the game has after the first as well\n"
        "# (<name>_mip1.png ...); a pack's own levels so named are drawn in place of made ones.\n"
        "texture_dump_mips = " + b(s.texture_dump_mips) + "\n"
        "# texture_preload: read every replacement at the start (and at a Reload), so none comes a frame or\n"
        "# two after its texture; for a large pack this takes memory and start-up time.\n"
        "texture_preload = " + b(s.texture_preload) + "\n"
        "# The window, as last left (not in full screen): its size in pixels (0: 1280x720), where it is\n"
        "# (center, or the top left corner's place on the desktop) and whether it's maximized.\n"
        "window_width = " + std::to_string(s.window_width) + "\n"
        "window_height = " + std::to_string(s.window_height) + "\n"
        "window_x = " + (s.window_x == kWindowCentered ? std::string("center") : std::to_string(s.window_x)) + "\n"
        "window_y = " + (s.window_y == kWindowCentered ? std::string("center") : std::to_string(s.window_y)) + "\n"
        "window_maximized = " + b(s.window_maximized) + "\n"
        "# Pause the game while another window has the focus (it goes on when this one has it again).\n"
        "pause_unfocused = " + b(s.pause_unfocused) + "\n"
        "# The system's mouse cursor over the window while the game plays (the game draws its own pointer):\n"
        "# idle (hidden after two seconds without moving), always (hidden) or never (shown).\n"
        "hide_cursor = " + (s.hide_cursor == HideCursor::always ? "always" : s.hide_cursor == HideCursor::never ? "never" : "idle") + "\n"
        "\n"
        "[controls]\n"
        "# Preferred device identities selected in the menu; empty: automatic.\n"
        "controller1 = " + q(s.controller1) + "\n"
        "controller2 = " + q(s.controller2) + "\n"
        "# Press thresholds, 5-95 percent. Release is 5 points lower to resist jitter.\n"
        "stick_threshold = " + std::to_string(s.stick_threshold) + "\n"
        "trigger_threshold = " + std::to_string(s.trigger_threshold) + "\n"
        "# Pointer dead zone, 0-95 percent.\n"
        "pointer_deadzone = " + std::to_string(s.pointer_deadzone) + "\n"
        "# How strongly the controller rumbles when rumble is on, 0-100 percent.\n"
        "rumble_strength = " + std::to_string(s.rumble_strength) + "\n"
        "# Playback volume and optional muting while another window has focus.\n"
        "volume = " + std::to_string(s.volume) + "\n"
        "muted = " + b(s.muted) + "\n"
        "mute_unfocused = " + b(s.mute_unfocused) + "\n"
        "# mono: the same sound in both ears. balance: -100 (left only) to 100 (right only). night_mode: loud\n"
        "# moments quieter and quiet ones louder.\n"
        "mono = " + b(s.mono) + "\n"
        "balance = " + std::to_string(int(s.balance) - 100) + "\n"
        "night_mode = " + b(s.night_mode) + "\n"
        "# Open the settings menu (pausing the game) when a controller that was playing is disconnected.\n"
        "pause_on_disconnect = " + b(s.pause_on_disconnect) + "\n"
        "# The settings menu opens, pausing the game, when the computer has slept (a laptop's lid opened again).\n"
        "pause_asleep = " + b(s.pause_asleep) + "\n"
        "# Seconds counted on the picture before the game goes on after this menu or the Pause key, 0 to 5.\n"
        "count_down = " + std::to_string(s.count_down) + "\n"
        "# The practice speed, in percent of the game's own, 50 to 95 (on and off by its key or in the menu).\n"
        "practice_speed = " + std::to_string(s.practice_speed) + "\n"
        "# The left stick as the cross pad (pad:Up ... past stick_threshold); false: only the D-pad.\n"
        "stick_as_cross = " + b(s.stick_as_cross) + "\n"
        "# ... pressing one direction at a time, the nearest; false: two between them.\n"
        "stick_one_way = " + b(s.stick_one_way) + "\n"
        "# A Nunchuk in the Wii Remote (the game's \"Wii Remote and Nunchuk\" controls): the cross pad is its\n"
        "# stick, and one and two throw the Nunchuk and the remote (motion punches).\n"
        "nunchuk = " + b(s.nunchuk) + "\n"
        "# A Wii Balance Board for the game's Balance Board controls (Options, Controllers): the first push of the cross\n"
        "# pad steps on it; left and right shift the weight (dodges), down squats into it (a duck).\n"
        "balance_board = " + b(s.balance_board) + "\n"
        "# How fast the right stick moves the pointer at a full push: percent of a screen's width a second, 25-400.\n"
        "pointer_speed = " + std::to_string(s.pointer_speed) + "\n"
        "# The sound device by its name, from the next start; empty: the system's default (and one that\n"
        "# isn't connected, or won't open, plays on the default).\n"
        "sound_device = " + q(s.sound_device) + "\n"
        "# The sound queued ahead of the device, in milliseconds, 10 to 200 (from the next start). Less:\n"
        "# sound closer to the picture; too little for the PC: gaps (the log's 5-second report counts them\n"
        "# as \"ran dry\"). A device that can't be kept fed with that little gets what it needs.\n"
        "sound_latency = " + std::to_string(s.sound_latency_ms) + "\n"
        "# The Wii Remote's rumble, on the controller.\n"
        "rumble = " + b(s.rumble) + "\n"
        "# phone_rumble (Android): the phone itself rumbles while you play by touch.\n"
        "phone_rumble = " + b(s.phone_rumble) + "\n"
        "# The sounds the game plays on the Wii Remote's own speaker, from the PC's speakers.\n"
        "speaker = " + b(s.speaker) + "\n"
        "# A second player (Head-to-Head), with a controller as a second Wii Remote, by the same pad buttons:\n"
        "#   off                every controller plays the first Wii Remote\n"
        "#   second controller  the first controller to have a button pressed plays the first Wii Remote (with\n"
        "#                      the keyboard and mouse), the next one the second\n"
        "#   first controller   player one has the keyboard and mouse, the controller is the second Wii Remote\n"
        "#   number pad         the keyboard's number pad: 8 4 6 and 5 or 2 the cross pad, 7 and 9 the punches, 0 the\n"
        "#                      Star Punch, Enter +, - itself; every controller is player one's\n"
        "second_player = " + std::string(s.second_player == 1 ? "second controller" : s.second_player == 2 ? "first controller" : s.second_player == 3 ? "number pad" : "off") + "\n"
        "# The Wii Remote held sideways, buttons only. Each of its buttons takes a list of inputs, separated by\n"
        "# commas; an empty list leaves it unused. The settings menu's Controls page sets them by pressing them.\n"
        "#   pad:<button>  a gamepad's button by an Xbox pad's names: Up Down Left Right A B X Y Start Back Guide\n"
        "#                 LB RB LT RT L3 R3 Misc (Share) P1 P2 P3 P4 (paddles) Touchpad (the left stick counts as Up/Down/Left/Right past stick_threshold). A B X Y\n"
        "#                 are the buttons printed with those letters (a Switch pad's A is its right one); a pad\n"
        "#                 without them (PlayStation) has them where an Xbox pad does: A bottom, B right\n"
        "#   key:<name>    a key, as SDL names it: A-Z, 0-9, Up, Down, Left, Right, Space, Return, Backspace,\n"
        "#                 Tab, Left Shift, Right Ctrl, F2 ... (not Escape, F1, F3, F9 or F11: they're the program's)\n"
        "#   mouse         the mouse's left button; mouse:right, mouse:middle, mouse:back, mouse:forward its others\n"
        "# up/down/left/right are the player's directions (dodge, duck, block). one and two punch left and right;\n"
        "# a is the Star Punch, and the menus' OK. The pointer follows the mouse and the right stick.\n"
        "# Nothing of the game's: mute turns the sound off and on, louder and quieter change it; screenshot, frame_times,\n"
        "# rest (the game stops where it is, and goes on), menu (the settings menu) and practice (the practice speed).\n"
        "# high_one and high_two are up and a punch at once: a punch to the face with one button.\n";
    for (unsigned c = 0; c < kBindingCount; ++c) {
        std::string list;
        for (size_t i = 0; i < s.controls[c].size(); ++i) list += (i ? ", " : "") + binding_text(s.controls[c][i]);
        t += kControlNames[c];
        t += list.empty() ? " =" : " = " + q(list);  // (a key can be called #: SDL's "Keypad #")
        t += "\n";
    }
    t += "\n"
         "[console]\n"
         "# What the game reads as the Wii's own settings, from the next start.\n"
         "# language: 1 English, 2 German, 3 French, 4 Spanish, 5 Italian.\n"
         "language = " + std::to_string(s.language) + "\n"
         "# widescreen: 16:9; false, 4:3.\n"
         "widescreen = " + b(s.widescreen) + "\n"
         "# sound: mono or stereo.\n"
         "sound = " + (s.sound == 0 ? "mono" : "stereo") + "\n";
    return t;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / "punchout.ini"; }

namespace {
// Each settings file as this run last read or wrote it, so that an edit made meanwhile is known.
std::mutex g_seen_lock;
std::map<std::filesystem::path, std::string>& last_seen() {
    static auto* m = new std::map<std::filesystem::path, std::string>;  // (the file worker may write as the process ends)
    return *m;
}
void seen(const std::filesystem::path& file, const std::string& text) {
    const std::lock_guard lock(g_seen_lock);
    last_seen()[file] = text;
}
// "section.key" and its value, of the file's text.
std::map<std::string, std::string> setting_lines(const Settings& s) {
    std::map<std::string, std::string> out;
    const std::string text = settings_text(s);
    std::string section;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') section = line.substr(1, line.find(']') - 1);
        else if (const size_t eq = line.find(" ="); eq != std::string::npos)
            out[section + "." + line.substr(0, eq)] = line.size() > eq + 3 ? line.substr(eq + 3) : std::string{};
    }
    return out;
}
}  // namespace

std::vector<std::string> changed_settings(const Settings& s) {
    static const std::map<std::string, std::string> defaults = setting_lines(default_settings());
    std::vector<std::string> out;
    for (const auto& [key, value] : setting_lines(s)) {
        const auto it = defaults.find(key);
        if (it != defaults.end() && it->second == value) continue;
        const std::string_view name = std::string_view(key).substr(key.find('.') + 1);
        // (Sound devices, controllers and screens can carry a person's name or a serial number.)
        const bool own = name == "sound_device" || name == "controller1" || name == "controller2" || name == "monitor";
        out.push_back(key + " = " + (own && !value.empty() ? "(set)" : value));
    }
    return out;
}

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    if (!s.save_allowed) return false;
    const auto text = settings_text(s);
    if (text.size() > qilin::settings_io::max_settings_bytes) return false;
    const std::filesystem::path file = settings_file(folder);
    std::string there;
    bool missing = false;
    if (qilin::settings_io::read_text(file, there, missing)) {
        // Nothing changed: not written again each time the menu closes (a synced folder sent it anew,
        // and a read-only file was reported as unsaved with nothing to save).
        if (there == text) {
            seen(file, text);
            return true;
        }
        // Changed by someone else since it was read: a player editing the file with the game open lost
        // the edit, without a word, at the next visit to the menu. It is kept beside it.
        bool edited = false;
        {
            const std::lock_guard lock(g_seen_lock);
            const auto at = last_seen().find(file);
            edited = at != last_seen().end() && at->second != there;
        }
        if (edited) {
            std::filesystem::path aside = file;
            aside += ".edited";
            if (qilin::rt::write_file_atomically(aside, there))
                qilin::rt::log("settings: %s was changed while the game ran; that copy is kept as %s", qilin::utf8_path(file).c_str(),
                               qilin::utf8_path(aside).c_str());
        }
    }
    if (!qilin::rt::write_file_atomically(file, text)) return false;
    seen(file, text);
    return true;
}

Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems) {
    const std::filesystem::path file = settings_file(folder), old = folder / "settings.ini";
    // A mistake in a file (an edit, a setting from another version) needn't stop the game: the
    // lines that read are kept, the others go back to their defaults, and the caller is told.
    const auto report_recovery = [&](const std::filesystem::path& from, Settings s,
                                     const std::vector<std::string>& errors, const std::filesystem::path& backup,
                                     bool repaired) {
        const std::string name = qilin::utf8_path(from.filename());
        for (const std::string& e : errors) qilin::rt::log("settings: %s, %s: left at its default", qilin::utf8_path(from).c_str(), e.c_str());
        qilin::rt::log("settings: %zu line%s of %s didn't read%s", errors.size(), errors.size() == 1 ? "" : "s", qilin::utf8_path(from).c_str(),
                       !backup.empty() ? " (the original is kept beside it)" : "");
        if (!repaired) qilin::rt::log("settings: could not repair %s on disk", qilin::utf8_path(from).c_str());
        if (problems) {
            problems->push_back(name + ": " + std::to_string(errors.size()) + (errors.size() == 1 ? " line" : " lines") +
                                " didn't read and went back to the default" + (!backup.empty() ? " (the old file is " + qilin::utf8_path(backup.filename()) + ")" : "") + ":");
            if (!repaired) problems->push_back("  The settings file could not be repaired on disk.");
            if (!s.save_allowed) problems->push_back("  Settings changes won't be saved this run.");
            for (size_t i = 0; i < errors.size() && i < 3; ++i) problems->push_back("  " + errors[i]);
            if (errors.size() > 3) problems->push_back("  ... (the log has the rest)");
        }
        return s;
    };
    std::string text;
    bool missing = false;
    if (qilin::settings_io::read_text(file, text, missing)) {
        Settings s;
        std::string error;
        seen(file, text);
        // Emptied or cut short by a power cut or a full disk: the copy of the last file that read whole is taken instead.
        if (std::string last; qilin::settings_io::emptied(text) || text.find('\0') != std::string::npos || !text.ends_with('\n')) {
            bool none = false;
            if (qilin::settings_io::read_text(qilin::settings_io::good_copy(file), last, none) && !qilin::settings_io::emptied(last) &&
                (qilin::settings_io::emptied(text) || qilin::settings_io::torn(text, last)) && parse_settings(last, s, error)) {
                const bool kept = save_settings(folder, s);
                qilin::rt::log("settings: %s was empty or cut short: the last good copy is used%s", qilin::utf8_path(file).c_str(), kept ? " and written back" : "");
                if (problems)
                    problems->push_back(qilin::utf8_path(file.filename()) +
                                        " was damaged (a power cut or a full disk): the settings are those of its last good copy.");
                return s;
            }
            s = Settings{};
            error.clear();
        }
        if (parse_settings(text, s, error)) {
            qilin::rt::log("settings: read %s", qilin::utf8_path(file).c_str());
            if (!qilin::settings_io::emptied(text))  // (on the file thread: the start doesn't wait for a disk's sync)
                qilin::rt::file_worker().post([copy = qilin::settings_io::good_copy(file), text] {
                    if (std::string there; !qilin::rt::read_file(copy, there) || there != text) (void)qilin::rt::write_file_atomically(copy, text);
                });
            return s;
        }
        // The file as it was is kept beside it as punchout.ini.bad, and a clean one written.
        const auto bad = qilin::settings_io::keep_bad_copy(file, text);
        const bool backed_up = !bad.empty();
        std::vector<std::string> errors;
        s = parse_settings_keeping_going(text, errors, false);
        s.save_allowed = backed_up;
        const bool kept = save_settings(folder, s);
        return report_recovery(file, std::move(s), errors, bad, kept);
    }
    if (!missing) {
        Settings s = default_settings();
        s.save_allowed = false;
        qilin::rt::log("settings: cannot read %s; using defaults and preserving the file", qilin::utf8_path(file).c_str());
        if (problems)
            problems->push_back(qilin::utf8_path(file.filename()) + " can't be read: playing with defaults, and changes won't be saved");
        return s;
    }
    Settings s = default_settings();
    s.first_start = true;
    bool legacy_missing = false;
    if (qilin::settings_io::read_text(old, text, legacy_missing)) {  // v0.17.0's: its controls and scale carry over
        s.first_start = false;
        std::string error;
        if (!parse_settings(text, s, error, true)) {
            std::vector<std::string> errors;
            auto recovered = parse_settings_keeping_going(text, errors, true);
            s = report_recovery(old, std::move(recovered), errors, {}, true);
        }
    } else if (!legacy_missing) {
        // (As an unreadable punchout.ini: the defaults, said so, and the old file left as it is;
        // before, a locked or stray settings.ini stopped the game.)
        qilin::rt::log("settings: cannot read the legacy settings %s; using defaults and leaving it as it is",
                       qilin::utf8_path(old).c_str());
        if (problems)
            problems->push_back(qilin::utf8_path(old.filename()) + " (the old settings) can't be read: playing with defaults");
    }
    // A folder that can't be written (read-only, full) needn't stop the game: the defaults, said so.
    if (!save_settings(folder, s)) {
        qilin::rt::log("settings: %s can't be written (a read-only or full folder?): playing with %s, and changes made in the menu "
                       "won't be kept", qilin::utf8_path(file).c_str(), text.empty() ? "the defaults" : "the old file's settings");
        if (problems) problems->push_back("punchout.ini can't be written: changes made in the menu won't be kept");
        return s;
    }
    if (!text.empty()) {
        std::error_code ec;
        std::filesystem::rename(old, folder / "settings.ini.old", ec);
        if (ec)
            qilin::rt::log("settings: carried %s over into %s (the old file stays where it is: %s)", qilin::utf8_path(old).c_str(),
                           qilin::utf8_path(file).c_str(), ec.message().c_str());
        else
            qilin::rt::log("settings: moved %s into %s (the old file is settings.ini.old)", qilin::utf8_path(old).c_str(), qilin::utf8_path(file).c_str());
    } else {
        qilin::rt::log("settings: wrote the defaults to %s", qilin::utf8_path(file).c_str());
    }
    return s;
}

}  // namespace punchout
