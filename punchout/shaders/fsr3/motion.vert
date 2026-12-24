#version 450
#extension GL_GOOGLE_include_directive : require
// FSR 3's motion vectors (renderer.cpp, draw_motion): the scene's triangles once more, with where each
// vertex is this frame and where last frame's matrices have it; the host's fragment shader takes the
// difference. Drawn over the scene's own depth, so gl_Position is made by the same code as gx.vert's
// (state.glsl: after a change to that file, make fsr3_shaders.inc again too).
#define MOTION
#include "../state.glsl"

layout(location = 0) in vec3 position;
layout(location = 14) in uvec3 matrix_rows;  // (the lowest byte is the position's)

layout(location = 0) out vec4 now;
layout(location = 1) out vec4 then;
invariant gl_Position;

void main() {
    uint row = matrix_rows.x & 0xFFu;
    gl_Position = clip_position(false, eye_position(false, position, row));
    now = gl_Position;
    then = clip_position(true, eye_position(true, position, row));
}
