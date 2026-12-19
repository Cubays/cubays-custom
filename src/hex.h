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

} // namespace custom::hex
