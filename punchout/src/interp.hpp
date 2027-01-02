// Pictures between two of the game's frames (frame rates above its own), as
// Mario Kart's interp.hpp, from which this is ported.
//
// The game draws once per retrace, 60 times a second, and nothing it does
// depends on drawing more (docs/enhancements.md, B), so more pictures a second
// come from here: the renderer keeps two consecutive recorded frames and draws
// the newer one's draw list again with its position matrices moved part of the
// way back towards the older one's. The guest takes no part and can't see it.
//
// Which matrix of the older frame belongs to a matrix of the newer one is told
// by the tags the native loader gives (mtxtag.cpp; gx.hpp's Load), and by an
// indexed load's own address: the n-th load by one tag (and id) into one slot
// in each frame is the same thing, as long as both frames have as many. Each
// loaded matrix is split into the camera's view (given with the tag) and the
// model's own; the two are blended apart, rotations as rotations, and put
// together again. What has no partner keeps its place in the world under the
// blended camera; a camera that cuts, a model that jumps, flat (orthographic)
// drawing and anything untagged are drawn as the newer frame has them.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "gx.hpp"
#include "qilin/rt/system.hpp"
#include "settings.hpp"

namespace punchout::mtxtag {
// The matrix loader, natively (mtxtag.cpp): for rt::provide, with the plan
// marking 801F5AF4-801F5B44 replaced. Asking for it is what says it is in
// (installed()).
std::span<const qilin::rt::Provided> replacements();
bool installed();
}  // namespace punchout::mtxtag

namespace punchout::interp {

// ---- pacing (main.cpp)

// Pictures between frames can be offered: the tagged matrix loader is in the
// build (mtxtag::replacements() was given to the runtime).
bool supported();
// The frame-rate setting, with the display's refresh in Hz (0: not known).
// original: every frame is shown as it comes, nothing is held back
// and nothing blended. display and unlimited: the newest frame is held for
// one tick while pictures blended from the one before towards it are
// shown, one a refresh (display) or as fast as they draw (unlimited).
void set_frame_rate(FrameRate rate, double display_hz);
// display or unlimited is chosen (and supported): the main loop asks the
// renderer for pictures between frames (Renderer::render_between).
bool between_frames();
// unlimited: present without waiting for the retrace.
bool unlimited();
// custom: at a rate of the player's own, given to set_frame_rate in the display's place.
bool custom();
// How many pictures a tick, where the rate they are shown at is a whole multiple of the game's (within half a
// percent); 0: it isn't, or isn't known. between_clock.hpp has the phases.
unsigned steps();
// The game's tick, in nanoseconds.
double tick_ns();
void set_game_percent(int percent);  // the game at so many percent of its speed (os.hpp, set_game_speed)

// ---- blending (renderer.cpp)

// A model's matrix in two frames (three rows of four), taken apart so that what turns
// between them keeps its size: a rotation, a scale and a translation, each blended alone.
struct Motion {
    enum class Kind : uint8_t {
        entries,        // no rotation describes one of them (flat, or mirrored in one frame only): entry by entry
        axes,           // a scale along the model's own axes (s: three), then the rotation
        stretch_first,  // sheared: a stretch (s: a symmetric 3x3), then the rotation
        stretch_last,   // sheared: the rotation, then a stretch (a wheel spinning in a scaled car)
    } kind;
    float q[2][4], s[2][9];
    float m[2][12];
};
void motion_of(const float a[12], const float b[12], Motion& out);
void motion_at(const Motion& motion, float t, float out[12]);

// Two rows (S and T) of a texture matrix that turns the texture about a point (6 to 60
// degrees a tick), as that turn: entry by entry the texture
// shrinks towards the point between frames (by 5% at 36 degrees) and its centre wanders.
struct TextureTurn {
    float angle;   // radians, the short way round
    float at[2];   // the point that stays, in texture coordinates
};
bool texture_turn(const float a[2][4], const float b[2][4], TextureTurn& out);
void texture_turned(const float a[2][4], const TextureTurn& turn, float t, float out[2][4]);

// Whether a view's field of view or depth range jumps from one frame to the next: a cut the camera's
// place and turn don't show.
bool projection_jump(const gx::View& a, const gx::View& b);

class Blender {
public:
    // Pair `cur`'s matrix loads and views with `prev`'s (once a frame, as it
    // arrives). False: nothing of this frame can be blended (the picture
    // between is the newer frame's).
    bool pair(const gx::Frame& prev, const gx::Frame& cur);
    // `cur`'s states for a picture at `phase` (0 to 1) into `out` (room for
    // cur.states.size()): position and normal matrices, lights and
    // projections moved towards the frame before; at 1, cur's own, bit for bit.
    void states(const gx::Frame& cur, float phase, gx::State* out);
    // What the last pair() found (the tests, the stats line).
    struct Counts {
        uint32_t loads = 0, paired = 0, alone = 0, jumped = 0, views = 0, cuts = 0;
        uint32_t textures = 0, texture_snaps = 0;  // texture matrices blended, and left as the newer frame has them (a wrap, a jump)
        bool still = false;  // pair() was false because nothing moved since the frame before
    };
    const Counts& counts() const { return counts_; }

private:
    void pair_textures(const gx::Frame& prev, const gx::Frame& cur);
    struct Key {
        uint64_t key;  // tag and id
        uint32_t slot, view, index;
    };
    struct Pose {  // a camera: rotation (a quaternion) and eye position
        float q[4], t[3];
    };
    struct Prepared {
        uint8_t how;  // 0 as loaded, 1 paired, 2 alone (the newer matrix under the blended view)
        bool rests;     // (1, 2) where it is before the camera at both ends: exactly the game's own matrix
        Motion motion;  // (alone: only m[1])
        float mv0[12];  // paired: the older frame's matrix as it was loaded (phase 0 is exactly it)
        uint32_t prev;  // paired: the older frame's load
    };
    // A state's texture matrices (XF rows 30-59, GX_TEXMTX0-9) blended from those of the older
    // frame's matching material state under its first paired position load. Counts and image
    // bindings must agree: an animated texture moves without borrowing another material's transform.
    struct TexBlend {
        uint32_t state, groups;  // groups: bit g, the matrix at row 30 + 3g
        uint32_t turns;          // of those: turned about a point (texture_turn)
        float from[30][4];
    };
    std::vector<TexBlend> tex_;
    struct TextureState { uint32_t load, state; };
    std::vector<TextureState> prev_tex_states_, cur_tex_states_;
    std::vector<uint8_t> matched_loads_;
    struct ViewPair {
        bool blend;
        Pose from, to;      // the camera: rotation and eye position
        float inverse[12];  // of the newer view
        float projection[2][6];
        bool has_projection;
    };
    std::vector<Key> prev_keys_, cur_keys_;
    std::vector<Prepared> prepared_;  // one for each of cur's loads
    std::vector<ViewPair> views_;
    std::vector<float> last_step_;    // each view's eye movement in the pair before (below 0: not known)
    uint64_t stepped_serial_ = ~uint64_t{0};  // the newer frame of the pair last_step_ is from (gx::Frame::serial)
    std::vector<float> blended_;      // scratch: twelve floats a load, then a view
    Counts counts_;
};

// The maths, for the tests: motion_of and motion_at in one.
void blend_matrix(const float a[12], const float b[12], float t, float out[12]);

}  // namespace punchout::interp
