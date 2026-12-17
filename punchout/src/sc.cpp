// The console settings (revolution/sc) this port's Wii reports: the language,
// the aspect ratio and the sound from the settings file's [console]
// (settings.hpp, set before the game starts); the rest as a console of the
// disc's region holds them (builds.hpp's Region): its product area, and on a
// European disc EuRGB60, a PAL console at 60 Hz as a modern television takes
// it. A language the disc hasn't (English, German, French, Spanish, Italian on
// the European disc) is the disc's default instead.
#include <vector>

#include "boot.hpp"
#include "build.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

uint32_t g_aspect = 1;    // SC_ASPECT_RATIO_16x9 (1), the game's widescreen mode, or 4x3 (0)
uint32_t g_language = 1;  // SC_LANG_EN (1); the European disc also has DE (2), FR (3), ES (4), IT (5)
uint32_t g_sound = 1;     // SC_SOUND_MODE_STEREO (1) or MONO (0)
constexpr uint32_t kProgressive = 0;  // no component cable (VIGetDTVStatus says 0)

// The language the game is told: the settings' when the disc has it, else the disc's default.
uint32_t language() {
    const build::Running& r = build::running();
    return r.offers_language(g_language) ? g_language : r.default_language();
}

void SCInit(Cpu&) {}
void SCCheckStatus(Cpu& c) { c.r[3] = 0; }  // SC_STATUS_READY
void SCGetAspectRatio(Cpu& c) { c.r[3] = g_aspect; }
void SCGetEuRgb60Mode(Cpu& c) { c.r[3] = build::running().region->eurgb60 ? 1 : 0; }  // (vi.cpp runs the retrace at 60 Hz)
void SCGetLanguage(Cpu& c) { c.r[3] = language(); }
void SCGetProgressiveMode(Cpu& c) { c.r[3] = kProgressive; }
void SCGetSoundMode(Cpu& c) { c.r[3] = g_sound; }
void SCGetProductArea(Cpu& c) { c.r[3] = build::running().region->product_area; }

const build::Native kNatives[] = {
    {"SCInit", SCInit},
    {"SCCheckStatus", SCCheckStatus},
    {"SCGetAspectRatio", SCGetAspectRatio},
    {"SCGetEuRgb60Mode", SCGetEuRgb60Mode},
    {"SCGetLanguage", SCGetLanguage},
    {"SCGetProgressiveMode", SCGetProgressiveMode},
    {"SCGetSoundMode", SCGetSoundMode},
    {"SCGetProductArea", SCGetProductArea},
};

}  // namespace

void set_console(unsigned language, bool widescreen, unsigned sound) {
    g_language = language, g_aspect = widescreen ? 1 : 0, g_sound = sound;
}

std::span<const rt::Provided> sc_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

}  // namespace punchout
