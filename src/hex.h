#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace custom::hex {

// Parses "#RRGGBB" or "RRGGBB" (case-insensitive, surrounding ASCII whitespace trimmed).
// Rejects short forms (#RGB), alpha forms (#AARRGGBB), double '#', prefixes (0x), and non-hex characters.
// On success writes 0x00RRGGBB to outRgb and returns true; on failure leaves outRgb unchanged.
bool parseRgb(std::string_view input, uint32_t& outRgb);

// Same as parseRgb, writing opaque 0xFFRRGGBB to outArgb on success.
bool parseArgb(std::string_view input, uint32_t& outArgb);

// Formats the RGB channels of an ARGB colour as uppercase "#RRGGBB".
std::string formatRgb(uint32_t argb);

// Formats the RGB channels of an ARGB colour as uppercase UTF-16 u"#RRGGBB".
std::u16string formatRgb16(uint32_t argb);

// Converts between packed 0xAARRGGBB and Cubase's 8-byte GTK::Color (four u16 channels R, G, B, A, each byte << 8).
uint64_t argbToGtkColor(uint32_t argb);
uint32_t gtkColorToArgb(uint64_t gtkColor);

} // namespace custom::hex
