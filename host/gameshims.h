// gameshims.h - everything NSUNS4.exe expects from Windows that the Xbox app sandbox does not give it.
// Included by main.cpp right before ShimLookup.
//   * logging stubs (machine-code thunks)  -> unresolved imports + the Steam API
//   * a fake window system (user32)        -> the game's window procedure and message loop
//   * file path redirect                   -> relative paths resolve to D:\DevelopmentFiles\Storm4
//   * process/module info, ExitProcess, D3D11CreateDevice
#pragma once
#include <algorithm>
#include <vector>
#include <deque>
#include <map>
#include "d3dhook.h"
#include "xaudio27.h"
#include <set>
#include <cctype>
#include <iterator>
#include <fstream>
#include <ctime>
#include <intrin.h>

// kGameDir / kGameExe are macros defined in main.cpp (the game may be on a USB drive)

// ------------------------------------------------------------------ logging stubs and call tracing
// Both are tiny machine-code thunks. The log shows each one the FIRST time it is called.
static void LogStubCall(const char* name, volatile char* flag)
{
    if (*flag) return;
    *flag = 1;
    Log(std::string("CALL (first time): ") + name);
}

static uint8_t* AllocThunkSlot()
{
    static uint8_t* page = nullptr;
    static size_t used = 0;
    const size_t kPage = 512 * 1024;
    if (!page || used + 64 > kPage)
    {
        page = static_cast<uint8_t*>(VirtualAllocFromApp(nullptr, kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        used = 0;
        if (!page) return nullptr;
        ULONG old = 0;
        VirtualProtectFromApp(page, kPage, PAGE_EXECUTE_READWRITE, &old);
    }
    uint8_t* p = page + used;
    used += 64;
    return p;
}

// A function that logs its name the first time it is called and returns `value`.
static void* MakeStub(std::string const& name, INT_PTR value)
{
    uint8_t* p = AllocThunkSlot();
    if (!p) return nullptr;
    const char* cname = (new std::string(name))->c_str();
    volatile char* flag = new volatile char(0);
    size_t i = 0;
    auto put = [&](std::initializer_list<uint8_t> b) { for (auto x : b) p[i++] = x; };
    auto put64 = [&](uint64_t v) { memcpy(p + i, &v, 8); i += 8; };
    put({ 0x48, 0x83, 0xEC, 0x28 });                                             // sub rsp, 28h
    put({ 0x48, 0xB9 }); put64(reinterpret_cast<uint64_t>(cname));               // mov rcx, name
    put({ 0x48, 0xBA }); put64(reinterpret_cast<uint64_t>(flag));                // mov rdx, flag
    put({ 0x48, 0xB8 }); put64(reinterpret_cast<uint64_t>(&LogStubCall));        // mov rax, LogStubCall
    put({ 0xFF, 0xD0 });                                                         // call rax
    put({ 0x48, 0xB8 }); put64(static_cast<uint64_t>(value));                    // mov rax, value
    put({ 0x48, 0x83, 0xC4, 0x28 });                                             // add rsp, 28h
    put({ 0xC3 });                                                               // ret
    return p;
}

// Wraps `target`: logs the first call, then jumps to the real function with the arguments untouched.
static void* MakeTrace(std::string const& name, void* target)
{
    static std::map<std::string, void*> cache;
    auto it = cache.find(name);
    if (it != cache.end()) return it->second;
    uint8_t* p = AllocThunkSlot();
    if (!p) return target;
    const char* cname = (new std::string("API: " + name))->c_str();
    volatile char* flag = new volatile char(0);
    size_t i = 0;
    auto put = [&](std::initializer_list<uint8_t> b) { for (auto x : b) p[i++] = x; };
    auto put64 = [&](uint64_t v) { memcpy(p + i, &v, 8); i += 8; };
    put({ 0x51 });                                                               // push rcx
    put({ 0x52 });                                                               // push rdx
    put({ 0x41, 0x50 });                                                         // push r8
    put({ 0x41, 0x51 });                                                         // push r9
    put({ 0x48, 0x83, 0xEC, 0x28 });                                             // sub rsp, 28h
    put({ 0x48, 0xB9 }); put64(reinterpret_cast<uint64_t>(cname));               // mov rcx, name
    put({ 0x48, 0xBA }); put64(reinterpret_cast<uint64_t>(flag));                // mov rdx, flag
    put({ 0x48, 0xB8 }); put64(reinterpret_cast<uint64_t>(&LogStubCall));        // mov rax, LogStubCall
    put({ 0xFF, 0xD0 });                                                         // call rax
    put({ 0x48, 0x83, 0xC4, 0x28 });                                             // add rsp, 28h
    put({ 0x41, 0x59 });                                                         // pop r9
    put({ 0x41, 0x58 });                                                         // pop r8
    put({ 0x5A });                                                               // pop rdx
    put({ 0x59 });                                                               // pop rcx
    put({ 0x48, 0xB8 }); put64(reinterpret_cast<uint64_t>(target));              // mov rax, target
    put({ 0xFF, 0xE0 });                                                         // jmp rax
    cache[name] = p;
    return p;
}

// ------------------------------------------------------------------ Steam API (offline stub)
struct FakeSteamIface { void** vtbl; };
static FARPROC RealK32(const char* name);   // defined further down

// ---- Skip one known crash. After a setting is changed and confirmed, a game job builds a render pass from a table that is not there
// (nsuns4.exe+0x6AAEF8: mov eax,[rax+rcx+0x38] with rcx = 0). Instead of dying, make that function return 0 to its caller (one frame is unwound with
// the exe's own unwind data). The setting itself has already been saved by then. If the caller cannot cope with a 0 result it may crash a little later.
static LONG CALLBACK CrashSkipVeh(EXCEPTION_POINTERS* ep)
{
    static std::atomic<int> skips{ 0 };
    auto* er = ep->ExceptionRecord;
    if (er->ExceptionCode != 0xC0000005 || er->NumberParameters < 2 || er->ExceptionInformation[1] >= 0x10000) return EXCEPTION_CONTINUE_SEARCH;
    ULONG_PTR rip = ep->ContextRecord->Rip, gameBase = 0;
    for (auto m : g_modules) if (m->name == "nsuns4.exe") gameBase = reinterpret_cast<ULONG_PTR>(m->base);
    // Known crash sites (rva in nsuns4.exe): 0x6AAEF8 = null render-pass table after a settings change,
    // 0x9A8BD9 = null read in a game worker thread right after the swapchain is resized (start-up race: first launch only).
    if (!gameBase || (rip != gameBase + 0x6AAEF8 && rip != gameBase + 0x9A8BD9) || skips.load() >= 50) return EXCEPTION_CONTINUE_SEARCH;
    using LookupFn = PRUNTIME_FUNCTION(NTAPI*)(DWORD64, PDWORD64, PUNWIND_HISTORY_TABLE);
    using UnwindFn = PEXCEPTION_ROUTINE(NTAPI*)(DWORD, DWORD64, DWORD64, PRUNTIME_FUNCTION, PCONTEXT, PVOID*, PDWORD64, PKNONVOLATILE_CONTEXT_POINTERS);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto lookup = k ? reinterpret_cast<LookupFn>(GetProcAddress(k, "RtlLookupFunctionEntry")) : nullptr;
    auto unwind = k ? reinterpret_cast<UnwindFn>(GetProcAddress(k, "RtlVirtualUnwind")) : nullptr;
    if (!lookup || !unwind) return EXCEPTION_CONTINUE_SEARCH;
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fe = lookup(rip, &image, nullptr);
    if (!fe) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT c = *ep->ContextRecord;
    PVOID handlerData = nullptr; DWORD64 frame = 0;
    unwind(0 /*UNW_FLAG_NHANDLER*/, image, rip, fe, &c, &handlerData, &frame, nullptr);
    c.Rax = 0;                                   // the skipped function "returns" 0
    *ep->ContextRecord = c;
    int n = ++skips;
    if (n <= 10) Log("PATCH: skipped the null-pointer crash #" + std::to_string(n) + " at nsuns4.exe+" + Hex(rip - gameBase) + ", continuing at " + DescribeAny(c.Rip));
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void InstallCrashSkip()
{
    static bool done = false;
    if (done) return;
    done = true;
    using AddFn = PVOID(WINAPI*)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto add = k ? reinterpret_cast<AddFn>(GetProcAddress(k, "AddVectoredExceptionHandler")) : nullptr;
    if (add && add(1, CrashSkipVeh)) Log("PATCH: crash skip armed (nsuns4.exe+0x6AAEF8, +0x9A8BD9)");
    else Log("PATCH: could not arm the crash skip");
}

static void MakeSaveDirs();

static bool SteamUserGetUserDataFolder(void*, char* buf, int size)
{
    InstallCrashSkip();
    // The game cuts the last 5 characters off this path (Steam gives ...\userdata\<id>\349040\local), appends "remote\STORM4.S" and opens that file
    // itself. So the path must end in "local", and the save file must really live in the folder next to it called "remote".
    MakeSaveDirs();
    std::string kDir = Narrow(SaveRootW() + L"\\local");
    if (!buf || size <= static_cast<int>(kDir.size())) return false;
    memcpy(buf, kDir.c_str(), kDir.size() + 1);
    Log("STEAM: GetUserDataFolder -> " + kDir);
    return true;
}

// ISteamUtils: 0 GetSecondsSinceAppActive, 1 GetSecondsSinceComputerActive, 3 GetServerRealTime, 4 GetIPCountry
static unsigned SteamUtilsSeconds(void*) { return static_cast<unsigned>(GetTickCount64() / 1000); }
static unsigned SteamUtilsServerTime(void*) { return static_cast<unsigned>(time(nullptr)); }
static const char* SteamUtilsCountry(void*) { return "US"; }

// ISteamRemoteStorage (cloud saves) kept as plain files: 0 FileWrite(name, data, size) -> bool, 1 FileRead(name, buf, size) -> bytes read.
// Both older and newer SDK layouts have these two in the same slots.
static void MakeSaveDirs()
{
    using MkDir = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
    static MkDir mk = reinterpret_cast<MkDir>(RealK32("CreateDirectoryW"));
    if (!mk) return;
    std::wstring r = SaveRootW();
    if (!g_gameOnInternal) mk(L"D:\\DevelopmentFiles\\OpenStorm4Data", nullptr);
    mk(r.c_str(), nullptr);
    mk((r + L"\\local").c_str(), nullptr);
    mk((r + L"\\remote").c_str(), nullptr);
}

static std::wstring CloudPath(const char* name, bool oldFolder = false)
{
    // Save files live in save\remote (where the game looks for them). Older builds used save\cloud: reads fall back to it so no save is lost.
    std::wstring w = SaveRootW() + (oldFolder ? L"\\cloud\\" : L"\\remote\\");
    for (const char* p = name; p && *p; ++p)
    {
        char c = *p;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
        w += static_cast<wchar_t>(static_cast<unsigned char>(c));
    }
    return w;
}

static HANDLE OpenCloudFile(std::wstring const& path, DWORD access, DWORD creation)
{
    using Fn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateFileW"));
    return real ? real(path.c_str(), access, FILE_SHARE_READ, nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
}

static bool SteamRSFileWrite(void*, const char* name, const void* data, int size)
{
    MakeSaveDirs();
    bool ok = false;
    HANDLE h = (name && data && size >= 0) ? OpenCloudFile(CloudPath(name), GENERIC_WRITE, CREATE_ALWAYS) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD wrote = 0;
        ok = WriteFile(h, data, static_cast<DWORD>(size), &wrote, nullptr) && wrote == static_cast<DWORD>(size);
        CloseHandle(h);
    }
    Log(std::string("STEAM: FileWrite ") + (name ? name : "?") + " " + std::to_string(size) + " bytes -> " + (ok ? "ok" : "FAILED"));
    return ok;
}

static int SteamRSFileRead(void*, const char* name, void* buf, int size)
{
    int got = 0;
    HANDLE h = (name && buf && size > 0) ? OpenCloudFile(CloudPath(name), GENERIC_READ, OPEN_EXISTING) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE && name && buf && size > 0) h = OpenCloudFile(CloudPath(name, true), GENERIC_READ, OPEN_EXISTING);   // save from an older build
    if (h != INVALID_HANDLE_VALUE)
    {
        DWORD n = 0;
        if (ReadFile(h, buf, static_cast<DWORD>(size), &n, nullptr)) got = static_cast<int>(n);
        CloseHandle(h);
    }
    Log(std::string("STEAM: FileRead ") + (name ? name : "?") + " -> " + std::to_string(got) + " bytes");
    return got;
}

// ISteamApps DLC: 7 BIsDlcInstalled(appid), 10 GetDLCCount(), 11 BGetDLCDataByIndex(i, &appid, &available, name, size).
// The game (exe code at rva 0xAF11F0) asks for the count, then for each index the appid, and only keeps an appid when
// BIsDlcInstalled and BIsSubscribedApp both say yes. So we hand it a list of DLC appids. The list below was read from the tables in the
// exe (the values that costume/character entries point to); put your own, one number per line, in D:\DevelopmentFiles\Storm4\dlc_ids.txt to replace it.
static std::vector<unsigned> const& DlcIds()
{
    static std::vector<unsigned> ids;
    static bool done = false;
    if (done) return ids;
    done = true;
    std::vector<uint8_t> raw;
    if (!g_cfg.dlc)                    // switched off on the settings screen (config.ini [xboxHost] dlc=0): the game then sees no DLC
    {
        Log("STEAM: DLC is switched off in the settings, the game sees none");
        return ids;
    }
    if (ReadAll(GameFile(L"dlc_ids.txt"), raw) && !raw.empty())
    {
        unsigned cur = 0; bool in = false;
        for (uint8_t ch : raw)
        {
            if (ch >= '0' && ch <= '9') { cur = cur * 10 + (ch - '0'); in = true; }
            else { if (in && cur) ids.push_back(cur); cur = 0; in = false; }
        }
        if (in && cur) ids.push_back(cur);
        Log("STEAM: dlc_ids.txt -> " + std::to_string(ids.size()) + " DLC ids");
    }
    if (ids.empty())
    {
        // The first group is the one the game turns into data folders: appid -> folder number is a table in the exe (rva 0x860660):
        // 416420 -> dlc\5, 416421 -> 6, 416422 -> 7, 416423 -> 8, 435160 -> 4, 495160 -> 9, 1142330 -> 10, 416410 -> none. Any other id -> dlc\20.
        // The second group (349xxx) are ids that character/costume tables in the exe point to.
        ids = { 416420, 416421, 416422, 416423, 435160, 495160, 1142330, 416410,
                349184, 349188, 349189, 349194, 349198, 349202, 349204, 349209, 349210, 349212, 349220, 349221, 349223 };
        Log("STEAM: using the built-in DLC id list (" + std::to_string(ids.size()) + " ids)");
    }
    return ids;
}
static bool SteamAppsIsDlcInstalled(void*, unsigned appid)
{
    static std::mutex m; static std::set<unsigned> seen;
    std::lock_guard<std::mutex> lock(m);
    if (seen.size() < 400 && seen.insert(appid).second) Log("STEAM: BIsDlcInstalled(" + std::to_string(appid) + ") -> true");
    return true;
}
static int SteamAppsGetDLCCount(void*)
{
    InstallCrashSkip();
    int n = static_cast<int>(DlcIds().size());
    Log("STEAM: GetDLCCount -> " + std::to_string(n));
    return n;
}
static bool SteamAppsGetDLCData(void*, int index, unsigned* appid, bool* available, char* name, int size)
{
    auto const& ids = DlcIds();
    if (index < 0 || index >= static_cast<int>(ids.size())) return false;
    if (appid) *appid = ids[index];
    if (available) *available = true;
    if (name && size > 0) snprintf(name, static_cast<size_t>(size), "DLC %u", ids[index]);
    Log("STEAM: BGetDLCDataByIndex(" + std::to_string(index) + ") -> " + std::to_string(ids[index]));
    return true;
}

static void* SteamInterface(std::string const& name)
{
    static std::map<std::string, FakeSteamIface*> cache;
    auto it = cache.find(name);
    if (it != cache.end()) return it->second;
    const int kSlots = 96;
    void** vt = new void*[kSlots];
    for (int i = 0; i < kSlots; ++i) vt[i] = MakeStub(name + "::vfn[" + std::to_string(i) + "]", 0);
    if (name == "SteamApps")
    {
        // ISteamApps: 0 BIsSubscribed, 4 GetCurrentGameLanguage, 5 GetAvailableGameLanguages, 6 BIsSubscribedApp
        static const char kLang[] = "english";
        vt[0] = MakeStub("SteamApps::BIsSubscribed", 1);
        vt[4] = MakeStub("SteamApps::GetCurrentGameLanguage", reinterpret_cast<INT_PTR>(kLang));
        // The game knows these Steam language ids (strings in the exe: japanese, english, german, french, italian, koreana, spanish, tchinese, russian,
        // polish, arabic, brazilian). Offering only "english" leaves it with a single choice in the language / voice options.
        static const char kAllLangs[] = "japanese,english,german,french,italian,koreana,spanish,tchinese,russian,polish,arabic,brazilian";
        vt[5] = MakeStub("SteamApps::GetAvailableGameLanguages", reinterpret_cast<INT_PTR>(kAllLangs));
        vt[6] = MakeStub("SteamApps::BIsSubscribedApp", 1);
        vt[7] = reinterpret_cast<void*>(&SteamAppsIsDlcInstalled);
        vt[10] = reinterpret_cast<void*>(&SteamAppsGetDLCCount);
        vt[11] = reinterpret_cast<void*>(&SteamAppsGetDLCData);
    }
    if (name == "SteamRemoteStorage")
    {
        vt[0] = reinterpret_cast<void*>(&SteamRSFileWrite);
        vt[1] = reinterpret_cast<void*>(&SteamRSFileRead);
    }
    if (name == "SteamUtils")
    {
        vt[0] = reinterpret_cast<void*>(&SteamUtilsSeconds);
        vt[1] = reinterpret_cast<void*>(&SteamUtilsSeconds);
        vt[3] = reinterpret_cast<void*>(&SteamUtilsServerTime);
        vt[4] = reinterpret_cast<void*>(&SteamUtilsCountry);
    }
    if (name == "SteamUser")
    {
        // ISteamUser: 6 GetUserDataFolder(char* buffer, int size) -> bool
        vt[6] = reinterpret_cast<void*>(&SteamUserGetUserDataFolder);
    }
    auto o = new FakeSteamIface{ vt };
    cache[name] = o;
    return o;
}

static void* SteamLookup(const char* name)
{
    std::string n = name ? name : "ordinal";
    if (n == "SteamAPI_Init") return MakeStub("steam: " + n, 1);
    if (n == "SteamAPI_RestartAppIfNecessary") return MakeStub("steam: " + n, 0);
    static const char* ifaces[] = { "SteamApps", "SteamFriends", "SteamMatchmaking", "SteamNetworking",
                                    "SteamRemoteStorage", "SteamUser", "SteamUserStats", "SteamUtils" };
    for (auto i : ifaces)
        if (n == i) return MakeStub("steam: " + n, reinterpret_cast<INT_PTR>(SteamInterface(n)));
    return MakeStub("steam: " + n, 0);
}

// ------------------------------------------------------------------ fake window system
typedef LRESULT(CALLBACK* GWndProc)(HWND, UINT, WPARAM, LPARAM);
struct GMSG { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; LONG ptx; LONG pty; };
struct GCREATESTRUCT
{
    LPVOID lpCreateParams; void* hInstance; void* hMenu; void* hwndParent;
    int cy; int cx; int y; int x; LONG style; LPCWSTR lpszName; LPCWSTR lpszClass; DWORD dwExStyle;
};
struct FakeWindow { HWND hwnd; GWndProc proc; std::wstring cls; std::wstring title; LONG style; LONG exstyle; int w; int h; };

static std::vector<FakeWindow*> g_windows;
static std::map<std::wstring, GWndProc> g_wndClasses;
static std::deque<GMSG> g_msgQueue;
static std::mutex g_msgMutex;
static bool g_quitPosted = false;
static int g_quitCode = 0;
static ULONG_PTR g_nextHwnd = 0x20000;

static FakeWindow* FindFakeWindow(HWND h)
{
    for (auto w : g_windows) if (w->hwnd == h) return w;
    return nullptr;
}

static ATOM WINAPI ShimRegisterClassExW(const void* wc)
{
    auto b = static_cast<const uint8_t*>(wc);
    GWndProc proc = *reinterpret_cast<GWndProc const*>(b + 8);
    LPCWSTR name = *reinterpret_cast<LPCWSTR const*>(b + 64);
    if (!name || (reinterpret_cast<ULONG_PTR>(name) >> 16) == 0) return 0;
    g_wndClasses[name] = proc;
    Log("WIN: RegisterClassExW " + Narrow(name));
    return 1;
}

static BOOL WINAPI ShimUnregisterClassW(LPCWSTR, void*) { return TRUE; }

static BOOL WINAPI ShimDestroyWindow(HWND h)
{
    FakeWindow* fw = FindFakeWindow(h);
    if (!fw) return FALSE;
    fw->proc(h, 0x02 /*WM_DESTROY*/, 0, 0);
    g_windows.erase(std::remove(g_windows.begin(), g_windows.end(), fw), g_windows.end());
    delete fw;
    return TRUE;
}

static HWND WINAPI ShimCreateWindowExW(DWORD exStyle, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int w, int h,
                                       void* parent, void* menu, void* inst, LPVOID param)
{
    GWndProc proc = nullptr;
    if (cls && (reinterpret_cast<ULONG_PTR>(cls) >> 16) != 0)
    {
        auto it = g_wndClasses.find(cls);
        if (it != g_wndClasses.end()) proc = it->second;
    }
    if (!proc) { Log("WIN: CreateWindowExW with an unknown class"); return nullptr; }
    int cw = (w <= 0 || w > 16384) ? 1920 : w;
    int ch = (h <= 0 || h > 16384) ? 1080 : h;
    auto fw = new FakeWindow{ reinterpret_cast<HWND>(g_nextHwnd), proc, cls, title ? title : L"", static_cast<LONG>(style), static_cast<LONG>(exStyle), cw, ch };
    g_nextHwnd += 0x10;
    g_windows.push_back(fw);
    Log("WIN: CreateWindowExW class=" + Narrow(cls) + " title=" + Narrow(fw->title) + " size=" + std::to_string(cw) + "x" + std::to_string(ch) +
        " style=" + Hex(style));
    GCREATESTRUCT cs{ param, inst, menu, parent, ch, cw, y, x, static_cast<LONG>(style), title, cls, exStyle };
    if (!proc(fw->hwnd, 0x81 /*WM_NCCREATE*/, 0, reinterpret_cast<LPARAM>(&cs)))
    {
        Log("WIN: WM_NCCREATE returned 0");
        HWND hh = fw->hwnd; ShimDestroyWindow(hh);
        return nullptr;
    }
    LRESULT r = proc(fw->hwnd, 0x01 /*WM_CREATE*/, 0, reinterpret_cast<LPARAM>(&cs));
    if (r == -1)
    {
        Log("WIN: WM_CREATE returned -1");
        HWND hh = fw->hwnd; ShimDestroyWindow(hh);
        return nullptr;
    }
    proc(fw->hwnd, 0x05 /*WM_SIZE*/, 0, static_cast<LPARAM>((cw & 0xFFFF) | (ch << 16)));
    {
        std::lock_guard<std::mutex> lock(g_msgMutex);
        g_msgQueue.push_back(GMSG{ fw->hwnd, 0x06 /*WM_ACTIVATE*/, 1, 0, 0, 0, 0 });
        g_msgQueue.push_back(GMSG{ fw->hwnd, 0x07 /*WM_SETFOCUS*/, 0, 0, 0, 0, 0 });
    }
    return fw->hwnd;
}

static BOOL WINAPI ShimShowWindow(HWND, int) { return FALSE; }

static void InputPumpHooks();      // input.h
static BOOL WINAPI ShimPeekMessageW(void* msg, HWND, UINT, UINT, UINT remove)
{
    InputPumpHooks();
    std::lock_guard<std::mutex> lock(g_msgMutex);
    auto m = static_cast<GMSG*>(msg);
    if (!g_msgQueue.empty())
    {
        *m = g_msgQueue.front();
        if (remove & 1 /*PM_REMOVE*/) g_msgQueue.pop_front();
        return TRUE;
    }
    if (g_quitPosted)
    {
        *m = GMSG{ nullptr, 0x12 /*WM_QUIT*/, static_cast<WPARAM>(g_quitCode), 0, 0, 0, 0 };
        return TRUE;
    }
    return FALSE;
}

static BOOL WINAPI ShimTranslateMessage(const void*) { return FALSE; }

static LRESULT WINAPI ShimDispatchMessageW(const void* msg)
{
    auto m = static_cast<const GMSG*>(msg);
    FakeWindow* fw = FindFakeWindow(m->hwnd);
    if (!fw) return 0;
    return fw->proc(m->hwnd, m->message, m->wParam, m->lParam);
}

static LRESULT WINAPI ShimDefWindowProcW(HWND h, UINT msg, WPARAM, LPARAM)
{
    switch (msg)
    {
    case 0x81: return 1;            // WM_NCCREATE
    case 0x14: return 1;            // WM_ERASEBKGND
    case 0x10: ShimDestroyWindow(h); return 0;   // WM_CLOSE
    default: return 0;
    }
}

static LRESULT WINAPI ShimSendMessageW(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    FakeWindow* fw = FindFakeWindow(h);
    return fw ? fw->proc(h, msg, w, l) : 0;
}

static void WINAPI ShimPostQuitMessage(int code)
{
    std::lock_guard<std::mutex> lock(g_msgMutex);
    g_quitPosted = true;
    g_quitCode = code;
    Log("WIN: PostQuitMessage(" + std::to_string(code) + ")");
}

static LONG WINAPI ShimSetWindowLongW(HWND h, int idx, LONG v)
{
    FakeWindow* fw = FindFakeWindow(h);
    if (!fw) return 0;
    LONG old = 0;
    if (idx == -4) { old = static_cast<LONG>(reinterpret_cast<LONG_PTR>(fw->proc)); fw->proc = reinterpret_cast<GWndProc>(static_cast<LONG_PTR>(v)); }
    else if (idx == -16) { old = fw->style; fw->style = v; }
    else if (idx == -20) { old = fw->exstyle; fw->exstyle = v; }
    return old;
}

static BOOL WINAPI ShimSetWindowTextW(HWND h, LPCWSTR t)
{
    FakeWindow* fw = FindFakeWindow(h);
    if (fw && t) fw->title = t;
    return TRUE;
}

static HWND WINAPI ShimSetFocus(HWND) { return nullptr; }
static BOOL WINAPI ShimSetForegroundWindow(HWND) { return TRUE; }
static HWND WINAPI ShimGetActiveWindow() { return g_windows.empty() ? nullptr : g_windows[0]->hwnd; }
static BOOL WINAPI ShimAdjustWindowRect(void*, DWORD, BOOL) { return TRUE; }
static BOOL WINAPI ShimGetCursorPos(void* pt) { auto p = static_cast<LONG*>(pt); p[0] = 960; p[1] = 540; return TRUE; }
static BOOL WINAPI ShimScreenToClient(HWND, void*) { return TRUE; }
static int WINAPI ShimShowCursor(BOOL) { return 0; }
static HANDLE WINAPI ShimLoadCursorW(void*, LPCWSTR) { return reinterpret_cast<HANDLE>(1); }
static HANDLE WINAPI ShimLoadIconW(void*, LPCWSTR) { return reinterpret_cast<HANDLE>(1); }
static int WINAPI ShimLoadStringW(void*, UINT, LPWSTR buf, int len) { if (buf && len > 0) buf[0] = 0; return 0; }

static int WINAPI ShimMessageBoxA(HWND, LPCSTR text, LPCSTR cap, UINT)
{
    Log(std::string("WIN: MessageBoxA [") + (cap ? cap : "") + "] " + (text ? text : ""));
    return 1;
}
static int WINAPI ShimMessageBoxW(HWND, LPCWSTR text, LPCWSTR cap, UINT)
{
    Log("WIN: MessageBoxW [" + Narrow(cap ? cap : L"") + "] " + Narrow(text ? text : L""));
    return 1;
}

static BOOL WINAPI ShimEnumDisplaySettingsW(LPCWSTR, DWORD mode, void* dm)
{
    static const int modes[][2] = { { 1920, 1080 }, { 1280, 720 }, { 2560, 1440 }, { 3840, 2160 } };
    int count = 4;
    int idx;
    if (mode == 0xFFFFFFFF || mode == 0xFFFFFFFE) idx = 0;      // current / registry settings
    else if (mode < static_cast<DWORD>(count)) idx = static_cast<int>(mode);
    else return FALSE;
    auto b = static_cast<uint8_t*>(dm);
    *reinterpret_cast<DWORD*>(b + 72) = 0x40000 | 0x80000 | 0x100000 | 0x400000;   // fields
    *reinterpret_cast<DWORD*>(b + 168) = 32;                                          // bits per pixel
    *reinterpret_cast<DWORD*>(b + 172) = modes[idx][0];                               // width
    *reinterpret_cast<DWORD*>(b + 176) = modes[idx][1];                               // height
    *reinterpret_cast<DWORD*>(b + 184) = 60;                                          // refresh rate
    return TRUE;
}
static LONG WINAPI ShimChangeDisplaySettingsW(void*, DWORD) { return 0; }
static void* WINAPI ShimBeginPaint(HWND, void* ps) { if (ps) memset(ps, 0, 72); return reinterpret_cast<void*>(1); }
static BOOL WINAPI ShimEndPaint(HWND, const void*) { return TRUE; }
static HANDLE WINAPI ShimSetWindowsHookExW(int, void*, void*, DWORD) { return reinterpret_cast<HANDLE>(1); }
static BOOL WINAPI ShimUnhookWindowsHookEx(HANDLE) { return TRUE; }
static LRESULT WINAPI ShimCallNextHookEx(HANDLE, int, WPARAM, LPARAM) { return 0; }
static BOOL WINAPI ShimRegisterRawInputDevices(const void*, UINT, UINT) { return TRUE; }
static UINT WINAPI ShimGetRawInputData(HANDLE, UINT, LPVOID, PUINT, UINT) { return 0; }
static UINT WINAPI ShimGetRawInputDeviceInfoW(HANDLE, UINT, LPVOID, PUINT) { return 0; }
static SHORT WINAPI ShimGetKeyState(int) { return 0; }
static UINT WINAPI ShimMapVirtualKeyW(UINT, UINT) { return 0; }
static int WINAPI ShimGetKeyNameTextA(LONG, LPSTR buf, int len) { if (buf && len > 0) buf[0] = 0; return 0; }
static BOOL WINAPI ShimSetRect(void* rc, int l, int t, int r, int b)
{
    auto p = static_cast<LONG*>(rc);
    p[0] = l; p[1] = t; p[2] = r; p[3] = b;
    return TRUE;
}
static HANDLE WINAPI ShimGetStockObject(int) { return reinterpret_cast<HANDLE>(1); }
static HANDLE WINAPI ShimImmGetContext(HWND) { return nullptr; }
static HANDLE WINAPI ShimImmAssociateContext(HWND, HANDLE) { return nullptr; }
static BOOL WINAPI ShimImmReleaseContext(HWND, HANDLE) { return TRUE; }
static BOOL WINAPI ShimImmGetOpenStatus(HANDLE) { return FALSE; }
static LONG WINAPI ShimImmGetCompositionStringW(HANDLE, DWORD, LPVOID, DWORD) { return 0; }
static HANDLE WINAPI ShimImmCreateContext() { return nullptr; }
static BOOL WINAPI ShimImmDestroyContext(HANDLE) { return TRUE; }

// ------------------------------------------------------------------ files: relative paths -> game folder
static FARPROC RealK32(const char* name)
{
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    FARPROC p = k ? GetProcAddress(k, name) : nullptr;
    if (!p)
    {
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
        if (kb) p = GetProcAddress(kb, name);
    }
    return p;
}

static std::wstring ToWide(LPCSTR a)
{
    if (!a) return L"";
    int n = MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, a, -1, &w[0], n);
    w.resize(static_cast<size_t>(n - 1));
    return w;
}

static std::string ToNarrow(std::wstring const& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
}

static std::wstring GameResolve(LPCWSTR p)
{
    if (!p) return L"";
    std::wstring s(p);
    for (auto& c : s) if (c == L'/') c = L'\\';
    if (s.size() >= 4 && s.compare(0, 4, L"\\\\?\\") == 0) return s;
    if (s.size() >= 2 && s[1] == L':') return s;
    if (s.size() >= 2 && s[0] == L'\\' && s[1] == L'\\') return s;
    while (s.size() >= 2 && s.compare(0, 2, L".\\") == 0) s = s.substr(2);
    if (s.empty() || s == L".") return kGameDir;
    if (s[0] == L'\\') return std::wstring(kGameDir) + s;
    return std::wstring(kGameDir) + L"\\" + s;
}

static std::mutex g_fileLogMutex;
static int g_fileFailLogged = 0;
static int g_fileOpenLogged = 0;

static void LogFileResult(const char* api, std::wstring const& path, bool ok, DWORD err)
{
    // Every different path is logged once (failures: up to 3000 paths, successes: up to 600). A path that keeps being requested is logged again
    // when it reaches 10, 100, 1000 and 10000 times, so a retry loop on a missing file shows up as "(x1000)".
    std::lock_guard<std::mutex> lock(g_fileLogMutex);
    static std::map<std::wstring, int> seen;
    static int failPaths = 0, okPaths = 0;
    int c = ++seen[std::wstring(ok ? L"+" : L"-") + path];
    bool first = (c == 1);
    if (first) { if (ok) { if (okPaths >= 600) return; ++okPaths; } else { if (failPaths >= 3000) return; ++failPaths; } }
    else if (!(c == 10 || c == 100 || c == 1000 || c == 10000)) return;
    std::string times = first ? std::string() : "  (x" + std::to_string(c) + ")";
    if (!ok) Log(std::string("FILE: ") + api + " FAILED (error " + std::to_string(err) + ") " + Narrow(path) + times);
    else Log(std::string("FILE: ") + api + " ok " + Narrow(path) + times);
}

static HANDLE WINAPI ShimCreateFileW(LPCWSTR n, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl)
{
    using Fn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateFileW"));
    std::wstring p = GameResolve(n);
    HANDLE h = real(p.c_str(), acc, share, sa, disp, flags, tmpl);
    DWORD e = GetLastError();
    LogFileResult("CreateFileW", p, h != INVALID_HANDLE_VALUE, e);
    SetLastError(e);
    return h;
}

static HANDLE WINAPI ShimCreateFileA(LPCSTR n, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl)
{
    return ShimCreateFileW(ToWide(n).c_str(), acc, share, sa, disp, flags, tmpl);
}

static HANDLE WINAPI ShimFindFirstFileW(LPCWSTR n, LPVOID data)
{
    using Fn = HANDLE(WINAPI*)(LPCWSTR, LPVOID);
    static Fn real = reinterpret_cast<Fn>(RealK32("FindFirstFileW"));
    std::wstring p = GameResolve(n);
    HANDLE h = real(p.c_str(), data);
    DWORD e = GetLastError();
    LogFileResult("FindFirstFileW", p, h != INVALID_HANDLE_VALUE, e);
    SetLastError(e);
    return h;
}

static HANDLE WINAPI ShimFindFirstFileA(LPCSTR n, LPVOID data)
{
    using Fn = HANDLE(WINAPI*)(LPCSTR, LPVOID);
    static Fn real = reinterpret_cast<Fn>(RealK32("FindFirstFileA"));
    std::string p = ToNarrow(GameResolve(ToWide(n).c_str()));
    HANDLE h = real(p.c_str(), data);
    DWORD e = GetLastError();
    LogFileResult("FindFirstFileA", ToWide(p.c_str()), h != INVALID_HANDLE_VALUE, e);
    SetLastError(e);
    return h;
}

static DWORD WINAPI ShimGetFileAttributesW(LPCWSTR n)
{
    using Fn = DWORD(WINAPI*)(LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("GetFileAttributesW"));
    std::wstring p = GameResolve(n);
    DWORD r = real(p.c_str());
    DWORD e = GetLastError();
    if (r == 0xFFFFFFFF) LogFileResult("GetFileAttributesW", p, false, e);
    SetLastError(e);
    return r;
}

static DWORD WINAPI ShimGetFileAttributesA(LPCSTR n) { return ShimGetFileAttributesW(ToWide(n).c_str()); }

static BOOL WINAPI ShimCreateDirectoryW(LPCWSTR n, LPSECURITY_ATTRIBUTES sa)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateDirectoryW"));
    std::wstring p = GameResolve(n);
    BOOL r = real(p.c_str(), sa);
    DWORD e = GetLastError();
    if (!r && e != ERROR_ALREADY_EXISTS) LogFileResult("CreateDirectoryW", p, false, e);
    SetLastError(e);
    return r;
}

static BOOL WINAPI ShimCreateDirectoryA(LPCSTR n, LPSECURITY_ATTRIBUTES sa) { return ShimCreateDirectoryW(ToWide(n).c_str(), sa); }

static BOOL WINAPI ShimDeleteFileW(LPCWSTR n)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("DeleteFileW"));
    return real(GameResolve(n).c_str());
}
static BOOL WINAPI ShimDeleteFileA(LPCSTR n) { return ShimDeleteFileW(ToWide(n).c_str()); }

static BOOL WINAPI ShimRemoveDirectoryW(LPCWSTR n)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("RemoveDirectoryW"));
    return real(GameResolve(n).c_str());
}

static BOOL WINAPI ShimMoveFileW(LPCWSTR a, LPCWSTR b)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR, LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("MoveFileW"));
    return real(GameResolve(a).c_str(), GameResolve(b).c_str());
}
static BOOL WINAPI ShimMoveFileA(LPCSTR a, LPCSTR b) { return ShimMoveFileW(ToWide(a).c_str(), ToWide(b).c_str()); }

static BOOL WINAPI ShimCopyFileW(LPCWSTR a, LPCWSTR b, BOOL failIfExists)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, BOOL);
    static Fn real = reinterpret_cast<Fn>(RealK32("CopyFileW"));
    return real(GameResolve(a).c_str(), GameResolve(b).c_str(), failIfExists);
}

static UINT WINAPI ShimGetPrivateProfileIntW(LPCWSTR sec, LPCWSTR key, INT def, LPCWSTR file)
{
    using Fn = UINT(WINAPI*)(LPCWSTR, LPCWSTR, INT, LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("GetPrivateProfileIntW"));
    UINT r = real ? real(sec, key, def, GameResolve(file).c_str()) : static_cast<UINT>(def);
    static int n = 0;
    if (n++ < 80) Log("INI int: [" + Narrow(sec ? sec : L"") + "] " + Narrow(key ? key : L"") + " = " + std::to_string(r) + " (default " + std::to_string(def) + ")");
    return r;
}

// ---- what the NS4 Modding API (a normal desktop DLL) needs from the system
static BOOL WINAPI ShimVirtualProtect(LPVOID a, SIZE_T n, DWORD prot, PDWORD old)
{
    // VirtualProtectFromApp wants whole pages (the desktop VirtualProtect rounds for you): log 99 showed error 487 for a 1-byte request.
    const ULONG_PTR page = 0xFFF;
    ULONG_PTR start = reinterpret_cast<ULONG_PTR>(a) & ~page;
    SIZE_T span = ((reinterpret_cast<ULONG_PTR>(a) + (n ? n : 1) + page) & ~page) - start;
    ULONG prev = 0;
    BOOL ok = VirtualProtectFromApp(reinterpret_cast<void*>(start), span, prot, &prev);
    DWORD err = ok ? 0 : GetLastError();
    bool fallback = false;
    if (!ok && prot == PAGE_EXECUTE_READWRITE)       // read+write+execute refused: plain read+write is enough for a patch (the API sets the old protection back afterwards)
    {
        ok = VirtualProtectFromApp(reinterpret_cast<void*>(start), span, PAGE_READWRITE, &prev);
        fallback = ok != FALSE;
    }
    if (ok && old) *old = prev;
    static int cnt = 0;
    if (cnt++ < 30 || !ok)
        Log("API: VirtualProtect(" + Hex(reinterpret_cast<ULONG_PTR>(a)) + ", " + std::to_string(n) + ", " + Hex(prot) + ") -> " +
            (ok ? (fallback ? "ok (as read+write, execute was refused: error " + std::to_string(err) + ")" : std::string("ok")) : "FAILED error " + std::to_string(err)));
    return ok;
}
static BOOL WINAPI ShimAllocConsole() { Log("API: AllocConsole ignored (no console here)"); return TRUE; }
static BOOL WINAPI ShimFreeConsole() { return TRUE; }
static UINT WINAPI ShimGetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file)
{
    if (key && _stricmp(key, "EnableConsole") == 0) { Log("API: EnableConsole forced to 0"); return 0; }
    std::wstring ws = sec ? ToWide(sec) : std::wstring(), wk = key ? ToWide(key) : std::wstring(), wf = file ? ToWide(file) : std::wstring();
    return ShimGetPrivateProfileIntW(ws.c_str(), wk.c_str(), def, wf.c_str());
}


static DWORD WINAPI ShimGetPrivateProfileStringW(LPCWSTR sec, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD size, LPCWSTR file)
{
    using Fn = DWORD(WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, DWORD, LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("GetPrivateProfileStringW"));
    DWORD r = 0;
    if (real) r = real(sec, key, def, out, size, GameResolve(file).c_str());
    else if (out && size) { out[0] = 0; }
    static int n = 0;
    if (n++ < 80) Log("INI str: [" + Narrow(sec ? sec : L"") + "] " + Narrow(key ? key : L"") + " = \"" + Narrow(out ? out : L"") + "\"");
    return r;
}

// Own INI writer, used when the system's WritePrivateProfileStringW is missing or fails (it can on this console): changes one "key=value" line
// inside [section] of a plain text file, adds the key or the section when absent, keeps every other line as it is.
static bool IniWriteOwn(std::wstring const& path, std::string const& sec, std::string const& key, std::string const& val)
{
    std::string text;
    { std::ifstream in(path, std::ios::binary); if (in) text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
    auto lower = [](std::string s) { for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return s; };
    auto trim = [](std::string s) { size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r"); return a == std::string::npos ? std::string() : s.substr(a, b - a + 1); };
    std::vector<std::string> lines; { size_t p = 0; while (p <= text.size()) { size_t e = text.find('\n', p); if (e == std::string::npos) { if (p < text.size()) lines.push_back(text.substr(p)); break; } lines.push_back(text.substr(p, e - p)); p = e + 1; } }
    for (auto& l : lines) if (!l.empty() && l.back() == '\r') l.pop_back();
    std::string wantSec = "[" + lower(sec) + "]", wantKey = lower(key);
    int secStart = -1, secEnd = static_cast<int>(lines.size()), keyAt = -1;
    for (int i = 0; i < static_cast<int>(lines.size()); ++i)
    {
        std::string t = trim(lines[i]);
        if (!t.empty() && t[0] == '[') { if (secStart >= 0) { secEnd = i; break; } if (lower(t) == wantSec) secStart = i; continue; }
        if (secStart >= 0 && keyAt < 0) { size_t eq = t.find('='); if (eq != std::string::npos && lower(trim(t.substr(0, eq))) == wantKey) keyAt = i; }
    }
    std::string newLine = key + "=" + val;
    if (keyAt >= 0) lines[keyAt] = newLine;
    else if (secStart >= 0) { int at = secEnd; while (at > secStart + 1 && trim(lines[at - 1]).empty()) --at; lines.insert(lines.begin() + at, newLine); }
    else { if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back(""); lines.push_back("[" + sec + "]"); lines.push_back(newLine); }
    std::string out; for (auto const& l : lines) out += l + "\r\n";
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    if (!o) return false;
    o << out;
    return static_cast<bool>(o);
}

static BOOL WINAPI ShimWritePrivateProfileStringW(LPCWSTR sec, LPCWSTR key, LPCWSTR val, LPCWSTR file)
{
    using Fn = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("WritePrivateProfileStringW"));
    std::wstring path = GameResolve(file);
    BOOL ok = real ? real(sec, key, val, path.c_str()) : FALSE;
    DWORD err = ok ? 0 : GetLastError();
    bool own = false;
    if (!ok && sec && key && val) { own = IniWriteOwn(path, Narrow(sec), Narrow(key), Narrow(val)); ok = own ? TRUE : FALSE; }
    static int n = 0;
    if (n++ < 60) Log("INI write: [" + Narrow(sec ? sec : L"") + "] " + Narrow(key ? key : L"") + " = " + Narrow(val ? val : L"") + " in " + Narrow(path) +
                      (own ? " (system call failed, error " + std::to_string(err) + "; own writer ok)" : ok ? " -> ok" : " -> FAILED (error " + std::to_string(err) + ")"));
    return ok;
}

static BOOL WINAPI ShimWritePrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR val, LPCSTR file)
{
    auto w = [](LPCSTR a) { return a ? ToWide(a) : std::wstring(); };
    std::wstring ws = w(sec), wk = w(key), wv = w(val), wf = w(file);
    return ShimWritePrivateProfileStringW(sec ? ws.c_str() : nullptr, key ? wk.c_str() : nullptr, val ? wv.c_str() : nullptr, wf.c_str());
}

static DWORD CopyOut(std::wstring const& s, LPWSTR buf, DWORD size)
{
    if (!buf || size == 0) return static_cast<DWORD>(s.size() + 1);
    size_t n = std::min<size_t>(s.size(), size - 1);
    memcpy(buf, s.c_str(), n * sizeof(wchar_t));
    buf[n] = 0;
    return static_cast<DWORD>(n);
}

static DWORD WINAPI ShimGetCurrentDirectoryW(DWORD size, LPWSTR buf) { return CopyOut(kGameDir, buf, size); }
static DWORD WINAPI ShimGetCurrentDirectoryA(DWORD size, LPSTR buf)
{
    std::string s = ToNarrow(kGameDir);
    if (!buf || size == 0) return static_cast<DWORD>(s.size() + 1);
    size_t n = std::min<size_t>(s.size(), size - 1);
    memcpy(buf, s.c_str(), n);
    buf[n] = 0;
    return static_cast<DWORD>(n);
}
static BOOL WINAPI ShimSetCurrentDirectoryW(LPCWSTR) { return TRUE; }
static BOOL WINAPI ShimSetCurrentDirectoryA(LPCSTR) { return TRUE; }

// ------------------------------------------------------------------ process / module info
static std::wstring ModulePathFor(HMODULE h, bool& ours)
{
    ours = true;
    if (!h) return kGameExe;
    if (Module* m = FindModuleByBase(h))
    {
        if (!m->isDll) return kGameExe;
        return std::wstring(kGameDir) + L"\\" + std::wstring(m->name.begin(), m->name.end());
    }
    ours = false;
    return L"";
}

static DWORD WINAPI ShimGetModuleFileNameW(HMODULE h, LPWSTR buf, DWORD size)
{
    bool ours;
    std::wstring p = ModulePathFor(h, ours);
    if (ours) return CopyOut(p, buf, size);
    using Fn = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);
    static Fn real = reinterpret_cast<Fn>(RealK32("GetModuleFileNameW"));
    return real ? real(h, buf, size) : 0;
}

static DWORD WINAPI ShimGetModuleFileNameA(HMODULE h, LPSTR buf, DWORD size)
{
    bool ours;
    std::wstring p = ModulePathFor(h, ours);
    if (ours)
    {
        std::string s = ToNarrow(p);
        if (!buf || size == 0) return static_cast<DWORD>(s.size() + 1);
        size_t n = std::min<size_t>(s.size(), size - 1);
        memcpy(buf, s.c_str(), n);
        buf[n] = 0;
        return static_cast<DWORD>(n);
    }
    using Fn = DWORD(WINAPI*)(HMODULE, LPSTR, DWORD);
    static Fn real = reinterpret_cast<Fn>(RealK32("GetModuleFileNameA"));
    return real ? real(h, buf, size) : 0;
}

static LPWSTR WINAPI ShimGetCommandLineW()
{
    static std::wstring s = std::wstring(L"\"") + kGameExe + L"\"";
    return &s[0];
}
static LPSTR WINAPI ShimGetCommandLineA()
{
    static std::string s = "\"" + ToNarrow(kGameExe) + "\"";
    return &s[0];
}

static VOID WINAPI ShimExitProcess(UINT code)
{
    Log("GAME called ExitProcess(" + std::to_string(code) + ")");
    ShimExitThread(code);
}

static BOOL WINAPI ShimTerminateProcess(HANDLE h, UINT code)
{
    if (h == reinterpret_cast<HANDLE>(-1) || h == GetCurrentProcess())
    {
        Log("GAME called TerminateProcess(self, " + std::to_string(code) + ")");
        ShimExitThread(code);
    }
    using Fn = BOOL(WINAPI*)(HANDLE, UINT);
    static Fn real = reinterpret_cast<Fn>(RealK32("TerminateProcess"));
    return real ? real(h, code) : FALSE;
}

// The CRT uses __fastfail (kills the process with no trace) when this says "available".
// Saying "no" makes it go through UnhandledExceptionFilter + TerminateProcess, which we can log.
static BOOL WINAPI ShimIsProcessorFeaturePresent(DWORD feature)
{
    if (feature == 23) return FALSE;                  // PF_FASTFAIL_AVAILABLE
    return IsProcessorFeaturePresent(feature);
}

static LONG WINAPI ShimUnhandledExceptionFilter(EXCEPTION_POINTERS* ep)
{
    if (ep && ep->ExceptionRecord)
        Log("GAME UnhandledExceptionFilter: code " + Hex(ep->ExceptionRecord->ExceptionCode) + " at " +
            DescribeAny(reinterpret_cast<ULONG_PTR>(ep->ExceptionRecord->ExceptionAddress)));
    return EXCEPTION_EXECUTE_HANDLER;
}

// ---------------------------------------------------------------- big allocations: diagnostics + optional lazy commit
// UWP counts COMMITTED memory against the ~5 GiB limit, not touched memory. A game that commits a huge pool at start
// (cheap on desktop) can hit the limit early. With Storm4\\lazycommit.txt present, big commit requests are only RESERVED here
// and committed 1 MiB at a time when the game first touches them (exception handler in main.cpp).
static bool g_lazyOn = false;
struct LazyRange { ULONG_PTR base; SIZE_T size; DWORD prot; uint8_t* done; };   // done[i] = 1 MiB chunk i is committed
static std::vector<LazyRange> g_lazy;
static SRWLOCK g_lazyLock = SRWLOCK_INIT;
static std::atomic<long long> g_vaCommitMiB{ 0 }, g_lazyReservedMiB{ 0 }, g_lazyTouchedMiB{ 0 };

// Smallest allocation that is only reserved (committed lazily): config.ini [xboxHost] lazyMB (16, 20 or 32; 32 is the value that was known to work).
static SIZE_T LazyMinBytes()
{
    static SIZE_T v = 0;
    if (!v)
    {
        v = static_cast<SIZE_T>(g_cfg.lazyMB > 0 ? g_cfg.lazyMB : 32) << 20;      // from the settings screen / config.ini [xboxHost] lazyMB
        Log("DIAG: lazy commit threshold is " + std::to_string(v >> 20) + " MiB");
    }
    return v;
}

static LPVOID WINAPI ShimVirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD prot)
{
    bool wantsCommit = (type & MEM_COMMIT) != 0;
    bool exec = (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
    ULONG_PTR from = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    if (size >= (64u << 20)) { g_trimSetAt = GetTickCount64(); g_trimPending = true; }     // a level is probably loading: clean up afterwards
    if (g_lazyOn && !addr && wantsCommit && (type & MEM_RESERVE) && !exec && size >= LazyMinBytes())
    {
        void* p = VirtualAllocFromApp(nullptr, size, MEM_RESERVE, prot);
        if (p)
        {
            AcquireSRWLockExclusive(&g_lazyLock);
            g_lazy.push_back({ reinterpret_cast<ULONG_PTR>(p), size, prot, new uint8_t[(size >> 20) + 2]() });
            ReleaseSRWLockExclusive(&g_lazyLock);
            g_lazyReservedMiB += static_cast<long long>(size >> 20);
            Log("VA: LAZY reserve " + std::to_string(size >> 20) + " MiB -> " + Hex(reinterpret_cast<ULONG_PTR>(p)) + " from " + DescribeAny(from));
            return p;
        }
    }
    void* p = VirtualAllocFromApp(addr, size, type, prot);
    if (!p && exec && wantsCommit)
    {
        // UWP: executable pages must be created as RW and then switched (the Modding API asks for RWX trampolines, maybe at a fixed address)
        void* q = VirtualAllocFromApp(addr, size, type, PAGE_READWRITE);
        if (!q && addr) q = VirtualAllocFromApp(nullptr, size, type, PAGE_READWRITE);
        if (q)
        {
            ULONG oldp = 0;
            if (VirtualProtectFromApp(q, size, prot, &oldp)) p = q;
        }
        Log("VA: exec alloc " + std::to_string(size) + " B prot " + Hex(prot) + (addr ? " (fixed " + Hex(reinterpret_cast<ULONG_PTR>(addr)) + ")" : "") +
            " -> " + Hex(reinterpret_cast<ULONG_PTR>(p)) + " from " + DescribeAny(from));
    }
    if (!p) Log("VA: FAILED " + std::to_string(size) + " B type " + Hex(type) + " prot " + Hex(prot) + " err " + std::to_string(GetLastError()) + " from " + DescribeAny(from));
    if (p && wantsCommit) g_vaCommitMiB += static_cast<long long>(size >> 20);
    if (size >= (16u << 20))
        Log("VA: " + std::to_string(size >> 20) + " MiB type " + Hex(type) + " prot " + Hex(prot) + (addr ? " (fixed)" : "") +
            " -> " + Hex(reinterpret_cast<ULONG_PTR>(p)) + " from " + DescribeAny(from));
    return p;
}

static BOOL WINAPI ShimVirtualFree(LPVOID a, SIZE_T size, DWORD type)
{
    using Fn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD);
    static Fn real = reinterpret_cast<Fn>(RealK32("VirtualFree"));
    if (g_lazyOn && (type & MEM_DECOMMIT) && a)
    {
        // The game gave pages back: forget the "committed" flag of every chunk it touches so the next access commits it again.
        ULONG_PTR s0 = reinterpret_cast<ULONG_PTR>(a), e0 = s0 + (size ? size : 1);
        AcquireSRWLockExclusive(&g_lazyLock);
        for (auto& x : g_lazy)
        {
            if (e0 <= x.base || s0 >= x.base + x.size) continue;
            ULONG_PTR lo = s0 > x.base ? s0 : x.base, hi = e0 < x.base + x.size ? e0 : x.base + x.size;
            for (ULONG_PTR c = (lo - x.base) >> 20; c <= (hi - 1 - x.base) >> 20; ++c) x.done[c] = 0;
        }
        ReleaseSRWLockExclusive(&g_lazyLock);
    }
    if (g_lazyOn && (type & MEM_RELEASE))
    {
        AcquireSRWLockExclusive(&g_lazyLock);
        for (size_t i = 0; i < g_lazy.size(); ++i)
            if (g_lazy[i].base == reinterpret_cast<ULONG_PTR>(a)) { g_lazy.erase(g_lazy.begin() + i); break; }
        ReleaseSRWLockExclusive(&g_lazyLock);
    }
    return real ? real(a, size, type) : FALSE;
}

// Commit the 1 MiB chunk that contains address a (if a lies in a lazy range). Safe to call many times.
static bool LazyCommit(ULONG_PTR a, bool fromFault = false)
{
    if (!g_lazyOn) return false;
    LazyRange r{}; bool found = false;
    AcquireSRWLockShared(&g_lazyLock);
    for (auto const& x : g_lazy) if (a >= x.base && a < x.base + x.size) { r = x; found = true; break; }
    ReleaseSRWLockShared(&g_lazyLock);
    if (!found) return false;
    const ULONG_PTR chunk = 1u << 20;
    size_t idx = static_cast<size_t>((a - r.base) >> 20);
    if (r.done[idx])
    {
        // Not-fault callers (ReadFile precommit): nothing to do. For a real fault the flag can be stale: the game may have
        // MEM_DECOMMITed part of the chunk (or pages were trimmed) and touches it again. Ask the OS what the page really is.
        if (!fromFault) return true;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) || mbi.State == MEM_COMMIT)
            return false;                 // really committed: the fault is not ours (returning true would loop forever)
        // reserved/free page inside our range: fall through and commit the chunk again (committing committed pages is harmless)
    }
    ULONG_PTR b = a & ~(chunk - 1);
    if (b < r.base) b = r.base;
    SIZE_T n = static_cast<SIZE_T>(chunk);
    if (b + n > r.base + r.size) n = r.base + r.size - b;
    void* p = VirtualAllocFromApp(reinterpret_cast<void*>(b), n, MEM_COMMIT, r.prot);
    if (p) { r.done[idx] = 1; g_lazyTouchedMiB += static_cast<long long>(n >> 20); }
    return p != nullptr;
}

// The kernel does not call our exception handler: a buffer handed to ReadFile must be committed first.
static void LazyPrecommit(const void* ptr, SIZE_T len)
{
    if (!g_lazyOn || !ptr || !len) return;
    ULONG_PTR a = reinterpret_cast<ULONG_PTR>(ptr), e = a + len;
    for (ULONG_PTR x = a; x < e; x = (x + (1u << 20)) & ~static_cast<ULONG_PTR>((1u << 20) - 1))
        LazyCommit(x);
    LazyCommit(e - 1);
}

static BOOL WINAPI ShimReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov)
{
    using Fn = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
    static Fn real = reinterpret_cast<Fn>(RealK32("ReadFile"));
    LazyPrecommit(buf, n);
    return real ? real(h, buf, n, got, ov) : FALSE;
}

// Lazily reserved blocks must look committed to a program that checks with VirtualQuery.
static SIZE_T WINAPI ShimVirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION mbi, SIZE_T len)
{
    using Fn = SIZE_T(WINAPI*)(LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
    static Fn real = reinterpret_cast<Fn>(RealK32("VirtualQuery"));
    SIZE_T r = real ? real(addr, mbi, len) : 0;
    if (!g_lazyOn || !r || !mbi) return r;
    ULONG_PTR a = reinterpret_cast<ULONG_PTR>(addr);
    LazyRange x{}; bool found = false;
    AcquireSRWLockShared(&g_lazyLock);
    for (auto const& y : g_lazy) if (a >= y.base && a < y.base + y.size) { x = y; found = true; break; }
    ReleaseSRWLockShared(&g_lazyLock);
    if (found)
    {
        ULONG_PTR pg = a & ~static_cast<ULONG_PTR>(0xFFF);
        mbi->BaseAddress = reinterpret_cast<PVOID>(pg);
        mbi->AllocationBase = reinterpret_cast<PVOID>(x.base);
        mbi->AllocationProtect = x.prot;
        mbi->RegionSize = x.base + x.size - pg;
        mbi->State = MEM_COMMIT;
        mbi->Protect = x.prot;
        mbi->Type = MEM_PRIVATE;
    }
    return r;
}

// ---------------------------------------------------------------- CPU placement diagnostics
// The game pins threads with SetThreadAffinityMask using PC core numbers. On the console some cores belong to the system,
// so a pinned thread can end up fighting another one. We log the requests and let the OS place threads freely.
static DWORD_PTR WINAPI ShimSetThreadAffinityMask(HANDLE h, DWORD_PTR mask)
{
    using Fn = DWORD_PTR(WINAPI*)(HANDLE, DWORD_PTR);
    using GetPam = BOOL(WINAPI*)(HANDLE, PDWORD_PTR, PDWORD_PTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("SetThreadAffinityMask"));
    static GetPam gp = reinterpret_cast<GetPam>(RealK32("GetProcessAffinityMask"));
    static int n = 0;
    DWORD_PTR proc = 0, sys = 0;
    if (gp) gp(GetCurrentProcess(), &proc, &sys);
    if (n++ < 12) Log("CPU: SetThreadAffinityMask(" + Hex(mask) + ") process mask " + Hex(proc) + " system mask " + Hex(sys) + " -> ignored (reset to process mask)");
    if (!real || !proc) return real ? real(h, mask) : 0;
    return real(h, proc);
}

static BOOL WINAPI ShimSetThreadPriority(HANDLE h, int prio)
{
    using Fn = BOOL(WINAPI*)(HANDLE, int);
    static Fn real = reinterpret_cast<Fn>(RealK32("SetThreadPriority"));
    static int n = 0;
    if (n++ < 12) Log("CPU: SetThreadPriority(" + std::to_string(prio) + ")");
    return real ? real(h, prio) : TRUE;
}

// ---------------------------------------------------------------- who creates and who signals the events/semaphores the game waits on
struct SigInfo { ULONG_PTR creator = 0; DWORD signals = 0; ULONG_PTR lastFrom = 0; const char* kind = ""; };
static std::mutex g_sigMu;
static std::map<HANDLE, SigInfo> g_sig;

static void SigCreated(HANDLE h, const char* kind, ULONG_PTR from)
{
    if (!h) return;
    std::lock_guard<std::mutex> lk(g_sigMu);
    SigInfo s; s.creator = from; s.kind = kind;
    g_sig[h] = s;
}

static void SigSignaled(HANDLE h, ULONG_PTR from)
{
    std::lock_guard<std::mutex> lk(g_sigMu);
    auto it = g_sig.find(h);
    if (it != g_sig.end()) { ++it->second.signals; it->second.lastFrom = from; }
}

static std::string SigDescribe(HANDLE h)
{
    SigInfo s; bool found = false;
    {
        std::lock_guard<std::mutex> lk(g_sigMu);
        auto it = g_sig.find(h);
        if (it != g_sig.end()) { s = it->second; found = true; }
    }
    if (!found) return "(not an event/semaphore created by the game)";
    std::string r = std::string("(") + s.kind + " created at " + DescribeAny(s.creator) + ", signaled " + std::to_string(s.signals) + "x";
    if (s.signals) r += ", last from " + DescribeAny(s.lastFrom);
    return r + ")";
}

static HANDLE WINAPI ShimCreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name)
{
    using Fn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateEventA"));
    HANDLE h = real ? real(sa, manual, initial, name) : nullptr;
    DWORD e = GetLastError();
    SigCreated(h, "event", reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    SetLastError(e);
    return h;
}

static HANDLE WINAPI ShimCreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name)
{
    using Fn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateEventW"));
    HANDLE h = real ? real(sa, manual, initial, name) : nullptr;
    DWORD e = GetLastError();
    SigCreated(h, "event", reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    SetLastError(e);
    return h;
}

static HANDLE WINAPI ShimCreateEventExA(LPSECURITY_ATTRIBUTES sa, LPCSTR name, DWORD flags, DWORD access)
{
    using Fn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, LPCSTR, DWORD, DWORD);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateEventExA"));
    HANDLE h = real ? real(sa, name, flags, access) : nullptr;
    DWORD e = GetLastError();
    SigCreated(h, "event", reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    SetLastError(e);
    return h;
}

static HANDLE WINAPI ShimCreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG maxCount, LPCSTR name)
{
    using Fn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, LONG, LONG, LPCSTR);
    static Fn real = reinterpret_cast<Fn>(RealK32("CreateSemaphoreA"));
    HANDLE h = real ? real(sa, initial, maxCount, name) : nullptr;
    DWORD e = GetLastError();
    SigCreated(h, "semaphore", reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    SetLastError(e);
    return h;
}

static BOOL WINAPI ShimSetEvent(HANDLE h)
{
    using Fn = BOOL(WINAPI*)(HANDLE);
    static Fn real = reinterpret_cast<Fn>(RealK32("SetEvent"));
    SigSignaled(h, reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    return real ? real(h) : FALSE;
}

static BOOL WINAPI ShimReleaseSemaphore(HANDLE h, LONG n, LPLONG prev)
{
    using Fn = BOOL(WINAPI*)(HANDLE, LONG, LPLONG);
    static Fn real = reinterpret_cast<Fn>(RealK32("ReleaseSemaphore"));
    SigSignaled(h, reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
    return real ? real(h, n, prev) : FALSE;
}

static BOOL WINAPI ShimCloseHandle(HANDLE h)
{
    using Fn = BOOL(WINAPI*)(HANDLE);
    static Fn real = reinterpret_cast<Fn>(RealK32("CloseHandle"));
    {
        std::lock_guard<std::mutex> lk(g_sigMu);
        g_sig.erase(h);
    }
    return real ? real(h) : FALSE;
}

// ---------------------------------------------------------------- polling diagnostics: who sleeps / waits with a timeout, and how often
// Exact caller addresses (no stack guessing). DumpPollers() prints the busiest callers and starts a new counting window.
struct PollStat { DWORD calls = 0; ULONGLONG totalMs = 0; DWORD tid = 0; };
static std::mutex g_pollMu;
static std::map<std::pair<ULONG_PTR, char>, PollStat> g_poll;

static void PollNote(ULONG_PTR from, DWORD ms, char kind)
{
    std::lock_guard<std::mutex> lk(g_pollMu);
    PollStat& p = g_poll[{ from, kind }];
    ++p.calls; p.totalMs += (ms == INFINITE ? 0 : ms); p.tid = GetCurrentThreadId();
}

static void DumpPollers()
{
    std::vector<std::pair<std::pair<ULONG_PTR, char>, PollStat>> v;
    {
        std::lock_guard<std::mutex> lk(g_pollMu);
        for (auto const& kv : g_poll) v.push_back(kv);
        g_poll.clear();
    }
    std::sort(v.begin(), v.end(), [](auto const& a, auto const& b) { return a.second.calls > b.second.calls; });
    Log("POLL: " + std::to_string(v.size()) + " distinct callers in this window (S = Sleep, W = wait with timeout), busiest first");
    for (size_t i = 0; i < v.size() && i < 14; ++i)
        Log(std::string("POLL: ") + v[i].first.second + " from " + DescribeAny(v[i].first.first) + "  calls " + std::to_string(v[i].second.calls) +
            "  avg " + std::to_string(v[i].second.calls ? v[i].second.totalMs / v[i].second.calls : 0) + " ms  last thread " + std::to_string(v[i].second.tid));
}

static VOID WINAPI ShimSleep(DWORD ms)
{
    using Fn = VOID(WINAPI*)(DWORD);
    static Fn real = reinterpret_cast<Fn>(RealK32("Sleep"));
    PollNote(reinterpret_cast<ULONG_PTR>(_ReturnAddress()), ms, 'S');
    if (real) real(ms);
}

static DWORD WINAPI ShimSleepEx(DWORD ms, BOOL alertable)
{
    using Fn = DWORD(WINAPI*)(DWORD, BOOL);
    static Fn real = reinterpret_cast<Fn>(RealK32("SleepEx"));
    PollNote(reinterpret_cast<ULONG_PTR>(_ReturnAddress()), ms, 'S');
    return real ? real(ms, alertable) : 0;
}

// ---------------------------------------------------------------- wait diagnostics
// Behaviour is unchanged. A wait of 4 s or more is cut into 4 s slices and logged once per (caller, handle), so a deadlock
// shows WHICH object the game never gets. Short waits go straight to the real function.
static void LogLongWait(const char* api, ULONG_PTR caller, std::string const& what, ULONGLONG ms)
{
    static std::mutex mu;
    static std::map<std::pair<ULONG_PTR, std::string>, int> seen;
    static int logged = 0;
    std::lock_guard<std::mutex> lk(mu);
    if (logged >= 100) return;
    if (!seen.insert({ { caller, what }, 1 }).second) return;
    ++logged;
    Log(std::string("WAIT: ") + api + " " + what + " waited " + std::to_string(ms / 1000) + " s, called from " + DescribeAny(caller) + ", thread " + std::to_string(GetCurrentThreadId()));
}

static DWORD WaitOneImpl(HANDLE h, DWORD ms, BOOL alertable, ULONG_PTR caller)
{
    using Fn = DWORD(WINAPI*)(HANDLE, DWORD, BOOL);
    static Fn real = reinterpret_cast<Fn>(RealK32("WaitForSingleObjectEx"));
    if (!real) return WAIT_FAILED;
    if (ms != INFINITE && ms <= 4000) { PollNote(caller, ms, 'W'); return real(h, ms, alertable); }
    ULONGLONG t0 = GetTickCount64();
    for (;;)
    {
        ULONGLONG el = GetTickCount64() - t0;
        DWORD slice = 4000;
        if (ms != INFINITE)
        {
            if (el >= ms) return WAIT_TIMEOUT;
            if (ms - el < slice) slice = static_cast<DWORD>(ms - el);
        }
        DWORD r = real(h, slice, alertable);
        if (r != WAIT_TIMEOUT) return r;
        ULONGLONG w = GetTickCount64() - t0;
        if (ms != INFINITE && w >= ms) return WAIT_TIMEOUT;
        if (w >= 4000) LogLongWait("WaitForSingleObject", caller, "handle " + Hex(reinterpret_cast<ULONG_PTR>(h)) + (GetThreadId(h) ? " (a thread)" : " " + SigDescribe(h)), w);
    }
}

static DWORD WaitManyImpl(DWORD n, const HANDLE* hs, BOOL all, DWORD ms, BOOL alertable, ULONG_PTR caller)
{
    using Fn = DWORD(WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD, BOOL);
    static Fn real = reinterpret_cast<Fn>(RealK32("WaitForMultipleObjectsEx"));
    if (!real) return WAIT_FAILED;
    if (ms != INFINITE && ms <= 4000) return real(n, hs, all, ms, alertable);
    ULONGLONG t0 = GetTickCount64();
    for (;;)
    {
        ULONGLONG el = GetTickCount64() - t0;
        DWORD slice = 4000;
        if (ms != INFINITE)
        {
            if (el >= ms) return WAIT_TIMEOUT;
            if (ms - el < slice) slice = static_cast<DWORD>(ms - el);
        }
        DWORD r = real(n, hs, all, slice, alertable);
        if (r != WAIT_TIMEOUT) return r;
        ULONGLONG w = GetTickCount64() - t0;
        if (ms != INFINITE && w >= ms) return WAIT_TIMEOUT;
        if (w >= 4000)
        {
            std::string what = std::to_string(n) + std::string(all ? " handles (all):" : " handles (any):");
            for (DWORD i = 0; i < n && i < 4; ++i) what += " " + Hex(reinterpret_cast<ULONG_PTR>(hs[i]));
            LogLongWait("WaitForMultipleObjects", caller, what, w);
        }
    }
}

static DWORD WINAPI ShimWaitForSingleObject(HANDLE h, DWORD ms) { return WaitOneImpl(h, ms, FALSE, reinterpret_cast<ULONG_PTR>(_ReturnAddress())); }
static DWORD WINAPI ShimWaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL a) { return WaitOneImpl(h, ms, a, reinterpret_cast<ULONG_PTR>(_ReturnAddress())); }
static DWORD WINAPI ShimWaitForMultipleObjects(DWORD n, const HANDLE* hs, BOOL all, DWORD ms) { return WaitManyImpl(n, hs, all, ms, FALSE, reinterpret_cast<ULONG_PTR>(_ReturnAddress())); }
static DWORD WINAPI ShimWaitForMultipleObjectsEx(DWORD n, const HANDLE* hs, BOOL all, DWORD ms, BOOL a) { return WaitManyImpl(n, hs, all, ms, a, reinterpret_cast<ULONG_PTR>(_ReturnAddress())); }

static VOID WINAPI ShimGetSystemInfo(LPSYSTEM_INFO si)
{
    GetSystemInfo(si);
    static bool once = false;
    if (!once && si) { once = true; Log("CPU: GetSystemInfo reports " + std::to_string(si->dwNumberOfProcessors) + " processors, mask " + Hex(si->dwActiveProcessorMask)); }
}

// Audio engine diagnostics: which COM objects does the game create (XAudio2 / MMDevice / ...)?
static HRESULT WINAPI ShimCoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out)
{
    HRESULT hr = Xa27CoCreate(clsid, outer, ctx, iid, out);     // XAudio2 2.7 requests are answered by our look-alike
    static int n = 0;
    if (n++ < 40)
    {
        wchar_t c[48] = {}, i[48] = {};
        StringFromGUID2(clsid, c, 48);
        StringFromGUID2(iid, i, 48);
        Log("COM: CoCreateInstance " + Narrow(c) + " iid " + Narrow(i) + " -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
    }
    return hr;
}

// ------------------------------------------------------------------ Direct3D
static HRESULT WINAPI ShimD3D11CreateDevice(void* adapter, UINT driverType, HMODULE soft, UINT flags, const void* levels, UINT nLevels,
                                            UINT sdk, void** dev, void* outLevel, void** ctx)
{
    using Fn = HRESULT(WINAPI*)(void*, UINT, HMODULE, UINT, const void*, UINT, UINT, void**, void*, void**);
    static Fn real = nullptr;
    if (!real)
    {
        std::string used;
        HMODULE d = TryLoadSystemDll("d3d11.dll", used);
        if (d) real = reinterpret_cast<Fn>(GetProcAddress(d, "D3D11CreateDevice"));
    }
    if (!real) return E_FAIL;
    std::string lv;
    if (levels && nLevels)
    {
        auto L = static_cast<const UINT*>(levels);
        for (UINT i = 0; i < nLevels && i < 6; ++i) lv += " " + Hex(L[i]);
    }
    Log("D3D: game calls D3D11CreateDevice: adapter=" + Hex(reinterpret_cast<ULONG_PTR>(adapter)) + " driver=" + std::to_string(driverType) +
        " flags=" + Hex(flags) + " levels=" + std::to_string(nLevels) + ":" + lv + " sdk=" + std::to_string(sdk) +
        " outDevice=" + Hex(reinterpret_cast<ULONG_PTR>(dev)) + " outLevel=" + Hex(reinterpret_cast<ULONG_PTR>(outLevel)) +
        " outContext=" + Hex(reinterpret_cast<ULONG_PTR>(ctx)));
    UINT f = flags & ~0x2u;   // no debug layer on the console
    HRESULT hr = real(adapter, driverType, soft, f, levels, nLevels, sdk, dev, outLevel, ctx);
    Log("D3D: D3D11CreateDevice(driver " + std::to_string(driverType) + ", flags " + Hex(flags) + ") -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
    if (SUCCEEDED(hr) && dev && *dev) HookGameDevice(*dev);
    return hr;
}

// ------------------------------------------------------------------ lookup
static void* GameShimLookup(const char* name)
{
    struct Entry { const char* n; void* p; };
    static const Entry table[] = {
        // user32
        { "RegisterClassExW", reinterpret_cast<void*>(&ShimRegisterClassExW) },
        { "UnregisterClassW", reinterpret_cast<void*>(&ShimUnregisterClassW) },
        { "CreateWindowExW", reinterpret_cast<void*>(&ShimCreateWindowExW) },
        { "DestroyWindow", reinterpret_cast<void*>(&ShimDestroyWindow) },
        { "ShowWindow", reinterpret_cast<void*>(&ShimShowWindow) },
        { "PeekMessageW", reinterpret_cast<void*>(&ShimPeekMessageW) },
        { "TranslateMessage", reinterpret_cast<void*>(&ShimTranslateMessage) },
        { "DispatchMessageW", reinterpret_cast<void*>(&ShimDispatchMessageW) },
        { "DefWindowProcW", reinterpret_cast<void*>(&ShimDefWindowProcW) },
        { "SendMessageW", reinterpret_cast<void*>(&ShimSendMessageW) },
        { "PostQuitMessage", reinterpret_cast<void*>(&ShimPostQuitMessage) },
        { "SetWindowLongW", reinterpret_cast<void*>(&ShimSetWindowLongW) },
        { "SetWindowTextW", reinterpret_cast<void*>(&ShimSetWindowTextW) },
        { "SetFocus", reinterpret_cast<void*>(&ShimSetFocus) },
        { "SetForegroundWindow", reinterpret_cast<void*>(&ShimSetForegroundWindow) },
        { "GetActiveWindow", reinterpret_cast<void*>(&ShimGetActiveWindow) },
        { "AdjustWindowRect", reinterpret_cast<void*>(&ShimAdjustWindowRect) },
        { "GetCursorPos", reinterpret_cast<void*>(&ShimGetCursorPos) },
        { "ScreenToClient", reinterpret_cast<void*>(&ShimScreenToClient) },
        { "ShowCursor", reinterpret_cast<void*>(&ShimShowCursor) },
        { "LoadCursorW", reinterpret_cast<void*>(&ShimLoadCursorW) },
        { "LoadIconW", reinterpret_cast<void*>(&ShimLoadIconW) },
        { "LoadStringW", reinterpret_cast<void*>(&ShimLoadStringW) },
        { "MessageBoxA", reinterpret_cast<void*>(&ShimMessageBoxA) },
        { "MessageBoxW", reinterpret_cast<void*>(&ShimMessageBoxW) },
        { "EnumDisplaySettingsW", reinterpret_cast<void*>(&ShimEnumDisplaySettingsW) },
        { "ChangeDisplaySettingsW", reinterpret_cast<void*>(&ShimChangeDisplaySettingsW) },
        { "BeginPaint", reinterpret_cast<void*>(&ShimBeginPaint) },
        { "EndPaint", reinterpret_cast<void*>(&ShimEndPaint) },
        { "SetWindowsHookExW", reinterpret_cast<void*>(&ShimSetWindowsHookExW) },
        { "UnhookWindowsHookEx", reinterpret_cast<void*>(&ShimUnhookWindowsHookEx) },
        { "CallNextHookEx", reinterpret_cast<void*>(&ShimCallNextHookEx) },
        { "RegisterRawInputDevices", reinterpret_cast<void*>(&ShimRegisterRawInputDevices) },
        { "GetRawInputData", reinterpret_cast<void*>(&ShimGetRawInputData) },
        { "GetRawInputDeviceInfoW", reinterpret_cast<void*>(&ShimGetRawInputDeviceInfoW) },
        { "GetKeyState", reinterpret_cast<void*>(&ShimGetKeyState) },
        { "MapVirtualKeyW", reinterpret_cast<void*>(&ShimMapVirtualKeyW) },
        { "GetKeyNameTextA", reinterpret_cast<void*>(&ShimGetKeyNameTextA) },
        { "SetRect", reinterpret_cast<void*>(&ShimSetRect) },
        // gdi32, imm32
        { "GetStockObject", reinterpret_cast<void*>(&ShimGetStockObject) },
        { "ImmGetContext", reinterpret_cast<void*>(&ShimImmGetContext) },
        { "ImmAssociateContext", reinterpret_cast<void*>(&ShimImmAssociateContext) },
        { "ImmReleaseContext", reinterpret_cast<void*>(&ShimImmReleaseContext) },
        { "ImmGetOpenStatus", reinterpret_cast<void*>(&ShimImmGetOpenStatus) },
        { "ImmGetCompositionStringW", reinterpret_cast<void*>(&ShimImmGetCompositionStringW) },
        { "ImmCreateContext", reinterpret_cast<void*>(&ShimImmCreateContext) },
        { "ImmDestroyContext", reinterpret_cast<void*>(&ShimImmDestroyContext) },
        // kernel32: files
        { "CreateFileW", reinterpret_cast<void*>(&ShimCreateFileW) },
        { "CreateFileA", reinterpret_cast<void*>(&ShimCreateFileA) },
        { "FindFirstFileW", reinterpret_cast<void*>(&ShimFindFirstFileW) },
        { "FindFirstFileA", reinterpret_cast<void*>(&ShimFindFirstFileA) },
        { "GetFileAttributesW", reinterpret_cast<void*>(&ShimGetFileAttributesW) },
        { "GetFileAttributesA", reinterpret_cast<void*>(&ShimGetFileAttributesA) },
        { "CreateDirectoryW", reinterpret_cast<void*>(&ShimCreateDirectoryW) },
        { "CreateDirectoryA", reinterpret_cast<void*>(&ShimCreateDirectoryA) },
        { "DeleteFileW", reinterpret_cast<void*>(&ShimDeleteFileW) },
        { "DeleteFileA", reinterpret_cast<void*>(&ShimDeleteFileA) },
        { "RemoveDirectoryW", reinterpret_cast<void*>(&ShimRemoveDirectoryW) },
        { "MoveFileW", reinterpret_cast<void*>(&ShimMoveFileW) },
        { "MoveFileA", reinterpret_cast<void*>(&ShimMoveFileA) },
        { "CopyFileW", reinterpret_cast<void*>(&ShimCopyFileW) },
        { "GetPrivateProfileIntW", reinterpret_cast<void*>(&ShimGetPrivateProfileIntW) },
        { "GetPrivateProfileIntA", reinterpret_cast<void*>(&ShimGetPrivateProfileIntA) },
        { "VirtualProtect", reinterpret_cast<void*>(&ShimVirtualProtect) },
        { "AllocConsole", reinterpret_cast<void*>(&ShimAllocConsole) },
        { "FreeConsole", reinterpret_cast<void*>(&ShimFreeConsole) },
        { "GetPrivateProfileStringW", reinterpret_cast<void*>(&ShimGetPrivateProfileStringW) },
        { "WritePrivateProfileStringW", reinterpret_cast<void*>(&ShimWritePrivateProfileStringW) },
        { "WritePrivateProfileStringA", reinterpret_cast<void*>(&ShimWritePrivateProfileStringA) },
        { "GetCurrentDirectoryW", reinterpret_cast<void*>(&ShimGetCurrentDirectoryW) },
        { "GetCurrentDirectoryA", reinterpret_cast<void*>(&ShimGetCurrentDirectoryA) },
        { "SetCurrentDirectoryW", reinterpret_cast<void*>(&ShimSetCurrentDirectoryW) },
        { "SetCurrentDirectoryA", reinterpret_cast<void*>(&ShimSetCurrentDirectoryA) },
        // kernel32: process
        { "GetModuleFileNameW", reinterpret_cast<void*>(&ShimGetModuleFileNameW) },
        { "GetModuleFileNameA", reinterpret_cast<void*>(&ShimGetModuleFileNameA) },
        { "GetCommandLineW", reinterpret_cast<void*>(&ShimGetCommandLineW) },
        { "GetCommandLineA", reinterpret_cast<void*>(&ShimGetCommandLineA) },
        { "ExitProcess", reinterpret_cast<void*>(&ShimExitProcess) },
        { "TerminateProcess", reinterpret_cast<void*>(&ShimTerminateProcess) },
        { "CoCreateInstance", reinterpret_cast<void*>(&ShimCoCreateInstance) },
        { "VirtualAlloc", reinterpret_cast<void*>(&ShimVirtualAlloc) },
        { "VirtualFree", reinterpret_cast<void*>(&ShimVirtualFree) },
        { "SetThreadAffinityMask", reinterpret_cast<void*>(&ShimSetThreadAffinityMask) },
        { "WaitForSingleObject", reinterpret_cast<void*>(&ShimWaitForSingleObject) },
        { "Sleep", reinterpret_cast<void*>(&ShimSleep) },
        { "SleepEx", reinterpret_cast<void*>(&ShimSleepEx) },
        { "CreateEventA", reinterpret_cast<void*>(&ShimCreateEventA) },
        { "CreateEventW", reinterpret_cast<void*>(&ShimCreateEventW) },
        { "CreateEventExA", reinterpret_cast<void*>(&ShimCreateEventExA) },
        { "CreateSemaphoreA", reinterpret_cast<void*>(&ShimCreateSemaphoreA) },
        { "SetEvent", reinterpret_cast<void*>(&ShimSetEvent) },
        { "ReleaseSemaphore", reinterpret_cast<void*>(&ShimReleaseSemaphore) },
        { "CloseHandle", reinterpret_cast<void*>(&ShimCloseHandle) },
        { "WaitForSingleObjectEx", reinterpret_cast<void*>(&ShimWaitForSingleObjectEx) },
        { "WaitForMultipleObjects", reinterpret_cast<void*>(&ShimWaitForMultipleObjects) },
        { "WaitForMultipleObjectsEx", reinterpret_cast<void*>(&ShimWaitForMultipleObjectsEx) },
        { "SetThreadPriority", reinterpret_cast<void*>(&ShimSetThreadPriority) },
        { "GetSystemInfo", reinterpret_cast<void*>(&ShimGetSystemInfo) },
        { "ReadFile", reinterpret_cast<void*>(&ShimReadFile) },
        { "VirtualQuery", reinterpret_cast<void*>(&ShimVirtualQuery) },
        { "IsProcessorFeaturePresent", reinterpret_cast<void*>(&ShimIsProcessorFeaturePresent) },
        { "UnhandledExceptionFilter", reinterpret_cast<void*>(&ShimUnhandledExceptionFilter) },
        // d3d11
        { "D3D11CreateDevice", reinterpret_cast<void*>(&ShimD3D11CreateDevice) },
    };
    for (auto const& e : table) if (strcmp(e.n, name) == 0) return MakeTrace(e.n, e.p);
    return nullptr;
}
