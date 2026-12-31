// The GPU's front end (gpu.cpp).
#pragma once

#include <functional>
#include <cstdint>

#include "qilin/rt/cpu.hpp"

namespace punchout {

namespace gx {
struct Frame;
}

struct Stats {
    uint64_t fifo_bytes = 0, draws = 0, vertices = 0, display_lists = 0, indexed_loads = 0;
    uint64_t display_lists_copied = 0;  // of display_lists, those decoded from the copy made as the call was sent
    uint64_t xfb_copies = 0, texture_copies = 0;
};

// Map the GPU's registers (CP, PE, PI, the write-gather pipe); init_hardware calls it.
void init_gpu();
// What the decoder has seen, as of its last batch.
Stats gpu_stats();
// How long the guest has waited for the GPU thread (for room in its queue, and in catch_up_gpu), in all.
uint64_t fifo_wait_ns();
// The GPU thread decodes everything the guest has sent it before this returns (the guest's
// thread; the GPU's registers do it as a display list is begun, see gpu.cpp).
void catch_up_gpu();
// The game gives memory up in the CPU's cache (DCInvalidateRange; the guest's thread), and goes on at
// `return_address`. Where that is a copy of the EFB to a texture (GXCopyTex), what it has sent the GPU
// until then is decoded before it goes on past the next burst (gpu.cpp).
void memory_given_to_gpu(uint32_t return_address);
// Whether the program has such a copy after any of its calls to the function that returns to
// `return_address` (DCInvalidateRange); memory_given_to_gpu says so in the log, once, where it has none.
bool face_copies_found(uint32_t return_address);

// A position matrix load as GXLoadPosMtxImm writes it (mtxtag.cpp, the guest's thread):
// command 0x10, eleven more words than one, the XF address, and the twelve words at guest
// address `matrix`, to the pipe; and for the recorder, who loads it (gx.hpp's Load::tag), which
// of the caller's things it is (`id`, 0: nothing to tell) and the camera's view matrix then
// (twelve floats, GX's layout). Tag 0 (and no view): untagged. As Mario Kart's.
void load_position_matrix(qilin::rt::Cpu& c, uint32_t matrix, uint32_t xf_address, uint32_t tag, const float view[12], uint32_t id = 0);
// The same tag for the tests, which write their own bytes: for the XF load that starts
// `stream_offset` bytes into everything sent on to the decoder so far.
void tag_matrix_at(uint64_t stream_offset, uint32_t tag, const float view[12], uint32_t id = 0, uint8_t context = 0);
// The context (gx.hpp's kContext...) the matrices loaded from now on carry; returns the one before.
uint8_t set_matrix_context(uint8_t context);

// punchout --bench-record <file.dff> [times]: decode and record a frame
// captured with PUNCHOUT_DFF that many times (default 200) and print how
// long recording it takes (no window, no game run; RAM and registers from the
// log). For measuring the recorder, the CPU's part of drawing. Returns the
// exit code.
int bench_recording(const char* dff_path, unsigned times);
// Commands decoded and recorded at once, on this thread (tests: nothing sent through the pipe meanwhile).
void decode_bytes(const uint8_t* bytes, size_t size);
// --render-dff <file.dff> <out.ppm>: replay a captured frame `loops` times through the recorder,
// giving each frame made to `draw` (main.cpp renders them and writes the last).
void replay_dff(const char* dff_path, unsigned loops, const std::function<void(gx::Frame&)>& draw);


}  // namespace punchout
