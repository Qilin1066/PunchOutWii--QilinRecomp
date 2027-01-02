// The settings menu (menu.hpp). Runtime code: no std::format.
#include "menu.hpp"

#include <utility>
#include <array>
#include <chrono>
#include <cmath>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <string>
#include <system_error>
#include <vector>

#include "boot.hpp"
#include "build.hpp"
#include "interp.hpp"
#include "menu_language.hpp"
#include "menu_widgets.hpp"
#include "pad_words.hpp"
#include "os.hpp"
#include "save_history.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/host/image.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"

#ifndef PUNCHOUT_VERSION
#define PUNCHOUT_VERSION "?"
#endif

namespace punchout {
namespace host = qilin::host;
namespace ImGui = qilin::widgets;  // (each text shown is said in the menu's language)

namespace {

constexpr uint64_t kRestAfterMs = 700, kRestingMs = 250;  // the open menu, untouched (tick)
constexpr uint64_t kHintMs = 8000;     // how long the hint shows at the start
constexpr uint64_t kCaptureMs = 6000;  // how long a control waits to be pressed
#if defined(QILIN_IOS)
constexpr const char* kHint = "Back + Start (a keyboard's Esc): settings";
// An iPad has no keys of its own, and there are no touch controls: with
// neither a controller nor a keyboard the game can't be played, and says so
// for as long (tick).
constexpr const char* kNoControls = "Connect a controller to play (Xbox, PlayStation or made for iPhone), or a keyboard";
#elif defined(QILIN_MENU_HANDHELD)
constexpr const char* kHint = "Settings: at the top right (controller: Back + Start)";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
#endif
// (A controller's Start closes the menu too: said, as nothing else did.)
#if defined(QILIN_MENU_HANDHELD)
constexpr const char* kCloseLabel = "Close";
#else
constexpr const char* kCloseLabel = "Close (Esc or Start)";
#endif
constexpr uint64_t kBannerMs = 6000;    // how long a capture's file name shows
constexpr unsigned kCaptureFrames = 4;  // F9: this many pictures in a row
constexpr const char* kLanguages[] = {"", "English", "German", "French", "Spanish", "Italian"};

// ImGui's Vulkan backend loads its functions through volk's loader.
VkInstance g_instance = VK_NULL_HANDLE;
PFN_vkVoidFunction load(const char* name, void*) { return vkGetInstanceProcAddr(g_instance, name); }
void check(VkResult r) {
    if (r < 0) qilin::rt::log("settings menu: Vulkan error %d", int(r));
}

uint32_t lowest_bit(uint32_t v) { return v & (~v + 1); }

// Where the menu draws: the window less what the system covers (an iPad's
// rounded corners, the home indicator's strip, a phone's camera cutout: SDL's safe area; the whole
// window on a desktop), in ImGui's coordinates (the window's).
void usable_area(SDL_Window* window, ImVec2& pos, ImVec2& size) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    pos = vp->WorkPos, size = vp->WorkSize;
#if defined(QILIN_MENU_HANDHELD)
    SDL_Rect safe{};
    if (!window || !SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) return;
    const float x0 = std::max(pos.x, vp->Pos.x + float(safe.x)), y0 = std::max(pos.y, vp->Pos.y + float(safe.y));
    const float x1 = std::min(pos.x + size.x, vp->Pos.x + float(safe.x + safe.w));
    const float y1 = std::min(pos.y + size.y, vp->Pos.y + float(safe.y + safe.h));
    if (x1 > x0 && y1 > y0) pos = ImVec2(x0, y0), size = ImVec2(x1 - x0, y1 - y0);
#else
    (void)window;
#endif
}
// A question over the menu, its words no wider than what is free (after it, end_question).
bool begin_question(SDL_Window* window, const char* name) {
    ImVec2 at, size;
    usable_area(window, at, size);
    return ImGui::begin_question(name, at, size);
}

// The menu's scale: 1.25x, as the other recomps have it, times the display's own.
float menu_scale(SDL_Window* window) {
    float dpi = SDL_GetWindowDisplayScale(window);
    // ImGui's framebuffer scale already accounts for physical pixels per window coordinate.
    const float density = SDL_GetWindowPixelDensity(window);
    if (std::isfinite(density) && density > 0.0f) dpi /= density;
    if (!std::isfinite(dpi) || dpi <= 0.0f) return 1.0f;
#if defined(QILIN_IOS)
    dpi = std::max(1.0f, dpi);
#endif
    return dpi;
}
// The style at that scale, made again from the start (ScaleAllSizes multiplies what is there), and at
// the player's own size of the menu (menu_size, percent).
void scale_style(float dpi, unsigned size) {
    const float main = 1.25f * float(std::clamp(size, kMenuSizeLeast, kMenuSizeMost)) / 100.0f;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(main * dpi);
    style.FontScaleMain = main;
    style.FontScaleDpi = dpi;
    ImGui::GetStyle() = style;
}
// Again when the window has moved to a display with another scale (the menu's own Display
// choice, a drag), or its display's scale was changed: the menu was left at the first one's.
void follow_scale(SDL_Window* window, float& dpi, unsigned& size, unsigned wanted) {
    if (const float now = menu_scale(window); now != dpi || wanted != size) dpi = now, size = wanted, scale_style(now, wanted);
}

// A binding as the menu shows it, a key as the keyboard's layout labels it: the settings keep SDL's
// name for the key's place, a US keyboard's label for it (the same place on any layout), so the
// key labelled A on a French keyboard is "Q" and Z on a German one "Y". The layout's label is
// shown where the menu's font has it (Latin-1), else SDL's name.
std::string input_label(const Binding& b) {
    if (b.kind != Binding::kKey) return binding_label(b);
    const SDL_Scancode place = SDL_GetScancodeFromName(b.key.c_str());
    const char* label = place == SDL_SCANCODE_UNKNOWN ? nullptr : SDL_GetKeyName(SDL_GetKeyFromScancode(place, SDL_KMOD_NONE, false));
    if (!label || !*label) return binding_label(b);
    for (const char* at = label; *at;)
        if (SDL_StepUTF8(&at, nullptr) > 0xFF) return binding_label(b);
    return label;
}

void least_delay_button(Settings& s) {
    if (ImGui::Button("Least delay")) least_delay(s);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The shortest way from a press to the picture: no vsync (the picture may tear) and none drawn between the game's frames.");
}

}  // namespace

#if !defined(QILIN_MENU_HANDHELD)
// The window made `w` x `h` points times the picture's shape, no larger than its display leaves free, about the same middle.
void resize_window(SDL_Window* window, int w, int h, float shape) {
    if (!window) return;
    SDL_Rect room{}, now{};
    int top = 0, left = 0, bottom = 0, right = 0;
    SDL_RestoreWindow(window);
    SDL_GetWindowPosition(window, &now.x, &now.y), SDL_GetWindowSize(window, &now.w, &now.h);
    w = std::max(w, int(std::lround(float(h) * shape)));
    const bool known = SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &room);
    if (known) {
        SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right);
        const float fit = std::min({1.0f, float(room.w - left - right) / float(w), float(room.h - top - bottom) / float(h)});
        w = int(float(w) * fit), h = int(float(h) * fit);
    }
    SDL_SetWindowSize(window, w, h);
    int x = now.x + (now.w - w) / 2, y = now.y + (now.h - h) / 2;
    if (known) x = std::clamp(x, room.x + left, std::max(room.x + left, room.x + room.w - right - w)), y = std::clamp(y, room.y + top, std::max(room.y + top, room.y + room.h - bottom - h));
    SDL_SetWindowPosition(window, x, y);
}
#endif

Menu::Menu(host::Display& display, Settings& settings, std::filesystem::path folder)
    : display_(display), s_(settings), folder_(std::move(folder)) {
    restore_pending_ = save_restore_pending(folder_);
    at_start_ = read_at_start();
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    if (!window) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // the settings file is the only file
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    dpi_ = menu_scale(window);
    qilin::text::choose_language(s_.menu_language);
    size_ = s_.menu_size;
    scale_style(dpi_, size_);

    sdl_backend_ = ImGui_ImplSDL3_InitForVulkan(window);
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    if (sdl_backend_) ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    host::Gpu& gpu = display.gpu();
    g_instance = gpu.instance;
    if (!sdl_backend_ || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, load)) {
        qilin::rt::log("the settings menu can't start (its SDL or Vulkan side)");
        return;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = gpu.instance;
    ii.PhysicalDevice = gpu.physical;
    ii.Device = gpu.device;
    ii.QueueFamily = gpu.family;
    ii.Queue = gpu.queue;
    ii.PipelineCache = display.pipeline_cache();
    ii.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    ii.MinImageCount = std::max(2u, display.swap_image_count());
    ii.ImageCount = ii.MinImageCount;
    ii.UseDynamicRendering = true;
    VkFormat format = display.swap_format();
    if (format != VK_FORMAT_UNDEFINED) {
        auto& rendering = ii.PipelineInfoMain.PipelineRenderingCreateInfo;
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
    }
    ii.CheckVkResultFn = check;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&ii);
    if (!vulkan_backend_) {
        qilin::rt::log("the settings menu can't start (its Vulkan side)");
        return;
    }
    display.set_overlay([this, format](VkCommandBuffer cb) mutable {
        if (!drawn_) return;
        const VkFormat current = display_.swap_format();
        if (current == VK_FORMAT_UNDEFINED) return;
        if (current != format) {
            // The old swapchain's draws have finished. Match the new attachment before recording.
            ImGui_ImplVulkan_PipelineInfo pipeline{};
            auto& rendering = pipeline.PipelineRenderingCreateInfo;
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &current;
            ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
            format = current;
        }
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cb);
    });
    display.set_event_hook([this](const void* e) { return handle(e); });
    // Back or Start on its way to opening the menu isn't pressed in the game too, nor is the Start that closes it.
    display.set_pad_filter([this](uint32_t id, uint32_t buttons) {
        using qilin::MenuShortcut;
        const unsigned held = (buttons & host::kPadBack ? MenuShortcut::kBack : 0u) | (buttons & host::kPadStart ? MenuShortcut::kStart : 0u);
        const unsigned shown = menu_shortcut_.game_buttons(id, held, SDL_GetTicks());
        return (buttons & ~(host::kPadBack | host::kPadStart)) | (shown & MenuShortcut::kBack ? host::kPadBack : 0u) |
               (shown & MenuShortcut::kStart ? host::kPadStart : 0u);
    });
    ok_ = true;
    hint_ = settings.first_start;  // (once: it lay over the picture at every start; a notice still has it under it)
    hint_until_ = SDL_GetTicks() + kHintMs;
    qilin::rt::log("%s", kHint);
}

Menu::~Menu() {
    display_.set_overlay(nullptr);
    display_.set_event_hook(nullptr);
    display_.set_pad_filter(nullptr);
    if (vulkan_backend_) {
        vkDeviceWaitIdle(display_.gpu().device);
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

void Menu::notify(const std::string& text, uint64_t ms) {
    banner_ = text;
    banner_until_ = SDL_GetTicks() + ms;
}

bool Menu::take_controls_changed() {
    const bool was = controls_changed_;
    controls_changed_ = false;
    return was;
}

bool Menu::take_reload_textures() {
    const bool was = reload_textures_;
    reload_textures_ = false;
    return was;
}

// Written by the file worker (file_worker.hpp), in the order asked, so the newest settings are the ones
// left: the sync that makes the file durable held up the thread that presents (F3 in play, closing the
// menu). A failure comes back through the mailbox to be said (tick).
void Menu::save() {
    if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
    qilin::rt::file_worker().post([folder = folder_, saved = s_, mailbox = mailbox_] {
        if (save_settings(folder, saved)) return;
        const std::string file = qilin::utf8_path(settings_file(folder));
        qilin::rt::log("the settings can't be saved to %s: %s", file.c_str(),
                       saved.save_allowed ? "it can't be written (a read-only or full folder?)"
                                          : "it is left as it was this run (it couldn't be read or backed up at the start)");
        // (When saving is off for this run, the start said so already: settings.cpp's load_settings.)
        if (saved.save_allowed)
            mailbox->post("The settings couldn't be saved: they last until the game closes. Check that the data folder can be\n"
                          "written (not read-only, nor held by a sync or backup program, with some disk space free):\n" + file,
                          20000);
    });
}

bool Menu::handle(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
        notify(drop_save(qilin::native_path(e.drop.data)), 10'000);
        return true;
    }
    if (e.type == SDL_EVENT_LOCALE_CHANGED && s_.menu_language == 0) qilin::text::choose_language(0);
    if (!ok_) return false;
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        menu_shortcut_.remove(e.gdevice.which);

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             display_.focused() && !peek_ && !preview_input_.waiting() && capture_ < 0 && !wait_release_ && !testing_pads_,
                                             SDL_GetTicks());
    }
    if (capture_ >= 0 && lost_focus) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
    }
    if (!display_.focused() && (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP ||
        e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
        e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_WHEEL ||
        e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
        e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_TEXT_INPUT)) return false;
    if (open_ && ((e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)) use_.pressed(false);
    if (open_ && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) use_.pressed(true);
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    // Setting a control: the key pressed (pad buttons and clicks are read in tick).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (!capture_ready()) return true;
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                end_capture(0);
                note_.clear();
            } else if (name && *name && !key_reserved(name)) {
                bind({Binding::kKey, 0, name});
            } else if (name && *name) {  // (it waited on, saying nothing)
                note_ = std::string(name) + " is kept for the program (settings, frame times, capture, full screen): press another key.";
            }
        }
        return true;
    }
    const bool shown = open_ || opening_;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape.
            if (e.key.key == SDLK_ESCAPE && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) break;
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame-time readout, kept in the settings
                toggle_frame_times();
                return true;
            }
            // Pause: the game stops where it is (no menu) until Pause again, unless it's a control.
            if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_PAUSE && !key_bound("Pause") && !open_ && !opening_) {
                toggle_rest();
                return true;
            }
            // F2: the Original comparison switched (the console's picture, or the player's settings
            // back), unless F2 is a control.
            if (!e.key.repeat && e.key.key == SDLK_F2 && !key_bound("F2")) {
                const bool original = !s_.enhanced_display;
                set_original_display(s_, original);
                display_.set_picture(picture_of(s_));
                save();
                notify(original ? "Original: the console's picture (F2 again for your settings)." : "Your display settings again.", 4000);
                return true;
            }
            // F12: a screenshot of the picture shown, unless the player has F12 as a control.
            if (!e.key.repeat && e.key.key == SDLK_F12 && !key_bound("F12")) {
                screenshot();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                if (!frames_wanted_) {
                    frames_wanted_ = kCaptureFrames, frames_.clear();
                    capture_last_frame_ms_ = capture_last_picture_ms_ = SDL_GetTicks();
                }
                return true;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            if (capture_ >= 0 || wait_release_) break;
            // Back and Start together (alone they're the remote's - and +);
            // with the menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // ImGui's SDL side opens the controllers it reads at a controller's coming or going only: one
    // plugged in (or in again) while the menu was closed couldn't work it.
    if (open_) active_ms_ = SDL_GetTicks();  // (tick: an open menu left alone rests)
    // (A key held since before the menu or a question came up only repeats: ImGui would take that for a new press, and
    // answer. It makes its own repeats of the keys it has seen pressed.)
    const bool repeated = e.type == SDL_EVENT_KEY_DOWN && e.key.repeat;
    if (!repeated && !sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!shown) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

void Menu::toggle() {
    if (restart_wait_.on()) return;  // (the game is about to start again)
    if (count_until_) {  // (the count stopped: the menu is there again)
        count_until_ = 0;
        if (open_) return;
    }
    if (open_ || opening_) {
        close();
        return;
    }
    use_.opened();
    history_loaded_ = false;
    opening_ = true;
    request_pause(true);  // the game parks at its next retrace; tick() opens then
    if (player_paused_) {  // (the menu's own pause takes over from the Pause key's: closing it goes on)
        player_paused_ = false;
        request_player_pause(false);
    }
}

void Menu::toggle_rest() {
    if (open_ || opening_) return;
    if (player_paused_ && s_.count_down && !count_until_) {  // (going on: after the count, tick)
        count_until_ = SDL_GetTicks() + 1000 * uint64_t(s_.count_down);
        return;
    }
    if (player_paused_ && count_until_) return stop_count();  // (stays paused)
    player_paused_ = !player_paused_;
    request_player_pause(player_paused_);
    qilin::rt::log(player_paused_ ? "paused (the Pause key)" : "going on (the Pause key)");
}

int Menu::count_left() {
    if (!count_until_) return 0;
    const uint64_t now = SDL_GetTicks();
    return now >= count_until_ ? 0 : int((count_until_ - now + 999) / 1000);
}

void Menu::close_now() {
    count_until_ = 0;
    restart_wait_.cancel();
    if (player_paused_) {  // (the Pause key's pause goes too)
        player_paused_ = false;
        request_player_pause(false);
    }
    close(true);
}

void Menu::close(bool at_once) {
    if (open_) save();
    if (open_ && s_.count_down && !at_once && !restarting()) {
        count_until_ = SDL_GetTicks() + 1000 * uint64_t(s_.count_down);
        return;
    }
    count_until_ = 0;
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = opening_ = peek_ = testing_pads_ = false;
    preview_input_.clear();
    capture_ = -1;
    drawn_ = false;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
    wait_release_ = false;
    request_pause(false);
}

void Menu::begin_capture(int control) {
    capture_ = control;
    capture_until_ = SDL_GetTicks() + kCaptureMs;
    capture_held_ = display_.buttons_for_menu();
    wait_release_ = false;
    note_.clear();
    auto& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad) | ImGuiConfigFlags_NoMouse;
}

void Menu::end_capture(uint32_t release_buttons) {
    capture_ = -1;
    capture_held_ = release_buttons;
    wait_release_ = true;
}

bool Menu::capture_ready() {
    if (!display_.focused()) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
        return false;
    }
    if (SDL_GetTicks() >= capture_until_) {
        end_capture(0);
        note_ = "Nothing was pressed: unchanged.";
        return false;
    }
    return true;
}

void Menu::bind(const Binding& b) {
    note_.clear();
    for (unsigned c = 0; c < kBindingCount; ++c) {
        auto& list = s_.controls[c];
        if (!std::erase(list, b)) continue;
        if (int(c) != capture_) note_ = input_label(b) + " moved here from " + control_label(Control(c)) + ".";
    }
    s_.controls[capture_].push_back(b);
    controls_changed_ = true;
    uint32_t release_buttons = 0;
    if (b.kind == Binding::kPad) release_buttons = b.pad;
    if (b.kind == Binding::kMouse) release_buttons = b.pad ? b.pad : host::kPadClick;
    end_capture(release_buttons);
}

bool Menu::left_alone() const { return open_ && SDL_GetTicks() - active_ms_ > 10'000; }

void Menu::tick() {
    if (!ok_) return;
    // SDL's ImGui backend shows the cursor again at every NewFrame: not while it is hidden for resting.
    if (display_.cursor_hidden()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    for (auto& [text, ms] : mailbox_->take()) notify(text, ms);  // (what the file worker had to say)
    restart_when_saved();
    if (opening_ && game_parked()) {
        opening_ = false, open_ = true, hint_ = false;
        active_ms_ = SDL_GetTicks();
        focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
        ImGui::GetIO().ClearEventsQueue();
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
    }
    ImGuiIO& io = ImGui::GetIO();
    if (open_ && capture_ >= 0 && capture_ready()) {
        // A pad button or a click pressed since it began sets the control.
        const uint32_t held = display_.buttons_for_menu();
        const uint32_t fresh = held & ~capture_held_;
        capture_held_ &= held;  // let go, a button counts again
        if (fresh) {
            const uint32_t bit = lowest_bit(fresh);
            bind(bit & host::kPadMouseAny ? Binding{Binding::kMouse, bit == host::kPadClick ? 0 : bit, {}} : Binding{Binding::kPad, bit, {}});
        }
    }
    // The mouse and the pad's navigation come back once the press that set a control is let go.
    if (wait_release_ && (display_.buttons_for_menu() & capture_held_) == 0) {
        io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
        wait_release_ = false;
    }
    // Finish partial reports if the game pauses or no readable frame arrives for a second.
    if (frames_wanted_) {
        const auto now = SDL_GetTicks();
        if (open_ || now - capture_last_picture_ms_ >= 1000) {
            capture_stuck_ = !open_ && now - capture_last_frame_ms_ >= 1000;
            if (!open_) {
                if (capture_stuck_) qilin::rt::log("F9: no new frame for a second: finishing the capture");
                else qilin::rt::log("F9: no readable frame for a second: finishing the capture");
            }
            if (frames_.empty()) take_capture_frame();
            finish_capture();
            capture_stuck_ = false;
        }
    }
    built_ = false;
    if (open_) {
        // Untouched for a while the menu is built again four times a second only (a controller plugged
        // in, a note's end); its last drawing stays. Drawn at the display's rate all the time it was open,
        // it kept a phone or handheld as busy as the game does.
        const uint64_t now = SDL_GetTicks();
        const bool busy = count_until_ || capture_ >= 0 || wait_release_ || quit_ || close_asked_ || frames_wanted_ || focus_next_ || !drawn_ || testing_pads_ ||
                          display_.buttons_for_menu() != 0 || SDL_GetMouseState(nullptr, nullptr) != 0;
        if (busy) active_ms_ = now;
        if (now - active_ms_ > kRestAfterMs && now - built_ms_ < kRestingMs) return;
        built_ = true, built_ms_ = now;
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, size_, s_.menu_size);
        qilin::text::name_buttons();
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting() || testing_pads_)
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        const int left = count_left();
        if (left) draw_count(left);
        else if (!peek_ && !count_until_) draw_menu();
        ImGui::Render();
        drawn_ = true;
        display_.set_picture(picture_of(s_));  // shown at once, under the menu
        if (close_asked_ || quit_) {
            close_asked_ = false;
            if (quit_) save();
            else close();
        }
        if (count_until_ && !count_left()) close(true);
        return;
    }
    if (hint_ && SDL_GetTicks() >= hint_until_) hint_ = false;
    if (player_paused_ && count_until_ && !count_left()) {
        count_until_ = 0, player_paused_ = false;
        request_player_pause(false);
        qilin::rt::log("going on (the Pause key)");
    }
    const bool banner = SDL_GetTicks() < banner_until_ || !pause_note_.empty() || player_paused_;
#if defined(QILIN_IOS)
    no_controls_ = display_.controllers().empty() && !SDL_HasKeyboard();
#endif
    if (hint_ || banner || no_controls_ || s_.performance_overlay || s_.input_display) {
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, size_, s_.menu_size);
        qilin::text::name_buttons();
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (const int left = count_left()) draw_count(left);
        else if (hint_ || banner || no_controls_) draw_hint();
        if (s_.performance_overlay) draw_frame_times();
        if (s_.input_display) draw_held();
        ImGui::Render();
        drawn_ = true;
        return;
    }
    drawn_ = false;
}

bool Menu::frame_times_shown() const { return s_.performance_overlay; }

void Menu::frame_shown() {
    ++frames_shown_;
    if (!ok_ || !frames_wanted_) return;
    capture_last_frame_ms_ = SDL_GetTicks();
    if (!take_capture_frame()) return;
    capture_last_picture_ms_ = SDL_GetTicks();
    if (--frames_wanted_ == 0) finish_capture();
}

bool Menu::take_capture_frame() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!frame_source_ || !frame_source_(rgba, w, h)) return false;
    if (rgba.size() < size_t(w) * h * 4 || w == 0 || h == 0) return false;
    frames_.push_back({std::move(rgba), w, h});
    return true;
}

// captures/capture-<date>-<time>.tar in the data folder: the pictures, the
// log so far, the settings, and what the program knows of the machine (from
// Mario Kart: Double Dash!!'s and Ridge Racer 7's).
// The game's save folder copied whole to save-exports/Punch-Out save <date> <time> in the data folder.
// A save dropped on the window (import_save).
std::string Menu::drop_save(const std::filesystem::path& file) {
    std::string why;
    switch (import_save(folder_, file, why)) {
        case SaveImport::taken:
            restore_pending_ = true, history_loaded_ = false;
            return "The save is used from the game's next start. The one there is now is kept, under Previous saves on the Game page.";
        case SaveImport::no_save_yet: return "Let the game make a save of its own first, then drop yours here.";
        case SaveImport::failed: qilin::rt::log("saves: the dropped file isn't taken: %s", why.c_str()); return "The save couldn't be taken: the log says why.";
        case SaveImport::not_a_save: break;
    }
    return "This is no save of this game (not encrypted, with the name it has on a Wii).";
}

std::string Menu::export_save() {
    namespace fs = std::filesystem;
    const fs::path folder = qilin::long_folder(folder_);  // (a copy's names are longer than the save's own)
    const fs::path from = folder / "nand" / "title" / "00010000" / "52375050";
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return "There's no save yet (the game makes one the first time it saves).";
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
#endif
    char stamp[32] = "unknown time";
    if (converted) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &local);
    fs::path to;
    for (unsigned n = 1; n <= 99 && to.empty(); ++n) {
        const fs::path candidate =
            folder / "save-exports" / qilin::native_path(std::string("Punch-Out save ") + stamp + (n > 1 ? " (" + std::to_string(n) + ")" : ""));
        if (!fs::exists(candidate, ec)) to = candidate;
    }
    if (to.empty()) return "The save couldn't be copied: too many copies in one second.";
    fs::create_directories(to.parent_path(), ec);
    const fs::path shown = folder_ / "save-exports" / to.filename();
    // Into a folder of its own first, then given its name: a copy cut short is never taken for a whole one.
    const fs::path partial = fs::path(to).concat(".part");
    fs::remove_all(partial, ec);
    ec.clear();
    fs::copy(from, partial, fs::copy_options::recursive, ec);
    if (!ec) fs::rename(partial, to, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove_all(partial, ignored);
        return "The save couldn't be copied to " + qilin::utf8_path(shown) + ": " + ec.message();
    }
    qilin::rt::log("save copied to %s", qilin::utf8_path(to).c_str());
    return "The save is copied to " + qilin::utf8_path(shown) + ". To use it on another computer, copy its folders into nand/title/00010000/52375050 in that one's data folder.";
}

bool Menu::key_bound(const char* name) const {
    for (const auto& list : s_.controls)
        for (const Binding& b : list)
            if (b.kind == Binding::kKey && SDL_strcasecmp(b.key.c_str(), name) == 0) return true;
    return false;
}

// F12: the picture as last shown, at the size it was drawn (the internal resolution's), as a PNG in
// the data folder's screenshots/, named for the moment ("Punch-Out 2026-12-22 18-04-05.png", with
// " (2)" and on for more in one second). Said where the hint goes.
void Menu::screenshot() {
    if (qilin::rt::file_worker().waiting() >= 8) {  // (33 MB each at 4K)
        notify("The disk is still busy with the last screenshots.", 4000);
        return;
    }
    std::vector<uint8_t> picture;
    uint32_t w = 0, h = 0;
    if (!frame_source_ || !frame_source_(picture, w, h) || w == 0 || h == 0 || picture.size() < size_t(w) * h * 4) {
        notify("No picture to take a screenshot of yet.", 4000);
        return;
    }
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
#endif
    char stamp[32] = "unknown time";
    if (converted) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &local);
    qilin::rt::file_worker().post([rgba = std::move(picture), w, h, dir = folder_ / "screenshots",
                                   base = std::string("Punch-Out ") + stamp, mailbox = mailbox_] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string error = "too many in one second", said;
        for (unsigned n = 1; n <= 99; ++n) {
            const std::filesystem::path file = dir / qilin::native_path(base + (n > 1 ? " (" + std::to_string(n) + ")" : std::string()) + ".png");
            const host::NewPng result = host::save_new_png(file, w, h, rgba.data(), error);
            if (result == host::NewPng::kept) continue;  // (one already so named)
            if (result == host::NewPng::written) said = "Screenshot: " + qilin::utf8_path(file);
            break;
        }
        const bool ok = !said.empty();
        if (!ok) said = "The screenshot couldn't be written: " + error;
        qilin::rt::log("%s", said.c_str());
        mailbox->post(said, ok ? 6000 : 10000);
    });
}

void Menu::finish_pending_capture() {
    if (!frames_wanted_) return;
    finish_capture(true);
}

void Menu::finish_capture(bool exiting) {
    frames_wanted_ = 0;
    qilin::rt::flush_log();  // the log, as far as it has got (its lines are written by a thread of their own)
    const std::filesystem::path dir = folder_ / "captures";
    const std::string name = qilin::host::capture_archive_name();
    const std::filesystem::path file = dir / (name + ".tar");
    std::string settings = settings_text(s_);
    std::string info = std::string("Punch-Out!! QilinRecomp ") + PUNCHOUT_VERSION + " (" + qilin::rt::platform() + ")\n";
    info += "graphics device: " + display_.device_name() + "\n";
    info += "internal resolution: " + std::to_string(running_scale_) + "x\n";
    // (punchout.ini holds the player's own display settings; with Original ticked the frames were
    // drawn without them, which the report has to say.)
    if (s_.enhanced_display) info += "display: Original was ticked (the console's picture; punchout.ini holds the settings it set aside)\n";
    const host::FrameTimes::Summary ft = display_.frame_times().summary();
    char line[192];
    std::snprintf(line, sizeof line, "frame times: %.1f fps (%.2f ms), 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms over %u frames\n", ft.fps,
                  ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, unsigned(ft.frames));
    info += line;
    for (const std::string& detail : frame_details_) info += detail + "\n";
    info += "frames captured: " + std::to_string(frames_.size()) +
            (exiting ? " (capture ended when the game closed)\n"
             : open_ ?  " (capture ended while settings paused the game)\n"
             : capture_stuck_ ? " (the game stopped drawing before capture completed)\n"
                              : "\n");
    info += "frames shown so far: " + std::to_string(frames_shown_) + "\n";
    // Encoded and written by the file worker (file_worker.hpp): the PNGs (up to a few hundred ms each at
    // 1080p, one between each captured frame) and the archive's sync held up the thread that presents the
    // game's pictures. The banner comes back through the mailbox (tick); the ways out wait (os.hpp).
    qilin::rt::file_worker().post([frames = std::exchange(frames_, {}), ini = std::move(settings), about = std::move(info),
                                   dir, name, file, log_file = folder_ / "punchout.log", mailbox = mailbox_] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        host::TarWriter tar(file);
        for (size_t i = 0; i < frames.size(); ++i) {
            const auto png = host::png_rgb(frames[i].rgba, frames[i].width, frames[i].height);
            if (!png.empty()) tar.add(name + "/frame_" + std::to_string(i + 1) + ".png", png.data(), png.size());
        }
        tar.add_text(name + "/punchout.ini", ini);
        tar.add_text_file(name + "/punchout.log", log_file);  // (main.cpp; on iPadOS too, host/src/ios.cpp)
        tar.add_text(name + "/info.txt", about);
        const bool ok = tar.close();
        const std::string said =
            ok ? "Captured for a report: " + qilin::utf8_path(file) : "The capture couldn't be written to " + qilin::utf8_path(file);
        qilin::rt::log("%s", said.c_str());
        mailbox->post(said, kBannerMs);
    });
}

// F3: how evenly frames reach the screen, top left. The lows are the frame
// rates of the slowest 1% and 0.1% of frames over the last 20 s.
// The remote's buttons as the players hold them: the cross, 1, 2, A and +. One row a player, at the picture's foot.
void Menu::draw_held() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImDrawList* const draw = ::ImGui::GetForegroundDrawList();
    const float box = std::max(18.0f, size.y / 32), gap = box / 6;
    static constexpr struct {
        Control control;
        float x, y, w;
        const char* name;
        int way;
    } kKeys[] = {{kCtlUp, 1, 0, 1, nullptr, ImGuiDir_Up}, {kCtlLeft, 0, 1, 1, nullptr, ImGuiDir_Left}, {kCtlDown, 1, 1, 1, nullptr, ImGuiDir_Down},
                 {kCtlRight, 2, 1, 1, nullptr, ImGuiDir_Right}, {kCtlOne, 3.5f, 1, 1, "1", 0}, {kCtlTwo, 4.5f, 1, 1, "2", 0},
                 {kCtlA, 5.5f, 1, 1, "A", 0}, {kCtlPlus, 4.5f, 0, 1, "+", 0}};
    const float width = 6.5f * (box + gap), height = 2 * (box + gap);
    for (int player = 0; player < (second_ ? 2 : 1); ++player) {
        const float centre = at.x + size.x * (second_ ? player == 0 ? 0.25f : 0.75f : 0.5f);
        const ImVec2 from(centre - width / 2, at.y + size.y - height - box / 2);
        for (const auto& k : kKeys) {
            const ImVec2 a(from.x + k.x * (box + gap), from.y + k.y * (box + gap)), b(a.x + box * k.w, a.y + box);
            const bool on = held_[player] & (1u << k.control);
            draw->AddRectFilled(a, b, on ? IM_COL32(255, 196, 0, 235) : IM_COL32(0, 0, 0, 120), box / 5);
            draw->AddRect(a, b, IM_COL32(255, 255, 255, 170), box / 5);
            const ImU32 ink = on ? IM_COL32(0, 0, 0, 255) : IM_COL32(255, 255, 255, 220);
            if (k.name) {
                const float high = box * 0.75f;
                const ImVec2 wide = ::ImGui::GetFont()->CalcTextSizeA(high, FLT_MAX, 0, k.name);
                draw->AddText(::ImGui::GetFont(), high, ImVec2((a.x + b.x - wide.x) / 2, (a.y + b.y - wide.y) / 2), ink, k.name);
            } else {
                const float s = box * 0.28f;
                const ImVec2 c((a.x + b.x) / 2, (a.y + b.y) / 2);
                const float dx = k.way == ImGuiDir_Left ? -1.0f : k.way == ImGuiDir_Right ? 1.0f : 0.0f, dy = k.way == ImGuiDir_Up ? -1.0f : k.way == ImGuiDir_Down ? 1.0f : 0.0f;
                draw->AddTriangleFilled(ImVec2(c.x + dx * s, c.y + dy * s), ImVec2(c.x - dx * s - dy * s, c.y - dy * s + dx * s), ImVec2(c.x - dx * s + dy * s, c.y - dy * s - dx * s), ink);
            }
        }
    }
}

void Menu::draw_frame_times() {
    const host::FrameTimes& t = display_.frame_times();
    const host::FrameTimes::Summary s = t.summary();
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + 8.0f, at.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ::ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text("worst %.1f ms", s.worst_ms);
        // The game draws 60 frames a second, as on the Wii; a faster display
        // shows each one more than once, with less wait before it's seen.
        const double hz = punchout::g_display_hz.load(std::memory_order_relaxed);
        if (hz > 0) {
            const double k = hz / 60.0;
            if (std::fabs(k - std::round(k)) * 60.0 <= 0.3 && std::round(k) >= 2)
                ImGui::Text("display %.0f Hz: each frame shown %d times", hz, int(std::round(k)));
            else if (std::fabs(k - std::round(k)) * 60.0 > 0.3)
                ImGui::Text("display %.1f Hz: not a multiple of 60 (uneven)", hz);
            else
                ImGui::Text("display %.0f Hz", hz);
        }
        std::array<float, 240> samples;
        const auto recent = t.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f, ImVec2(240.0f, 48.0f));
    }
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::End();
}

// The seconds left before the game goes on, large in the picture's middle.
void Menu::draw_count(int left) {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + size.x / 2, at.y + size.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##count", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ::ImGui::PushFont(nullptr, std::min(size.x, size.y) / 5);
    ::ImGui::Text("%d", left);
    ::ImGui::PopFont();
    ImGui::End();
}

void Menu::draw_hint() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float pad = 12.0f;
    ImGui::SetNextWindowPos(ImVec2(at.x + pad, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // A notice wraps at the screen's width (its end, which says what to do, ran off the screen), and
    // the way to the settings it may send the player to stays under it.
    ImGui::PushTextWrapPos(std::max(ImGui::GetFontSize() * 10.0f, size.x - 4 * pad));
#if defined(QILIN_IOS)
    const char* idle = no_controls_ ? kNoControls : kHint;
#else
    const char* idle = kHint;
#endif
    const bool notice = SDL_GetTicks() < banner_until_;
    if (notice) ImGui::TextUnformatted(banner_.c_str());
    if (player_paused_) ImGui::TextUnformatted("Paused: press Pause again to go on.");
    if (!pause_note_.empty()) ImGui::TextUnformatted(pause_note_.c_str());
    if (notice || !pause_note_.empty() || player_paused_) ImGui::TextDisabled("%s", idle);
    else ImGui::TextUnformatted(idle);
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void Menu::draw_menu() {
    tested_pads_ = std::exchange(testing_pads_, false);  // (live_input says so again)
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0.88f);
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: a hidden highlight takes none)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted("Punch-Out!! - settings (the game is paused)");
    // Close and Quit, top right on every page (Quit was at the bottom of the Game page, easy to miss).
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ImGui::CalcTextSize(kCloseLabel).x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button(kCloseLabel)) close_asked_ = true;  // tick() closes it, once the frame is built
    if (available >= buttons) ImGui::SameLine();
    // Quit asks first: it is one press beside Close, where the menu opens, and the game's progress
    // since its last save goes with it.
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Quit?")) {
        ImGui::TextUnformatted("Quit Punch-Out!!? Progress since the game last saved is lost.");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Keep playing")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Quit")) {
            quit_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::end_question();
    }
    ImGui::Separator();
    // From one page to the next with a controller's LB and RB, or Ctrl and Page Up or Down: only the way up to the tabs,
    // past every line of a page, led there. A controller's B leaves the menu, as Escape does.
    constexpr int kPages = 3;
    int turn_to = -1;
    if (at_rest_ && capture_ < 0 && !wait_release_ && !tested_pads_ && !::ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        const bool control = ::ImGui::GetIO().KeyCtrl || ::ImGui::GetIO().KeySuper;  // (a Mac: Dear ImGui takes one for the other)
        const int step = (::ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || (control && ::ImGui::IsKeyPressed(ImGuiKey_PageDown, false)) ? 1 : 0) -
                         (::ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || (control && ::ImGui::IsKeyPressed(ImGuiKey_PageUp, false)) ? 1 : 0);
        if (step) turn_to = (page_ + step + kPages) % kPages;
        if (::ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close_asked_ = true;
    }
    // The page scrolls by itself: the way out, the tabs and what there is to say stay in sight.
    const bool notice = !banner_.empty() && SDL_GetTicks() < banner_until_;
    const float foot = notice ? ::ImGui::CalcTextSize(qilin::text::say(banner_).c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + 2 * st.ItemSpacing.y : 0.0f;
    const auto page = [&](int index, const char* name, auto&& draw) {
        if (!ImGui::BeginTabItem(name, nullptr, index == turn_to ? ImGuiTabItemFlags_SetSelected : 0)) return;
        page_ = index;
        if (::ImGui::BeginChild("##page", ImVec2(0, foot > 0 ? -foot : 0), ImGuiChildFlags_NavFlattened)) {
            ImGui::finger_scroll();
            draw();
        }
        ::ImGui::EndChild();
        ImGui::EndTabItem();
    };
    if (ImGui::BeginTabBar("pages")) {
        page(0, "Controls", [&] { controls_page(); });
        page(1, "Display", [&] { display_page(); });
        page(2, "Game", [&] { game_page(); });
        ImGui::EndTabBar();
    }
    if (notice) ImGui::TextWrapped("%s", banner_.c_str());
    ImGui::End();
    at_rest_ = ::ImGui::GetCurrentContext()->ActiveId == 0 && !::ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
}

void Menu::toggle_frame_times() {
    s_.performance_overlay = !s_.performance_overlay;
    save();  // (with the window's full screen as it is now, not as last saved)
}

void Menu::toggle_practice() {
    practising_ = !practising_;
    char text[48];
    std::snprintf(text, sizeof text, "Practice speed: %u%%", s_.practice_speed);
    notify(practising_ ? text : "The game's own speed.", 2000);
    qilin::rt::log("the game runs at %u%% of its speed", practising_ ? s_.practice_speed : 100u);
}

void Menu::step_volume(int percent) {
    s_.volume = unsigned(std::clamp(int(s_.volume) + percent, 0, 100));
    if (percent > 0) s_.muted = false;
    save();
    char text[32];
    std::snprintf(text, sizeof text, "Volume: %u%%", s_.volume);
    notify(text, 2000);
}

void Menu::toggle_mute() {
    s_.muted = !s_.muted;
    save();
    notify(s_.muted ? "Sound off." : "Sound on.", 2000);
}

namespace {
// A button as the list of controls calls it (SDL's own word for one it doesn't know).
const char* button_called(SDL_GamepadButton b) {
    static constexpr std::pair<SDL_GamepadButton, uint32_t> kBits[] = {
        {SDL_GAMEPAD_BUTTON_DPAD_UP, host::kPadUp}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, host::kPadDown},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, host::kPadLeft}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, host::kPadRight},
        {SDL_GAMEPAD_BUTTON_START, host::kPadStart}, {SDL_GAMEPAD_BUTTON_BACK, host::kPadBack}, {SDL_GAMEPAD_BUTTON_GUIDE, host::kPadGuide},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, host::kPadLB}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, host::kPadRB},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, host::kPadL3}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, host::kPadR3}, {SDL_GAMEPAD_BUTTON_MISC1, host::kPadMisc},
        {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, host::kPadP1}, {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, host::kPadP2},
        {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, host::kPadP3}, {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, host::kPadP4}, {SDL_GAMEPAD_BUTTON_TOUCHPAD, host::kPadTouchpad}};
    for (const auto& [button, bit] : kBits)
        if (button == b) return pad_button_name(bit);
    return SDL_GetGamepadStringForButton(b);
}
}  // namespace

// Each controller as it is now: the sticks, the triggers, the buttons held (as the list of controls calls them).
void Menu::live_input() {
    // While it is open the controllers don't work the menu (testing_pads_, in tick and handle): every button can be
    // tried. The keyboard, the mouse and touch still do; on a controller B held for a second ends it.
    if (!(display_.buttons_for_menu() & host::kPadB)) test_b_since_ = 0;
    else if (!test_b_since_) test_b_since_ = SDL_GetTicks();
    if (tested_pads_ && test_b_since_ && SDL_GetTicks() - test_b_since_ >= 1000) ImGui::SetNextItemOpen(false);
    if (!ImGui::TreeNode("Test the controllers")) return;
    testing_pads_ = true;
    ImGui::TextDisabled("Every button can be tried here. Hold B (Circle on a PlayStation controller) for a second to end the test.");
    int n = 0;
    SDL_JoystickID* const ids = SDL_GetGamepads(&n);
    if (n == 0) ImGui::TextDisabled("None connected.");
    for (int i = 0; i < n; ++i) {
        SDL_Gamepad* const pad = SDL_GetGamepadFromID(ids[i]);
        if (!pad) continue;
        const char* const name = SDL_GetGamepadName(pad);
        ::ImGui::BulletText("%s", name ? name : "?");
        int charge = -1;
        const SDL_PowerState power = SDL_GetGamepadPowerInfo(pad, &charge);
        if (charge >= 0 && power != SDL_POWERSTATE_NO_BATTERY) {
            ImGui::SameLine();
            ImGui::TextDisabled(power == SDL_POWERSTATE_CHARGING ? "battery %d%%, charging" : "battery %d%%", charge);
        }
        std::string held;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
            if (!SDL_GetGamepadButton(pad, SDL_GamepadButton(b))) continue;
            const char* called = nullptr;
            switch (SDL_GetGamepadButtonLabel(pad, SDL_GamepadButton(b))) {
                case SDL_GAMEPAD_BUTTON_LABEL_A: called = "A"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_B: called = "B"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_X: called = "X"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_Y: called = "Y"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_CROSS: called = "Cross"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: called = "Circle"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: called = "Square"; break;
                case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: called = "Triangle"; break;
                default: called = button_called(SDL_GamepadButton(b)); break;
            }
            held += std::string(held.empty() ? "" : ", ") + (called ? called : "?");
        }
        ::ImGui::TextUnformatted(held.empty() ? "-" : held.c_str());
        const auto axis = [pad](SDL_GamepadAxis a) { return std::clamp(float(SDL_GetGamepadAxis(pad, a)) / 32767.0f, -1.0f, 1.0f); };
        const float xs[] = {axis(SDL_GAMEPAD_AXIS_LEFTX), axis(SDL_GAMEPAD_AXIS_RIGHTX)}, ys[] = {axis(SDL_GAMEPAD_AXIS_LEFTY), axis(SDL_GAMEPAD_AXIS_RIGHTY)};
        const float ts[] = {axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)};
        // The left stick's inner ring is where it presses, the right one's the pointer's dead zone; the lines across the
        // triggers, where those press.
        const float inner[] = {float(s_.stick_threshold) / 100.0f, float(s_.pointer_deadzone) / 100.0f};
        const float r = ImGui::GetFontSize() * 2.0f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImDrawList* const list = ImGui::GetWindowDrawList();
        const ImU32 rim = ImGui::GetColorU32(ImGuiCol_TextDisabled), mark = ImGui::GetColorU32(ImGuiCol_CheckMark);
        for (int k = 0; k < 2; ++k) {
            const ImVec2 centre(at.x + r + float(k) * r * 2.5f, at.y + r);
            list->AddCircle(centre, r, rim);
            list->AddCircle(centre, r * inner[k], rim);
            list->AddCircleFilled(ImVec2(centre.x + xs[k] * r, centre.y + ys[k] * r), r * 0.12f, mark);
            const ImVec2 low(at.x + r * 5.2f + float(k) * r * 0.7f, at.y + 2 * r);
            const float press = low.y - 2 * r * float(s_.trigger_threshold) / 100.0f;
            list->AddRectFilled(ImVec2(low.x, low.y - 2 * r * std::max(ts[k], 0.0f)), ImVec2(low.x + r * 0.45f, low.y), mark);
            list->AddRect(ImVec2(low.x, at.y), ImVec2(low.x + r * 0.45f, low.y), rim);
            list->AddLine(ImVec2(low.x, press), ImVec2(low.x + r * 0.45f, press), rim);
        }
        ImGui::Dummy(ImVec2(r * 7.0f, 2 * r));
    }
    SDL_free(ids);
    ImGui::TextDisabled("A right stick that rests outside its inner ring drifts: raise the pointer's dead zone.");
    ImGui::TreePop();
}

void Menu::sound_choices() {
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Playback volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = unsigned(volume);
    ImGui::SameLine();
    ImGui::Checkbox("Sound off", &s_.muted);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The volume stays as it is set. A key or button for it: \"Sound off and on\" in the list below.");
    int balance = int(s_.balance) - 100;
    if (ImGui::SliderInt("Balance (left, right)", &balance, -100, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) s_.balance = unsigned(balance + 100);
    ImGui::Checkbox("Mono (the same in both ears)", &s_.mono);
    ImGui::SameLine();
    ImGui::Checkbox("Night mode", &s_.night_mode);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Loud moments quieter, quiet ones louder.");
}

void Menu::colour_choices() {
    if (!ImGui::TreeNode("Colours")) return;
    const auto percent = [](const char* label, unsigned& value, int lo, int hi) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, lo, hi, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Brightness", s_.brightness, 50, 150);
    percent("Contrast", s_.contrast, 50, 150);
    percent("Gamma (higher: lighter dark parts)", s_.gamma, 50, 200);
    percent("Saturation", s_.saturation, 0, 200);
    static constexpr const char* kAids[] = {"None", "Red-weak eyes", "Green-weak eyes", "Blue-weak eyes"};
    int aid = int(s_.colour_aid);
    if (ImGui::Combo("Colours easier to tell apart", &aid, kAids, 4)) s_.colour_aid = host::ColourAid(aid);
    if (s_.colour_aid != host::ColourAid::none) percent("How strongly", s_.colour_aid_strength, 0, 100);
    ImGui::BeginDisabled(!own_colours(s_));
    if (ImGui::Button("The game's own colours")) plain_colours(s_);
    ImGui::EndDisabled();
    ImGui::TreePop();
}

void Menu::controls_page() {
    ImGui::SeparatorText("Controllers");
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (n == 0) ImGui::TextDisabled("None connected: the keyboard and mouse play the Wii Remote.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        // A wireless one's battery, where the controller tells it: a fight ended by a flat battery
        // can be seen coming.
        int percent = -1;
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        const SDL_PowerState power = pad ? SDL_GetGamepadPowerInfo(pad, &percent) : SDL_POWERSTATE_UNKNOWN;
        char battery[48] = "";
        if (power == SDL_POWERSTATE_ON_BATTERY && percent >= 0) std::snprintf(battery, sizeof battery, " (battery %d%%%s)", percent, percent <= 15 ? ", low" : "");
        else if (power == SDL_POWERSTATE_CHARGING) std::snprintf(battery, sizeof battery, " (charging)");
        ImGui::BulletText("%s%s", name ? name : "A controller", battery);
        if (pad) {
            ImGui::SameLine();
            ImGui::PushID(int(ids[i]));
            if (ImGui::SmallButton("Rumble")) SDL_RumbleGamepad(pad, 0xC000, 0xC000, 400);  // (a test: which one is which)
            ImGui::PopID();
        }
    }
    SDL_free(ids);
    for (const std::string& name : display_.refused_pads())
        ImGui::TextWrapped("%s: connected, but this account may not read it. Install the steam-devices package (or its udev rules), "
                           "then connect it again.", name.c_str());
    live_input();
    const auto devices = display_.controllers();
    const auto select_pad = [&](const char* label, std::string& selected, const std::string& other) {
        std::string preview = selected.empty() ? "Automatic" : "Saved controller (disconnected)";
        // Two controllers of one kind (two Xbox pads, the usual pair) are told apart by their order.
        const auto shown_name = [&](size_t i) {
            size_t same = 0, nth = 0;
            for (size_t k = 0; k < devices.size(); ++k)
                if (devices[k].name == devices[i].name) ++same, nth += k <= i ? 1 : 0;
            return same > 1 ? devices[i].name + " (" + std::to_string(nth) + ")" : devices[i].name;
        };
        for (size_t i = 0; i < devices.size(); ++i) if (devices[i].key == selected) preview = shown_name(i);
        if (ImGui::BeginCombo(label, preview.c_str())) {
            if (ImGui::Selectable("Automatic", selected.empty())) selected.clear();
            for (size_t i = 0; i < devices.size(); ++i) {
                const auto& device = devices[i];
                ImGui::PushID(int(device.id));
                ImGui::BeginDisabled(!other.empty() && device.key == other);
                if (::ImGui::Selectable(shown_name(i).c_str(), selected == device.key)) selected = device.key;
                ImGui::EndDisabled(); ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    };
    // Only the choices the Second player setting uses (below): with none, player two's choice did
    // nothing yet greyed its controller out of player one's list; with player one on the keyboard,
    // player one's did the same to player two's.
    const bool both = s_.second_player == 1;
    if (s_.second_player != 2) select_pad("Player one controller", s_.controller1, both ? s_.controller2 : std::string());
    if (both || s_.second_player == 2) select_pad("Player two controller", s_.controller2, both ? s_.controller1 : std::string());
    // The hidden player's old choice can't be the shown one's too: punchout.ini with one controller
    // for both players doesn't read, so the next start set the whole file aside as damaged.
    if (!both && !s_.controller1.empty() && s_.controller1 == s_.controller2)
        (s_.second_player == 0 ? s_.controller2 : s_.controller1).clear();
    if (ImGui::Button("Reset automatic player order")) display_.reset_player_order();
    if (both) {  // (Head-to-Head, each with the other's controller in hand)
        ImGui::SameLine();
        ImGui::BeginDisabled(!change_places(false));
        if (ImGui::Button("The two players change controllers")) change_places(true);
        ImGui::EndDisabled();
    }
    ImGui::TextDisabled("Automatic slots stay reserved while unplugged. Explicit choices are remembered.");
    const auto percent = [](const char* label, unsigned& value, int lo, int hi) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, lo, hi, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Stick press threshold", s_.stick_threshold, 5, 95);
    percent("Trigger press threshold", s_.trigger_threshold, 5, 95);
    percent("Pointer dead zone", s_.pointer_deadzone, 0, 95);
    percent("Pointer speed (right stick)", s_.pointer_speed, 25, 400);
    ImGui::Checkbox("The left stick as the cross pad", &s_.stick_as_cross);
    if (s_.stick_as_cross) ImGui::Checkbox("The stick presses one direction at a time (an \"up\" a little off is no dodge)", &s_.stick_one_way);
    ImGui::SameLine();
    ImGui::TextDisabled("(off: only the D-pad dodges, ducks and blocks)");
    ImGui::Checkbox("A Nunchuk in the Wii Remote", &s_.nunchuk);
    ImGui::SameLine();
    ImGui::TextDisabled("(the game's Remote and Nunchuk controls: the cross pad is the stick, one and two thrust)");
    ImGui::Checkbox("A Wii Balance Board", &s_.balance_board);
    ImGui::SameLine();
    ImGui::TextDisabled("(the cross pad steps on, shifts the weight left and right to dodge, and squats to duck)");
    percent("Rumble strength", s_.rumble_strength, 0, 100);
    ImGui::SameLine();
    if (ImGui::Button("Try it")) {
        int there = 0;
        SDL_JoystickID* const pads = SDL_GetGamepads(&there);
        const auto force = Uint16(0xFFFFu * std::min(s_.rumble_strength, 100u) / 100u);
        for (int i = 0; pads && i < there; ++i)
            if (SDL_Gamepad* const pad = SDL_GetGamepadFromID(pads[i])) SDL_RumbleGamepad(pad, force, force, 400);
        SDL_free(pads);
    }
    sound_choices();
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Mute when another window has the keyboard", &s_.mute_unfocused);
#endif
    ImGui::Checkbox("Pause when a playing controller is disconnected", &s_.pause_on_disconnect);
    int speed = int(s_.practice_speed);
    ImGui::Checkbox("Practice: the whole game slower, until this is unticked or the game is closed", &practising_);
    if (ImGui::SliderInt("Practice speed", &speed, 50, 95, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.practice_speed = unsigned(speed);
    ImGui::Checkbox("Show the buttons held over the picture", &s_.input_display);
    int count = int(s_.count_down);
    if (ImGui::SliderInt("Count down before the game goes on", &count, 0, 5, "%d s", ImGuiSliderFlags_AlwaysClamp)) s_.count_down = unsigned(count);
#if !defined(QILIN_MENU_HANDHELD)  // (there the app's own pause does it)
    ImGui::Checkbox("Pause when the computer has slept", &s_.pause_asleep);
#endif
    if (ImGui::BeginCombo("Sound device", s_.sound_device.empty() ? "The system's default" : s_.sound_device.c_str())) {
        // Read each time the list opens: a headset plugged in after the first look is there too.
        if (ImGui::IsWindowAppearing() || !sound_devices_loaded_)
            sound_devices_ = host::AudioOut::playback_devices(), sound_devices_loaded_ = true;
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear();
        for (const std::string& name : sound_devices_)
            if (::ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name;
        ImGui::EndCombo();
    }
    int latency = int(s_.sound_latency_ms);
    if (ImGui::SliderInt("Sound latency", &latency, int(host::AudioOut::kLeastLatencyMs), int(host::AudioOut::kMostLatencyMs),
                         "%d ms", ImGuiSliderFlags_AlwaysClamp))
        s_.sound_latency_ms = unsigned(latency);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Sound queued ahead of the device: less is closer to the picture; too little for the PC, gaps (the log says).");
    ImGui::Checkbox("Rumble", &s_.rumble);
#if defined(QILIN_ANDROID)
    ImGui::SameLine();
    ImGui::Checkbox("The phone rumbles too (playing by touch)", &s_.phone_rumble);
#endif
    ImGui::SameLine();
    ImGui::Checkbox("Wii Remote speaker", &s_.speaker);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sounds the game plays on the remote's own speaker, from the PC's speakers.");
    // A second player (Head-to-Head): a controller as a second Wii Remote, with the same pad buttons.
    static const char* const kSecond[] = {"None: every controller is player one's", "The second controller to press a button",
                                          "The first controller (player one on the keyboard)", "The keyboard's number pad"};
    int second = static_cast<int>(std::min(s_.second_player, 3u));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30);
    if (ImGui::Combo("Second player", &second, kSecond, 4)) s_.second_player = static_cast<unsigned>(second);
    if (s_.second_player == 1)
        ImGui::TextDisabled("Player one: the first controller to have a button pressed, and the keyboard and mouse. "
                            "Player two: the next controller. Now: %d of 2 have pressed one.", std::min(display_.joined_pads(), 2));
    else if (s_.second_player == 3)
        ImGui::TextWrapped("%s", "Player two on the number pad: 8, 4, 6 and 5 or 2 are the cross pad, 7 and 9 the punches, 0 the Star Punch, Enter is +.");
    else if (s_.second_player == 2)
        ImGui::TextDisabled("Player one: the keyboard and mouse. Player two: the first controller to have a button pressed%s.",
                            display_.joined_pads() > 0 ? " (it has)" : "");

    ImGui::SeparatorText("The Wii Remote's buttons (held sideways)");
    if (ImGui::BeginTable("bindings", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("Pressed by (click one to remove it)", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();
        for (unsigned c = 0; c < kBindingCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(control_label(Control(c)));
            ImGui::TableNextColumn();
            if (capture_ == int(c)) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, a pad button or click... (Esc: cancel, %u s)",
                                   unsigned(left));
            } else {
                auto& list = s_.controls[c];
                if (list.empty()) ImGui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (i) ImGui::SameLine();
                    if (ImGui::SmallButton(input_label(list[i]).c_str())) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        note_.clear();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (ImGui::SmallButton("Add")) {
                begin_capture(int(c));
            }
            if (const auto own = default_settings().controls[c]; own != s_.controls[c]) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Default")) {
                    default_control(s_, Control(c));
                    controls_changed_ = true;
                    note_.clear();
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!note_.empty()) ImGui::TextUnformatted(note_.c_str());
    // Asked first: one press put every binding back, with no way to undo it.
    if (ImGui::Button("Back to the defaults")) ImGui::OpenPopup("Back to the defaults?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Back to the defaults?")) {
        ImGui::TextUnformatted("Put every button back to its default inputs? The ones you set are lost.");
        if (ImGui::Button("Keep mine")) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Back to the defaults##yes")) {
            const Settings d = default_settings();
            for (unsigned c = 0; c < kBindingCount; ++c) s_.controls[c] = d.controls[c];
            controls_changed_ = true;
            note_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::end_question();
    }
    ImGui::SameLine();
    {
        static constexpr const char* kLayouts[] = {"Punches: B and A (standard)", "Punches: shoulders and triggers", "Punches: X and B (left and right face buttons)"};
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
        if (ImGui::BeginCombo("##layout", "A layout for the pad's punches...")) {
            for (int layout = 0; layout < 3; ++layout)
                if (ImGui::Selectable(kLayouts[layout]) && apply_pad_layout(s_, PadLayout(layout))) {
                    controls_changed_ = true;
                    note_ = std::string("The pad's punches are now: ") + kLayouts[layout] + ". Keys and the mouse are unchanged.";
                }
            ImGui::EndCombo();
        }
    }
    ImGui::TextDisabled("The pointer follows the mouse and the right stick. An input on one button moves there from another.");
#if defined(QILIN_IOS)
    ImGui::TextDisabled("Back + Start (a keyboard's F1 or Esc): this menu. A touch works the menu like a click.");
#elif defined(QILIN_MENU_HANDHELD)
    ImGui::TextDisabled("The app's Settings button (controller: Back + Start): this menu. A touch works the menu like a click. "
                        "The touch controls are switched on and off in the app's launcher.");
#else
    ImGui::TextDisabled("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F11 or Alt+Enter: full screen. F12: a screenshot (screenshots/ in the data folder).");
#endif
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) set_original_display(s_, original);
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        // (Its 1x internal resolution is read at the next start: the comparison until then is drawn
        // at the resolution running now, which the menu said nothing of.)
        if (running_scale_ > 1)
            ImGui::TextDisabled("The internal resolution stays at %ux until the next start: Original's 1x is used from then.", running_scale_);
        return;
    }
#if !defined(QILIN_MENU_HANDHELD)  // iPadOS and Android: the whole screen, always
    ImGui::SeparatorText("Window");
    bool full = qilin::host::steam_game_mode() ? s_.fullscreen : display_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        if (!qilin::host::steam_game_mode()) display_.set_fullscreen(full);  // (there for the desktop only: a window would be blurred)
        s_.fullscreen = full;
    }
    {
        const std::string current = s_.monitor.empty() ? "The main display" : s_.monitor;
        if (ImGui::BeginCombo("Display", current.c_str())) {
            if (ImGui::Selectable("The main display", s_.monitor.empty())) {
                s_.monitor.clear();
                display_.move_to("");
            }
            const std::vector<std::string> names = display_.monitors();
            for (size_t i = 0; i < names.size(); ++i) {
                ImGui::PushID(int(i));
                if (::ImGui::Selectable(names[i].c_str(), names[i] == s_.monitor)) {
                    s_.monitor = names[i];
                    display_.move_to(names[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (!qilin::host::steam_game_mode() && !display_.fullscreen()) {
        static constexpr const char* kSizes[] = {"As it is", "853 x 480", "1280 x 720", "1920 x 1080", "2560 x 1440"};
        static constexpr int kHigh[] = {0, 480, 720, 1080, 1440};
        int size = 0;
        if (ImGui::Combo("Window size", &size, kSizes, 5) && size)
            resize_window(static_cast<SDL_Window*>(display_.sdl_window()), kHigh[size], kHigh[size], aspect_ratio(s_, 16.0f / 9.0f));
    }
    ImGui::Checkbox("Pause when another window has the focus", &s_.pause_unfocused);
    {
        static constexpr const char* kCursor[] = {"Hidden after two seconds still", "Always hidden", "Always shown"};
        int cursor = int(s_.hide_cursor);
        if (ImGui::Combo("Mouse cursor while playing", &cursor, kCursor, 3)) s_.hide_cursor = HideCursor(cursor);
    }
    ImGui::TextDisabled("(the window's size and place are kept for the next start)");
#elif !defined(QILIN_IOS)  // (iPadOS holds an app out of the front by itself)
    ImGui::Checkbox("Pause when another app is in front", &s_.pause_unfocused);  // (split screen, the notifications, a call's screen)
#endif

    ImGui::SeparatorText("Picture");
    {
        // The picture's shape: a fight widened to it (enhance.hpp), as Mario Kart's menu has it.
        struct Shape {
            unsigned w, h;
            bool automatic;
            const char* name;
        };
        static constexpr Shape kShapes[] = {
            {0, 0, false, "The console's (16:9, or 4:3: Game page)"}, {0, 0, true, "Auto (the window's shape)"},
            {16, 10, false, "16:10"}, {16, 9, false, "16:9"}, {20, 9, false, "20:9 (many phones)"}, {21, 9, false, "21:9 ultrawide"},
            {32, 9, false, "32:9 super ultrawide"},
        };
        const auto is = [&](const Shape& k) { return k.automatic ? s_.aspect_auto : !s_.aspect_auto && k.w == s_.aspect_w && k.h == s_.aspect_h; };
        std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
        for (const Shape& k : kShapes)
            if (is(k)) current = k.name;
        if (ImGui::BeginCombo("Aspect ratio", current.c_str())) {
            // A shape narrower than the console's own (16:10 with Widescreen on) shows the console's:
            // said beside it, where it was offered as if it did something.
            const float console = console_aspect(s_);
            for (const Shape& k : kShapes) {
                const bool narrower = k.w && k.h && float(k.w) / float(k.h) < console - 0.001f;
                std::string label = k.name;
                if (narrower) label += " (as the console's 16:9 while Widescreen is on)";
                if (ImGui::Selectable(label.c_str(), is(k))) s_.aspect_w = k.w, s_.aspect_h = k.h, s_.aspect_auto = k.automatic;
            }
            ImGui::EndCombo();
        }
        static constexpr const char* kHud[] = {"At the screen's edges", "In the middle (as on the console's shape)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (ImGui::Combo("HUD (wider than the console's)", &hud, kHud, 3)) s_.hud = Hud(hud);
        static constexpr const char* kPlacement[] = {"Original", "Custom"};
        int placement = int(s_.hud_placement);
        if (ImGui::Combo("HUD placement", &placement, kPlacement, 2)) s_.hud_placement = HudPlacement(placement);
        if (s_.hud_placement == HudPlacement::custom) {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ImGui::SliderInt("Horizontal inset", &x, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = unsigned(x);
            if (ImGui::SliderInt("Vertical inset", &y, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = unsigned(y);
        }
        if (ImGui::Button("Reset to original")) s_.hud_placement = HudPlacement::original, s_.hud_inset_x = s_.hud_inset_y = 0;
        ImGui::TextDisabled("Parts at the sides move in by the horizontal inset, and those also at the top or bottom by the vertical one; the middle stays.");
        ImGui::TextDisabled("(wider: more at the sides of the 3D; flat screens keep the console's shape; any width:height in punchout.ini)");
    }
    int mode = int(s_.scaling);
    ImGui::RadioButton("Whole multiples (sharpest)", &mode, int(host::Scaling::integer));
    ImGui::SameLine();
    ImGui::RadioButton("Fit", &mode, int(host::Scaling::fit));
    ImGui::SameLine();
    ImGui::RadioButton("Fill the window", &mode, int(host::Scaling::stretch));
    s_.scaling = host::Scaling(mode);
    ImGui::Checkbox("SMAA anti-aliasing", &s_.smaa);
    ImGui::SameLine();
    ImGui::TextDisabled("(smooths jagged edges; with a higher internal resolution, smoother still)");
    ImGui::BeginDisabled(!display_.fsr_available());
    ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(!display_.fsr_available()                    ? "(this graphics device has no compute shaders)"
                        : s_.scaling == host::Scaling::integer ? "(not at whole multiples)"
                                                               : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr || s_.fsr3 != Fsr3::off) {  // FSR 1's and FSR 3's
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = unsigned(sharp);
    }
    colour_choices();
    int look = int(s_.look);
    ImGui::RadioButton("Plain", &look, int(host::Look::plain));
    ImGui::SameLine();
    ImGui::RadioButton("CRT television", &look, int(host::Look::crt));
    s_.look = host::Look(look);
    if (s_.look == host::Look::crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = unsigned(scan);
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = unsigned(mask);
        ImGui::TextDisabled("The raster is the console's own lines: it shows best at Whole multiples, or a large window.");
    } else {
        ImGui::Checkbox("Smooth", &s_.smooth);
        ImGui::SameLine();
    }
    const bool was_vsync = s_.vsync;
    ImGui::Checkbox("Vsync", &s_.vsync);
    {
        // Pictures between the game's frames (interp.hpp), as Mario Kart's menu has them.
        static constexpr const char* kRates[] = {"60 (original)", "The display's refresh rate", "Unlimited", "A number of my own"};
        const bool can = interp::supported();
        int rate = int(s_.frame_rate);
        ImGui::BeginDisabled(!can);
        if (ImGui::Combo("Frame rate", &rate, kRates, 4)) s_.frame_rate = FrameRate(rate);
        if (s_.frame_rate == FrameRate::custom) {
            int hz = int(std::clamp(s_.frame_rate_hz, kFrameRateLeast, kFrameRateMost));
            if (ImGui::SliderInt("Pictures a second", &hz, int(kFrameRateLeast), int(kFrameRateMost), "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
                s_.frame_rate_hz = unsigned(hz);
        }
        ImGui::EndDisabled();
        // The game draws 60 frames a second whatever is chosen; more are pictures drawn between them.
        ImGui::TextDisabled("%s", !can ? "(not in this build: it needs the tagged matrix loader)"
                                  : s_.frame_rate == FrameRate::display
                                      ? "(pictures drawn between the game's 60 frames, one for each refresh of a faster display; one frame, 17 ms, later)"
                                  : s_.frame_rate == FrameRate::unlimited
                                      ? "(pictures between the game's 60 frames as fast as they draw, without vsync; one frame, 17 ms, later)"
                                  : s_.frame_rate == FrameRate::custom
                                      ? "(pictures between the game's 60 frames, this many a second, with vsync no more than the display's; one frame, 17 ms, later)"
                                      : "(each of the game's frames as it comes, as on the console)");
    }
    ImGui::BeginDisabled(s_.frame_rate != FrameRate::original);
    ImGui::Checkbox("Read the controls as late as the frame allows (a punch is seen sooner)", &s_.late_read);
    ImGui::EndDisabled();
    ImGui::Checkbox("Keep the game's speed on a slow graphics card (some pictures are left out)", &s_.keep_speed);
    // (Billy Hatcher's: with vsync the display keeps at most one frame queued behind the one shown.)
    ImGui::BeginDisabled(!display_.gpu().present_wait);
    ImGui::Checkbox("Low latency (each picture as soon as it is done; off: evenly spaced)", &s_.low_latency);
    ImGui::EndDisabled();
    if (!display_.gpu().present_wait) {
        ImGui::SameLine();
        ImGui::TextDisabled("(this graphics device can't wait for a frame to reach the screen)");
    }
#if defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Frame times", &s_.performance_overlay);
#else
    ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay);
#endif
#if !defined(QILIN_MENU_HANDHELD)  // iPadOS and Android: the display's own refresh, no modes to choose
    ImGui::SeparatorText("Refresh rate");
    const bool was_match = s_.match_refresh, was_vrr = s_.variable_refresh;
    ImGui::Checkbox("Fullscreen at a multiple of 60 Hz (120 Hz on a 144 Hz monitor)", &s_.match_refresh);
    ImGui::Checkbox("Variable refresh (G-Sync, FreeSync: on in the driver too)", &s_.variable_refresh);
    // (Vsync too: without it fullscreen keeps the desktop's mode, so turned on it stayed at 144 Hz with
    // uneven frames until fullscreen was left and entered again.)
    if ((was_match != s_.match_refresh || was_vrr != s_.variable_refresh || was_vsync != s_.vsync) && display_.fullscreen()) {
        display_.set_picture(picture_of(s_));
        display_.set_fullscreen(true);  // the mode for the new choice
    }
    if (!display_.mode_note().empty()) ImGui::TextWrapped("%s", display_.mode_note().c_str());
#endif
#if defined(QILIN_MENU_HANDHELD)
    (void)was_vsync;
#endif
    {
        int size = int(menu_size_held_ ? menu_size_picked_ : s_.menu_size);
        ImGui::SliderInt("Menu size", &size, int(kMenuSizeLeast), int(kMenuSizeMost), "%d%%", ImGuiSliderFlags_AlwaysClamp);
        // (Taken when the slider is let go: the slider itself would move under the hand.)
        menu_size_held_ = ImGui::IsItemActive();
        menu_size_picked_ = unsigned(size);
        if (ImGui::IsItemDeactivatedAfterEdit()) s_.menu_size = menu_size_picked_;
    }
    if (ImGui::Button("Look at the picture")) peek_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled("(any key or button comes back)");
    // (The paused frame is shown again as it was drawn: what changes how it is drawn can't show yet.)
    ImGui::TextWrapped("It shows the picture's size, look, SMAA and FSR 1; the shape, HUD, MSAA, anisotropic filtering, "
                        "LOD bias and FSR 3 show when the game resumes.");

    ImGui::SeparatorText("Enhancements");
    // The roadmap's presets: the enhancements set together, each setting still changeable after.
    if (ImGui::Button("Low-end preset")) apply_preset(s_, "low-end");
    ImGui::SameLine();
    if (ImGui::Button("Desktop preset")) apply_preset(s_, "desktop");
    ImGui::SameLine();
    least_delay_button(s_);
    ImGui::SameLine();
    ImGui::TextDisabled("(low-end: 1x, no MSAA, SMAA or FSR, as a Raspberry Pi 4 runs it; desktop: auto resolution, 16x filtering, 4x MSAA)");
    int scale = int(s_.scale);
    char label[96];
    if (scale == 0) std::snprintf(label, sizeof label, "Auto (the screen's height: %ux now)", running_scale_);
    else std::snprintf(label, sizeof label, "%dx (%dx%d)", scale, 640 * scale, 528 * scale);
    if (ImGui::SliderInt("Internal resolution", &scale, 0, 8, label, ImGuiSliderFlags_AlwaysClamp)) s_.scale = unsigned(scale);
    ImGui::TextDisabled("The GPU's work grows with the square: 8x is 64 times the pixels of 1x, 4x 16 times.");
    if (s_.scale != 0 && s_.scale != running_scale_)
        ImGui::TextDisabled("The game runs at %ux now: %ux from the next start.", running_scale_, s_.scale);
    const float limit = display_.gpu().max_anisotropy;
    ImGui::BeginDisabled(limit <= 1.0f);
    static constexpr unsigned kAniso[] = {1, 2, 4, 8, 16};
    std::snprintf(label, sizeof label, "%ux", s_.anisotropy);
    if (ImGui::BeginCombo("Anisotropic filtering", label)) {
        for (unsigned a : kAniso) {
            if (float(a) > limit && a > 1) continue;
            std::snprintf(label, sizeof label, a == 1 ? "%ux (the console's)" : "%ux", a);
            if (ImGui::Selectable(label, s_.anisotropy == a)) s_.anisotropy = a;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (limit <= 1.0f) ImGui::TextDisabled("This GPU has no anisotropic filtering.");
    {  // multisampling: the counts the device's colour and depth attachments both have (the renderer keeps to its formats')
        const VkPhysicalDeviceLimits& l = display_.gpu().properties.limits;
        const VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
        std::snprintf(label, sizeof label, s_.msaa <= 1 ? "Off (the console's)" : "%ux", s_.msaa);
        if (ImGui::BeginCombo("Anti-aliasing (MSAA)", label)) {
            for (unsigned n : {1u, 2u, 4u, 8u}) {
                if (n > 1 && !(counts & n)) continue;
                std::snprintf(label, sizeof label, n == 1 ? "Off (the console's)" : "%ux", n);
                if (ImGui::Selectable(label, s_.msaa == n)) s_.msaa = n;
            }
            ImGui::EndCombo();
        }
        if (s_.msaa > 1 && !(counts & s_.msaa)) ImGui::TextDisabled("This GPU hasn't %ux: the most below it is used.", s_.msaa);
        else ImGui::TextDisabled("Smooths polygons' and cut-outs' (leaves, grass) edges; costs GPU time and memory, more at a high resolution.");
    }
    {  // AMD FSR 3, in MSAA's place: each mode only where the internal resolution running allows it (fsr3_allowed)
        static const char* const kModes[] = {"Off", "Native", "Quality (1.5x smaller)", "Balanced (1.7x smaller)", "Performance (2x smaller)"};
        const unsigned at = running_scale_;
        ImGui::BeginDisabled(s_.fsr3 == Fsr3::off && !fsr3_allowed(Fsr3::native, at));
        if (ImGui::BeginCombo("AMD FSR 3", kModes[int(s_.fsr3)])) {
            for (int m = 0; m < 5; ++m) {
                const Fsr3 f = Fsr3(m);
                const bool can = f == Fsr3::off || fsr3_allowed(f, at);
                if (ImGui::Selectable(kModes[m], s_.fsr3 == f, can ? 0 : ImGuiSelectableFlags_Disabled)) s_.fsr3 = f;
                if (!can) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(raise internal resolution to %ux for FSR 3)", fsr3_least_scale(f));
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (s_.fsr3 == Fsr3::off && !fsr3_allowed(Fsr3::native, at))
            ImGui::TextDisabled("Raise internal resolution to %ux for FSR 3.", fsr3_least_scale(Fsr3::native));
        else if (s_.fsr3 != Fsr3::off && !fsr3_allowed(s_.fsr3, at))
            ImGui::TextDisabled("Raise internal resolution to %ux for FSR 3 (it's %ux): MSAA is used until then.", fsr3_least_scale(s_.fsr3), at);
        else
            ImGui::TextDisabled("The 3D scene smoothed over frames, the HUD drawn after it; in MSAA's place. Quality and below draw it smaller.");
        if (s_.fsr3 != Fsr3::off) {
            ImGui::Checkbox("FSR 3 frame generation", &s_.fsr3_frame_generation);
            ImGui::TextDisabled("With a frame rate above 60: FSR 3's frames made between the game's are the pictures between.");
        }
    }
    // In quarters, as the file keeps it: a controller's or the keyboard's step on a float slider
    // (1% of the range) rounded back to the same quarter, so only the mouse could move it.
    {
        int quarters = std::clamp(s_.lod_bias, -8, 8);
        char shown[24];
        if (quarters == 0) std::snprintf(shown, sizeof shown, "0 (the game's)");
        else std::snprintf(shown, sizeof shown, "%+.2f", double(quarters) / 4.0);
        if (ImGui::SliderInt("Texture LOD bias", &quarters, -8, 8, shown, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput))
            s_.lod_bias = quarters;
    }
    ImGui::TextDisabled("Below 0: sharper textures in the distance (they may shimmer); above, blurrier.");

    ImGui::SeparatorText("Graphics device");
    const std::string chosen = s_.gpu.empty() ? "The best one" : s_.gpu;
    if (ImGui::BeginCombo("Device", chosen.c_str())) {
        if (ImGui::Selectable("The best one", s_.gpu.empty())) s_.gpu.clear();
        for (const std::string& name : display_.gpu().usable)
            if (::ImGui::Selectable(name.c_str(), name == s_.gpu)) s_.gpu = name;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("In use: %s. A change takes effect the next time the game starts.", display_.device_name().c_str());
    offer_restart("device");
    if (const std::string& why = display_.gpu().not_preferred; !why.empty())
        ImGui::TextWrapped("The one chosen isn't in use: %s.", why.c_str());

    ImGui::SeparatorText("Texture packs");
    ImGui::Checkbox("Load texture packs", &s_.texture_load);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_.texture_load);
    if (ImGui::Button("Reload texture pack")) reload_textures_ = true;
    ImGui::EndDisabled();
    ImGui::TextDisabled("PNG files in textures/load in the data folder (or folders in it), drawn in place of the textures they are named after.");
    ImGui::Checkbox("Dump textures", &s_.texture_dump);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_.texture_dump);
    ImGui::Checkbox("With mip levels", &s_.texture_dump_mips);
    ImGui::EndDisabled();
    ImGui::Checkbox("Read every replacement at the start", &s_.texture_preload);
    ImGui::SameLine();
    ImGui::TextDisabled("(none drawn a frame late; a large pack takes memory and start-up time)");
    ImGui::TextDisabled("Each texture the game draws saved once to textures/dump, named <hash>_<format>_<width>x<height>.png (C4, C8 and C14X2 add _<palette hash>).");
    ImGui::TextDisabled("Both take effect when the menu closes (loading switched on reads the folder again; Reload reads it again for "
                        "files added, edited or removed while the game runs).");
    ImGui::Separator();
    // The page's settings as a new punchout.ini has them (the window's place, full screen, the
    // display and the graphics device kept: they're where this one is).
    if (ImGui::Button("Back to the default picture settings")) {
        const Settings d = default_settings();
        s_.aspect_w = d.aspect_w, s_.aspect_h = d.aspect_h, s_.aspect_auto = d.aspect_auto, s_.hud = d.hud;
        s_.hud_placement = d.hud_placement, s_.hud_inset_x = d.hud_inset_x, s_.hud_inset_y = d.hud_inset_y;
        s_.scaling = d.scaling, s_.smooth = d.smooth, s_.smaa = d.smaa, s_.fsr = d.fsr, s_.sharpness = d.sharpness;
        plain_colours(s_);
        s_.look = d.look, s_.scanlines = d.scanlines, s_.mask = d.mask, s_.scale = d.scale, s_.anisotropy = d.anisotropy;
        s_.msaa = d.msaa, s_.fsr3 = d.fsr3, s_.fsr3_frame_generation = d.fsr3_frame_generation, s_.lod_bias = d.lod_bias;
        s_.true_color = d.true_color, s_.vsync = d.vsync, s_.low_latency = d.low_latency, s_.late_read = d.late_read, s_.keep_speed = d.keep_speed, s_.frame_rate = d.frame_rate;
        s_.frame_rate_hz = d.frame_rate_hz, s_.menu_size = d.menu_size;
        s_.performance_overlay = d.performance_overlay, s_.match_refresh = d.match_refresh, s_.variable_refresh = d.variable_refresh;
        s_.hide_cursor = d.hide_cursor, s_.pause_unfocused = d.pause_unfocused;
        display_.set_picture(picture_of(s_));
    }
}

// The one notice there is may be replaced (the sound's key, a battery running low).
void Menu::disc_away(bool away) {
    if (away && (!disc_away_ || SDL_GetTicks() >= banner_until_))
        notify("The game's files can't be reached (a drive or network that went away?). The game waits for them.", 86'400'000);
    else if (!away && disc_away_)
        notify("The game's files are back.", 3000);
    disc_away_ = away;
}

// Players one and two play with each other's controller from now on; false where one of them has none.
bool Menu::change_places(bool really) {
    const uint32_t one = display_.pad_id(0), two = display_.pad_id(1);
    std::string first, second;
    for (const auto& c : display_.controllers()) {
        if (c.id == one) first = c.key;
        if (c.id == two) second = c.key;
    }
    if (!one || !two || first.empty() || second.empty()) return false;
    if (really) s_.controller1 = second, s_.controller2 = first;
    return true;
}

std::string Menu::read_at_start() const {
    return std::to_string(s_.language) + (s_.widescreen ? "w" : "n") + std::to_string(s_.sound) + s_.gpu;
}

// The game again from its start, once its save under way is made and the settings are written.
void Menu::restart_game() {
    if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
    (void)qilin::rt::wait_for_files();
    if (!save_settings(folder_, s_)) {
        notify("The settings couldn't be saved: the game isn't started again.", 8000);
        return;
    }
    if (!save_under_way(std::chrono::milliseconds(500))) restart_program();
    restart_wait_.begin(SDL_GetTicks());
    close_asked_ = true;
    notify("The game finishes its save, then starts again.", 10'000);
}

// Beside a setting the game or the graphics device is only asked for at the start: changed, it can be had now.
void Menu::offer_restart(const char* where) {
    if (read_at_start() == at_start_) return;
    ImGui::TextWrapped("The game takes this change as it starts. What isn't saved yet is lost by a restart.");
    ImGui::PushID(where);
    if (ImGui::Button("Restart the game")) restart_game();
    ImGui::PopID();
}

void Menu::restart_when_saved() {
    if (!restart_wait_.on() || open_) return;
    switch (restart_wait_.step(save_under_way(std::chrono::milliseconds(500)), game_parked(), SDL_GetTicks())) {
        case RestartWait::Act::none: break;
        case RestartWait::Act::park: request_pause(true); break;
        case RestartWait::Act::restart: restart_program();
    }
}

void Menu::game_page() {
    ImGui::SeparatorText("Save recovery");
    ImGui::TextWrapped("The five latest previous copies of each save are kept, and one for each of the seven days before them. "
                       "Restore restarts the game; the current save is backed up first.");
    if (ImGui::TreeNode("Previous saves")) {
        if (!history_loaded_ || ImGui::Button("Refresh previous saves")) { save_history_ = save_backups(folder_); history_loaded_ = true; }
        const auto& backups = save_history_;
        if (backups.empty()) ImGui::TextDisabled("No previous saves yet.");
        for (size_t i = 0; i < backups.size(); ++i) {
            ImGui::PushID(int(i));
            ImGui::TextWrapped("%s", backups[i].label.c_str());
            if (ImGui::Button("Restore and restart")) {
                if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
                // The settings are saved on the way if they can be; a run whose settings can't be
                // saved (punchout.ini unreadable, a read-only folder) can still restore a save.
                (void)qilin::rt::wait_for_files();  // (settings written before; the game's own save under way, restart_program waits for)
                const bool settings_saved = save_settings(folder_, s_);
                if (request_save_restore(folder_, backups[i].file, restore_note_)) {
                    if (!settings_saved) qilin::rt::log("settings: not saved before the save restore's restart");
                    restore_pending_ = true;
                    // (The restore is asked for already: however the program ends, it is done at the next start.)
                    if (!save_under_way(std::chrono::milliseconds(500))) restart_program();
                    qilin::rt::log("restore: the game finishes its save first");
                    restart_wait_.begin(SDL_GetTicks());
                    close_asked_ = true;
                    notify("The game finishes its save, then starts again.", 10'000);
                }
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    if (restore_pending_) {
        ImGui::TextUnformatted("A save restore is queued for the next start.");
        if (ImGui::Button("Cancel queued restore") && cancel_save_restore(folder_, restore_note_))
            restore_pending_ = false;
    }
    if (!restore_note_.empty()) ImGui::TextWrapped("%s", restore_note_.c_str());
    // A copy of the game's save as it is now, to keep or take to another computer (its data folder's
    // nand/title/00010000/52375050 holds the same files): the game is parked while the menu is open,
    // so nothing is half written.
    if (ImGui::Button("Copy the save to a folder")) export_note_ = export_save();
    ImGui::SameLine();
    if (ImGui::Button("Open the data folder")) {
        // (Saves, screenshots, captures and texture packs are all in it.)
        std::string url = "file://";
        const std::u8string generic = folder_.generic_u8string();
        const std::string path(generic.begin(), generic.end());
        if (!path.starts_with('/')) url += '/';
        for (unsigned char c : path) {
            if (std::isalnum(c) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') url += char(c);
            else {
                char hex[4];
                std::snprintf(hex, sizeof hex, "%%%02X", c);
                url += hex;
            }
        }
        if (!SDL_OpenURL(url.c_str())) export_note_ = std::string("The folder couldn't be opened: ") + SDL_GetError() + ". It is " + qilin::utf8_path(folder_);
        else export_note_.clear();
    }
    if (!export_note_.empty()) ImGui::TextWrapped("%s", export_note_.c_str());
    qilin::text::language_list(s_.menu_language);
    ImGui::SeparatorText("The Wii's own settings (read the next time the game starts)");
    // The disc's languages among the settings' (1 to 5: the European disc's); one it hasn't is its default (sc.cpp).
    const auto offered = [](int i) { return !build::chosen() || build::running().offers_language(unsigned(i)); };
    const int lang = std::clamp(int(s_.language), 1, 5);
    if (ImGui::BeginCombo("Language", offered(lang) ? kLanguages[lang] : "(the disc's own)")) {
        for (int i = 1; i <= 5; ++i)
            if (offered(i) && ImGui::Selectable(kLanguages[i], i == lang)) s_.language = unsigned(i);
        ImGui::EndCombo();
    }
    ImGui::Checkbox("Widescreen (16:9; off: 4:3)", &s_.widescreen);
    static constexpr const char* kSound[] = {"Mono", "Stereo"};
    int sound = std::clamp(int(s_.sound), 0, 1);
    if (ImGui::Combo("Sound", &sound, kSound, 2)) s_.sound = unsigned(sound);
    offer_restart("console");

    ImGui::SeparatorText("About");
#if defined(QILIN_MENU_HANDHELD)
    ImGui::TextWrapped("Punch-Out!! QilinRecomp %s: a static recompilation, the game's own code compiled for this device.",
                       PUNCHOUT_VERSION);
#else
    ImGui::TextWrapped("Punch-Out!! QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       PUNCHOUT_VERSION);
#endif
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT). SMAA (MIT, Jimenez et al.). "
                       "AMD FidelityFX FSR 1 (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(settings_file(folder_)).c_str());
    ImGui::TextWrapped("Saves and the pipeline cache: %s", qilin::utf8_path(folder_).c_str());
    // (A phone, a tablet and a handheld have no F12.)
    if (ImGui::Button("Save a screenshot")) screenshot();
    ImGui::SameLine();
    if (ImGui::Button("Copy details for a report")) {
        // The program, the computer and the settings that aren't the defaults. No names of folders or
        // of the player's own devices (changed_settings).
        std::string text = std::string("Punch-Out!! QilinRecomp ") + PUNCHOUT_VERSION + "\nSystem: " + qilin::rt::platform() + ", " +
                           std::to_string(SDL_GetNumLogicalCPUCores()) + " threads, " + std::to_string(SDL_GetSystemRAM()) +
                           " MB of memory\nGraphics: " + display_.device_name() + ", " + display_.gpu().driver + "\nInternal resolution: " +
                           std::to_string(running_scale_) + "x\nSettings not at their defaults:\n";
        for (const std::string& line : changed_settings(s_)) text += "  " + line + "\n";
        details_note_ = SDL_SetClipboardText(text.c_str()) ? "Copied: paste it into your report." : "The system refused the copy.";
    }
    if (!details_note_.empty()) ImGui::TextDisabled("%s", details_note_.c_str());
}

void Menu::Mailbox::post(std::string text, uint64_t ms) {
    const std::lock_guard hold(lock);
    notices.emplace_back(std::move(text), ms);
}

std::vector<std::pair<std::string, uint64_t>> Menu::Mailbox::take() {
    const std::lock_guard hold(lock);
    return std::exchange(notices, {});
}

}  // namespace punchout
