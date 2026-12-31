#pragma once

// Cubase-free and Windows-free rules of the figure (figures.cpp): what is a picture, how it is called, and the size and
// place each picture remembers. Text is UTF-8.

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace custom::figures {

// Percentages. `size` is the height as a share of the visible area; `right` and `bottom` go from the right / lower edge
// (0) to the left / upper one (100).
struct Place {
    int size = 80;
    int right = 0;
    int bottom = 0;
    bool operator==(const Place&) const = default;
};
constexpr int kMinSize = 10;

using Places = std::map<std::string, Place>;   // by file name

// One line per picture: "<size> <right> <bottom> <file name>". A line that is not like that is left out.
Places parsePlaces(std::string_view text);
std::string formatPlaces(const Places& places);

bool isPicture(std::string_view fileName);     // .png or .webp

// What the settings page calls it: the file name without its extension, cut to one line.
std::string label(std::string_view fileName);

// The name a copy gets: the file's own, cut when it is very long, with a number after it while `taken` says so.
std::string copyName(std::string_view fileName, const std::function<bool(const std::string&)>& taken);

// Which of the pictures that are left is chosen once the one at `index` is gone; `left` > 0.
size_t afterRemoval(size_t index, size_t left);

// A top-level window of Cubase's UI thread.
struct WindowFacts {
    bool visible;
    bool enabled;         // false: a dialog stands in front of it
    bool tool;            // a palette, a tooltip or one that never becomes active
    bool minimized;
};
// Which one a box belongs to while another program is in front, from `windows`, topmost first; -1 = none.
int ownerAmong(const std::vector<WindowFacts>& windows);

} // namespace custom::figures
