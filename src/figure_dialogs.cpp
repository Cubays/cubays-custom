#include "figure_dialogs.h"

#include "figure_rules.h"
#include "figure_text.h"

#include <windows.h>

#include <commdlg.h>

#include <vector>

namespace custom::figures::dialogs {
namespace {

// The Cubase window a box belongs to, also while another program is in front: without one it could open behind Cubase.
HWND owner()
{
    if (const HWND active = GetActiveWindow()) return active;
    struct Found {
        std::vector<HWND> windows;
        std::vector<WindowFacts> facts;
    } found;
    EnumWindows([](HWND w, LPARAM to) -> BOOL {                        // topmost first
        if (GetWindowThreadProcessId(w, nullptr) != GetCurrentThreadId()) return TRUE;
        auto& f = *reinterpret_cast<Found*>(to);
        f.windows.push_back(w);
        f.facts.push_back({ IsWindowVisible(w) != FALSE, IsWindowEnabled(w) != FALSE,
                            (GetWindowLongPtrW(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0, IsIconic(w) != FALSE });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    const int i = ownerAmong(found.facts);
    return i < 0 ? nullptr : found.windows[static_cast<size_t>(i)];
}

int box(const std::string& title, const std::string& text, UINT kind)
{
    return MessageBoxW(owner(), wide(text).c_str(), wide(title).c_str(), kind);
}

} // namespace

void say(const std::string& title, const std::string& text, bool warning)
{
    box(title, text, MB_OK | (warning ? MB_ICONWARNING : MB_ICONINFORMATION));
}

bool ask(const std::string& title, const std::string& text)
{
    return box(title, text, MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDOK;
}

std::wstring pickPicture(const std::string& title, const std::string& kinds, unsigned long& error)
{
    std::wstring filter = wide(kinds);
    filter.push_back(0);
    filter += L"*.png;*.webp";
    filter.push_back(0);
    filter.push_back(0);
    const std::wstring caption = wide(title);
    std::wstring path(32 * 1024, 0);
    OPENFILENAMEW o{ sizeof o };
    o.hwndOwner = owner();
    o.lpstrFilter = filter.c_str();
    o.lpstrTitle = caption.c_str();
    o.lpstrFile = path.data();
    o.nMaxFile = static_cast<DWORD>(path.size());
    // NOCHANGEDIR: Cubase's current folder is not Custom's to change.
    o.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    error = 0;
    if (GetOpenFileNameW(&o)) return path.c_str();
    error = CommDlgExtendedError();
    return {};
}

} // namespace custom::figures::dialogs
