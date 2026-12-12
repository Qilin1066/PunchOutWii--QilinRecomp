// FSR 3's motion vectors (renderer.cpp, draw_motion): a draw of the 3D scene
// again, its position made as gx.vert makes it (the same maths in the same
// order, so the same depth) from this frame's state and from the last
// frame's: the frame's states with every position matrix and projection as
// the frame before had them (interp.cpp's Blender at phase 0). Both clip
// positions go to host/src/fsr3/fsr3_object_motion.frag, which writes the
// difference in render pixels.
#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 14) in uvec3 a_mtx;
layout(location = 0) out vec4 now;
layout(location = 1) out vec4 before;

// gx::State as vec4s (state.glsl's State; renderer.cpp checks the numbers):
// 312 to a state, the position matrices from 0, the projection's rows at
// 200 and the pixel centre at 204.
const uint kStateVec4s = 312u, kProjection = 200u, kPixelCenter = 204u;
layout(std430, set = 0, binding = 0) readonly buffer Now { vec4 now_v[]; };
layout(std430, set = 1, binding = 0) readonly buffer Before { vec4 before_v[]; };
layout(push_constant) uniform Push {
    layout(offset = 16) uint state;
} pc;

invariant gl_Position;

// gx.vert's position, from one of the two buffers.
#define PLACE(V, OUT)                                                                                              \
    {                                                                                                              \
        uint base = pc.state * kStateVec4s;                                                                        \
        uint posidx = a_mtx[0] & 0xFFu;                                                                            \
        vec4 P0 = V[base + posidx], P1 = V[base + posidx + 1u], P2 = V[base + posidx + 2u];                        \
        vec4 pos = vec4(dot(P0, rawpos), dot(P1, rawpos), dot(P2, rawpos), 1.0);                                   \
        vec4 o_pos = vec4(dot(V[base + kProjection], pos), dot(V[base + kProjection + 1u], pos),                   \
                          dot(V[base + kProjection + 2u], pos), dot(V[base + kProjection + 3u], pos));             \
        vec4 pixel_center = V[base + kPixelCenter];                                                                \
        o_pos.z = o_pos.w * pixel_center.w - o_pos.z * pixel_center.z;                                             \
        o_pos.xy *= sign(pixel_center.xy * vec2(1.0, -1.0));                                                       \
        o_pos.xy = o_pos.xy - o_pos.w * pixel_center.xy;                                                           \
        OUT = vec4(o_pos.x, -o_pos.y, o_pos.z, o_pos.w);                                                           \
    }

void main() {
    vec4 rawpos = vec4(a_pos, 1.0);
    vec4 here, there;
    PLACE(now_v, here)
    PLACE(before_v, there)
    now = here;
    before = there;
    gl_Position = here;
}
