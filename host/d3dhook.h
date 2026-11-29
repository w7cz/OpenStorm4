// d3dhook.h - translates the game's DXGI window-swapchain calls to the Xbox/UWP model.
// The game builds: device -> IDXGIDevice -> GetAdapter -> GetParent(factory) -> CreateSwapChain(fake HWND).
// We copy the vtable of each object on that chain and replace a few entries (per object, never shared).
#pragma once
#include <atomic>
#include <map>
#include <dxgi1_4.h>
#include <d3d11_4.h>
#include <string>
#include <vector>

static IDXGIAdapter3* g_ovAdapter = nullptr;             // for VRAM numbers (overlay / heartbeat)
static std::atomic<int> g_ovPresentMs10{ 0 };           // time spent inside Present, 0.1 ms units (smoothed)
static void* g_coreWindowUnk = nullptr;                 // CoreWindow as IUnknown*, set by the host UI thread
static std::atomic<bool> g_hostReleaseSc{ false };      // game asks the host to drop its own swapchain
static std::atomic<bool> g_hostReleased{ false };       // host confirms

using VFn = void*;
static std::map<void*, void**> g_patched;               // object -> its private vtable (avoid double patching)
static std::map<void*, void**> g_origVt;                // object -> the real vtable

// While DXGI/D3D11 work on the objects internally, give them their REAL vtables back
// (their internals may compare or read the vtable), then re-install ours.
static void SetVtables(bool ours)
{
    for (auto const& kv : g_patched)
    {
        void** vt = ours ? kv.second : g_origVt[kv.first];
        __try { *reinterpret_cast<void***>(kv.first) = vt; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// Copy the object's vtable (as many slots as can be read) and point the object at the copy.
static void** PatchVtable(void* obj, size_t maxSlots, std::initializer_list<std::pair<int, VFn>> repl, VFn* origOut)
{
    if (!obj) return nullptr;
    auto it = g_patched.find(obj);
    if (it != g_patched.end()) return it->second;
    void** vt = *reinterpret_cast<void***>(obj);
    // MSVC keeps RTTI info at vtable[-1]: copy it too, the DXGI/D3D11 internals read it
    auto raw = new void*[maxSlots + 1]();      // zero-filled: slots we could not copy must never hold garbage
    auto copy = raw + 1;
    size_t n = maxSlots;
    while (n > 8 && !SafeCopy(raw, vt - 1, (n + 1) * sizeof(void*))) n -= 4;
    if (n <= 8) { delete[] raw; return nullptr; }
    int k = 0;
    for (auto const& r : repl)
    {
        if (origOut) origOut[k] = copy[r.first];
        ++k;
        copy[r.first] = r.second;
    }
    g_origVt[obj] = vt;
    *reinterpret_cast<void***>(obj) = copy;
    g_patched[obj] = copy;
    return copy;
}

static void LogOnce(const char* what, HRESULT hr)
{
    Log(std::string("DXGI: ") + what + " -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
}

// ---- swapchain (IDXGISwapChain slots: 10 SetFullscreenState, 11 GetFullscreenState, 13 ResizeBuffers, 14 ResizeTarget)
static VFn o_sc[5];
static void OverlayOnPresent(IDXGISwapChain* sc);        // defined in overlay.h
static void CxStatsTick();                               // D3D11 call counter, defined below
static void CxMemTrim(IDXGISwapChain* sc);               // 3-layer memory clean-up, defined below
static std::atomic<bool> g_trimPending{ false };         // set by ShimVirtualAlloc for allocations of 64 MiB or more (a level is loading)
static std::atomic<ULONGLONG> g_trimSetAt{ 0 };          // GetTickCount64() when it was set
static HRESULT STDMETHODCALLTYPE H_SetFullscreenState(void*, BOOL, void*) { return S_OK; }
static HRESULT STDMETHODCALLTYPE H_GetFullscreenState(void*, BOOL* fs, void** tgt)
{
    if (fs) *fs = FALSE;
    if (tgt) *tgt = nullptr;
    return S_OK;
}
static UINT g_scW = 0, g_scH = 0;                        // size the swapchain was created with
static HRESULT STDMETHODCALLTYPE H_ResizeBuffers(void* self, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    if (g_scW && w && h && (w != g_scW || h != g_scH))
    {
        // Changing the resolution while playing crashes. The new value is written to config.ini by the game
        // (WritePrivateProfileString), so it is used after the next launch.
        Log("SETTINGS: runtime resolution change " + std::to_string(w) + "x" + std::to_string(h) + " ignored, saved to config.ini, restart the app");
        return S_OK;
    }
    HRESULT hr = reinterpret_cast<Fn>(o_sc[2])(self, n < 2 ? 2 : n, w, h, f, 0);
    LogOnce("SwapChain::ResizeBuffers", hr);
    return hr;
}
static HRESULT STDMETHODCALLTYPE H_ResizeTarget(void*, const void*) { return S_OK; }
static HRESULT STDMETHODCALLTYPE H_Present(void* self, UINT sync, UINT flags)
{
    CxMemTrim(reinterpret_cast<IDXGISwapChain*>(self));
    CxStatsTick();
    OverlayOnPresent(reinterpret_cast<IDXGISwapChain*>(self));     // frame counter + optional overlay
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, UINT);
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
    HRESULT hr = reinterpret_cast<Fn>(o_sc[4])(self, sync, flags);
    QueryPerformanceCounter(&b);
    int ms10 = static_cast<int>((b.QuadPart - a.QuadPart) * 10000 / freq.QuadPart);
    g_ovPresentMs10 = (g_ovPresentMs10.load() * 7 + ms10) / 8;     // long Present = the GPU/swapchain is the bottleneck
    return hr;
}

// ---- factory (IDXGIFactory slots: 8 MakeWindowAssociation, 10 CreateSwapChain)
static VFn o_fac[2];
static HRESULT STDMETHODCALLTYPE H_MakeWindowAssociation(void*, HWND, UINT) { return S_OK; }
static HRESULT STDMETHODCALLTYPE H_CreateSwapChain(void* factory, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out)
{
    Log("DXGI: CreateSwapChain called on factory " + Hex(reinterpret_cast<ULONG_PTR>(factory)));
    Log("DXGI: game CreateSwapChain: " + std::to_string(d ? d->BufferDesc.Width : 0) + "x" + std::to_string(d ? d->BufferDesc.Height : 0) +
        " fmt " + std::to_string(d ? d->BufferDesc.Format : 0) + " buffers " + std::to_string(d ? d->BufferCount : 0) +
        " effect " + std::to_string(d ? d->SwapEffect : 0) + " windowed " + std::to_string(d ? d->Windowed : 0));
    if (!d || !out || !g_coreWindowUnk)
    {
        Log(std::string("DXGI: CreateSwapChain refused: desc=") + (d ? "ok" : "NULL") + " out=" + (out ? "ok" : "NULL") +
            " coreWindow=" + (g_coreWindowUnk ? "ok" : "NULL"));
        return DXGI_ERROR_INVALID_CALL;
    }

    // only one swapchain per CoreWindow: ask the UI thread to drop the green-screen one first
    g_hostReleased = false;
    g_hostReleaseSc = true;
    for (int i = 0; i < 200 && !g_hostReleased; ++i) Sleep(10);
    Log(std::string("DXGI: host swapchain released: ") + (g_hostReleased ? "yes" : "TIMEOUT"));

    SetVtables(false);
    IDXGIFactory2* f2 = nullptr;
    HRESULT hr = reinterpret_cast<IUnknown*>(factory)->QueryInterface(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&f2));
    if (FAILED(hr)) { SetVtables(true); LogOnce("QI IDXGIFactory2", hr); return hr; }

    DXGI_SWAP_CHAIN_DESC1 d1{};
    d1.Width = d->BufferDesc.Width;
    d1.Height = d->BufferDesc.Height;
    d1.Format = d->BufferDesc.Format;
    g_scW = d->BufferDesc.Width; g_scH = d->BufferDesc.Height;
    d1.SampleDesc.Count = 1;
    d1.BufferUsage = d->BufferUsage ? d->BufferUsage : DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d1.BufferCount = d->BufferCount < 2 ? 2 : d->BufferCount;
    d1.Scaling = DXGI_SCALING_STRETCH;      // the game asks 2560x1440 but the window is another size: scale, do not crop
    d1.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d1.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    d1.Flags = 0;

    IDXGISwapChain1* sc1 = nullptr;
    hr = f2->CreateSwapChainForCoreWindow(dev, reinterpret_cast<IUnknown*>(g_coreWindowUnk), &d1, nullptr, &sc1);
    if (FAILED(hr))
    {
        LogOnce("CreateSwapChainForCoreWindow with STRETCH", hr);
        d1.Scaling = DXGI_SCALING_NONE;
        hr = f2->CreateSwapChainForCoreWindow(dev, reinterpret_cast<IUnknown*>(g_coreWindowUnk), &d1, nullptr, &sc1);
    }
    f2->Release();
    SetVtables(true);
    LogOnce("CreateSwapChainForCoreWindow", hr);
    if (FAILED(hr)) return hr;

    IDXGISwapChain* sc = nullptr;
    hr = sc1->QueryInterface(__uuidof(IDXGISwapChain), reinterpret_cast<void**>(&sc));
    sc1->Release();
    if (FAILED(hr)) return hr;
    PatchVtable(sc, 64, { { 10, reinterpret_cast<VFn>(&H_SetFullscreenState) }, { 11, reinterpret_cast<VFn>(&H_GetFullscreenState) },
                          { 13, reinterpret_cast<VFn>(&H_ResizeBuffers) }, { 14, reinterpret_cast<VFn>(&H_ResizeTarget) },
                          { 8, reinterpret_cast<VFn>(&H_Present) } }, o_sc);
    *out = sc;
    return S_OK;
}

// ---- adapter (IDXGIAdapter slots: 6 GetParent, 7 EnumOutputs)
static void PatchFactory(void* fac)
{
    PatchVtable(fac, 64, { { 8, reinterpret_cast<VFn>(&H_MakeWindowAssociation) }, { 10, reinterpret_cast<VFn>(&H_CreateSwapChain) } }, o_fac);
}

static VFn o_ad[2];
static HRESULT STDMETHODCALLTYPE H_AdapterGetParent(void* self, REFIID riid, void** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, REFIID, void**);
    HRESULT hr = reinterpret_cast<Fn>(o_ad[0])(self, riid, out);
    LogOnce("Adapter::GetParent", hr);
    if (SUCCEEDED(hr) && out && *out) PatchFactory(*out);
    return hr;
}
static HRESULT STDMETHODCALLTYPE H_EnumOutputs(void* self, UINT i, void** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, void**);
    HRESULT hr = reinterpret_cast<Fn>(o_ad[1])(self, i, out);
    LogOnce("Adapter::EnumOutputs", hr);
    return hr;
}

// ---- IDXGIDevice (slot 7 GetAdapter)
static VFn o_dd[1];
static HRESULT STDMETHODCALLTYPE H_GetAdapter(void* self, void** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
    HRESULT hr = reinterpret_cast<Fn>(o_dd[0])(self, out);
    LogOnce("IDXGIDevice::GetAdapter", hr);
    if (SUCCEEDED(hr) && out && *out)
        PatchVtable(*out, 32, { { 6, reinterpret_cast<VFn>(&H_AdapterGetParent) }, { 7, reinterpret_cast<VFn>(&H_EnumOutputs) } }, o_ad);
    return hr;
}
static void PatchDxgiDevice(void* dd)
{
    PatchVtable(dd, 32, { { 7, reinterpret_cast<VFn>(&H_GetAdapter) } }, o_dd);
}

// ---- ID3D11Device (slot 0 QueryInterface): when the game asks for IDXGIDevice, patch what comes back
static VFn o_dev[1];
static HRESULT STDMETHODCALLTYPE H_DeviceQI(void* self, REFIID riid, void** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, REFIID, void**);
    HRESULT hr = reinterpret_cast<Fn>(o_dev[0])(self, riid, out);
    if (SUCCEEDED(hr) && out && *out &&
        (riid == __uuidof(IDXGIDevice) || riid == __uuidof(IDXGIDevice1)))
    {
        Log("DXGI: game queried IDXGIDevice, patching it");
        PatchDxgiDevice(*out);
    }
    return hr;
}


// ---------------------------------------------------------------- D3D11 call counter (only when Storm4\count.txt exists)
// Counts what the game asks the immediate context to do, and how many state-setting calls repeat the state that is already
// set ("dups"). It changes nothing: every hook forwards to the real function. Result is logged every ~600 frames.
enum CxKind { C_DRAW, C_DRAWIDX, C_DRAWINST, C_DRAWIDXINST, C_DISPATCH, C_VSSHADER, C_PSSHADER, C_IALAYOUT, C_IATOPO, C_IAVB, C_IAIB,
              C_VSCB, C_PSCB, C_VSSRV, C_PSSRV, C_VSSAMP, C_PSSAMP, C_OMRT, C_OMBLEND, C_OMDS, C_RSSTATE, C_RSVP, C_RSSC,
              C_MAP, C_UNMAP, C_UPDATE, C_COPY, C_CLEARRTV, C_CLEARDSV, C_GETDATA, C_N };
static const char* const kCxName[C_N] = { "Draw", "DrawIndexed", "DrawInstanced", "DrawIdxInst", "Dispatch", "VSSetShader", "PSSetShader",
    "IASetInputLayout", "IASetTopology", "IASetVertexBuf", "IASetIndexBuf", "VSSetCB", "PSSetCB", "VSSetSRV", "PSSetSRV", "VSSetSampler",
    "PSSetSampler", "OMSetRT", "OMSetBlend", "OMSetDepth", "RSSetState", "RSSetViewport", "RSSetScissor", "Map", "Unmap", "UpdateSubres",
    "Copy", "ClearRTV", "ClearDSV", "GetData" };
static std::atomic<unsigned> g_cxCnt[C_N], g_cxDup[C_N];
static std::atomic<bool> g_cxOn{ false };       // stats logging (count.txt)
static std::atomic<bool> g_cxNoShadow{ false };  // skip draws into depth-only passes = shadow maps (noshadow.txt)
static std::atomic<bool> g_cxSkip768{ false }, g_cxSkip1536{ false };   // skip only one of the two shadow passes (skip768.txt / skip1536.txt)
static std::atomic<bool> g_cxHalfShadow{ false }; // redraw shadow maps only every 2nd frame (halfshadow.txt)
static unsigned g_cxFrame = 0;                   // Present counter
static std::atomic<bool> g_cxNoWait{ false };      // do not spin-wait for GPU timestamp queries (nowait.txt)
static std::atomic<unsigned> g_cxGd[2];            // GetData: served from cache, passed through
static ID3D11DeviceContext* g_cxCtx = nullptr;     // for the frame gate below
static ID3D11Query* g_cxFq[4] = {};                 // ring of end-of-frame event queries
static int g_cxMaxFlight = 2;                       // frames the CPU may run ahead of the GPU (nowait.txt: first character 1..3)
static unsigned g_cxFgFrame = 0;
static std::atomic<bool> g_cxFilter{ false };   // skip calls that repeat the current state (filter.txt)
static void** g_cxReal = nullptr;
using CxSelf = ID3D11DeviceContext*;
template<class F> static F CxO(int slot) { return reinterpret_cast<F>(g_cxReal[slot]); }
static inline void Cx(int k) { g_cxCnt[k].fetch_add(1, std::memory_order_relaxed); }
static inline void CxD(int k) { g_cxDup[k].fetch_add(1, std::memory_order_relaxed); }

// Returns true if all 'num' entries from 'start' equal what the cache holds; updates the cache either way.
static bool CxSame(void** cache, UINT cap, UINT start, UINT num, void* const* in)
{
    if (!num || start + num > cap) return false;
    bool same = true;
    for (UINT i = 0; i < num; ++i)
    {
        void* v = in ? in[i] : nullptr;
        if (cache[start + i] != v) { same = false; cache[start + i] = v; }
    }
    return same;
}

static void* c_vs, * c_ps, * c_il, * c_ib, * c_bs, * c_ds, * c_rs, * c_dsv;
static int c_topo = -1; static UINT c_ibFmt, c_ibOff, c_mask, c_ref, c_rtN, c_vpN, c_scN;
static void* c_vsCB[16], * c_psCB[16], * c_vsSRV[128], * c_psSRV[128], * c_vsSmp[16], * c_psSmp[16], * c_vb[16], * c_rt[8];
static UINT c_vbStr[16], c_vbOff[16];
static float c_bf[4];
static D3D11_VIEWPORT c_vp[16]; static D3D11_RECT c_sc[16];

// After anything that can change bindings behind our back, forget what we think is bound (a sentinel never equals a real pointer).
static void* const kCxUnk = reinterpret_cast<void*>(~static_cast<ULONG_PTR>(0));
static void CxInvalidateSrv() { for (auto& p : c_vsSRV) p = kCxUnk; for (auto& p : c_psSRV) p = kCxUnk; }
static void CxInvalidateAll()
{
    CxInvalidateSrv();
    for (auto& p : c_vsCB) p = kCxUnk; for (auto& p : c_psCB) p = kCxUnk; for (auto& p : c_vsSmp) p = kCxUnk; for (auto& p : c_psSmp) p = kCxUnk;
    for (auto& p : c_vb) p = kCxUnk; for (auto& p : c_rt) p = kCxUnk;
    c_vs = c_ps = c_il = c_ib = c_bs = c_ds = c_rs = c_dsv = kCxUnk; c_topo = -2; c_rtN = c_vpN = c_scN = 0xFFFFFFFFu; c_ibFmt = c_ibOff = 0xFFFFFFFFu;
    c_mask = c_ref = 0xFFFFFFFFu;
    for (UINT i = 0; i < 16; ++i) c_vbStr[i] = c_vbOff[i] = 0xFFFFFFFFu;
}

// Per-pass draw histogram: which render-target size / depth-only passes the draws go to (render thread only, plain counters).
struct CxPass { UINT w, h, nrt; bool dsv; unsigned draws; };
static CxPass g_cxPass[24]; static int g_cxPassN = 0;
static inline void CxPassDraw()
{
    UINT w = c_vpN != 0xFFFFFFFFu && c_vpN ? static_cast<UINT>(c_vp[0].Width) : 0, h = c_vpN != 0xFFFFFFFFu && c_vpN ? static_cast<UINT>(c_vp[0].Height) : 0;
    UINT nrt = c_rtN == 0xFFFFFFFFu ? 99 : c_rtN; bool ds = c_dsv && c_dsv != kCxUnk;
    for (int i = 0; i < g_cxPassN; ++i)
        if (g_cxPass[i].w == w && g_cxPass[i].h == h && g_cxPass[i].nrt == nrt && g_cxPass[i].dsv == ds) { ++g_cxPass[i].draws; return; }
    if (g_cxPassN < 24) g_cxPass[g_cxPassN++] = { w, h, nrt, ds, 1 };
}

// Depth-only pass (no render target, depth bound) = shadow map: the log showed 1536x1536 and 768x768 passes of this kind.
static void* g_cxShDsv[8]; static int g_cxShN = 0;      // depth views seen in such passes on frames where we let them draw
static inline bool CxInShadowPass() { return c_rtN == 0 && c_dsv && c_dsv != kCxUnk; }
static inline bool CxIsShDsv(void* v) { for (int i = 0; i < g_cxShN; ++i) if (g_cxShDsv[i] == v) return true; return false; }
static inline bool CxSkipDraw()
{
    if (!CxInShadowPass()) return false;
    if (g_cxNoShadow) return true;
    UINT vw = static_cast<UINT>(c_vp[0].Width);
    if (g_cxSkip768 && vw == 768) return true;
    if (g_cxSkip1536 && vw == 1536) return true;
    if (!g_cxHalfShadow) return false;
    if (!CxIsShDsv(c_dsv))
    {
        if (!(g_cxFrame & 1) && g_cxShN < 8) g_cxShDsv[g_cxShN++] = c_dsv;      // learn only on frames that draw
        return false;
    }
    return (g_cxFrame & 1) != 0;       // odd frame: keep last frame's shadow map
}

// Time spent inside the real D3D calls, per category (render thread CPU time; only measured when count.txt is on).
enum CxTimeKind { T_DRAW, T_SET, T_UPDATE, T_MAP, T_CLEAR, T_COPY, T_DISP, T_GETDATA, T_N };
static const char* const kCxTName[T_N] = { "draw", "set-state", "UpdateSubresource", "Map+Unmap", "clear", "copy", "dispatch", "GetData(query wait)" };
static std::atomic<long long> g_cxTicks[T_N];
static std::atomic<unsigned> g_cxUpd[5], g_cxMapT[6];     // UpdateSubresource targets / Map types
struct CxTimer
{
    int k; LARGE_INTEGER a{};
    explicit CxTimer(int kk) : k(kk) { if (g_cxOn) QueryPerformanceCounter(&a); }
    ~CxTimer() { if (g_cxOn && a.QuadPart) { LARGE_INTEGER b; QueryPerformanceCounter(&b); g_cxTicks[k].fetch_add(b.QuadPart - a.QuadPart, std::memory_order_relaxed); } }
};

#define CXV void STDMETHODCALLTYPE
static CXV X_Draw(CxSelf c, UINT a, UINT b) { CxTimer _t(T_DRAW); Cx(C_DRAW); CxPassDraw(); if (CxSkipDraw()) return; CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT)>(13)(c, a, b); }
static CXV X_DrawIndexed(CxSelf c, UINT a, UINT b, INT d) { CxTimer _t(T_DRAW); Cx(C_DRAWIDX); CxPassDraw(); if (CxSkipDraw()) return; CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, INT)>(12)(c, a, b, d); }
static CXV X_DrawInstanced(CxSelf c, UINT a, UINT b, UINT d, UINT e) { CxTimer _t(T_DRAW); Cx(C_DRAWINST); CxPassDraw(); if (CxSkipDraw()) return; CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, UINT, UINT)>(21)(c, a, b, d, e); }
static CXV X_DrawIndexedInstanced(CxSelf c, UINT a, UINT b, UINT d, INT e, UINT f) { CxTimer _t(T_DRAW); Cx(C_DRAWIDXINST); CxPassDraw(); if (CxSkipDraw()) return; CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, UINT, INT, UINT)>(20)(c, a, b, d, e, f); }
static CXV X_Dispatch(CxSelf c, UINT a, UINT b, UINT d) { CxTimer _t(T_DISP); Cx(C_DISPATCH); CxInvalidateSrv(); CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, UINT)>(41)(c, a, b, d); }

static CXV X_VSSetShader(CxSelf c, ID3D11VertexShader* s, ID3D11ClassInstance* const* ci, UINT n)
{ CxTimer _t(T_SET); Cx(C_VSSHADER); if (!n && s == c_vs) { CxD(C_VSSHADER); if (g_cxFilter) return; } c_vs = s; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11VertexShader*, ID3D11ClassInstance* const*, UINT)>(11)(c, s, ci, n); }
static CXV X_PSSetShader(CxSelf c, ID3D11PixelShader* s, ID3D11ClassInstance* const* ci, UINT n)
{ CxTimer _t(T_SET); Cx(C_PSSHADER); if (!n && s == c_ps) { CxD(C_PSSHADER); if (g_cxFilter) return; } c_ps = s; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT)>(9)(c, s, ci, n); }
static CXV X_IASetInputLayout(CxSelf c, ID3D11InputLayout* l)
{ CxTimer _t(T_SET); Cx(C_IALAYOUT); if (l == c_il) { CxD(C_IALAYOUT); if (g_cxFilter) return; } c_il = l; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11InputLayout*)>(17)(c, l); }
static CXV X_IASetPrimitiveTopology(CxSelf c, D3D11_PRIMITIVE_TOPOLOGY t)
{ CxTimer _t(T_SET); Cx(C_IATOPO); if (static_cast<int>(t) == c_topo) { CxD(C_IATOPO); if (g_cxFilter) return; } c_topo = static_cast<int>(t); CxO<void(STDMETHODCALLTYPE*)(CxSelf, D3D11_PRIMITIVE_TOPOLOGY)>(24)(c, t); }
static CXV X_IASetVertexBuffers(CxSelf c, UINT st, UINT n, ID3D11Buffer* const* b, const UINT* strides, const UINT* offs)
{ CxTimer _t(T_SET);
    Cx(C_IAVB);
    bool same = CxSame(c_vb, 16, st, n, reinterpret_cast<void* const*>(b));
    if (n && st + n <= 16)
        for (UINT i = 0; i < n; ++i)
        {
            UINT s2 = strides ? strides[i] : 0, o2 = offs ? offs[i] : 0;
            if (c_vbStr[st + i] != s2 || c_vbOff[st + i] != o2) { same = false; c_vbStr[st + i] = s2; c_vbOff[st + i] = o2; }
        }
    if (same) CxD(C_IAVB);
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11Buffer* const*, const UINT*, const UINT*)>(18)(c, st, n, b, strides, offs);
}
static CXV X_IASetIndexBuffer(CxSelf c, ID3D11Buffer* b, DXGI_FORMAT f, UINT o)
{ CxTimer _t(T_SET);
    Cx(C_IAIB); if (b == c_ib && static_cast<UINT>(f) == c_ibFmt && o == c_ibOff) CxD(C_IAIB);
    c_ib = b; c_ibFmt = static_cast<UINT>(f); c_ibOff = o;
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Buffer*, DXGI_FORMAT, UINT)>(19)(c, b, f, o);
}
static CXV X_VSSetConstantBuffers(CxSelf c, UINT st, UINT n, ID3D11Buffer* const* b)
{ CxTimer _t(T_SET); Cx(C_VSCB); if (CxSame(c_vsCB, 16, st, n, reinterpret_cast<void* const*>(b))) { CxD(C_VSCB); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11Buffer* const*)>(7)(c, st, n, b); }
static CXV X_PSSetConstantBuffers(CxSelf c, UINT st, UINT n, ID3D11Buffer* const* b)
{ CxTimer _t(T_SET); Cx(C_PSCB); if (CxSame(c_psCB, 16, st, n, reinterpret_cast<void* const*>(b))) { CxD(C_PSCB); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11Buffer* const*)>(16)(c, st, n, b); }
static CXV X_VSSetShaderResources(CxSelf c, UINT st, UINT n, ID3D11ShaderResourceView* const* v)
{ CxTimer _t(T_SET); Cx(C_VSSRV); if (CxSame(c_vsSRV, 128, st, n, reinterpret_cast<void* const*>(v))) { CxD(C_VSSRV); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11ShaderResourceView* const*)>(25)(c, st, n, v); }
static CXV X_PSSetShaderResources(CxSelf c, UINT st, UINT n, ID3D11ShaderResourceView* const* v)
{ CxTimer _t(T_SET); Cx(C_PSSRV); if (CxSame(c_psSRV, 128, st, n, reinterpret_cast<void* const*>(v))) { CxD(C_PSSRV); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11ShaderResourceView* const*)>(8)(c, st, n, v); }
static CXV X_VSSetSamplers(CxSelf c, UINT st, UINT n, ID3D11SamplerState* const* v)
{ CxTimer _t(T_SET); Cx(C_VSSAMP); if (CxSame(c_vsSmp, 16, st, n, reinterpret_cast<void* const*>(v))) { CxD(C_VSSAMP); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11SamplerState* const*)>(26)(c, st, n, v); }
static CXV X_PSSetSamplers(CxSelf c, UINT st, UINT n, ID3D11SamplerState* const* v)
{ CxTimer _t(T_SET); Cx(C_PSSAMP); if (CxSame(c_psSmp, 16, st, n, reinterpret_cast<void* const*>(v))) { CxD(C_PSSAMP); if (g_cxFilter) return; } CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, UINT, ID3D11SamplerState* const*)>(10)(c, st, n, v); }
static CXV X_OMSetRenderTargets(CxSelf c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d)
{ CxTimer _t(T_SET);
    Cx(C_OMRT);
    bool same = (n == c_rtN && d == c_dsv);
    for (UINT i = 0; i < n && i < 8; ++i) { void* v = r ? r[i] : nullptr; if (c_rt[i] != v) { same = false; c_rt[i] = v; } }
    if (same) CxD(C_OMRT); else CxInvalidateSrv();      // binding a resource as render target silently unbinds it as SRV
    c_rtN = n; c_dsv = d;
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*)>(33)(c, n, r, d);
}
static CXV X_OMSetBlendState(CxSelf c, ID3D11BlendState* s, const FLOAT* f, UINT m)
{ CxTimer _t(T_SET);
    Cx(C_OMBLEND);
    float ff[4] = { 1, 1, 1, 1 }; if (f) memcpy(ff, f, sizeof ff);
    if (s == c_bs && m == c_mask && !memcmp(ff, c_bf, sizeof ff)) { CxD(C_OMBLEND); if (g_cxFilter) return; }
    c_bs = s; c_mask = m; memcpy(c_bf, ff, sizeof ff);
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11BlendState*, const FLOAT*, UINT)>(35)(c, s, f, m);
}
static CXV X_OMSetDepthStencilState(CxSelf c, ID3D11DepthStencilState* s, UINT r)
{ CxTimer _t(T_SET); Cx(C_OMDS); if (s == c_ds && r == c_ref) { CxD(C_OMDS); if (g_cxFilter) return; } c_ds = s; c_ref = r; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11DepthStencilState*, UINT)>(36)(c, s, r); }
static CXV X_RSSetState(CxSelf c, ID3D11RasterizerState* s)
{ CxTimer _t(T_SET); Cx(C_RSSTATE); if (s == c_rs) { CxD(C_RSSTATE); if (g_cxFilter) return; } c_rs = s; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11RasterizerState*)>(43)(c, s); }
static CXV X_RSSetViewports(CxSelf c, UINT n, const D3D11_VIEWPORT* v)
{ CxTimer _t(T_SET);
    Cx(C_RSVP);
    if (n && n <= 16 && v) { if (n == c_vpN && !memcmp(c_vp, v, n * sizeof(D3D11_VIEWPORT))) { CxD(C_RSVP); if (g_cxFilter) return; } memcpy(c_vp, v, n * sizeof(D3D11_VIEWPORT)); c_vpN = n; }
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, const D3D11_VIEWPORT*)>(44)(c, n, v);
}
static CXV X_RSSetScissorRects(CxSelf c, UINT n, const D3D11_RECT* v)
{ CxTimer _t(T_SET);
    Cx(C_RSSC);
    if (n && n <= 16 && v) { if (n == c_scN && !memcmp(c_sc, v, n * sizeof(D3D11_RECT))) { CxD(C_RSSC); if (g_cxFilter) return; } memcpy(c_sc, v, n * sizeof(D3D11_RECT)); c_scN = n; }
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, const D3D11_RECT*)>(45)(c, n, v);
}
static HRESULT STDMETHODCALLTYPE X_Map(CxSelf c, ID3D11Resource* r, UINT sub, D3D11_MAP t, UINT fl, D3D11_MAPPED_SUBRESOURCE* m)
{
    CxTimer _t(T_MAP); Cx(C_MAP);
    if (t < 6) g_cxMapT[t].fetch_add(1, std::memory_order_relaxed);
    return CxO<HRESULT(STDMETHODCALLTYPE*)(CxSelf, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*)>(14)(c, r, sub, t, fl, m);
}
static CXV X_Unmap(CxSelf c, ID3D11Resource* r, UINT sub) { CxTimer _t(T_MAP); Cx(C_UNMAP); CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Resource*, UINT)>(15)(c, r, sub); }
static CXV X_UpdateSubresource(CxSelf c, ID3D11Resource* r, UINT sub, const D3D11_BOX* b, const void* d, UINT rp, UINT dp)
{
    Cx(C_UPDATE);
    if (g_cxOn && r)     // classify the target (not timed)
    {
        D3D11_RESOURCE_DIMENSION dim; r->GetType(&dim);
        int k = 4;       // 0 constant buffer, 1 vertex/index buffer, 2 other buffer, 3 constant buffer with a box, 4 texture
        if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
        {
            ID3D11Buffer* bf = nullptr;
            if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Buffer), reinterpret_cast<void**>(&bf))) && bf)
            {
                D3D11_BUFFER_DESC bd; bf->GetDesc(&bd);
                k = (bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) ? (b ? 3 : 0) : (bd.BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER)) ? 1 : 2;
                bf->Release();
            }
        }
        g_cxUpd[k].fetch_add(1, std::memory_order_relaxed);
    }
    CxTimer _t(T_UPDATE);
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT)>(48)(c, r, sub, b, d, rp, dp);
}
static CXV X_CopyResource(CxSelf c, ID3D11Resource* d, ID3D11Resource* s) { CxTimer _t(T_COPY); Cx(C_COPY); CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Resource*, ID3D11Resource*)>(47)(c, d, s); }
static CXV X_CopySubresourceRegion(CxSelf c, ID3D11Resource* d, UINT ds, UINT x, UINT y, UINT z, ID3D11Resource* s, UINT ss, const D3D11_BOX* b)
{ CxTimer _t(T_COPY); Cx(C_COPY); CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*)>(46)(c, d, ds, x, y, z, s, ss, b); }
static CXV X_ClearRenderTargetView(CxSelf c, ID3D11RenderTargetView* v, const FLOAT* col) { CxTimer _t(T_CLEAR); Cx(C_CLEARRTV); CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11RenderTargetView*, const FLOAT*)>(50)(c, v, col); }
static CXV X_ClearDepthStencilView(CxSelf c, ID3D11DepthStencilView* v, UINT fl, FLOAT d, UINT8 s) { CxTimer _t(T_CLEAR); Cx(C_CLEARDSV); if (g_cxHalfShadow && (g_cxFrame & 1) && CxIsShDsv(v)) return; CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11DepthStencilView*, UINT, FLOAT, UINT8)>(53)(c, v, fl, d, s); }

static CXV X_OMSetRenderTargetsAndUAVs(CxSelf c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d, UINT us, UINT nu, ID3D11UnorderedAccessView* const* u, const UINT* ic)
{ CxTimer _t(T_SET); CxInvalidateSrv(); c_rtN = 0xFFFFFFFFu; CxO<void(STDMETHODCALLTYPE*)(CxSelf, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT, UINT, ID3D11UnorderedAccessView* const*, const UINT*)>(34)(c, n, r, d, us, nu, u, ic); }
static CXV X_ExecuteCommandList(CxSelf c, ID3D11CommandList* l, BOOL restore)
{ CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11CommandList*, BOOL)>(58)(c, l, restore); CxInvalidateAll(); }
static CXV X_ClearState(CxSelf c) { CxO<void(STDMETHODCALLTYPE*)(CxSelf)>(110)(c); CxInvalidateAll(); }

// The game polls GPU timestamp queries in a tight loop (call [vtable+0xE8] = ID3D11DeviceContext::GetData, flags 0, retry until S_OK):
// the render thread spins until the GPU has finished the frame, so CPU and GPU work one after the other.
// With nowait.txt: if the result is not ready yet, hand back the last result of the same query instead of waiting.
struct CxQC { void* q; UINT size; unsigned char d[16]; };
static CxQC g_cxQc[64]; static int g_cxQcN = 0, g_cxQcNext = 0;
static HRESULT STDMETHODCALLTYPE X_GetData(CxSelf c, ID3D11Asynchronous* a, void* d, UINT sz, UINT fl)
{
    CxTimer _t(T_GETDATA); Cx(C_GETDATA);
    auto real = CxO<HRESULT(STDMETHODCALLTYPE*)(CxSelf, ID3D11Asynchronous*, void*, UINT, UINT)>(29);
    if (!g_cxNoWait || !a || !d || (sz != 8 && sz != 16) || fl != 0) return real(c, a, d, sz, fl);
    HRESULT hr = real(c, a, d, sz, 1 /*D3D11_ASYNC_GETDATA_DONOTFLUSH*/);
    int slot = -1;
    for (int i = 0; i < g_cxQcN; ++i) if (g_cxQc[i].q == a && g_cxQc[i].size == sz) { slot = i; break; }
    if (hr == S_OK)
    {
        if (slot < 0) { slot = g_cxQcN < 64 ? g_cxQcN++ : (g_cxQcNext++ & 63); g_cxQc[slot].q = a; g_cxQc[slot].size = sz; }
        memcpy(g_cxQc[slot].d, d, sz);
        g_cxGd[1].fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    if (hr == S_FALSE && slot >= 0)      // not ready: give the previous result of this query
    {
        memcpy(d, g_cxQc[slot].d, sz);
        g_cxGd[0].fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    g_cxGd[1].fetch_add(1, std::memory_order_relaxed);
    return real(c, a, d, sz, fl);        // first time for this query (nothing cached yet) or an error: normal blocking behaviour
}

#define CXR(slot, fn) { slot, reinterpret_cast<VFn>(&fn) }
// ---------------------------------------------------------------- device hooks: resource accounting (devstat.txt) and texture trimming (texlow.txt)
// devstat.txt : count what the game creates (textures/buffers, requested bytes) so it can be compared with the VRAM figure.
// texlow.txt  : once app memory passes kTrimAtMiB, drop the top mip level of big block-compressed, immutable textures while they are
//               created (the file may contain the minimum size, e.g. 2048; empty = 2048). Only textures at least that big are touched.
static std::atomic<int> g_cxMemMiB{ 0 };               // updated by the memory watcher in overlay.h
static std::atomic<bool> g_cxResStat{ false };
static std::atomic<int> g_cxTexLow{ 0 };
static const int kTrimAtMiB = 3500;
static void** g_cxDevReal = nullptr;
static std::atomic<unsigned long long> g_rs[12];       // 0 tex n, 1 tex bytes, 2 BC bytes, 3 target bytes, 4 buf n, 5 buf bytes, 6 buf <64KB n, 7 extra if 64KB each,
                                                       // 8 trimmed n, 9 trimmed saved bytes, 10 big DEFAULT textures skipped n, 11 their bytes

static UINT CxBlockBytes(DXGI_FORMAT f)
{
    int v = static_cast<int>(f);
    if ((v >= 70 && v <= 72) || (v >= 79 && v <= 81)) return 8;
    if ((v >= 73 && v <= 78) || (v >= 82 && v <= 84) || (v >= 94 && v <= 99)) return 16;
    return 0;
}
static UINT CxBpp(DXGI_FORMAT f)
{
    switch (static_cast<int>(f))
    {
    case 2: case 3: case 4: case 5: case 6: return 128;               // R32G32B32A32 / R32G32B32 family (approximation for 3-channel)
    case 10: case 11: case 12: case 13: case 14: return 64;            // R16G16B16A16
    case 54: case 55: case 56: case 57: case 58: return 16;            // R16 family
    case 61: case 62: case 63: case 64: case 65: return 8;             // R8 family
    case 49: case 50: case 51: case 52: case 53: return 16;            // R8G8 family
    default: return 32;
    }
}
static ULONGLONG CxTexBytes(const D3D11_TEXTURE2D_DESC& d, UINT firstMip)
{
    UINT mips = d.MipLevels;
    if (!mips) { UINT m = d.Width > d.Height ? d.Width : d.Height; mips = 1; while (m > 1) { m >>= 1; ++mips; } }
    UINT bb = CxBlockBytes(d.Format); ULONGLONG total = 0;
    for (UINT m = firstMip; m < mips; ++m)
    {
        UINT w = d.Width >> m; if (!w) w = 1;
        UINT h = d.Height >> m; if (!h) h = 1;
        total += bb ? static_cast<ULONGLONG>((w + 3) / 4) * ((h + 3) / 4) * bb : static_cast<ULONGLONG>(w) * h * CxBpp(d.Format) / 8;
    }
    return total * d.ArraySize * (d.SampleDesc.Count ? d.SampleDesc.Count : 1);
}

using CxCreateTex2D = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
using CxCreateBuf = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
using CxCreateSrv = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);

static HRESULT STDMETHODCALLTYPE X_CreateBuffer(ID3D11Device* dev, const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Buffer** out)
{
    if (g_cxResStat && d)
    {
        g_rs[4].fetch_add(1, std::memory_order_relaxed); g_rs[5].fetch_add(d->ByteWidth, std::memory_order_relaxed);
        if (d->ByteWidth < 65536) { g_rs[6].fetch_add(1, std::memory_order_relaxed); g_rs[7].fetch_add(65536 - d->ByteWidth, std::memory_order_relaxed); }
    }
    return reinterpret_cast<CxCreateBuf>(g_cxDevReal[3])(dev, d, init, out);
}

static HRESULT STDMETHODCALLTYPE X_CreateTexture2D(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out)
{
    auto real = reinterpret_cast<CxCreateTex2D>(g_cxDevReal[5]);
    if (d && out)
    {
        if (g_cxResStat)
        {
            ULONGLONG b = CxTexBytes(*d, 0);
            g_rs[0].fetch_add(1, std::memory_order_relaxed); g_rs[1].fetch_add(b, std::memory_order_relaxed);
            if (CxBlockBytes(d->Format)) g_rs[2].fetch_add(b, std::memory_order_relaxed);
            if (d->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) g_rs[3].fetch_add(b, std::memory_order_relaxed);
        }
        int lim = g_cxTexLow;
        if (lim && init && g_cxMemMiB >= kTrimAtMiB && CxBlockBytes(d->Format) && static_cast<int>(d->Width > d->Height ? d->Width : d->Height) >= lim &&
            d->MipLevels > 3 && d->ArraySize == 1 && d->SampleDesc.Count == 1 && d->BindFlags == D3D11_BIND_SHADER_RESOURCE && d->CPUAccessFlags == 0 && d->MiscFlags == 0)
        {
            if (d->Usage == D3D11_USAGE_IMMUTABLE)
            {
                D3D11_TEXTURE2D_DESC nd = *d;
                nd.Width = d->Width > 1 ? d->Width >> 1 : 1; nd.Height = d->Height > 1 ? d->Height >> 1 : 1; nd.MipLevels = d->MipLevels - 1;
                HRESULT hr = real(dev, &nd, init + 1, out);         // initial data is one entry per mip: skip the first
                if (SUCCEEDED(hr))
                {
                    g_rs[8].fetch_add(1, std::memory_order_relaxed);
                    g_rs[9].fetch_add(CxTexBytes(*d, 0) - CxTexBytes(*d, 1), std::memory_order_relaxed);
                    return hr;
                }
            }
            else { g_rs[10].fetch_add(1, std::memory_order_relaxed); g_rs[11].fetch_add(CxTexBytes(*d, 0), std::memory_order_relaxed); }
        }
    }
    return real(dev, d, init, out);
}

// A view that asks for more mip levels than the (trimmed) texture has would fail and the texture would render black: clamp it.
static HRESULT STDMETHODCALLTYPE X_CreateShaderResourceView(ID3D11Device* dev, ID3D11Resource* r, const D3D11_SHADER_RESOURCE_VIEW_DESC* d, ID3D11ShaderResourceView** out)
{
    auto real = reinterpret_cast<CxCreateSrv>(g_cxDevReal[7]);
    if (g_cxTexLow && r && d && d->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && d->Texture2D.MipLevels != 0xFFFFFFFFu)
    {
        ID3D11Texture2D* t = nullptr;
        if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t))) && t)
        {
            D3D11_TEXTURE2D_DESC td; t->GetDesc(&td); t->Release();
            if (td.MipLevels && d->Texture2D.MostDetailedMip + d->Texture2D.MipLevels > td.MipLevels)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC nd = *d;
                nd.Texture2D.MostDetailedMip = d->Texture2D.MostDetailedMip < td.MipLevels ? d->Texture2D.MostDetailedMip : td.MipLevels - 1;
                nd.Texture2D.MipLevels = td.MipLevels - nd.Texture2D.MostDetailedMip;
                return real(dev, r, &nd, out);
            }
        }
    }
    return real(dev, r, d, out);
}

static void CxResDump()
{
    if (!g_cxResStat && !g_cxTexLow) return;
    static unsigned long long last[12]{};
    unsigned long long c[12];
    for (int i = 0; i < 12; ++i) { c[i] = g_rs[i].load(); }
    auto d = [&](int i) { return c[i] - last[i]; };
    auto mb = [](unsigned long long v) { return std::to_string(v >> 20); };
    Log("RESOURCES since last dump: textures " + std::to_string(d(0)) + " (" + mb(d(1)) + " MiB requested, block-compressed " + mb(d(2)) + ", targets " + mb(d(3)) + "), buffers " +
        std::to_string(d(4)) + " (" + mb(d(5)) + " MiB, " + std::to_string(d(6)) + " under 64 KB, +" + mb(d(7)) + " MiB if each takes 64 KB)" +
        " | trimmed textures " + std::to_string(d(8)) + " (saved " + mb(d(9)) + " MiB), big DEFAULT textures left alone " + std::to_string(d(10)) + " (" + mb(d(11)) + " MiB)");
    for (int i = 0; i < 12; ++i) last[i] = c[i];
}

static void CxAttach(void* dev)
{
    std::vector<uint8_t> flag;
    if (!dev) return;
    bool wantCount = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\count.txt", flag);
    bool wantFilter = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\filter.txt", flag);
    bool wantNoShadow = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\noshadow.txt", flag);
    bool wantHalf = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\halfshadow.txt", flag);
    bool want768 = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\skip768.txt", flag);
    bool want1536 = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\skip1536.txt", flag);
    std::vector<uint8_t> nwVal, tlVal, dsVal;
    bool wantStat = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\devstat.txt", dsVal);
    bool wantLow = ReadAll(L"D:\\DevelopmentFiles\\Storm4\\texlow.txt", tlVal);
    bool wantNoWait = g_cfg.nowait;      // settings screen / config.ini [xboxHost] nowait (on by default); the frame gate stays off
    // Device hooks (devstat.txt / texlow.txt) crash d3d11.dll on this console (log 71: read of 0xFFFFFFFFFFFFFFFF inside d3d11.dll), so they are disabled.
    if (wantStat || wantLow) Log("CALLS: devstat.txt / texlow.txt found but device hooks are disabled (they crash d3d11.dll), ignoring them");
    wantStat = false; wantLow = false;
    if (!wantCount && !wantFilter && !wantNoShadow && !wantHalf && !want768 && !want1536 && !wantNoWait && !wantStat && !wantLow) return;
    ID3D11DeviceContext* ctx = nullptr;
    reinterpret_cast<ID3D11Device*>(dev)->GetImmediateContext(&ctx);
    if (!ctx) { Log("CALLS: no immediate context, counter off"); return; }
    g_cxReal = *reinterpret_cast<void***>(ctx);
    void** vt = PatchVtable(ctx, 160, {
        CXR(7, X_VSSetConstantBuffers), CXR(8, X_PSSetShaderResources), CXR(9, X_PSSetShader), CXR(10, X_PSSetSamplers), CXR(11, X_VSSetShader),
        CXR(12, X_DrawIndexed), CXR(13, X_Draw), CXR(14, X_Map), CXR(15, X_Unmap), CXR(16, X_PSSetConstantBuffers), CXR(17, X_IASetInputLayout),
        CXR(18, X_IASetVertexBuffers), CXR(19, X_IASetIndexBuffer), CXR(20, X_DrawIndexedInstanced), CXR(21, X_DrawInstanced),
        CXR(24, X_IASetPrimitiveTopology), CXR(25, X_VSSetShaderResources), CXR(26, X_VSSetSamplers), CXR(33, X_OMSetRenderTargets),
        CXR(35, X_OMSetBlendState), CXR(36, X_OMSetDepthStencilState), CXR(41, X_Dispatch), CXR(43, X_RSSetState), CXR(44, X_RSSetViewports),
        CXR(45, X_RSSetScissorRects), CXR(46, X_CopySubresourceRegion), CXR(47, X_CopyResource), CXR(48, X_UpdateSubresource),
        CXR(50, X_ClearRenderTargetView), CXR(53, X_ClearDepthStencilView),
        CXR(29, X_GetData), CXR(34, X_OMSetRenderTargetsAndUAVs), CXR(58, X_ExecuteCommandList), CXR(110, X_ClearState) }, nullptr);
    if (vt)
    {
        g_cxOn = wantCount; g_cxFilter = wantFilter; g_cxNoShadow = wantNoShadow; g_cxHalfShadow = wantHalf; g_cxNoWait = wantNoWait; g_cxSkip768 = want768; g_cxSkip1536 = want1536;
        Log(std::string("CALLS: hooks attached to the immediate context, stats ") + (wantCount ? "ON (every 600 frames)" : "off") + ", repeat-state filter " + (wantFilter ? "ON" : "off") + ", shadow-pass skip " + (wantNoShadow ? "ON" : "off") + ", half-rate shadows " + (wantHalf ? "ON" : "off") + ", skip768 " + (want768 ? "ON" : "off") + ", skip1536 " + (want1536 ? "ON" : "off") + ", query-nowait " + (wantNoWait ? "ON" : "off"));
    }
    else Log("CALLS: could not patch the context vtable, counter off");
    if (vt && (wantStat || wantLow))
    {
        g_cxDevReal = *reinterpret_cast<void***>(dev);
        int lim = 2048;
        if (!tlVal.empty() && tlVal[0] >= '0' && tlVal[0] <= '9') { int v = 0; for (auto ch : tlVal) { if (ch < '0' || ch > '9') break; v = v * 10 + (ch - '0'); } if (v >= 256) lim = v; }
        void** dvt = wantStat
            ? PatchVtable(dev, 69, { CXR(3, X_CreateBuffer), CXR(5, X_CreateTexture2D), CXR(7, X_CreateShaderResourceView) }, nullptr)
            : PatchVtable(dev, 69, { CXR(5, X_CreateTexture2D), CXR(7, X_CreateShaderResourceView) }, nullptr);
        if (dvt)
        {
            g_cxResStat = wantStat; g_cxTexLow = wantLow ? lim : 0;
            Log(std::string("CALLS: device hooks on, resource stats ") + (wantStat ? "ON" : "off") + ", texture trim " + (wantLow ? ("ON (textures >= " + std::to_string(lim) + " px, once memory > " + std::to_string(kTrimAtMiB) + " MiB)") : std::string("off")));
        }
        else Log("CALLS: could not patch the device vtable, device hooks off");
    }
    if (vt && wantNoWait)
    {
        D3D11_QUERY_DESC qd{}; qd.Query = D3D11_QUERY_EVENT;
        bool ok = true;
        for (auto& q : g_cxFq) if (FAILED(reinterpret_cast<ID3D11Device*>(dev)->CreateQuery(&qd, &q)) || !q) ok = false;
        int n = (!nwVal.empty() && nwVal[0] >= '0' && nwVal[0] <= '3') ? nwVal[0] - '0' : 0;      // no digit or 0 = no frame gate (the gate crashed d3d11on12.dll, so it is off unless asked for with 1..3)
        if (n == 0) Log("CALLS: frame gate off (nowait.txt starts with 0): the CPU may run ahead of the GPU without a limit");
        else if (ok) { ctx->AddRef(); g_cxCtx = ctx; g_cxMaxFlight = n; Log("CALLS: frame gate on, at most " + std::to_string(n) + " frame(s) in flight"); }
        else Log("CALLS: could not create the frame-gate queries, running without a frame limit");
    }
    ctx->Release();
}

// Frame gate: with nowait the CPU is no longer held back by the game's timestamp wait, so without a limit it can queue many frames of
// uploads (memory grows until the 5 GiB cap). Allow at most g_cxMaxFlight frames in flight: after each Present's frame, wait until the
// frame g_cxMaxFlight earlier has finished on the GPU. The wait is on a GPU event, polled politely, with a 200 ms safety timeout.
static void CxFrameGate()
{
    if (!g_cxCtx || !g_cxNoWait) return;
    unsigned f = g_cxFgFrame++;
    CxO<void(STDMETHODCALLTYPE*)(CxSelf, ID3D11Asynchronous*)>(28)(g_cxCtx, g_cxFq[f & 3]);      // End(): mark the end of this frame
    if (f < static_cast<unsigned>(g_cxMaxFlight)) return;
    ID3D11Query* w = g_cxFq[(f - g_cxMaxFlight) & 3];
    auto gd = CxO<HRESULT(STDMETHODCALLTYPE*)(CxSelf, ID3D11Asynchronous*, void*, UINT, UINT)>(29);
    ULONGLONG t0 = GetTickCount64(); BOOL done = FALSE; int spins = 0;
    while (gd(g_cxCtx, w, &done, sizeof done, 0) != S_OK)
    {
        if (++spins < 200) YieldProcessor(); else Sleep(1);
        if (GetTickCount64() - t0 > 200) break;
    }
}

// ---------------------------------------------------------------- memory clean-up in three layers (called every Present)
//   layer 1: every 15 s                       -> DoTrim
//   layer 2: after a big allocation (loading) -> DoTrim + heap compaction, 6 s after the allocation so the load has mostly finished
//   layer 3: app memory above 4950 MiB        -> DoTrim + heap compaction + lower the video-memory reservation by 500 MB, at most every 3 s
// DoTrim = IDXGIDevice3::Trim() (the driver gives back memory it only keeps for speed). Heap compaction = HeapCompact on every process heap
// (the game's C runtime lives in those heaps; the host's own _heapmin would not touch them).
static void DoTrim(IDXGISwapChain* sc)
{
    IDXGIDevice3* d3 = nullptr;
    if (sc && SUCCEEDED(sc->GetDevice(__uuidof(IDXGIDevice3), reinterpret_cast<void**>(&d3))) && d3) { d3->Trim(); d3->Release(); }
}

static void CxHeapCompact()
{
    using GetHeapsFn = DWORD(WINAPI*)(DWORD, PHANDLE);
    using CompactFn = SIZE_T(WINAPI*)(HANDLE, DWORD);
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    auto getHeaps = k ? reinterpret_cast<GetHeapsFn>(GetProcAddress(k, "GetProcessHeaps")) : nullptr;
    auto compact = k ? reinterpret_cast<CompactFn>(GetProcAddress(k, "HeapCompact")) : nullptr;
    if (!compact) return;
    HANDLE heaps[64]; DWORD n = getHeaps ? getHeaps(64, heaps) : 0;
    if (!n) { heaps[0] = GetProcessHeap(); n = 1; }
    for (DWORD i = 0; i < n && i < 64; ++i) compact(heaps[i], 0);
}

static void CxLowerVideoReservation(IDXGISwapChain* sc)
{
    IDXGIDevice* dd = nullptr; IDXGIAdapter* ad = nullptr; IDXGIAdapter3* a3 = nullptr;
    if (sc && SUCCEEDED(sc->GetDevice(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dd))) && dd && SUCCEEDED(dd->GetAdapter(&ad)) && ad &&
        SUCCEEDED(ad->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&a3))) && a3)
    {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
        {
            UINT64 cut = 500ull << 20, target = info.CurrentReservation > cut ? info.CurrentReservation - cut : 0;
            HRESULT hr = a3->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, target);
            Log("TRIM: video memory reservation " + std::to_string(info.CurrentReservation >> 20) + " -> " + std::to_string(target >> 20) + " MiB, hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
        }
        a3->Release();
    }
    if (ad) ad->Release();
    if (dd) dd->Release();
}

static long long CxAppMiB()
{
    try { return static_cast<long long>(winrt::Windows::System::MemoryManager::AppMemoryUsage() >> 20); } catch (...) { return -1; }
}

static void CxMemTrim(IDXGISwapChain* sc)
{
    static int enabled = -1;           // Storm4\memtrim.txt must exist, otherwise the clean-up layers stay off
    if (enabled < 0)
    {
        std::vector<uint8_t> f;
        enabled = g_cfg.trim ? 1 : 0;
        Log(std::string("TRIM: memory clean-up layers are ") + (enabled ? "ON (settings)" : "off (settings)"));
    }
    if (!enabled) return;
    static ULONGLONG lastPeriodic = GetTickCount64(), lastEmergency = 0;
    ULONGLONG now = GetTickCount64();
    int mib = g_cxMemMiB;
    if (mib >= 4950 && now - lastEmergency >= 3000)                                   // layer 3
    {
        lastEmergency = lastPeriodic = now; g_trimPending = false;
        long long before = CxAppMiB();
        DoTrim(sc); CxHeapCompact(); CxLowerVideoReservation(sc);
        Log("TRIM: layer 3 (emergency) at " + std::to_string(before) + " MiB -> " + std::to_string(CxAppMiB()) + " MiB right after");
        return;
    }
    if (g_trimPending && now - g_trimSetAt >= 6000)                                   // layer 2
    {
        g_trimPending = false; lastPeriodic = now;
        long long before = CxAppMiB();
        DoTrim(sc); CxHeapCompact();
        Log("TRIM: layer 2 (after loading) at " + std::to_string(before) + " MiB -> " + std::to_string(CxAppMiB()) + " MiB right after");
        return;
    }
    if (now - lastPeriodic >= 15000)                                                   // layer 1
    {
        lastPeriodic = now;
        DoTrim(sc);
    }
}

static void CxStatsTick()
{
    ++g_cxFrame;
    CxFrameGate();
    if (!g_cxOn) return;
    static unsigned frames = 0; static LARGE_INTEGER t0{}, fq{};
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!fq.QuadPart) QueryPerformanceFrequency(&fq);
    if (!t0.QuadPart) { t0 = now; for (int i = 0; i < C_N; ++i) { g_cxCnt[i] = 0; g_cxDup[i] = 0; } for (int i = 0; i < T_N; ++i) g_cxTicks[i] = 0; for (int i = 0; i < 5; ++i) g_cxUpd[i] = 0; for (int i = 0; i < 6; ++i) g_cxMapT[i] = 0; return; }
    if (++frames < 600) return;
    double sec = double(now.QuadPart - t0.QuadPart) / double(fq.QuadPart);
    std::string a = "CALLS per frame (" + std::to_string(frames) + " frames, " + std::to_string(static_cast<int>(frames / sec + 0.5)) + " fps): ";
    std::string b = "DUPS per frame (repeated state, dup/total): ";
    for (int i = 0; i < C_N; ++i)
    {
        unsigned c = g_cxCnt[i].exchange(0), d = g_cxDup[i].exchange(0);
        if (c) a += std::string(kCxName[i]) + " " + std::to_string(c / frames) + ", ";
        if (d) b += std::string(kCxName[i]) + " " + std::to_string(d / frames) + "/" + std::to_string(c / frames) + ", ";
    }
    std::string p = "PASSES (draws per frame by viewport WxH / render targets / depth): ";
    for (int i = 0; i < g_cxPassN; ++i)
    {
        if (g_cxPass[i].draws / frames) p += std::to_string(g_cxPass[i].w) + "x" + std::to_string(g_cxPass[i].h) + " rt" + std::to_string(g_cxPass[i].nrt) + (g_cxPass[i].dsv ? " ds" : "") + ": " + std::to_string(g_cxPass[i].draws / frames) + ", ";
        g_cxPass[i].draws = 0;
    }
    double ms = 1000.0 / double(fq.QuadPart) / double(frames), tot = 0;
    std::string t = "TIME ms/frame inside D3D calls (frame = " + std::to_string(1000.0 * sec / frames).substr(0, 5) + " ms): ";
    for (int i = 0; i < T_N; ++i) { double v = g_cxTicks[i].exchange(0) * ms; tot += v; t += std::string(kCxTName[i]) + " " + std::to_string(v).substr(0, 5) + ", "; }
    t += "SUM " + std::to_string(tot).substr(0, 5);
    unsigned u[5], mt[6];
    for (int i = 0; i < 5; ++i) u[i] = g_cxUpd[i].exchange(0) / frames;
    for (int i = 0; i < 6; ++i) mt[i] = g_cxMapT[i].exchange(0) / frames;
    std::string us = "UPDATESUB per frame: constant-buffer " + std::to_string(u[0]) + ", const-buffer-with-box " + std::to_string(u[3]) + ", vertex/index " + std::to_string(u[1]) + ", other-buffer " + std::to_string(u[2]) + ", texture " + std::to_string(u[4]) +
        " | MAP per frame: read " + std::to_string(mt[1]) + ", write " + std::to_string(mt[2]) + ", rw " + std::to_string(mt[3]) + ", discard " + std::to_string(mt[4]) + ", nooverwrite " + std::to_string(mt[5]);
    Log("GETDATA per frame: served last result " + std::to_string(g_cxGd[0].exchange(0) / frames) + ", real result/pass-through " + std::to_string(g_cxGd[1].exchange(0) / frames));
    Log(a); Log(b); Log(p); Log(t); Log(us);
    frames = 0; t0 = now;
}

// Minimal hooking: the game's CreateSwapChain goes through the factory, so only the FACTORY is patched, here, right
// after the device is created. The device, IDXGIDevice and adapter stay untouched (D3D11On12 uses them heavily
// on its own worker threads). The adapter's parent factory is one object, so the game later gets this same pointer.
static void HookGameDevice(void* dev)
{
    if (!dev) return;
    IDXGIDevice* dd = nullptr; IDXGIAdapter* ad = nullptr; IDXGIFactory* f = nullptr;
    HRESULT hr = reinterpret_cast<IUnknown*>(dev)->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dd));
    if (SUCCEEDED(hr)) hr = dd->GetAdapter(&ad);
    if (SUCCEEDED(hr)) hr = ad->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&f));
    if (SUCCEEDED(hr) && ad && !g_ovAdapter)
        ad->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&g_ovAdapter));
    if (SUCCEEDED(hr) && f)
    {
        PatchFactory(f);
        Log("DXGI: factory " + Hex(reinterpret_cast<ULONG_PTR>(f)) + " patched (device, IDXGIDevice and adapter untouched)");
    }
    else LogOnce("pre-patch of the factory failed", hr);
    CxAttach(dev);
    if (f) f->Release();
    if (ad) ad->Release();
    if (dd) dd->Release();
}
