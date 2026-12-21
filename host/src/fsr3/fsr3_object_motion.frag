#version 450
// FSR 3's motion of what's drawn: each draw of the scene drawn again with
// its position made from this frame's matrices and from the last frame's
// (the game's vertex shader for it), which pass both clip positions. The
// motion is last frame's place less this one's, in render pixels.
// Compiled to SPIR-V by tools/gen/fsr3_motion_spirv.sh.
layout(push_constant) uniform Object {
    vec2 half_size;  // half the scene's viewport, render pixels
} pc;
layout(location = 0) in vec4 now;
layout(location = 1) in vec4 before;
layout(location = 0) out vec2 motion;
void main() {
    motion = before.w > 1e-6 && now.w > 1e-6 ? (before.xy / before.w - now.xy / now.w) * pc.half_size : vec2(0.0);
}
