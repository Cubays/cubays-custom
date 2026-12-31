#include "figures.h"

#include "figure_dialogs.h"
#include "figure_rules.h"
#include "figure_text.h"

#include <shlwapi.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cubays/service_backdrop.h>
#include <cubays/service_image.h>
#include <cubays/service_settings.h>

namespace custom::figures {
namespace {

namespace fs = std::filesystem;

// The settings of mod.json.
constexpr char kImport[] = "figureImport", kRemove[] = "figureRemove", kChosen[] = "figure";
constexpr char kProject[] = "figureProject", kKeyEditor[] = "figureKeyEditor", kOpacity[] = "figureOpacity";
constexpr char kSize[] = "figureSize", kRight[] = "figureRight", kBottom[] = "figureBottom";
constexpr char kPlaces[] = "figurePlaces";     // not on the page: size and place of every picture
constexpr char kPlaceOf[] = "figurePlaceOf";   // not on the page: the picture whose size and place the page shows

// The largest size a figure is shown at: a whole 4K screen. The core keeps no more of a larger file.
constexpr uint32_t kShownW = 3840, kShownH = 2160;
constexpr UINT kLoadPollMs = 50;

const CuHost* H = nullptr;
HWND g_window = nullptr;
bool g_zh = false;
const CuImageApi* g_images = nullptr;
const CuBackdropApi* g_backdrops = nullptr;
const CuSettingsApi* g_page = nullptr;

std::vector<std::string> g_files;     // the names in the folder, in the order of the page
std::string g_chosen;                 // one of them, or "" when there are none
Places g_places;

struct Picture {
    std::string file;
    CuImage image = 0;
};
Picture g_shown;                      // ready
Picture g_loading;                    // on its way; the one shown stays until it is ready
CuBackdrop g_figure = 0;
std::string g_failed;                 // could not be loaded: not tried again until a picture is chosen
bool g_asked = false;                 // the user chose or imported the picture and has not seen it yet

// Files just copied in that are not known to be pictures yet, with what was chosen before. One that is no longer the chosen
// one goes on loading aside.
std::map<std::string, std::string> g_unchecked;
std::vector<Picture> g_aside;

struct Problem {
    std::string file;
    std::string why;
    bool noPicture;                   // the file itself is at fault
};
std::vector<Problem> g_problems;      // to be told, see report

struct Text { const char* en; const char* zh; };
const char* tr(Text t) { return g_zh ? t.zh : t.en; }

bool ready() { return H && g_images && g_backdrops && g_page; }

// Beside Custom's settings, not in the mod folder, which an update replaces.
fs::path folder() { return fs::path(H->modDir).parent_path().parent_path() / L"custom" / L"figures"; }
fs::path pathOf(const std::string& file) { return folder() / wide(file); }

constexpr Text kPictureTitle{ "Picture", "图片" }, kImportTitle{ "Import Picture", "导入图片" }, kRemoveTitle{ "Remove Picture", "移除图片" };
constexpr Text kUnavailable{ "Pictures cannot be shown with this version of Cubase or Cubays.", "当前的 Cubase 或 Cubays 版本无法显示图片。" };

void say(Text title, const std::string& text, bool warning = true) { dialogs::say(tr(title), text, warning); }

// What Windows says about one of its errors, in its own language.
std::string windowsText(DWORD error)
{
    wchar_t text[512];
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, nullptr, error,
                                   0, text, static_cast<DWORD>(std::size(text)), nullptr);
    return n ? utf8({ text, n }) : "Windows: " + std::to_string(error);
}

// ---------------------------------------------------------------- the pictures in the folder
void readFolder()
{
    std::vector<std::wstring> names;
    std::error_code ec;
    for (fs::directory_iterator it(folder(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (it->is_regular_file(ignored)) names.push_back(it->path().filename().wstring());
    }
    std::sort(names.begin(), names.end(),
              [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; });
    g_files.clear();
    for (const std::wstring& name : names) {
        const std::string file = utf8(name);
        if (isPicture(file) && file.size() <= CU_SETTINGS_MAX_TEXT && g_files.size() < CU_SETTINGS_MAX_OPTIONS) g_files.push_back(file);
    }
}

void showList()
{
    std::vector<std::string> labels;
    for (const std::string& f : g_files) labels.push_back(label(f));
    std::vector<CuSettingOption> options;
    for (size_t i = 0; i < g_files.size(); ++i) options.push_back({ g_files[i].c_str(), labels[i].c_str() });
    if (const int rc = g_page->setOptions(H, kChosen, options.data(), static_cast<int32_t>(options.size())); rc != CU_SETTINGS_OK)
        H->log(H, CU_LOG_WARN, "custom: the list of figures cannot be shown (%d)", rc);
}

bool inFolder(const std::string& file) { return std::find(g_files.begin(), g_files.end(), file) != g_files.end(); }

// ---------------------------------------------------------------- settings
std::string readText(const char* key)
{
    std::string text(static_cast<size_t>(std::max(H->settingGet(H, key, nullptr, 0), 0)) + 1, 0);
    text.resize(static_cast<size_t>(std::clamp(H->settingGet(H, key, text.data(), static_cast<int>(text.size())), 0,
                                               static_cast<int>(text.size()) - 1)));
    return text;
}

Place placeOnPage()
{
    return { H->settingGetInt(H, kSize, Place{}.size), H->settingGetInt(H, kRight, 0), H->settingGetInt(H, kBottom, 0) };
}

void savePlaces() { H->settingSet(H, kPlaces, formatPlaces(g_places).c_str()); }

// Another picture is the chosen one: the page shows its size and place.
void choose(const std::string& file)
{
    g_chosen = file;
    g_failed.clear();
    if (readText(kChosen) != file) H->settingSet(H, kChosen, file.c_str());
    if (file.empty()) return;
    const auto it = g_places.find(file);
    const Place p = it != g_places.end() ? it->second : Place{};
    H->settingSetInt(H, kSize, p.size);
    H->settingSetInt(H, kRight, p.right);
    H->settingSetInt(H, kBottom, p.bottom);
    H->settingSet(H, kPlaceOf, file.c_str());
}

uint32_t wantedViews()
{
    if (g_chosen.empty()) return 0;
    return (H->settingGetBool(H, kProject, 1) ? CU_BACKDROP_ARRANGE : 0) |
           (H->settingGetBool(H, kKeyEditor, 1) ? CU_BACKDROP_KEY_EDITOR : 0);
}

// ---------------------------------------------------------------- the figure on the screen
void drop(Picture& p)
{
    if (p.image) g_images->release(H, p.image);
    p = {};
}

void hide()
{
    if (g_figure) g_backdrops->remove(H, g_figure);
    g_figure = 0;
    drop(g_shown);
}

void stopTimerIfIdle()
{
    if (!g_loading.image && g_aside.empty()) KillTimer(g_window, kTimerId);
}

// The picture on its way is not wanted now. One just imported goes on loading: it may turn out to be none.
void stopLoading()
{
    if (g_loading.image && g_unchecked.count(g_loading.file)) g_aside.push_back(std::exchange(g_loading, {}));
    drop(g_loading);
    stopTimerIfIdle();
}

const char* whyNot(int32_t error)
{
    switch (error) {
    case CU_IMAGE_ERR_NONE:       return tr({ "The picture is fully transparent.", "图片完全透明。" });
    case CU_IMAGE_ERR_READ:       return tr({ "The file cannot be opened.", "无法打开文件。" });
    case CU_IMAGE_ERR_NO_CODEC:   return tr({ "Windows cannot read WebP. Install \"WebP Image Extensions\" from the Microsoft Store.",
                                              "Windows 无法读取 WebP。请从 Microsoft Store 安装“WebP 图像扩展”。" });
    case CU_IMAGE_ERR_TOO_LARGE:  return tr({ "The picture is too large (maximum 8192 x 8192 pixels, 128 MB).",
                                              "图片过大（上限 8192 × 8192 像素、128 MB）。" });
    case CU_IMAGE_ERR_MOD_MEMORY: return tr({ "The pictures use too much memory. Remove one.", "图片占用内存过多，请移除一张。" });
    case CU_IMAGE_ERR_NO_MEMORY:  return tr({ "Not enough memory to load the picture.", "内存不足，无法载入图片。" });
    default:                      return tr({ "The picture cannot be read.", "无法读取图片。" });
    }
}

// The file may be fine, also one that was just imported: it stays.
bool onlyMemory(int32_t error) { return error == CU_IMAGE_ERR_MOD_MEMORY || error == CU_IMAGE_ERR_NO_MEMORY; }

void report(void*);

// It is told once the timer or the settings callback at hand is through, and never on top of another box.
void tell(const std::string& file, const char* why, bool noPicture)
{
    g_problems.push_back({ file, why, noPicture });
    H->postToUi(H, &report, nullptr);
}

// The user's own click ends with nothing on the screen.
void tellIfAsked(const char* why)
{
    if (std::exchange(g_asked, false)) tell(g_chosen, why, false);
}

bool startLoading()
{
    const auto aside = std::find_if(g_aside.begin(), g_aside.end(), [](const Picture& p) { return p.file == g_chosen; });
    if (aside != g_aside.end()) {
        g_loading = *aside;
        g_aside.erase(aside);
    } else {
        const int rc = g_images->load(H, utf8(pathOf(g_chosen).wstring()).c_str(), kShownW, kShownH, &g_loading.image);
        if (rc != CU_IMAGE_OK) {
            H->log(H, CU_LOG_WARN, "custom: the figure cannot be loaded (%d)", rc);
            return false;
        }
        g_loading.file = g_chosen;
    }
    SetTimer(g_window, kTimerId, kLoadPollMs, nullptr);
    return true;
}

// Brings what is on the screen in line with the settings.
void refresh()
{
    if (!ready()) return tellIfAsked(tr(kUnavailable));
    constexpr Text kNotNow{ "The picture cannot be shown at the moment. The Cubays log says why.", "目前无法显示这张图片，原因见 Cubays 日志。" };
    const uint32_t views = wantedViews();
    if (!views && !g_unchecked.count(g_chosen)) {
        hide();
        stopLoading();
        if (!g_chosen.empty())
            tellIfAsked(tr({ "The picture is switched off in both windows.", "两个窗口的图片显示均已关闭。" }));
        return;
    }
    if (g_failed == g_chosen) return;
    if (g_shown.file != g_chosen) {
        if (g_loading.file == g_chosen) return;
        stopLoading();
        if (!startLoading()) {
            hide();
            tellIfAsked(tr(kNotNow));
        }
        return;
    }
    stopLoading();
    const Place p = placeOnPage();
    CuBackdropDesc d{ sizeof d };
    d.views = views;
    d.image = g_shown.image;
    d.height = p.size / 100.f;
    d.right = p.right / 100.f;
    d.bottom = p.bottom / 100.f;
    d.opacity = H->settingGetInt(H, kOpacity, 50) / 100.f;
    const int rc = g_figure ? g_backdrops->update(H, g_figure, &d) : g_backdrops->show(H, &d, &g_figure);
    if (rc != CU_BACKDROP_OK) {
        H->log(H, CU_LOG_WARN, "custom: the figure cannot be shown (%d)", rc);
        hide();
        tellIfAsked(tr(kNotNow));
    }
    g_asked = false;
}

// ---------------------------------------------------------------- import and remove
bool sameContent(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    const auto size = fs::file_size(a, ec);
    if (ec || size != fs::file_size(b, ec) || ec) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    return std::equal(std::istreambuf_iterator<char>(fa), std::istreambuf_iterator<char>(), std::istreambuf_iterator<char>(fb));
}

std::wstring pickFile()
{
    unsigned long error = 0;
    std::wstring path = dialogs::pickPicture(tr(kImportTitle), tr({ "Pictures (PNG, WebP)", "图片 (PNG, WebP)" }), error);
    if (error) H->log(H, CU_LOG_WARN, "custom: the file dialog failed (%lu)", error);
    return path;
}

void importPicture()
{
    const std::wstring picked = pickFile();
    if (picked.empty() || !ready()) return;
    const fs::path from = picked;
    if (!isPicture(utf8(from.filename().wstring()))) {
        say(kImportTitle, tr({ "Only PNG and WebP can be imported.", "只能导入 PNG 和 WebP。" }));
        return;
    }
    std::string file = utf8(from.filename().wstring());
    if (!inFolder(file) || !sameContent(from, pathOf(file))) {
        if (g_files.size() >= CU_SETTINGS_MAX_OPTIONS) {
            say(kImportTitle, tr({ "Too many pictures. Remove one first.", "图片数量已达上限，请先移除一张。" }));
            return;
        }
        std::error_code ec;
        fs::create_directories(folder(), ec);
        file = copyName(file, [](const std::string& name) {
            std::error_code e;
            return fs::exists(pathOf(name), e);
        });
        const DWORD error = ec ? static_cast<DWORD>(ec.value())
                               : CopyFileW(from.c_str(), pathOf(file).c_str(), TRUE) ? ERROR_SUCCESS : GetLastError();
        if (error) {
            H->log(H, CU_LOG_WARN, "custom: a picture could not be copied (%lu)", error);
            say(kImportTitle, tr({ "The picture could not be copied.", "无法复制图片。" }) + ("\n\n" + windowsText(error)));
            return;
        }
        SetFileAttributesW(pathOf(file).c_str(), FILE_ATTRIBUTE_NORMAL);     // a read-only original: the copy can be removed again
        g_unchecked[file] = g_chosen;
        readFolder();
        showList();
    }
    choose(file);
    g_asked = true;
    refresh();
}

// Deletes Custom's copy of a picture. If it was the chosen one, `next` is chosen then ("" = the one after it). The answer
// is Windows' error, 0 = the copy is gone.
DWORD removeFile(const std::string& file, const std::string& next)
{
    if (g_shown.file == file) hide();
    if (!DeleteFileW(pathOf(file).c_str())) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            H->log(H, CU_LOG_WARN, "custom: a picture could not be deleted (%lu)", error);
            return error;
        }
    }
    g_unchecked.erase(file);
    for (auto& [other, before] : g_unchecked)
        if (before == file) before = next;
    if (g_loading.file == file) drop(g_loading);
    std::erase_if(g_aside, [&](Picture& p) {
        if (p.file != file) return false;
        drop(p);
        return true;
    });
    stopTimerIfIdle();
    const size_t at = static_cast<size_t>(std::find(g_files.begin(), g_files.end(), file) - g_files.begin());
    if (g_places.erase(file)) savePlaces();
    readFolder();
    showList();
    if (g_chosen == file) choose(inFolder(next) ? next : g_files.empty() ? std::string() : g_files[afterRemoval(at, g_files.size())]);
    return ERROR_SUCCESS;
}

std::string notDeleted(DWORD error)
{
    return tr({ "The picture could not be removed.", "无法移除图片。" }) + ("\n\n" + windowsText(error));
}

void removePicture()
{
    if (g_chosen.empty()) {
        say(kRemoveTitle, tr({ "No picture to remove.", "没有可移除的图片。" }), false);
        return;
    }
    const std::string file = g_chosen;
    const std::string question = g_zh
        ? "移除图片“" + label(file) + "”？\n\n此操作无法撤销。"
        : "Remove the picture \"" + label(file) + "\"?\n\nThis cannot be undone.";
    if (!dialogs::ask(tr(kRemoveTitle), question) || !ready() || !inFolder(file)) return;
    const DWORD error = removeFile(file, "");
    refresh();
    if (error) say(kRemoveTitle, notDeleted(error));
}

// ---------------------------------------------------------------- a loaded picture
// Says what went wrong, one box each. A file that was just imported and is no picture goes again; if it is still the chosen
// one, the one before is back.
void report(void*)
{
    for (const Problem& p : std::exchange(g_problems, {})) {
        if (!g_page || !inFolder(p.file)) continue;
        std::string text = label(p.file) + "\n\n" + p.why;
        const auto import = g_unchecked.find(p.file);
        if (p.noPicture && import != g_unchecked.end()) {
            const std::string before = import->second;
            if (const DWORD error = removeFile(p.file, before)) {
                g_unchecked.erase(p.file);
                if (g_chosen == p.file && inFolder(before)) choose(before);
                text += "\n\n" + notDeleted(error);
            }
            refresh();
        }
        say(kPictureTitle, text);
    }
}

// Is the picture through with loading? `error` then says what is wrong with it (whyNot), -1 = nothing.
bool loaded(const Picture& p, int32_t& error)
{
    CuImageInfo info{ sizeof info };
    const int rc = g_images->info(H, p.image, &info);
    if (rc == CU_IMAGE_OK && info.state == CU_IMAGE_STATE_LOADING) return false;
    error = rc != CU_IMAGE_OK ? CU_IMAGE_ERR_DAMAGED : info.state == CU_IMAGE_STATE_FAILED || !info.visibleH ? info.error : -1;
    if (error != -1)
        H->log(H, CU_LOG_WARN, "custom: a figure cannot be shown: %s", info.reason[0] ? info.reason : "nothing visible in it");
    return true;
}

} // namespace

void onTimer()
{
    if (!ready()) {
        KillTimer(g_window, kTimerId);
        return;
    }
    int32_t error = -1;
    std::erase_if(g_aside, [&](Picture& p) {
        if (!loaded(p, error)) return false;
        if (error == -1 || onlyMemory(error)) g_unchecked.erase(p.file);
        if (error != -1) tell(p.file, whyNot(error), !onlyMemory(error));
        drop(p);
        return true;
    });
    if (g_loading.image && loaded(g_loading, error)) {
        if (error == -1) {
            g_unchecked.erase(g_loading.file);
            const Picture before = std::exchange(g_shown, std::exchange(g_loading, {}));
            refresh();
            if (before.image) g_images->release(H, before.image);
        } else {
            g_failed = g_loading.file;
            drop(g_loading);
            if (onlyMemory(error)) g_unchecked.erase(g_failed);
            const bool imported = g_unchecked.count(g_failed) != 0;
            if (!imported) hide();                      // an import: the one before stays, it comes back
            if (imported || g_asked) tell(g_failed, whyNot(error), !onlyMemory(error));
            g_asked = false;
        }
    }
    stopTimerIfIdle();
}

void onSetting(const char* key)
{
    const std::string_view k = key ? key : "";
    if (k.substr(0, 6) != "figure" || !g_page) return;
    if (k == kImport || k == kRemove) {
        if (!ready()) return say(k == kImport ? kImportTitle : kRemoveTitle, tr(kUnavailable), false);
        return k == kImport ? importPicture() : removePicture();
    }
    if (k == kChosen) {
        const std::string file = readText(kChosen);
        if (inFolder(file)) {
            choose(file);
            g_asked = true;
        }
    } else if ((k == kSize || k == kRight || k == kBottom) && !g_chosen.empty()) {
        g_places[g_chosen] = placeOnPage();
        savePlaces();
    }
    refresh();
}

void start(const CuHost* host, HWND timerWindow, bool zh)
{
    H = host;
    g_window = timerWindow;
    g_zh = zh;
    g_images = cuGetImageApi(host);
    g_backdrops = cuGetBackdropApi(host);
    g_page = cuGetSettingsApi(host);
    if (!ready())
        H->log(H, CU_LOG_WARN, "custom: no figures - core services unavailable (image %d, backdrop %d, settings %d)", g_images != nullptr,
               g_backdrops != nullptr, g_page != nullptr);
    if (!g_page) return;
    g_places = parsePlaces(readText(kPlaces));
    readFolder();
    showList();
    const std::string stored = readText(kChosen);
    if (inFolder(stored) && readText(kPlaceOf) == stored) {
        g_chosen = stored;
        // The page is right: it can be changed while Custom is switched off. Not when another picture was chosen meanwhile:
        // the values are still those of the one before.
        if (const Place p = placeOnPage(); g_places[stored] != p) {
            g_places[stored] = p;
            savePlaces();
        }
    } else {
        choose(inFolder(stored) ? stored : g_files.empty() ? std::string() : g_files.front());
    }
    refresh();
}

void stop()
{
    if (ready()) {
        hide();
        drop(g_loading);
        for (Picture& p : g_aside) drop(p);
    }
    if (g_window) KillTimer(g_window, kTimerId);
    g_images = nullptr;
    g_backdrops = nullptr;
    g_page = nullptr;
    g_files.clear();
    g_places.clear();
    g_chosen.clear();
    g_failed.clear();
    g_asked = false;
    g_unchecked.clear();
    g_aside.clear();
    g_problems.clear();
}

} // namespace custom::figures
