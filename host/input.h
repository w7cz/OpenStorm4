// OpenStorm4 input layer: keyboard (CoreWindow -> GetKeyState / WM_KEY* / WM_CHAR) and up to 4 controllers
// (Windows.Gaming.Input -> XInputGetState / XInputSetState, slot N = Nth connected pad).
// Included from main.cpp after gameshims.h (uses g_msgQueue, g_msgMutex, g_windows, MakeTrace, Log).
#pragma once
#include <atomic>
#include <deque>
#include <algorithm>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.Gaming.Input.h>

// ------------------------------------------------------------------ keyboard state
static std::atomic<uint8_t> g_kb[256];

static void KbSet(int vk, bool down)
{
    if (vk <= 0 || vk > 255) return;
    g_kb[vk] = down ? 1 : 0;
    if (vk >= 160 && vk <= 165)                     // left/right modifier -> generic Shift/Ctrl/Alt
    {
        int g = 16 + (vk - 160) / 2, l = vk & ~1;
        g_kb[g] = (g_kb[l] || g_kb[l | 1]) ? 1 : 0;
    }
    else if (vk >= 16 && vk <= 18)                  // generic modifier -> its left variant (what games usually test)
    {
        int l = 160 + 2 * (vk - 16);
        if (down) { if (!g_kb[l + 1]) g_kb[l] = 1; }
        else { g_kb[l] = 0; g_kb[l + 1] = 0; }
    }
}

static void KbClear() { for (int i = 0; i < 256; ++i) g_kb[i] = 0; }

static void KbPost(UINT msg, WPARAM wp, LPARAM lp)
{
    std::lock_guard<std::mutex> lock(g_msgMutex);
    if (g_windows.empty() || g_msgQueue.size() > 512) return;
    g_msgQueue.push_back(GMSG{ g_windows[0]->hwnd, msg, wp, lp, GetTickCount(), 0, 0 });
}

// ------------------------------------------------------------------ key tables (scan code set 1)
struct KbDef { uint8_t vk, sc, ext; const char* name; };
static const KbDef kKbDefs[] = {
    { 27, 0x01, 0, "Esc" }, { 9, 0x0F, 0, "Tab" }, { 13, 0x1C, 0, "Enter" }, { 32, 0x39, 0, "Space" }, { 8, 0x0E, 0, "Backspace" },
    { 16, 0x2A, 0, "Shift" }, { 160, 0x2A, 0, "Shift" }, { 161, 0x36, 0, "Right Shift" },
    { 17, 0x1D, 0, "Ctrl" }, { 162, 0x1D, 0, "Ctrl" }, { 163, 0x1D, 1, "Right Ctrl" },
    { 18, 0x38, 0, "Alt" }, { 164, 0x38, 0, "Alt" }, { 165, 0x38, 1, "Right Alt" }, { 20, 0x3A, 0, "Caps Lock" },
    { 0x70, 0x3B, 0, "F1" }, { 0x71, 0x3C, 0, "F2" }, { 0x72, 0x3D, 0, "F3" }, { 0x73, 0x3E, 0, "F4" }, { 0x74, 0x3F, 0, "F5" }, { 0x75, 0x40, 0, "F6" },
    { 0x76, 0x41, 0, "F7" }, { 0x77, 0x42, 0, "F8" }, { 0x78, 0x43, 0, "F9" }, { 0x79, 0x44, 0, "F10" }, { 0x7A, 0x57, 0, "F11" }, { 0x7B, 0x58, 0, "F12" },
    { 38, 0x48, 1, "Up" }, { 40, 0x50, 1, "Down" }, { 37, 0x4B, 1, "Left" }, { 39, 0x4D, 1, "Right" },
    { 36, 0x47, 1, "Home" }, { 35, 0x4F, 1, "End" }, { 33, 0x49, 1, "Page Up" }, { 34, 0x51, 1, "Page Down" }, { 45, 0x52, 1, "Insert" }, { 46, 0x53, 1, "Delete" },
    { 0x60, 0x52, 0, "Num 0" }, { 0x61, 0x4F, 0, "Num 1" }, { 0x62, 0x50, 0, "Num 2" }, { 0x63, 0x51, 0, "Num 3" }, { 0x64, 0x4B, 0, "Num 4" },
    { 0x65, 0x4C, 0, "Num 5" }, { 0x66, 0x4D, 0, "Num 6" }, { 0x67, 0x47, 0, "Num 7" }, { 0x68, 0x48, 0, "Num 8" }, { 0x69, 0x49, 0, "Num 9" },
    { 0xBA, 0x27, 0, ";" }, { 0xBB, 0x0D, 0, "=" }, { 0xBC, 0x33, 0, "," }, { 0xBD, 0x0C, 0, "-" }, { 0xBE, 0x34, 0, "." }, { 0xBF, 0x35, 0, "/" },
    { 0xC0, 0x29, 0, "`" }, { 0xDB, 0x1A, 0, "[" }, { 0xDC, 0x2B, 0, "\\" }, { 0xDD, 0x1B, 0, "]" }, { 0xDE, 0x28, 0, "'" },
};
static const uint8_t kKbLetterSc[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                         0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
static const uint8_t kKbDigitSc[10] = { 0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A };

static UINT KbScFromVk(UINT vk)
{
    if (vk >= 'A' && vk <= 'Z') return kKbLetterSc[vk - 'A'];
    if (vk >= '0' && vk <= '9') return kKbDigitSc[vk - '0'];
    for (auto const& d : kKbDefs) if (d.vk == vk) return d.sc;
    return 0;
}

static UINT KbVkFromSc(UINT sc, bool ext)
{
    for (int i = 0; i < 26; ++i) if (kKbLetterSc[i] == sc) return 'A' + i;
    for (int i = 0; i < 10; ++i) if (kKbDigitSc[i] == sc) return '0' + i;
    for (auto const& d : kKbDefs) if (d.sc == sc && (d.ext != 0) == ext) return d.vk;
    return 0;
}

static bool KbExtFromVk(UINT vk)
{
    for (auto const& d : kKbDefs) if (d.vk == vk) return d.ext != 0;
    return false;
}

// CoreWindow scan codes are not always the classic set-1 values: use our own table when the key is known
static UINT KbScan(int vk, UINT given, bool givenExt, bool& ext)
{
    UINT sc = KbScFromVk(static_cast<UINT>(vk));
    if (sc) { ext = KbExtFromVk(static_cast<UINT>(vk)); return sc; }
    ext = givenExt;
    return given & 0xFF;
}

static SHORT WINAPI InShimGetKeyState(int vk)
{
    if (vk < 0 || vk > 255) return 0;
    if (g_kb[vk])
    {
        static std::atomic<int> logged{ 0 };
        if (logged.fetch_add(1) < 3) Log("INPUT: game read the state of key " + std::to_string(vk) + " (down)");
        return static_cast<SHORT>(0x8000);
    }
    return 0;
}

static UINT WINAPI InShimMapVirtualKeyW(UINT code, UINT type)
{
    switch (type)
    {
    case 0: case 4: return KbScFromVk(code);                 // VK -> scan code
    case 1: case 3: return KbVkFromSc(code & 0xFF, (code & 0xE000) != 0);   // scan code -> VK
    case 2:                                                  // VK -> character
        if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return code;
        return code == 32 ? 32 : 0;
    }
    return 0;
}

static int WINAPI InShimGetKeyNameTextA(LONG lp, LPSTR buf, int len)
{
    if (!buf || len <= 0) return 0;
    UINT sc = (lp >> 16) & 0xFF;
    bool ext = ((lp >> 24) & 1) != 0;
    std::string n;
    UINT vk = KbVkFromSc(sc, ext);
    if (vk >= 'A' && vk <= 'Z') n = std::string(1, static_cast<char>(vk));
    else if (vk >= '0' && vk <= '9') n = std::string(1, static_cast<char>(vk));
    else for (auto const& d : kKbDefs) if (d.sc == sc && (d.ext != 0) == ext) { n = d.name; break; }
    if (static_cast<int>(n.size()) >= len) n.resize(len - 1);
    memcpy(buf, n.c_str(), n.size() + 1);
    return static_cast<int>(n.size());
}

// ------------------------------------------------------------------ controllers
static std::mutex g_padMutex;
static std::vector<winrt::Windows::Gaming::Input::Gamepad> g_pads;     // connection order = XInput slot order

static void InputThreadInit()
{
    static thread_local bool done = false;
    if (done) return;
    done = true;
    try { winrt::init_apartment(); } catch (...) {}
}

static DWORD WINAPI InShimXInputGetState(DWORD idx, void* st)
{
    if (!st) return 87;                                      // ERROR_INVALID_PARAMETER
    if (idx > 3) return 1167;                                // ERROR_DEVICE_NOT_CONNECTED
    InputThreadInit();
    winrt::Windows::Gaming::Input::Gamepad pad{ nullptr };
    { std::lock_guard<std::mutex> l(g_padMutex); if (idx < g_pads.size()) pad = g_pads[idx]; }
    if (!pad) return 1167;
    try
    {
        using winrt::Windows::Gaming::Input::GamepadButtons;
        auto r = pad.GetCurrentReading();
        auto has = [&](GamepadButtons b) { return (r.Buttons & b) == b; };
        WORD w = 0;
        if (has(GamepadButtons::DPadUp)) w |= 0x0001;
        if (has(GamepadButtons::DPadDown)) w |= 0x0002;
        if (has(GamepadButtons::DPadLeft)) w |= 0x0004;
        if (has(GamepadButtons::DPadRight)) w |= 0x0008;
        if (has(GamepadButtons::Menu)) w |= 0x0010;
        if (has(GamepadButtons::View)) w |= 0x0020;
        if (has(GamepadButtons::LeftThumbstick)) w |= 0x0040;
        if (has(GamepadButtons::RightThumbstick)) w |= 0x0080;
        if (has(GamepadButtons::LeftShoulder)) w |= 0x0100;
        if (has(GamepadButtons::RightShoulder)) w |= 0x0200;
        if (has(GamepadButtons::A)) w |= 0x1000;
        if (has(GamepadButtons::B)) w |= 0x2000;
        if (has(GamepadButtons::X)) w |= 0x4000;
        if (has(GamepadButtons::Y)) w |= 0x8000;
        auto sh = [](double v) { if (v > 1) v = 1; if (v < -1) v = -1; return static_cast<SHORT>(v * 32767.0); };
        auto by = [](double v) { if (v > 1) v = 1; if (v < 0) v = 0; return static_cast<BYTE>(v * 255.0); };
        auto o = static_cast<uint8_t*>(st);
        *reinterpret_cast<DWORD*>(o) = static_cast<DWORD>(r.Timestamp);          // packet number: changes when the reading changes
        *reinterpret_cast<WORD*>(o + 4) = w;
        o[6] = by(r.LeftTrigger);
        o[7] = by(r.RightTrigger);
        *reinterpret_cast<SHORT*>(o + 8) = sh(r.LeftThumbstickX);
        *reinterpret_cast<SHORT*>(o + 10) = sh(r.LeftThumbstickY);
        *reinterpret_cast<SHORT*>(o + 12) = sh(r.RightThumbstickX);
        *reinterpret_cast<SHORT*>(o + 14) = sh(r.RightThumbstickY);
        return 0;
    }
    catch (...) { return 1167; }
}

static DWORD WINAPI InShimXInputSetState(DWORD idx, const void* vib)
{
    if (!vib) return 87;
    if (idx > 3) return 1167;
    InputThreadInit();
    winrt::Windows::Gaming::Input::Gamepad pad{ nullptr };
    { std::lock_guard<std::mutex> l(g_padMutex); if (idx < g_pads.size()) pad = g_pads[idx]; }
    if (!pad) return 1167;
    try
    {
        auto v = static_cast<const WORD*>(vib);
        winrt::Windows::Gaming::Input::GamepadVibration gv{};
        gv.LeftMotor = v[0] / 65535.0;
        gv.RightMotor = v[1] / 65535.0;
        pad.Vibration(gv);
        return 0;
    }
    catch (...) { return 1167; }
}

// ------------------------------------------------------------------ raw input (the game registers for it and reads keys through WM_INPUT)
static std::atomic<bool> g_rawKb{ false }, g_rawKbNoLegacy{ false };
struct RawKbEvt { USHORT make, flags, vkey; UINT msg; };
static std::mutex g_rawMutex;
static RawKbEvt g_rawRing[256];
static unsigned g_rawSeq = 0;
static const ULONG_PTR kRawBase = 0x1000;
static std::atomic<int> g_rawArrive{ 0 };       // bit 0: send "keyboard arrived", bit 1: send "mouse arrived" (WM_INPUT_DEVICE_CHANGE) from the next PeekMessage
static std::atomic<int> g_rawArrived{ 0 };

static BOOL WINAPI InShimRegisterRawInputDevices(const void* devs, UINT n, UINT cb)
{
    if (!devs || cb < 16) return FALSE;
    auto p = static_cast<const uint8_t*>(devs);
    for (UINT i = 0; i < n; ++i)
    {
        auto d = p + static_cast<size_t>(i) * cb;
        USHORT page = *reinterpret_cast<const USHORT*>(d), usage = *reinterpret_cast<const USHORT*>(d + 2);
        DWORD flags = *reinterpret_cast<const DWORD*>(d + 4);
        Log("INPUT: game registered raw input: page " + std::to_string(page) + " usage " + std::to_string(usage) + " flags " + Hex(flags));
        bool remove = (flags & 0x1) != 0;
        if (page == 1 && usage == 6)
        {
            g_rawKb = !remove;
            g_rawKbNoLegacy = !remove && (flags & 0x30) == 0x30;
            if (!remove && (flags & 0x2000) && !(g_rawArrived & 1)) g_rawArrive |= 1;     // RIDEV_DEVNOTIFY: the game waits for a "device arrived" message
        }
        else if (page == 1 && usage == 2 && !remove && (flags & 0x2000) && !(g_rawArrived & 2)) g_rawArrive |= 2;
    }
    return TRUE;
}

static void RawPush(int vk, UINT sc, bool ext, bool up)
{
    unsigned slot;
    {
        std::lock_guard<std::mutex> l(g_rawMutex);
        slot = g_rawSeq++ % 256;
        g_rawRing[slot] = RawKbEvt{ static_cast<USHORT>(sc), static_cast<USHORT>((up ? 1 : 0) | (ext ? 2 : 0)), static_cast<USHORT>(vk), up ? 0x101u : 0x100u };
    }
    KbPost(0xFF /*WM_INPUT*/, 0 /*RIM_INPUT*/, static_cast<LPARAM>(kRawBase + slot));
}

static UINT WINAPI InShimGetRawInputData(HANDLE h, UINT cmd, LPVOID data, PUINT pcb, UINT)
{
    ULONG_PTR slot = reinterpret_cast<ULONG_PTR>(h) - kRawBase;
    if (!pcb || slot >= 256 || (cmd != 0x10000003 && cmd != 0x10000005)) return static_cast<UINT>(-1);
    UINT need = cmd == 0x10000005 ? 24 : 40;                 // RID_HEADER : RID_INPUT
    if (!data) { *pcb = need; return 0; }
    if (*pcb < need) { *pcb = need; return static_cast<UINT>(-1); }
    RawKbEvt e;
    { std::lock_guard<std::mutex> l(g_rawMutex); e = g_rawRing[slot]; }
    uint8_t b[40] = {};
    *reinterpret_cast<DWORD*>(b) = 1;                        // RIM_TYPEKEYBOARD
    *reinterpret_cast<DWORD*>(b + 4) = 40;
    *reinterpret_cast<HANDLE*>(b + 8) = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(1));
    *reinterpret_cast<USHORT*>(b + 24) = e.make;
    *reinterpret_cast<USHORT*>(b + 26) = e.flags;
    *reinterpret_cast<USHORT*>(b + 30) = e.vkey;
    *reinterpret_cast<UINT*>(b + 32) = e.msg;
    memcpy(data, b, need);
    static std::atomic<int> logged{ 0 };
    if (logged.fetch_add(1) < 4) Log("INPUT: game read a raw keyboard event, vk " + std::to_string(e.vkey) + (e.flags & 1 ? " up" : " down"));
    return need;
}

static UINT WINAPI InShimGetRawInputDeviceInfoW(HANDLE h, UINT cmd, LPVOID data, PUINT pcb)
{
    if (!pcb) return static_cast<UINT>(-1);
    ULONG_PTR dev = reinterpret_cast<ULONG_PTR>(h);
    static std::atomic<int> logged{ 0 };
    if (logged.fetch_add(1) < 6) Log("INPUT: game asked about raw input device " + std::to_string(dev) + ", command " + Hex(cmd));
    if (dev != 1 && dev != 2) { *pcb = 0; return static_cast<UINT>(-1); }
    if (cmd == 0x20000007)                                   // RIDI_DEVICENAME (size in characters)
    {
        static const wchar_t kbName[] = L"\\\\?\\HID#VID_045E&PID_0750&MI_00#8&1B2C3D4E&0&0000#{884b96c3-56ef-11d1-bc8c-00a0c91405dd}";
        static const wchar_t msName[] = L"\\\\?\\HID#VID_045E&PID_0040#7&2A4B6C8D&0&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}";
        const wchar_t* nm = dev == 1 ? kbName : msName;
        UINT chars = static_cast<UINT>((dev == 1 ? sizeof(kbName) : sizeof(msName)) / sizeof(wchar_t));
        if (!data) { *pcb = chars; return 0; }
        if (*pcb < chars) { *pcb = chars; return static_cast<UINT>(-1); }
        memcpy(data, nm, chars * sizeof(wchar_t));
        return chars;
    }
    if (cmd == 0x2000000b)                                   // RIDI_DEVICEINFO
    {
        if (!data) { *pcb = 32; return 0; }
        if (*pcb < 32) { *pcb = 32; return static_cast<UINT>(-1); }
        auto o = static_cast<DWORD*>(data);
        memset(o, 0, 32);
        o[0] = 32;
        if (dev == 1) { o[1] = 1; o[2] = 4; o[3] = 0; o[4] = 1; o[5] = 12; o[6] = 3; o[7] = 101; }     // keyboard: type 4, 12 function keys, 101 keys
        else { o[1] = 0; o[2] = 1; o[3] = 5; o[4] = 125; o[5] = 0; }                                  // mouse: id 1, 5 buttons, 125 Hz
        return 32;
    }
    *pcb = 0;
    return 0;
}

// ------------------------------------------------------------------ keyboard hooks (WH_KEYBOARD_LL / WH_KEYBOARD): the game's hook procedure is called from its own thread
struct KbHook { HANDLE h; int type; void* proc; };
struct KbHookEvt { DWORD vk, sc, flags; WPARAM msg; LPARAM lp; };
static std::mutex g_hookMutex;
static std::vector<KbHook> g_hooks;
static std::deque<KbHookEvt> g_hookQ;
static ULONG_PTR g_hookNext = 0x100;

static HANDLE WINAPI InShimSetWindowsHookExW(int type, void* proc, void*, DWORD)
{
    if (!proc) return nullptr;
    std::lock_guard<std::mutex> l(g_hookMutex);
    HANDLE h = reinterpret_cast<HANDLE>(g_hookNext++);
    if (type == 13 || type == 2) { g_hooks.push_back(KbHook{ h, type, proc }); Log("INPUT: game installed a keyboard hook, type " + std::to_string(type)); }
    return h;
}

static BOOL WINAPI InShimUnhookWindowsHookEx(HANDLE h)
{
    std::lock_guard<std::mutex> l(g_hookMutex);
    g_hooks.erase(std::remove_if(g_hooks.begin(), g_hooks.end(), [&](KbHook const& k) { return k.h == h; }), g_hooks.end());
    return TRUE;
}

static void HookPush(int vk, UINT sc, bool ext, bool up, LPARAM lp)
{
    std::lock_guard<std::mutex> l(g_hookMutex);
    if (g_hooks.empty() || g_hookQ.size() > 64) return;
    g_hookQ.push_back(KbHookEvt{ static_cast<DWORD>(vk), sc, static_cast<DWORD>((ext ? 1 : 0) | (up ? 0x80 : 0)), up ? 0x101u : 0x100u, lp });
}

// Called by PeekMessageW on the game thread (gameshims.h): runs the game's hook procedures for the queued key events.
static void InputPumpHooks()
{
    int pend = g_rawArrive.load();
    if (pend)
    {
        bool haveWindow;
        { std::lock_guard<std::mutex> l(g_msgMutex); haveWindow = !g_windows.empty(); }
        if (haveWindow)
        {
            g_rawArrive = 0;
            if (pend & 1) { KbPost(0xFE /*WM_INPUT_DEVICE_CHANGE*/, 1 /*GIDC_ARRIVAL*/, 1); g_rawArrived |= 1; Log("INPUT: told the game a keyboard arrived"); }
            if (pend & 2) { KbPost(0xFE, 1, 2); g_rawArrived |= 2; Log("INPUT: told the game a mouse arrived"); }
        }
    }
    for (int guard = 0; guard < 16; ++guard)
    {
        KbHookEvt e; std::vector<KbHook> hooks;
        {
            std::lock_guard<std::mutex> l(g_hookMutex);
            if (g_hookQ.empty() || g_hooks.empty()) { g_hookQ.clear(); return; }
            e = g_hookQ.front(); g_hookQ.pop_front(); hooks = g_hooks;
        }
        for (auto const& k : hooks)
        {
            using Proc = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);
            if (k.type == 13)
            {
                struct { DWORD vk, sc, flags, time; ULONG_PTR extra; } ll = { e.vk, e.sc, e.flags, GetTickCount(), 0 };
                reinterpret_cast<Proc>(k.proc)(0 /*HC_ACTION*/, e.msg, reinterpret_cast<LPARAM>(&ll));
            }
            else reinterpret_cast<Proc>(k.proc)(0, static_cast<WPARAM>(e.vk), e.lp);
        }
    }
}

// ------------------------------------------------------------------ keyboard as menu pad (used by the launcher screen)
static uint32_t InputKeyboardPadBits()
{
    auto k = [](int v) { return g_kb[v] != 0; };
    uint32_t b = 0;
    if (k(13) || k(32)) b |= 0x4;                            // Enter / Space = A
    if (k(27) || k(8)) b |= 0x8;                             // Esc / Backspace = B
    if (k('X')) b |= 0x10;                                   // X
    if (k(9)) b |= 0x1;                                      // Tab = Menu
    if (k(38) || k('W')) b |= 0x40 | (1u << 20);
    if (k(40) || k('S')) b |= 0x80 | (1u << 21);
    if (k(37) || k('A')) b |= 0x100 | (1u << 22);
    if (k(39) || k('D')) b |= 0x200 | (1u << 23);
    return b;
}

// ------------------------------------------------------------------ hook-up (call once from App::SetWindow, on the UI thread)
static void InputAttach(winrt::Windows::UI::Core::CoreWindow const& w)
{
    using namespace winrt::Windows::UI::Core;
    using winrt::Windows::Gaming::Input::Gamepad;
    try
    {
        { std::lock_guard<std::mutex> l(g_padMutex); for (auto const& p : Gamepad::Gamepads()) g_pads.push_back(p); }
        Gamepad::GamepadAdded([](auto&&, Gamepad const& g)
        {
            std::lock_guard<std::mutex> l(g_padMutex);
            g_pads.push_back(g);
            Log("INPUT: controller connected, now " + std::to_string(g_pads.size()));
        });
        Gamepad::GamepadRemoved([](auto&&, Gamepad const& g)
        {
            std::lock_guard<std::mutex> l(g_padMutex);
            g_pads.erase(std::remove(g_pads.begin(), g_pads.end(), g), g_pads.end());
            Log("INPUT: controller removed, now " + std::to_string(g_pads.size()));
        });
        Log("INPUT: controllers at start: " + std::to_string(g_pads.size()));
    }
    catch (...) { Log("INPUT: gamepad tracking failed"); }

    w.KeyDown([](CoreWindow const&, KeyEventArgs const& a)
    {
        int vk = static_cast<int>(a.VirtualKey());
        auto s = a.KeyStatus();
        KbSet(vk, true);
        bool ext; UINT sc = KbScan(vk, s.ScanCode, s.IsExtendedKey, ext);
        LPARAM lp = static_cast<LPARAM>(s.RepeatCount & 0xFFFF) | (static_cast<LPARAM>(sc) << 16) |
                    (ext ? (1 << 24) : 0) | (s.WasKeyDown ? (1 << 30) : 0);
        static std::atomic<int> first{ 0 };
        if (first.fetch_add(1) < 3) Log("INPUT: key " + std::to_string(vk) + " pressed (raw input " + (g_rawKb ? "registered" : "not registered") + ", hooks " + std::to_string(g_hooks.size()) + ")");
        if (!g_rawKbNoLegacy) KbPost(0x100 /*WM_KEYDOWN*/, static_cast<WPARAM>(vk), lp);
        if (g_rawKb && !s.WasKeyDown) RawPush(vk, sc, ext, false);
        HookPush(vk, sc, ext, false, lp);
        a.Handled(true);
    });
    w.KeyUp([](CoreWindow const&, KeyEventArgs const& a)
    {
        int vk = static_cast<int>(a.VirtualKey());
        auto s = a.KeyStatus();
        KbSet(vk, false);
        bool ext; UINT sc = KbScan(vk, s.ScanCode, s.IsExtendedKey, ext);
        LPARAM lp = 1 | (static_cast<LPARAM>(sc) << 16) | (ext ? (1 << 24) : 0) | (1 << 30) | (static_cast<LPARAM>(1) << 31);
        if (!g_rawKbNoLegacy) KbPost(0x101 /*WM_KEYUP*/, static_cast<WPARAM>(vk), lp);
        if (g_rawKb) RawPush(vk, sc, ext, true);
        HookPush(vk, sc, ext, true, lp);
        a.Handled(true);
    });
    w.CharacterReceived([](CoreWindow const&, CharacterReceivedEventArgs const& a)
    {
        if (!g_rawKbNoLegacy) KbPost(0x102 /*WM_CHAR*/, static_cast<WPARAM>(a.KeyCode()), 1);
    });
    w.Activated([](CoreWindow const&, WindowActivatedEventArgs const& a)
    {
        if (a.WindowActivationState() == CoreWindowActivationState::Deactivated) KbClear();     // no stuck keys after alt-tab / guide button
    });
    Log("INPUT: keyboard + multi-controller layer attached");
}

static void* InputShimLookup(const char* name)
{
    struct Entry { const char* n; void* p; };
    static const Entry table[] = {
        { "XInputGetState", reinterpret_cast<void*>(&InShimXInputGetState) },
        { "XInputSetState", reinterpret_cast<void*>(&InShimXInputSetState) },
        { "GetKeyState", reinterpret_cast<void*>(&InShimGetKeyState) },
        { "GetAsyncKeyState", reinterpret_cast<void*>(&InShimGetKeyState) },
        { "RegisterRawInputDevices", reinterpret_cast<void*>(&InShimRegisterRawInputDevices) },
        { "GetRawInputData", reinterpret_cast<void*>(&InShimGetRawInputData) },
        { "GetRawInputDeviceInfoW", reinterpret_cast<void*>(&InShimGetRawInputDeviceInfoW) },
        { "SetWindowsHookExW", reinterpret_cast<void*>(&InShimSetWindowsHookExW) },
        { "UnhookWindowsHookEx", reinterpret_cast<void*>(&InShimUnhookWindowsHookEx) },
        { "MapVirtualKeyW", reinterpret_cast<void*>(&InShimMapVirtualKeyW) },
        { "GetKeyNameTextA", reinterpret_cast<void*>(&InShimGetKeyNameTextA) },
    };
    for (auto const& e : table) if (strcmp(e.n, name) == 0) return MakeTrace(e.n, e.p);
    return nullptr;
}
