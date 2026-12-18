#include "palette_rules.h"

#include <cstring>

namespace custom::logic {

bool paletteNamesEqual(const std::string& name, const std::string& target)
{
    return _stricmp(name.c_str(), target.c_str()) == 0;
}

bool popupPaletteMatchesActive(const void* popupPalette, const void* activePalette)
{
    return !popupPalette || popupPalette == activePalette;
}

} // namespace custom::logic
