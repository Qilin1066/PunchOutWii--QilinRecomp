// The face buttons by their printed letters (pad.hpp, face_buttons): a pad
// lettered A, B, X and Y gives each letter's bit, any other keeps the Xbox
// positions (south A, east B, west X, north Y).
#include "qilin/host/pad.hpp"
#include <cstdio>
int main() {
    using namespace qilin::host;
    using L = FaceLabel;
    using Faces = std::array<uint32_t, 4>;  // south, east, west, north
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const Faces positional{kPadA, kPadB, kPadX, kPadY};
    check(face_buttons({L::a, L::b, L::x, L::y}) == positional, "Xbox (ABXY) is unchanged");
    check(face_buttons({L::b, L::a, L::y, L::x}) == Faces{kPadB, kPadA, kPadY, kPadX},
          "Switch Pro / Joy-Con (BAYX): A is the east button, B the south one");
    check(face_buttons({L::a, L::x, L::b, L::y}) == Faces{kPadA, kPadX, kPadB, kPadY},
          "GameCube-style (AXBY): B west, X east");
    check(face_buttons({L::other, L::other, L::other, L::other}) == positional, "PlayStation shapes keep the positions");
    check(face_buttons({L::unknown, L::unknown, L::unknown, L::unknown}) == positional, "unknown labels keep the positions");
    check(face_buttons({L::b, L::a, L::y, L::unknown}) == positional, "one unknown label keeps the positions");
    check(face_buttons({L::a, L::a, L::x, L::y}) == positional, "a letter twice keeps the positions");
    static_assert(face_buttons({L::b, L::a, L::y, L::x})[1] == kPadA, "usable at compile time");
    return failures ? 1 : 0;
}
