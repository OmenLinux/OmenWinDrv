// SPDX-License-Identifier: GPL-3.0-only
#include "parse.h"

#include <algorithm>
#include <cstdio>

namespace omen {

std::string trim(std::string_view s) {
    const char* ws = " \t\r\n";
    size_t b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    return std::string(s.substr(b, s.find_last_not_of(ws) - b + 1));
}

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t pos = s.find(sep, start);
        out.emplace_back(s.substr(start, pos == std::string_view::npos ? pos : pos - start));
        if (pos == std::string_view::npos) return out;
        start = pos + 1;
    }
}

std::optional<unsigned long> parseUint(std::string_view s, unsigned long max, int base) {
    if (s.empty()) return std::nullopt;
    unsigned long long v = 0;
    for (char c : s) {
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return std::nullopt;
        if (d >= base) return std::nullopt;
        v = v * base + d;
        if (v > max) return std::nullopt;
    }
    return static_cast<unsigned long>(v);
}

std::optional<bool> parseBool(std::string_view raw) {
    std::string s = trim(raw);
    if (s == "1" || s == "y" || s == "Y" || s == "on" || s == "true") return true;
    if (s == "0" || s == "n" || s == "N" || s == "off" || s == "false") return false;
    return std::nullopt;
}

std::optional<Color> parseColor(std::string_view raw) {
    std::string s = trim(raw);
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    auto v = parseUint(s, 0xFFFFFF, 16);
    if (!v) return std::nullopt;
    return Color{uint8_t(*v >> 16), uint8_t(*v >> 8), uint8_t(*v)};
}

std::string colorHex(const Color& c) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

std::optional<Gradient> parseGradient(std::string_view raw) {
    std::string s = trim(raw);
    if (s.size() >= 512) return std::nullopt;
    Gradient out;
    for (const auto& groupStr : split(s, ';')) {
        if (groupStr.empty()) continue;
        size_t colon = groupStr.find(':');
        if (colon == std::string::npos || out.size() >= GRADIENT_MAX_GROUPS) return std::nullopt;
        GradientGroup g;
        for (const auto& z : split(std::string_view(groupStr).substr(0, colon), ',')) {
            auto n = parseUint(z, ZONE_COUNT - 1);
            if (!n) return std::nullopt;
            g.zoneMask |= uint8_t(1u << *n);
        }
        for (const auto& c : split(std::string_view(groupStr).substr(colon + 1), ',')) {
            auto rgb = parseUint(c, 0xFFFFFF, 16);
            if (!rgb || g.colors.size() >= GRADIENT_MAX_COLORS) return std::nullopt;
            g.colors.push_back({uint8_t(*rgb >> 16), uint8_t(*rgb >> 8), uint8_t(*rgb)});
        }
        out.push_back(std::move(g));
    }
    if (out.empty()) return std::nullopt;
    return out;
}

std::string formatGradient(const Gradient& g) {
    std::string out;
    for (size_t i = 0; i < g.size(); i++) {
        if (i) out += ';';
        bool first = true;
        for (int z = 0; z < ZONE_COUNT; z++) {
            if (!(g[i].zoneMask & (1u << z))) continue;
            if (!first) out += ',';
            out += std::to_string(z);
            first = false;
        }
        out += ':';
        for (size_t c = 0; c < g[i].colors.size(); c++) {
            if (c) out += ',';
            out += colorHex(g[i].colors[c]);
        }
    }
    return out;
}

std::optional<Curve> parseCurve(std::string_view raw, int learnedRpm) {
    std::string s = trim(raw);
    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\t' || c == '\r' || c == '\n'; }, ' ');
    Curve out;
    for (const auto& tok : split(s, ' ')) {
        if (tok.empty()) continue;
        size_t colon = tok.find(':');
        if (colon == std::string::npos || out.size() >= MAX_CURVE_POINTS) return std::nullopt;
        auto temp = parseUint(std::string_view(tok).substr(0, colon), 120);
        if (!temp) return std::nullopt;
        std::string_view speed = std::string_view(tok).substr(colon + 1);
        int pct;
        if (speed == "max") {
            pct = 100;
        } else {
            auto v = parseUint(speed, 20000);
            if (!v) return std::nullopt;
            if (*v <= 100) {
                pct = int(*v);
            } else {
                if (learnedRpm < 1000 || learnedRpm > 20000) return std::nullopt;
                pct = int((static_cast<long long>(*v) * 100 + learnedRpm / 2) / learnedRpm);
                pct = std::clamp(pct, 1, 100);
            }
        }
        out.push_back({int(*temp), pct});
    }
    if (out.size() < 2) return std::nullopt;
    std::stable_sort(out.begin(), out.end(),
                     [](const CurvePoint& a, const CurvePoint& b) { return a.temp < b.temp; });
    return out;
}

std::string formatCurve(const Curve& c) {
    std::string out;
    for (const auto& p : c) {
        if (!out.empty()) out += ' ';
        out += std::to_string(p.temp) + ':' + std::to_string(p.pct);
    }
    return out;
}

std::optional<std::pair<int, int>> parsePowerLimits(std::string_view raw) {
    std::string s = trim(raw);
    if (s == "default" || s == "0 0") return std::make_pair(0, 0);
    std::vector<std::string> parts;
    for (auto& p : split(s, ' '))
        if (!p.empty()) parts.push_back(p);
    if (parts.size() != 2) return std::nullopt;
    auto a = parseUint(parts[0], 254), b = parseUint(parts[1], 254);
    if (!a || !b || *b < *a) return std::nullopt;
    return std::make_pair(int(*a), int(*b));
}

} // namespace omen
