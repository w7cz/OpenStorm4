// xaudio27.h - the game's audio engine (CRI Atom/NcVoice) asks for XAudio2 2.7 (DirectX June 2010 runtime) through
// CoCreateInstance. That runtime does not exist on Xbox, which only has XAudio2 2.9. This file gives the game an object that
// looks like XAudio2 2.7 (same method order, same struct layouts) and forwards everything to the real XAudio2 2.9.
//
// Differences handled here:
//   * IXAudio2 (2.7) has GetDeviceCount / GetDeviceDetails / Initialize and a different CreateMasteringVoice
//   * XAUDIO2_VOICE_DETAILS has no ActiveFlags in 2.7
//   * IXAudio2SourceVoice::GetState has no Flags argument in 2.7
//   * voices handed to the game are our wrappers, so every voice pointer the game passes back is unwrapped
#pragma once
#include <xaudio2.h>
#include <vector>

static const GUID kXa27Clsid = { 0x5A508685, 0xA254, 0x4FBA, { 0x9B, 0x82, 0x9A, 0x24, 0xB0, 0x03, 0x06, 0xAF } };   // CLSID_XAudio2 (2.7)
static const GUID kXa27Iid   = { 0x8BCF1F58, 0x9FE7, 0x4583, { 0x8A, 0xC6, 0xE2, 0xAD, 0xC4, 0x65, 0xC8, 0xBB } };   // IID_IXAudio2 (2.7)

struct Xa27VoiceDetails { UINT32 CreationFlags; UINT32 InputChannels; UINT32 InputSampleRate; };
struct Xa27DeviceDetails { WCHAR DeviceID[256]; WCHAR DisplayName[256]; UINT32 Role; WAVEFORMATEXTENSIBLE OutputFormat; };

// ---- the 2.7 voice interface: 19 voice methods + 10 source-voice methods, in the 2.7 order. No IUnknown, no virtual destructor.
struct IXa27Voice
{
    virtual void    STDMETHODCALLTYPE GetVoiceDetails(Xa27VoiceDetails* d) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOutputVoices(const XAUDIO2_VOICE_SENDS* s) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEffectChain(const XAUDIO2_EFFECT_CHAIN* c) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnableEffect(UINT32 i, UINT32 op) = 0;
    virtual HRESULT STDMETHODCALLTYPE DisableEffect(UINT32 i, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetEffectState(UINT32 i, BOOL* on) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEffectParameters(UINT32 i, const void* p, UINT32 size, UINT32 op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetEffectParameters(UINT32 i, void* p, UINT32 size) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetFilterParameters(const XAUDIO2_FILTER_PARAMETERS* p, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetFilterParameters(XAUDIO2_FILTER_PARAMETERS* p) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOutputFilterParameters(IXAudio2Voice* dest, const XAUDIO2_FILTER_PARAMETERS* p, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetOutputFilterParameters(IXAudio2Voice* dest, XAUDIO2_FILTER_PARAMETERS* p) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetVolume(float v, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetVolume(float* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetChannelVolumes(UINT32 n, const float* v, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetChannelVolumes(UINT32 n, float* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOutputMatrix(IXAudio2Voice* dest, UINT32 src, UINT32 dst, const float* m, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetOutputMatrix(IXAudio2Voice* dest, UINT32 src, UINT32 dst, float* m) = 0;
    virtual void    STDMETHODCALLTYPE DestroyVoice() = 0;
    // source voice only
    virtual HRESULT STDMETHODCALLTYPE Start(UINT32 flags, UINT32 op) = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop(UINT32 flags, UINT32 op) = 0;
    virtual HRESULT STDMETHODCALLTYPE SubmitSourceBuffer(const XAUDIO2_BUFFER* b, const XAUDIO2_BUFFER_WMA* wma) = 0;
    virtual HRESULT STDMETHODCALLTYPE FlushSourceBuffers() = 0;
    virtual HRESULT STDMETHODCALLTYPE Discontinuity() = 0;
    virtual HRESULT STDMETHODCALLTYPE ExitLoop(UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetState(XAUDIO2_VOICE_STATE* s) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetFrequencyRatio(float r, UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetFrequencyRatio(float* r) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetSourceSampleRate(UINT32 rate) = 0;
};

struct Xa27Voice;
static IXAudio2Voice* Xa27Unwrap(IXAudio2Voice* p);

// Converts a send list the game built (it points at our wrappers) into one the real XAudio2 understands.
struct Xa27Sends
{
    XAUDIO2_VOICE_SENDS s{};
    std::vector<XAUDIO2_SEND_DESCRIPTOR> d;
    const XAUDIO2_VOICE_SENDS* make(const XAUDIO2_VOICE_SENDS* in)
    {
        if (!in) return nullptr;
        d.clear();
        for (UINT32 i = 0; i < in->SendCount && in->pSends; ++i)
        {
            XAUDIO2_SEND_DESCRIPTOR x = in->pSends[i];
            x.pOutputVoice = Xa27Unwrap(x.pOutputVoice);
            d.push_back(x);
        }
        s.SendCount = static_cast<UINT32>(d.size());
        s.pSends = d.empty() ? nullptr : d.data();
        return &s;
    }
};

struct Xa27Voice : IXa27Voice
{
    IXAudio2Voice* v;
    IXAudio2SourceVoice* sv;      // null for submix / mastering voices
    Xa27Voice(IXAudio2Voice* real, IXAudio2SourceVoice* src) : v(real), sv(src) {}

    void STDMETHODCALLTYPE GetVoiceDetails(Xa27VoiceDetails* d) override
    {
        XAUDIO2_VOICE_DETAILS r{}; v->GetVoiceDetails(&r);
        d->CreationFlags = r.CreationFlags; d->InputChannels = r.InputChannels; d->InputSampleRate = r.InputSampleRate;
    }
    HRESULT STDMETHODCALLTYPE SetOutputVoices(const XAUDIO2_VOICE_SENDS* s) override { Xa27Sends t; return v->SetOutputVoices(t.make(s)); }
    HRESULT STDMETHODCALLTYPE SetEffectChain(const XAUDIO2_EFFECT_CHAIN* c) override { return v->SetEffectChain(c); }
    HRESULT STDMETHODCALLTYPE EnableEffect(UINT32 i, UINT32 op) override { return v->EnableEffect(i, op); }
    HRESULT STDMETHODCALLTYPE DisableEffect(UINT32 i, UINT32 op) override { return v->DisableEffect(i, op); }
    void STDMETHODCALLTYPE GetEffectState(UINT32 i, BOOL* on) override { v->GetEffectState(i, on); }
    HRESULT STDMETHODCALLTYPE SetEffectParameters(UINT32 i, const void* p, UINT32 size, UINT32 op) override { return v->SetEffectParameters(i, p, size, op); }
    HRESULT STDMETHODCALLTYPE GetEffectParameters(UINT32 i, void* p, UINT32 size) override { return v->GetEffectParameters(i, p, size); }
    HRESULT STDMETHODCALLTYPE SetFilterParameters(const XAUDIO2_FILTER_PARAMETERS* p, UINT32 op) override { return v->SetFilterParameters(p, op); }
    void STDMETHODCALLTYPE GetFilterParameters(XAUDIO2_FILTER_PARAMETERS* p) override { v->GetFilterParameters(p); }
    HRESULT STDMETHODCALLTYPE SetOutputFilterParameters(IXAudio2Voice* dest, const XAUDIO2_FILTER_PARAMETERS* p, UINT32 op) override { return v->SetOutputFilterParameters(Xa27Unwrap(dest), p, op); }
    void STDMETHODCALLTYPE GetOutputFilterParameters(IXAudio2Voice* dest, XAUDIO2_FILTER_PARAMETERS* p) override { v->GetOutputFilterParameters(Xa27Unwrap(dest), p); }
    HRESULT STDMETHODCALLTYPE SetVolume(float vol, UINT32 op) override { return v->SetVolume(vol, op); }
    void STDMETHODCALLTYPE GetVolume(float* vol) override { v->GetVolume(vol); }
    HRESULT STDMETHODCALLTYPE SetChannelVolumes(UINT32 n, const float* vol, UINT32 op) override { return v->SetChannelVolumes(n, vol, op); }
    void STDMETHODCALLTYPE GetChannelVolumes(UINT32 n, float* vol) override { v->GetChannelVolumes(n, vol); }
    HRESULT STDMETHODCALLTYPE SetOutputMatrix(IXAudio2Voice* dest, UINT32 src, UINT32 dst, const float* m, UINT32 op) override { return v->SetOutputMatrix(Xa27Unwrap(dest), src, dst, m, op); }
    void STDMETHODCALLTYPE GetOutputMatrix(IXAudio2Voice* dest, UINT32 src, UINT32 dst, float* m) override { v->GetOutputMatrix(Xa27Unwrap(dest), src, dst, m); }
    void STDMETHODCALLTYPE DestroyVoice() override { v->DestroyVoice(); delete this; }

    HRESULT STDMETHODCALLTYPE Start(UINT32 flags, UINT32 op) override { return sv ? sv->Start(flags, op) : E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stop(UINT32 flags, UINT32 op) override { return sv ? sv->Stop(flags, op) : E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SubmitSourceBuffer(const XAUDIO2_BUFFER* b, const XAUDIO2_BUFFER_WMA* wma) override { return sv ? sv->SubmitSourceBuffer(b, wma) : E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE FlushSourceBuffers() override { return sv ? sv->FlushSourceBuffers() : E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Discontinuity() override { return sv ? sv->Discontinuity() : E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ExitLoop(UINT32 op) override { return sv ? sv->ExitLoop(op) : E_NOTIMPL; }
    void STDMETHODCALLTYPE GetState(XAUDIO2_VOICE_STATE* s) override { if (sv) sv->GetState(s, 0); }   // 2.7 has no Flags argument: always report SamplesPlayed
    HRESULT STDMETHODCALLTYPE SetFrequencyRatio(float r, UINT32 op) override { return sv ? sv->SetFrequencyRatio(r, op) : E_NOTIMPL; }
    void STDMETHODCALLTYPE GetFrequencyRatio(float* r) override { if (sv) sv->GetFrequencyRatio(r); }
    HRESULT STDMETHODCALLTYPE SetSourceSampleRate(UINT32 rate) override { return sv ? sv->SetSourceSampleRate(rate) : E_NOTIMPL; }
};

static IXAudio2Voice* Xa27Unwrap(IXAudio2Voice* p) { return p ? reinterpret_cast<Xa27Voice*>(p)->v : nullptr; }

// ---- the 2.7 engine interface
struct IXa27Engine : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetDeviceCount(UINT32* count) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceDetails(UINT32 index, Xa27DeviceDetails* d) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 flags, UINT32 processor) = 0;
    virtual HRESULT STDMETHODCALLTYPE RegisterForCallbacks(IXAudio2EngineCallback* cb) = 0;
    virtual void    STDMETHODCALLTYPE UnregisterForCallbacks(IXAudio2EngineCallback* cb) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSourceVoice(IXAudio2SourceVoice** out, const WAVEFORMATEX* fmt, UINT32 flags, float maxRatio,
                                                        IXAudio2VoiceCallback* cb, const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* chain) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSubmixVoice(IXAudio2SubmixVoice** out, UINT32 channels, UINT32 rate, UINT32 flags, UINT32 stage,
                                                        const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* chain) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateMasteringVoice(IXAudio2MasteringVoice** out, UINT32 channels, UINT32 rate, UINT32 flags, UINT32 deviceIndex,
                                                           const XAUDIO2_EFFECT_CHAIN* chain) = 0;
    virtual HRESULT STDMETHODCALLTYPE StartEngine() = 0;
    virtual void    STDMETHODCALLTYPE StopEngine() = 0;
    virtual HRESULT STDMETHODCALLTYPE CommitChanges(UINT32 op) = 0;
    virtual void    STDMETHODCALLTYPE GetPerformanceData(XAUDIO2_PERFORMANCE_DATA* d) = 0;
    virtual void    STDMETHODCALLTYPE SetDebugConfiguration(const XAUDIO2_DEBUG_CONFIGURATION* c, void* reserved) = 0;
};

struct Xa27Engine : IXa27Engine
{
    IXAudio2* real;
    LONG refs = 1;
    explicit Xa27Engine(IXAudio2* r) : real(r) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override
    {
        if (!out) return E_POINTER;
        if (IsEqualGUID(iid, __uuidof(IUnknown)) || IsEqualGUID(iid, kXa27Iid)) { *out = static_cast<IXa27Engine*>(this); AddRef(); return S_OK; }
        *out = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        LONG n = InterlockedDecrement(&refs);
        if (n == 0) { real->Release(); delete this; }
        return static_cast<ULONG>(n);
    }

    HRESULT STDMETHODCALLTYPE GetDeviceCount(UINT32* count) override { if (!count) return E_POINTER; *count = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDeviceDetails(UINT32 index, Xa27DeviceDetails* d) override
    {
        if (!d) return E_POINTER;
        if (index != 0) return static_cast<HRESULT>(0x88960001);      // XAUDIO2_E_INVALID_CALL
        memset(d, 0, sizeof *d);
        wcscpy_s(d->DeviceID, L"0"); wcscpy_s(d->DisplayName, L"Default audio device");
        d->Role = 0xF;                                                // GlobalDefaultDevice
        WAVEFORMATEXTENSIBLE& f = d->OutputFormat;
        f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE; f.Format.nChannels = 2; f.Format.nSamplesPerSec = 48000; f.Format.wBitsPerSample = 32;
        f.Format.nBlockAlign = 8; f.Format.nAvgBytesPerSec = 48000 * 8; f.Format.cbSize = 22;
        f.Samples.wValidBitsPerSample = 32; f.dwChannelMask = 3;
        f.SubFormat = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };   // IEEE float
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(UINT32, UINT32) override { return S_OK; }                    // the real engine is already initialised
    HRESULT STDMETHODCALLTYPE RegisterForCallbacks(IXAudio2EngineCallback* cb) override { return real->RegisterForCallbacks(cb); }
    void STDMETHODCALLTYPE UnregisterForCallbacks(IXAudio2EngineCallback* cb) override { real->UnregisterForCallbacks(cb); }

    HRESULT STDMETHODCALLTYPE CreateSourceVoice(IXAudio2SourceVoice** out, const WAVEFORMATEX* fmt, UINT32 flags, float maxRatio,
                                                IXAudio2VoiceCallback* cb, const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* chain) override
    {
        if (!out) return E_POINTER;
        Xa27Sends t; IXAudio2SourceVoice* sv = nullptr;
        HRESULT hr = real->CreateSourceVoice(&sv, fmt, flags, maxRatio, cb, t.make(sends), chain);
        static int n = 0;
        if (n++ < 6 || FAILED(hr)) Log("XA27: CreateSourceVoice -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))) + (fmt ? " ch " + std::to_string(fmt->nChannels) + " rate " + std::to_string(fmt->nSamplesPerSec) + " bits " + std::to_string(fmt->wBitsPerSample) + " tag " + std::to_string(fmt->wFormatTag) : std::string()));
        if (FAILED(hr)) { *out = nullptr; return hr; }
        *out = reinterpret_cast<IXAudio2SourceVoice*>(static_cast<IXa27Voice*>(new Xa27Voice(sv, sv)));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSubmixVoice(IXAudio2SubmixVoice** out, UINT32 channels, UINT32 rate, UINT32 flags, UINT32 stage,
                                                const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* chain) override
    {
        if (!out) return E_POINTER;
        Xa27Sends t; IXAudio2SubmixVoice* sm = nullptr;
        HRESULT hr = real->CreateSubmixVoice(&sm, channels, rate, flags, stage, t.make(sends), chain);
        Log("XA27: CreateSubmixVoice -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
        if (FAILED(hr)) { *out = nullptr; return hr; }
        *out = reinterpret_cast<IXAudio2SubmixVoice*>(static_cast<IXa27Voice*>(new Xa27Voice(sm, nullptr)));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateMasteringVoice(IXAudio2MasteringVoice** out, UINT32 channels, UINT32 rate, UINT32 flags, UINT32, const XAUDIO2_EFFECT_CHAIN* chain) override
    {
        if (!out) return E_POINTER;
        IXAudio2MasteringVoice* mv = nullptr;
        HRESULT hr = real->CreateMasteringVoice(&mv, channels, rate, flags, nullptr, chain, AudioCategory_GameEffects);
        Log("XA27: CreateMasteringVoice(ch " + std::to_string(channels) + ", rate " + std::to_string(rate) + ") -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
        if (FAILED(hr)) { *out = nullptr; return hr; }
        *out = reinterpret_cast<IXAudio2MasteringVoice*>(static_cast<IXa27Voice*>(new Xa27Voice(mv, nullptr)));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE StartEngine() override { return real->StartEngine(); }
    void STDMETHODCALLTYPE StopEngine() override { real->StopEngine(); }
    HRESULT STDMETHODCALLTYPE CommitChanges(UINT32 op) override { return real->CommitChanges(op); }
    void STDMETHODCALLTYPE GetPerformanceData(XAUDIO2_PERFORMANCE_DATA* d) override { real->GetPerformanceData(d); }
    void STDMETHODCALLTYPE SetDebugConfiguration(const XAUDIO2_DEBUG_CONFIGURATION*, void*) override {}
};

// Called from the CoCreateInstance shim: hands out the 2.7 look-alike when the game asks for XAudio2 2.7, everything else passes through.
static HRESULT Xa27CoCreate(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out)
{
    if (out && !outer && IsEqualGUID(clsid, kXa27Clsid))
    {
        IXAudio2* real = nullptr;
        HRESULT hr = XAudio2Create(&real, 0, XAUDIO2_DEFAULT_PROCESSOR);
        Log("XA27: game asked for XAudio2 2.7, real XAudio2 2.9 create -> hr " + Hex(static_cast<ULONG_PTR>(static_cast<ULONG>(hr))));
        if (FAILED(hr) || !real) return FAILED(hr) ? hr : E_FAIL;
        auto* e = new Xa27Engine(real);
        hr = e->QueryInterface(iid, out);
        e->Release();
        return hr;
    }
    return CoCreateInstance(clsid, outer, ctx, iid, out);
}
