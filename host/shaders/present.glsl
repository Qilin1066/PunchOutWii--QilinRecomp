// What the window's picture shaders share: the frame, and the look's numbers.
layout(set = 0, binding = 0) uniform sampler2D frame;  // filtered or not, as the settings say

layout(push_constant) uniform Push {
    vec2 lines;       // the console's picture in its own pixels (640 x 480 at 60 Hz): the CRT's raster
    float scanlines;  // CRT: how dark the gaps between raster lines are, 0..1
    float mask;       // CRT: the phosphor stripes' strength, 0..1
    vec4 red, green, blue;  // the player's own colours (graded)
    float power;
} push;

// The player's own colours (picture.hpp's colours_of): the last thing done to the picture, inside whichever pass draws
// it into the window. A constant of the pipeline's: with nothing asked for, the driver leaves the term out.
layout(constant_id = 0) const bool GRADED = false;
// `red`, `green`, `blue`: each result's share of the three, and what is added; `power`: 1 / gamma.
vec3 graded(vec3 c, vec4 red, vec4 green, vec4 blue, float power) {
    if (!GRADED) return c;
    const vec4 from = vec4(c, 1.0);
    const vec3 colour = clamp(vec3(dot(red, from), dot(green, from), dot(blue, from)), 0.0, 1.0);
    if (power == 1.0) return colour;
    return pow(colour, vec3(power));
}
vec3 graded(vec3 c) { return graded(c, push.red, push.green, push.blue, push.power); }
