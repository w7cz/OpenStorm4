// overlay.h - performance overlay (toggle: L3 + R3). Drawn into the game's back buffer right before Present.
// No shaders and no pipeline state: a tiny pre-rendered bitmap is copied with CopySubresourceRegion.
// Shows FPS, frame time, app RAM (UWP memory manager), VRAM (DXGI), CPU of this process.
// GPU *utilisation* is not exposed to UWP apps; VRAM and frame time are shown instead.
#pragma once
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3d11_4.h>
#include <atomic>
#include <map>
#include <vector>
#include <algorithm>
#include <string>
#include <cstdio>
#include <cmath>
#include <cstring>
#include "ui_font.h"

static std::atomic<bool> g_ovOn{ false };
static std::atomic<int> g_ovFps{ 0 }, g_ovFrameMs10{ 0 };          // frame time in 0.1 ms
static HANDLE g_gameMainThread = nullptr;                  // set when the game thread starts
static std::atomic<int> g_ovMainCpu{ 0 };                   // CPU use of the game main thread, % of one core
static std::atomic<int> g_ovMemMiB{ 0 }, g_ovLimMiB{ 0 }, g_ovCpu{ 0 }, g_ovVramMiB{ 0 }, g_ovBudgetMiB{ 0 };

// ---------------------------------------------------------------- the panel
// Same method as before: a tiny pre-rendered picture (opaque, nothing see-through) copied into the back buffer with CopySubresourceRegion.
// Only the text is new: it uses the normal embedded font of the menu (ui_font.h).
static const int kOvW = 240, kOvH = 126;

// ---- OVERLAY-PANEL-BEGIN (plain C++, no D3D)
static void OvText(uint32_t* pix, int face, float x, float baseline, uint32_t rgb, std::string const& s)
{
    int fr = (rgb >> 16) & 255, fg = (rgb >> 8) & 255, fb = rgb & 255;
    UiDraw(face, s, x, baseline, 1.f, 0.f, [&](int px, int py, int cv)
    {
        if (px < 0 || py < 0 || px >= kOvW || py >= kOvH) return;
        uint32_t& d = pix[py * kOvW + px];                       // RGBA bytes: 0xAABBGGRR
        int r = d & 255, g = (d >> 8) & 255, b = (d >> 16) & 255;
        r += (fr - r) * cv / 255; g += (fg - g) * cv / 255; b += (fb - b) * cv / 255;
        d = 0xFF000000u | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(r);
    });
}

static void OvBuildBitmap(uint32_t* pix)
{
    UiFontInit();
    for (int i = 0; i < kOvW * kOvH; ++i) pix[i] = 0xFF181818;      // opaque dark background (RGBA bytes)
    const int face = UF_MONO;
    const uint32_t kLabel = 0x8E959E, kValue = 0xFFFFFF;
    float cw = UiWidth(face, "M"), col = 14.f + 8.f * cw, base = 28.f;
    char b[64];
    auto row = [&](const char* label, std::string const& v1, std::string const& v2)
    {
        OvText(pix, face, 14.f, base, kLabel, label);
        OvText(pix, face, col, base, kValue, v1);
        if (!v2.empty()) OvText(pix, face, col + UiWidth(face, v1) + 2.f * cw, base, kLabel, v2);
        base += 22.f;
    };
    int ms10 = g_ovFrameMs10.load(), pr10 = g_ovPresentMs10.load();
    snprintf(b, sizeof b, "%d", g_ovFps.load()); std::string v1 = b;
    snprintf(b, sizeof b, "%d.%d ms", ms10 / 10, ms10 % 10);
    row("FPS", v1, b);
    snprintf(b, sizeof b, "%d / %d MB", g_ovMemMiB.load(), g_ovLimMiB.load()); row("RAM", b, "");
    snprintf(b, sizeof b, "%d / %d MB", g_ovVramMiB.load(), g_ovBudgetMiB.load()); row("VRAM", b, "");
    snprintf(b, sizeof b, "%d %%", g_ovCpu.load()); v1 = b;
    snprintf(b, sizeof b, "main %d %%", g_ovMainCpu.load());      // main = the game's main thread, % of one core
    row("CPU", v1, b);
    snprintf(b, sizeof b, "%d.%d ms", pr10 / 10, pr10 % 10); row("Present", b, "");      // time inside Present
}
// ---- OVERLAY-PANEL-END

static bool OvDraw(IDXGISwapChain* sc)
{
    static ID3D11Device* dev = nullptr;
    static ID3D11DeviceContext* ctx = nullptr;
    static ID3D11Texture2D* tex = nullptr;
    static ULONGLONG lastBuild = 0;
    static uint32_t pix[kOvW * kOvH];

    if (!tex)
    {
        DXGI_SWAP_CHAIN_DESC d{};
        if (FAILED(sc->GetDesc(&d)) || d.BufferDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return false;
        if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || !dev) return false;
        dev->GetImmediateContext(&ctx);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kOvW; td.Height = kOvH; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;
        if (!g_ovAdapter)    // for VRAM numbers
        {
            IDXGIDevice* dd = nullptr; IDXGIAdapter* ad = nullptr;
            if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dd))) && dd)
            {
                if (SUCCEEDED(dd->GetAdapter(&ad)) && ad) ad->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&g_ovAdapter));
                if (ad) ad->Release();
                dd->Release();
            }
        }
    }
    ULONGLONG now = GetTickCount64();
    if (now - lastBuild > 500)
    {
        lastBuild = now;
        OvBuildBitmap(pix);
        ctx->UpdateSubresource(tex, 0, nullptr, pix, kOvW * 4, 0);
    }
    ID3D11Texture2D* back = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))) || !back) return false;
    ctx->CopySubresourceRegion(back, 0, 24, 24, 0, tex, 0, nullptr);
    back->Release();
    return true;
}

static bool OvDrawSafe(IDXGISwapChain* sc)
{
    __try { return OvDraw(sc); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Experiment: with Storm4\st.txt present, turn off the D3D11 immediate-context lock (the render thread spends ~14% of its time in SRW locks).
// Risk: if the game uses the context from two threads at once it will glitch or crash -> delete st.txt to go back.
static void TryDisableCtxLock(IDXGISwapChain* sc)
{
    static bool tried = false;
    if (tried) return;
    tried = true;
    std::vector<uint8_t> flag;
    Log("ST: build with TryDisableCtxLock is running, looking for Storm4\\st.txt");
    if (!ReadAll(GameFile(L"st.txt"), flag)) { Log("ST: st.txt NOT found (check the exact name, no .txt.txt)"); return; }
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Multithread* mt = nullptr;
    if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) && dev)
    {
        dev->GetImmediateContext(&ctx);
        if (ctx && SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11Multithread), reinterpret_cast<void**>(&mt))) && mt)
        {
            BOOL was = mt->SetMultithreadProtected(FALSE);
            Log(std::string("ST: context lock turned off (was ") + (was ? "on" : "off") + ")");
            mt->Release();
        }
        else Log("ST: ID3D11Multithread not available");
        if (ctx) ctx->Release();
        dev->Release();
    }
}

// Called from the swapchain's Present hook (game thread).
static void OverlayOnPresent(IDXGISwapChain* sc)
{
    static LARGE_INTEGER freq{}, last{};
    static int frames = 0;
    static bool broken = false;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&last); }
    TryDisableCtxLock(sc);
    ++frames;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double dt = double(now.QuadPart - last.QuadPart) / double(freq.QuadPart);
    if (dt >= 0.5)
    {
        g_ovFps = static_cast<int>(frames / dt + 0.5);
        g_ovFrameMs10 = static_cast<int>(dt * 10000.0 / frames + 0.5);
        frames = 0; last = now;
    }
    if (!g_ovOn || broken) return;
    if (!OvDrawSafe(sc)) { broken = true; Log("OVERLAY: drawing failed, overlay disabled"); }
}

static void OverlayStatsThread()
{
    using winrt::Windows::System::MemoryManager;
    using GPT = BOOL(WINAPI*)(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto gpt = k ? reinterpret_cast<GPT>(GetProcAddress(k, "GetProcessTimes")) : nullptr;
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    int cores = si.dwNumberOfProcessors ? static_cast<int>(si.dwNumberOfProcessors) : 1;
    ULONGLONG lastCpu = 0, lastWall = GetTickCount64();
    using GTT = BOOL(WINAPI*)(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
    auto gtt = k ? reinterpret_cast<GTT>(GetProcAddress(k, "GetThreadTimes")) : nullptr;
    ULONGLONG lastMain = 0, lastMainWall = GetTickCount64();
    for (;;)
    {
        Sleep(500);
        try
        {
            g_ovMemMiB = static_cast<int>(MemoryManager::AppMemoryUsage() >> 20);
            g_ovLimMiB = static_cast<int>(MemoryManager::AppMemoryUsageLimit() >> 20);
        }
        catch (...) {}
        if (gpt)
        {
            FILETIME c, e, kt, ut;
            if (gpt(GetCurrentProcess(), &c, &e, &kt, &ut))
            {
                ULONGLONG cpu = ((static_cast<ULONGLONG>(kt.dwHighDateTime) << 32) | kt.dwLowDateTime) +
                                ((static_cast<ULONGLONG>(ut.dwHighDateTime) << 32) | ut.dwLowDateTime);   // 100 ns
                ULONGLONG wall = GetTickCount64();
                if (lastCpu && wall > lastWall)
                {
                    double pct = double(cpu - lastCpu) / (double(wall - lastWall) * 10000.0 * cores) * 100.0;
                    g_ovCpu = pct < 0 ? 0 : (pct > 100 ? 100 : static_cast<int>(pct + 0.5));
                }
                lastCpu = cpu; lastWall = wall;
            }
        }
        if (gtt && g_gameMainThread)
        {
            FILETIME c, e, kt, ut;
            if (gtt(g_gameMainThread, &c, &e, &kt, &ut))
            {
                ULONGLONG cpu = ((static_cast<ULONGLONG>(kt.dwHighDateTime) << 32) | kt.dwLowDateTime) +
                                ((static_cast<ULONGLONG>(ut.dwHighDateTime) << 32) | ut.dwLowDateTime);
                ULONGLONG wall = GetTickCount64();
                if (lastMain && wall > lastMainWall)
                {
                    double pct = double(cpu - lastMain) / (double(wall - lastMainWall) * 10000.0) * 100.0;
                    g_ovMainCpu = pct < 0 ? 0 : (pct > 100 ? 100 : static_cast<int>(pct + 0.5));
                }
                lastMain = cpu; lastMainWall = wall;
            }
        }
        if (g_ovAdapter)
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO vi{};
            if (SUCCEEDED(g_ovAdapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi)))
            {
                g_ovVramMiB = static_cast<int>(vi.CurrentUsage >> 20);
                g_ovBudgetMiB = static_cast<int>(vi.Budget >> 20);
            }
        }
    }
}

// Where does the main thread spend its time? Samples its instruction pointer ~1000 times a second for a while
// (no allocation while it is suspended), then logs the busiest modules and code blocks. Runs when the overlay is switched on.
static std::atomic<bool> g_profiling{ false };

// Nearest exported name below an address in a system DLL (ntdll+0x160200 -> "RtlXxx+0x40"). No C++ objects inside __try.
static bool ExportNearRaw(ULONG_PTR addr, char* out, size_t cap)
{
    PVOID base = nullptr;
    if (!ShimRtlPcToFileHeader(reinterpret_cast<PVOID>(addr), &base) || !base) return false;
    __try
    {
        auto b = static_cast<BYTE*>(base);
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(b + reinterpret_cast<IMAGE_DOS_HEADER*>(b)->e_lfanew);
        auto dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!dd.VirtualAddress) return false;
        auto ex = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(b + dd.VirtualAddress);
        auto fn = reinterpret_cast<DWORD*>(b + ex->AddressOfFunctions);
        auto nm = reinterpret_cast<DWORD*>(b + ex->AddressOfNames);
        auto od = reinterpret_cast<WORD*>(b + ex->AddressOfNameOrdinals);
        DWORD target = static_cast<DWORD>(addr - reinterpret_cast<ULONG_PTR>(base)), best = 0;
        const char* bn = nullptr;
        for (DWORD i = 0; i < ex->NumberOfNames; ++i)
        {
            DWORD rva = fn[od[i]];
            if (rva <= target && rva >= best && (rva < dd.VirtualAddress || rva >= dd.VirtualAddress + dd.Size)) { best = rva; bn = reinterpret_cast<const char*>(b + nm[i]); }
        }
        if (!bn) return false;
        snprintf(out, cap, "%s+0x%X", bn, static_cast<unsigned>(target - best));
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static std::string DescribeSym(ULONG_PTR addr)
{
    std::string d = DescribeAny(addr);
    char buf[160];
    if (d.rfind("nsuns4", 0) != 0 && d.rfind("msvc", 0) != 0 && ExportNearRaw(addr, buf, sizeof buf)) d += std::string("  ~ ") + buf;
    return d;
}

// Boost the busiest game threads (the render-command thread) when Storm4\boost.txt exists. Re-applied every 3 s because the game sets priorities itself.

// ---- where does the memory go? One sweep of the address space when usage crosses 4300 / 4900 / 5050 MiB (rearms below 3500).
static void MemMapDump(int atMiB)
{
    struct Reg { SIZE_T size; ULONG_PTR base; DWORD type, prot; };
    SYSTEM_INFO si; GetSystemInfo(&si);
    auto p = static_cast<BYTE*>(si.lpMinimumApplicationAddress);
    auto end = static_cast<BYTE*>(si.lpMaximumApplicationAddress);
    ULONGLONG priv = 0, mapped = 0, image = 0, reservedOnly = 0, szSmall = 0, szMid = 0, szLarge = 0;
    std::vector<Reg> big;
    MEMORY_BASIC_INFORMATION mbi;
    while (p < end && VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi)
    {
        if (mbi.State == MEM_COMMIT)
        {
            if (mbi.Type == MEM_PRIVATE) priv += mbi.RegionSize; else if (mbi.Type == MEM_MAPPED) mapped += mbi.RegionSize; else image += mbi.RegionSize;
            if (mbi.Type == MEM_PRIVATE) { if (mbi.RegionSize < (1u << 20)) szSmall += mbi.RegionSize; else if (mbi.RegionSize < (16u << 20)) szMid += mbi.RegionSize; else szLarge += mbi.RegionSize; }
            if (mbi.RegionSize >= (8u << 20)) big.push_back({ mbi.RegionSize, reinterpret_cast<ULONG_PTR>(mbi.BaseAddress), mbi.Type, mbi.Protect });
        }
        else if (mbi.State == MEM_RESERVE) reservedOnly += mbi.RegionSize;
        auto next = static_cast<BYTE*>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= p) break;
        p = next;
    }
    std::sort(big.begin(), big.end(), [](Reg const& a, Reg const& b) { return a.size > b.size; });
    auto mb = [](ULONGLONG v) { return std::to_string(v >> 20); };
    Log("MEMMAP@" + std::to_string(atMiB) + ": committed private " + mb(priv) + " MiB, mapped " + mb(mapped) + ", image " + mb(image) + ", reserved-only " + mb(reservedOnly) +
        " | private regions <1MiB " + mb(szSmall) + ", 1-16MiB " + mb(szMid) + ", >=16MiB " + mb(szLarge));
    for (size_t i = 0; i < big.size() && i < 14; ++i)
        Log("  " + std::to_string(big[i].size >> 20) + " MiB  " + (big[i].type == MEM_PRIVATE ? "private" : big[i].type == MEM_MAPPED ? "mapped" : "image") +
            "  prot " + Hex(big[i].prot) + "  at " + DescribeAny(big[i].base));
    CxResDump();
}

static void MemWatch()
{
    using winrt::Windows::System::MemoryManager;
    Log("MEMWATCH: started (dumps at 3000, 3500, 4000, 4400, 4800, 5050 MiB)");
    static const int kSteps[] = { 3000, 3500, 4000, 4400, 4800, 5050 };
    int stage = 0;
    for (;;)
    {
        Sleep(100);
        int mib = 0;
        try { mib = static_cast<int>(MemoryManager::AppMemoryUsage() >> 20); } catch (...) { return; }
        g_cxMemMiB = mib;
        if (mib < 2600) { stage = 0; continue; }
        if (stage < 6 && mib >= kSteps[stage]) { MemMapDump(mib); ++stage; }
    }
}

static void BoostBusyThreads()
{
    std::vector<uint8_t> flag;
    if (!ReadAll(GameFile(L"boost.txt"), flag)) return;
    using GTT = BOOL(WINAPI*)(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto gtt = k ? reinterpret_cast<GTT>(GetProcAddress(k, "GetThreadTimes")) : nullptr;
    if (!gtt) return;
    Log("BOOST: boost.txt found, busy game threads get ABOVE_NORMAL priority");
    std::vector<ULONGLONG> last; ULONGLONG lastWall = GetTickCount64();
    std::vector<bool> done;
    for (;;)
    {
        Sleep(3000);
        std::vector<HANDLE> hs;
        AcquireSRWLockShared(&g_trackLock); hs = g_trackedThreads; ReleaseSRWLockShared(&g_trackLock);
        ULONGLONG wall = GetTickCount64();
        std::vector<ULONGLONG> cur(hs.size(), 0);
        for (size_t i = 0; i < hs.size(); ++i)
        {
            FILETIME c, e, kt, ut;
            if (gtt(hs[i], &c, &e, &kt, &ut))
                cur[i] = ((static_cast<ULONGLONG>(kt.dwHighDateTime) << 32) | kt.dwLowDateTime) + ((static_cast<ULONGLONG>(ut.dwHighDateTime) << 32) | ut.dwLowDateTime);
        }
        if (last.size() == hs.size() && wall > lastWall)
            for (size_t i = 0; i < hs.size(); ++i)
            {
                int pct = static_cast<int>(double(cur[i] - last[i]) / (double(wall - lastWall) * 10000.0) * 100.0);
                if (pct >= 40)
                {
                    SetThreadPriority(hs[i], THREAD_PRIORITY_ABOVE_NORMAL);
                    if (done.size() <= i) done.resize(hs.size(), false);
                    if (!done[i]) { done[i] = true; Log("BOOST: thread #" + std::to_string(i) + " (" + std::to_string(pct) + "% cpu) -> ABOVE_NORMAL"); }
                }
            }
        if (g_gameMainThread) SetThreadPriority(g_gameMainThread, THREAD_PRIORITY_ABOVE_NORMAL);
        last = cur; lastWall = wall;
    }
}

static void ProfileMainThread(int ms)
{
    HANDLE h = g_gameMainThread;
    if (!h || g_profiling.exchange(true)) return;
    Log("PROFILE: sampling the game main thread for " + std::to_string(ms / 1000) + " s, stay in the battle");
    const int N = 12000;
    auto rips = new ULONG_PTR[N];
    int n = 0;
    ULONGLONG end = GetTickCount64() + ms;
    while (GetTickCount64() < end && n < N)
    {
        if (SuspendThread(h) != static_cast<DWORD>(-1))
        {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(h, &ctx)) rips[n++] = ctx.Rip;
            ResumeThread(h);
        }
        Sleep(1);
    }
    std::map<std::string, int> mods;
    std::map<ULONG_PTR, int> hot;
    for (int i = 0; i < n; ++i)
    {
        std::string d = DescribeAny(rips[i]);
        size_t plus = d.find('+');
        mods[d.empty() ? std::string("(other)") : d.substr(0, plus)]++;
        hot[rips[i] & ~static_cast<ULONG_PTR>(0x3F)]++;
    }
    std::vector<std::pair<int, std::string>> m;
    for (auto const& kv : mods) m.push_back({ kv.second, kv.first });
    std::sort(m.rbegin(), m.rend());
    Log("PROFILE: " + std::to_string(n) + " samples, share per module:");
    for (size_t i = 0; i < m.size() && i < 8; ++i)
        Log("  " + std::to_string(m[i].first * 100 / (n ? n : 1)) + "%  " + m[i].second);
    std::vector<std::pair<int, ULONG_PTR>> hv;
    for (auto const& kv : hot) hv.push_back({ kv.second, kv.first });
    std::sort(hv.rbegin(), hv.rend());
    Log("PROFILE: hottest code blocks (64 bytes each):");
    for (size_t i = 0; i < hv.size() && i < 12; ++i)
        Log("  " + std::to_string(hv[i].first * 100 / (n ? n : 1)) + "%  " + DescribeSym(hv[i].second));
    delete[] rips;
    g_profiling = false;
}

// The main thread mostly spins waiting for another thread: find which game threads burn CPU and where.

// ---- who calls into D3D/ntdll: find the nearest game-code return address on a suspended thread's stack
static bool CxInGame(ULONG_PTR a)
{
    for (auto m : g_modules)
    {
        ULONG_PTR b = reinterpret_cast<ULONG_PTR>(m->base);
        if (a >= b && a < b + m->size) return true;
    }
    return false;
}
static bool CxLooksLikeRet(ULONG_PTR a)       // the bytes before a return address must end a call instruction
{
    auto p = reinterpret_cast<const uint8_t*>(a);
    return p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10) || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) || (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10);
}
static ULONG_PTR CxFindGameRet(ULONG_PTR rsp)   // no C++ objects here (SafeCopy uses __try)
{
    ULONG_PTR buf[1024];
    size_t n = sizeof buf;
    while (n >= 256 && !SafeCopy(buf, reinterpret_cast<const void*>(rsp), n)) n /= 2;
    if (n < 256) return 0;
    for (size_t i = 0; i < n / sizeof(ULONG_PTR); ++i)
        if (CxInGame(buf[i]) && CxLooksLikeRet(buf[i])) return buf[i];
    return 0;
}
struct StkSample { ULONG_PTR leaf, game; };

static void ProfileWorkers()
{
    std::vector<HANDLE> hs;
    AcquireSRWLockShared(&g_trackLock); hs = g_trackedThreads; ReleaseSRWLockShared(&g_trackLock);
    using GTT = BOOL(WINAPI*)(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto gtt = k ? reinterpret_cast<GTT>(GetProcAddress(k, "GetThreadTimes")) : nullptr;
    if (!gtt || hs.empty()) { Log("PROFILE: no worker threads to measure"); return; }
    auto times = [&](std::vector<ULONGLONG>& out)
    {
        out.assign(hs.size(), 0);
        for (size_t i = 0; i < hs.size(); ++i)
        {
            FILETIME c, e, kt, ut;
            if (gtt(hs[i], &c, &e, &kt, &ut))
                out[i] = ((static_cast<ULONGLONG>(kt.dwHighDateTime) << 32) | kt.dwLowDateTime) +
                         ((static_cast<ULONGLONG>(ut.dwHighDateTime) << 32) | ut.dwLowDateTime);
        }
    };
    std::vector<ULONGLONG> t0, t1;
    times(t0); ULONGLONG w0 = GetTickCount64();
    Sleep(3000);
    times(t1); ULONGLONG w1 = GetTickCount64();
    std::vector<std::pair<int, size_t>> busy;      // cpu% (of one core), index
    for (size_t i = 0; i < hs.size(); ++i)
    {
        int pct = static_cast<int>(double(t1[i] - t0[i]) / (double(w1 - w0) * 10000.0) * 100.0);
        if (pct >= 3) busy.push_back({ pct, i });
    }
    std::sort(busy.rbegin(), busy.rend());
    Log("PROFILE: " + std::to_string(hs.size()) + " game threads, " + std::to_string(busy.size()) + " used 3% or more of a core:");
    for (size_t i = 0; i < busy.size() && i < 8; ++i) Log("  thread #" + std::to_string(busy[i].second) + " " + std::to_string(busy[i].first) + "%");
    size_t top = busy.size() < 3 ? busy.size() : 3;
    if (!top) return;
    const int N = 4000;
    std::vector<std::vector<ULONG_PTR>> rips(top);
    for (auto& v : rips) v.reserve(N);
    std::vector<std::vector<StkSample>> stk(top);
    for (auto& v : stk) v.reserve(N);
    ULONGLONG end = GetTickCount64() + 4000;
    while (GetTickCount64() < end)
    {
        for (size_t j = 0; j < top; ++j)
        {
            HANDLE h = hs[busy[j].second];
            if (rips[j].size() >= static_cast<size_t>(N)) continue;
            if (SuspendThread(h) != static_cast<DWORD>(-1))
            {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(h, &ctx))
                {
                    rips[j].push_back(ctx.Rip);   // reserved: no allocation here
                    stk[j].push_back({ ctx.Rip, CxInGame(ctx.Rip) ? ctx.Rip : CxFindGameRet(ctx.Rsp) });
                }
                ResumeThread(h);
            }
        }
        Sleep(1);
    }
    for (size_t j = 0; j < top; ++j)
    {
        std::map<ULONG_PTR, int> hot;
        for (auto r : rips[j]) hot[r & ~static_cast<ULONG_PTR>(0x3F)]++;
        std::vector<std::pair<int, ULONG_PTR>> hv;
        for (auto const& kv : hot) hv.push_back({ kv.second, kv.first });
        std::sort(hv.rbegin(), hv.rend());
        int n = static_cast<int>(rips[j].size());
        Log("PROFILE: thread #" + std::to_string(busy[j].second) + " (" + std::to_string(busy[j].first) + "% cpu), hottest blocks of " + std::to_string(n) + " samples:");
        for (size_t i = 0; i < hv.size() && i < 6; ++i)
            Log("  " + std::to_string(hv[i].first * 100 / (n ? n : 1)) + "%  " + DescribeSym(hv[i].second));
        // who in the game is behind the time: nearest game return address on the stack, with the module the thread was in
        std::map<ULONG_PTR, std::string> leafName;
        std::map<std::pair<ULONG_PTR, std::string>, int> agg;
        std::map<std::string, int> byMod;
        for (auto const& sm : stk[j])
        {
            ULONG_PTR key = sm.leaf & ~static_cast<ULONG_PTR>(0xFFF);
            auto it = leafName.find(key);
            if (it == leafName.end())
            {
                std::string d = DescribeAny(sm.leaf); auto pl = d.find('+');
                it = leafName.emplace(key, pl == std::string::npos ? d : d.substr(0, pl)).first;
            }
            agg[{ sm.game, it->second }]++; byMod[it->second]++;
        }
        std::vector<std::pair<int, std::string>> mv;
        for (auto const& kv : byMod) mv.push_back({ kv.second, kv.first });
        std::sort(mv.rbegin(), mv.rend());
        std::string ms = "PROFILE: thread #" + std::to_string(busy[j].second) + " time by module: ";
        for (size_t i = 0; i < mv.size() && i < 6; ++i) ms += mv[i].second + " " + std::to_string(mv[i].first * 100 / (n ? n : 1)) + "%, ";
        Log(ms);
        std::vector<std::pair<int, std::pair<ULONG_PTR, std::string>>> av;
        for (auto const& kv : agg) av.push_back({ kv.second, kv.first });
        std::sort(av.rbegin(), av.rend());
        Log("PROFILE: thread #" + std::to_string(busy[j].second) + " top game call sites (share of samples, where the thread was):");
        for (size_t i = 0; i < av.size() && i < 10; ++i)
            Log("  " + std::to_string(av[i].first * 100 / (n ? n : 1)) + "%  " + (av[i].second.first ? Describe(av[i].second.first, true) : std::string("(no game frame)")) + "  in " + av[i].second.second);
    }
}

// L3 + R3 together toggles the overlay.
static void OverlayPadThread()
{
    winrt::init_apartment();
    using namespace winrt::Windows::Gaming::Input;
    bool prev = false;
    for (;;)
    {
        Sleep(50);
        try
        {
            bool both = false;
            for (auto const& p : Gamepad::Gamepads())
            {
                auto b = p.GetCurrentReading().Buttons;
                if ((b & GamepadButtons::LeftThumbstick) == GamepadButtons::LeftThumbstick &&
                    (b & GamepadButtons::RightThumbstick) == GamepadButtons::RightThumbstick) both = true;
            }
            if (both && !prev)
            {
                g_ovOn = !g_ovOn;
                Log(std::string("OVERLAY: ") + (g_ovOn ? "on" : "off"));
                if (g_ovOn) std::thread([] { ProfileMainThread(10000); ProfileWorkers(); }).detach();     // profile while the overlay is switched on
            }
            prev = both;
        }
        catch (...) {}
    }
}

static void OverlayStart()
{
    std::thread(OverlayStatsThread).detach();
    std::thread(OverlayPadThread).detach();
    std::thread(BoostBusyThreads).detach();
    std::thread(MemWatch).detach();
    Log("OVERLAY: ready (L3 + R3 toggles it)");
}
