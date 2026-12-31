#include "figure_rules.h"

#include <algorithm>
#include <charconv>

namespace custom::figures {
namespace {

constexpr size_t kLabelChars = 48;
constexpr size_t kNameChars = 80;

std::string_view extensionOf(std::string_view fileName)
{
    const size_t dot = fileName.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? std::string_view() : fileName.substr(dot);
}

std::string_view stemOf(std::string_view fileName) { return fileName.substr(0, fileName.size() - extensionOf(fileName).size()); }

// The first `chars` characters of a UTF-8 text.
std::string_view cut(std::string_view text, size_t chars)
{
    size_t i = 0;
    for (; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80 && chars-- == 0) break;
    return text.substr(0, i);
}

bool takeNumber(std::string_view& line, int low, int high, int& out)
{
    const auto r = std::from_chars(line.data(), line.data() + line.size(), out);
    if (r.ec != std::errc() || r.ptr == line.data() + line.size() || *r.ptr != ' ') return false;
    out = std::clamp(out, low, high);
    line.remove_prefix(static_cast<size_t>(r.ptr - line.data()) + 1);
    return true;
}

} // namespace

Places parsePlaces(std::string_view text)
{
    Places places;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        Place p;
        if (takeNumber(line, kMinSize, 100, p.size) && takeNumber(line, 0, 100, p.right) &&
            takeNumber(line, 0, 100, p.bottom) && !line.empty())
            places[std::string(line)] = p;
    }
    return places;
}

std::string formatPlaces(const Places& places)
{
    std::string text;
    for (const auto& [name, p] : places)
        text += std::to_string(p.size) + ' ' + std::to_string(p.right) + ' ' + std::to_string(p.bottom) + ' ' + name + '\n';
    return text;
}

bool isPicture(std::string_view fileName)
{
    std::string ext(extensionOf(fileName));
    for (char& c : ext)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return ext == ".png" || ext == ".webp";
}

std::string label(std::string_view fileName)
{
    const std::string_view stem = stemOf(fileName), shown = cut(stem, kLabelChars);
    return std::string(shown) + (shown.size() < stem.size() ? "\xE2\x80\xA6" : "");
}

std::string copyName(std::string_view fileName, const std::function<bool(const std::string&)>& taken)
{
    const std::string stem(cut(stemOf(fileName), kNameChars)), ext(extensionOf(fileName));
    std::string name = stem + ext;
    for (int n = 2; taken(name); ++n) name = stem + ' ' + std::to_string(n) + ext;
    return name;
}

size_t afterRemoval(size_t index, size_t left) { return std::min(index, left - 1); }

int ownerAmong(const std::vector<WindowFacts>& windows)
{
    int minimized = -1;
    for (size_t i = 0; i < windows.size(); ++i) {
        const WindowFacts& w = windows[i];
        if (!w.visible || !w.enabled || w.tool) continue;
        if (!w.minimized) return static_cast<int>(i);
        if (minimized < 0) minimized = static_cast<int>(i);
    }
    return minimized;
}

} // namespace custom::figures
