#include "hex.h"

#include <cstdio>

namespace custom::hex {

namespace {

bool isAsciiSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

int hexNibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

bool parseRgb(std::string_view input, uint32_t& outRgb)
{
    size_t start = 0;
    size_t end = input.size();
    while (start < end && isAsciiSpace(input[start])) ++start;
    while (end > start && isAsciiSpace(input[end - 1])) --end;
    if (start == end) return false;

    std::string_view trimmed = input.substr(start, end - start);
    if (!trimmed.empty() && trimmed.front() == '#') trimmed.remove_prefix(1);
    if (trimmed.size() != 6) return false;

    uint32_t rgb = 0;
    for (char c : trimmed) {
        int d = hexNibble(c);
        if (d < 0) return false;
        rgb = (rgb << 4) | static_cast<uint32_t>(d);
    }
    outRgb = rgb;
    return true;
}

bool parseArgb(std::string_view input, uint32_t& outArgb)
{
    uint32_t rgb = 0;
    if (!parseRgb(input, rgb)) return false;
    outArgb = 0xFF000000u | rgb;
    return true;
}

std::string formatRgb(uint32_t argb)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%06X", argb & 0x00FFFFFFu);
    return std::string(buf);
}

std::u16string formatRgb16(uint32_t argb)
{
    std::string ascii = formatRgb(argb);
    std::u16string out;
    out.reserve(ascii.size());
    for (char c : ascii) out.push_back(static_cast<char16_t>(c));
    return out;
}

uint64_t argbToGtkColor(uint32_t argb)
{
    const uint64_t r = (argb >> 16) & 0xFFu;
    const uint64_t g = (argb >> 8) & 0xFFu;
    const uint64_t b = argb & 0xFFu;
    const uint64_t a = (argb >> 24) & 0xFFu;
    return (r << 8) | ((g << 8) << 16) | ((b << 8) << 32) | ((a << 8) << 48);
}

uint32_t gtkColorToArgb(uint64_t gtkColor)
{
    const uint32_t r = static_cast<uint32_t>((gtkColor >> 8) & 0xFFu);
    const uint32_t g = static_cast<uint32_t>((gtkColor >> 24) & 0xFFu);
    const uint32_t b = static_cast<uint32_t>((gtkColor >> 40) & 0xFFu);
    const uint32_t a = static_cast<uint32_t>((gtkColor >> 56) & 0xFFu);
    return (a << 24) | (r << 16) | (g << 8) | b;
}

} // namespace custom::hex
