// OpenStorm4 host.
// Tests on the real Xbox:
//  1) load a DLL from the package, executable memory, our PE loader on testexe.exe
//  2) NEW loader features: DLL support, dependency loading, import by ordinal,
//     exception tables (RtlAddFunctionTable), TLS emulation, TLS callbacks
//  3) loads the real VC++ 2013 runtime (msvcr120/msvcp120) from the package,
//     runs DllMain, calls some CRT functions, and tests an exception thrown
//     through CRT frames
//  4) if D:\DevelopmentFiles\Storm4\NSUNS4.exe exists: MAPS the real game exe
//     (relocations, imports, exception table, TLS) WITHOUT running it
//  5) storage probe + space usage scan
// Screen color:
//   BLACK  = DLL + exec memory + PE loader OK (it used to be green)
//   CYAN   = DLL + exec memory OK, PE loader test failed
//   YELLOW = DLL loaded, exec memory blocked
//   RED    = DLL failed to load
// Logs: LocalState\current.log (this run) and previous.log (the run before), each with a plain-words summary on top (Device Portal -> File Explorer)
#include <unknwn.h>
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <intrin.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <chrono>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.UI.Core.h>

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::Core;
using namespace winrt::Windows::UI::Core;

// ---------------------------------------------------------------- logging
// Two files in LocalState: current.log (this run) and previous.log (the run before it).
// Both start with the same fixed-size SUMMARY block in plain words (status, result, settings, problems, key events),
// followed by the technical lines. At every start current.log becomes previous.log and the older previous.log is deleted.
// If the run that is being replaced did not end cleanly, its summary is corrected first, so previous.log is as accurate as current.log.
static std::mutex g_logMutex;
static const size_t kLogMaxContent = 3500;      // the summary block is padded to a multiple of 256 bytes; it is rewritten in place while its size stays the same
static const char kLogRule[] = "------------ DETAILS (technical log, newest at the bottom) ------------\r\n";

struct RunSummary
{
    std::string started, updated, status = "RUNNING", game = "not checked yet", gameFolder, settings, modapi, dlc, endNote;
    int drives = 0;
    ULONGLONG t0 = 0;
    int restart = 0, pads = -1, autoFixed = 0, fpsNow = 0, fpsMin = 0, fpsSamples = 0, memPeak = 0;
    double fpsSum = 0;
    bool gameStarted = false, gameRunning = false, stuck = false, gameExited = false, errors = false;
    std::deque<std::string> events, problems;
};
static RunSummary g_sum;
static std::wstring g_logPath, g_prevPath;
static bool g_logInit = false, g_sumDirty = false;
static ULONGLONG g_lastFlush = 0;
static size_t g_hdrLen = 0;      // size of the summary block that is at the start of current.log right now

static std::string LogClock()
{
    SYSTEMTIME t; GetLocalTime(&t);
    char b[40];
    snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

static std::string LogRel(ULONGLONG ms)
{
    ULONGLONG sec = ms / 1000; char b[32];
    if (sec >= 3600) snprintf(b, sizeof b, "%llu:%02llu:%02llu", sec / 3600, (sec / 60) % 60, sec % 60);
    else snprintf(b, sizeof b, "%02llu:%02llu", sec / 60, sec % 60);
    return b;
}

static std::string LogCut(std::string s, size_t n)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t a = s.find_first_not_of(' ');
    if (a != std::string::npos && a > 0) s = s.substr(a);
    if (s.size() > n) s = s.substr(0, n - 3) + "...";
    return s;
}

static void SumEvent(std::string const& t)
{
    std::string e = "[" + LogRel(GetTickCount64() - g_sum.t0) + "] " + LogCut(t, 80);
    if (!g_sum.events.empty() && g_sum.events.back().substr(g_sum.events.back().find(']')) == e.substr(e.find(']'))) return;
    g_sum.events.push_back(e);
    if (g_sum.events.size() > 10) g_sum.events.pop_front();
    g_sumDirty = true;
}

static void SumProblem(std::string const& t)
{
    std::string p = LogCut(t, 84);
    for (auto const& x : g_sum.problems) if (x.size() > 8 && x.substr(8) == p) return;
    g_sum.problems.push_back("[" + LogRel(GetTickCount64() - g_sum.t0) + "] " + p);
    if (g_sum.problems.size() > 6) g_sum.problems.erase(g_sum.problems.begin() + 4);     // keep the first four (usually the cause) and the newest ones
    g_sumDirty = true;
}

static std::string SumResult()
{
    auto& s = g_sum;
    if (!s.endNote.empty()) return s.endNote;
    if (s.status.compare(0, 6, "CLOSED") == 0) return s.errors ? "Run ended normally (errors were logged, see Problems)" : "Run ended normally";
    if (s.stuck && !s.gameRunning) return "Loading got stuck - the app restarts itself";
    if (s.gameRunning) return s.errors ? "Game is running (errors were logged, see Problems)" : "Game is running fine";
    if (s.gameExited) return "The game closed";
    if (s.gameStarted) return "Game is loading...";
    return "In the launcher menu";
}

static std::string SumPad(std::string const& content)
{
    size_t rule = sizeof(kLogRule) - 1;
    size_t total = (content.size() + rule + 2 + 255) / 256 * 256;
    return content + std::string(total - content.size() - rule - 2, ' ') + "\r\n" + kLogRule;
}

static std::string SumBuild()
{
    auto& s = g_sum;
    std::string o = "OPENSTORM4 RUN SUMMARY\r\n";
    auto L = [&](const char* k, std::string const& v)
    {
        if (v.empty()) return;
        std::string key = std::string(k) + ":";
        while (key.size() < 13) key += ' ';
        o += key + LogCut(v, 88) + "\r\n";
    };
    L("Status", s.status);
    L("Result", SumResult());
    L("Started", s.started);
    L("Last update", s.updated + "  (run time " + LogRel(GetTickCount64() - s.t0) + ")");
    if (s.restart > 0) L("Restart", "this run is automatic restart " + std::to_string(s.restart));
    L("Game", s.game);
    L("Game folder", s.gameFolder);
    L("USB drives", std::to_string(s.drives) + " reported by the console");
    L("Settings", s.settings);
    L("Mods", s.modapi);
    L("DLC", s.dlc);
    if (s.pads >= 0) L("Controllers", std::to_string(s.pads) + " connected, keyboard ready");
    if (s.fpsSamples > 0)
        L("Performance", "now " + std::to_string(s.fpsNow) + " fps, average " + std::to_string(static_cast<int>(s.fpsSum / s.fpsSamples + 0.5)) +
                         ", lowest " + std::to_string(s.fpsMin) + ", peak memory " + std::to_string(s.memPeak) + " MB");
    if (s.autoFixed > 0) L("Auto-fixed", std::to_string(s.autoFixed) + " known game crash(es) skipped automatically");
    o += "\r\nPROBLEMS (" + std::to_string(s.problems.size()) + "):\r\n";
    if (s.problems.empty()) o += "  none\r\n";
    for (auto const& p : s.problems) o += "  " + p + "\r\n";
    o += "\r\nEVENTS:\r\n";
    for (auto const& e : s.events) o += "  " + e + "\r\n";
    if (o.size() > kLogMaxContent) o.resize(kLogMaxContent);
    return SumPad(o);
}

static void SumFlush()      // g_logMutex held
{
    if (g_logPath.empty()) return;
    g_sum.updated = LogClock();
    std::string h = SumBuild();
    try
    {
        if (h.size() == g_hdrLen)
        {
            std::fstream f(g_logPath, std::ios::in | std::ios::out | std::ios::binary);
            if (f) { f.seekp(0); f.write(h.data(), static_cast<std::streamsize>(h.size())); }
        }
        else        // the block changed size class: rewrite the file once (rare)
        {
            std::string all;
            { std::ifstream in(g_logPath, std::ios::binary); all.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
            std::string rest = all.size() > g_hdrLen ? all.substr(g_hdrLen) : std::string();
            std::ofstream out(g_logPath, std::ios::binary | std::ios::trunc);
            out.write(h.data(), static_cast<std::streamsize>(h.size()));
            out.write(rest.data(), static_cast<std::streamsize>(rest.size()));
            g_hdrLen = h.size();
        }
    }
    catch (...) {}
    g_sumDirty = false;
    g_lastFlush = GetTickCount64();
}

// Corrects the summary of the run that is about to become previous.log when that run never wrote a clean ending.
static void SumFinalizeOld(std::wstring const& path)
{
    try
    {
        std::string all;
        { std::ifstream f(path, std::ios::binary); if (!f) return; all.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()); }
        size_t ruleAt = all.find("------------ DETAILS");
        if (ruleAt == std::string::npos || ruleAt > 8192) return;
        size_t oldLen = all.find("\r\n", ruleAt);
        if (oldLen == std::string::npos) return;
        oldLen += 2;
        std::string h = all.substr(0, oldLen);
        auto lineOf = [&](const char* key, size_t& b, size_t& e)
        {
            size_t p = h.find(std::string("\r\n") + key);
            if (p == std::string::npos) return false;
            b = p + 2; e = h.find("\r\n", b);
            return e != std::string::npos;
        };
        size_t sb, se, rb, re, ub, ue;
        if (!lineOf("Status:", sb, se) || !lineOf("Result:", rb, re) || !lineOf("Last update:", ub, ue)) return;
        std::string status = h.substr(sb + 13, se - sb - 13), last = h.substr(ub + 13, ue - ub - 13);
        size_t sp = last.find("  (");
        if (sp != std::string::npos) last = last.substr(0, sp);
        std::string newStatus, newResult;
        if (status.compare(0, 7, "RUNNING") == 0)
        {
            bool err = h.find("] Error 0x") != std::string::npos;
            newStatus = "ENDED UNEXPECTEDLY - crash, or the console closed the app (last sign of life " + last + ")";
            newResult = err ? "Most likely a CRASH: errors were logged right before it stopped (see Problems)"
                            : "Stopped without a normal exit: crash, out of memory, or closed by the console";
        }
        else if (status.compare(0, 10, "RESTARTING") == 0)
        {
            newStatus = "CLOSED by the watchdog: loading was stuck, the app restarted itself (" + last + ")";
            newResult = "Loading got stuck (known issue) - automatic restart";
        }
        else if (status.compare(0, 9, "SUSPENDED") == 0)
        {
            newStatus = "CLOSED by the console after you left the app (last sign of life " + last + ")";
            newResult = "Run ended: the app was left in the background and the console closed it";
        }
        else return;
        auto line = [](const char* label, std::string const& v) { std::string k = label; while (k.size() < 13) k += ' '; return k + LogCut(v, 120); };
        h.replace(rb, re - rb, line("Result:", newResult));      // the later line first so the earlier positions stay valid
        lineOf("Status:", sb, se);
        h.replace(sb, se - sb, line("Status:", newStatus));
        size_t rule = h.rfind("------------ DETAILS");
        if (rule < 4) return;
        size_t contentEnd = h.find_last_not_of(' ', rule - 3) + 1;       // before the padding line
        std::string nh = SumPad(h.substr(0, contentEnd));
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(nh.data(), static_cast<std::streamsize>(nh.size()));
        out.write(all.data() + oldLen, static_cast<std::streamsize>(all.size() - oldLen));
    }
    catch (...) {}
}

static void LogEnsure()     // g_logMutex held
{
    if (g_logInit) return;
    g_logInit = true;
    try
    {
        std::wstring dir = std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path().c_str());
        g_logPath = dir + L"\\current.log";
        g_prevPath = dir + L"\\previous.log";
        std::error_code ec;
        if (std::filesystem::exists(g_logPath, ec))
        {
            SumFinalizeOld(g_logPath);
            std::filesystem::remove(g_prevPath, ec);
            std::filesystem::rename(g_logPath, g_prevPath, ec);
            if (ec) std::filesystem::remove(g_logPath, ec);
        }
        g_sum.t0 = GetTickCount64();
        g_sum.started = LogClock();
        g_sum.updated = g_sum.started;
        std::string h = SumBuild();
        std::ofstream f(g_logPath, std::ios::binary | std::ios::trunc);
        f.write(h.data(), static_cast<std::streamsize>(h.size()));
        g_hdrLen = h.size();
        g_lastFlush = GetTickCount64();
    }
    catch (...) { g_logPath.clear(); }
}

// Turns one technical log line into summary facts. Returns true when something worth writing at once happened.
static bool SumFeed(std::string const& l)
{
    auto& s = g_sum;
    bool imp = false;
    auto has = [&](const char* p) { return l.compare(0, strlen(p), p) == 0; };
    auto ctn = [&](const char* p) { return l.find(p) != std::string::npos; };
    auto ev = [&](std::string const& t) { SumEvent(t); imp = true; };
    auto prob = [&](std::string const& t) { SumProblem(t); imp = true; };
    auto rest = [&](const char* p) { return l.substr(strlen(p)); };

    if (has("GAME: NSUNS4.exe not found")) { s.game = "NSUNS4.exe NOT FOUND (put the Storm4 folder in D:\\DevelopmentFiles or in the root of a USB drive)"; prob("Game file NSUNS4.exe was not found"); }
    else if (has("GAME: drive reported by the console")) { ++s.drives; g_sumDirty = true; }
    else if (has("GAME: game folder ")) { s.gameFolder = rest("GAME: game folder "); g_sumDirty = true; }
    else if (has("GAME: read exe, ")) { s.game = "NSUNS4.exe found (" + std::to_string(_atoi64(l.c_str() + 16) / 1000000) + " MB)"; g_sumDirty = true; }
    else if (has("GAME: mapping FAILED")) prob("The game executable could not be loaded");
    else if (has("GAME: entry point running")) { s.gameStarted = true; ev("Game started"); }
    else if (has("GAME: entry point returned")) { s.gameExited = true; s.gameRunning = false; ev("Game finished by itself"); }
    else if (has("GAME called ExitProcess")) { s.gameExited = true; s.gameRunning = false; ev("Game asked to quit"); }
    else if (has("GAME: thread finished")) ev("Game thread ended");
    else if (has("HOST: released the host's own D3D11")) ev("Game took over the screen");
    else if (has("WATCHDOG: this run is automatic restart")) { s.restart = atoi(rest("WATCHDOG: this run is automatic restart ").c_str()); ev("This run is automatic restart " + std::to_string(s.restart)); }
    else if (has("WATCHDOG: loading is stuck")) { s.stuck = true; s.status = "RESTARTING (loading was stuck, the app restarts itself)"; prob("Loading got stuck (known issue): the app restarted itself"); }
    else if (has("WATCHDOG: stuck again")) prob("Stuck again after the automatic restarts: close and open the app by hand");
    else if (has("LAUNCHER: quit chosen")) { s.status = "CLOSED (Exit chosen in the menu)"; ev("Exit chosen in the menu"); }
    else if (has("LAUNCHER: modding api ")) { s.modapi = "Modding API " + rest("LAUNCHER: modding api "); g_sumDirty = true; }
    else if (has("LAUNCHER: host settings ")) { s.settings = rest("LAUNCHER: host settings "); g_sumDirty = true; }
    else if (has("LAUNCHER: mod ")) ev(rest("LAUNCHER: mod "));
    else if (has("INPUT: controllers at start: ")) { s.pads = atoi(rest("INPUT: controllers at start: ").c_str()); g_sumDirty = true; }
    else if (has("INPUT: controller connected, now ")) { s.pads = atoi(rest("INPUT: controller connected, now ").c_str()); ev("Controller connected (" + std::to_string(s.pads) + " now)"); }
    else if (has("INPUT: controller removed, now ")) { s.pads = atoi(rest("INPUT: controller removed, now ").c_str()); ev("Controller removed (" + std::to_string(s.pads) + " now)"); }
    else if (has("STEAM: DLC is switched off")) { s.dlc = "switched off in the settings"; g_sumDirty = true; }
    else if (has("STEAM: GetDLCCount -> ")) { s.dlc = rest("STEAM: GetDLCCount -> ") + " DLC items reported to the game"; g_sumDirty = true; }
    else if (has("PATCH: skipped the null-pointer crash")) { ++s.autoFixed; g_sumDirty = true; }
    else if (has("VEH: first-chance "))
    {
        s.errors = true;
        std::string code = rest("VEH: first-chance "), at;
        size_t sp = code.find(' ');
        size_t a = code.find(" at ");
        if (a != std::string::npos) { at = code.substr(a + 4); size_t t = at.find(" thread"); if (t != std::string::npos) at = at.substr(0, t); }
        if (sp != std::string::npos) code = code.substr(0, sp);
        prob("Error " + code + (at.empty() ? std::string() : " at " + at));
    }
    else if (has("MODAPI:") && (ctn("could not") || ctn("missing"))) prob(rest("MODAPI: "));
    else if (!has(" ") && (ctn("FAILED") || ctn(" failed"))) prob(l);
    return imp;
}

static void Log(std::string const& line)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    try
    {
        LogEnsure();
        if (g_logPath.empty()) return;
        bool imp = SumFeed(line);
        std::string o = "[" + LogRel(GetTickCount64() - g_sum.t0) + "] ";
        for (char c : line) { if (c == '\n') o += "\r\n"; else o += c; }
        o += "\r\n";
        {
            std::ofstream f(g_logPath, std::ios::binary | std::ios::app);
            f.write(o.data(), static_cast<std::streamsize>(o.size()));
        }
        if (g_sumDirty && (imp || GetTickCount64() - g_lastFlush >= 2000)) SumFlush();
    }
    catch (...) {}
}

// Called by the 5-second summary thread: fps / memory statistics, and a refresh of "Last update".
static void SumStats(int fps, int memMiB)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    LogEnsure();
    auto& s = g_sum;
    if (fps > 0 && !s.gameExited)
    {
        s.gameRunning = true; s.fpsNow = fps; s.fpsSum += fps; ++s.fpsSamples;
        if (s.fpsMin == 0 || fps < s.fpsMin) s.fpsMin = fps;
    }
    if (memMiB > s.memPeak) s.memPeak = memMiB;
    SumFlush();
}

static void SumSetStatus(const char* status, const char* event)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    LogEnsure();
    g_sum.status = status;
    SumEvent(event);
    SumFlush();
}

static std::string Narrow(std::wstring const& w)
{
    return winrt::to_string(std::wstring_view(w));
}

static std::string Lower(std::string s)
{
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

static std::wstring g_packageDir;

static void InitPaths()
{
    try
    {
        g_packageDir = std::wstring(winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path().c_str());
    }
    catch (...) {}
}

// ---------------------------------------------------------------- basic tests
static bool TestModule()
{
    HMODULE m = LoadPackagedLibrary(L"testmod.dll", 0);
    if (!m)
    {
        DWORD e = GetLastError();
        Log("LoadPackagedLibrary FAILED, error " + std::to_string(e));
        return false;
    }
    using Fn = int(__cdecl*)();
    auto fn = reinterpret_cast<Fn>(GetProcAddress(m, "TestEntry"));
    if (!fn)
    {
        Log("GetProcAddress(TestEntry) FAILED");
        return false;
    }
    int r = fn();
    Log("TestEntry returned " + std::to_string(r));
    return r == 42;
}

static bool TestExecutableMemory()
{
    void* p = VirtualAllocFromApp(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p)
    {
        Log("VirtualAllocFromApp FAILED, error " + std::to_string(GetLastError()));
        return false;
    }
    *reinterpret_cast<unsigned char*>(p) = 0xC3; // x64 'ret'
    ULONG old = 0;
    if (!VirtualProtectFromApp(p, 4096, PAGE_EXECUTE_READWRITE, &old))
    {
        Log("VirtualProtectFromApp(EXECUTE_READWRITE) FAILED, error " + std::to_string(GetLastError()));
        return false;
    }
    reinterpret_cast<void(*)()>(p)();
    Log("Executed code from allocated memory OK");
    return true;
}

static bool ReadAll(std::wstring const& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    auto n = f.tellg();
    out.resize(static_cast<size_t>(n));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(out.data()), n);
    return static_cast<bool>(f);
}

// ---------------------------------------------------------------- where the game files are
// First D:\DevelopmentFiles\Storm4. If NSUNS4.exe is not there: a folder named Storm4 (or DevelopmentFiles\Storm4) in the root of a USB / other drive.
// When the game is on another drive, config.ini lives in the app's LocalState and the save files in D:\DevelopmentFiles\OpenStorm4Data (always writable).
static std::wstring g_gameDir = L"D:\\DevelopmentFiles\\Storm4", g_gameExe = L"D:\\DevelopmentFiles\\Storm4\\NSUNS4.exe", g_cfgPath = L"D:\\DevelopmentFiles\\Storm4\\config.ini";
static bool g_gameOnInternal = true;
static int g_extDrives = 0;                      // drives the console reports as removable (USB)
static std::once_flag g_gameDirOnce;

static std::wstring LowerW(std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; }

static std::vector<std::wstring> RemovableRoots()
{
    std::vector<std::wstring> r;
    std::thread t([&r]
    {
        try
        {
            winrt::init_apartment();
            auto folders = winrt::Windows::Storage::KnownFolders::RemovableDevices().GetFoldersAsync().get();
            for (auto const& f : folders) { std::wstring p(f.Path().c_str()); if (!p.empty()) r.push_back(p); }
        }
        catch (...) {}
    });
    t.join();
    return r;
}

static void ResolveGameDir()
{
    struct Cand { std::wstring dir; const char* kind; };
    std::vector<Cand> cand;
    // 1) a path written by hand in LocalState\\force_game_dir.txt (first line), 2) a test folder that pretends to be a USB drive, 3) normal internal storage
    try
    {
        std::ifstream fi(std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path().c_str()) + L"\\force_game_dir.txt");
        std::string line;
        if (fi && std::getline(fi, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
            std::wstring w(line.begin(), line.end());
            while (!w.empty() && w.back() == L'\\') w.pop_back();
            if (!w.empty()) cand.push_back({ w, "folder set in force_game_dir.txt" });
        }
    }
    catch (...) {}
    cand.push_back({ L"D:\\DevelopmentFiles\\UsbTest\\Storm4", "test folder, pretends to be a USB drive" });
    cand.push_back({ L"D:\\DevelopmentFiles\\Storm4", "internal storage" });
    auto addRoot = [&](std::wstring r, const char* kind)
    {
        if (r.empty()) return;
        if (r.back() != L'\\') r += L'\\';
        for (auto const& c : cand) if (LowerW(c.dir) == LowerW(r + L"Storm4")) return;
        cand.push_back({ r + L"Storm4", kind });
        cand.push_back({ r + L"DevelopmentFiles\\Storm4", kind });
    };
    auto roots = RemovableRoots();
    g_extDrives = static_cast<int>(roots.size());
    for (auto const& r : roots) { addRoot(r, "USB / external drive"); Log("GAME: drive reported by the console: " + Narrow(r)); }
    for (wchar_t c = L'E'; c <= L'Z'; ++c) addRoot(std::wstring(1, c) + L":\\", "other drive");
    Log("GAME: external drives reported by the console: " + std::to_string(roots.size()));
    std::wstring chosen; const char* kind = ""; std::string looked;
    for (auto const& c : cand)
    {
        std::error_code ec;
        bool ok = std::filesystem::exists(c.dir + L"\\NSUNS4.exe", ec);
        looked += (looked.empty() ? "" : " | ") + Narrow(c.dir) + (ok ? " = FOUND" : ec ? " = error " + std::to_string(ec.value()) : " = no");
        if (ok) { chosen = c.dir; kind = c.kind; break; }
        if (ec && ec.value() != 2 && ec.value() != 3 && ec.value() != 21 && ec.value() != 15)
            Log("GAME: could not look in " + Narrow(c.dir) + " (error " + std::to_string(ec.value()) + (ec.value() == 5 ? ", access denied" : "") + ")");
    }
    if (!chosen.empty()) g_gameDir = chosen;
    g_gameExe = g_gameDir + L"\\NSUNS4.exe";
    g_gameOnInternal = LowerW(g_gameDir) == L"d:\\developmentfiles\\storm4";       // any other place counts as external: settings stay in the app, saves go to OpenStorm4Data
    Log("GAME: places checked: " + looked);
    g_cfgPath = g_gameDir + L"\\config.ini";
    if (!g_gameOnInternal)
    {
        try { g_cfgPath = std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path().c_str()) + L"\\config.ini"; } catch (...) {}
    }
    Log("GAME: game folder " + Narrow(g_gameDir) + (chosen.empty() ? " (NSUNS4.exe not found anywhere, using the default)" : std::string(" (") + kind + ")"));
}

static void GameDirInit() { std::call_once(g_gameDirOnce, ResolveGameDir); }
static std::wstring const& GameDirW() { GameDirInit(); return g_gameDir; }
static std::wstring const& GameExeW() { GameDirInit(); return g_gameExe; }
static std::wstring const& CfgPathW() { GameDirInit(); return g_cfgPath; }
static std::wstring GameFile(const wchar_t* rel) { return GameDirW() + L"\\" + rel; }
static std::wstring SaveRootW() { GameDirInit(); return g_gameOnInternal ? g_gameDir + L"\\save" : std::wstring(L"D:\\DevelopmentFiles\\OpenStorm4Data\\save"); }
#define kGameDir (GameDirW().c_str())
#define kGameExe (GameExeW().c_str())
#define kLcGameDir (GameDirW().c_str())
#define kLcIni (CfgPathW().c_str())


// ---------------------------------------------------------------- system DLL access
// Finds a system DLL on the Xbox (with a few name substitutions).
static HMODULE TryLoadSystemDll(std::string const& dll, std::string& usedName)
{
    std::vector<std::string> candidates{ dll };
    std::string lower = Lower(dll);
    if (lower == "xinput9_1_0.dll") candidates.push_back("xinput1_4.dll");
    if (lower == "msvcp140.dll") candidates.push_back("msvcp140_app.dll");            // Visual C++ 2015-2022 runtime, UWP flavour (same exports)
    if (lower == "vcruntime140.dll") candidates.push_back("vcruntime140_app.dll");
    if (lower == "vcruntime140_1.dll") candidates.push_back("vcruntime140_1_app.dll");
    for (auto const& c : candidates)
    {
        std::wstring w(c.begin(), c.end());
        HMODULE m = GetModuleHandleW(w.c_str());
        if (!m) m = LoadLibraryExW(w.c_str(), nullptr, 0x00000800); // LOAD_LIBRARY_SEARCH_SYSTEM32
        if (m) { usedName = c; return m; }
    }
    return nullptr;
}

// ---------------------------------------------------------------- PE loader (v2)
struct Module
{
    std::string name;            // lowercase file name
    uint8_t* base = nullptr;
    size_t size = 0;
    bool isDll = false;
    DWORD entryRva = 0;
    int missingImports = 0;
    int pdataCount = 0;
    bool pdataRegistered = false;
    bool hasTls = false;
    DWORD tlsIndex = 0;
    uint8_t* tlsStart = nullptr;
    size_t tlsRawSize = 0;
    size_t tlsTotalSize = 0;
    std::vector<ULONGLONG> tlsCallbacks;
};

static std::vector<Module*> g_modules;
static std::vector<Module*> g_tlsModules;
static HMODULE g_holder = nullptr;          // tlsholder.dll (Windows manages its TLS blocks)
static DWORD g_holderIndex = 0;             // OS-assigned TLS index of the holder
static size_t g_holderSize = 0;             // holder template size

static IMAGE_NT_HEADERS64* NtOf(Module* m)
{
    return reinterpret_cast<IMAGE_NT_HEADERS64*>(m->base + reinterpret_cast<IMAGE_DOS_HEADER*>(m->base)->e_lfanew);
}

static Module* FindModule(std::string const& lowerName)
{
    for (auto m : g_modules) if (m->name == lowerName) return m;
    return nullptr;
}

static Module* FindModuleByBase(void* h)
{
    for (auto m : g_modules) if (m->base == h) return m;
    return nullptr;
}

static void* ResolveImport(std::string dll, const char* name, DWORD ordinal);
static Module* LoadBundled(std::string const& lowerName);
static Module* LoadDllAtPath(std::wstring const& path);      // maps a DLL from a full path with our own loader (mod plugins)

static void* ModuleExport(Module* m, const char* name, DWORD ordinal)
{
    auto nt = NtOf(m);
    auto const& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd.Size) return nullptr;
    auto ex = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(m->base + dd.VirtualAddress);
    DWORD idx = 0xFFFFFFFF;
    if (name)
    {
        auto names = reinterpret_cast<DWORD*>(m->base + ex->AddressOfNames);
        auto ords = reinterpret_cast<WORD*>(m->base + ex->AddressOfNameOrdinals);
        for (DWORD i = 0; i < ex->NumberOfNames; ++i)
        {
            if (strcmp(reinterpret_cast<const char*>(m->base + names[i]), name) == 0) { idx = ords[i]; break; }
        }
    }
    else
    {
        idx = ordinal - ex->Base;
    }
    if (idx >= ex->NumberOfFunctions) return nullptr;
    auto funcs = reinterpret_cast<DWORD*>(m->base + ex->AddressOfFunctions);
    DWORD rva = funcs[idx];
    if (!rva) return nullptr;
    if (rva >= dd.VirtualAddress && rva < dd.VirtualAddress + dd.Size)
    {
        // forwarded export: "DLL.Function" or "DLL.#ordinal"
        const char* fwd = reinterpret_cast<const char*>(m->base + rva);
        const char* dot = strchr(fwd, '.');
        if (!dot) return nullptr;
        std::string dll = Lower(std::string(fwd, static_cast<size_t>(dot - fwd))) + ".dll";
        const char* fn = dot + 1;
        if (*fn == '#') return ResolveImport(dll, nullptr, static_cast<DWORD>(atoi(fn + 1)));
        return ResolveImport(dll, fn, 0);
    }
    return m->base + rva;
}

static bool SafeCopy(void* dst, const void* src, size_t n)
{
    __try { memcpy(dst, src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- TLS via holder DLL ---------------------------------------------------
// MSVC x64 reads thread-local data as: TEB.ThreadLocalStoragePointer[tls_index] + offset.
// tlsholder.dll has a 64 KiB static TLS template. Windows allocates a block for it in every
// thread (and frees it). We overwrite the template with the game's TLS bytes and give the
// game the holder's index, so the game's block IS the holder's block.
static thread_local bool t_tlsReady = false;

static uint8_t* CurrentHolderBlock()
{
    if (!g_holder) return nullptr;
    __try
    {
        auto arr = reinterpret_cast<uint8_t**>(__readgsqword(0x58)); // TEB.ThreadLocalStoragePointer
        return arr ? arr[g_holderIndex] : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// Threads that existed before the template was overwritten still hold the old template: refresh once.
static void InitTlsForCurrentThread()
{
    if (g_tlsModules.empty() || t_tlsReady) return;
    t_tlsReady = true;
    uint8_t* blk = CurrentHolderBlock();
    if (!blk) { Log("TLS: no holder block for this thread"); return; }
    Module* m = g_tlsModules[0];
    memcpy(blk, m->tlsStart, m->tlsRawSize);
    if (g_holderSize > m->tlsRawSize) memset(blk + m->tlsRawSize, 0, g_holderSize - m->tlsRawSize);
}

static void RestoreTlsForCurrentThread() {}   // nothing to restore: the TEB is never touched now

static void SetupModuleTls(Module* m)
{
    auto nt = NtOf(m);
    auto const& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (!dd.Size) return;
    if (!g_tlsModules.empty()) { Log("TLS: second TLS module is not supported: " + m->name); return; }
    auto tls = reinterpret_cast<IMAGE_TLS_DIRECTORY64*>(m->base + dd.VirtualAddress);
    size_t raw = static_cast<size_t>(tls->EndAddressOfRawData - tls->StartAddressOfRawData);
    size_t total = raw + tls->SizeOfZeroFill;

    g_holder = LoadPackagedLibrary(L"tlsholder.dll", 0);
    if (!g_holder) { Log("TLS: LoadPackagedLibrary(tlsholder.dll) FAILED, error " + std::to_string(GetLastError())); return; }
    auto hb = reinterpret_cast<uint8_t*>(g_holder);
    auto hnt = reinterpret_cast<IMAGE_NT_HEADERS64*>(hb + reinterpret_cast<IMAGE_DOS_HEADER*>(hb)->e_lfanew);
    auto const& hd = hnt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (!hd.Size) { Log("TLS: holder has no TLS directory"); g_holder = nullptr; return; }
    auto ht = reinterpret_cast<IMAGE_TLS_DIRECTORY64*>(hb + hd.VirtualAddress);
    auto templ = reinterpret_cast<uint8_t*>(ht->StartAddressOfRawData);
    g_holderSize = static_cast<size_t>(ht->EndAddressOfRawData - ht->StartAddressOfRawData);
    g_holderIndex = *reinterpret_cast<DWORD*>(ht->AddressOfIndex);
    Log("TLS: holder loaded, index " + std::to_string(g_holderIndex) + ", template " + std::to_string(g_holderSize) +
        " bytes, game needs " + std::to_string(total));
    if (total > g_holderSize) { Log("TLS: game TLS is bigger than the holder template"); g_holder = nullptr; return; }

    auto pg = reinterpret_cast<ULONG_PTR>(templ) & ~static_cast<ULONG_PTR>(0xFFF);
    SIZE_T span = ((reinterpret_cast<ULONG_PTR>(templ) + g_holderSize + 0xFFF) & ~static_cast<ULONG_PTR>(0xFFF)) - pg;
    ULONG old = 0;
    if (!VirtualProtectFromApp(reinterpret_cast<void*>(pg), span, PAGE_READWRITE, &old))
        Log("TLS: VirtualProtectFromApp on the holder template failed, error " + std::to_string(GetLastError()));

    m->hasTls = true;
    m->tlsStart = reinterpret_cast<uint8_t*>(tls->StartAddressOfRawData);
    m->tlsRawSize = raw;
    m->tlsTotalSize = total;
    m->tlsIndex = g_holderIndex;
    SafeCopy(templ, m->tlsStart, raw);
    memset(templ + raw, 0, g_holderSize - raw);
    if (tls->AddressOfIndex) *reinterpret_cast<DWORD*>(tls->AddressOfIndex) = g_holderIndex;
    if (tls->AddressOfCallBacks)
    {
        auto cb = reinterpret_cast<ULONGLONG*>(tls->AddressOfCallBacks);
        while (*cb) m->tlsCallbacks.push_back(*cb++);
    }
    g_tlsModules.push_back(m);
    Log(std::string("TLS: loader thread holder block ") + (CurrentHolderBlock() ? "allocated by Windows" : "NOT allocated"));
}

static DWORD g_guardExc = 0;

// ---- crash diagnostics ---------------------------------------------------
struct FaultInfo
{
    DWORD code = 0;
    ULONG_PTR rip = 0, rsp = 0, rax = 0, rcx = 0, rdx = 0, r8 = 0, r9 = 0, rbx = 0, rdi = 0, rsi = 0;
    ULONG_PTR info0 = 0, info1 = 0, info2 = 0, info3 = 0;
    ULONG_PTR stack[256] = {};
};
static FaultInfo g_fault;

// Runs as an exception filter (stack still intact): record where it crashed.
static int CaptureFault(EXCEPTION_POINTERS* ep)
{
    g_fault = FaultInfo();
    g_fault.code = ep->ExceptionRecord->ExceptionCode;
    g_guardExc = g_fault.code;
    g_fault.rip = reinterpret_cast<ULONG_PTR>(ep->ExceptionRecord->ExceptionAddress);
    if (ep->ExceptionRecord->NumberParameters > 1)
    {
        g_fault.info0 = ep->ExceptionRecord->ExceptionInformation[0];
        g_fault.info1 = ep->ExceptionRecord->ExceptionInformation[1];
    }
    if (ep->ExceptionRecord->NumberParameters > 3)
    {
        g_fault.info2 = ep->ExceptionRecord->ExceptionInformation[2];
        g_fault.info3 = ep->ExceptionRecord->ExceptionInformation[3];
    }
    g_fault.rsp = ep->ContextRecord->Rsp;
    g_fault.rax = ep->ContextRecord->Rax;
    g_fault.rcx = ep->ContextRecord->Rcx;
    g_fault.rdx = ep->ContextRecord->Rdx;
    g_fault.r8 = ep->ContextRecord->R8;
    g_fault.r9 = ep->ContextRecord->R9;
    g_fault.rbx = ep->ContextRecord->Rbx;
    g_fault.rdi = ep->ContextRecord->Rdi;
    g_fault.rsi = ep->ContextRecord->Rsi;
    SafeCopy(g_fault.stack, reinterpret_cast<void*>(g_fault.rsp), sizeof(g_fault.stack));
    return EXCEPTION_EXECUTE_HANDLER;
}

static std::string Hex(ULONG_PTR v)
{
    char b[32];
    snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

// "msvcr120.dll+0x1234" if the address is inside one of our mapped images.
static PVOID NTAPI ShimRtlPcToFileHeader(PVOID pc, PVOID* base);

// Names ANY module (ours or a system DLL): "KERNELBASE.dll+0x1234".
static std::string DescribeAny(ULONG_PTR addr);

static std::string Describe(ULONG_PTR addr, bool onlyOurs)
{
    for (auto m : g_modules)
    {
        ULONG_PTR b = reinterpret_cast<ULONG_PTR>(m->base);
        if (addr >= b && addr < b + m->size) return m->name + "+" + Hex(addr - b);
    }
    return onlyOurs ? std::string() : Hex(addr);
}

static std::string DescribeAny(ULONG_PTR addr)
{
    std::string d = Describe(addr, true);
    if (!d.empty()) return d;
    PVOID base = nullptr;
    if (!ShimRtlPcToFileHeader(reinterpret_cast<PVOID>(addr), &base) || !base) return std::string();
    wchar_t name[260] = {};
    using GetModFn = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);
    static GetModFn getMod = nullptr;
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        if (k) getMod = reinterpret_cast<GetModFn>(GetProcAddress(k, "GetModuleFileNameW"));
    }
    DWORD n = getMod ? getMod(reinterpret_cast<HMODULE>(base), name, 260) : 0;
    std::string nm = n ? Narrow(std::wstring(name)) : std::string("?");
    auto s = nm.find_last_of("\\/");
    if (s != std::string::npos) nm = nm.substr(s + 1);
    return nm + "+" + Hex(addr - reinterpret_cast<ULONG_PTR>(base));
}

// C++ exception (0xE06D7363): what() text and the thrown type name, read defensively.
static const char* SafeWhat(void* obj)
{
    __try
    {
        auto vt = *reinterpret_cast<void***>(obj);
        return reinterpret_cast<const char*(*)(void*)>(vt[1])(obj);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static bool SafeThrowTypeName(ULONG_PTR ti, ULONG_PTR base, char* out, size_t cap)
{
    __try
    {
        auto p = reinterpret_cast<const uint32_t*>(ti);
        auto arr = reinterpret_cast<const uint32_t*>(base + p[3]);
        auto ct = reinterpret_cast<const uint32_t*>(base + arr[1]);
        auto td = reinterpret_cast<const char*>(base + ct[1]) + 16;
        size_t i = 0;
        for (; i + 1 < cap && td[i]; ++i) out[i] = td[i];
        out[i] = 0;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void LogFault(std::string const& where)
{
    std::string what;
    if (g_fault.code == 0xC0000005)
        what = std::string(g_fault.info0 == 0 ? " (read of " : g_fault.info0 == 1 ? " (write to " : " (execute at ") + Hex(g_fault.info1) + ")";
    std::string ripName = DescribeAny(g_fault.rip);
    if (ripName.empty()) ripName = Hex(g_fault.rip);
    Log("FAULT in " + where + ": code " + Hex(g_fault.code) + " at " + ripName + what);
    if (g_fault.code == 0xE06D7363)
    {
        char tn[160] = {};
        bool okType = SafeThrowTypeName(g_fault.info2, g_fault.info3, tn, sizeof tn);
        const char* w = g_fault.info1 ? SafeWhat(reinterpret_cast<void*>(g_fault.info1)) : nullptr;
        Log(std::string("  C++ exception type: ") + (okType ? tn : "(unreadable)") + "  what(): " + (w ? w : "(none)"));
    }
    Log("  rax=" + Hex(g_fault.rax) + " rcx=" + Hex(g_fault.rcx) + " rdx=" + Hex(g_fault.rdx) + " r8=" + Hex(g_fault.r8) + " r9=" + Hex(g_fault.r9));
    Log("  rbx=" + Hex(g_fault.rbx) + " rdi=" + Hex(g_fault.rdi) + " rsi=" + Hex(g_fault.rsi) + " rsp=" + Hex(g_fault.rsp));
    std::string chain;
    int n = 0;
    for (auto v : g_fault.stack)
    {
        if (n >= 16) break;
        std::string d = DescribeAny(v);
        if (!d.empty()) { chain += "\n    " + d; ++n; }
    }
    Log("  call chain (return addresses found on the stack, any module):" + chain);
}

static int CallGuardedDllMain(void* fn, void* base, DWORD reason)
{
    __try
    {
        return reinterpret_cast<BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID)>(fn)(reinterpret_cast<HINSTANCE>(base), reason, nullptr) ? 1 : 0;
    }
    __except (CaptureFault(GetExceptionInformation()))
    {
        return -1;
    }
}

static int CallGuardedTlsCallback(void* fn, void* base, DWORD reason)
{
    __try
    {
        reinterpret_cast<void(NTAPI*)(PVOID, DWORD, PVOID)>(fn)(base, reason, nullptr);
        return 1;
    }
    __except (CaptureFault(GetExceptionInformation()))
    {
        return -1;
    }
}

static void RunTlsCallbacks(Module* m, DWORD reason)
{
    for (auto cb : m->tlsCallbacks)
    {
        int r = CallGuardedTlsCallback(reinterpret_cast<void*>(cb), m->base, reason);
        if (r < 0) LogFault("TLS callback of " + m->name);
    }
}

// ---- exception tables ----------------------------------------------------
static void RegisterExceptionTable(Module* m)
{
    auto nt = NtOf(m);
    auto const& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dd.Size) return;
    using Fn = BOOLEAN(NTAPI*)(void*, DWORD, DWORD64);
    static Fn fn = nullptr;
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        if (k) fn = reinterpret_cast<Fn>(GetProcAddress(k, "RtlAddFunctionTable"));
        if (!fn)
        {
            HMODULE n = GetModuleHandleW(L"ntdll.dll");
            if (n) fn = reinterpret_cast<Fn>(GetProcAddress(n, "RtlAddFunctionTable"));
        }
    }
    m->pdataCount = static_cast<int>(dd.Size / 12);
    if (!fn) { Log("EXC: RtlAddFunctionTable not found"); return; }
    BOOLEAN ok = fn(m->base + dd.VirtualAddress, static_cast<DWORD>(m->pdataCount), reinterpret_cast<DWORD64>(m->base));
    m->pdataRegistered = ok != 0;
}

// ---- shims: functions we provide instead of the system's -----------------
static int __cdecl ShimAdd(int a, int b) { return a + b; }
static INT_PTR SteamStub() { return 0; }
static INT_PTR MissingImportStub() { Log("!! a missing import was CALLED"); return 0; }

static HMODULE OurModuleHandle(std::string n)
{
    n = Lower(n);
    auto s = n.find_last_of("\\/");
    if (s != std::string::npos) n = n.substr(s + 1);
    if (Module* m = FindModule(n)) return reinterpret_cast<HMODULE>(m->base);
    if (n.find('.') == std::string::npos)
        if (Module* m = FindModule(n + ".dll")) return reinterpret_cast<HMODULE>(m->base);
    if (n == "msvcr120.dll" || n == "msvcp120.dll")
        if (Module* m = LoadBundled(n)) return reinterpret_cast<HMODULE>(m->base);
    return nullptr;
}

static HMODULE WINAPI ShimGetModuleHandleW(LPCWSTR name)
{
    if (!name)
    {
        // The game, not the first executable we ever mapped (that is the little loader test exe): the Modding API patches the game from this base.
        for (auto m : g_modules) if (!m->isDll && m->name == "nsuns4.exe") return reinterpret_cast<HMODULE>(m->base);
        for (auto m : g_modules) if (!m->isDll) return reinterpret_cast<HMODULE>(m->base);
        return GetModuleHandleW(nullptr);
    }
    if (HMODULE h = OurModuleHandle(Narrow(name))) return h;
    return GetModuleHandleW(name);
}

static HMODULE WINAPI ShimGetModuleHandleA(LPCSTR name)
{
    if (!name) return ShimGetModuleHandleW(nullptr);
    if (HMODULE h = OurModuleHandle(name)) return h;
    std::string s(name);
    return GetModuleHandleW(std::wstring(s.begin(), s.end()).c_str());
}

static HMODULE WINAPI ShimLoadLibraryExW(LPCWSTR name, HANDLE, DWORD)
{
    if (!name) return nullptr;
    std::string n = Narrow(name);
    if (HMODULE h = OurModuleHandle(n)) return h;
    std::string low = Lower(n), baseName = low;
    auto sl = baseName.find_last_of("\\/");
    if (sl != std::string::npos) baseName = baseName.substr(sl + 1);
    // The Modding API keeps the original compiler DLL under another name and forwards to it: give it the console's own copy.
    if (baseName == "d3dcompiler_47_o.dll" || baseName == "d3dcompiler_47_og.dll")
    {
        std::string used;
        HMODULE sys = TryLoadSystemDll("d3dcompiler_47.dll", used);
        Log("LoadLibrary: " + n + " -> system d3dcompiler_47.dll " + (sys ? "ok" : "FAILED"));
        if (sys) return sys;
    }
    // A DLL that sits on D: (mod plugins loaded by the Modding API): the system loader cannot load it, so map it ourselves.
    if (baseName.size() > 4 && baseName.compare(baseName.size() - 4, 4, ".dll") == 0)
    {
        std::wstring full = (low.size() > 2 && low[1] == ':') ? std::wstring(name) : GameDirW() + L"\\" + name;
        std::wstring lowFull = full; for (auto& c : lowFull) c = static_cast<wchar_t>(towlower(c));
        if (lowFull.rfind(LowerW(GameDirW()) + L"\\", 0) == 0 && lowFull.find(L"\\moddingapi\\") != std::wstring::npos)      // only the Modding API's plugins
        {
            std::ifstream probe(full, std::ios::binary);
            if (probe)
            {
                probe.close();
                if (Module* mm = LoadDllAtPath(full)) return reinterpret_cast<HMODULE>(mm->base);
                Log("LoadLibrary: " + n + " found on the game drive but could not be mapped");
                return nullptr;
            }
        }
    }
    HMODULE r = LoadLibraryExW(name, nullptr, 0x00000800);
    Log("LoadLibrary: " + n + (r ? " ok" : " FAILED"));
    return r;
}

static HMODULE WINAPI ShimLoadLibraryW(LPCWSTR name) { return ShimLoadLibraryExW(name, nullptr, 0); }

static HMODULE WINAPI ShimLoadLibraryExA(LPCSTR name, HANDLE h, DWORD flags)
{
    if (!name) return nullptr;
    std::string s(name);
    return ShimLoadLibraryExW(std::wstring(s.begin(), s.end()).c_str(), h, flags);
}

static HMODULE WINAPI ShimLoadLibraryA(LPCSTR name) { return ShimLoadLibraryExA(name, nullptr, 0); }

static BOOL WINAPI ShimFreeLibrary(HMODULE) { return TRUE; }

static void* ShimLookup(const char* name);

static FARPROC WINAPI ShimGetProcAddress(HMODULE h, LPCSTR name)
{
    if (!name) return nullptr;
    bool byOrdinal = IS_INTRESOURCE(name);
    if (Module* m = FindModuleByBase(h))
        return reinterpret_cast<FARPROC>(ModuleExport(m, byOrdinal ? nullptr : name, byOrdinal ? static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(name)) : 0));
    if (!byOrdinal)
        if (void* s = ShimLookup(name)) return reinterpret_cast<FARPROC>(s);
    return GetProcAddress(h, name);
}

struct ThreadStart { LPTHREAD_START_ROUTINE fn; LPVOID arg; };

// Runs a game thread function; an exception is logged instead of silently killing the whole app.
static DWORD CallThreadFn(LPTHREAD_START_ROUTINE fn, LPVOID arg, bool* faulted)
{
    __try { return fn(arg); }
    __except (CaptureFault(GetExceptionInformation())) { *faulted = true; return 0xDEAD; }
}

static DWORD WINAPI ThreadTrampoline(LPVOID p)
{
    ThreadStart ts = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    InitTlsForCurrentThread();
    for (auto m : g_tlsModules) RunTlsCallbacks(m, DLL_THREAD_ATTACH);
    bool faulted = false;
    DWORD r = CallThreadFn(ts.fn, ts.arg, &faulted);
    if (faulted) LogFault("game worker thread (started at " + DescribeAny(reinterpret_cast<ULONG_PTR>(ts.fn)) + ")");
    RestoreTlsForCurrentThread();
    return r;
}

static VOID WINAPI ShimExitThread(DWORD code)
{
    RestoreTlsForCurrentThread();
    ExitThread(code);
}

// The CRT asks Windows "which module contains this address?" to find the image base
// for C++ exceptions. Windows does not know our manually mapped images, so we answer.
static PVOID NTAPI ShimRtlPcToFileHeader(PVOID pc, PVOID* base)
{
    ULONG_PTR a = reinterpret_cast<ULONG_PTR>(pc);
    for (auto m : g_modules)
    {
        ULONG_PTR b = reinterpret_cast<ULONG_PTR>(m->base);
        if (a >= b && a < b + m->size) { *base = m->base; return m->base; }
    }
    using Fn = PVOID(NTAPI*)(PVOID, PVOID*);
    static Fn real = nullptr;
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        if (k) real = reinterpret_cast<Fn>(GetProcAddress(k, "RtlPcToFileHeader"));
        if (!real)
        {
            HMODULE n = GetModuleHandleW(L"ntdll.dll");
            if (n) real = reinterpret_cast<Fn>(GetProcAddress(n, "RtlPcToFileHeader"));
        }
    }
    if (real) return real(pc, base);
    *base = nullptr;
    return nullptr;
}

// private copies of every game thread handle (the game closes its own), used by the profiler in overlay.h
static std::vector<HANDLE> g_trackedThreads;
static SRWLOCK g_trackLock = SRWLOCK_INIT;

static HANDLE WINAPI ShimCreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD flags, LPDWORD id)
{
    auto ts = new ThreadStart{ fn, arg };
    Log("THREAD: CreateThread start=" + DescribeAny(reinterpret_cast<ULONG_PTR>(fn)) + " stack=" + std::to_string(stack) + " flags=" + Hex(flags));
    HANDLE h = CreateThread(sa, stack, ThreadTrampoline, ts, flags, id);
    if (!h) delete ts;
    else
    {
        HANDLE d = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS))
        {
            AcquireSRWLockExclusive(&g_trackLock);
            g_trackedThreads.push_back(d);
            ReleaseSRWLockExclusive(&g_trackLock);
        }
    }
    return h;
}

#include "launcher.h"
#include "gameshims.h"
#include "input.h"
#include "overlay.h"

static void* ShimLookup(const char* name)
{
    if (void* g = InputShimLookup(name)) return g;
    if (void* g = GameShimLookup(name)) return g;
    struct Entry { const char* n; void* p; };
    static const Entry table[] = {
        { "ShimAdd", reinterpret_cast<void*>(&ShimAdd) },
        { "GetModuleHandleA", reinterpret_cast<void*>(&ShimGetModuleHandleA) },
        { "GetModuleHandleW", reinterpret_cast<void*>(&ShimGetModuleHandleW) },
        { "GetProcAddress", reinterpret_cast<void*>(&ShimGetProcAddress) },
        { "LoadLibraryA", reinterpret_cast<void*>(&ShimLoadLibraryA) },
        { "LoadLibraryW", reinterpret_cast<void*>(&ShimLoadLibraryW) },
        { "LoadLibraryExA", reinterpret_cast<void*>(&ShimLoadLibraryExA) },
        { "LoadLibraryExW", reinterpret_cast<void*>(&ShimLoadLibraryExW) },
        { "FreeLibrary", reinterpret_cast<void*>(&ShimFreeLibrary) },
        { "CreateThread", reinterpret_cast<void*>(&ShimCreateThread) },
        { "ExitThread", reinterpret_cast<void*>(&ShimExitThread) },
        { "RtlPcToFileHeader", reinterpret_cast<void*>(&ShimRtlPcToFileHeader) },
    };
    for (auto const& e : table) if (strcmp(e.n, name) == 0) return e.p;
    return nullptr;
}

// Resolves one import of a mapped image: our shims first, then our own
// bundled DLLs, then the Xbox's real system DLLs (pass-through).
static void* ResolveImport(std::string dll, const char* name, DWORD ordinal)
{
    dll = Lower(dll);
    if (name)
        if (void* p = ShimLookup(name)) return p;
    if (dll == "steam_api64.dll") return SteamLookup(name);
    if (Module* m = FindModule(dll)) return ModuleExport(m, name, ordinal);
    if (dll == "d3dcompiler_47.dll" && g_cfg.modApi)
    {
        if (LcModApiFiles())
        {
            Module* m = LoadBundled(dll);       // the Modding API's stand-in; it forwards to the real DLL through d3dcompiler_47_o.dll
            if (m) return ModuleExport(m, name, ordinal);
            Log("MODAPI: the Modding API's d3dcompiler_47.dll could not be loaded, using the system one");
        }
        else Log("MODAPI: switched on but its files are missing (d3dcompiler_47.dll + moddingapi folder in the game folder)");
    }
    if (dll == "msvcr120.dll" || dll == "msvcp120.dll")
    {
        Module* m = LoadBundled(dll);
        return m ? ModuleExport(m, name, ordinal) : nullptr;
    }
    std::string used;
    HMODULE sys = nullptr;
    if (dll == "shim.dll")
    {
        sys = GetModuleHandleW(L"ntdll.dll");
        if (sys && name && GetProcAddress(sys, name)) return reinterpret_cast<void*>(GetProcAddress(sys, name));
        sys = GetModuleHandleW(L"kernel32.dll");
    }
    else
    {
        sys = TryLoadSystemDll(dll, used);
    }
    if (!sys) return nullptr;
    return reinterpret_cast<void*>(GetProcAddress(sys, name ? name : MAKEINTRESOURCEA(ordinal)));
}

static Module* MapImage(std::vector<uint8_t> const& f, std::string const& lowerName, bool runInit)
{
    if (f.size() < sizeof(IMAGE_DOS_HEADER)) { Log("PE: file too small"); return nullptr; }
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(f.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) { Log("PE: bad DOS signature"); return nullptr; }
    if (static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > f.size()) { Log("PE: bad e_lfanew"); return nullptr; }
    auto fnt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(f.data() + dos->e_lfanew);
    if (fnt->Signature != IMAGE_NT_SIGNATURE) { Log("PE: bad NT signature"); return nullptr; }
    if (fnt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) { Log("PE: not a 64-bit image"); return nullptr; }

    SIZE_T total = fnt->OptionalHeader.SizeOfImage;
    auto base = static_cast<uint8_t*>(VirtualAllocFromApp(nullptr, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!base) { Log("PE: VirtualAllocFromApp failed, error " + std::to_string(GetLastError())); return nullptr; }

    memcpy(base, f.data(), fnt->OptionalHeader.SizeOfHeaders);
    auto fsec = IMAGE_FIRST_SECTION(fnt);
    for (WORD i = 0; i < fnt->FileHeader.NumberOfSections; ++i, ++fsec)
    {
        if (!fsec->SizeOfRawData) continue;
        if (static_cast<size_t>(fsec->PointerToRawData) + fsec->SizeOfRawData > f.size()) { Log("PE: section outside file"); return nullptr; }
        if (static_cast<size_t>(fsec->VirtualAddress) + fsec->SizeOfRawData > total) { Log("PE: section outside image"); return nullptr; }
        memcpy(base + fsec->VirtualAddress, f.data() + fsec->PointerToRawData, fsec->SizeOfRawData);
    }

    Module* m = new Module();
    m->name = lowerName;
    m->base = base;
    m->size = total;
    m->isDll = (fnt->FileHeader.Characteristics & IMAGE_FILE_DLL) != 0;
    m->entryRva = fnt->OptionalHeader.AddressOfEntryPoint;
    g_modules.push_back(m);
    auto nt = NtOf(m);

    // relocations
    ULONGLONG delta = reinterpret_cast<ULONGLONG>(base) - nt->OptionalHeader.ImageBase;
    auto const& rd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    int relocCount = 0;
    if (delta && rd.Size)
    {
        auto rel = reinterpret_cast<IMAGE_BASE_RELOCATION*>(base + rd.VirtualAddress);
        auto end = reinterpret_cast<uint8_t*>(rel) + rd.Size;
        while (reinterpret_cast<uint8_t*>(rel) < end && rel->SizeOfBlock)
        {
            size_t n = (rel->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
            auto e = reinterpret_cast<WORD*>(rel + 1);
            for (size_t k = 0; k < n; ++k)
            {
                int type = e[k] >> 12;
                int off = e[k] & 0xFFF;
                uint8_t* where = base + rel->VirtualAddress + off;
                if (type == IMAGE_REL_BASED_DIR64) { *reinterpret_cast<ULONGLONG*>(where) += delta; ++relocCount; }
                else if (type == IMAGE_REL_BASED_HIGHLOW) { *reinterpret_cast<DWORD*>(where) += static_cast<DWORD>(delta); ++relocCount; }
                else if (type != IMAGE_REL_BASED_ABSOLUTE) { Log("PE: unsupported reloc type " + std::to_string(type)); return nullptr; }
            }
            rel = reinterpret_cast<IMAGE_BASE_RELOCATION*>(reinterpret_cast<uint8_t*>(rel) + rel->SizeOfBlock);
        }
    }

    // imports
    auto const& id = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int importCount = 0, logged = 0;
    if (id.Size)
    {
        auto d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + id.VirtualAddress);
        for (; d->Name; ++d)
        {
            std::string dllName = reinterpret_cast<const char*>(base + d->Name);
            auto thunkRef = reinterpret_cast<ULONGLONG*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
            auto funcRef = reinterpret_cast<ULONGLONG*>(base + d->FirstThunk);
            for (; *thunkRef; ++thunkRef, ++funcRef)
            {
                void* p = nullptr;
                std::string what;
                if (IMAGE_SNAP_BY_ORDINAL64(*thunkRef))
                {
                    DWORD ord = static_cast<DWORD>(IMAGE_ORDINAL64(*thunkRef));
                    p = ResolveImport(dllName, nullptr, ord);
                    what = dllName + "!#" + std::to_string(ord);
                }
                else
                {
                    auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + static_cast<DWORD>(*thunkRef));
                    const char* fn = reinterpret_cast<const char*>(ibn->Name);
                    p = ResolveImport(dllName, fn, 0);
                    what = dllName + "!" + fn;
                }
                if (!p)
                {
                    ++m->missingImports;
                    if (logged++ < 60) Log("  UNRESOLVED import " + what);
                    p = MakeStub(what, 0);
                }
                *funcRef = reinterpret_cast<ULONGLONG>(p);
                ++importCount;
            }
        }
    }

    RegisterExceptionTable(m);
    SetupModuleTls(m);

    // final page protections
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
    {
        DWORD ch = sec->Characteristics;
        bool x = (ch & IMAGE_SCN_MEM_EXECUTE) != 0;
        bool w = (ch & IMAGE_SCN_MEM_WRITE) != 0;
        DWORD prot = x ? (w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) : (w ? PAGE_READWRITE : PAGE_READONLY);
        // The Modding API changes the game's code while it runs. Pages that were set to read+execute cannot be made writable again here
        // (VirtualProtect failed with error 487 in log 100), so with the API on the game's code stays read+write+execute.
        if (x && !w && !m->isDll && g_cfg.modApi) { prot = PAGE_EXECUTE_READWRITE; Log("PE: " + lowerName + " code section " + std::to_string(i) + " kept writable (Modding API on)"); }
        SIZE_T sz = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        sz = (sz + 0xFFF) & ~static_cast<SIZE_T>(0xFFF);
        ULONG old = 0;
        if (!VirtualProtectFromApp(base + sec->VirtualAddress, sz, prot, &old))
            Log("PE: VirtualProtectFromApp failed for a section, error " + std::to_string(GetLastError()));
    }

    Log("PE: " + lowerName + " mapped (" + std::to_string(total / 1024) + " KiB), relocs " + std::to_string(relocCount) +
        ", imports " + std::to_string(importCount) + ", unresolved " + std::to_string(m->missingImports) +
        ", pdata entries " + std::to_string(m->pdataCount) + (m->pdataRegistered ? " (registered)" : " (NOT registered)") +
        ", tls " + (m->hasTls ? "yes" : "no"));

    if (runInit)
    {
        if (m->isDll && m->missingImports > 0)
        {
            Log("PE: NOT running DllMain of " + lowerName + " because it has unresolved imports");
            g_modules.erase(std::remove(g_modules.begin(), g_modules.end(), m), g_modules.end());
            return nullptr;
        }
        InitTlsForCurrentThread();
        if (m->hasTls) RunTlsCallbacks(m, DLL_PROCESS_ATTACH);
        if (m->isDll && m->entryRva)
        {
            Log("PE: calling DllMain of " + lowerName + " at " + Describe(reinterpret_cast<ULONG_PTR>(base + m->entryRva), false));
            int r = CallGuardedDllMain(base + m->entryRva, base, DLL_PROCESS_ATTACH);
            if (r < 0)
            {
                LogFault("DllMain of " + lowerName);
                g_modules.erase(std::remove(g_modules.begin(), g_modules.end(), m), g_modules.end());
                return nullptr;
            }
            Log("PE: DllMain of " + lowerName + " returned " + std::to_string(r));
            if (r == 0)
            {
                g_modules.erase(std::remove(g_modules.begin(), g_modules.end(), m), g_modules.end());
                return nullptr;
            }
        }
    }
    return m;
}

static std::vector<std::string> g_failedLoads;
static std::vector<Module*> g_deferredInit;     // DLLs that must be initialised only once the game image is fully mapped (the Modding API)

// DllMain / TLS callbacks of a module whose initialisation was postponed.
static bool RunModuleInit(Module* m)
{
    if (m->isDll && m->missingImports > 0) { Log("PE: NOT running DllMain of " + m->name + " because it has unresolved imports"); return false; }
    InitTlsForCurrentThread();
    if (m->hasTls) RunTlsCallbacks(m, DLL_PROCESS_ATTACH);
    if (m->isDll && m->entryRva)
    {
        Log("PE: calling DllMain of " + m->name + " (postponed until the game was mapped) at " + Describe(reinterpret_cast<ULONG_PTR>(m->base + m->entryRva), false));
        int r = CallGuardedDllMain(m->base + m->entryRva, m->base, DLL_PROCESS_ATTACH);
        if (r < 0) { LogFault("DllMain of " + m->name); return false; }
        Log("PE: DllMain of " + m->name + " returned " + std::to_string(r));
        return r != 0;
    }
    return true;
}

static Module* LoadBundled(std::string const& lowerName)
{
    if (Module* m = FindModule(lowerName)) return m;
    if (std::find(g_failedLoads.begin(), g_failedLoads.end(), lowerName) != g_failedLoads.end()) return nullptr;
    std::vector<uint8_t> f;
    std::wstring wname(lowerName.begin(), lowerName.end());
    // 1) next to the game files on D:  2) inside the package
    std::wstring path = GameDirW() + L"\\" + wname;
    if (!ReadAll(path, f))
    {
        path = g_packageDir + L"\\" + wname;
        if (!ReadAll(path, f)) { Log("bundled DLL not found (game folder or package): " + lowerName); return nullptr; }
    }
    Log("loading " + lowerName + " from " + Narrow(path));
    // The Modding API patches the game from a thread it starts in DllMain. On Windows the game image is complete before any DLL runs;
    // here this load happens while the game is still being mapped, so its start is postponed until just before the game's entry point.
    bool defer = (lowerName == "d3dcompiler_47.dll");
    Module* loaded = MapImage(f, lowerName, !defer);
    if (loaded && defer) { g_deferredInit.push_back(loaded); Log("PE: DllMain of " + lowerName + " postponed until the game is mapped"); }
    if (!loaded) g_failedLoads.push_back(lowerName);
    return loaded;
}

static Module* LoadDllAtPath(std::wstring const& path)
{
    std::string full = Lower(Narrow(path)), key = full;
    auto sl = key.find_last_of("\\/");
    if (sl != std::string::npos) key = key.substr(sl + 1);
    if (Module* m = FindModule(key)) return m;
    if (std::find(g_failedLoads.begin(), g_failedLoads.end(), key) != g_failedLoads.end()) return nullptr;
    std::vector<uint8_t> f;
    if (!ReadAll(path, f)) { Log("plugin DLL could not be read: " + Narrow(path)); g_failedLoads.push_back(key); return nullptr; }
    Log("loading plugin DLL " + key + " from " + Narrow(path));
    Module* loaded = MapImage(f, key, true);
    if (!loaded) g_failedLoads.push_back(key);
    return loaded;
}

// ---------------------------------------------------------------- loader tests
static bool TestPE()
{
    try
    {
        std::vector<uint8_t> file;
        if (!ReadAll(g_packageDir + L"\\testexe.exe", file)) { Log("PE: cannot read testexe.exe"); return false; }
        Module* m = MapImage(file, "testexe.exe", false);
        if (!m) return false;
        InitTlsForCurrentThread();
        Log("PE: calling entry point");
        using Fn = int(__cdecl*)();
        int r = reinterpret_cast<Fn>(m->base + m->entryRva)();
        Log("PE: testexe returned " + std::to_string(r));
        return r == 42;
    }
    catch (winrt::hresult_error const& e)
    {
        Log("PE: exception " + winrt::to_string(e.message()));
        return false;
    }
}

static int __cdecl CmpInt(const void* a, const void* b)
{
    return *static_cast<const int*>(a) - *static_cast<const int*>(b);
}

static int __cdecl RaisingCompare(const void*, const void*)
{
    RaiseException(0xE0001234, 0, 0, nullptr);
    return 0;
}

using QsortFn = void(__cdecl*)(void*, size_t, size_t, int(__cdecl*)(const void*, const void*));

static bool ExceptionThroughCrtTest(QsortFn qs)
{
    int arr[3] = { 3, 1, 2 };
    __try
    {
        qs(arr, 3, sizeof(int), RaisingCompare);
        return false;
    }
    __except (g_guardExc = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
        return g_guardExc == 0xE0001234;
    }
}

static void TestCrt()
{
    Log("-- CRT test: load the real VC++ 2013 runtime --");
    Module* r = LoadBundled("msvcr120.dll");
    if (!r) { Log("CRT: msvcr120 FAILED to load"); return; }
    Module* p = LoadBundled("msvcp120.dll");
    Log(std::string("CRT: msvcp120 ") + (p ? "loaded" : "FAILED to load"));

    auto strlenFn = reinterpret_cast<size_t(__cdecl*)(const char*)>(ModuleExport(r, "strlen", 0));
    auto sprintfFn = reinterpret_cast<int(__cdecl*)(char*, const char*, ...)>(ModuleExport(r, "sprintf", 0));
    auto sqrtFn = reinterpret_cast<double(__cdecl*)(double)>(ModuleExport(r, "sqrt", 0));
    auto mallocFn = reinterpret_cast<void*(__cdecl*)(size_t)>(ModuleExport(r, "malloc", 0));
    auto freeFn = reinterpret_cast<void(__cdecl*)(void*)>(ModuleExport(r, "free", 0));
    auto qsortFn = reinterpret_cast<QsortFn>(ModuleExport(r, "qsort", 0));

    if (strlenFn) Log(std::string("CRT: strlen(\"hello world\") = ") + std::to_string(strlenFn("hello world")) + " (expect 11)");
    else Log("CRT: export strlen missing");
    if (sprintfFn)
    {
        char buf[64] = {};
        sprintfFn(buf, "%d-%s", 42, "ok");
        Log(std::string("CRT: sprintf -> ") + buf + " (expect 42-ok)");
    }
    else Log("CRT: export sprintf missing");
    if (sqrtFn) Log("CRT: sqrt(144) = " + std::to_string(sqrtFn(144.0)) + " (expect 12)");
    else Log("CRT: export sqrt missing");
    if (mallocFn && freeFn)
    {
        void* mem = mallocFn(1000);
        if (mem) { memset(mem, 0x7F, 1000); freeFn(mem); Log("CRT: malloc/free OK"); }
        else Log("CRT: malloc returned null");
    }
    if (qsortFn)
    {
        int arr[5] = { 5, 3, 1, 4, 2 };
        qsortFn(arr, 5, sizeof(int), CmpInt);
        Log("CRT: qsort -> " + std::to_string(arr[0]) + std::to_string(arr[1]) + std::to_string(arr[2]) + std::to_string(arr[3]) + std::to_string(arr[4]) + " (expect 12345)");

        using LookupFn = void*(NTAPI*)(DWORD64, DWORD64*, void*);
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        auto lookup = k ? reinterpret_cast<LookupFn>(GetProcAddress(k, "RtlLookupFunctionEntry")) : nullptr;
        if (lookup)
        {
            DWORD64 imgBase = 0;
            void* entry = lookup(reinterpret_cast<DWORD64>(qsortFn), &imgBase, nullptr);
            Log(std::string("CRT: RtlLookupFunctionEntry(qsort) -> ") + (entry ? "found" : "NOT found") +
                ", image base " + (imgBase == reinterpret_cast<DWORD64>(r->base) ? "matches our mapping" : "differs"));
        }

        Log("CRT: now raising an exception through CRT frames (if the log stops here, unwinding failed)");
        bool ok = ExceptionThroughCrtTest(qsortFn);
        Log(std::string("CRT: exception through qsort frames ") + (ok ? "CAUGHT correctly" : "FAILED"));
    }
    else Log("CRT: export qsort missing");
}

static Module* TestGameMap()
{
    Log("-- GAME map test: map NSUNS4.exe without running it --");
    std::vector<uint8_t> f;
    std::wstring path = GameExeW();
    if (!ReadAll(path, f))
    {
        Log("GAME: NSUNS4.exe not found at " + Narrow(path) + " (skipping this test)");
        return nullptr;
    }
    Log("GAME: read exe, " + std::to_string(f.size()) + " bytes");
    Module* g = MapImage(f, "nsuns4.exe", false);
    if (!g) { Log("GAME: mapping FAILED"); return nullptr; }
    if (g->hasTls)
    {
        Log("GAME: TLS raw " + std::to_string(g->tlsRawSize) + " bytes, total " + std::to_string(g->tlsTotalSize) +
            ", callbacks " + std::to_string(g->tlsCallbacks.size()));
        InitTlsForCurrentThread();
        Log(std::string("GAME: TLS block for this thread ") + (CurrentHolderBlock() ? "allocated" : "NOT allocated"));
    }
    using LookupFn = void*(NTAPI*)(DWORD64, DWORD64*, void*);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto lookup = k ? reinterpret_cast<LookupFn>(GetProcAddress(k, "RtlLookupFunctionEntry")) : nullptr;
    if (lookup)
    {
        DWORD64 imgBase = 0;
        void* entry = lookup(reinterpret_cast<DWORD64>(g->base + g->entryRva), &imgBase, nullptr);
        Log(std::string("GAME: unwind entry for the entry point ") + (entry ? "found" : "NOT found"));
    }
    Log("GAME: map test done (nothing was executed)");
    return g;
}

static bool g_entryFaulted = false;

static int CallEntryGuarded(void* entry)
{
    __try
    {
        return reinterpret_cast<int(*)()>(entry)();
    }
    __except (CaptureFault(GetExceptionInformation()))
    {
        g_entryFaulted = true;
        return -1;
    }
}

static DWORD WINAPI GameThreadProc(LPVOID p)
{
    Module* g = static_cast<Module*>(p);
    InitTlsForCurrentThread();
    if (!g_deferredInit.empty())
    {
        for (Module* dm : g_deferredInit)
            if (!RunModuleInit(dm)) { Log("MODAPI: the Modding API could not be started"); g_modules.erase(std::remove(g_modules.begin(), g_modules.end(), dm), g_modules.end()); }
        g_deferredInit.clear();
        Log("MODAPI: giving the Modding API 2 seconds to patch the game before the game starts");
        Sleep(2000);
    }
    Log("GAME: entry point running on its own thread");
    int r = CallEntryGuarded(g->base + g->entryRva);
    if (g_entryFaulted) LogFault("game entry point");
    else Log("GAME: entry point returned " + std::to_string(r));
    RestoreTlsForCurrentThread();
    return 0;
}

// Where is the game's main thread right now? Suspend, copy registers + stack, resume at once (no allocation
// while it is suspended: it might hold the heap lock), then describe the addresses.
static std::string SampleThread(HANDLE h, int idx, bool logIt = true)
{
    ULONG_PTR stk[96] = {};
    ULONG_PTR rip = 0;
    if (SuspendThread(h) != static_cast<DWORD>(-1))
    {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(h, &ctx))
        {
            rip = ctx.Rip;
            if (!SafeCopy(stk, reinterpret_cast<void*>(ctx.Rsp), sizeof(stk))) rip = 0;
        }
        ResumeThread(h);
    }
    if (!rip)
    {
        if (logIt) Log("SAMPLE " + std::to_string(idx) + ": could not read the main thread");
        return std::string();
    }
    std::string chain; int n = 0;
    for (auto v : stk)
    {
        if (n >= 14) break;
        std::string d = DescribeAny(v);
        if (!d.empty()) { chain += "\n    " + d; ++n; }
    }
    std::string text = "rip " + DescribeAny(rip) + " stack:" + chain;
    if (logIt) Log("SAMPLE " + std::to_string(idx) + ": main thread " + text);
    return text;
}

// Called once when the main thread has not moved for several samples: where is EVERY other game thread?
// Identical stacks are grouped ("x37"). A thread that was created suspended and never resumed shows up here too.
static void DumpAllThreads()
{
    std::vector<HANDLE> hs;
    AcquireSRWLockExclusive(&g_trackLock);
    hs = g_trackedThreads;
    ReleaseSRWLockExclusive(&g_trackLock);
    std::vector<std::pair<std::string, int>> groups;
    int dead = 0;
    for (HANDLE t : hs)
    {
        if (WaitForSingleObjectEx(t, 0, FALSE) == WAIT_OBJECT_0) { ++dead; continue; }
        std::string s = SampleThread(t, 0, false);
        if (s.empty()) { ++dead; continue; }
        bool found = false;
        for (auto& g : groups) if (g.first == s) { ++g.second; found = true; break; }
        if (!found) groups.push_back({ s, 1 });
    }
    Log("HANGDUMP: " + std::to_string(hs.size()) + " game threads created, " + std::to_string(dead) + " finished or unreadable, " + std::to_string(groups.size()) + " distinct stacks");
    for (auto& g : groups) Log("HANGDUMP x" + std::to_string(g.second) + ": " + g.first);
}

// ---------------------------------------------------------------- loading watchdog
// Seen in logs 105-118: when loading gets stuck (about 1 launch in 3), the game stops at 116-118 created threads and never moves
// again, while every healthy launch has 400+ threads after 10 s. Closing and opening the app fixes it, so do that automatically.
static int g_restartCount = 0;   // how many automatic restarts led to this run (read from the launch arguments)

static void TryAutoRestart(size_t nThreads)
{
    static bool done = false;
    if (done) return;
    done = true;
    if (g_restartCount >= 4)
    {
        Log("WATCHDOG: stuck again after " + std::to_string(g_restartCount) + " automatic restarts: not restarting any more, close and open the app by hand");
        return;
    }
    Log("WATCHDOG: loading is stuck (" + std::to_string(nThreads) + " game threads, no new thread for 8 s): restarting the app, restart " +
        std::to_string(g_restartCount + 1) + " of 4");
    try
    {
        auto op = CoreApplication::RequestRestartAsync(winrt::hstring(L"restarts=" + std::to_wstring(g_restartCount + 1)));
        auto st = op.wait_for(std::chrono::seconds(10));   // when it works this process is replaced and we never get here
        if (st == winrt::Windows::Foundation::AsyncStatus::Completed)
        {
            int why = static_cast<int>(op.GetResults());
            Log("WATCHDOG: the restart request returned reason " + std::to_string(why) + " (0 restart pending, 1 not in foreground, 2 not enough resources, 3 other)");
        }
        else Log("WATCHDOG: the restart request did not finish within 10 s");
    }
    catch (winrt::hresult_error const& e)
    {
        Log("WATCHDOG: RequestRestartAsync failed with " + Hex(static_cast<ULONG_PTR>(static_cast<unsigned>(static_cast<int32_t>(e.code())))));
    }
    catch (...) { Log("WATCHDOG: RequestRestartAsync threw an exception"); }
}

static void RunGame(Module* g)
{
    std::vector<uint8_t> tmp;
    if (ReadAll(GameFile(L"norun.txt"), tmp)) { Log("GAME: norun.txt found, not running the game"); return; }
    Log("-- GAME run: starting the real entry point --");
    HANDLE h = CreateThread(nullptr, 16u << 20, GameThreadProc, g, 0, nullptr);
    if (!h) { Log("GAME: CreateThread failed, error " + std::to_string(GetLastError())); return; }
    g_gameMainThread = h;
    std::string prevSample; int sameCount = 0; bool dumped = false;
    size_t lastThreads = 0; int stagnant = 0;
    for (int i = 0; i < 30; ++i)
    {
        if (WaitForSingleObjectEx(h, 2000, FALSE) == WAIT_OBJECT_0) { Log("GAME: thread finished"); return; }
        if (i >= 2)
        {
            std::string cur = SampleThread(h, i);
            if (!cur.empty() && cur == prevSample) ++sameCount; else sameCount = 0;
            prevSample = cur;
            size_t nThreads = 0;
            AcquireSRWLockExclusive(&g_trackLock);
            nThreads = g_trackedThreads.size();
            ReleaseSRWLockExclusive(&g_trackLock);
            if (nThreads == lastThreads) ++stagnant; else { stagnant = 0; lastThreads = nThreads; }
            if (i >= 8 && nThreads <= 130 && stagnant >= 4) TryAutoRestart(nThreads);   // healthy launches have 400+ threads by 10 s
            if (sameCount >= 3 && !dumped && i <= 16) { dumped = true; DumpPollers(); DumpAllThreads(); }   // stuck while loading: log every thread once
            else if (dumped && i % 5 == 0 && i <= 30) DumpPollers();                                        // then who keeps polling (10 s windows)
        }
    }
    Log("GAME: thread still running after 60 s (left running)");
}

// ---- Direct3D probes: is the crash in D3D11CreateDevice caused by the thread, our TLS swap, or the game's arguments?
static bool g_probeFault = false;

static int D3DProbeGuarded(void* fn, void** dev)
{
    __try
    {
        using Fn = HRESULT(WINAPI*)(void*, UINT, HMODULE, UINT, const void*, UINT, UINT, void**, void*, void**);
        return static_cast<int>(reinterpret_cast<Fn>(fn)(nullptr, 1 /*HARDWARE*/, nullptr, 0x20 /*BGRA*/, nullptr, 0, 7, dev, nullptr, nullptr));
    }
    __except (CaptureFault(GetExceptionInformation()))
    {
        g_probeFault = true;
        return 0;
    }
}

static void D3DProbe(const char* label)
{
    std::string used;
    HMODULE d = TryLoadSystemDll("d3d11.dll", used);
    void* fn = d ? reinterpret_cast<void*>(GetProcAddress(d, "D3D11CreateDevice")) : nullptr;
    if (!fn) { Log(std::string("D3DPROBE ") + label + ": D3D11CreateDevice not found"); return; }
    void* dev = nullptr;
    g_probeFault = false;
    int hr = D3DProbeGuarded(fn, &dev);
    if (g_probeFault) { Log(std::string("D3DPROBE ") + label + ": CRASHED"); LogFault(label); return; }
    Log(std::string("D3DPROBE ") + label + ": hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))) + (dev ? ", device created" : ", no device"));
    if (dev) reinterpret_cast<ULONG(WINAPI*)(void*)>((*reinterpret_cast<void***>(dev))[2])(dev);
}

static DWORD WINAPI D3DProbeThread(LPVOID)
{
    InitTlsForCurrentThread();
    D3DProbe("C: fresh thread without COM init, same setup as the game thread");
    RestoreTlsForCurrentThread();
    return 0;
}

static void LoaderTests()
{
    Log("== loader tests ==");
    {
        std::error_code ec;
        std::filesystem::create_directories(GameDirW(), ec);   // put NSUNS4.exe here
    }
    D3DProbe("A: this worker thread, before the game is mapped");
    Module* game = TestGameMap();   // before the CRT test so a crash in the exception test cannot hide it
    D3DProbe("B: this worker thread, after the game is mapped (TLS swapped)");
    {
        HANDLE ph = CreateThread(nullptr, 16u << 20, D3DProbeThread, nullptr, 0, nullptr);
        if (ph) WaitForSingleObjectEx(ph, 20000, FALSE);
    }
    TestCrt();
    if (game) RunGame(game);
    Log("== loader tests done ==");
}

// ---------------------------------------------------------------- storage probe
static const unsigned long long MiB = 1024ull * 1024;

// Returns true on success. err gets GetLastError() on failure.
static bool QueryFree(std::wstring const& path, unsigned long long& avail, unsigned long long& total, DWORD& err)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR, PULARGE_INTEGER, PULARGE_INTEGER, PULARGE_INTEGER);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    Fn fn = k ? reinterpret_cast<Fn>(GetProcAddress(k, "GetDiskFreeSpaceExW")) : nullptr;
    if (!fn) { err = 0xFFFFFFFF; return false; }
    ULARGE_INTEGER a{}, t{}, f{};
    if (!fn(path.c_str(), &a, &t, &f)) { err = GetLastError(); return false; }
    avail = a.QuadPart;
    total = t.QuadPart;
    return true;
}

// Logs free space in MiB (not GiB, so small numbers are not rounded to 0).
// Returns free bytes for this app, or ~0 if unknown.
static unsigned long long LogFree(std::wstring const& path)
{
    unsigned long long avail = 0, total = 0;
    DWORD err = 0;
    if (!QueryFree(path, avail, total, err))
    {
        Log("  free space query FAILED, error " + std::to_string(err));
        return ~0ull;
    }
    Log("  free for this app: " + std::to_string(avail / MiB) + " MiB, volume total: " + std::to_string(total / MiB) + " MiB");
    return avail;
}

// Finds every volume the app can see and how big it is.
static void ScanDrives()
{
    Log("Drive scan (free MiB / total MiB):");
    for (wchar_t c = L'A'; c <= L'Z'; ++c)
    {
        std::wstring root = std::wstring(1, static_cast<wchar_t>(c)) + L":\\";
        unsigned long long avail = 0, total = 0;
        DWORD err = 0;
        if (QueryFree(root, avail, total, err))
            Log(std::string("  ") + static_cast<char>(c) + ": " + std::to_string(avail / MiB) + " / " + std::to_string(total / MiB));
        else if (err != 3 && err != 15 && err != 21)
            Log(std::string("  ") + static_cast<char>(c) + ": query error " + std::to_string(err));
    }
}

static void ProbeDir(std::wstring const& dir)
{
    Log("Storage probe: " + Narrow(dir));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) { Log("  create_directories FAILED: " + ec.message()); return; }
    Log("  directory exists/created");
    unsigned long long avail = LogFree(dir);
    if (avail != ~0ull && avail < 64 * MiB)
    {
        Log("  skipping write test: almost no free space here");
        return;
    }
    std::wstring file = dir + L"\\probe.bin";
    Log("  writing 16 MiB...");
    {
        std::ofstream o(file, std::ios::binary);
        if (!o) { Log("  open for write FAILED"); return; }
        std::vector<char> buf(16 * 1024 * 1024, 0x5A);
        o.write(buf.data(), static_cast<std::streamsize>(buf.size()));
        if (!o) { Log("  write FAILED"); return; }
    }
    {
        std::ifstream i(file, std::ios::binary | std::ios::ate);
        Log("  read back size " + std::to_string(static_cast<long long>(i.tellg())));
    }
    std::filesystem::remove(file, ec);
    Log("  probe OK");
}

// ---------------------------------------------------------------- space usage scan
namespace fs = std::filesystem;

struct BigFile { unsigned long long size; std::wstring path; };

static unsigned long long DirSize(fs::path const& dir, std::vector<BigFile>* big, unsigned long long& files)
{
    unsigned long long total = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    if (ec) return 0;
    for (; it != end; it.increment(ec))
    {
        if (ec) break;
        std::error_code e2;
        bool isFile = it->is_regular_file(e2);
        if (e2 || !isFile) continue;
        auto sz = it->file_size(e2);
        if (e2) continue;
        total += sz;
        ++files;
        if (big && sz >= 100 * MiB) big->push_back({ sz, it->path().wstring() });
    }
    return total;
}

// Tries to name the app that owns a package folder.
static std::string GuessAppName(fs::path const& dir)
{
    std::vector<uint8_t> data;
    if (ReadAll((dir / L"AppxManifest.xml").wstring(), data))
    {
        std::string xml(data.begin(), data.end());
        auto a = xml.find("<DisplayName>");
        if (a != std::string::npos)
        {
            a += 13;
            auto b = xml.find("</DisplayName>", a);
            if (b != std::string::npos) return "\"" + xml.substr(a, b - a) + "\"";
        }
    }
    // Package folder names look like Publisher.Name_1.0.0.0_x64__publisherid
    std::string name = Narrow(dir.filename().wstring());
    if (name.find("__") != std::string::npos)
    {
        auto u = name.find('_');
        if (u != std::string::npos && u > 0) return name.substr(0, u);
    }
    return "";
}

static void ReportChildren(fs::path const& dir, int depth, std::vector<BigFile>* big)
{
    std::string indent(static_cast<size_t>(depth) * 2 + 2, ' ');
    std::error_code ec;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::directory_iterator end;
    if (ec) { Log(indent + "cannot list " + Narrow(dir.wstring()) + ": " + ec.message()); return; }
    for (; it != end; it.increment(ec))
    {
        if (ec) break;
        std::error_code e2;
        bool isDir = it->is_directory(e2);
        unsigned long long files = 0, size = 0;
        if (isDir)
        {
            size = DirSize(it->path(), big, files);
        }
        else
        {
            auto s = it->file_size(e2);
            size = e2 ? 0 : s;
            files = 1;
            if (big && size >= 100 * MiB) big->push_back({ size, it->path().wstring() });
        }
        std::string line = indent + Narrow(it->path().filename().wstring()) + (isDir ? "\\" : "") + ": " +
            std::to_string(size / MiB) + " MiB (" + std::to_string(files) + " files)";
        if (isDir)
        {
            std::string g = GuessAppName(it->path());
            if (!g.empty()) line += "  [app: " + g + "]";
        }
        Log(line);
        if (isDir && size >= 500 * MiB && depth < 2) ReportChildren(it->path(), depth + 1, nullptr);
    }
}

static void ScanUsage()
{
    Log("== Space usage on D:\\ (MiB) ==");
    std::vector<BigFile> big;
    ReportChildren(fs::path(L"D:\\"), 0, &big);
    std::sort(big.begin(), big.end(), [](BigFile const& a, BigFile const& b) { return a.size > b.size; });
    Log("== Biggest files (top 20, over 100 MiB) ==");
    for (size_t i = 0; i < big.size() && i < 20; ++i)
        Log("  " + std::to_string(big[i].size / MiB) + " MiB  " + Narrow(big[i].path));
    Log("== usage scan done ==");
}

// ---- diagnostics: see what kills the app when no FAULT line is written ----------
static std::atomic<int> g_vehCount{ 0 };

static LONG CALLBACK HostVeh(EXCEPTION_POINTERS* ep)
{
    DWORD c = ep->ExceptionRecord->ExceptionCode;
    if (c == 0xC0000005 && ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[0] <= 1 &&
        LazyCommit(ep->ExceptionRecord->ExceptionInformation[1], true))
        return EXCEPTION_CONTINUE_EXECUTION;          // first touch of a lazily committed block
    bool serious = c == 0xC0000005 || c == 0xC00000FD || c == 0xC0000409 || c == 0xC000001D || c == 0xC0000374 ||
                   c == 0xC0000094 || c == 0xC0000096 || c == 0xC0000025;
    if (!serious || g_vehCount.fetch_add(1) > 40) return EXCEPTION_CONTINUE_SEARCH;
    auto cx = ep->ContextRecord;
    std::string line = "VEH: first-chance " + Hex(c) + " at " + DescribeAny(reinterpret_cast<ULONG_PTR>(ep->ExceptionRecord->ExceptionAddress)) +
        " thread " + std::to_string(GetCurrentThreadId());
    if (c == 0xC0000005 && ep->ExceptionRecord->NumberParameters >= 2)
        line += std::string(ep->ExceptionRecord->ExceptionInformation[0] == 0 ? " read of " : ep->ExceptionRecord->ExceptionInformation[0] == 1 ? " write to " : " execute at ") + Hex(ep->ExceptionRecord->ExceptionInformation[1]);
    Log(line);
    Log("  rax=" + Hex(cx->Rax) + " rcx=" + Hex(cx->Rcx) + " rdx=" + Hex(cx->Rdx) + " r8=" + Hex(cx->R8) + " r9=" + Hex(cx->R9) + " rsp=" + Hex(cx->Rsp));
    ULONG_PTR stk[64] = {};
    if (SafeCopy(stk, reinterpret_cast<void*>(cx->Rsp), sizeof(stk)))
    {
        std::string chain; int n = 0;
        for (auto v : stk)
        {
            if (n >= 12) break;
            std::string d = DescribeAny(v);
            if (!d.empty()) { chain += "\n    " + d; ++n; }
        }
        Log("  call chain:" + chain);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void Heartbeat()
{
    using winrt::Windows::System::MemoryManager;
    for (int i = 1; i <= 300; ++i)       // ~10 minutes, one line every 2 s
    {
        Sleep(2000);
        try
        {
            Log("HB " + std::to_string(i * 2) + "s: app memory " + std::to_string(MemoryManager::AppMemoryUsage() >> 20) +
                " MiB, limit " + std::to_string(MemoryManager::AppMemoryUsageLimit() >> 20) + " MiB, VRAM " +
                std::to_string(g_ovVramMiB.load()) + "/" + std::to_string(g_ovBudgetMiB.load()) + " MiB, cpu " + std::to_string(g_ovCpu.load()) +
                "%, main thread " + std::to_string(g_ovMainCpu.load()) + "%, fps " + std::to_string(g_ovFps.load()) + ", present " + std::to_string(g_ovPresentMs10.load() / 10) + "." +
                std::to_string(g_ovPresentMs10.load() % 10) + " ms, VA commit " + std::to_string(g_vaCommitMiB.load()) +
                " MiB, lazy reserved " + std::to_string(g_lazyReservedMiB.load()) + " touched " + std::to_string(g_lazyTouchedMiB.load()) + " MiB");
        }
        catch (...) { Log("HB: MemoryManager not available"); return; }
    }
}

static void SummaryThread()
{
    using winrt::Windows::System::MemoryManager;
    for (;;)
    {
        Sleep(5000);
        int mem = 0;
        try { mem = static_cast<int>(MemoryManager::AppMemoryUsage() >> 20); } catch (...) {}
        SumStats(g_ovFps.load(), mem);
    }
}

static void InstallDiagnostics()
{
    using AddFn = PVOID(WINAPI*)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto add = k ? reinterpret_cast<AddFn>(GetProcAddress(k, "AddVectoredExceptionHandler")) : nullptr;
    g_lazyOn = g_cfg.lazyMB > 0;        // from config.ini [xboxHost] lazyMB; the settings screen can change it before the game starts
    Log(std::string("DIAG: lazy commit of big allocations is ") + (g_lazyOn ? "ON (" + std::to_string(g_cfg.lazyMB) + " MB, from config.ini)" : "off"));
    if (add) { add(1, HostVeh); Log("DIAG: vectored exception handler installed"); }
    else Log("DIAG: AddVectoredExceptionHandler not available");
    std::thread(Heartbeat).detach();
    std::thread(SummaryThread).detach();
}

static void StorageProbe()
{
    winrt::init_apartment();
    try
    {
        LoaderTests();                           // maps and runs the game

        std::vector<uint8_t> probeFlag;          // the drive/usage scans are slow: only when probe.txt exists next to the game
        if (!ReadAll(GameFile(L"probe.txt"), probeFlag))
        {
            Log("---- storage probe skipped (no probe.txt) ----");
            RestoreTlsForCurrentThread();
            return;
        }
        ScanDrives();
        ProbeDir(L"D:\\DevelopmentFiles\\Storm4Test");

        auto removable = winrt::Windows::Storage::KnownFolders::RemovableDevices();
        auto folders = removable.GetFoldersAsync().get();
        Log("Removable drives found: " + std::to_string(folders.Size()));
        for (auto const& f : folders)
        {
            Log("  USB: " + winrt::to_string(f.DisplayName()) + " -> " + winrt::to_string(f.Path()));
            if (!f.Path().empty()) LogFree(std::wstring(f.Path().c_str()));
        }

        auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
        ProbeDir(std::wstring(local.c_str()) + L"\\probe");

        ScanUsage();
    }
    catch (winrt::hresult_error const& e)
    {
        Log("Storage probe exception: " + winrt::to_string(e.message()));
    }
    RestoreTlsForCurrentThread();   // give the system its TLS pointer back before this thread exits
    Log("---- storage probe done ----");
}

// ---------------------------------------------------------------- app
struct App : implements<App, IFrameworkViewSource, IFrameworkView>
{
    CoreWindow m_window{ nullptr };
    bool m_closed = false;
    float m_color[4] = { 0.1f, 0.1f, 0.4f, 1.0f };

    com_ptr<ID3D11Device> m_dev;
    com_ptr<ID3D11DeviceContext> m_ctx;
    com_ptr<IDXGISwapChain1> m_sc;
    com_ptr<ID3D11RenderTargetView> m_rtv;

    IFrameworkView CreateView() { return *this; }

    void Initialize(CoreApplicationView const& view)
    {
        CoreApplication::Suspending([](auto&&, auto&&) { SumSetStatus("SUSPENDED (you left the app, it can still be resumed)", "App suspended (you left the app)"); });
        CoreApplication::Resuming([](auto&&, auto&&) { SumSetStatus("RUNNING", "App resumed"); });
        CoreApplication::Exiting([](auto&&, auto&&) { SumSetStatus("CLOSED (normal exit)", "App closed"); });
        view.Activated([this](auto&&, winrt::Windows::ApplicationModel::Activation::IActivatedEventArgs const& a)
        {
            try
            {
                using namespace winrt::Windows::ApplicationModel::Activation;
                if (a.Kind() == ActivationKind::Launch)
                {
                    std::wstring args = a.as<ILaunchActivatedEventArgs>().Arguments().c_str();
                    auto p = args.find(L"restarts=");
                    if (p != std::wstring::npos) g_restartCount = _wtoi(args.c_str() + p + 9);
                }
            }
            catch (...) {}
            if (g_restartCount > 0) Log("WATCHDOG: this run is automatic restart " + std::to_string(g_restartCount));
            m_window.Activate();
        });
    }
    void Load(hstring const&) {}
    void Uninitialize() {}

    void SetWindow(CoreWindow const& window)
    {
        m_window = window;
        g_coreWindowUnk = winrt::get_unknown(m_window);
        m_window.Closed([this](auto&&, auto&&) { m_closed = true; });
        InputAttach(m_window);
    }

    void InitD3D()
    {
        D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION,
            m_dev.put(), nullptr, m_ctx.put());
        if (FAILED(hr)) { Log("D3D11CreateDevice FAILED " + std::to_string(hr)); return; }

        auto dxgiDev = m_dev.as<IDXGIDevice1>();
        com_ptr<IDXGIAdapter> adapter;
        dxgiDev->GetAdapter(adapter.put());
        com_ptr<IDXGIFactory2> factory;
        adapter->GetParent(guid_of<IDXGIFactory2>(), factory.put_void());

        auto b = m_window.Bounds();
        UINT w = b.Width > 0 ? (UINT)b.Width : 1920;
        UINT h = b.Height > 0 ? (UINT)b.Height : 1080;

        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = w;
        d.Height = h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_NONE;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

        hr = factory->CreateSwapChainForCoreWindow(m_dev.get(), winrt::get_unknown(m_window), &d, nullptr, m_sc.put());
        if (FAILED(hr)) { Log("CreateSwapChainForCoreWindow FAILED " + std::to_string(hr)); return; }

        com_ptr<ID3D11Texture2D> bb;
        m_sc->GetBuffer(0, guid_of<ID3D11Texture2D>(), bb.put_void());
        m_dev->CreateRenderTargetView(bb.get(), nullptr, m_rtv.put());
        Log("D3D11 swapchain OK " + std::to_string(w) + "x" + std::to_string(h));
    }

    void Run()
    {
        Log("---- host start (step 6: swapchain translation) ----");
        InitPaths();
        LcLoadConfig();                  // config.ini: created with defaults when missing; host settings read
        InstallDiagnostics();
        OverlayStart();
        try   // B on the controller is "back": without this the Xbox sends the app to the dashboard
        {
            using winrt::Windows::UI::Core::SystemNavigationManager;
            using winrt::Windows::UI::Core::BackRequestedEventArgs;
            SystemNavigationManager::GetForCurrentView().BackRequested([](auto&&, BackRequestedEventArgs const& a) { a.Handled(true); });
            Log("BACK: system back navigation (B button) is handled by the host");
        }
        catch (...) { Log("BACK: could not install the back handler"); }
        g_coreWindowUnk = winrt::get_unknown(m_window);
        Log(std::string("CoreWindow pointer for the game swapchain: ") + (g_coreWindowUnk ? "set" : "NULL"));
        m_window.Dispatcher().ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
        InitD3D();

        // the menu: PLAY / VERIFY / MODS / SETTINGS / QUIT (the game starts by itself after 5 seconds, at once after an automatic restart)
        LcResult menu = RunLauncher(m_dev.get(), m_ctx.get(), m_sc.get(), [this]()
        {
            m_window.Dispatcher().ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            return m_closed;
        }, []() { return g_restartCount > 0; });
        if (menu == LC_QUIT)
        {
            Log("LAUNCHER: quit chosen in the menu, closing the app");
            m_closed = true;
            CoreApplication::Exit();
            return;
        }
        g_lazyOn = g_cfg.lazyMB > 0;
        Log(std::string("DIAG: lazy commit after the settings screen: ") + (g_lazyOn ? std::to_string(g_cfg.lazyMB) + " MB" : std::string("off")));

        bool modOk = TestModule();
        bool memOk = modOk && TestExecutableMemory();
        bool peOk = memOk && TestPE();

        if (peOk) { m_color[0] = 0.0f; m_color[1] = 0.0f; m_color[2] = 0.0f; }          // everything fine: plain black until the game draws (the old green screen is gone)
        else if (memOk) { m_color[0] = 0.0f; m_color[1] = 0.7f; m_color[2] = 0.9f; }    // cyan
        else if (modOk) { m_color[0] = 0.9f; m_color[1] = 0.8f; m_color[2] = 0.0f; }     // yellow
        else { m_color[0] = 0.8f; m_color[1] = 0.1f; m_color[2] = 0.1f; }                // red

        std::thread(StorageProbe).detach();     // runs the loader tests and the game

        while (!m_closed)
        {
            m_window.Dispatcher().ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            if (g_hostReleaseSc)
            {
                m_rtv = nullptr; m_sc = nullptr;     // CoreWindow can have one swapchain: give it to the game
                if (m_ctx) { m_ctx->ClearState(); m_ctx->Flush(); }
                m_ctx = nullptr; m_dev = nullptr;    // the host's own D3D device is not needed any more: give its memory back
                Log("HOST: released the host's own D3D11 device and swapchain");
                g_hostReleaseSc = false;
                g_hostReleased = true;
            }
            if (m_rtv)
            {
                ID3D11RenderTargetView* rtvs[] = { m_rtv.get() };
                m_ctx->OMSetRenderTargets(1, rtvs, nullptr);
                m_ctx->ClearRenderTargetView(m_rtv.get(), m_color);
                m_sc->Present(1, 0);
            }
            else
            {
                Sleep(16);
            }
        }
    }
};

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    CoreApplication::Run(make<App>());
    return 0;
}
