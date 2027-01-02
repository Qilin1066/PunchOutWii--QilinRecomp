// The settings menu's pages drawn (nowhere: no window, no graphics card) in its five languages at a
// phone's, a tablet's and a computer's size: no row wider than the window, no window past the screen's
// edge or under a phone's cutout. A failure names the size, the language and the page. Built twice:
// punchout_menu_layout_phone_test has QILIN_MENU_HANDHELD, a phone's or tablet's pages.
#include "../src/menu.cpp"
#include "qilin/host/player_light.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <memory>

#include <imgui_internal.h>

// The host's display, as far as the menu asks it.
namespace qilin::host {
struct Display::Impl {
    Gpu gpu;
    FrameTimes times;
    Picture picture;
    std::string note = "fullscreen at 3840x2160 120.00 Hz: the desktop's 144.00 Hz isn't a multiple of 60 Hz (frames would be uneven)";
    std::string name = "NVIDIA GeForce RTX 4070 SUPER";
    std::vector<std::string> refused = {"Nintendo Switch Pro Controller"};
};
Display::Display(const Options&) : impl_(std::make_unique<Impl>()) {
    impl_->gpu.max_anisotropy = 16;
}
Display::~Display() = default;
void Display::set_overlay(std::function<void(VkCommandBuffer)>) {}
void Display::set_event_hook(std::function<bool(const void*)>) {}
void Display::set_pad_filter(std::function<uint32_t(uint32_t, uint32_t)>) {}
void* Display::sdl_window() const { return nullptr; }
Gpu& Display::gpu() { return impl_->gpu; }
VkFormat Display::swap_format() const { return VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return 3; }
const FrameTimes& Display::frame_times() const { return impl_->times; }
const std::string& Display::mode_note() const { return impl_->note; }
const std::string& Display::device_name() const { return impl_->name; }
uint32_t Display::buttons_for_menu() const { return 0; }
int Display::joined_pads() const { return 0; }
uint32_t Display::pad_id(int place) const { return uint32_t(place) + 1; }
std::vector<Display::Controller> Display::controllers() const { return {{"a", "Xbox Wireless Controller", 1}, {"b", "DualSense Edge Wireless Controller", 2}}; }
const std::vector<std::string>& Display::refused_pads() { return impl_->refused; }
void Display::reset_player_order() {}
bool Display::focused() const { return true; }
bool Display::cursor_hidden() const { return false; }
bool Display::fsr_available() const { return true; }
std::vector<std::string> Display::monitors() const { return {"DELL U2723QE", "LG TV"}; }
void Display::move_to(const std::string&) {}
bool Display::fullscreen() const { return true; }
void Display::set_fullscreen(bool) {}
void Display::set_picture(const Picture&) {}
}  // namespace qilin::host

namespace punchout {

// The game behind the menu.
void request_pause(bool) {}
bool game_parked() { return true; }
bool save_under_way(std::chrono::milliseconds) { return false; }
[[noreturn]] void restart_program() { std::exit(1); }
void request_player_pause(bool) {}
namespace interp {
bool supported() { return true; }
}  // namespace interp

struct Screen {
    const char* name;
    float w, h;  // what the system leaves free (a phone's cutout taken off)
    float dpi;
};

struct MenuLayoutTest {
    int failures = 0, drawn = 0;

    // The notices, and what ending the program lets go: no picture needed.
    void rules() {
        const auto check = [&](bool ok, const char* what) {
            if (!ok) std::printf("FAIL %s\n", what), ++failures;
        };
        qilin::host::Display display({});
        Settings s = default_settings();
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        ::ImGui::CreateContext();
        menu.disc_away(true);
        const std::string away = menu.banner_;
        check(!away.empty() && SDL_GetTicks() < menu.banner_until_, "the disc's folder away is said");
        menu.notify("Sound off.", 60'000);
        menu.disc_away(true);
        check(menu.banner_ == "Sound off.", "another notice is shown for its time");
        menu.banner_until_ = 0;
        menu.disc_away(true);
        check(menu.banner_ == away && SDL_GetTicks() < menu.banner_until_, "and then it is said again");
        menu.disc_away(false);
        const std::string back = menu.banner_;
        check(back != away, "the folder back is said");
        menu.notify("Sound on.", 60'000);
        menu.disc_away(false);
        check(menu.banner_ == "Sound on.", "once only");
        // Why the game stands still, beside a notice: neither takes the other away.
        menu.notify("Sound on.", 60'000);
        menu.pause_note("Paused: another window is in front.");
        check(menu.banner_ == "Sound on." && SDL_GetTicks() < menu.banner_until_ && !menu.pause_note_.empty(), "a pause leaves the notice there is");
        menu.notify("Sound off.", 60'000);
        check(menu.pause_note_ == "Paused: another window is in front.", "a notice leaves the pause's reason");
        menu.pause_note("");
        check(menu.banner_ == "Sound off." && SDL_GetTicks() < menu.banner_until_ && menu.pause_note_.empty(), "the game going on leaves the notice");
        menu.restart_wait_.begin(SDL_GetTicks());
        menu.player_paused_ = true;
        menu.close_now();
        check(!menu.restarting() && !menu.player_paused(), "the program ending lets the game run on");
        {   // The save copied out of a data folder whose copies' names pass Windows' limit.
            namespace fs = std::filesystem;
            const fs::path top = fs::temp_directory_path() / ("punchout-export-" + std::to_string(std::random_device{}()));
            fs::path deep = top;
            while (deep.native().size() < 185) deep /= "a folder in a folder";
            const fs::path root = qilin::long_folder(deep), save = root / "nand" / "title" / "00010000" / "52375050" / "data";
            fs::create_directories(save);
            std::ofstream(save / "a save of the game.dat", std::ios::binary) << "saved";
            Menu far_down(display, s, deep);
            const std::string said = far_down.export_save();
            unsigned copies = 0;
            std::error_code ec;
            for (fs::directory_iterator it(root / "save-exports", ec), end; !ec && it != end; it.increment(ec))
                copies += fs::is_regular_file(it->path() / "data" / "a save of the game.dat");
            check(copies == 1, ("the save is copied out of a long data folder: " + said).c_str());
            fs::path whole = root;
            while (whole.filename() == "a folder in a folder") whole = whole.parent_path();
            fs::remove_all(whole, ec);
        }
    }

    // The seconds counted before the game goes on, and the practice speed.
    void counting() {
        const auto check = [&](bool ok, const char* what) {
            if (!ok) std::printf("FAIL %s\n", what), ++failures;
        };
        namespace fs = std::filesystem;
        ::ImGui::CreateContext();
        const fs::path folder = fs::temp_directory_path() / ("punchout-count-" + std::to_string(std::random_device{}()));
        fs::create_directories(folder);
        {
            qilin::host::Display display({});
            Settings s = default_settings();
            Menu menu(display, s, folder);
            menu.ok_ = true;
            s.count_down = 2;
            menu.open_ = true;
            menu.close();
            check(menu.counting() && menu.open_ && menu.count_left() == 2, "the menu closed: two seconds are counted, the game still at rest");
            menu.request_toggle();
            check(!menu.counting() && menu.open_, "asked for again meanwhile, the menu is there");
            menu.close();
            menu.count_until_ = SDL_GetTicks();
            check(menu.counting() && menu.count_left() == 0, "then the count is over");
            menu.close(true);
            check(!menu.counting() && !menu.open_, "and the game goes on");
            menu.toggle_rest();
            check(menu.player_paused() && !menu.counting(), "a pause is at once");
            menu.toggle_rest();
            check(menu.player_paused() && menu.counting(), "its end is counted");
            menu.toggle_rest();
            check(menu.player_paused() && !menu.counting(), "and stopped by the key again");
            s.count_down = 0;
            menu.toggle_rest();
            check(!menu.player_paused(), "without a count, on at once");
            menu.step_volume(-5);
            check(s.volume == default_settings().volume - 5, "quieter");
            s.muted = true, menu.step_volume(5);
            check(!s.muted, "louder brings the sound back");
            check(!menu.practising(), "no practice speed at the start");
            menu.toggle_practice();
            check(menu.practising(), "and on by its key");
            const auto pads = display.controllers();
            check(menu.change_places(true) && s.controller1 == pads[1].key && s.controller2 == pads[0].key, "two players with each other's controllers");
            const std::string before = menu.at_start_;
            s.language = s.language == 1 ? 2 : 1;
            check(!before.empty() && menu.read_at_start() != before, "a language the game hasn't read yet offers a restart");
        }
        std::error_code ec;
        fs::remove_all(folder, ec);
    }

    // A controller's light is its player's, and a window's size from the list fits the screen in the picture's shape.
    void lights_and_window() {
#if !defined(QILIN_MENU_HANDHELD)
        const auto want = [&](bool ok, const char* what) {
            if (!ok) std::printf("FAIL %s: %s\n", what, SDL_GetError()), ++failures;
        };
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy,offscreen");
        want(SDL_InitSubSystem(SDL_INIT_VIDEO), "SDL's video");
        if (SDL_Window* const window = SDL_CreateWindow("a test", 320, 240, SDL_WINDOW_HIDDEN)) {
            int w = 0, h = 0;
            resize_window(window, 480, 480, 16.0f / 9.0f), SDL_SyncWindow(window), SDL_GetWindowSize(window, &w, &h);
            want(h == 480 && w == 853, "853 x 480 from the list");
            resize_window(window, 1440, 1440, 16.0f / 9.0f), SDL_SyncWindow(window), SDL_GetWindowSize(window, &w, &h);
            SDL_Rect room{};
            want(SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &room) && w <= room.w && h <= room.h && std::abs(w * 9 - h * 16) <= 32, "no larger than the screen, its shape kept");
            SDL_DestroyWindow(window);
        } else {
            want(false, "a window");
        }
        want(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL's controllers");
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD, desc.naxes = SDL_GAMEPAD_AXIS_COUNT, desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT, desc.name = "A controller";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        if (SDL_Gamepad* const one = id ? SDL_OpenGamepad(id) : nullptr) {
            qilin::host::PlayerLight light;
            SDL_SetGamepadPlayerIndex(one, 0);
            light.show(one, -1);
            want(SDL_GetGamepadPlayerIndex(one) == 0, "nobody's yet: as the system lit it");
            light.show(one, 1);
            want(SDL_GetGamepadPlayerIndex(one) == 1, "player two's");
            light.show(one, -1);
            want(SDL_GetGamepadPlayerIndex(one) == -1, "nobody's any more");
            SDL_CloseGamepad(one);
        } else {
            want(false, "a virtual controller");
        }
        SDL_DetachVirtualJoystick(id), SDL_QuitSubSystem(SDL_INIT_GAMEPAD), SDL_QuitSubSystem(SDL_INIT_VIDEO);
#endif
    }

    void run(const Screen& screen, unsigned language) {
        Settings s = default_settings();
        s.menu_language = language;
        qilin::host::Display display({});
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        qilin::text::choose_language(language);  // (without a window the menu doesn't)
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = ImVec2(screen.w, screen.h);
        menu.dpi_ = screen.dpi, menu.size_ = s.menu_size;
        scale_style(screen.dpi, s.menu_size);
        menu.open_ = menu.history_loaded_ = menu.sound_devices_loaded_ = true;
        menu.save_history_ = {{{}, "Game save: 2026-12-24 18:03:22 (1 of 2)"}, {{}, "Wii data: 2026-12-24 17:55:01"}};
        menu.sound_devices_ = {"Speakers (Realtek High Definition Audio)"};
        menu.note_ = "Pad paddle P1 moved here from A.";

        // A few frames (a window's size settles over two), then every window's.
        const auto page = [&](const char* name, const std::function<void()>& before, bool hint = false) {
            for (int frame = 0; frame < 6; ++frame) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                if (frame == 1 && before) before();
                if (hint) menu.draw_hint();
                else menu.draw_menu();
                ::ImGui::Render();
                if (auto* textures = ::ImGui::GetDrawData()->Textures)
                    for (ImTextureData* t : *textures)
                        if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
            }
            ++drawn;
            const auto fail = [&](const ImGuiWindow& w, const char* what, float is, float room) {
                std::printf("FAIL %s, %s, %s: %s %s (%.0f of %.0f)\n", screen.name, qilin::text::kLanguages[language - 1].name, name, w.Name, what, double(is), double(room));
                ++failures;
            };
            for (const ImGuiWindow* w : ::ImGui::GetCurrentContext()->Windows) {
                if (!w->Active || w->Hidden) continue;
                if (w->ContentSize.x > w->WorkRect.GetWidth() + 1) fail(*w, "has a row wider than it", w->ContentSize.x, w->WorkRect.GetWidth());
                if (w->Flags & ImGuiWindowFlags_ChildWindow || w->Size.x < 60) continue;
                if (w->Pos.x < -0.5f || w->Pos.x + w->Size.x > screen.w + 0.5f) fail(*w, "is past the screen's side", w->Pos.x + w->Size.x, screen.w);
                if (w->Pos.y < -0.5f || w->Pos.y + w->Size.y > screen.h + 0.5f) fail(*w, "is past the screen's top or foot", w->Pos.y + w->Size.y, screen.h);
            }
        };
        const auto tab = [](int index) {
            return [index] {
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b)
                    if (auto* bar = bars.TryGetMapData(b); bar && index < bar->Tabs.Size) ::ImGui::TabBarQueueFocus(bar, &bar->Tabs[index]);
            };
        };
        // Pressed as by a click: `label` on the menu, or on page `index`.
        const auto press = [](const char* label) {
            return [label] { ::ImGui::ActivateItemByID(::ImGui::FindWindowByName("Settings")->GetID(qilin::widgets::named(label).c_str())); };
        };
        const auto press_on = [](int index, const char* label) {
            return [index, label] {
                // (Each page is a window of its own within the menu's, named by its tab.)
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b)
                    if (auto* bar = bars.TryGetMapData(b); bar && index < bar->Tabs.Size) {
                        char name[64];
                        std::snprintf(name, sizeof name, "Settings/##page_%08X", ImHashStr("##page", 0, bar->Tabs[index].ID));
                        if (ImGuiWindow* w = ::ImGui::FindWindowByName(name)) ::ImGui::ActivateItemByID(w->GetID(qilin::widgets::named(label).c_str()));
                    }
            };
        };
        const auto asked = [&](const char* what) {
            if (::ImGui::GetCurrentContext()->OpenPopupStack.Size != 1) std::printf("FAIL the question didn't open: %s\n", what), ++failures;
            ::ImGui::ClosePopupToLevel(0, false);
        };
        page("the hint", {}, true);
        {   // The buttons held, over the picture: the held ones lit, all of it on the screen, a row a player.
            const auto lit = [&](uint32_t one, uint32_t two, bool second) {
                menu.set_held(one, two, second);
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame(), menu.draw_held(), ::ImGui::Render();
                int corners = 0;
                const ImDrawData* data = ::ImGui::GetDrawData();
                for (const ImDrawList* list : data->CmdLists)
                    for (const ImDrawVert& v : list->VtxBuffer) {
                        corners += v.col == IM_COL32(255, 196, 0, 235);
                        if (v.pos.x < -1 || v.pos.y < -1 || v.pos.x > screen.w + 1 || v.pos.y > screen.h + 1) return -1;
                    }
                return corners;
            };
            const int none = lit(0, 0, false), one = lit(1u << kCtlOne, 0, false), three = lit(1u << kCtlUp | 1u << kCtlOne, 1u << kCtlTwo, true);
            if (none != 0 || one <= 0 || three != 3 * one) std::printf("FAIL %s: the buttons held (%d, %d, %d)\n", screen.name, none, one, three), ++failures;
        }
        menu.notify("The settings couldn't be saved: they last until the game closes. Check that the data folder can be\nwritten (not read-only, nor held by a sync or backup program, with some disk space free):\nC:/Users/Player/Saved Games/Game", 60000);
        page("a notice", {}, true);
        page("Controls", {});
        s.second_player = 2;
        page("Controls, two players", {});
        page("Controls, back to the defaults", press_on(0, "Back to the defaults"));
        asked("the controls");
        page("Display", tab(1));
        s.look = qilin::host::Look::crt, s.fsr = true, s.msaa = 4, s.scale = 3, s.frame_rate = FrameRate::custom, s.hud_placement = HudPlacement::custom;
        page("Display, a television", {});
        page("Game", tab(2));
        page("Game, previous saves", press_on(2, "Previous saves"));
        page("Quit?", press("Quit the game"));
        asked("quit");
        ::ImGui::DestroyContext();
    }

    // The menu, just opened, and its question answer the first press of a key or of a controller's button, the question
    // with its first answer, whatever opened it and whatever the mouse did before; what was held as the menu came up
    // presses nothing.
    void first_press() {
        Settings s = default_settings();
        s.menu_language = 1;
        qilin::host::Display display({});
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        qilin::text::choose_language(1);  // (without a window the menu doesn't)
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = ImVec2(1280, 800);
        menu.dpi_ = 1.0f, menu.size_ = s.menu_size;
        scale_style(1.0f, s.menu_size);
        menu.open_ = menu.history_loaded_ = menu.sound_devices_loaded_ = true;
        menu.save_history_ = {{{}, "Game save: 2026-12-24 18:03:22 (1 of 2)"}, {{}, "Wii data: 2026-12-24 17:55:01"}};
        menu.sound_devices_ = {"Speakers (Realtek High Definition Audio)"};
        menu.note_ = "Pad paddle P1 moved here from A.";

        const ImGuiContext& g = *::ImGui::GetCurrentContext();
        const auto frames = [&](int count) {
            for (; count; --count) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                menu.draw_menu();
                ::ImGui::Render();
                if (auto* textures = ::ImGui::GetDrawData()->Textures)
                    for (ImTextureData* t : *textures)
                        if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
            }
        };
        const auto tap = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true), frames(2);
            io.AddKeyEvent(key, false), frames(2);
        };
        const auto click = [&](float x, float y) {
            io.AddMousePosEvent(x, y), frames(2);
            io.AddMouseButtonEvent(0, true), frames(2);
            io.AddMouseButtonEvent(0, false), frames(2);
        };
        const auto visit = [&] {  // as tick() and close() begin and end one
            menu.close_asked_ = menu.quit_ = false;
            ::ImGui::SetWindowFocus(nullptr);
            io.ClearInputKeys(), io.ClearInputMouse();
            menu.focus_next_ = true;
        };
        const char* const kWays[] = {"the mouse", "the mouse, then moved", "the mouse, then clicked beside", "a key"};
        for (const ImGuiKey press : {ImGuiKey_Enter, ImGuiKey_GamepadFaceDown}) {
            const auto fail = [&](const char* where, const char* what) { std::printf("FAIL %s, %s: %s\n", where, ::ImGui::GetKeyName(press), what), ++failures; };
            for (int way = 0; way < 4; ++way) {
                visit(), frames(4);
                const ImGuiID quit = ::ImGui::FindWindowByName("Settings")->GetID(qilin::widgets::named("Quit the game").c_str());
                if (way == 3) {
                    for (int k = 0; k < 6 && g.NavId != quit; ++k) tap(k % 3 == 2 ? ImGuiKey_UpArrow : ImGuiKey_RightArrow);
                    if (g.NavId == quit) tap(ImGuiKey_Enter);
                } else {
                    bool found = false;  // (its place on the page's first lines, from the right)
                    for (float y = 14; y < 120 && !found; y += 14)
                        for (float x = 1270; x > 300 && !found; x -= 24) io.AddMousePosEvent(x, y), frames(1), found = g.HoveredId == quit;
                    click(io.MousePos.x, io.MousePos.y);
                }
                frames(3);
                if (g.OpenPopupStack.Size != 1) {
                    fail(kWays[way], "the question isn't there");
                    continue;
                }
                if (way == 1) io.AddMousePosEvent(300, 500), frames(2), io.AddMousePosEvent(320, 510), frames(2);
                if (way == 2) {
                    const ImGuiWindow& w = *g.OpenPopupStack[0].Window;
                    click(w.Pos.x + w.Size.x / 2, w.Pos.y + 4), click(5, 795);
                }
                if (!g.NavCursorVisible) fail(kWays[way], "no answer is highlighted");
                tap(press);
                if (menu.quit_) fail(kWays[way], "the first press quits");
                if (g.OpenPopupStack.Size) fail(kWays[way], "the first press does nothing"), ::ImGui::ClosePopupToLevel(0, false);
            }
            click(640, 790);  // (no highlight, as a mouse leaves it)
            visit(), io.AddKeyEvent(press, true), frames(30);
            if (menu.close_asked_ || menu.quit_ || g.OpenPopupStack.Size) fail("held as the menu opens", "it presses something");
            io.AddKeyEvent(press, false), frames(2);
            if (!g.NavCursorVisible || !g.NavId) fail("the menu opened", "nothing is highlighted");
        }
        // By a controller alone: LB and RB turn the pages, B answers a question with no, and closes the menu.
        const auto fail = [&](const char* what) { std::printf("FAIL by controller: %s\n", what), ++failures; };
        visit(), frames(4);
        const int first = menu.page_;
        tap(ImGuiKey_GamepadR1), frames(2);
        if (menu.page_ != (first + 1) % 3) fail("RB doesn't turn to the next page");
        tap(ImGuiKey_GamepadL1), frames(2), tap(ImGuiKey_GamepadL1), frames(2);
        if (menu.page_ != (first + 2) % 3) fail("LB doesn't turn back, past the first to the last");
        ::ImGui::ActivateItemByID(::ImGui::FindWindowByName("Settings")->GetID(qilin::widgets::named("Quit the game").c_str()));
        frames(4);
        if (g.OpenPopupStack.Size != 1) fail("the question isn't there");
        tap(ImGuiKey_GamepadFaceRight), frames(2);
        if (g.OpenPopupStack.Size || menu.quit_ || menu.close_asked_) fail("B doesn't just answer the question with no");
        tap(ImGuiKey_GamepadFaceRight), frames(2);
        if (!menu.close_asked_) fail("B doesn't close the menu");
        ++drawn;
    }
};

}  // namespace punchout

int main() {
    using punchout::Screen;
#if defined(QILIN_MENU_HANDHELD)
    // A 2400x1080 phone with its cutout at the left, a 4:3 tablet with its bar at the top, a small tablet.
    constexpr Screen kScreens[] = {{"phone", 2280, 1080, 2.75f}, {"tablet", 2048, 1488, 2.0f}, {"small tablet", 1280, 800, 1.33f}};
#else
    // A small window, a handheld computer, a large monitor at 150%.
    constexpr Screen kScreens[] = {{"960x720", 960, 720, 1.0f}, {"1280x800", 1280, 800, 1.0f}, {"4K", 3840, 2160, 1.5f}};
#endif
    punchout::MenuLayoutTest test;
    test.rules();
    test.counting();
    test.lights_and_window();
    for (const Screen& screen : kScreens)
        for (unsigned language = 1; language <= qilin::text::kLanguages.size(); ++language) test.run(screen, language);
    test.first_press();
    std::printf("%s: %d pages drawn\n", test.failures ? "FAILED" : "ok", test.drawn);
    return test.failures ? 1 : 0;
}
