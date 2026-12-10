// SPDX-License-Identifier: GPL-3.0-only
// Attribute value parsers, ported from omen_*_parse.c.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace omen {

constexpr int ZONE_COUNT = 4;
constexpr int MAX_CURVE_POINTS = 8;
constexpr size_t GRADIENT_MAX_COLORS = 16;
constexpr size_t GRADIENT_MAX_GROUPS = 4;

struct Color {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Color&) const = default;
};
using Zones = std::array<Color, ZONE_COUNT>;

struct GradientGroup {
    uint8_t zoneMask = 0;
    std::vector<Color> colors;
};
using Gradient = std::vector<GradientGroup>;

struct CurvePoint {
    int temp = 0;
    int pct = 0;
};
using Curve = std::vector<CurvePoint>;

std::string trim(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);
std::optional<unsigned long> parseUint(std::string_view s, unsigned long max, int base = 10);
std::optional<bool> parseBool(std::string_view s);

std::optional<Color> parseColor(std::string_view s);
std::string colorHex(const Color& c); // "RRGGBB"

std::optional<Gradient> parseGradient(std::string_view s);
std::string formatGradient(const Gradient& g);

// "40:0 60:35 85:max". A value above 100 is an RPM and needs `learnedRpm`.
std::optional<Curve> parseCurve(std::string_view s, int learnedRpm);
std::string formatCurve(const Curve& c);

// "default", "0 0" or "<pl1> <pl2>" with pl2 >= pl1, each 0-254.
std::optional<std::pair<int, int>> parsePowerLimits(std::string_view s);

} // namespace omen
