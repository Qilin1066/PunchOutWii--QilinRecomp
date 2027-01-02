// The renderer (renderer.cpp): the guest's frames (gx.hpp) drawn with Vulkan
// on the main thread.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "gx.hpp"
#include "interp.hpp"
#include "qilin/host/vulkan.hpp"

namespace punchout {

// The EFB's passes since the renderer was made: how many, and the bytes of the EFB's colour and depth
// they read from memory as they began and wrote back as they ended (calculated from the passes'
// areas: what a GPU that draws in tiles moves, but for its own compression).
struct EfbTraffic {
    uint64_t frames = 0, passes = 0, read = 0, written = 0;
};

class Renderer {
public:
    // `scale`: the EFB's resolution as a multiple of the console's 640x528. `msaa`: set_msaa's.
    Renderer(qilin::host::Gpu& gpu, unsigned scale, unsigned anisotropy = 1, unsigned msaa = 1);
    ~Renderer();  // (good on a lost device too: host::DeviceLost, which any call that draws may throw on a thread that asked for it)
    // Tests: whether kept runs are drawn from a copy in the GPU's own memory (otherwise from the mapped buffers).
    bool kept_copied() const;
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Draw a frame's work (submitted to the GPU on return).
    void render(gx::Frame& frame);
    // A frame that isn't to be drawn (picture_skip.hpp): only what later frames need of it is taken over, and the
    // picture before stays. False, with nothing done, where a later frame would show the difference: render it then.
    bool leave_out(gx::Frame& frame);
    // For pictures between frames (interp.hpp; docs/enhancements.md, as Mario Kart's renderer).
    // render_held: render(), and the frame is kept (with the one before it; the one before
    // that goes back to the recorder). Its own picture is xfb()'s as ever.
    void render_held(std::unique_ptr<gx::Frame> frame);
    // The held frame's picture at `phase`, above 0 (the frame before it) and up to 1 (itself),
    // submitted to the GPU on return; in TRANSFER_SRC_OPTIMAL layout like xfb()'s, and good
    // until the third call after this one. Null when this frame can't be blended (the first
    // frame, a frame that doesn't start from a cleared EFB, a change of scene): show xfb()'s.
    const qilin::host::Image* render_between(float phase);
    // The frame held (the newer), what the pairing of its matrices with the frame before's
    // found, and the GPU's time for a picture between, averaged over those timed so far.
    const gx::Frame* held() const;
    // Back to frames as they come (or a sampler change): the frames held go back to the
    // recorder, after any picture between still drawing.
    void discard_held();
    const interp::Blender::Counts& pairing() const;
    double between_gpu_ms() const;
    uint64_t between_gpu_ns() const;  // the GPU's time for them since the start, and how many were timed
    uint64_t between_timed() const;
    // The latest external frame buffer copied to `address` (in
    // TRANSFER_SRC_OPTIMAL layout, sampled usage), or null if there's none.
    const qilin::host::Image* xfb(uint32_t address) const;
    // The picture last given to Display::present_image (xfb()'s), which the display draws again
    // under the settings menu (present_again): it isn't reused or destroyed until another takes
    // its place. Null: the display shows its own.
    void set_shown(const qilin::host::Image* image);
    // Anisotropic filtering for the game's textures: 1 (the console's), 2, 4,
    // 8 or 16, up to what the GPU allows. Waits for the GPU.
    void set_anisotropy(unsigned level);
    // A LOD bias added to every mipmapped texture's own, -2 to 2 (0: the game's alone): below 0
    // sharper in the distance, above blurrier. Waits for the GPU when it changes.
    void set_lod_bias(float bias);
    // True colour: an EFB with alpha (six bits a channel on the console, dithered) keeps all
    // eight bits, with no dither. Off, the console's own colour depth. From the next frame.
    void set_true_color(bool on);
    void give_back_memory();  // what is only kept for later, back to the system (it is short of memory)
    // Multisampling (MSAA), an enhancement: `samples` a pixel, 1 (none, the console's), 2, 4 or 8,
    // at most what the device has (the most below or at it). Polygons' edges are smoothed; what the
    // game reads of the EFB (its copies) is the samples resolved. Applied at the next frame's start
    // (the GPU idle, the EFB's picture carried over).
    void set_msaa(unsigned samples);
    unsigned scale() const;     // the internal resolution in use: less than asked for where the graphics card hasn't the memory
    // What a shortage of graphics memory has cost since the last call, for the player ("" mostly). Any thread.
    std::string take_notice();
    unsigned msaa() const;      // what set_msaa asked for, after the device's limit
    // Whether a cut-out whose depth is tested before texturing has its alpha test made for each sample too
    // (smoothed edges). Not on Apple's: with the early tests on, an M1 leaves the edges hard with it too.
    // PUNCHOUT_EARLY_COVER=0 takes their way elsewhere, to test it.
    static bool early_cover();
    // AMD FSR 3 (docs/enhancements.md, C), in multisampling's place: `mode` where the internal
    // resolution allows it (fsr3_allowed; otherwise off, and multisampling as set), its frame
    // generation for the pictures between frames, and its sharpening, 0 to 1. From the next frame.
    void set_fsr3(Fsr3 mode, bool frame_generation, float sharpness);
    // A frame render() drew, done with: kept while FSR 3 runs (the next frame's motion pairs its
    // matrices with this one's), else given back to the recorder.
    void finished(std::unique_ptr<gx::Frame> frame);
    unsigned max_msaa() const;  // the device's most (1: none)
    // Whether FSR 3 holds its GPU memory: made and in use, or turned off under five seconds ago
    // (then given back; made again when it's turned on).
    bool fsr3_holding() const;
    EfbTraffic efb_traffic() const;  // (the thread that renders)
    // Write the pipeline cache and the keys met since the last save, now (the
    // program is about to end without its destructors).
    void save_now();
    VkPipelineCache pipeline_cache() const;  // the one kept on disk, for the window's pipelines as well
    // Tests: where the driver's answer is taken for VK_ERROR_DEVICE_LOST: the next work given to the GPU,
    // the middle of the next frame's draws and copies, or every pipeline made from now on, on any thread.
    enum class LoseAt : uint8_t { never, submit, middle, pipeline };
    void lose_device(LoseAt at = LoseAt::submit);
    // Whether draws may use pipelines specialised to their shape (on unless
    // PUNCHOUT_UBERSHADER is set); off, everything draws with the ubershader.
    void set_specialization(bool on);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace punchout
