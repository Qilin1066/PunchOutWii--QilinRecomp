// The settings file (punchout/src/settings.cpp): what it writes reads back
// the same, edits are read, and mistakes are reported with their line.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "settings.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/options.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

bool same(const punchout::Settings& a, const punchout::Settings& b) {
    if (a.scale != b.scale || a.fullscreen != b.fullscreen || a.monitor != b.monitor ||
        a.scaling != b.scaling || a.smooth != b.smooth || a.smaa != b.smaa || a.fsr != b.fsr || a.sharpness != b.sharpness || a.look != b.look || a.scanlines != b.scanlines || a.mask != b.mask ||
        a.anisotropy != b.anisotropy || a.msaa != b.msaa || a.fsr3 != b.fsr3 || a.fsr3_frame_generation != b.fsr3_frame_generation || a.lod_bias != b.lod_bias || a.true_color != b.true_color || a.vsync != b.vsync || a.low_latency != b.low_latency || a.gpu != b.gpu || a.rumble != b.rumble || a.second_player != b.second_player || a.speaker != b.speaker ||
        a.controller1 != b.controller1 || a.controller2 != b.controller2 || a.stick_threshold != b.stick_threshold ||
        a.trigger_threshold != b.trigger_threshold || a.pointer_deadzone != b.pointer_deadzone || a.rumble_strength != b.rumble_strength ||
        a.volume != b.volume || a.mute_unfocused != b.mute_unfocused || a.language != b.language || a.widescreen != b.widescreen || a.sound != b.sound ||
        a.aspect_w != b.aspect_w || a.aspect_h != b.aspect_h || a.aspect_auto != b.aspect_auto || a.hud != b.hud || a.sound_device != b.sound_device || a.sound_latency_ms != b.sound_latency_ms || a.hud_placement != b.hud_placement || a.hud_inset_x != b.hud_inset_x || a.hud_inset_y != b.hud_inset_y || a.frame_rate != b.frame_rate || a.menu_size != b.menu_size || a.menu_language != b.menu_language ||
        (a.frame_rate == punchout::FrameRate::custom && a.frame_rate_hz != b.frame_rate_hz) ||
        a.texture_dump != b.texture_dump || a.texture_load != b.texture_load || a.texture_dump_mips != b.texture_dump_mips ||
        a.texture_preload != b.texture_preload || a.window_width != b.window_width || a.window_height != b.window_height ||
        a.window_x != b.window_x || a.window_y != b.window_y || a.window_maximized != b.window_maximized ||
        a.pause_unfocused != b.pause_unfocused || a.hide_cursor != b.hide_cursor || a.pause_on_disconnect != b.pause_on_disconnect || a.pause_asleep != b.pause_asleep ||
        a.stick_as_cross != b.stick_as_cross || a.pointer_speed != b.pointer_speed || a.nunchuk != b.nunchuk || a.balance_board != b.balance_board)
        return false;
    if (a.muted != b.muted || a.phone_rumble != b.phone_rumble || a.mono != b.mono || a.night_mode != b.night_mode || a.balance != b.balance || a.brightness != b.brightness ||
        a.contrast != b.contrast || a.gamma != b.gamma || a.saturation != b.saturation || a.colour_aid != b.colour_aid ||
        a.colour_aid_strength != b.colour_aid_strength)
        return false;
    for (unsigned c = 0; c < punchout::kBindingCount; ++c) {
        if (a.controls[c].size() != b.controls[c].size()) return false;
        for (size_t i = 0; i < a.controls[c].size(); ++i) {
            const auto &x = a.controls[c][i], &y = b.controls[c][i];
            if (x.kind != y.kind || x.pad != y.pad || x.key != y.key) return false;
        }
    }
    return true;
}

// The error a text gives, or "" if it reads.
std::string error_of(const std::string& text, bool legacy = false) {
    punchout::Settings s;
    std::string e;
    return punchout::parse_settings(text, s, e, legacy) ? "" : e;
}

#include "settings_cross_regressions.inc"

}  // namespace

int main() try {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    {
        using qilin::rt::parse_diagnostic_aspect;
        const auto aspect = parse_diagnostic_aspect(" 21:9, middle ");
        const auto normal = parse_diagnostic_aspect("16:9");
        check(aspect && aspect->width == 21 && aspect->height == 9 && aspect->hud == "middle" &&
                  normal && normal->hud == "edges",
              "render diagnostics read valid aspect ratios and use the default HUD placement");
        check(!parse_diagnostic_aspect("-21:9") && !parse_diagnostic_aspect("21:9x") &&
                  !parse_diagnostic_aspect("21:0") && !parse_diagnostic_aspect("21:9,unknown"),
              "render diagnostics reject invalid dimensions and HUD placement");
    }
    {
        punchout::Settings display;
        display.scale = 3;
        display.anisotropy = 8;
        display.scaling = qilin::host::Scaling::stretch;
        const std::string saved = punchout::settings_text(display);
        punchout::set_original_display(display, true);
        check(display.scaling == qilin::host::Scaling::fit, "Original keeps the console picture's shape");
        check(display.scale == 1 && display.anisotropy == 1, "Original uses native resolution and filtering");
        check(punchout::settings_text(display) == saved, "Original does not change the saved picture settings");
        punchout::set_original_display(display, false);
        check(display.scaling == qilin::host::Scaling::stretch, "leaving Original restores stretch scaling");
        check(display.scale == 3 && display.anisotropy == 8, "leaving Original restores the enhanced settings");
    }
    test_cross_game_settings();
    {
        std::vector<std::string> errors;
        const auto settings = punchout::parse_settings_keeping_going("[display]\nvsync = invalid\nvsync = false\nvsync = true\n", errors);
        check(!settings.vsync && errors.size() == 2 && errors.back().find("set twice") != std::string::npos,
              "settings recovery keeps the first valid declaration of a key");
        errors.clear();
        const auto recovered = punchout::parse_settings_keeping_going("[old]\nfuture = \"unterminated\n  [display]\nvsync = false\n", errors);
        check(!recovered.vsync && errors.size() == 1, "recovery skips unknown section contents until the next header");
    }
    using punchout::Binding;
    namespace host = qilin::host;
    const punchout::Settings d = punchout::default_settings();
    {
        // On a Switch Pro controller (BAYX) the defaults follow the printed letters:
        // Two (pad:A) is the button labelled A, on the east; One (pad:B) the south one.
        const auto faces = host::face_buttons({host::FaceLabel::b, host::FaceLabel::a, host::FaceLabel::y, host::FaceLabel::x});
        const auto bound = [&](unsigned control, uint32_t bit) {
            for (const Binding& b : d.controls[control]) if (b.kind == Binding::kPad && b.pad == bit) return true;
            return false;
        };
        check(bound(punchout::kCtlTwo, faces[1]) && bound(punchout::kCtlOne, faces[0]),
              "the defaults put Two on a Switch pad's A (east) and One on its B (south)");
    }

    {
        punchout::Settings s;
        std::string e;
        check(punchout::parse_settings(punchout::settings_text(d), s, e) && same(s, d), "the defaults read back as written");
    }
    {
        punchout::Settings s;
        std::string e;
        check(punchout::parse_settings("", s, e) && same(s, d), "an empty file means the defaults");
    }
    {
        // Saved by an editor as UTF-16 (Notepad's "Unicode", either byte order) or with a lone CR at
        // each line's end: the same settings (each was set aside as unreadable, all back to defaults).
        const std::string utf8 = "[display]\r\nmonitor = \"\xC3\x89" "cran #2 \xF0\x9F\x8E\xAE\"\r\nfullscreen = true\r\n";
        std::u16string wide = u"[display]\r\nmonitor = \"\u00C9cran #2 \U0001F3AE\"\r\nfullscreen = true\r\n";
        std::string le = "\xFF\xFE", be = "\xFE\xFF";
        for (char16_t c : wide) le += char(c & 0xFF), le += char(c >> 8), be += char(c >> 8), be += char(c & 0xFF);
        std::string cr = utf8;
        std::erase(cr, '\n');
        punchout::Settings want, s;
        std::string e;
        check(punchout::parse_settings(utf8, want, e) && want.fullscreen && want.monitor == "\xC3\x89" "cran #2 \xF0\x9F\x8E\xAE", ("UTF-8 with CR LF: " + e).c_str());
        for (const auto& [text, what] : {std::pair{le, "UTF-16 LE"}, std::pair{be, "UTF-16 BE"}, std::pair{cr, "lone CR line ends"}}) {
            s = d;
            check(punchout::parse_settings(text, s, e) && same(s, want), (std::string(what) + " reads as the same settings: " + e).c_str());
        }
    }
    {
        punchout::Settings s, written = d, back;
        std::string e;
        written.texture_dump = true, written.texture_load = false;
        check(!d.texture_dump && d.texture_load &&
                  punchout::parse_settings("[display]\ntexture_dump = true\ntexture_load = false\n", s, e) && s.texture_dump && !s.texture_load &&
                  error_of("[display]\ntexture_dump = yes\n").find("texture_dump is true or false") != std::string::npos &&
                  punchout::parse_settings(punchout::settings_text(written), back, e) && same(back, written),
              "texture packs: dumping off and loading on by default, both switches read and written");
    }
    {
        punchout::Settings s;
        std::string e;
        const bool ok = punchout::parse_settings(
            "[Display]\n"
            "internal_scale = 3   # sharper\n"
            "\n"
            "[controls]\n"
            "  TWO = pad:Y , KEY:Right Shift,mouse\n"
            "home =\n",
            s, e);
        check(ok && s.scale == 3, "internal_scale is read, sections and names in any case");
        check(ok && s.controls[punchout::kCtlTwo].size() == 3 && s.controls[punchout::kCtlTwo][0].pad == host::kPadY &&
                  s.controls[punchout::kCtlTwo][1].kind == Binding::kKey &&
                  s.controls[punchout::kCtlTwo][1].key == "Right Shift" &&
                  s.controls[punchout::kCtlTwo][2].kind == Binding::kMouse,
              "a control takes pads, keys with spaces in their names, and the mouse");
        check(ok && s.controls[punchout::kCtlHome].empty(), "an empty list leaves a control unused");
        punchout::Settings untouched = s;
        untouched.scale = d.scale;
        untouched.controls[punchout::kCtlTwo] = d.controls[punchout::kCtlTwo];
        untouched.controls[punchout::kCtlHome] = d.controls[punchout::kCtlHome];
        check(ok && same(untouched, d), "controls not mentioned keep their defaults");
    }
    check(error_of("[controls]\njab = pad:A\n").rfind("line 2: 'jab' isn't a Wii Remote button", 0) == 0,
          "an unknown control is reported with its line");
    {
        // The message lists what [controls] takes: every name in its last parentheses is one.
        const std::string e = error_of("[controls]\njab = pad:A\n");
        const size_t open = e.rfind('('), close = e.rfind(')');
        bool listed = open != std::string::npos && close > open, known = listed;
        for (size_t at = open + 1; listed && at < close;) {
            const size_t end = std::min(e.find(' ', at), close);
            const std::string name = e.substr(at, end - at);
            known = known && error_of("[controls]\n" + name + " = ?\n").find("isn't a Wii Remote button") == std::string::npos;
            at = end + 1;
        }
        check(listed && known && e.find("sound_latency") != std::string::npos,
              "an unknown control's message names the [controls] settings, each of them one");
    }
    check(error_of("[controls]\none = pad:Z\n").rfind("line 2: 'Z' isn't a pad button", 0) == 0, "an unknown pad button");
    check(error_of("[controls]\none = Z\n").rfind("line 2: 'Z' isn't an input", 0) == 0, "an input without its kind");
    check(error_of("[display]\ninternal_scale = 9\n").rfind("line 2: internal_scale is a whole number from 1 to 8", 0) == 0,
          "a scale out of range");
    {
        punchout::Settings s;
        std::string e;
        check(punchout::parse_settings("[display]\ninternal_scale = auto\nmatch_refresh = false\nvariable_refresh = true\n", s, e) &&
                  s.scale == 0 && !s.match_refresh && s.variable_refresh,
              "auto scale and the refresh switches");
    }
    check(error_of("[video]\nscale = 2\n").rfind("line 1: there's no section [video]", 0) == 0, "v0.17.0's [video] only in the old file");
    {
        punchout::Settings s;
        std::string e;
        const bool ok = punchout::parse_settings("[video]\nscale = 4\n[controls]\nhome = pad:Guide, key:Escape\n", s, e, true);
        check(ok && s.scale == 4, "the old file's scale carries over");
        check(ok && s.controls[punchout::kCtlHome].size() == 2 && s.controls[punchout::kCtlHome][1].key == "H",
              "the old file's Escape (now the menu's) becomes H");
    }
    check(error_of("[controls]\nplus = key:F1\n").find("kept for the program") != std::string::npos, "F1 can't be bound");
    check(error_of("[controls]\nplus = key:escape\n").find("kept for the program") != std::string::npos, "nor Escape");
    check(error_of("[controls]\nplus = key:F9\n").find("kept for the program") != std::string::npos, "nor F9 (a capture)");
    {  // the comma key, as the menu binds it (SDL names it ","), is written key:, and read back
        punchout::Settings s = punchout::default_settings(), back;
        s.controls[punchout::kCtlA] = {Binding{Binding::kKey, 0, ","}, Binding{Binding::kPad, host::kPadB, {}}};
        s.controls[punchout::kCtlOne] = {Binding{Binding::kPad, host::kPadA, {}}, Binding{Binding::kKey, 0, ","}};
        s.controls[punchout::kCtlTwo] = {Binding{Binding::kKey, 0, "Keypad ,"}, Binding{Binding::kPad, host::kPadX, {}}};  // the keypad's
        s.controls[punchout::kCtlPlus] = {Binding{Binding::kPad, host::kPadY, {}}, Binding{Binding::kKey, 0, "Keypad ,"}};
        std::string e;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && back.controls[punchout::kCtlA] == s.controls[punchout::kCtlA] &&
                  back.controls[punchout::kCtlOne] == s.controls[punchout::kCtlOne] && back.controls[punchout::kCtlTwo] == s.controls[punchout::kCtlTwo] &&
                  back.controls[punchout::kCtlPlus] == s.controls[punchout::kCtlPlus],
              "the comma key reads back from the file, first or last in a list");
        check(error_of("[controls]\na = key:, pad:B\n").find("needs a key's name") != std::string::npos,
              "but key: followed by another input is still a key without a name");
    }
    {  // a key whose name has a # (SDL's "Keypad #") isn't cut short there, as a comment
        punchout::Settings s = punchout::default_settings(), back;
        s.controls[punchout::kCtlA] = {Binding{Binding::kKey, 0, "Keypad #"}, Binding{Binding::kPad, host::kPadB, {}}};
        std::string e;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && back.controls[punchout::kCtlA] == s.controls[punchout::kCtlA],
              "a key named with a # reads back from the file");
    }
    {
        punchout::Settings s;
        std::string e;
        const bool ok = punchout::parse_settings("[display]\npreset = desktop\nanisotropy = 4\n", s, e);
        check(ok && s.scale == 0 && s.anisotropy == 4, "a preset, then a key that overrides it");
        check(!punchout::parse_settings("[display]\npreset = huge\n", s, e) && e.find("presets are") != std::string::npos,
              "an unknown preset");
        check(error_of("[display]\nanisotropy = 3\n").find("1, 2, 4, 8 or 16") != std::string::npos, "anisotropy is a power of two");
        check(!error_of("[display]\nmenu_language = klingon\n").empty(), "a language the menu doesn't have");
        check(s.msaa == 4 && punchout::Settings{}.msaa == 1, "multisampling: off by default, 4x in the desktop preset");
        {
            punchout::Settings o, l;
            std::string eo;
            check(punchout::parse_settings("[display]\npreset = original\n", o, eo) && o.msaa == 1 &&
                      punchout::parse_settings("[display]\npreset = low-end\n", l, eo) && l.msaa == 1,
                  "multisampling: off in the original and low-end presets");
        }
        check(punchout::parse_settings("[display]\nmsaa = off\n", s, e) && s.msaa == 1 && punchout::parse_settings("[display]\nmsaa = 2\n", s, e) &&
                  s.msaa == 2 && punchout::settings_text(s).find("\nmsaa = 2\n") != std::string::npos &&
                  punchout::settings_text(punchout::Settings{}).find("\nmsaa = off\n") != std::string::npos,
              "msaa: off, 2, 4 or 8, written back as read");
        check(error_of("[display]\nmsaa = 3\n").find("msaa is off, 2, 4 or 8") != std::string::npos &&
                  error_of("[display]\nmsaa = 16\n").find("msaa is off, 2, 4 or 8") != std::string::npos &&
                  error_of("[display]\nmsaa = lots\n").find("msaa is off, 2, 4 or 8") != std::string::npos,
              "msaa that isn't off or a power of two up to 8");
        check(punchout::Settings{}.fsr3 == punchout::Fsr3::off && !punchout::Settings{}.fsr3_frame_generation &&
                  punchout::settings_text(punchout::Settings{}).find("\nfsr3 = off\nfsr3_frame_generation = false\n") != std::string::npos,
              "FSR 3: off by default, and written so");
        check(punchout::parse_settings("[display]\nfsr3 = quality\nfsr3_frame_generation = true\n", s, e) && s.fsr3 == punchout::Fsr3::quality &&
                  s.fsr3_frame_generation && punchout::settings_text(s).find("\nfsr3 = quality\nfsr3_frame_generation = true\n") != std::string::npos &&
                  error_of("[display]\nfsr3 = ultra\n").find("fsr3 is off, native") != std::string::npos,
              "fsr3: its modes, written back as read");
        check(!punchout::fsr3_allowed(punchout::Fsr3::native, 1) && punchout::fsr3_allowed(punchout::Fsr3::native, 2) &&
                  !punchout::fsr3_allowed(punchout::Fsr3::quality, 2) && punchout::fsr3_allowed(punchout::Fsr3::quality, 3) &&
                  !punchout::fsr3_allowed(punchout::Fsr3::balanced, 3) && punchout::fsr3_allowed(punchout::Fsr3::balanced, 4) &&
                  !punchout::fsr3_allowed(punchout::Fsr3::performance, 3) && punchout::fsr3_allowed(punchout::Fsr3::performance, 4) &&
                  !punchout::fsr3_allowed(punchout::Fsr3::off, 8),
              "FSR 3 is offered where it's given at least twice the console's resolution");
        punchout::Settings o, l, t;
        std::string eo;
        check(punchout::parse_settings("[display]\npreset = original\n", o, eo) && !o.true_color &&
                  punchout::parse_settings("[display]\npreset = low-end\n", l, eo) && l.true_color &&
                  punchout::parse_settings("[display]\npreset = original\ntrue_color = true\n", t, eo) && t.true_color && s.true_color,
              "true colour: off in the original preset alone, and a key of its own");
    }
    {
        punchout::Settings s = d;
        s.fullscreen = true, s.monitor = "DELL U2720Q", s.scaling = qilin::host::Scaling::integer;
        s.smooth = false, s.look = qilin::host::Look::crt, s.scanlines = 80, s.mask = 0, s.scale = 5, s.anisotropy = 8, s.msaa = 8, s.fsr3 = punchout::Fsr3::balanced, s.fsr3_frame_generation = true;
        s.vsync = false, s.gpu = "AMD Radeon RX 6600", s.rumble = false, s.second_player = 1, s.speaker = false, s.language = 3, s.widescreen = false, s.sound = 0;
        s.controller1 = "guid:n:70616431:0", s.controller2 = "guid:n:70616432:0";
        s.stick_threshold = 20, s.trigger_threshold = 30, s.pointer_deadzone = 10, s.rumble_strength = 45;
        s.volume = 65, s.mute_unfocused = true;
        s.smaa = true, s.fsr = true, s.sharpness = 35;
        s.sound_device = "Speakers (High Definition Audio Device)", s.sound_latency_ms = 15;
        s.hud_placement = punchout::HudPlacement::custom, s.hud_inset_x = 5, s.hud_inset_y = 25;
        s.aspect_w = 32, s.aspect_h = 10, s.hud = punchout::Hud::middle, s.frame_rate = punchout::FrameRate::unlimited;
        s.low_latency = false, s.match_refresh = false, s.variable_refresh = true, s.performance_overlay = true, s.menu_size = 125, s.menu_language = 3;
        s.texture_dump = true, s.texture_load = false, s.lod_bias = -3, s.true_color = false;
        s.texture_dump_mips = true, s.texture_preload = true, s.window_width = 1600, s.window_height = 900, s.window_x = -1200, s.window_y = 40;
        s.window_maximized = true, s.pause_unfocused = true, s.hide_cursor = punchout::HideCursor::never;
        s.pause_on_disconnect = false, s.pause_asleep = false, s.stick_as_cross = false, s.pointer_speed = 150, s.nunchuk = true, s.balance_board = true;
        s.input_display = true, s.keep_speed = s.late_read = s.stick_one_way = false, s.practice_speed = 85, s.count_down = 3;
        s.muted = s.mono = s.night_mode = s.phone_rumble = true, s.balance = 60;
        s.brightness = 120, s.contrast = 90, s.gamma = 140, s.saturation = 0, s.colour_aid = host::ColourAid::deutan, s.colour_aid_strength = 40;
        for (unsigned c = 0; c < punchout::kBindingCount; ++c) s.controls[c] = {{Binding::kKey, 0, "Keypad " + std::to_string(c)}};
        s.controls[punchout::kCtlOne] = {{Binding::kPad, host::kPadLT, {}}, {Binding::kKey, 0, "Left Shift"}};
        punchout::Settings back;
        std::string e;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && same(back, s), "every setting reads back as written");
        // ... every one: each key the file has is written otherwise for s than for the defaults (a key
        // added to the file and not to s above would read back unchecked).
        const auto keys = [](const std::string& text) {
            std::map<std::string, std::string> out;
            std::string section;
            std::istringstream in(text);
            for (std::string l; std::getline(in, l);) {
                if (l.empty() || l[0] == '#') continue;
                if (l[0] == '[') section = l;
                else if (const size_t eq = l.find(" ="); eq != std::string::npos) out[section + l.substr(0, eq)] = l.substr(eq);
            }
            return out;
        };
        const auto written = keys(punchout::settings_text(s)), defaults = keys(punchout::settings_text(d));
        std::string unchanged;
        for (const auto& [key, value] : defaults)
            if (!written.contains(key) || written.at(key) == value) unchanged += " " + key;
        check(!defaults.empty() && unchanged.empty(), ("every key of the file is in that check (unchanged:" + unchanged + ")").c_str());
        check(punchout::settings_text(back) == punchout::settings_text(s), "and every one is written back as it was read");
        s.aspect_w = s.aspect_h = 0, s.aspect_auto = true, s.hud = punchout::Hud::stretched;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && same(back, s), "aspect auto and a stretched HUD read back");
    }
    {
        // The picture's shape: the console's own unless asked for wider, never past 4:1.
        punchout::Settings s;
        std::string e;
        check(d.aspect_w == 0 && d.aspect_h == 0 && !d.aspect_auto && d.hud == punchout::Hud::edges, "the console's shape by default");
        check(punchout::aspect_ratio(d, 3.0f) == 16.0f / 9.0f, "by default the console's 16:9 whatever the screen");
        check(punchout::parse_settings("[display]\naspect = 21:9\nhud = middle\n", s, e) && s.aspect_w == 21 && s.aspect_h == 9 &&
                  s.hud == punchout::Hud::middle && punchout::aspect_ratio(s, 1.0f) == 21.0f / 9.0f,
              "aspect width:height and the HUD's place");
        check(punchout::parse_settings("[display]\naspect = auto\n", s, e) && s.aspect_auto && punchout::aspect_ratio(s, 2.4f) == 2.4f &&
                  punchout::aspect_ratio(s, 1.25f) == 16.0f / 9.0f && punchout::aspect_ratio(s, 6.0f) == 4.0f,
              "auto: the screen's, between the console's and 4:1");
        check(punchout::parse_settings("[display]\naspect = 4:3\n[console]\nwidescreen = false\n", s, e) &&
                  punchout::aspect_ratio(s, 2.0f) == 4.0f / 3.0f && punchout::console_aspect(s) == 4.0f / 3.0f,
              "4:3 with the console's widescreen off");
        check(punchout::parse_settings("[display]\naspect = 4:3\n", s, e) && punchout::aspect_ratio(s, 2.0f) == 16.0f / 9.0f,
              "never narrower than the console's own");
        // Widescreen ticked while the game runs (read at the next start): the picture keeps the
        // shape the game started with until then.
        check(punchout::parse_settings("[display]\naspect = auto\n", s, e) && punchout::aspect_ratio(s, 16.0f / 9.0f, 4.0f / 3.0f) == 16.0f / 9.0f &&
                  punchout::aspect_ratio(s, 1.5f, 4.0f / 3.0f) == 1.5f,
              "the aspect is measured against the console shape the game started with");
        check(error_of("[display]\naspect = 5:1\n").find("from 4:3 to 4:1") != std::string::npos, "wider than 4:1 is refused");
        check(error_of("[display]\naspect = 1:1\n").find("from 4:3 to 4:1") != std::string::npos, "narrower than 4:3 is refused");
        check(error_of("[display]\naspect = wide\n").find("aspect is console, auto") != std::string::npos, "an aspect that isn't one");
        check(error_of("[display]\nhud = left\n").find("hud is edges, middle or stretched") != std::string::npos, "a HUD place that isn't one");
        check(d.frame_rate == punchout::FrameRate::original, "the game's own frame rate by default");
        check(punchout::parse_settings("[display]\nframe_rate = display\n", s, e) && s.frame_rate == punchout::FrameRate::display,
              "frame_rate display");
        check(error_of("[display]\nframe_rate = fast\n").find("frame_rate is original, display, unlimited or a number") != std::string::npos &&
                  !error_of("[display]\nframe_rate = 60\n").empty() && !error_of("[display]\nframe_rate = 1001\n").empty() &&
                  !error_of("[display]\nframe_rate = 90x\n").empty(),
              "a frame rate that isn't one");
        punchout::Settings own, back;
        check(punchout::parse_settings("[display]\nframe_rate = 144\nmenu_size = 150\n", own, e) && own.frame_rate == punchout::FrameRate::custom &&
                  own.frame_rate_hz == 144 && own.menu_size == 150 && punchout::parse_settings(punchout::settings_text(own), back, e) && same(own, back),
              "a frame rate of the player's own and the menu's size, written and read back");
        check(d.menu_size == 100 && !error_of("[display]\nmenu_size = 20\n").empty(), "the menu's size: 100 percent, not below 75");
    }
    {
        // SMAA and FSR 1 (from Billy Hatcher's): off by default and in the original preset, the display told.
        punchout::Settings s;
        std::string e;
        check(!d.smaa && !d.fsr && d.sharpness == 80, "SMAA and FSR off by default, sharpness 80");
        check(punchout::parse_settings("[display]\nsmaa = true\nfsr = true\nsharpness = 0\n", s, e) && s.smaa && s.fsr && s.sharpness == 0,
              "SMAA, FSR and its sharpness");
        const auto pic = punchout::picture_of(s);
        check(pic.smaa && pic.fsr && pic.sharpness == 0.0f, "and the display is told");
        check(punchout::parse_settings("[display]\nsmaa = true\nfsr = true\npreset = original\n", s, e) && !s.smaa && !s.fsr &&
                  punchout::parse_settings("[display]\npreset = original\nsmaa = true\n", s, e) && s.smaa,
              "the original preset turns SMAA and FSR off; a key after it turns one on");
        check(error_of("[display]\nsmaa = on\n").find("smaa is true or false") != std::string::npos &&
                  error_of("[display]\nfsr = yes\n").find("fsr is true or false") != std::string::npos,
              "SMAA and FSR are switches");
        check(error_of("[display]\nsharpness = 101\n").find("from 0 to 100") != std::string::npos, "sharpness out of range");
    }
    {
        // The HUD moved in from the edges (Simpsons Road Rage's hud_placement): original by default, 0-25 percent.
        punchout::Settings s;
        std::string e;
        check(d.hud_placement == punchout::HudPlacement::original && d.hud_inset_x == 0 && d.hud_inset_y == 0, "the HUD where the game puts it by default");
        check(punchout::parse_settings("[display]\nhud_placement = custom\nhud_inset_x = 7\nhud_inset_y = 25\n", s, e) &&
                  s.hud_placement == punchout::HudPlacement::custom && s.hud_inset_x == 7 && s.hud_inset_y == 25,
              "hud_placement custom and its insets");
        check(error_of("[display]\nhud_placement = moved\n").find("hud_placement is original or custom") != std::string::npos,
              "a placement that isn't one");
        check(error_of("[display]\nhud_inset_x = 26\n").find("from 0 to 25") != std::string::npos &&
                  error_of("[display]\nhud_inset_y = -1\n").find("from 0 to 25") != std::string::npos,
              "insets past 25 percent, or negative, don't read");
    }
    check(error_of("[display]\nlook = vhs\n").find("look is plain or crt") != std::string::npos, "an unknown look");
    check(error_of("[display]\nscanlines = 101\n").find("from 0 to 100") != std::string::npos, "scanlines out of range");
    check(error_of("[console]\nlanguage = 0\n").find("language is 1 (English)") != std::string::npos, "a language not on the disc");
    check(error_of("[controls]\nrumble = maybe\n").find("rumble is true or false") != std::string::npos, "a boolean that isn't");
    check(error_of("[controls]\nsecond_player = third controller\n").find("second_player is off") != std::string::npos, "a second player that isn't");
    {
        punchout::Settings t;
        std::string e;
        check(punchout::parse_settings("[controls]\nsecond_player = first controller\n", t, e) && t.second_player == 2 && d.second_player == 0,
              "a second player on the first controller; none by default");
    }
    check(error_of("scale = 2\n").rfind("line 1: 'scale' comes before any [section]", 0) == 0, "a setting outside a section");
    check(error_of("[audio]\n").rfind("line 1: there's no section [audio]", 0) == 0, "an unknown section");
    {
        // The data folder's file: written with the defaults, from v0.17.0's when that's there.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / "punchout_settings_test";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        {
            std::ofstream old(dir / "settings.ini");
            old << "[video]\nscale = 2\n[controls]\nhome = key:Escape\n";
        }
        const punchout::Settings s = punchout::load_settings(dir);
        check(s.scale == 2 && std::filesystem::exists(dir / "punchout.ini") && std::filesystem::exists(dir / "settings.ini.old") &&
                  !std::filesystem::exists(dir / "settings.ini"),
              "v0.17.0's settings.ini becomes punchout.ini");
        // An old settings.ini that can't be read (here a folder by that name) no longer stops the
        // game: the defaults, said as a problem, and the thing left where it is.
        {
            std::filesystem::path other = dir;
            other += "-legacy";
            std::filesystem::create_directories(other / "settings.ini");
            std::vector<std::string> problems;
            const punchout::Settings fallback = punchout::load_settings(other, &problems);
            check(fallback.scale == punchout::default_settings().scale && problems.size() == 1 &&
                      problems[0].find("settings.ini") != std::string::npos && std::filesystem::is_directory(other / "settings.ini"),
                  "an unreadable legacy settings.ini: the defaults, said so");
            check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
            std::filesystem::remove_all(other);
        }
        punchout::Settings changed = s;
        changed.look = qilin::host::Look::crt;
        check(punchout::save_settings(dir, changed) && punchout::load_settings(dir).look == qilin::host::Look::crt,
              "saving, then loading, keeps a change");
        {
            // Nothing changed: the file isn't written again. Edited meanwhile: the edit is kept beside it.
            const auto file = dir / "punchout.ini", aside = dir / "punchout.ini.edited";
            const auto long_ago = std::filesystem::last_write_time(file) - std::chrono::hours(24);
            std::filesystem::last_write_time(file, long_ago);
            const auto then = std::filesystem::last_write_time(file);
            check(punchout::save_settings(dir, changed) && std::filesystem::last_write_time(file) == then, "settings that didn't change aren't written again");
            {
                std::ofstream edit(file, std::ios::app | std::ios::binary);
                edit << "# my own line\n";
            }
            punchout::Settings next = changed;
            next.volume = 61;
            check(punchout::save_settings(dir, next) && std::filesystem::exists(aside), "an edit made while the game ran is kept as punchout.ini.edited");
            std::string kept;
            {
                std::ifstream in(aside, std::ios::binary);  // (closed before it is removed: Windows)
                kept.assign(std::istreambuf_iterator<char>(in), {});
            }
            check(kept.find("# my own line") != std::string::npos && punchout::load_settings(dir).volume == 61, "with the edit in it, and the new settings in the file");
            std::filesystem::remove(aside);
            next.volume = 62;
            check(punchout::save_settings(dir, next) && !std::filesystem::exists(aside), "the game's own changes aren't taken for an edit");
        }
        {
            punchout::Settings s2 = punchout::default_settings();
            check(punchout::changed_settings(s2).empty(), "the defaults have nothing changed");
            s2.volume = 40, s2.sound_device = "Alex's headphones";
            const auto lines = punchout::changed_settings(s2);
            check(lines.size() == 2 && lines[0] == "controls.sound_device = (set)" && lines[1] == "controls.volume = 40",
                  "a report has the changed settings, and no device's own name");
        }
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    {
        // A data folder named outside the system's code page, as a Japanese or
        // accented user name makes %LOCALAPPDATA%: the file is written and read there.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"punchout_settings_test_設定_Ærø";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        punchout::Settings changed = punchout::load_settings(dir);
        check(changed.first_start && !punchout::load_settings(dir).first_start, "the first start is known, once");
        check(std::filesystem::exists(dir / "punchout.ini"), "the defaults are written in a Unicode-named folder");
        changed.look = qilin::host::Look::crt;
        check(punchout::save_settings(dir, changed) && punchout::load_settings(dir).look == qilin::host::Look::crt &&
                  !std::filesystem::exists(dir / "punchout.ini.tmp"),
              "saving, then loading, in a Unicode-named folder");
        {
            const auto old_temporary = dir / "punchout.ini.tmp";
            std::filesystem::create_directory(old_temporary);
            check(punchout::save_settings(dir, changed) && std::filesystem::is_directory(old_temporary),
                  "saving uses a fresh temporary without consuming an existing .tmp path");
            std::filesystem::remove(old_temporary);
        }
        {
            // punchout.ini held for a moment while it's replaced (a virus scanner or the search indexer reading
            // it, as they do a file just written; the C runtime's open doesn't share deletion, as theirs
            // don't): the save waits for it. (It failed at once.)
            auto held = std::make_unique<std::ifstream>(dir / "punchout.ini", std::ios::binary);
            check(held->is_open(), "punchout.ini is opened as a scanner would");
            std::thread release([&held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                held.reset();
            });
            punchout::Settings held_change = changed;
            held_change.volume = 37;
            const bool saved = punchout::save_settings(dir, held_change);
            release.join();
            check(saved && punchout::load_settings(dir).volume == 37 && !std::filesystem::exists(dir / "punchout.ini.tmp"),
                  "a save over punchout.ini held for a moment waits for it and is written");
        }
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    check(error_of("[controls]\na = pad:A\na = pad:B\n").rfind("line 3: 'a' is set twice", 0) == 0, "a control set twice");
    check(error_of("[controls]\r\na = pad:A\r\n").empty(), "Windows line endings");

    check(error_of("[controls]\ncontroller1 = same\ncontroller2 = same\n").find("same explicit controller") != std::string::npos,
          "one device cannot be assigned to both players");
    check(error_of("[controls]\nstick_threshold = 0\n").find("from 5 to 95") != std::string::npos, "stick threshold range");
    check(error_of("[controls]\nvolume = 101\n").find("from 0 to 100") != std::string::npos, "volume range");
    {
        punchout::Settings s;
        std::string e;
        check(d.sound_latency_ms == 40 && punchout::parse_settings("[controls]\nsound_latency = 12\n", s, e) && s.sound_latency_ms == 12,
              "sound latency: 40 ms by default (as before the setting), any from 10");
    }
    check(error_of("[controls]\nsound_latency = 9\n").find("from 10 to 200") != std::string::npos &&
              error_of("[controls]\nsound_latency = 201\n").find("from 10 to 200") != std::string::npos,
          "sound latency's range");
    check(error_of("[display]\nvsync = true\nVSYNC = false\n").find("set twice") != std::string::npos, "duplicate scalar settings rejected");
    {
        // Low latency (Billy Hatcher's): on by default, a switch, and the display is told.
        punchout::Settings s;
        std::string e;
        check(s.low_latency && punchout::parse_settings("[display]\nlow_latency = false\n", s, e) && !s.low_latency, "low latency: on by default, off when set");
        check(error_of("[display]\nlow_latency = 1\n").find("low_latency is true or false") != std::string::npos, "low latency is a switch");
        check(!punchout::picture_of(s).low_latency, "and the display is told");
    }
    {
        // The texture LOD bias (Billy Hatcher's): none by default, in quarters, read back as written.
        punchout::Settings s, back;
        std::string e;
        check(punchout::Settings{}.lod_bias == 0 && punchout::settings_text(punchout::Settings{}).find("\ntexture_lod_bias = 0\n") != std::string::npos,
              "no LOD bias by default");
        check(punchout::parse_settings("[display]\ntexture_lod_bias = -0.75\n", s, e) && s.lod_bias == -3 &&
                  punchout::parse_settings(punchout::settings_text(s), back, e) && back.lod_bias == -3 &&
                  punchout::settings_text(s).find("\ntexture_lod_bias = -0.75\n") != std::string::npos,
              "texture_lod_bias reads in quarters, and reads back as written");
        check(punchout::parse_settings("[display]\ntexture_lod_bias = 2\n", s, e) && s.lod_bias == 8, "a whole number of levels");
        for (const char* bad : {"0.3", "2.25", "-3", "x", "nan", ""})
            check(error_of(std::string("[display]\ntexture_lod_bias = ") + bad + "\n").find("in quarters") != std::string::npos,
                  "a LOD bias out of range or between quarters");
    }
    check(error_of("\xEF\xBB\xBF[display]\ninternal_scale = AUTO\n").empty(), "BOM and case-insensitive auto");
    {
        // A name with a # in it is a comment's start unless the value is in quotes; "" is a quote there.
        punchout::Settings s;
        std::string e;
        check(punchout::parse_settings("[display]\ngpu = Radeon (#2)\n", s, e) && s.gpu == "Radeon (", "a # outside quotes starts a comment");
        check(punchout::parse_settings("[display]\ngpu = \"Radeon (#2)\"   # the second one\nmonitor = \"  LG \"\"27\"\" #1 \"\n", s, e) &&
                  s.gpu == "Radeon (#2)" && s.monitor == "  LG \"27\" #1 ",
              "a quoted value keeps its #, its quotes and its outer spaces");
        check(error_of("[display]\ngpu = \"Radeon #2\n").rfind("line 2: a value that opens with a quote needs its closing quote", 0) == 0,
              "a quote left open");
        check(error_of("[display]\ngpu = \"Radeon\" 2\n").find("unexpected text after the closing quote") != std::string::npos,
              "text after a closing quote");
        // Names from drivers can hold a #, or end in a tab: quoted, so reading doesn't cut or trim them.
        punchout::Settings named = d, back;
        named.gpu = "AMD Radeon #2", named.monitor = "Dell\v", named.controller1 = "\tUSB pad\t", named.controller2 = "say \"pad\"";
        check(punchout::parse_settings(punchout::settings_text(named), back, e) && same(back, named),
              "names with a #, quotes or white space at their ends read back as written");
    }
    {
        // A mistake leaves nothing behind: the lines before and after it read, and it keeps its default.
        std::vector<std::string> errors;
        const punchout::Settings kept = punchout::parse_settings_keeping_going(
            "[display]\nlook = crt\nvsync = maybe\nanisotropy = 3\n[nonsense]\nvolume = 3\n[controls]\nvolume = 40\n"
            "a = key:Q, pad:Nope\none = key:W\ncontroller1 = same\ncontroller2 = same\n", errors);
        check(kept.look == qilin::host::Look::crt && kept.vsync == d.vsync && kept.anisotropy == d.anisotropy && kept.volume == 40 &&
                  kept.controls[punchout::kCtlA].size() == d.controls[punchout::kCtlA].size() &&
                  kept.controls[punchout::kCtlOne].size() == 1 && kept.controls[punchout::kCtlOne][0].key == "W" &&
                  kept.controller1 == "same" && kept.controller2.empty(),
              "past its mistakes, every line that reads is kept; the others (and a whole unknown section) are the defaults");
        check(errors.size() == 5 && errors[0].rfind("line 3: vsync is true or false", 0) == 0, "and each mistake is told with its line: five of them");
        check(error_of("[console]\nlanguage = 9\n").rfind("line 2: language is 1 (English)", 0) == 0, "one sentence for one mistake");
    }
    {
        // The last good copy, for a file a power cut emptied; a file the player removed is still the defaults.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"punchout_settings_test_設定_good";
        dir += "-" + std::to_string(std::random_device{}());
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        punchout::Settings changed = d;
        changed.look = qilin::host::Look::crt;
        changed.volume = 40;
        check(punchout::save_settings(dir, changed) && same(punchout::load_settings(dir), changed) && qilin::rt::wait_for_files() &&
                  std::filesystem::exists(dir / "punchout.ini.good"),
              "a file that read whole is kept as the last good one");
        const std::string whole = punchout::settings_text(changed);
        const size_t split = whole.size() / 2;
        const std::string holed = whole.substr(0, split) + std::string(whole.size() - split, '\0'), cut = whole.substr(0, whole.find("[controls]") + 5);
        for (const std::string& left : {std::string(), std::string(4096, '\0'), std::string("\r\n"), holed, cut}) {
            { std::ofstream(dir / "punchout.ini", std::ios::binary) << left; }
            std::vector<std::string> told;
            check(same(punchout::load_settings(dir, &told), changed) && told.size() == 1 && same(punchout::load_settings(dir), changed) &&
                      qilin::rt::wait_for_files(),
                  "an emptied or cut punchout.ini is read from its last good copy, and written back");
        }
        { std::ofstream(dir / "punchout.ini", std::ios::binary) << "[controls]\nvolume = 70"; }
        check(punchout::load_settings(dir).volume == 70 && qilin::rt::wait_for_files(), "a short file of the player's own is no torn one");
        std::filesystem::remove(dir / "punchout.ini");
        check(same(punchout::load_settings(dir), d), "a file the player removed: the defaults");
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    {
        // The file with mistakes: the game starts, the file as it was is kept beside it, and a clean one written.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"punchout_settings_test_設定_bad";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\n[controls]\nvolume = 40\nplus = key:F1\n";
        { std::ofstream(dir / "punchout.ini", std::ios::binary) << broken; }
        std::vector<std::string> problems;
        const punchout::Settings kept = punchout::load_settings(dir, &problems);
        check(kept.look == qilin::host::Look::crt && kept.vsync == d.vsync && kept.volume == 40 &&
                  kept.controls[punchout::kCtlPlus].size() == d.controls[punchout::kCtlPlus].size(),
              "a file with mistakes doesn't stop the start: its good lines are kept");
        check(!problems.empty() && problems[0].find("2 lines") != std::string::npos && problems[0].find("punchout.ini.bad") != std::string::npos,
              "and the problems are told: two of them");
        check(std::filesystem::exists(dir / "punchout.ini.bad") && [&] {
                  std::ifstream in(dir / "punchout.ini.bad", std::ios::binary);
                  return std::string(std::istreambuf_iterator<char>(in), {}) == broken;
              }(),
              "the file as it was is kept as punchout.ini.bad");
        std::string e;
        punchout::Settings reread;
        check([&] {
                  std::ifstream in(dir / "punchout.ini", std::ios::binary);
                  return punchout::parse_settings(std::string(std::istreambuf_iterator<char>(in), {}), reread, e) && same(reread, kept);
              }(),
              "and punchout.ini is written back clean");
        // A folder nothing can be written in (here: "inside" a file): the defaults, and the game goes on.
        { std::ofstream(dir / "not-a-folder") << "x"; }
        problems.clear();
        const punchout::Settings unwritable = punchout::load_settings(dir / "not-a-folder", &problems);
        check(same(unwritable, d) && !problems.empty(), "a folder that can't be written: the defaults, without stopping, and said");
        check(!punchout::save_settings(dir / "not-a-folder", kept), "and saving there says it failed");
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    {  // The window, pausing, the cursor, the stick and the pointer's speed, the packs' options.
        punchout::Settings s;
        std::string e;
        const bool ok = punchout::parse_settings(
            "[display]\nwindow_width = 1600\nwindow_height = 900\nwindow_x = -1200\nwindow_y = 40\nwindow_maximized = true\n"
            "pause_unfocused = true\nhide_cursor = always\ntexture_dump_mips = true\ntexture_preload = true\n"
            "[controls]\npause_on_disconnect = false\nstick_as_cross = false\npointer_speed = 250\nnunchuk = true\nbalance_board = true\n",
            s, e);
        check(ok && s.window_width == 1600 && s.window_height == 900 && s.window_x == -1200 && s.window_y == 40 && s.window_maximized &&
                  s.pause_unfocused && s.hide_cursor == punchout::HideCursor::always && s.texture_dump_mips && s.texture_preload &&
                  !s.pause_on_disconnect && !s.stick_as_cross && s.pointer_speed == 250 && s.nunchuk && s.balance_board,
              ("the new keys are read: " + e).c_str());
        punchout::Settings back;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && same(back, s), "and written back the same");
        const punchout::Settings fresh = punchout::default_settings();
        check(fresh.window_width == 0 && fresh.window_x == punchout::kWindowCentered && !fresh.pause_unfocused &&
                  fresh.hide_cursor == punchout::HideCursor::idle && fresh.pause_on_disconnect && fresh.stick_as_cross && fresh.pointer_speed == 100 && !fresh.nunchuk && !fresh.balance_board,
              "their defaults: the old window, no pausing when away, the cursor hidden when idle, the stick as the cross");
        check(punchout::parse_settings("[display]\nwindow_x = center\nwindow_width = 0\n", back, e) &&
                  back.window_x == punchout::kWindowCentered && back.window_width == 0,
              "center and 0 read as the defaults");
        check(error_of("[display]\nwindow_x = 40000\n").find("window_x is center or a whole number") != std::string::npos &&
                  error_of("[display]\nwindow_width = 100\n").find("window_width is a whole number from 320") != std::string::npos &&
                  error_of("[display]\nhide_cursor = sometimes\n").find("hide_cursor is idle, always or never") != std::string::npos &&
                  error_of("[controls]\npointer_speed = 500\n").find("pointer_speed is a whole number from 25 to 400") != std::string::npos,
              "their mistakes are said");
    }
    {  // The presets and the pad's layouts.
        punchout::Settings s = punchout::default_settings();
        check(punchout::apply_preset(s, "desktop") && s.scale == 0 && s.anisotropy == 16 && s.msaa == 4, "the desktop preset");
        check(punchout::apply_preset(s, "low-end") && s.scale == 1 && s.anisotropy == 1 && s.msaa == 1 && s.true_color, "the low-end preset");
        s.vsync = false, s.frame_rate = punchout::FrameRate::display, s.fsr3 = punchout::Fsr3::native, s.fsr3_frame_generation = true;
        check(punchout::apply_preset(s, "low-end") && s.frame_rate == punchout::FrameRate::original && s.fsr3 == punchout::Fsr3::off &&
                  !s.fsr3_frame_generation && !s.vsync, "low-end: nothing drawn between frames; vsync as the player has it");
        check(!punchout::apply_preset(s, "ultra"), "no other preset");
        const auto pads = [&](punchout::Control c) {
            std::vector<uint32_t> out;
            for (const punchout::Binding& b : s.controls[c])
                if (b.kind == punchout::Binding::kPad) out.push_back(b.pad);
            return out;
        };
        const auto keys = [&](punchout::Control c) {
            size_t n = 0;
            for (const punchout::Binding& b : s.controls[c]) n += b.kind != punchout::Binding::kPad;
            return n;
        };
        s.controls[punchout::kCtlHome].push_back({punchout::Binding::kPad, qilin::host::kPadLB, {}});  // (LB on HOME: the layout takes it)
        check(punchout::apply_pad_layout(s, punchout::PadLayout::shoulders) &&
                  pads(punchout::kCtlOne) == std::vector<uint32_t>{qilin::host::kPadLB, qilin::host::kPadLT} &&
                  pads(punchout::kCtlTwo) == std::vector<uint32_t>{qilin::host::kPadRB, qilin::host::kPadRT} &&
                  pads(punchout::kCtlA).size() == 4 && pads(punchout::kCtlHome) == std::vector<uint32_t>{qilin::host::kPadGuide},
              "the shoulders layout: punches on the shoulders and triggers, LB taken from HOME");
        check(keys(punchout::kCtlOne) == 1 && keys(punchout::kCtlA) == 3, "the keys and the mouse stay");
        check(punchout::apply_pad_layout(s, punchout::PadLayout::sides) && pads(punchout::kCtlOne) == std::vector<uint32_t>{qilin::host::kPadX} &&
                  pads(punchout::kCtlTwo) == std::vector<uint32_t>{qilin::host::kPadB},
              "the sides layout: X left, B right");
        check(punchout::apply_pad_layout(s, punchout::PadLayout::standard) && pads(punchout::kCtlOne) == std::vector<uint32_t>{qilin::host::kPadB} &&
                  pads(punchout::kCtlTwo) == std::vector<uint32_t>{qilin::host::kPadA} &&
                  pads(punchout::kCtlA) == std::vector<uint32_t>{qilin::host::kPadX, qilin::host::kPadY},
              "the standard layout: the defaults' punches");
        std::string e;
        punchout::Settings back;
        check(punchout::parse_settings(punchout::settings_text(s), back, e) && same(back, s), "a layout's settings read back");
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
catch (const std::filesystem::filesystem_error& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
