// custom-figures-selftest: the figure's settings, import and messages (figures.cpp) on a CuHost, services and dialogs that
// are not Cubase's. Pictures are small files in a folder of its own under %TEMP%.
#include "check.h"
#include "figure_dialogs.h"
#include "figure_text.h"
#include "figures.h"

#include <cubays/service_backdrop.h>
#include <cubays/service_image.h>
#include <cubays/service_settings.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace figures = custom::figures;
using custom::figures::utf8;

namespace {

// ---------------------------------------------------------------- the host
std::map<std::string, std::string> g_settings;
std::vector<std::pair<void (*)(void*), void*>> g_posted;
std::vector<std::string> g_list;                       // the options of the page's list
bool g_haveBackdrop = true;
int g_showResult = CU_BACKDROP_OK;

struct Loaded { std::string file; int state; int error; };
std::map<CuImage, Loaded> g_images;
CuImage g_lastImage = 0;
std::set<std::string> g_slow;                          // files that go on loading
bool g_noMemory = false;
CuBackdropDesc g_desc{};
bool g_shown = false;

// ---------------------------------------------------------------- the user
struct Box { std::string title, text; };
std::vector<Box> g_boxes;
std::wstring g_pick;
std::function<void()> g_whilePicking;                  // the dialog pumps messages
bool g_yes = true;

std::string nameOf(const std::string& path) { return utf8(fs::path(custom::figures::wide(path)).filename().wstring()); }

int settingGet(const CuHost*, const char* key, char* buf, int cap)
{
    const std::string& v = g_settings[key];
    if (buf && cap > 0) buf[v.copy(buf, static_cast<size_t>(cap) - 1)] = 0;
    return static_cast<int>(v.size());
}
void settingSet(const CuHost*, const char* key, const char* value) { g_settings[key] = value; }
int32_t settingGetInt(const CuHost*, const char* key, int32_t fallback)
{
    const auto it = g_settings.find(key);
    return it == g_settings.end() || it->second.empty() ? fallback : std::atoi(it->second.c_str());
}
int settingSetInt(const CuHost*, const char* key, int32_t value) { g_settings[key] = std::to_string(value); return 0; }

int load(const CuHost*, const char* path, uint32_t, uint32_t, CuImage* out)
{
    std::ifstream f(fs::path(custom::figures::wide(path)), std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), {});
    Loaded l{ nameOf(path), CU_IMAGE_STATE_READY, 0 };
    if (!f && text.empty()) l = { l.file, CU_IMAGE_STATE_FAILED, CU_IMAGE_ERR_READ };
    else if (text.rfind("bad", 0) == 0) l = { l.file, CU_IMAGE_STATE_FAILED, CU_IMAGE_ERR_DAMAGED };
    else if (text.rfind("large", 0) == 0) l = { l.file, CU_IMAGE_STATE_FAILED, CU_IMAGE_ERR_TOO_LARGE };
    else if (g_noMemory) l = { l.file, CU_IMAGE_STATE_FAILED, CU_IMAGE_ERR_NO_MEMORY };
    g_images[*out = ++g_lastImage] = l;
    return CU_IMAGE_OK;
}
int info(const CuHost*, CuImage image, CuImageInfo* out)
{
    const auto it = g_images.find(image);
    if (it == g_images.end()) return CU_IMAGE_STALE;
    out->state = g_slow.count(it->second.file) ? CU_IMAGE_STATE_LOADING : it->second.state;
    out->error = it->second.error;
    out->visibleH = out->state == CU_IMAGE_STATE_READY ? 100 : 0;
    return CU_IMAGE_OK;
}
int release(const CuHost*, CuImage image) { return g_images.erase(image) ? CU_IMAGE_OK : CU_IMAGE_STALE; }

int show(const CuHost*, const CuBackdropDesc* d, CuBackdrop* out)
{
    if (g_showResult) return g_showResult;
    g_desc = *d;
    g_shown = true;
    *out = 1;
    return 0;
}
int update(const CuHost*, CuBackdrop, const CuBackdropDesc* d) { g_desc = *d; return 0; }
int removeBackdrop(const CuHost*, CuBackdrop) { g_shown = false; return 0; }

int setOptions(const CuHost*, const char*, const CuSettingOption* o, int32_t n)
{
    g_list.clear();
    for (int32_t i = 0; i < n; ++i) g_list.push_back(o[i].value);
    return 0;
}

const void* service(const CuHost*, const char* name, uint32_t)
{
    static CuImageApi images{ CU_IMAGE_API_VERSION, sizeof(CuImageApi) };
    static CuBackdropApi backdrops{ CU_BACKDROP_API_VERSION, sizeof(CuBackdropApi), 0, 0, show, update, removeBackdrop };
    static CuSettingsApi page{ CU_SETTINGS_API_VERSION, sizeof(CuSettingsApi), 0, 0, setOptions };
    images.load = load;
    images.info = info;
    images.release = release;
    const std::string_view n = name;
    if (n == CU_SVC_IMAGE_NAME) return &images;
    if (n == CU_SVC_BACKDROP_NAME) return g_haveBackdrop ? &backdrops : nullptr;
    return n == CU_SVC_SETTINGS_NAME ? &page : nullptr;
}

// ---------------------------------------------------------------- a run
CuHost g_host{};
fs::path g_root;
HWND g_window = nullptr;

fs::path library() { return g_root / L"custom" / L"figures"; }
bool inLibrary(const char* file) { return fs::exists(library() / file); }

std::wstring original(const char* file, const char* content)
{
    fs::create_directories(g_root / L"originals");
    const fs::path p = g_root / L"originals" / file;
    std::ofstream(p, std::ios::binary) << content;
    return p.wstring();
}

void run()                                             // the queue, until it is empty
{
    while (!g_posted.empty())
        for (auto& [fn, ctx] : std::exchange(g_posted, {})) fn(ctx);
}
void settle() { for (int i = 0; i < 4; ++i) { figures::onTimer(); run(); } }

void start() { figures::start(&g_host, g_window, false); settle(); }

void fresh()
{
    figures::stop();
    CHECK(g_images.empty() && !g_shown);               // nothing left behind by the test before
    fs::remove_all(g_root / L"custom");
    fs::remove_all(g_root / L"originals");
    g_settings.clear();
    g_posted.clear();
    g_boxes.clear();
    g_slow.clear();
    g_whilePicking = nullptr;
    g_haveBackdrop = g_yes = true;
    g_showResult = 0;
    g_noMemory = false;
}

void import(const std::wstring& file)
{
    g_pick = file;
    figures::onSetting("figureImport");
    run();
}
void userSets(const char* key, const char* value) { g_settings[key] = value; figures::onSetting(key); run(); }
bool told(size_t i, const char* what) { return i < g_boxes.size() && g_boxes[i].text.find(what) != std::string::npos; }

// What is changed on the page while Custom is switched off, by hand or by Restore Defaults, is what counts.
void testChangedWhileOff()
{
    fresh();
    start();
    import(original("a.png", "a"));
    import(original("b.png", "b"));
    settle();
    userSets("figureSize", "60");
    figures::stop();
    g_settings["figureSize"] = "25";
    g_settings["figureRight"] = "7";
    start();
    CHECK(g_settings["figure"] == "b.png" && g_settings["figureSize"] == "25" && g_settings["figureRight"] == "7");
    CHECK(g_shown && g_desc.height == 0.25f && g_desc.right == 0.07f);
    userSets("figure", "a.png");                       // and it is remembered for this picture
    CHECK(g_settings["figureSize"] == "80");
    userSets("figure", "b.png");
    CHECK(g_settings["figureSize"] == "25");
    figures::stop();                                   // the chosen one is gone: another picture, its own place
    fs::remove(library() / "b.png");
    start();
    CHECK(g_settings["figure"] == "a.png" && g_settings["figureSize"] == "80" && g_boxes.empty());
}

// The list stays on the page while Custom is off. The size and place there are those of the picture before; another one that
// is chosen then has its own.
void testChosenWhileOff()
{
    for (const bool sizeToo : { false, true }) {
        fresh();
        start();
        import(original("a.png", "a"));
        import(original("b.png", "b"));
        settle();
        userSets("figureSize", "60");
        userSets("figureRight", "9");
        userSets("figure", "a.png");
        userSets("figureSize", "30");
        settle();
        figures::stop();
        g_settings["figure"] = "b.png";
        if (sizeToo) g_settings["figureSize"] = "45";
        start();
        CHECK(g_settings["figure"] == "b.png" && g_settings["figureSize"] == "60" && g_settings["figureRight"] == "9");
        CHECK(g_shown && g_desc.height == 0.6f && g_desc.right == 0.09f && g_boxes.empty());
        userSets("figure", "a.png");
        CHECK(g_settings["figureSize"] == "30" && g_settings["figureRight"] == "0");
        figures::stop();                               // there and back, and changed: it is this picture's again
        g_settings["figure"] = "b.png";
        g_settings["figure"] = "a.png";
        g_settings["figureSize"] = "35";
        start();
        CHECK(g_settings["figureSize"] == "35" && g_desc.height == 0.35f);
    }
}

// Too little memory says nothing about the file: the copy stays, and is shown once there is enough.
void testNoMemory()
{
    fresh();
    start();
    import(original("a.png", "a"));
    settle();
    g_noMemory = true;
    import(original("b.png", "b"));
    settle();
    CHECK(inLibrary("b.png") && g_settings["figure"] == "b.png" && !g_shown);
    CHECK(g_boxes.size() == 1 && told(0, "b\n\n") && told(0, "Not enough memory to load the picture."));
    g_slow = { "c.png" };
    import(original("c.png", "c"));                    // no longer the chosen one when it fails
    userSets("figure", "a.png");
    settle();
    g_slow.clear();
    settle();
    CHECK(inLibrary("c.png") && g_list.size() == 3 && g_boxes.size() == 3);
    g_noMemory = false;
    userSets("figure", "b.png");
    settle();
    CHECK(g_shown && g_boxes.size() == 3 && g_images.size() == 1);
}

// A damaged picture that is still loading, and another import before it is known.
void testImportWhileLoading()
{
    for (const bool failsInDialog : { true, false }) {
        fresh();
        start();
        import(original("before.png", "x"));
        settle();
        g_slow = { "a.png" };
        import(original("a.png", "bad"));
        figures::onTimer();
        CHECK(inLibrary("a.png") && g_settings["figure"] == "a.png");
        g_whilePicking = [&] { if (failsInDialog) { g_slow.clear(); figures::onTimer(); } };
        import(original("b.png", "b"));
        g_whilePicking = nullptr;
        g_slow.clear();
        settle();
        CHECK(!inLibrary("a.png") && inLibrary("b.png") && inLibrary("before.png"));
        CHECK(g_settings["figure"] == "b.png" && g_list == (std::vector<std::string>{ "b.png", "before.png" }));
        CHECK(g_shown && g_images.count(g_desc.image) && g_images[g_desc.image].file == "b.png" && g_images.size() == 1);
        CHECK(g_boxes.size() == 1 && told(0, "a\n\n") && told(0, "cannot be read"));
    }
    // Both are none: the one from before them is back.
    fresh();
    start();
    import(original("before.png", "x"));
    settle();
    g_slow = { "a.png", "b.png" };
    import(original("a.png", "bad"));
    import(original("b.png", "bad"));
    g_slow.clear();
    settle();
    CHECK(g_list == std::vector<std::string>{ "before.png" } && g_settings["figure"] == "before.png" && g_boxes.size() == 2 && g_shown);
}

void testNoService()
{
    fresh();
    start();
    import(original("a.png", "a"));
    import(original("b.png", "b"));
    settle();
    figures::stop();
    g_list.clear();
    g_haveBackdrop = false;
    start();
    CHECK(g_list == (std::vector<std::string>{ "a.png", "b.png" }) && g_settings["figure"] == "b.png" && g_boxes.empty());
    userSets("figure", "a.png");
    CHECK(g_boxes.size() == 1 && g_boxes[0].title == "Picture" && told(0, "Pictures cannot be shown with this version"));
    figures::onSetting("figureImport");
    figures::onSetting("figureRemove");
    CHECK(g_boxes.size() == 3 && g_boxes[1].title == "Import Picture" && g_boxes[2].title == "Remove Picture" && told(2, "Pictures cannot be shown"));
    userSets("figureOpacity", "30");
    CHECK(g_boxes.size() == 3 && inLibrary("a.png") && inLibrary("b.png"));
}

// The user's own click ends with nothing shown: one box. A start and the other settings stay quiet.
void testNothingShown()
{
    fresh();
    start();
    import(original("a.png", "a"));
    import(original("b.png", "b"));
    settle();
    fs::remove(library() / "a.png");
    userSets("figure", "a.png");
    settle();
    CHECK(!g_shown && g_boxes.size() == 1 && told(0, "a\n\n") && told(0, "The file cannot be opened."));
    userSets("figureOpacity", "30");
    settle();
    figures::stop();
    std::ofstream(library() / "a.png") << "bad";
    start();
    CHECK(!g_shown && g_boxes.size() == 1);
    CHECK(inLibrary("a.png"));                         // only an import takes a file away again

    userSets("figureProject", "0");
    userSets("figureKeyEditor", "0");
    CHECK(g_boxes.size() == 1);
    userSets("figure", "b.png");
    settle();
    CHECK(!g_shown && g_boxes.size() == 2 && told(1, "switched off in both windows"));
    import(original("c.png", "c"));
    settle();
    CHECK(!g_shown && inLibrary("c.png") && g_boxes.size() == 3 && told(2, "switched off in both windows"));
    import(original("d.png", "large"));
    settle();
    CHECK(!inLibrary("d.png") && g_settings["figure"] == "c.png" && g_boxes.size() == 4 && told(3, "128 MB") && told(3, "8192"));
    userSets("figureProject", "1");
    settle();
    CHECK(g_shown && g_boxes.size() == 4);

    figures::stop();
    g_showResult = CU_BACKDROP_UNAVAILABLE;
    start();
    CHECK(g_boxes.size() == 4);
    userSets("figure", "b.png");
    settle();
    CHECK(!g_shown && g_boxes.size() == 5 && told(4, "log says why"));
}

// Windows' own words when a copy fails or a file cannot be deleted; the entry then stays.
void testWindowsErrors()
{
    fresh();
    start();
    import(g_root / L"originals" / L"none.png");
    CHECK(g_boxes.size() == 1 && g_boxes[0].title == "Import Picture" && told(0, "could not be copied.\n\n") &&
          g_boxes[0].text.size() > std::string("The picture could not be copied.\n\n").size());
    import(original("a.png", "a"));
    settle();
    const HANDLE open = CreateFileW((library() / "a.png").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    figures::onSetting("figureRemove");
    run();
    settle();
    CHECK(g_boxes.size() == 3 && told(1, "This cannot be undone.") && told(2, "could not be removed.\n\n"));
    CHECK(inLibrary("a.png") && g_list.size() == 1 && g_shown);
    CloseHandle(open);
    figures::onSetting("figureRemove");
    run();
    CHECK(!inLibrary("a.png") && g_list.empty() && !g_shown && fs::exists(g_root / L"originals" / L"a.png"));
}

} // namespace

namespace custom::figures::dialogs {

void say(const std::string& title, const std::string& text, bool) { g_boxes.push_back({ title, text }); }
bool ask(const std::string& title, const std::string& text) { g_boxes.push_back({ title, text }); return g_yes; }
std::wstring pickPicture(const std::string&, const std::string&, unsigned long& error)
{
    error = 0;
    if (g_whilePicking) g_whilePicking();
    return g_pick;
}

} // namespace custom::figures::dialogs

int main()
{
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    g_root = fs::path(temp) / (L"custom-figures-selftest-" + std::to_wstring(GetCurrentProcessId()));
    const std::wstring modDir = (g_root / L"mods" / L"custom").wstring();
    g_window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    g_host.apiVersion = CUBAYS_API_VERSION;
    g_host.structSize = sizeof g_host;
    g_host.modId = "custom";
    g_host.modDir = modDir.c_str();
    g_host.log = [](const CuHost*, CuLogLevel, const char*, ...) {};
    g_host.postToUi = [](const CuHost*, void (*fn)(void*), void* ctx) { g_posted.push_back({ fn, ctx }); };
    g_host.settingGet = settingGet;
    g_host.settingSet = settingSet;
    g_host.settingGetInt = settingGetInt;
    g_host.settingSetInt = settingSetInt;
    g_host.settingGetBool = [](const CuHost* h, const char* key, int fallback) -> int { return settingGetInt(h, key, fallback); };
    g_host.service = service;

    RUN_TEST(testChangedWhileOff);
    RUN_TEST(testChosenWhileOff);
    RUN_TEST(testImportWhileLoading);
    RUN_TEST(testNoMemory);
    RUN_TEST(testNoService);
    RUN_TEST(testNothingShown);
    RUN_TEST(testWindowsErrors);
    fresh();

    std::error_code ec;
    fs::remove_all(g_root, ec);
    std::printf("custom-figures-selftest: %d passed, %d failed (%d test functions)\n", selftest::g_pass, selftest::g_fail, selftest::g_tests);
    return selftest::g_fail == 0 ? 0 : 1;
}
