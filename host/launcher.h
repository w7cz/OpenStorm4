// launcher.h - settings screen shown when the app starts, and the host settings it controls.
//
//   The menu shown when the app starts: PLAY / VERIFY / MODS / SETTINGS / QUIT (the game starts by itself after 5 seconds).
//   Everything is kept in config.ini in the game folder (created with defaults when it is missing):
//     [screenSetting]  the game's own graphics settings (the game reads them at start)
//     [xboxHost]       settings of this app: nowait, lazyMB, trim, dlc
#pragma once
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

struct HostCfg
{
    bool nowait = true;     // do not let the game wait for GPU timestamp queries (big FPS gain)
    int lazyMB = 8;         // 0 = off, 4 / 8 / 16 / 20 / 32 = smallest allocation that is only reserved and committed on first use
    bool trim = false;      // memory clean-up layers
    bool dlc = true;        // report the DLC to the game
    bool modApi = false;    // load the NS4 Modding API (its d3dcompiler_47.dll + moddingapi folder from the game folder)
};
static HostCfg g_cfg;
#ifndef kLcIni
static const wchar_t* const kLcIni = L"D:\\DevelopmentFiles\\Storm4\\config.ini";
#endif


// stream helpers (the same code can run off the console for screenshots: LC_TEST)
#ifndef LC_TEST
static std::ifstream LcOpenIn(const wchar_t* p, std::ios::openmode m = std::ios::binary) { return std::ifstream(p, m); }
static std::ofstream LcOpenOut(const wchar_t* p, std::ios::openmode m) { return std::ofstream(p, m); }
#endif

// What a brand-new config.ini contains: the values that gave a stable 60 FPS.
static const char* const kLcDefaultIni =
    "[screenSetting]\r\nwidth=1920\r\nheight=1080\r\naspectx=16\r\naspecty=9\r\nssaa=0\r\nwindowed=0\r\nvsync=0\r\nmsaa=1\r\nshowCursor=1\r\n"
    "fxaa=0\r\nshadowQuality=0\r\nmotionBlur=0\r\nglare=0\r\nfps=60\r\n\r\n"
    "[xboxHost]\r\nnowait=1\r\nlazyMB=8\r\ntrim=0\r\ndlc=1\r\nmodApi=0\r\n";

// ------------------------------------------------------------------ small INI helpers (plain text, other lines are kept as they are)
static bool LcFileExists() { auto in = LcOpenIn(kLcIni); return static_cast<bool>(in); }
static std::string LcReadText()
{
    auto in = LcOpenIn(kLcIni);
    std::string t;
    if (in) t.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return t;
}
static bool LcWriteText(std::string const& t)
{
    auto o = LcOpenOut(kLcIni, std::ios::binary | std::ios::trunc);
    if (!o) return false;
    o << t;
    return static_cast<bool>(o);
}
static std::string LcLower(std::string s) { for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return s; }
static std::string LcUpper(std::string s) { for (auto& c : s) c = static_cast<char>(toupper(static_cast<unsigned char>(c))); return s; }
static std::string LcTrim(std::string const& s)
{
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
static std::vector<std::string> LcLines(std::string const& text)
{
    std::vector<std::string> lines;
    size_t p = 0;
    while (p < text.size())
    {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) { lines.push_back(text.substr(p)); break; }
        lines.push_back(text.substr(p, e - p));
        p = e + 1;
    }
    for (auto& l : lines) if (!l.empty() && l.back() == '\r') l.pop_back();
    return lines;
}

static bool LcIniGet(std::string const& text, std::string const& sec, std::string const& key, std::string& out)
{
    std::string wantSec = "[" + LcLower(sec) + "]", wantKey = LcLower(key);
    bool inSec = false;
    for (auto const& l : LcLines(text))
    {
        std::string t = LcTrim(l);
        if (t.empty()) continue;
        if (t[0] == '[') { inSec = (LcLower(t) == wantSec); continue; }
        if (!inSec) continue;
        size_t eq = t.find('=');
        if (eq != std::string::npos && LcLower(LcTrim(t.substr(0, eq))) == wantKey) { out = LcTrim(t.substr(eq + 1)); return true; }
    }
    return false;
}

static void LcIniSet(std::string& text, std::string const& sec, std::string const& key, std::string const& val)
{
    std::vector<std::string> lines = LcLines(text);
    std::string wantSec = "[" + LcLower(sec) + "]", wantKey = LcLower(key);
    int secStart = -1, secEnd = static_cast<int>(lines.size()), keyAt = -1;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i)
    {
        std::string t = LcTrim(lines[i]);
        if (!t.empty() && t[0] == '[')
        {
            if (secStart >= 0) { secEnd = i; break; }
            if (LcLower(t) == wantSec) secStart = i;
            continue;
        }
        if (secStart >= 0 && keyAt < 0)
        {
            size_t eq = t.find('=');
            if (eq != std::string::npos && LcLower(LcTrim(t.substr(0, eq))) == wantKey) keyAt = i;
        }
    }
    std::string newLine = key + "=" + val;
    if (keyAt >= 0) lines[keyAt] = newLine;
    else if (secStart >= 0)
    {
        int at = secEnd;
        while (at > secStart + 1 && LcTrim(lines[at - 1]).empty()) --at;
        lines.insert(lines.begin() + at, newLine);
    }
    else
    {
        if (!lines.empty() && !LcTrim(lines.back()).empty()) lines.push_back("");
        lines.push_back("[" + sec + "]");
        lines.push_back(newLine);
    }
    std::string out;
    for (auto const& l : lines) out += l + "\r\n";
    text = out;
}

// The NS4 Modding API is a stand-in d3dcompiler_47.dll (about 360 KB) plus a moddingapi folder. The game folder may also hold the real 4 MB
// d3dcompiler_47.dll from the PC game: that one is not the API, so it is ignored.
static bool LcModApiFiles()
{
    auto cfg = LcOpenIn(GameFile(L"moddingapi\\config.ini").c_str());
    auto dll = LcOpenIn(GameFile(L"d3dcompiler_47.dll").c_str(), std::ios::binary | std::ios::ate);
    if (!cfg || !dll) return false;
    std::streamoff sz = dll.tellg();
    return sz > 0 && sz < (2 << 20);
}

// Reads the host settings; creates config.ini with defaults when the file does not exist.
static void LcLoadConfig()
{
    if (!LcFileExists())
    {
        if (LcWriteText(kLcDefaultIni)) Log("LAUNCHER: config.ini was missing, created it with the default settings");
        else Log("LAUNCHER: config.ini is missing and could not be created");
    }
    std::string t = LcReadText(), v;
    if (LcIniGet(t, "xboxHost", "nowait", v)) g_cfg.nowait = (v != "0");
    if (LcIniGet(t, "xboxHost", "lazyMB", v)) { int n = atoi(v.c_str()); g_cfg.lazyMB = (n == 0 || n == 4 || n == 8 || n == 16 || n == 20 || n == 32) ? n : 32; }
    if (LcIniGet(t, "xboxHost", "trim", v)) g_cfg.trim = (v == "1");
    if (LcIniGet(t, "xboxHost", "dlc", v)) g_cfg.dlc = (v != "0");
    if (LcIniGet(t, "xboxHost", "modApi", v)) g_cfg.modApi = (v == "1");
    Log(std::string("LAUNCHER: modding api ") + (g_cfg.modApi ? "on" : "off") + ", files in the game folder: " + (LcModApiFiles() ? "found" : "not found"));
    Log("LAUNCHER: host settings nowait " + std::string(g_cfg.nowait ? "on" : "off") + ", lazy memory " + (g_cfg.lazyMB ? std::to_string(g_cfg.lazyMB) + " MB" : std::string("off")) +
        ", trim " + (g_cfg.trim ? "on" : "off") + ", dlc " + (g_cfg.dlc ? "on" : "off"));
}

// ------------------------------------------------------------------ the options on the settings screen
struct LcItem
{
    const char* name;
    const char* desc;
    const char* sec;
    const char* key;
    std::vector<std::pair<std::string, std::string>> opts;     // label shown, value written to config.ini
    int def;
    int cur;
};

static std::vector<LcItem> LcMakeItems()
{
    std::vector<LcItem> v;
    auto add = [&](const char* name, const char* desc, const char* sec, const char* key, std::vector<std::pair<std::string, std::string>> opts, int def)
    {
        v.push_back(LcItem{ name, desc, sec, key, std::move(opts), def, def });
    };
    add("SHADOW QUALITY", "SHADOW DETAIL. HIGH LOOKS BEST BUT IS HEAVY IN BIG FIGHTS. LOW IS THE FASTEST.", "screenSetting", "shadowQuality", { {"LOW", "0"}, {"MEDIUM", "1"}, {"HIGH", "2"} }, 0);
    add("FXAA", "CHEAP EDGE SMOOTHING. SMALL COST, NO EXTRA MEMORY.", "screenSetting", "fxaa", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("MSAA", "STRONGER EDGE SMOOTHING. USES MORE GPU AND MEMORY. KEEP IT OFF IF YOU SEE SLOWDOWN.", "screenSetting", "msaa", { {"OFF", "1"}, {"2X", "2"}, {"4X", "4"}, {"8X", "8"} }, 0);
    add("SSAA", "DRAWS AT A HIGHER RESOLUTION AND SHRINKS IT. VERY HEAVY. NOT RECOMMENDED.", "screenSetting", "ssaa", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("GLARE (BLOOM)", "GLOW AROUND BRIGHT LIGHTS AND EFFECTS.", "screenSetting", "glare", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("MOTION BLUR", "BLUR ON FAST MOVEMENT.", "screenSetting", "motionBlur", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("VSYNC", "SYNCS THE GAME TO THE SCREEN. ON REMOVES TEARING BUT CAN LOWER THE FPS.", "screenSetting", "vsync", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("FRAME RATE", "THE FPS THE GAME AIMS FOR.", "screenSetting", "fps", { {"30", "30"}, {"60", "60"} }, 1);
    add("NO-WAIT (SPEED FIX)", "STOPS THE GAME FROM WAITING FOR THE GPU EVERY FRAME. BIG FPS GAIN. KEEP IT ON.", "xboxHost", "nowait", { {"OFF", "0"}, {"ON", "1"} }, 1);
    add("LAZY MEMORY", "BIG MEMORY BLOCKS ARE ONLY RESERVED AND USED WHEN NEEDED. SAVES RAM. SMALLER NUMBER SAVES MORE.", "xboxHost", "lazyMB", { {"OFF", "0"}, {"4 MB", "4"}, {"8 MB", "8"}, {"16 MB", "16"}, {"20 MB", "20"}, {"32 MB", "32"} }, 2);
    add("MEMORY CLEANUP (TRIM)", "FREES UNUSED MEMORY EVERY 15 SECONDS AND WHEN RAM IS ALMOST FULL. EXPERIMENTAL.", "xboxHost", "trim", { {"OFF", "0"}, {"ON", "1"} }, 0);
    add("DLC", "SHOWS THE DLC CONTENT FROM THE DLC FOLDER. TURN IT OFF IF A STAGE CRASHES.", "xboxHost", "dlc", { {"OFF", "0"}, {"ON", "1"} }, 1);
    static std::string modDesc;
    modDesc = std::string("LOADS THE NS4 MODDING API FOR MODS THAT NEED IT. ITS FILES IN THE GAME FOLDER: ") + (LcModApiFiles() ? "FOUND." : "NOT FOUND (COPY D3DCOMPILER_47.DLL AND THE MODDINGAPI FOLDER).");
    add("MODDING API", modDesc.c_str(), "xboxHost", "modApi", { {"OFF", "0"}, {"ON", "1"} }, 0);
    return v;
}

static void LcLoadItems(std::vector<LcItem>& items, std::string const& text)
{
    for (auto& it : items)
    {
        std::string val;
        if (!LcIniGet(text, it.sec, it.key, val)) { it.cur = it.def; continue; }
        if (std::string(it.key) == "msaa" && val == "0") val = "1";           // 0 and 1 both mean "off"
        int found = -1;
        for (size_t i = 0; i < it.opts.size(); ++i) if (it.opts[i].second == val) found = static_cast<int>(i);
        if (found < 0) { it.opts.push_back({ "CUSTOM " + LcUpper(val), val }); found = static_cast<int>(it.opts.size()) - 1; }
        it.cur = found;
    }
}

static bool LcSaveItems(std::vector<LcItem> const& items)
{
    std::string text = LcReadText();
    if (text.empty()) text = kLcDefaultIni;
    for (auto const& it : items) LcIniSet(text, it.sec, it.key, it.opts[it.cur].second);
    return LcWriteText(text);
}

static void LcApplyItems(std::vector<LcItem> const& items)
{
    for (auto const& it : items)
    {
        std::string k = it.key, v = it.opts[it.cur].second;
        if (std::string(it.sec) != "xboxHost") continue;
        if (k == "nowait") g_cfg.nowait = (v != "0");
        else if (k == "lazyMB") { int n = atoi(v.c_str()); g_cfg.lazyMB = (n == 0 || n == 4 || n == 8 || n == 16 || n == 20 || n == 32) ? n : 32; }
        else if (k == "trim") g_cfg.trim = (v == "1");
        else if (k == "dlc") g_cfg.dlc = (v != "0");
        else if (k == "modApi") g_cfg.modApi = (v == "1");
    }
}


// ====================================================================== the menu (the look of the launcher mock-up, drawn on the CPU)
// Everything below up to RunLauncher is plain C++: it can also be run off the console to make screenshots (LC_TEST).
#ifndef LC_TEST
#include <xaudio2.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <thread>
#include "menu_sfx.h"
#include "ui_font.h"

#ifndef LC_TEST
struct LcDirEntry { std::wstring name; bool dir; unsigned long long size; };
#endif

#ifndef LC_TEST
#ifndef kLcGameDir
static const wchar_t* const kLcGameDir = L"D:\\DevelopmentFiles\\Storm4";
#endif

static std::vector<LcDirEntry> LcListDir(std::wstring const& dir)
{
    std::vector<LcDirEntry> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return out;
    do
    {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        out.push_back({ n, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, (static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

static bool LcStat(std::wstring const& p, unsigned long long* size, bool* isDir)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return false;
    if (isDir) *isDir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (size) *size = (static_cast<unsigned long long>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    return true;
}

static bool LcRename(std::wstring const& a, std::wstring const& b) { return _wrename(a.c_str(), b.c_str()) == 0; }

static std::string LcReadBytes(std::wstring const& p, size_t maxBytes)
{
    std::ifstream f(p, std::ios::binary);
    std::string s;
    if (!f) return s;
    s.resize(maxBytes);
    f.read(&s[0], static_cast<std::streamsize>(maxBytes));
    s.resize(static_cast<size_t>(f.gcount()));
    return s;
}

static void LcClock(int& h, int& m, int& s) { SYSTEMTIME st; GetLocalTime(&st); h = st.wHour; m = st.wMinute; s = st.wSecond; }
#endif

static std::string LcNarrow(std::wstring const& w)
{
    std::string s;
    for (wchar_t c : w) s += (c > 0 && c < 128) ? static_cast<char>(c) : '?';
    return s;
}
static std::wstring LcWiden(std::string const& s) { return std::wstring(s.begin(), s.end()); }

// ------------------------------------------------------------------ a CPU bitmap (0xAARRGGBB) and the little drawing toolbox
struct LcCanvas { std::vector<uint32_t> pix; int w = 0, h = 0; };

static int g_lcA = 255;                       // alpha multiplier for what is drawn right now (fade-in / slide animations)
static bool g_lcRgba = false;                 // the swapchain is R8G8B8A8: red and blue are swapped when the picture is uploaded

static inline float LcClampF(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline int LcClampI(int v, int a, int b) { return v < a ? a : (v > b ? b : v); }
static inline float LcMaxF(float a, float b) { return a > b ? a : b; }
static inline float LcMinF(float a, float b) { return a < b ? a : b; }
static inline float LcEaseOut(float t) { t = LcClampF(t, 0.f, 1.f); float u = 1.f - t; return 1.f - u * u * u; }
static inline int LcMulA(int a) { return g_lcA >= 255 ? a : (a * g_lcA) / 255; }

static inline uint32_t LcLerpC(uint32_t a, uint32_t b, float t)
{
    t = LcClampF(t, 0.f, 1.f);
    int r = static_cast<int>(((a >> 16) & 255) + ((static_cast<int>((b >> 16) & 255) - static_cast<int>((a >> 16) & 255)) * t));
    int g = static_cast<int>(((a >> 8) & 255) + ((static_cast<int>((b >> 8) & 255) - static_cast<int>((a >> 8) & 255)) * t));
    int bl = static_cast<int>((a & 255) + ((static_cast<int>(b & 255) - static_cast<int>(a & 255)) * t));
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(bl);
}

static inline void LcBlendRaw(uint32_t& d, uint32_t rgb, int a)
{
    if (a <= 0) return;
    if (a >= 255) { d = 0xFF000000u | rgb; return; }
    int dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
    int sr = (rgb >> 16) & 255, sg = (rgb >> 8) & 255, sb = rgb & 255;
    dr += ((sr - dr) * a) / 255; dg += ((sg - dg) * a) / 255; db += ((sb - db) * a) / 255;
    d = 0xFF000000u | (static_cast<uint32_t>(dr) << 16) | (static_cast<uint32_t>(dg) << 8) | static_cast<uint32_t>(db);
}

static void LcFill(LcCanvas& c, int x0, int y0, int x1, int y1, uint32_t rgb, int a)      // x1, y1 are exclusive
{
    a = LcMulA(a);
    x0 = LcClampI(x0, 0, c.w); x1 = LcClampI(x1, 0, c.w); y0 = LcClampI(y0, 0, c.h); y1 = LcClampI(y1, 0, c.h);
    if (a <= 0 || x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; ++y)
    {
        uint32_t* p = &c.pix[static_cast<size_t>(y) * c.w + x0];
        if (a >= 255) std::fill(p, p + (x1 - x0), 0xFF000000u | rgb);
        else for (int x = x0; x < x1; ++x, ++p) LcBlendRaw(*p, rgb, a);
    }
}

static void LcGradV(LcCanvas& c, int x0, int y0, int x1, int y1, uint32_t top, uint32_t bottom)
{
    x0 = LcClampI(x0, 0, c.w); x1 = LcClampI(x1, 0, c.w); y0 = LcClampI(y0, 0, c.h); y1 = LcClampI(y1, 0, c.h);
    for (int y = y0; y < y1; ++y)
    {
        uint32_t col = 0xFF000000u | LcLerpC(top, bottom, static_cast<float>(y - y0) / static_cast<float>(y1 - y0 > 1 ? y1 - y0 - 1 : 1));
        std::fill(&c.pix[static_cast<size_t>(y) * c.w + x0], &c.pix[static_cast<size_t>(y) * c.w + x1], col);
    }
}

// rounded rectangle with a radius per corner; border > 0 draws only an outline of that thickness (inside the shape)
static void LcRRectR(LcCanvas& c, float x, float y, float w, float h, float rTL, float rTR, float rBR, float rBL, uint32_t rgb, int a, float border = 0.f)
{
    a = LcMulA(a);
    if (a <= 0 || w <= 0.f || h <= 0.f) return;
    int x0 = LcClampI(static_cast<int>(std::floor(x)) - 1, 0, c.w), x1 = LcClampI(static_cast<int>(std::ceil(x + w)) + 1, 0, c.w);
    int y0 = LcClampI(static_cast<int>(std::floor(y)) - 1, 0, c.h), y1 = LcClampI(static_cast<int>(std::ceil(y + h)) + 1, 0, c.h);
    float cx = x + w * 0.5f, cy = y + h * 0.5f, bx = w * 0.5f, by = h * 0.5f;
    for (int py = y0; py < y1; ++py)
    {
        float dy = static_cast<float>(py) + 0.5f - cy;
        uint32_t* row = &c.pix[static_cast<size_t>(py) * c.w];
        for (int px = x0; px < x1; ++px)
        {
            float dx = static_cast<float>(px) + 0.5f - cx;
            float r = dx < 0.f ? (dy < 0.f ? rTL : rBL) : (dy < 0.f ? rTR : rBR);
            float qx = std::fabs(dx) - bx + r, qy = std::fabs(dy) - by + r;
            float d;
            if (qx <= 0.f && qy <= 0.f) d = LcMaxF(qx, qy) - r;
            else { float ax = LcMaxF(qx, 0.f), ay = LcMaxF(qy, 0.f); d = std::sqrt(ax * ax + ay * ay) + LcMinF(LcMaxF(qx, qy), 0.f) - r; }
            if (border > 0.f && d < -(border + 1.f)) continue;                      // deep inside an outline: nothing to draw
            float cov = LcClampF(0.5f - d, 0.f, 1.f);
            if (border > 0.f) cov -= LcClampF(0.5f - (d + border), 0.f, 1.f);
            if (cov <= 0.f) continue;
            LcBlendRaw(row[px], rgb, static_cast<int>(a * cov));
        }
    }
}
static void LcRRect(LcCanvas& c, float x, float y, float w, float h, float r, uint32_t rgb, int a, float border = 0.f) { LcRRectR(c, x, y, w, h, r, r, r, r, rgb, a, border); }

static void LcDisc(LcCanvas& c, float cx, float cy, float rad, uint32_t rgb, int a)
{
    a = LcMulA(a);
    if (a <= 0) return;
    int x0 = LcClampI(static_cast<int>(std::floor(cx - rad)) - 1, 0, c.w), x1 = LcClampI(static_cast<int>(std::ceil(cx + rad)) + 1, 0, c.w);
    int y0 = LcClampI(static_cast<int>(std::floor(cy - rad)) - 1, 0, c.h), y1 = LcClampI(static_cast<int>(std::ceil(cy + rad)) + 1, 0, c.h);
    for (int py = y0; py < y1; ++py)
        for (int px = x0; px < x1; ++px)
        {
            float dx = px + 0.5f - cx, dy = py + 0.5f - cy;
            float cov = LcClampF(0.5f - (std::sqrt(dx * dx + dy * dy) - rad), 0.f, 1.f);
            if (cov > 0.f) LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, static_cast<int>(a * cov));
        }
}

static void LcRing(LcCanvas& c, float cx, float cy, float rad, float th, uint32_t rgb, int a)
{
    a = LcMulA(a);
    if (a <= 0) return;
    float ext = rad + th;
    int x0 = LcClampI(static_cast<int>(std::floor(cx - ext)) - 1, 0, c.w), x1 = LcClampI(static_cast<int>(std::ceil(cx + ext)) + 1, 0, c.w);
    int y0 = LcClampI(static_cast<int>(std::floor(cy - ext)) - 1, 0, c.h), y1 = LcClampI(static_cast<int>(std::ceil(cy + ext)) + 1, 0, c.h);
    for (int py = y0; py < y1; ++py)
        for (int px = x0; px < x1; ++px)
        {
            float dx = px + 0.5f - cx, dy = py + 0.5f - cy;
            float cov = LcClampF(0.5f - (std::fabs(std::sqrt(dx * dx + dy * dy) - rad) - th * 0.5f), 0.f, 1.f);
            if (cov > 0.f) LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, static_cast<int>(a * cov));
        }
}

static void LcLine(LcCanvas& c, float x0, float y0, float x1, float y1, float th, uint32_t rgb, int a)
{
    a = LcMulA(a);
    if (a <= 0) return;
    float pad = th * 0.5f + 1.f;
    int bx0 = LcClampI(static_cast<int>(std::floor(LcMinF(x0, x1) - pad)), 0, c.w), bx1 = LcClampI(static_cast<int>(std::ceil(LcMaxF(x0, x1) + pad)), 0, c.w);
    int by0 = LcClampI(static_cast<int>(std::floor(LcMinF(y0, y1) - pad)), 0, c.h), by1 = LcClampI(static_cast<int>(std::ceil(LcMaxF(y0, y1) + pad)), 0, c.h);
    float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
    for (int py = by0; py < by1; ++py)
        for (int px = bx0; px < bx1; ++px)
        {
            float fx = px + 0.5f, fy = py + 0.5f;
            float t = len2 > 0.f ? LcClampF(((fx - x0) * vx + (fy - y0) * vy) / len2, 0.f, 1.f) : 0.f;
            float dx = fx - (x0 + vx * t), dy = fy - (y0 + vy * t);
            float cov = LcClampF(0.5f - (std::sqrt(dx * dx + dy * dy) - th * 0.5f), 0.f, 1.f);
            if (cov > 0.f) LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, static_cast<int>(a * cov));
        }
}

static void LcTri(LcCanvas& c, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb, int a)
{
    a = LcMulA(a);
    if (a <= 0) return;
    int bx0 = LcClampI(static_cast<int>(std::floor(LcMinF(x0, LcMinF(x1, x2)))) - 1, 0, c.w), bx1 = LcClampI(static_cast<int>(std::ceil(LcMaxF(x0, LcMaxF(x1, x2)))) + 1, 0, c.w);
    int by0 = LcClampI(static_cast<int>(std::floor(LcMinF(y0, LcMinF(y1, y2)))) - 1, 0, c.h), by1 = LcClampI(static_cast<int>(std::ceil(LcMaxF(y0, LcMaxF(y1, y2)))) + 1, 0, c.h);
    for (int py = by0; py < by1; ++py)
        for (int px = bx0; px < bx1; ++px)
        {
            int hit = 0;
            for (int sy = 0; sy < 3; ++sy)
                for (int sx = 0; sx < 3; ++sx)
                {
                    float fx = px + (sx + 0.5f) / 3.f, fy = py + (sy + 0.5f) / 3.f;
                    float d1 = (fx - x1) * (y0 - y1) - (x0 - x1) * (fy - y1);
                    float d2 = (fx - x2) * (y1 - y2) - (x1 - x2) * (fy - y2);
                    float d3 = (fx - x0) * (y2 - y0) - (x2 - x0) * (fy - y0);
                    bool neg = d1 < 0.f || d2 < 0.f || d3 < 0.f, pos = d1 > 0.f || d2 > 0.f || d3 > 0.f;
                    if (!(neg && pos)) ++hit;
                }
            if (hit) LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, a * hit / 9);
        }
}

// soft round glow (clipped to a rectangle)
static void LcGlow(LcCanvas& c, float cx, float cy, float rad, uint32_t rgb, int maxA, int cx0, int cy0, int cx1, int cy1)
{
    maxA = LcMulA(maxA);
    int x0 = LcClampI(static_cast<int>(cx - rad), cx0, cx1), x1 = LcClampI(static_cast<int>(cx + rad) + 1, cx0, cx1);
    int y0 = LcClampI(static_cast<int>(cy - rad), cy0, cy1), y1 = LcClampI(static_cast<int>(cy + rad) + 1, cy0, cy1);
    x0 = LcClampI(x0, 0, c.w); x1 = LcClampI(x1, 0, c.w); y0 = LcClampI(y0, 0, c.h); y1 = LcClampI(y1, 0, c.h);
    for (int py = y0; py < y1; ++py)
        for (int px = x0; px < x1; ++px)
        {
            float dx = px - cx, dy = py - cy, d = std::sqrt(dx * dx + dy * dy) / rad;
            if (d >= 1.f) continue;
            float f = 1.f - d;
            LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, static_cast<int>(maxA * f * f));
        }
}

static std::string LcUp(std::string s) { for (auto& ch : s) ch = static_cast<char>(toupper(static_cast<unsigned char>(ch))); return s; }

// text with the embedded fonts; cy is the vertical centre of the capital letters, fs the font scale (1 = made for a 1080p screen)
static void LcTxt(LcCanvas& c, int face, float x, float cy, uint32_t rgb, int a, std::string const& s, float fs, float tracking = 0.f)
{
    a = LcMulA(a);
    if (a <= 0 || s.empty()) return;
    float base = cy + UiCap(face, fs) * 0.5f;
    UiDraw(face, s, x, base, fs, tracking, [&](int px, int py, int cv)
    {
        if (px < 0 || py < 0 || px >= c.w || py >= c.h) return;
        LcBlendRaw(c.pix[static_cast<size_t>(py) * c.w + px], rgb, a * cv / 255);
    });
}
static void LcTxtR(LcCanvas& c, int face, float xRight, float cy, uint32_t rgb, int a, std::string const& s, float fs, float tracking = 0.f)
{
    LcTxt(c, face, xRight - UiWidth(face, s, fs, tracking), cy, rgb, a, s, fs, tracking);
}

// icons in a 24x24 box (the same pictures as the mock-up): 0 play, 1 shield + check, 2 cube, 3 gear, 4 exit
static void LcIcon(LcCanvas& c, int which, float cx, float cy, float sz, uint32_t rgb, int a)
{
    float u = sz / 24.f, ox = cx - sz * 0.5f, oy = cy - sz * 0.5f, th = LcMaxF(1.5f, 2.0f * u);
    auto P = [&](float x, float y, float& X, float& Y) { X = ox + x * u; Y = oy + y * u; };
    auto L = [&](float x0, float y0, float x1, float y1)
    {
        float a0, b0, a1, b1; P(x0, y0, a0, b0); P(x1, y1, a1, b1);
        LcLine(c, a0, b0, a1, b1, th, rgb, a);
    };
    if (which == 0)
    {
        float a0, b0, a1, b1, a2, b2; P(6, 4, a0, b0); P(20, 12, a1, b1); P(6, 20, a2, b2);
        LcTri(c, a0, b0, a1, b1, a2, b2, rgb, a);
    }
    else if (which == 1)
    {
        L(12, 2, 20, 5); L(20, 5, 20, 12); L(20, 12, 12, 22); L(12, 22, 4, 12); L(4, 12, 4, 5); L(4, 5, 12, 2);
        L(9, 12, 11, 14); L(11, 14, 15, 10);
    }
    else if (which == 2)
    {
        L(12, 2, 21, 7); L(21, 7, 21, 17); L(21, 17, 12, 22); L(12, 22, 3, 17); L(3, 17, 3, 7); L(3, 7, 12, 2);
        L(3.3f, 7, 12, 12); L(12, 12, 20.7f, 7); L(12, 12, 12, 22);
    }
    else if (which == 3)
    {
        float X, Y; P(12, 12, X, Y);
        LcRing(c, X, Y, 3.2f * u, th, rgb, a);
        LcRing(c, X, Y, 7.6f * u, th, rgb, a);
        for (int k = 0; k < 8; ++k)
        {
            float ang = k * 0.7853982f, ca = std::cos(ang), sa = std::sin(ang);
            L(12 + ca * 8.2f, 12 + sa * 8.2f, 12 + ca * 10.6f, 12 + sa * 10.6f);
        }
    }
    else
    {
        L(9, 3, 5, 3); L(5, 3, 3, 5); L(3, 5, 3, 19); L(3, 19, 5, 21); L(5, 21, 9, 21);
        L(16, 17, 21, 12); L(21, 12, 16, 7); L(21, 12, 9, 12);
    }
}

// ------------------------------------------------------------------ menu sound (XAudio2, one voice, the click is only 40 ms long)
#ifndef LC_TEST
struct LcSfx
{
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* mv = nullptr;
    IXAudio2SourceVoice* sv = nullptr;
    bool ok = false;
    ULONGLONG last = 0;

    void Init()
    {
        try
        {
            if (FAILED(XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) || !xa) { Log("LAUNCHER: menu sound: XAudio2Create failed"); return; }
            if (FAILED(xa->CreateMasteringVoice(&mv)) || !mv) { Log("LAUNCHER: menu sound: no output device"); return; }
            WAVEFORMATEX f{};
            f.wFormatTag = WAVE_FORMAT_PCM; f.nChannels = 1; f.nSamplesPerSec = kMenuSfxRate; f.wBitsPerSample = 16;
            f.nBlockAlign = 2; f.nAvgBytesPerSec = kMenuSfxRate * 2;
            if (FAILED(xa->CreateSourceVoice(&sv, &f)) || !sv) { Log("LAUNCHER: menu sound: no source voice"); return; }
            sv->Start(0);
            ok = true;
        }
        catch (...) { Log("LAUNCHER: menu sound: exception, sound is off"); ok = false; }
    }

    void Play(float pitch = 1.f, float vol = 0.8f)
    {
        if (!ok) return;
        ULONGLONG now = GetTickCount64();
        if (now - last < 40) return;
        last = now;
        sv->Stop(0);
        sv->FlushSourceBuffers();
        sv->SetFrequencyRatio(pitch);
        sv->SetVolume(vol);
        XAUDIO2_BUFFER b{};
        b.AudioBytes = sizeof(kMenuSfxPcm);
        b.pAudioData = kMenuSfxPcm;
        b.Flags = XAUDIO2_END_OF_STREAM;
        sv->SubmitSourceBuffer(&b);
        sv->Start(0);
    }

    void Shutdown()
    {
        ok = false;
        if (sv) { sv->DestroyVoice(); sv = nullptr; }
        if (mv) { mv->DestroyVoice(); mv = nullptr; }
        if (xa) { xa->Release(); xa = nullptr; }
    }
};
#else
struct LcSfx { int plays = 0; void Init() {} void Play(float = 1.f, float = 0.8f) { ++plays; } void Shutdown() {} };
#endif

// ------------------------------------------------------------------ the console panel's text lines (filled by the menu and by the file check thread)
struct LcConLine { std::string stamp, src, text; int kind; double t; };      // kind: 0 normal, 1 ok, 2 amber, 3 rose
static std::mutex g_lcConMu;
static std::vector<LcConLine> g_lcCon;
static double g_lcClockNow = 0.0;                                            // seconds, updated by the menu every frame

static void LcCon(const char* src, std::string const& text, int kind = 0)
{
    int h = 0, m = 0, s = 0;
    LcClock(h, m, s);
    char st[16];
    snprintf(st, sizeof st, "[%02d:%02d:%02d]", h, m, s);
    std::lock_guard<std::mutex> lk(g_lcConMu);
    double when = g_lcClockNow;
    if (!g_lcCon.empty() && g_lcCon.back().t + 0.14 > when) when = g_lcCon.back().t + 0.14;     // the lines appear one after the other
    g_lcCon.push_back({ st, src, text, kind, when });
    if (g_lcCon.size() > 300) g_lcCon.erase(g_lcCon.begin(), g_lcCon.begin() + 100);
}

// ------------------------------------------------------------------ game / mod folder helpers (used by the status lines, VERIFY and MODS)
static const char* LcBuildName(uint32_t ts)       // PE time stamps of the two builds we have seen
{
    if (ts == 0x5DE1A6BFu) return "1.08";
    if (ts == 0x5EF2F684u) return "1.09";
    return nullptr;
}

static bool LcPeStamp(std::wstring const& path, uint32_t& ts)
{
    std::string h = LcReadBytes(path, 0x400);
    if (h.size() < 0x100) return false;
    uint32_t pe = 0;
    memcpy(&pe, h.data() + 0x3C, 4);
    if (pe + 12 > h.size() || memcmp(h.data() + pe, "PE\0\0", 4) != 0) return false;
    memcpy(&ts, h.data() + pe + 8, 4);
    return true;
}

static std::string LcDate(uint32_t ts)
{
    time_t t = static_cast<time_t>(ts);
    struct tm tmv{};
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    char b[48];
    snprintf(b, sizeof b, "%04d-%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
    return b;
}

static std::string LcSize(unsigned long long b)
{
    char s[32];
    if (b >= (1ull << 30)) snprintf(s, sizeof s, "%.1f GB", b / 1073741824.0);
    else snprintf(s, sizeof s, "%.1f MB", b / 1048576.0);
    return s;
}

// "1.09 (Storm 4 Modding API ..." inside d3dcompiler_47.dll: the game version the API was made for
static std::string LcApiVersion(std::wstring const& dll)
{
    std::string d = LcReadBytes(dll, 3u << 20);
    size_t p = d.find("(Storm 4 Modding API");
    if (p == std::string::npos) return std::string();
    size_t e = p;
    while (e > 0 && d[e - 1] == ' ') --e;
    size_t s = e;
    while (s > 0 && (isdigit(static_cast<unsigned char>(d[s - 1])) || d[s - 1] == '.') && e - s < 8) --s;
    return d.substr(s, e - s);
}

// info.txt of a mod folder: "Name|Description|Author"
struct LcMod { std::wstring folder; std::string name, title, desc, author; bool on = true, core = false; unsigned long long cpk = 0; };

static const char* const kTreeMid = "\xE2\x94\x9C\xE2\x94\x80 ";      // |-
static const char* const kTreeEnd = "\xE2\x94\x94\xE2\x94\x80 ";      // `-
static const char* const kDot = "\xC2\xB7";

static std::vector<LcMod> LcScanMods()
{
    std::vector<LcMod> out;
    std::wstring root = std::wstring(kLcGameDir) + L"\\moddingapi\\mods";
    for (auto const& e : LcListDir(root))
    {
        if (!e.dir) continue;
        LcMod m;
        m.folder = e.name;
        std::wstring n = e.name;
        if (n.size() > 4 && n.compare(n.size() - 4, 4, L"_off") == 0) { m.on = false; n.erase(n.size() - 4); }
        m.name = LcNarrow(n);
        m.core = (m.name == "base_game");
        for (auto const& f : LcListDir(root + L"\\" + e.name))
            if (!f.dir && f.name.size() > 4 && _wcsicmp(f.name.c_str() + f.name.size() - 4, L".cpk") == 0) m.cpk += f.size;
        std::string info = LcReadBytes(root + L"\\" + e.name + L"\\info.txt", 400);
        for (char& ch : info) if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        std::vector<std::string> f;
        size_t s0 = 0;
        for (;;)
        {
            size_t b = info.find('|', s0);
            f.push_back(LcTrim(info.substr(s0, b == std::string::npos ? std::string::npos : b - s0)));
            if (b == std::string::npos) break;
            s0 = b + 1;
        }
        m.title = f.size() > 0 ? f[0] : std::string();
        m.desc = f.size() > 1 ? f[1] : std::string();
        m.author = f.size() > 2 ? f[2] : std::string();
        if (m.title.empty()) m.title = m.name;
        out.push_back(m);
    }
    std::sort(out.begin(), out.end(), [](LcMod const& a, LcMod const& b) { return a.core != b.core ? a.core : LcLower(a.title) < LcLower(b.title); });
    return out;
}

// the status lines that fill the console when the menu opens
static void LcStatusLines()
{
    std::wstring G = kLcGameDir;
    LcCon("SYS", "Launcher environment initialized.", 1);
    LcCon("GAME", "Game folder: " + Narrow(G) + (g_gameOnInternal ? "" : "  (external drive: settings are kept in the app, saves in D:\\DevelopmentFiles\\OpenStorm4Data)"), 1);
    LcCon("CFG", std::string("NO-WAIT ") + (g_cfg.nowait ? "ON" : "OFF") + ", LAZY MEMORY " + (g_cfg.lazyMB ? std::to_string(g_cfg.lazyMB) + " MB" : "OFF") +
        ", TRIM " + (g_cfg.trim ? "ON" : "OFF") + ", DLC " + (g_cfg.dlc ? "ON" : "OFF") + ", MODDING API " + (g_cfg.modApi ? "ON" : "OFF"), 0);
    uint32_t ts = 0;
    if (LcPeStamp(G + L"\\NSUNS4.exe", ts))
    {
        const char* v = LcBuildName(ts);
        LcCon("GAME", std::string("NSUNS4.exe build ") + LcDate(ts) + (v ? std::string(" = game v") + v : std::string(" (unknown build)")), v ? 1 : 2);
    }
    else LcCon("GAME", "NSUNS4.exe was not found. Put the Storm4 folder in D:\\DevelopmentFiles, or in the root of a USB drive (folder name: Storm4).", 3);
    LcCon("GAME", g_extDrives > 0 ? std::to_string(g_extDrives) + " USB / external drive(s) detected." : std::string("No USB / external drive detected."), 0);
    unsigned long long sz = 0;
    if (LcStat(G + L"\\d3dcompiler_47.dll", &sz, nullptr))
    {
        std::string av = LcApiVersion(G + L"\\d3dcompiler_47.dll");
        LcCon("API", std::string("Modding API files found") + (av.empty() ? "" : ", made for game v" + av), 1);
    }
    else LcCon("API", "Modding API files not installed.", 0);
    auto mods = LcScanMods();
    std::vector<LcMod const*> shown;
    int off = 0;
    for (auto const& m : mods) { if (m.core) continue; if (m.on) shown.push_back(&m); else ++off; }
    if (shown.empty()) LcCon("MODS", "No mods detected.", 0);
    else
    {
        LcCon("MODS", "Mods detected:", 0);
        for (size_t i = 0; i < shown.size(); ++i)
            LcCon("", std::string("  ") + (i + 1 == shown.size() ? kTreeEnd : kTreeMid) + shown[i]->title + (shown[i]->cpk ? std::string("  ") + kDot + "  CPK " + LcSize(shown[i]->cpk) : std::string()), 0);
    }
    if (off) LcCon("MODS", std::to_string(off) + " mod(s) turned off.", 2);
}

// VERIFY: runs on its own thread and talks through the console
static std::atomic<int> g_lcVerify{ 0 };      // 0 never run, 1 running, 2 passed, 3 problems found

static void LcVerifyRun()
{
    auto con = [](const char* src, std::string const& t, int k) { LcCon(src, t, k); std::this_thread::sleep_for(std::chrono::milliseconds(110)); };
    std::wstring G = kLcGameDir;
    int fails = 0, warns = 0;
    unsigned long long total = 0, sz = 0;
    bool dir = false;
    con("VERIFY", "Checking game files in " + LcNarrow(G) + " ...", 0);

    uint32_t ts = 0;
    if (!LcStat(G + L"\\NSUNS4.exe", &sz, &dir) || dir || sz < 1000000) { con("VERIFY", "NSUNS4.exe is missing.", 3); ++fails; }
    else if (!LcPeStamp(G + L"\\NSUNS4.exe", ts)) { con("VERIFY", "NSUNS4.exe is not a valid program file.", 3); ++fails; }
    else
    {
        const char* v = LcBuildName(ts);
        con("VERIFY", "NSUNS4.exe OK (" + LcSize(sz) + "), build " + LcDate(ts) + (v ? std::string(" = game v") + v : std::string(", unknown build")), v ? 1 : 2);
        if (!v) ++warns;
    }

    struct Need { const wchar_t* dir; const wchar_t* files[7]; };
    static const Need needs[] = {
        { L"data\\launch", { L"data1.cpk", L"stage1.cpk", L"dataRegion.cpk", L"sound.cpk", L"adx2.cpk", L"movie1.cpk", nullptr } },
        { L"data\\sim",    { L"data2.cpk", L"stage2.cpk", nullptr } },
        { L"data\\disc",   { L"movie2.cpk", L"movie3.cpk", nullptr } },
    };
    for (auto const& n : needs)
    {
        int bad = 0, cnt = 0;
        for (int i = 0; n.files[i]; ++i)
        {
            ++cnt;
            if (!LcStat(G + L"\\" + n.dir + L"\\" + n.files[i], &sz, &dir) || dir || sz == 0)
            {
                con("VERIFY", LcNarrow(n.dir) + "\\" + LcNarrow(n.files[i]) + " is missing or empty.", 3);
                ++bad; ++fails;
            }
            else total += sz;
        }
        if (!bad) con("VERIFY", LcNarrow(n.dir) + ": " + std::to_string(cnt) + " files OK", 1);
    }

    // newest patch folder (a number)
    int best = -1;
    for (auto const& e : LcListDir(G + L"\\data\\patch"))
        if (e.dir && !e.name.empty() && e.name.find_first_not_of(L"0123456789") == std::wstring::npos) best = (std::max)(best, _wtoi(e.name.c_str()));
    if (best < 0) { con("VERIFY", "data\\patch has no numbered folder.", 3); ++fails; }
    else
    {
        std::wstring pd = G + L"\\data\\patch\\" + std::to_wstring(best);
        int bad = 0;
        for (const wchar_t* f : { L"data.cpk", L"launch.cpk", L"sound.cpk" })
            if (!LcStat(pd + L"\\" + f, &sz, &dir) || dir || sz == 0) { con("VERIFY", "data\\patch\\" + std::to_string(best) + "\\" + LcNarrow(f) + " is missing.", 3); ++bad; ++fails; }
            else total += sz;
        if (!bad) con("VERIFY", "data\\patch\\" + std::to_string(best) + " OK (newest patch folder)", 1);
    }

    int uiFiles = 0;
    for (auto const& e : LcListDir(G + L"\\data\\ui")) if (!e.dir) ++uiFiles;
    if (uiFiles == 0 && !LcStat(G + L"\\data\\ui", nullptr, &dir)) { con("VERIFY", "data\\ui folder not found.", 2); ++warns; }
    else con("VERIFY", "data\\ui OK", 1);

    std::string ver = LcReadBytes(G + L"\\data\\system\\version", 24);
    bool printable = !ver.empty();
    for (char ch : ver) if (ch < 32 || ch > 126) printable = false;
    if (printable) con("VERIFY", "data\\system\\version: " + ver, 0);

    if (LcStat(G + L"\\config.ini", &sz, &dir)) con("VERIFY", "config.ini OK", 1);
    else con("VERIFY", "config.ini not found (it is created when you save the settings).", 2);

    // Modding API against the game build
    if (LcStat(G + L"\\d3dcompiler_47.dll", &sz, &dir))
    {
        std::string av = LcApiVersion(G + L"\\d3dcompiler_47.dll");
        const char* gv = ts ? LcBuildName(ts) : nullptr;
        if (!av.empty() && gv && av != gv)
        {
            con("VERIFY", "Modding API is made for v" + av + " but the game is v" + gv + ": the API will crash the game.", 3);
            ++fails;
        }
        else con("VERIFY", std::string("Modding API OK") + (av.empty() ? "" : " (for v" + av + ")"), 1);
        if (!LcStat(G + L"\\moddingapi\\config.ini", &sz, &dir)) { con("VERIFY", "moddingapi\\config.ini is missing.", 2); ++warns; }
    }
    else con("VERIFY", "Modding API not installed (only needed for mods).", 0);

    con("VERIFY", "Checked " + LcSize(total) + " of game data (names and sizes only).", 0);
    if (!fails) con("VERIFY", warns ? "Done: no problems, " + std::to_string(warns) + " note(s)." : "All game files verified.", 1);
    else con("VERIFY", "Done: " + std::to_string(fails) + " problem(s) found.", 3);
    g_lcVerify = fails ? 3 : 2;
}

// ------------------------------------------------------------------ the menu itself
// colours (0xRRGGBB)
static const uint32_t kThPage = 0x090A0C, kThBg = 0x101113, kThSide = 0x141619, kThCon = 0x101214, kThText = 0xE9EAEC, kThMuted = 0x858B93, kThDim = 0x626972,
                      kThOk = 0x6FD08C, kThWarn = 0xE8B968, kThErr = 0xF0707A, kThRose = 0xE7838E, kThIcon = 0xB5BDC6, kThWhite = 0xFFFFFF,
                      kThSel = 0x5B626C;                 // the outline of the selected button / row: dark, light grey

struct LcLay
{
    float S = 1, fs = 1, ox = 0, oy = 0, shX = 0, shY = 0, shW = 0, shH = 0, sbW = 0, hdrH = 0, pX = 0, pY = 0, pW = 0, pH = 0;
    float pillX = 0, pillW = 0, pillH = 0, pillR = 0, pillTop = 0, pillGap = 0, quitY = 0;
    float pillY(int i) const { return i == 4 ? quitY : pillTop + i * (pillH + pillGap) + (i > 0 ? 5.f * S : 0.f); }   // PLAY has a 5 px bigger gap below it
};

static LcLay LcMakeLayout(int w, int h)
{
    LcLay L;
    L.S = LcMinF(w / 1280.f, h / 720.f);
    float S = L.S;
    L.fs = S / 1.5f;
    L.ox = (w - 1280.f * S) * 0.5f; L.oy = (h - 720.f * S) * 0.5f;
    L.shX = L.ox + 16.f * S; L.shY = L.oy + 16.f * S; L.shW = 1248.f * S; L.shH = 688.f * S;
    L.sbW = 235.f * S; L.hdrH = 36.f * S;
    L.pX = L.shX + L.sbW; L.pY = L.shY; L.pW = L.shW - L.sbW; L.pH = L.shH;
    L.pillX = L.shX + 12.f * S; L.pillW = L.sbW - 24.f * S; L.pillH = 39.f * S; L.pillR = 10.f * S;
    L.pillTop = L.shY + 18.f * S; L.pillGap = 7.f * S; L.quitY = L.shY + L.shH - 18.f * S - L.pillH;
    return L;
}

// the names of the options are written in capitals in the code: show them as normal text
static std::string LcSentence(std::string const& in)
{
    static const char* const keep[] = { "GPU", "RAM", "FPS", "FXAA", "MSAA", "SSAA", "DLC", "API", "NS4", "CPK", "VRAM", "MB", "GB", "UI", "PC", "CPU" };
    std::string out;
    size_t i = 0;
    while (i < in.size())
    {
        if (in[i] == ' ') { out += ' '; ++i; continue; }
        size_t e = in.find(' ', i);
        std::string w = in.substr(i, e == std::string::npos ? std::string::npos : e - i);
        i = (e == std::string::npos) ? in.size() : e;
        size_t a = 0, b = w.size();
        while (a < b && !isalnum(static_cast<unsigned char>(w[a]))) ++a;
        while (b > a && !isalnum(static_cast<unsigned char>(w[b - 1]))) --b;
        std::string core = w.substr(a, b - a), low = LcLower(core), fixed;
        bool digit = false, acr = false;
        for (char ch : core) if (isdigit(static_cast<unsigned char>(ch))) digit = true;
        for (const char* k : keep) if (core == k) acr = true;
        if (core == "VSYNC") fixed = "VSync";
        else if (acr) fixed = core;
        else if (digit) fixed = (low.find(".dll") != std::string::npos) ? low : core;
        else fixed = low;
        out += w.substr(0, a) + fixed + w.substr(b);
    }
    bool cap = true;
    for (size_t k = 0; k < out.size(); ++k)
    {
        unsigned char ch = static_cast<unsigned char>(out[k]);
        if (cap && isalpha(ch)) { out[k] = static_cast<char>(toupper(ch)); cap = false; }
        else if (ch == '.' && k + 1 < out.size() && out[k + 1] == ' ') cap = true;
    }
    return out;
}

// one line of a list: kind 0 = row, 1 = group header, 2 = item of a tree
struct LcRow { std::string name, desc, value; uint32_t valCol = kThText; int kind = 0; bool cycle = false, selectable = true, last = false; int sw = -1; };   // sw: -1 no switch, 0 off, 1 on

#ifndef LC_TEST
static void LcOpenUrl(const wchar_t* url)
{
    try
    {
        auto op = winrt::Windows::System::Launcher::LaunchUriAsync(winrt::Windows::Foundation::Uri(url));
        op.Completed([](winrt::Windows::Foundation::IAsyncOperation<bool> const& o, winrt::Windows::Foundation::AsyncStatus s)
        {
            bool ok = false;
            try { ok = (s == winrt::Windows::Foundation::AsyncStatus::Completed) && o.GetResults(); } catch (...) {}
            LcCon("MODS", ok ? "Browser opened. Come back to this app when you are done." : "The console could not open the browser.", ok ? 1 : 3);
        });
    }
    catch (...) { LcCon("MODS", "The console could not open the browser.", 3); }
}
#else
static void LcOpenUrl(const wchar_t*) { LcCon("MODS", "(test) browser opened.", 1); }
#endif

enum LcKey { LK_UP = 0, LK_DOWN, LK_LEFT, LK_RIGHT, LK_A, LK_B, LK_X, LK_MENU };
enum LcResult { LC_PLAY = 0, LC_QUIT = 1 };

struct LcMenu
{
    LcCanvas cv, bg;
    LcLay L;
    LcSfx sfx;
    std::vector<LcItem> items;
    std::vector<LcMod> mods;
    int nav = 0, screen = 0, sel = 0, exitAction = 0;
    bool inPanel = false, dirty = false, countdown = true, done = false, restartRun = false, apiFiles = false, pick = false;
    int pickIdx = 0;
    float pickT = 0.f;
    float t = 0.f, dt = 0.016f, scroll = 0.f, panelT = 1.f, fadeIn = 1.f, fadeOut = 0.f, cdLeft = 5.f;

    void Init(int w, int h, bool restart)
    {
        UiFontInit();
        cv.w = w; cv.h = h; cv.pix.assign(static_cast<size_t>(w) * h, 0xFF000000u);
        L = LcMakeLayout(w, h);
        BuildBackground();
        items = LcMakeItems();
        LcLoadItems(items, LcReadText());
        LcApplyItems(items);
        mods = LcScanMods();
        apiFiles = LcModApiFiles();
        sfx.Init();
        LcStatusLines();
        restartRun = restart;
        cdLeft = restart ? 0.9f : 5.f;
        LcCon("CMD", restart ? "Automatic restart: starting the game..." : "Starting the game in 5 seconds. Press any button to stay in the menu.", 2);
    }

    void BuildBackground()
    {
        bg.w = cv.w; bg.h = cv.h; bg.pix.assign(static_cast<size_t>(cv.w) * cv.h, 0xFF000000u);
        g_lcA = 255;
        float S = L.S, R = 12.f * S;
        LcGradV(bg, 0, 0, cv.w, cv.h, 0x0C0D10, 0x08090B);
        LcRRectR(bg, L.shX, L.shY, L.shW, L.shH, R, R, R, R, kThBg, 255);
        LcRRectR(bg, L.shX, L.shY, L.sbW, L.shH, R, 0, 0, R, kThSide, 255);
        LcRRectR(bg, L.pX, L.pY, L.pW, L.shH, 0, R, R, 0, kThCon, 255);
        int th = (std::max)(1, static_cast<int>(S));
        LcFill(bg, static_cast<int>(L.pX) - th, static_cast<int>(L.shY + 2), static_cast<int>(L.pX), static_cast<int>(L.shY + L.shH - 2), kThWhite, 15);
        LcFill(bg, static_cast<int>(L.pX), static_cast<int>(L.pY + L.hdrH), static_cast<int>(L.pX + L.pW - 2), static_cast<int>(L.pY + L.hdrH) + th, kThWhite, 15);
        LcRRectR(bg, L.shX, L.shY, L.shW, L.shH, R, R, R, R, kThWhite, 18, LcMaxF(1.f, S));
    }

    // ---------------------------------------------------------------- actions
    void Go(int s) { screen = s; panelT = 0.f; sel = 0; scroll = 0.f; }

    void Save()
    {
        if (!dirty) return;
        LcApplyItems(items);
        bool ok = LcSaveItems(items);
        Log(std::string("LAUNCHER: settings ") + (ok ? "saved to config.ini" : "could NOT be saved"));
        dirty = false;
    }

    void StartPlay()
    {
        if (exitAction) return;
        Save();
        LcCon("PLAY", "Launching your game...", 0);
        LcCon("MODS", g_cfg.modApi ? "Modding API is ON: mounting the mod packages." : "Modding API is OFF.", g_cfg.modApi ? 1 : 0);
        LcCon("PROC", "Game process starting.", 1);
        exitAction = 1; countdown = false;
    }

    void StartQuit()
    {
        if (exitAction) return;
        Save();
        LcCon("QUIT", "Saving session state...", 2);
        LcCon("QUIT", "Closing launcher...", 3);
        exitAction = 2; countdown = false;
    }

    void StartVerify()
    {
        if (screen != 0) { Go(0); inPanel = false; }
        if (g_lcVerify == 1) return;
        g_lcVerify = 1;
        std::thread(LcVerifyRun).detach();
    }

    void ToggleModApi()
    {
        for (auto& it : items)
            if (std::string(it.key) == "modApi") { it.cur = 1 - it.cur; dirty = true; LcApplyItems(items); break; }
        Save();
    }

    void ToggleMod(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(mods.size())) return;
        LcMod m = mods[idx];
        if (m.core) { sfx.Play(0.6f); return; }
        std::wstring root = std::wstring(kLcGameDir) + L"\\moddingapi\\mods\\";
        std::wstring to = m.on ? m.folder + L"_off" : m.folder.substr(0, m.folder.size() - 4);
        bool ok = LcRename(root + m.folder, root + to);
        LcCon("MODS", m.title + (ok ? (m.on ? " turned off." : " turned on.") : " could not be renamed: is the game folder writable?"), ok ? (m.on ? 2 : 1) : 3);
        Log("LAUNCHER: mod " + m.name + (ok ? (m.on ? " disabled" : " enabled") : " toggle failed"));
        mods = LcScanMods();
        for (size_t i = 0; i < mods.size(); ++i) if (mods[i].name == m.name) sel = 1 + static_cast<int>(i);
    }

    void Activate(int what)
    {
        sfx.Play(1.25f);
        if (what == 0) StartPlay();
        else if (what == 1) StartVerify();
        else if (what == 2) { mods = LcScanMods(); apiFiles = LcModApiFiles(); Go(2); inPanel = true; }
        else if (what == 3) { Go(1); inPanel = true; }
        else StartQuit();
    }

    void LeavePanel()
    {
        Save();
        inPanel = false;
        Go(0);
        sfx.Play(0.8f);
    }

    int RowCount() const { return screen == 1 ? static_cast<int>(items.size()) : 1 + static_cast<int>(mods.size()); }   // selectable rows

    void Cycle(int dir)
    {
        if (screen == 1)
        {
            if (sel < 0 || sel >= static_cast<int>(items.size())) return;
            auto& it = items[sel];
            int n = static_cast<int>(it.opts.size());
            it.cur = (it.cur + dir + n) % n;
            dirty = true;
            LcApplyItems(items);
            sfx.Play(dir > 0 ? 1.1f : 0.95f);
        }
        else if (sel == 0) { ToggleModApi(); sfx.Play(1.1f); }
    }

    void OpenPick()
    {
        if (screen != 1 || sel < 0 || sel >= static_cast<int>(items.size())) return;
        pickIdx = items[sel].cur; pick = true; sfx.Play(1.25f);
    }

    void PickKey(int k)
    {
        auto& it = items[sel];
        int n = static_cast<int>(it.opts.size());
        if (k == LK_UP) { pickIdx = (pickIdx + n - 1) % n; sfx.Play(1.f); }
        else if (k == LK_DOWN) { pickIdx = (pickIdx + 1) % n; sfx.Play(1.f); }
        else if (k == LK_A) { it.cur = pickIdx; dirty = true; LcApplyItems(items); pick = false; sfx.Play(1.25f); }
        else if (k == LK_B) { pick = false; sfx.Play(0.8f); }
    }

    void OnKey(int k)
    {
        if (exitAction) return;
        if (countdown)
        {
            countdown = false;
            if (!restartRun) LcCon("CMD", "Auto-start cancelled. Waiting for command...", 0);
        }
        if (pick) { if (screen == 1 && sel >= 0 && sel < static_cast<int>(items.size())) PickKey(k); else pick = false; return; }
        if (!inPanel)
        {
            if (k == LK_UP) { nav = (nav + 4) % 5; sfx.Play(1.f); }
            else if (k == LK_DOWN) { nav = (nav + 1) % 5; sfx.Play(1.f); }
            else if (k == LK_A) Activate(nav);
            else if (k == LK_MENU) { sfx.Play(1.25f); StartPlay(); }
            else if (k == LK_B && screen != 0) { Go(0); sfx.Play(0.8f); }
            return;
        }
        int n = RowCount();
        int nm = static_cast<int>(mods.size());
        if (k == LK_UP) { sel = (sel + n - 1) % n; sfx.Play(1.f); }
        else if (k == LK_DOWN) { sel = (sel + 1) % n; sfx.Play(1.f); }
        else if (k == LK_LEFT) Cycle(-1);
        else if (k == LK_RIGHT) Cycle(+1);
        else if (k == LK_B) LeavePanel();
        else if (k == LK_X && screen == 1)
        {
            for (auto& it : items) it.cur = it.def;
            dirty = true; LcApplyItems(items); sfx.Play(0.7f);
        }
        else if (k == LK_A)
        {
            if (screen == 1) { if (items[sel].opts.size() > 2) OpenPick(); else Cycle(+1); }
            else if (sel == 0) { ToggleModApi(); sfx.Play(1.2f); }
            else if (sel <= nm) { sfx.Play(1.25f); ToggleMod(sel - 1); }
        }
    }

    // ---------------------------------------------------------------- per frame
    void Frame(float dtIn)
    {
        dt = LcClampF(dtIn, 0.f, 0.1f);
        t += dt; g_lcClockNow = t;
        panelT = LcMinF(1.f, panelT + dt / 0.22f);
        pickT = pick ? LcMinF(1.f, pickT + dt / 0.16f) : LcMaxF(0.f, pickT - dt / 0.16f);
        fadeIn = LcMaxF(0.f, fadeIn - dt / 0.4f);
        if (exitAction) { fadeOut = LcMinF(1.f, fadeOut + dt / 0.3f); if (fadeOut >= 1.f) done = true; }
        if (countdown && !exitAction) { cdLeft -= dt; if (cdLeft <= 0.f) { countdown = false; StartPlay(); } }
    }

    // ---------------------------------------------------------------- drawing
    void DrawPill(int i)
    {
        static const char* titles[5] = { "PLAY", "VERIFY", "MODS", "SETTINGS", "QUIT" };
        static const char* shorts[5] = { "Launch game", "Check files", "Modding API & mods", "Game & launcher", "Exit" };
        float S = L.S, fs = L.fs;
        float x = L.pillX, y = L.pillY(i), w = L.pillW, h = L.pillH, r = L.pillR;
        bool on = (nav == i), quit = (i == 4);
        LcRRect(cv, x, y, w, h, r, kThWhite, on ? 11 : 6);
        uint32_t edge = on ? kThSel : (quit ? kThRose : kThWhite);
        LcRRect(cv, x, y, w, h, r, edge, on ? 255 : (quit ? 36 : 23), LcMaxF(1.f, S) * (on ? 1.5f : 1.f));
        if (!on) LcFill(cv, static_cast<int>(x + r), static_cast<int>(y + 1), static_cast<int>(x + w - r), static_cast<int>(y + 1) + 1, kThWhite, 9);
        float cy = y + h * 0.5f;
        LcIcon(cv, i, x + 12.f * S + 7.f * S, cy, 14.f * S, quit ? kThRose : (on ? kThText : kThIcon), 255);
        float tx = x + 12.f * S + 14.f * S + 11.f * S;
        float trk = 0.9f * fs;
        std::string title = titles[i];
        LcTxt(cv, UF_TITLE, tx, cy, quit ? kThRose : kThText, 255, title, fs, trk);
        std::string sh = shorts[i];
        uint32_t scol = quit ? 0x98747A : kThMuted;
        if (i == 0 && countdown && !exitAction) { sh = "Starting in " + std::to_string(static_cast<int>(std::ceil(cdLeft))) + "s"; scol = kThWarn; }
        else if (i == 1 && g_lcVerify == 1) { sh = "Checking..."; scol = kThWarn; }
        float sx = tx + UiWidth(UF_TITLE, title, fs, trk) + 11.f * S;
        float room = x + w - 8.f * S - sx;
        if (room > 40.f * S) LcTxt(cv, UF_SMALL, sx, cy, scol, 255, UiFit(UF_SMALL, sh, room, fs), fs);
    }

    void DrawHeader()
    {
        float S = L.S, fs = L.fs;
        const char* title = screen == 0 ? "CONSOLE" : (screen == 1 ? "SETTINGS" : "MODS");
        float tx = L.pX + 18.f * S, cy = L.pY + L.hdrH * 0.5f;
        LcTxt(cv, UF_MONO_S, tx, cy, kThMuted, 255, title, fs, 1.0f * fs);
        std::string pill = "READY"; uint32_t pc = 0xAEB6BF;
        if (screen == 0)
        {
            int v = g_lcVerify;
            if (exitAction) { pill = "CLOSING"; pc = kThErr; }
            else if (countdown) { pill = "AUTO-START " + std::to_string(static_cast<int>(std::ceil(cdLeft))); pc = kThWarn; }
            else if (v == 1) { pill = "VERIFYING"; pc = kThWarn; }
            else if (v == 2) { pill = "VERIFIED"; pc = kThOk; }
            else if (v == 3) { pill = "PROBLEMS"; pc = kThErr; }
        }
        else if (screen == 1) { pill = dirty ? "CHANGED" : "AUTO-SAVED"; pc = dirty ? kThWarn : kThOk; }
        else pill = std::to_string(mods.size()) + " INSTALLED";
        float px = tx + UiWidth(UF_MONO_S, title, fs, 1.0f * fs) + 14.f * S;
        float pw = UiWidth(UF_BADGE, pill, fs, 0.6f * fs) + 16.f * S, ph = 19.f * S;
        float py = L.pY + (L.hdrH - ph) * 0.5f;
        LcRRect(cv, px, py, pw, ph, 5.f * S, kThWhite, 14);
        LcTxt(cv, UF_BADGE, px + 8.f * S, py + ph * 0.5f, pc, 255, pill, fs, 0.6f * fs);
    }

    void DrawHint(std::string const& s)
    {
        LcTxt(cv, UF_TINY, L.pX + 24.f * L.S, L.pY + L.pH - 20.f * L.S, 0x5E656D, 255, s, L.fs);
    }

    void DrawConsole(float dx)
    {
        float S = L.S, fs = L.fs;
        float lineH = 17.5f * S;
        float top = L.pY + L.hdrH + 24.f * S, bottom = L.pY + L.pH - 40.f * S;
        int vis = (std::max)(1, static_cast<int>((bottom - top) / lineH));
        std::vector<LcConLine> lines;
        size_t total;
        {
            std::lock_guard<std::mutex> lk(g_lcConMu);
            total = g_lcCon.size();
            size_t from = total > static_cast<size_t>(vis) ? total - vis : 0;
            lines.assign(g_lcCon.begin() + static_cast<std::ptrdiff_t>(from), g_lcCon.end());
        }
        size_t first = total - lines.size();
        float cw = UiWidth(UF_MONO, "M", fs);
        float numR = L.pX + dx + 44.f * S;
        float stampX = L.pX + dx + 58.f * S;
        float srcX = stampX + 11.f * cw;
        float msgX = srcX + 9.f * cw;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            auto const& ln = lines[i];
            float age = static_cast<float>(g_lcClockNow - ln.t);
            int a = static_cast<int>(255 * LcClampF(age / 0.15f, 0.f, 1.f));
            if (a <= 0) continue;
            float cy = top + i * lineH + lineH * 0.5f;
            uint32_t col = ln.kind == 1 ? kThOk : ln.kind == 2 ? kThWarn : ln.kind == 3 ? kThErr : 0xC7CBD0;
            LcTxtR(cv, UF_MONO, numR, cy, 0x4F565E, a, std::to_string(first + i + 1), fs);
            LcTxt(cv, UF_MONO, stampX, cy, 0x646B74, a, ln.stamp, fs);
            if (!ln.src.empty()) LcTxt(cv, UF_MONO_B, srcX, cy, ln.kind ? col : 0xAEB8C2, a, ln.src, fs);
            LcTxt(cv, UF_MONO, msgX, cy, col, a, UiFit(UF_MONO, ln.text, L.pX + L.pW - 24.f * S - msgX, fs), fs);
        }
        DrawHint(inPanel ? "" : "A  Select        Menu  Play        Up / Down  Move");
    }

    // ---- lists (settings and mods)
    void BuildRows(std::vector<LcRow>& rows)
    {
        if (screen == 1)
        {
            int lastGroup = -1;
            for (auto const& it : items)
            {
                int grp = std::string(it.sec) == "screenSetting" ? 0 : (std::string(it.key) == "modApi" ? 2 : 1);
                if (grp != lastGroup)
                {
                    LcRow h; h.kind = 1; h.selectable = false; h.name = grp == 0 ? "GRAPHICS" : (grp == 1 ? "PERFORMANCE" : "MODS");
                    rows.push_back(h); lastGroup = grp;
                }
                LcRow r;
                r.name = LcSentence(it.name);
                r.desc = LcSentence(it.desc);
                r.value = LcSentence(it.opts[it.cur].first);
                r.cycle = true;
                r.valCol = (r.value == "Off") ? kThMuted : kThText;
                if (it.opts.size() == 2 && it.opts[0].first == "OFF" && it.opts[1].first == "ON") { r.sw = it.cur == 1 ? 1 : 0; r.value.clear(); }
                rows.push_back(r);
            }
            return;
        }
        LcRow a; a.name = "Modding API"; a.value = g_cfg.modApi ? "On" : "Off"; a.cycle = true; a.valCol = g_cfg.modApi ? kThOk : kThMuted;
        a.sw = g_cfg.modApi ? 1 : 0; a.value.clear();
        a.desc = std::string("Loads the NS4 Modding API for the next game start. API files in the game folder: ") + (apiFiles ? "found." : "not found.");
        rows.push_back(a);
        LcRow h1; h1.kind = 1; h1.selectable = false; h1.name = "MODS DETECTED (" + std::to_string(mods.size()) + ")";
        rows.push_back(h1);
        if (mods.empty())
        {
            LcRow e; e.kind = 0; e.selectable = false; e.name = "No mod folders in moddingapi\\mods."; e.valCol = kThMuted; rows.push_back(e);
        }
        for (size_t i = 0; i < mods.size(); ++i)
        {
            LcMod const& m = mods[i];
            LcRow r; r.kind = 2; r.last = false;
            r.name = m.title;
            r.desc = m.core ? (m.desc.empty() ? "Base game patches. Always on." : m.desc) : m.desc;
            if (m.cpk) r.desc += std::string(r.desc.empty() ? "" : "  ") + kDot + "  CPK " + LcSize(m.cpk);
            r.value = m.core ? "Core" : (m.on ? "On" : "Off");
            r.valCol = m.core ? kThMuted : (m.on ? kThOk : kThMuted);
            if (!m.core) { r.sw = m.on ? 1 : 0; r.value.clear(); }
            rows.push_back(r);
        }
        rows.back().last = true;
    }

    // iOS-style switch: green with ON on the left and the knob on the right, or grey with the knob on the left and OFF on the right
    void DrawSwitch(float right, float cy, bool on)
    {
        float S = L.S, w = 56.f * S, h = 24.f * S, x = right - w, y = cy - h * 0.5f, k = h - 4.f * S;
        LcRRect(cv, x, y, w, h, h * 0.5f, on ? 0x30D158 : 0x39393D, 255);
        float kx = on ? x + w - 2.f * S - k : x + 2.f * S;
        LcDisc(cv, kx + k * 0.5f, cy, k * 0.5f, 0xFFFFFF, 255);
        const char* t = on ? "ON" : "OFF";
        float region = w - k - 10.f * S, tf = L.fs * 0.8f;
        while (tf > 6.f && UiWidth(UF_TINY, t, tf) > region) tf -= 0.5f;
        float tw = UiWidth(UF_TINY, t, tf);
        float tx = on ? x + 4.f * S + (region - tw) * 0.5f + 3.f * S : x + k + 4.f * S + (region - tw) * 0.5f + 3.f * S;
        LcTxt(cv, UF_TINY, tx, cy, on ? 0x000000 : 0xFFFFFF, 255, t, tf);
    }

    // list popup for settings with many values, like a menu card: title, "choose an option", then one row per value
    void DrawPicker()
    {
        if (screen != 1 || sel < 0 || sel >= static_cast<int>(items.size())) return;
        auto const& it = items[sel];
        float S = L.S, fs = L.fs, e = LcEaseOut(pickT);
        int a = static_cast<int>(255 * e), n = static_cast<int>(it.opts.size());
        float rowH = 34.f * S, headH = 64.f * S;
        float w = LcMinF(380.f * S, L.shW - 80.f * S), h = headH + n * rowH + 8.f * S;
        float x = L.shX + (L.shW - w) * 0.5f, y = L.shY + (L.shH - h) * 0.5f + (1.f - e) * 12.f * S;
        int th = (std::max)(1, static_cast<int>(S));
        LcFill(cv, 0, 0, cv.w, cv.h, 0x000000, static_cast<int>(150 * e));
        LcRRect(cv, x, y, w, h, 18.f * S, 0x1F2124, a);
        LcRRect(cv, x, y, w, h, 18.f * S, 0x4A5058, a, LcMaxF(1.f, S));
        LcTxt(cv, UF_ROW, x + 22.f * S, y + 24.f * S, kThWhite, a, LcSentence(it.name), fs);
        LcTxt(cv, UF_SMALL, x + 22.f * S, y + 46.f * S, kThMuted, a, "Choose an option", fs);
        for (int i = 0; i < n; ++i)
        {
            float ry = y + headH + i * rowH;
            LcFill(cv, static_cast<int>(x + 10.f * S), static_cast<int>(ry), static_cast<int>(x + w - 10.f * S), static_cast<int>(ry) + th, 0xFFFFFF, static_cast<int>(26 * e));
            bool on = (i == pickIdx);
            if (on)
            {
                LcRRect(cv, x + 8.f * S, ry + 3.f * S, w - 16.f * S, rowH - 6.f * S, 9.f * S, kThWhite, static_cast<int>(14 * e));
                LcRRect(cv, x + 8.f * S, ry + 3.f * S, w - 16.f * S, rowH - 6.f * S, 9.f * S, kThSel, a, LcMaxF(1.f, 1.4f * S));
            }
            LcTxt(cv, UF_ROW, x + 24.f * S, ry + rowH * 0.5f, on ? kThWhite : 0xD6D9DE, a, LcSentence(it.opts[i].first), fs);
            if (i == it.cur) LcDisc(cv, x + w - 28.f * S, ry + rowH * 0.5f, 4.5f * S, kThOk, a);
        }
    }

    void DrawList(float dx)
    {
        float S = L.S, fs = L.fs;
        std::vector<LcRow> rows;
        BuildRows(rows);
        float rowH = 27.f * S, hdrRow = 30.f * S;
        float top = L.pY + L.hdrH + 10.f * S, bottom = L.pY + L.pH - 42.f * S;
        // positions
        std::vector<float> ys(rows.size()), hs(rows.size());
        float y = 0.f;
        int selRow = -1, k = 0;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            hs[i] = rows[i].kind == 1 ? hdrRow : rowH;
            ys[i] = y; y += hs[i];
            if (rows[i].selectable) { if (k == sel) selRow = static_cast<int>(i); ++k; }
        }
        float total = y, view = bottom - top;
        float want = scroll;
        if (selRow >= 0)
        {
            float rt = ys[selRow] - (selRow > 0 && rows[selRow - 1].kind == 1 ? hs[selRow - 1] : 0.f), rb = ys[selRow] + hs[selRow];
            if (rt < want) want = rt;
            if (rb > want + view) want = rb - view;
        }
        want = LcClampF(want, 0.f, LcMaxF(0.f, total - view));
        scroll += (want - scroll) * (1.f - std::exp(-dt * 16.f));
        int baseA = g_lcA;
        float nameX = L.pX + dx + 44.f * S, valR = L.pX + dx + L.pW - 40.f * S, treeX = L.pX + dx + 36.f * S;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            LcRow const& r = rows[i];
            float ry = top + ys[i] - scroll, rh = hs[i];
            if (ry + rh < top - 1.f || ry > bottom + 1.f) continue;
            float f = LcMinF(LcClampF((ry + rh - top) / rh, 0.f, 1.f), LcClampF((bottom - ry) / rh, 0.f, 1.f));
            if (f <= 0.02f) continue;
            g_lcA = static_cast<int>(baseA * f);
            float cy = ry + rh * 0.5f;
            if (r.kind == 1)
            {
                // group header with a small chevron, like the folders of an explorer panel
                float cx = L.pX + dx + 30.f * S, cyh = cy + 4.f * S;
                LcLine(cv, cx - 3.5f * S, cyh - 1.8f * S, cx, cyh + 1.6f * S, LcMaxF(1.3f, 1.3f * S), kThDim, 255);
                LcLine(cv, cx, cyh + 1.6f * S, cx + 3.5f * S, cyh - 1.8f * S, LcMaxF(1.3f, 1.3f * S), kThDim, 255);
                LcTxt(cv, UF_TINY, cx + 12.f * S, cyh, kThDim, 255, r.name, fs, 1.1f * fs);
                continue;
            }
            bool on = r.selectable && (static_cast<int>(i) == selRow);
            if (on)
            {
                LcRRect(cv, L.pX + dx + 22.f * S, ry, L.pW - 44.f * S, rh - 2.f * S, 8.f * S, kThWhite, 8);
                LcRRect(cv, L.pX + dx + 22.f * S, ry, L.pW - 44.f * S, rh - 2.f * S, 8.f * S, kThSel, 255, LcMaxF(1.f, 1.4f * S));
            }
            float tx = nameX;
            if (r.kind == 2)
            {
                // tree lines: a vertical line from the header, and a short tick to the item
                float lx = treeX, lyTop = ry - (i > 0 && rows[i - 1].kind == 2 ? 0.f : 3.f * S), lyMid = cy;
                LcLine(cv, lx, lyTop, lx, lyMid, LcMaxF(1.f, S * 0.9f), 0x3A4047, 255);
                if (!r.last) LcLine(cv, lx, lyMid, lx, ry + rh, LcMaxF(1.f, S * 0.9f), 0x3A4047, 255);
                LcLine(cv, lx, lyMid, lx + 11.f * S, lyMid, LcMaxF(1.f, S * 0.9f), 0x3A4047, 255);
                tx = treeX + 22.f * S;
            }
            uint32_t ncol = r.selectable ? (on ? kThWhite : 0xD6D9DE) : kThMuted;
            LcTxt(cv, UF_ROW, tx, cy - 1.f * S, ncol, 255, r.name, fs);
            // value on the right (with arrows when it can be changed)
            std::string val = r.value;
            float vx = valR;
            if (r.sw >= 0) { DrawSwitch(vx, cy - 1.f * S, r.sw == 1); vx -= 56.f * S + 6.f * S; }
            else if (!val.empty())
            {
                if (on && r.cycle)
                {
                    LcTxtR(cv, UF_ROW, vx, cy - 1.f * S, kThMuted, 255, "\xE2\x86\x92", fs);
                    vx -= UiWidth(UF_ROW, "\xE2\x86\x92", fs) + 8.f * S;
                    LcTxtR(cv, UF_ROW, vx, cy - 1.f * S, r.valCol, 255, val, fs);
                    LcTxtR(cv, UF_ROW, vx - UiWidth(UF_ROW, val, fs) - 8.f * S, cy - 1.f * S, kThMuted, 255, "\xE2\x86\x90", fs);
                    vx -= UiWidth(UF_ROW, val, fs) + 8.f * S + UiWidth(UF_ROW, "\xE2\x86\x90", fs);
                }
                else { LcTxtR(cv, UF_ROW, vx, cy - 1.f * S, r.valCol, 255, val, fs); vx -= UiWidth(UF_ROW, val, fs); }
            }
            // the explanation: smaller and grey, right after the name (the same look as the main menu buttons)
            float dxs = tx + UiWidth(UF_ROW, r.name, fs) + 16.f * S;
            float room = vx - 28.f * S - dxs;
            if (!r.desc.empty() && room > 60.f * S) LcTxt(cv, UF_SMALL, dxs, cy - 1.f * S, kThMuted, 255, UiFit(UF_SMALL, r.desc, room, fs), fs);
        }
        g_lcA = baseA;
        if (pick) DrawHint("Up / Down  Choose        A  Confirm        B  Cancel");
        else if (screen == 1) DrawHint("Up / Down  Select        A  Switch or choose        X  Defaults        B  Back and save");
        else DrawHint("Up / Down  Select        A  Turn on / off or open        B  Back");
    }

    void Draw()
    {
        std::copy(bg.pix.begin(), bg.pix.end(), cv.pix.begin());
        g_lcA = 255;
        for (int i = 0; i < 5; ++i) DrawPill(i);
        DrawHeader();
        float pe = LcEaseOut(panelT);
        g_lcA = static_cast<int>(255 * pe);
        float dx = (1.f - pe) * 24.f * L.S;
        if (screen == 0) DrawConsole(dx); else DrawList(dx);
        g_lcA = 255;
        if (pickT > 0.f) DrawPicker();
        int ov = static_cast<int>(255 * LcMaxF(fadeIn, fadeOut));
        if (ov > 0) LcFill(cv, 0, 0, cv.w, cv.h, 0x000000, ov);
    }
};

// ------------------------------------------------------------------ the screen itself (runs on the window thread before the game starts)
#ifndef LC_TEST
// buttons, plus the left stick as four extra "direction" bits
static uint32_t InputKeyboardPadBits();      // input.h
static uint32_t LcPadButtons()
{
    uint32_t b = InputKeyboardPadBits();
    try
    {
        for (auto const& p : winrt::Windows::Gaming::Input::Gamepad::Gamepads())
        {
            auto r = p.GetCurrentReading();
            b |= static_cast<uint32_t>(r.Buttons);
            if (r.LeftThumbstickY > 0.6) b |= 1u << 20;
            if (r.LeftThumbstickY < -0.6) b |= 1u << 21;
            if (r.LeftThumbstickX < -0.6) b |= 1u << 22;
            if (r.LeftThumbstickX > 0.6) b |= 1u << 23;
        }
    }
    catch (...) {}
    return b;
}

// pump() handles window messages and returns true when the window was closed. isRestart() says whether this run is an automatic restart.
template <class Pump, class Restart>
static LcResult RunLauncher(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain1* sc, Pump pump, Restart isRestart)
{
    using winrt::Windows::Gaming::Input::GamepadButtons;
    if (!dev || !ctx || !sc) { Log("LAUNCHER: no D3D device, menu skipped"); return LC_PLAY; }
    DXGI_SWAP_CHAIN_DESC1 sd{};
    if (FAILED(sc->GetDesc1(&sd)) || sd.Width < 640 || sd.Height < 360) { Log("LAUNCHER: swapchain size unusable, menu skipped"); return LC_PLAY; }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = sd.Width; td.Height = sd.Height; td.MipLevels = 1; td.ArraySize = 1; td.Format = sd.Format; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) { Log("LAUNCHER: could not create the menu texture, menu skipped"); return LC_PLAY; }
    g_lcRgba = (sd.Format == DXGI_FORMAT_R8G8B8A8_UNORM || sd.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);

    const uint32_t kA = static_cast<uint32_t>(GamepadButtons::A), kB = static_cast<uint32_t>(GamepadButtons::B), kX = static_cast<uint32_t>(GamepadButtons::X),
                   kMenu = static_cast<uint32_t>(GamepadButtons::Menu),
                   kUp = static_cast<uint32_t>(GamepadButtons::DPadUp) | (1u << 20), kDown = static_cast<uint32_t>(GamepadButtons::DPadDown) | (1u << 21),
                   kLeft = static_cast<uint32_t>(GamepadButtons::DPadLeft) | (1u << 22), kRight = static_cast<uint32_t>(GamepadButtons::DPadRight) | (1u << 23);
    const uint32_t dirMask[4] = { kUp, kDown, kLeft, kRight };

    LcMenu* m = new LcMenu();                      // about 16 MB of pictures: keep it off the stack
    bool restartSeen = isRestart();
    m->Init(static_cast<int>(sd.Width), static_cast<int>(sd.Height), restartSeen);
    Log(std::string("LAUNCHER: menu shown (") + std::to_string(sd.Width) + "x" + std::to_string(sd.Height) + (g_lcRgba ? ", RGBA" : ", BGRA") + (restartSeen ? ", automatic restart" : "") + ")");

    uint32_t prev = LcPadButtons();
    float holdT[4] = { 0, 0, 0, 0 }, repT[4] = { 0, 0, 0, 0 };
    LARGE_INTEGER freq{}, last{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&last);
    std::vector<uint32_t> swapBuf;
    if (g_lcRgba) swapBuf.resize(m->cv.pix.size());
    LcResult result = LC_PLAY;
    while (!m->done)
    {
        if (pump()) { result = LC_QUIT; m->Save(); break; }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        float dt = static_cast<float>(static_cast<double>(now.QuadPart - last.QuadPart) / static_cast<double>(freq.QuadPart));
        last = now;
        if (!restartSeen && isRestart())        // the launch arguments can arrive a moment after the window opens
        {
            restartSeen = true; m->restartRun = true;
            if (m->countdown && m->cdLeft > 0.9f) m->cdLeft = 0.9f;
        }
        uint32_t cur = LcPadButtons(), pressed = cur & ~prev;
        prev = cur;
        if (pressed) m->OnKey(99);              // any button stops the automatic start
        for (int i = 0; i < 4; ++i)
        {
            bool down = (cur & dirMask[i]) != 0;
            if (!down) { holdT[i] = 0.f; repT[i] = 0.f; continue; }
            if (pressed & dirMask[i]) { m->OnKey(i); holdT[i] = 0.f; repT[i] = 0.f; continue; }
            holdT[i] += dt;
            if (holdT[i] > 0.38f)
            {
                repT[i] += dt;
                while (repT[i] >= 0.085f) { repT[i] -= 0.085f; m->OnKey(i); }
            }
        }
        if (pressed & kA) m->OnKey(LK_A);
        if (pressed & kB) m->OnKey(LK_B);
        if (pressed & kX) m->OnKey(LK_X);
        if (pressed & kMenu) m->OnKey(LK_MENU);

        m->Frame(dt);
        m->Draw();
        const uint32_t* src = m->cv.pix.data();
        if (g_lcRgba)
        {
            for (size_t i = 0; i < swapBuf.size(); ++i) { uint32_t p = m->cv.pix[i]; swapBuf[i] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16); }
            src = swapBuf.data();
        }
        ctx->UpdateSubresource(tex, 0, nullptr, src, static_cast<UINT>(m->cv.w) * 4, 0);
        ID3D11Texture2D* back = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))) && back)
        {
            ctx->CopyResource(back, tex);
            back->Release();
        }
        sc->Present(1, 0);
    }
    if (m->done) result = (m->exitAction == 2) ? LC_QUIT : LC_PLAY;
    m->Save();
    m->sfx.Shutdown();                              // the game opens its own audio engine
    delete m;
    tex->Release();
    Log(result == LC_QUIT ? "LAUNCHER: menu closed, quit" : "LAUNCHER: menu closed, starting the game");
    return result;
}
#endif
