// Vulkan 1.3: the instance, the one device we draw with, and small helpers.
//
// The baseline (docs/roadmap-and-design-targets.md, "Vulkan baseline"): 1.3
// core, and of its optional features only what Mesa's v3dv driver gives a
// Raspberry Pi 4. Anything required is checked when the device is created, and
// a missing piece stops the program with its name: there are no fallbacks.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <volk.h>
#if defined(__APPLE__)
#include <vulkan/vulkan_beta.h>  // VK_KHR_portability_subset
#endif

#include <cstdint>
#include <span>
#include <functional>
#include <string>
#include <vector>

namespace qilin::host {

[[noreturn]] void die(const char* format, ...);
void check(VkResult r, const char* what);  // dies with the call's name and the error, by name
const char* result_name(VkResult r);       // "VK_ERROR_DEVICE_LOST", or "an unknown result"
// VK_ERROR_DEVICE_LOST (the driver stopped or reset the GPU) as check throws it on a thread that asked
// for that with throw_lost(true): its caller makes the device again (main.cpp) or ends its thread's
// work. On any other thread it ends the program, as every other error does. throw_lost gives back
// what the thread had asked for before. (Billy Hatcher QilinRecomp's.)
struct DeviceLost {
    const char* call;  // the call that said so (a literal)
};
bool throw_lost(bool on);
// Where die's message goes instead of only stderr: the program's own fatal
// path (its log), which doesn't return. Unset, die writes to stderr and exits.
void set_fatal_handler(void (*handler)(const char* message));
// A line for the log: to the handler, or to stderr without one.
void set_log_handler(void (*handler)(const char* line));
void note(const char* format, ...);
// Waits for a fence the GPU signals when it has finished `what`: said in the log after five seconds,
// and the end, with what the player can do, after thirty.
void wait_fence(VkDevice device, VkFence fence, const char* what);

namespace detail {
// A driver's list can grow between counting and filling it. Discard partial
// results and give persistently changing lists a bounded failure path.
template <typename T, typename Query>
VkResult enumerate(std::vector<T>& entries, Query query) {
    std::vector<T> pending;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        const auto counted = query(&count, nullptr);
        if (counted != VK_SUCCESS) return counted;
        pending.resize(count);
        if (count != 0) {
            const auto result = query(&count, pending.data());
            if (result == VK_INCOMPLETE) continue;
            if (result != VK_SUCCESS) return result;
            if (count > pending.size()) return VK_ERROR_INITIALIZATION_FAILED;
            pending.resize(count);
        }
        entries.swap(pending);
        return VK_SUCCESS;
    }
    return VK_INCOMPLETE;
}
}  // namespace detail

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;  // graphics, compute, transfer and (with a surface) present
    uint32_t family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::string name;
    // Optional features, enabled where the device has them (the renderer
    // approximates without them, and says so once): GX's logic ops, its line
    // widths and its point sizes.
    bool logic_op = false, wide_lines = false, large_points = false;
    // Dual-source blending (dualSrcBlend, with at least one attachment): GX's constant destination
    // alpha under a blend that reads the source's alpha. QILIN_NO_DUAL_SOURCE=1: off.
    bool dual_source = false;
    float max_line_width = 1.0f, max_point_size = 1.0f;
    // VK_KHR_present_id + VK_KHR_present_wait: the display can wait until a
    // frame is on screen, to keep at most one queued behind it (latency).
    bool present_wait = false;
    // VK_EXT_swapchain_maintenance1: a fence for each present, signalled once the presentation
    // engine is done with what it waits on (the display destroys those only then).
    bool present_fences = false;
    // VK_EXT_extended_dynamic_state3's blend enable, equation and write mask:
    // one pipeline serves every blend state, set per draw instead of compiled
    // in (no pipeline to build when the game uses a new one). dynamic_logic:
    // the logic op too (with VK_EXT_extended_dynamic_state2's). QILIN_NO_DYNAMIC_BLEND=1: off.
    bool dynamic_blend = false, dynamic_logic = false;
    // Storage images read and written without a format in the shader, and the extended storage
    // formats (AMD FSR 3's passes: host/src/fsr3): both turned on where the device has them.
    bool storage_without_format = false;
    // Anisotropic texture filtering: the most the device allows, or 1 without it.
    float max_anisotropy = 1.0f;
    // Whether a sampler's LOD bias has an effect. Metal's samplers have none (VK_KHR_portability_subset's
    // samplerMipLodBias): the shader adds it there.
    bool sampler_lod_bias = true;
    // Every device here that could draw (the settings menu offers them): two of one name are "X" and "X (2)".
    std::vector<std::string> usable;
    // Why the device the settings name isn't the one drawing (empty: it is, or none is named).
    std::string not_preferred;
    // For the start-up log: the driver ("NVIDIA 566.36 (driver version ...), Vulkan 1.3.289, loader
    // 1.4.304") and every Vulkan layer the loader offers, "<name> (<what it says it is>)". Another
    // program's implicit layer (an overlay, a recorder, a shader cache: Steam's, OBS's, RivaTuner's...)
    // is loaded into the game without being asked for.
    std::string driver;
    std::vector<std::string> layers;

    // `instance_extensions`: what the window system needs (none when headless).
    // `surface`: if given, the queue must be able to present to it.
    static Gpu create(std::span<const char* const> instance_extensions, bool want_swapchain,
                      VkSurfaceKHR (*make_surface)(VkInstance, void*) = nullptr, void* surface_arg = nullptr,
                      VkSurfaceKHR* surface_out = nullptr);
    void destroy();
    // Whether a graphics card takes work just now: after a lost device its driver may be away for a while
    // (being updated, or started again). `software`: the processor counts too (it drew before). Asked
    // with an instance of its own, so not while a Gpu is in use. QILIN_TEST_NO_CARD=<n> (tests): the
    // first n answers are no.
    static bool offered(bool software);

    // The device to use when it's there (by its name; empty: the best one).
    // Set before create.
    static void prefer(const std::string& name);
    // Other programs' overlay and capture layers (Steam's overlay and Fossilize, OBS, RivaTuner, Overwolf,
    // Bandicam, ReShade, Epic's overlay, MangoHud) left out of the game, through the loader's own
    // switches, for when one stops the game starting. Set before create (it sets the loader's
    // environment variables for this process).
    static void leave_out_overlays();
    static bool overlays_left_out();
    // Whether a layer's name is one of those (any case).
    static bool overlay_layer(const std::string& name);

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const;
    // Whether saved pipeline cache data (vkGetPipelineCacheData's) is this device's and driver's, by its
    // header: Vulkan takes only such data, and some drivers fail badly on another's or a damaged one.
    bool pipeline_cache_fits(const void* data, size_t size) const;
};

// vkQueueSubmit2, asked again for three seconds where the card has no memory for the work just now (on
// Windows a submission is where a card that another program has filled says so: nothing of it has run
// then, and it may go through once the frames before are done). `make_room` gives back what is only
// kept for later. Any other failure, or no memory after that, ends the game as check does. From the
// thread that owns the queue.
void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& make_room = {});

// Saving the pipeline cache and its keys: a save that fails is tried again later, but once
// kTries in a row have failed (a read-only or full folder) not again this session.
struct SaveFailures {
    static constexpr int kTries = 3;
    int in_a_row = 0;
    bool given_up() const { return in_a_row >= kTries; }
    // Counts a save; true for the failure that gives up (to be told once).
    bool record(bool saved) {
        if (given_up()) return false;
        in_a_row = saved ? 0 : in_a_row + 1;
        return given_up();
    }
};

// A buffer or image with its own memory (the renderer will pool these).
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    static Buffer host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // For what the GPU writes and the processor reads: cached memory where the device has it (reading
    // uncached memory is many times slower), coherent either way.
    static Buffer host_readable(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // One in the GPU's own memory, not mapped; empty where there is no room for it (tests: refused as Image::try_create's are).
    static Buffer try_local(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // Mapped memory (`read`: for the processor to read); empty, instead of the program's end, where there is no
    // room for it just now.
    static Buffer try_mapped(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, bool read);
    void destroy(const Gpu& gpu);
};
// (Tests: QILIN_REFUSE_IMAGES=<first>[-<last>], or set_refused_images.) The images asked for by
// try_create and the like, counted from 1, whose memory is said to be refused.
void set_refused_images(uint64_t first, uint64_t last);
bool image_refused();  // counts one, and says whether it is among them
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0, levels = 1;
    // Depth formats get a depth view; others a colour view of every level. `samples`: a
    // multisampled image's, for drawing into (one level).
    static Image create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                        uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT);
    // The same, but none (no `image`) where the memory for it is refused: for what the game can go on
    // without, or with a smaller one. Any other failure ends the game as create's does.
    static Image try_create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                            uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT);
    void destroy(const Gpu& gpu);
};

// One layout transition with synchronization2, for everything the image needs
// (and an execution and memory dependency on all earlier work on the queue).
void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
bool is_depth(VkFormat format);
// A 4-byte-a-pixel colour image in TRANSFER_SRC_OPTIMAL layout, read back as
// its bytes, row by row with no padding (F9's capture). Waits for the GPU:
// the caller must be the one thread submitting to gpu.queue.
std::vector<uint8_t> read_image(const Gpu& gpu, const Image& image);

}  // namespace qilin::host
