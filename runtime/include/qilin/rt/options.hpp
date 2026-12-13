// Checked numeric values for runtime options and diagnostic arguments.
#pragma once

#include <cerrno>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace qilin::rt {
inline std::string_view trim_number(std::string_view text) {
    constexpr std::string_view whitespace = " \t\n\r\f\v";
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

template <std::integral T>
std::optional<T> parse_integer(std::string_view text) {
    text = trim_number(text);
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) return std::nullopt;
    }
    if (text.empty()) return std::nullopt;
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

inline std::optional<double> parse_finite_real(std::string_view text) {
    const std::string number(trim_number(text));
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(number.c_str(), &end);
    if (errno == ERANGE || end == number.c_str() || end != number.c_str() + number.size() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

template <std::integral T>
std::optional<T> env_integer(const char* name) {
    if (const char* text = std::getenv(name)) return parse_integer<T>(text);
    return std::nullopt;
}

inline std::optional<double> env_finite_real(const char* name) {
    if (const char* text = std::getenv(name)) return parse_finite_real(text);
    return std::nullopt;
}

struct DiagnosticAspect {
    unsigned width, height;
    std::string_view hud;
};

inline std::optional<DiagnosticAspect> parse_diagnostic_aspect(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == text.npos) return std::nullopt;
    const auto width = parse_integer<unsigned>(text.substr(0, colon));
    text.remove_prefix(colon + 1);
    const auto comma = text.find(',');
    const auto height = parse_integer<unsigned>(text.substr(0, comma));
    const auto hud = comma == text.npos ? std::string_view("edges") : trim_number(text.substr(comma + 1));
    if (!width || *width == 0 || !height || *height == 0 || (hud != "edges" && hud != "middle" && hud != "stretched"))
        return std::nullopt;
    return DiagnosticAspect{*width, *height, hud};
}

}  // namespace qilin::rt
