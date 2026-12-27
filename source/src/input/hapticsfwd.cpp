// The game's DualSense haptics on the PS VR2 Sense controllers (see hapticsfwd.h).
//
// STATIC (GoWR decompile 2026-11-17). Ragnarok drives a DualSense's actuators the way PC games do it: as audio on the pad's
// own USB audio device (4 channels; the 3rd and 4th are the left and right actuators). Two paths:
//  - Wwise Motion (Wwise 2021.1's AkMotionSink: the sound designers' haptics, RTPC Haptic_Strength). FUN_1405fc7c0 finds the
//    pad's audio device (SetupDi, matched by the container id from scePadGetContainerIdInformation) and FUN_1403bf980 adds
//    a "Wwise_Motion" output with that device's id. AkMotionSink's Init (FUN_14187a110) classifies the output id
//    (FUN_14187b230): a scePad handle (the scePad functions the game gave Wwise - AkMotionInitializeScePadFunctions - say
//    it is a controller) with the high bit set = AkQuadAudioHapticsSink in pad mode (FUN_14187dbb0), which finds the pad's
//    audio endpoint itself (FUN_14187d180: the container id against MMDevice's PKEY_Device_ContainerId), activates its
//    IAudioClient (the mix format must have 4 channels), and every audio frame (FUN_14187d900) writes float frames with
//    the motion on channels 3 / 4 through IAudioRenderClient. Here: with the stand-in output below on, the mod re-adds the
//    Motion output with (pad handle | 0x80000000) - the PlayStation pad mode answers "DualSense" for that handle - and
//    FUN_14187d180 hands back a stand-in audio endpoint of the mod's (IMMDevice / IAudioClient / IAudioRenderClient,
//    4 channels, 48 kHz float) whose channels 3 / 4 go to the PS VR2 actuators. Only that sink's device lookup is
//    hooked: the game's speakers / headphones (Wwise's main output) never see the stand-in. The game's own teardown
//    (FUN_1403bf980(0) when the pad stops being a DualSense) removes it.
//  - The game's own haptics engine (DAT_144e7ed50: the haptics:: generators, fed by its "Haptics" thread's queue - play /
//    stop / parameter / volume messages, FUN_1405fd070's caller). Each tick FUN_1405fd070 renders 256 frames
//    (FUN_1405fdff0 -> float stereo, one channel per actuator), converts them (FUN_1405fd2f0 -> int16) into channels 3 / 4 of
//    a 4-channel 48 kHz buffer (format 0x142516bb0) and submits it to an XAudio2 source voice (DAT_144e7dbe0) whose mastering
//    voice (DAT_144e7dbd8, engine DAT_144e7dbd0) sits on the pad's audio device. It waits (Sleep 5) while more than 6
//    buffers are queued: the audio device's consumption paces the engine. FUN_1405fcb70 sets that output up (XAudio2,
//    JediPad vfunc_17 = "a DualSense" = scePadGetControllerType 2, the container id, FUN_1405fc7c0, CreateMasteringVoice)
//    and fails without a DualSense's audio device - then nothing is submitted (and the tick retries the setup).
// Here: when that setup fails on a DualSense-type pad (the PlayStation pad mode) while PSVR2Toolkit's PCM API is ready on PS
// VR2, the setup succeeds with a stand-in XAudio2 engine / mastering voice / source voice of the mod's. The source voice
// takes the game's buffers (channels 3 / 4 = left / right actuator), consumes them at 48 kHz real time (GetState's queue -
// the game's own pacing), averages each 16 frames into one 3 kHz sample and hands them to psvr2tk (write_pcm). The game's
// own teardown (FUN_1405fcd60: the pad no longer a DualSense - Xbox mode) destroys the stand-ins. With a real DualSense
// audio device the game's own output stays (nothing changes). gowrvr.ini haptics_pcm (1, 0 = off), haptics_pcm_gain (1.0)
#include "hapticsfwd.h"
#include "psvr2tk.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include "../vr/xr.h"
#include <windows.h>
#include <xaudio2.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propsys.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace gowvr::input {
namespace {

constexpr HookSite kHapticsSetup{"HapticsSetup", 0x1405fcb70, 5,
                                 {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0xb8, 0x60, 0x20, 0x00, 0x00, 0xe8, 0x90, 0x19, 0x10, 0x01}};
using PFN_Setup = char(__fastcall*)();
PFN_Setup o_Setup = nullptr;
std::atomic<bool> g_motionHooked{false};
template <class F> F Fn(uint64_t va) { return (F)GameVa(va); }

// ---- the stand-in output: a 48 kHz clock the game's queue drains against ----------------------------------------------
SRWLOCK g_lock = SRWLOCK_INIT;
int g_channels = 4, g_rate = 48000, g_block = 8;
uint64_t g_submitted = 0;     // frames handed to the voice
double g_t0 = 0.0;            // the playhead's origin (seconds): playhead = (now - t0) * rate, never past g_submitted
bool g_playing = false;
UINT32 g_lastFrames = 256;
float g_accL = 0.f, g_accR = 0.f;
int g_accN = 0;
std::atomic<uint64_t> g_buffers{0}, g_loudBuffers{0};
std::atomic<bool> g_fakeOn{false};
std::atomic<float> g_masterVolume{1.f};  // the Haptics thread's master volume (its message 4), on the mastering voice

double Now() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
uint64_t PlayheadLocked() {  // (g_lock held)
    if (!g_playing) return g_submitted;
    const double now = Now();
    double ph = (now - g_t0) * g_rate;
    if (ph >= (double)g_submitted) {  // an underrun: the playhead waits at the end of what was given
        g_t0 = now - (double)g_submitted / g_rate;
        ph = (double)g_submitted;
    }
    return ph < 0.0 ? 0 : (uint64_t)ph;
}

// Producer side (the game's Haptics thread): one buffer of int16 frames -> 3 kHz samples for psvr2tk
void TakeBuffer(const uint8_t* data, UINT32 bytes) {
    if (!data || g_block <= 0) return;
    const UINT32 frames = bytes / (UINT32)g_block;
    const int cl = g_channels >= 4 ? 2 : 0, cr = g_channels >= 4 ? 3 : (g_channels >= 2 ? 1 : 0);
    const int step = g_rate / 3000 > 0 ? g_rate / 3000 : 1;  // 48 kHz -> 16 frames per 3 kHz sample
    float outL[64], outR[64];
    int n = 0;
    float peak = 0.f;
    for (UINT32 i = 0; i < frames; ++i) {
        const int16_t* f = (const int16_t*)(data + (size_t)i * g_block);
        const float vol = fminf(fmaxf(g_masterVolume.load(std::memory_order_relaxed), 0.f), 1.f);
        const float l = f[cl] / 32768.f * vol, r = f[cr] / 32768.f * vol;
        peak = fmaxf(peak, fmaxf(fabsf(l), fabsf(r)));
        g_accL += l;
        g_accR += r;
        if (++g_accN == step) {
            outL[n] = g_accL / step;
            outR[n] = g_accR / step;
            g_accL = g_accR = 0.f;
            g_accN = 0;
            if (++n == 64) { Psvr2PcmPush(kPcmHapticsEngine, outL, outR, n); n = 0; }
        }
    }
    Psvr2PcmPush(kPcmHapticsEngine, outL, outR, n);
    const uint64_t b = ++g_buffers;
    if (peak > 0.01f && g_loudBuffers.fetch_add(1) < 3)
        Log("haptics: the game's haptics engine is playing (peak %.2f) - sent to the PS VR2 Sense controllers", peak);
    if (b % 11250 == 0)  // ~ once a minute at 187.5 buffers a second
        Log("haptics: %llu haptics buffers from the game so far, %llu with a signal", (unsigned long long)b,
            (unsigned long long)g_loudBuffers.load());
}

// ---- the stand-in XAudio2 objects (only what FUN_1405fd070 / FUN_1405fcd60 / the Haptics thread call does anything) -----
struct Voice {  // the IXAudio2Voice methods both stand-ins share
    float volume = 1.f;
};

class FakeSource final : public IXAudio2SourceVoice {
   public:
    // IXAudio2Voice
    void STDMETHODCALLTYPE GetVoiceDetails(XAUDIO2_VOICE_DETAILS* d) override {
        if (!d) return;
        memset(d, 0, sizeof(*d));
        d->InputChannels = (UINT32)g_channels;
        d->InputSampleRate = (UINT32)g_rate;
    }
    HRESULT STDMETHODCALLTYPE SetOutputVoices(const XAUDIO2_VOICE_SENDS*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetEffectChain(const XAUDIO2_EFFECT_CHAIN*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnableEffect(UINT32, UINT32) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DisableEffect(UINT32, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetEffectState(UINT32, BOOL* e) override { if (e) *e = FALSE; }
    HRESULT STDMETHODCALLTYPE SetEffectParameters(UINT32, const void*, UINT32, UINT32) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetEffectParameters(UINT32, void*, UINT32) override { return E_FAIL; }
    HRESULT STDMETHODCALLTYPE SetFilterParameters(const XAUDIO2_FILTER_PARAMETERS*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetFilterParameters(XAUDIO2_FILTER_PARAMETERS* p) override { if (p) memset(p, 0, sizeof(*p)); }
    HRESULT STDMETHODCALLTYPE SetOutputFilterParameters(IXAudio2Voice*, const XAUDIO2_FILTER_PARAMETERS*, UINT32) override {
        return S_OK;
    }
    void STDMETHODCALLTYPE GetOutputFilterParameters(IXAudio2Voice*, XAUDIO2_FILTER_PARAMETERS* p) override {
        if (p) memset(p, 0, sizeof(*p));
    }
    HRESULT STDMETHODCALLTYPE SetVolume(float v, UINT32) override { m_.volume = v; return S_OK; }
    void STDMETHODCALLTYPE GetVolume(float* v) override { if (v) *v = m_.volume; }
    HRESULT STDMETHODCALLTYPE SetChannelVolumes(UINT32, const float*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetChannelVolumes(UINT32 n, float* v) override { for (UINT32 i = 0; v && i < n; ++i) v[i] = 1.f; }
    HRESULT STDMETHODCALLTYPE SetOutputMatrix(IXAudio2Voice*, UINT32, UINT32, const float*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetOutputMatrix(IXAudio2Voice*, UINT32 s, UINT32 d, float* m) override {
        for (UINT32 i = 0; m && i < s * d; ++i) m[i] = 0.f;
    }
    void STDMETHODCALLTYPE DestroyVoice() override {
        AcquireSRWLockExclusive(&g_lock);
        g_playing = false;
        ReleaseSRWLockExclusive(&g_lock);
        if (g_fakeOn.exchange(false)) Log("haptics: the game closed its haptics output (the stand-in voice is gone)");
    }
    // IXAudio2SourceVoice
    HRESULT STDMETHODCALLTYPE Start(UINT32, UINT32) override {
        AcquireSRWLockExclusive(&g_lock);
        g_playing = true;
        g_t0 = Now() - (double)g_submitted / g_rate;  // (whatever was queued before plays from now)
        ReleaseSRWLockExclusive(&g_lock);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop(UINT32, UINT32) override {
        AcquireSRWLockExclusive(&g_lock);
        g_submitted = PlayheadLocked();  // (the rest is dropped)
        g_playing = false;
        ReleaseSRWLockExclusive(&g_lock);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SubmitSourceBuffer(const XAUDIO2_BUFFER* b, const XAUDIO2_BUFFER_WMA*) override {
        if (!b || !b->pAudioData || !b->AudioBytes) return XAUDIO2_E_INVALID_CALL;
        TakeBuffer(b->pAudioData, b->AudioBytes);
        AcquireSRWLockExclusive(&g_lock);
        PlayheadLocked();  // (an underrun moves the origin before the new frames count)
        g_lastFrames = b->AudioBytes / (UINT32)(g_block > 0 ? g_block : 1);
        if (!g_lastFrames) g_lastFrames = 256;
        g_submitted += g_lastFrames;
        ReleaseSRWLockExclusive(&g_lock);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FlushSourceBuffers() override {
        AcquireSRWLockExclusive(&g_lock);
        g_submitted = PlayheadLocked();
        ReleaseSRWLockExclusive(&g_lock);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Discontinuity() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ExitLoop(UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetState(XAUDIO2_VOICE_STATE* s, UINT32 flags) override {
        if (!s) return;
        AcquireSRWLockExclusive(&g_lock);
        const uint64_t ph = PlayheadLocked(), queued = g_submitted - ph;
        const UINT32 per = g_lastFrames ? g_lastFrames : 256;
        ReleaseSRWLockExclusive(&g_lock);
        s->pCurrentBufferContext = nullptr;
        s->BuffersQueued = (UINT32)((queued + per - 1) / per);
        s->SamplesPlayed = (flags & XAUDIO2_VOICE_NOSAMPLESPLAYED) ? 0 : ph;
    }
    HRESULT STDMETHODCALLTYPE SetFrequencyRatio(float, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetFrequencyRatio(float* r) override { if (r) *r = 1.f; }
    HRESULT STDMETHODCALLTYPE SetSourceSampleRate(UINT32) override { return S_OK; }

   private:
    Voice m_;
};

class FakeMaster final : public IXAudio2MasteringVoice {
   public:
    void STDMETHODCALLTYPE GetVoiceDetails(XAUDIO2_VOICE_DETAILS* d) override {
        if (!d) return;
        memset(d, 0, sizeof(*d));
        d->InputChannels = 4;
        d->InputSampleRate = 48000;
    }
    HRESULT STDMETHODCALLTYPE SetOutputVoices(const XAUDIO2_VOICE_SENDS*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetEffectChain(const XAUDIO2_EFFECT_CHAIN*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnableEffect(UINT32, UINT32) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DisableEffect(UINT32, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetEffectState(UINT32, BOOL* e) override { if (e) *e = FALSE; }
    HRESULT STDMETHODCALLTYPE SetEffectParameters(UINT32, const void*, UINT32, UINT32) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetEffectParameters(UINT32, void*, UINT32) override { return E_FAIL; }
    HRESULT STDMETHODCALLTYPE SetFilterParameters(const XAUDIO2_FILTER_PARAMETERS*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetFilterParameters(XAUDIO2_FILTER_PARAMETERS* p) override { if (p) memset(p, 0, sizeof(*p)); }
    HRESULT STDMETHODCALLTYPE SetOutputFilterParameters(IXAudio2Voice*, const XAUDIO2_FILTER_PARAMETERS*, UINT32) override {
        return S_OK;
    }
    void STDMETHODCALLTYPE GetOutputFilterParameters(IXAudio2Voice*, XAUDIO2_FILTER_PARAMETERS* p) override {
        if (p) memset(p, 0, sizeof(*p));
    }
    // the Haptics thread's master volume (message 4, set on every pass) - scales what goes to the actuators
    HRESULT STDMETHODCALLTYPE SetVolume(float v, UINT32) override { m_.volume = v; g_masterVolume = v; return S_OK; }
    void STDMETHODCALLTYPE GetVolume(float* v) override { if (v) *v = m_.volume; }
    HRESULT STDMETHODCALLTYPE SetChannelVolumes(UINT32, const float*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetChannelVolumes(UINT32 n, float* v) override { for (UINT32 i = 0; v && i < n; ++i) v[i] = 1.f; }
    HRESULT STDMETHODCALLTYPE SetOutputMatrix(IXAudio2Voice*, UINT32, UINT32, const float*, UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetOutputMatrix(IXAudio2Voice*, UINT32 s, UINT32 d, float* m) override {
        for (UINT32 i = 0; m && i < s * d; ++i) m[i] = 0.f;
    }
    void STDMETHODCALLTYPE DestroyVoice() override {}
    HRESULT STDMETHODCALLTYPE GetChannelMask(DWORD* mask) override {
        if (mask) *mask = 0x33;  // front left / right, back left / right (the DualSense's 4 channels)
        return S_OK;
    }

   private:
    Voice m_;
};

FakeSource g_source;
FakeMaster g_master;

class FakeEngine final : public IXAudio2 {
   public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IXAudio2)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }  // (a static object: the game's cleanup releases it)
    HRESULT STDMETHODCALLTYPE RegisterForCallbacks(IXAudio2EngineCallback*) override { return S_OK; }
    void STDMETHODCALLTYPE UnregisterForCallbacks(IXAudio2EngineCallback*) override {}
    HRESULT STDMETHODCALLTYPE CreateSourceVoice(IXAudio2SourceVoice** pp, const WAVEFORMATEX* fmt, UINT32, float,
                                                IXAudio2VoiceCallback*, const XAUDIO2_VOICE_SENDS*,
                                                const XAUDIO2_EFFECT_CHAIN*) override {
        if (!pp || !fmt) return E_INVALIDARG;
        AcquireSRWLockExclusive(&g_lock);
        g_channels = fmt->nChannels ? fmt->nChannels : 4;
        g_rate = fmt->nSamplesPerSec ? (int)fmt->nSamplesPerSec : 48000;
        g_block = fmt->nBlockAlign ? fmt->nBlockAlign : 8;
        g_submitted = 0;
        g_playing = false;
        g_accL = g_accR = 0.f;
        g_accN = 0;
        ReleaseSRWLockExclusive(&g_lock);
        static std::atomic<int> logs{0};
        if (logs.fetch_add(1) < 3)
            Log("haptics: the game's haptics voice on the stand-in output - %u channels, %lu Hz, %u bits (actuators = "
                "channels 3 / 4)", fmt->nChannels, fmt->nSamplesPerSec, fmt->wBitsPerSample);
        if (fmt->wFormatTag != WAVE_FORMAT_PCM || fmt->wBitsPerSample != 16) {
            Log("haptics: unexpected format (tag %u, %u bits) - not taken", fmt->wFormatTag, fmt->wBitsPerSample);
            return XAUDIO2_E_INVALID_CALL;
        }
        g_fakeOn = true;
        *pp = &g_source;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateSubmixVoice(IXAudio2SubmixVoice**, UINT32, UINT32, UINT32, UINT32,
                                                const XAUDIO2_VOICE_SENDS*, const XAUDIO2_EFFECT_CHAIN*) override {
        return XAUDIO2_E_INVALID_CALL;
    }
    HRESULT STDMETHODCALLTYPE CreateMasteringVoice(IXAudio2MasteringVoice** pp, UINT32, UINT32, UINT32, LPCWSTR,
                                                   const XAUDIO2_EFFECT_CHAIN*, AUDIO_STREAM_CATEGORY) override {
        if (!pp) return E_INVALIDARG;
        *pp = &g_master;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StartEngine() override { return S_OK; }
    void STDMETHODCALLTYPE StopEngine() override {}
    HRESULT STDMETHODCALLTYPE CommitChanges(UINT32) override { return S_OK; }
    void STDMETHODCALLTYPE GetPerformanceData(XAUDIO2_PERFORMANCE_DATA* p) override { if (p) memset(p, 0, sizeof(*p)); }
    void STDMETHODCALLTYPE SetDebugConfiguration(const XAUDIO2_DEBUG_CONFIGURATION*, void*) override {}
};
FakeEngine g_engine;


// ---- Wwise Motion: the stand-in audio endpoint for AkQuadAudioHapticsSink --------------------------------------------
constexpr HookSite kMotionPadDevice{"MotionPadDevice", 0x14187d180, 5,
                                    {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48}};
using PFN_PadDevice = int(__fastcall*)(void* ctx, int handle, IMMDevice** out);
PFN_PadDevice o_PadDevice = nullptr;
using PFN_MotionOutput = void(__fastcall*)(uint32_t idDevice);  // FUN_1403bf980: (re)adds the "Wwise_Motion" output

std::atomic<int> g_mRate{48000}, g_mChannels{4}, g_mFloat{1};
std::atomic<uint64_t> g_mFrames{0}, g_mLoud{0};
float g_mAccL = 0.f, g_mAccR = 0.f;  // (Wwise's audio thread only)
int g_mAccN = 0;
constexpr UINT32 kMBufFrames = 8192;
float g_mBuf[kMBufFrames * 8];  // the buffer GetBuffer hands out (up to 8 channels of float)

void MotionTake(const BYTE* data, UINT32 frames, bool silent) {
    const int ch = g_mChannels.load(), rate = g_mRate.load(), isFloat = g_mFloat.load();
    const int cl = ch >= 4 ? 2 : 0, cr = ch >= 4 ? 3 : (ch >= 2 ? 1 : 0);
    const int step = rate / 3000 > 0 ? rate / 3000 : 1;
    float outL[64], outR[64], peak = 0.f;
    int n = 0;
    for (UINT32 i = 0; i < frames; ++i) {
        float l = 0.f, r = 0.f;
        if (!silent) {
            if (isFloat) {
                const float* f = (const float*)data + (size_t)i * ch;
                l = f[cl];
                r = f[cr];
            } else {
                const int16_t* f = (const int16_t*)data + (size_t)i * ch;
                l = f[cl] / 32768.f;
                r = f[cr] / 32768.f;
            }
        }
        peak = fmaxf(peak, fmaxf(fabsf(l), fabsf(r)));
        g_mAccL += l;
        g_mAccR += r;
        if (++g_mAccN == step) {
            outL[n] = g_mAccL / step;
            outR[n] = g_mAccR / step;
            g_mAccL = g_mAccR = 0.f;
            g_mAccN = 0;
            if (++n == 64) { Psvr2PcmPush(kPcmWwiseMotion, outL, outR, n); n = 0; }
        }
    }
    Psvr2PcmPush(kPcmWwiseMotion, outL, outR, n);
    const uint64_t f = (g_mFrames += frames);
    if (peak > 0.01f && g_mLoud.fetch_add(1) < 3)
        Log("haptics: Wwise Motion is playing (peak %.2f) - sent to the PS VR2 Sense controllers", peak);
    static uint64_t nextLog = 0;
    if (f >= nextLog) {
        if (nextLog) Log("haptics: Wwise Motion %llu frames so far, %llu buffers with a signal", (unsigned long long)f,
                         (unsigned long long)g_mLoud.load());
        nextLog = f + (uint64_t)rate * 60;
    }
}

class FakeRenderClient final : public IAudioRenderClient {
   public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioRenderClient)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT32 frames, BYTE** data) override {
        if (!data) return E_POINTER;
        if (frames > kMBufFrames || g_mChannels.load() > 8) { *data = nullptr; return AUDCLNT_E_BUFFER_TOO_LARGE; }
        *data = (BYTE*)g_mBuf;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReleaseBuffer(UINT32 frames, DWORD flags) override {
        if (frames > kMBufFrames) return AUDCLNT_E_INVALID_SIZE;
        MotionTake((const BYTE*)g_mBuf, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
        return S_OK;
    }
};
FakeRenderClient g_renderClient;

class FakeAudioClient final : public IAudioClient {
   public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioClient)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Initialize(AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX* fmt,
                                         LPCGUID) override {
        if (!fmt || !fmt->nChannels || fmt->nChannels > 8) return E_INVALIDARG;
        bool isFloat = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22)
            isFloat = ((const WAVEFORMATEXTENSIBLE*)fmt)->SubFormat.Data1 == 3;  // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT {00000003-...}
        if (!isFloat && fmt->wBitsPerSample != 16) return AUDCLNT_E_UNSUPPORTED_FORMAT;
        g_mChannels = fmt->nChannels;
        g_mRate = fmt->nSamplesPerSec ? (int)fmt->nSamplesPerSec : 48000;
        g_mFloat = isFloat ? 1 : 0;
        Log("haptics: Wwise Motion opened the stand-in DualSense audio endpoint - %u channels, %lu Hz, %s (actuators = "
            "channels 3 / 4)", fmt->nChannels, fmt->nSamplesPerSec, isFloat ? "float" : "16-bit");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBufferSize(UINT32* frames) override {
        if (!frames) return E_POINTER;
        *frames = kMBufFrames;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamLatency(REFERENCE_TIME* t) override { if (t) *t = 100000; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentPadding(UINT32* frames) override { if (frames) *frames = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE IsFormatSupported(AUDCLNT_SHAREMODE, const WAVEFORMATEX* fmt, WAVEFORMATEX** closest) override {
        if (closest) *closest = nullptr;
        return fmt && fmt->nChannels == 4 ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE GetMixFormat(WAVEFORMATEX** out) override {
        if (!out) return E_POINTER;
        auto* w = (WAVEFORMATEXTENSIBLE*)CoTaskMemAlloc(sizeof(WAVEFORMATEXTENSIBLE));  // (the caller CoTaskMemFrees it)
        if (!w) return E_OUTOFMEMORY;
        memset(w, 0, sizeof(*w));
        w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w->Format.nChannels = 4;  // the DualSense's: speaker left / right, actuator left / right
        w->Format.nSamplesPerSec = 48000;
        w->Format.wBitsPerSample = 32;
        w->Format.nBlockAlign = 4 * 4;
        w->Format.nAvgBytesPerSec = 48000 * 16;
        w->Format.cbSize = 22;
        w->Samples.wValidBitsPerSample = 32;
        w->dwChannelMask = 0x33;  // front left / right, back left / right
        w->SubFormat = GUID{0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};  // IEEE float
        *out = &w->Format;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDevicePeriod(REFERENCE_TIME* def, REFERENCE_TIME* min) override {
        if (def) *def = 100000;  // 10 ms
        if (min) *min = 30000;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Start() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Stop() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetEventHandle(HANDLE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetService(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IAudioRenderClient)) { *out = &g_renderClient; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
};
FakeAudioClient g_audioClient;

class FakeProps final : public IPropertyStore {
   public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IPropertyStore)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD* n) override { if (n) *n = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAt(DWORD, PROPERTYKEY*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY, PROPVARIANT* v) override {
        if (!v) return E_POINTER;
        PropVariantInit(v);  // (VT_EMPTY: no such property)
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY, REFPROPVARIANT) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit() override { return S_OK; }
};
FakeProps g_props;

class FakeDevice final : public IMMDevice {
   public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMDevice)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Activate(REFIID iid, DWORD, PROPVARIANT*, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IAudioClient)) { *out = &g_audioClient; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD, IPropertyStore** out) override {
        if (!out) return E_POINTER;
        *out = &g_props;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetId(LPWSTR* out) override {
        if (!out) return E_POINTER;
        static const wchar_t kId[] = L"{0.0.0.00000000}.{gowrvr-psvr2-sense-haptics}";
        *out = (LPWSTR)CoTaskMemAlloc(sizeof(kId));  // (the caller CoTaskMemFrees it)
        if (!*out) return E_OUTOFMEMORY;
        memcpy(*out, kId, sizeof(kId));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState(DWORD* st) override { if (st) *st = DEVICE_STATE_ACTIVE; return S_OK; }
};
FakeDevice g_device;

// Owner log 2026-11-17 22:06: the Motion output was re-added for handle 0x101 but its sink never asked for an endpoint.
// STATIC: Wwise Motion's scePad functions (DAT_1465e2b18..38, read by FUN_14187dfa0 etc.; FUN_14187dfe0 = "all five set")
// are filled only by AkMotionInitializeScePadFunctions - a GoWR.exe EXPORT that nothing in the game calls. With the table
// empty the output-id classifier (FUN_14187b230) never recognises a pad, so (handle | 0x80000000) fell into device mode
// (Wwise's own endpoint list, no such id) and no sink was made; Wwise's DualSense device listing (FUN_14187a9e0, "DualSense
// Controller (User %d) (Haptics)") is switched off the same way. Filled here once, with the game's own scePad wrappers
// (which run through the mod's libScePad hooks), in Wwise's slot order: GetHandle, GetContainerIdInformation,
// GetControllerType, SetVibrationMode, SetVibration (thunks FUN_14187dfb0 / df90 / dfa0 / dfd0 / dfc0). The game's own
// DualSense path is unchanged: it adds the Motion output with the endpoint's id (a name hash, never a valid pad handle)
bool g_wwiseTable = false;
void ReadMotionStateSeh(uint8_t* f1, uint8_t* f2, uint64_t* out) {  // (the Motion flags and output id - for the log)
    __try {
        *f1 = *(volatile uint8_t*)GameVa(0x14253afb0);
        *f2 = *(volatile uint8_t*)GameVa(0x143b31d5c);
        *out = *(volatile uint64_t*)GameVa(0x1424ce778);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void FillWwiseScePadTable() {
    if (g_wwiseTable) return;
    g_wwiseTable = true;
    using PFN_Init = void(__fastcall*)(void*, void*, void*, void*, void*);
    const auto init = (PFN_Init)GetProcAddress(GetModuleHandleW(nullptr), "AkMotionInitializeScePadFunctions");
    if (!init) { Log("haptics: GoWR.exe has no AkMotionInitializeScePadFunctions export - Wwise Motion stays without pads"); return; }
    init((void*)GameVa(0x140694940), (void*)GameVa(0x140694700), (void*)GameVa(0x1406948b0), (void*)GameVa(0x140695690),
         (void*)GameVa(0x140695600));
    Log("haptics: Wwise Motion's scePad functions set (the game never does) - its DualSense haptics sink can open on a pad");
}

bool MotionWanted();
// FUN_14187d180 (AkQuadAudioHapticsSink pad mode): the pad's audio endpoint. 1 = found
int __fastcall hk_PadDevice(void* ctx, int handle, IMMDevice** out) {
    const int r = o_PadDevice(ctx, handle, out);
    if (r == 1 || !out) return r;  // a real DualSense's endpoint
    if (!MotionWanted()) return r;
    *out = &g_device;
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 3)
        Log("haptics: Wwise Motion asked for the DualSense audio endpoint of pad 0x%x - none; the stand-in (PS VR2) instead",
            (unsigned)handle);
    return 1;
}

// ---- the setup hook ------------------------------------------------------------------------------------------------------
// The game's globals the setup fills (FUN_1405fcb70): engine, mastering voice, the pad device and its index
bool InstallStandInSeh(int* padIndex, int* padHandle) {
    __try {
        uint8_t* padMgr = *(uint8_t**)GameVa(0x143ac5eb8);     // the pad device (JediPad)
        const uint8_t* players = *(const uint8_t**)GameVa(0x145b923f0);
        if (!padMgr || !players) return false;
        const uint8_t* p1 = *(const uint8_t* const*)(players + 0x18);
        const int* p2 = p1 ? *(const int* const*)(p1 + 8) : nullptr;
        if (!p2) return false;
        const int idx = *p2;
        using PFN_IsDualSense = bool(__fastcall*)(void*, int);  // JediPad vfunc_17 (+0x88): scePadGetControllerType == 2
        const PFN_IsDualSense isDs = *(PFN_IsDualSense*)(*(uint8_t**)padMgr + 0x88);
        if (!isDs(padMgr, idx)) return false;  // not a DualSense (the Xbox pad mode): the game has no haptics to give
        using PFN_Handle = int(__fastcall*)(void*, int);  // JediPad vfunc_14 (+0x70): the pad's scePad handle
        *padHandle = (*(PFN_Handle*)(*(uint8_t**)padMgr + 0x70))(padMgr, idx);
        IXAudio2** engine = (IXAudio2**)GameVa(0x144e7dbd0);
        if (*engine && *engine != &g_engine) (*engine)->Release();  // (the real one the failed setup made)
        *engine = &g_engine;
        *(IXAudio2MasteringVoice**)GameVa(0x144e7dbd8) = &g_master;
        *(uint8_t**)GameVa(0x144e7dbf8) = padMgr;
        *(int*)GameVa(0x144e7dc00) = idx;
        *padIndex = idx;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// GoWR owner log 2026-11-17 21:45: the toolkit connected and its PCM thread ran, yet no "stand-in" line - why the setup did
// not take the stand-in is now counted and logged (the first try, each new reason, and once a minute)
void SetupNote(const char* why) {
    static const char* last = nullptr;
    static uint64_t tries = 0;
    static ULONGLONG at = 0;
    ++tries;
    const ULONGLONG now = GetTickCount64();
    if (why != last || now - at > 60000) {
        Log("haptics: the game's haptics output setup (try %llu) - %s", (unsigned long long)tries, why);
        last = why;
        at = now;
    }
}

char __fastcall hk_Setup() {
    const char r = o_Setup();
    static const bool on = config::GetFloat("haptics_pcm", 1.f) > 0.5f;
    if (r) {
        static bool told = false;
        if (!told) { told = true; Log("haptics: a DualSense audio device is connected - the game's haptics go to it (as without the mod)"); }
        return r;
    }
    if (!on) { SetupNote("haptics_pcm 0 (off)"); return r; }
    if (!vr::XrIsPsvr2()) { SetupNote("no stand-in: not PS VR2 Sense controllers (or VR not running)"); return r; }
    Psvr2Start();  // (the toolkit connects on its worker; the setup is tried again every tick until then)
    // GoWR owner 2026-12-10 ("make the haptics work for people that have the v1.0.0 otherwise just normal rumble"): the haptics
    // only with v1.0.0's C API (Psvr2PcmReady); without it the game's own rumble stays - JediPad FUN_140604670 sends
    // scePadSetVibration every pad tick (vpad hk_scePadSetVibration -> vr::XrRumble; the 17:43 owner log: "rumble from
    // PlayStation pad" lines). It skips that rumble only while Wwise Motion plays (FUN_1403bf020 = DAT_143b399c0, set by
    // FUN_1403c43b0 from METER_Haptics_Level > -60 dB with the Motion output up) - a real DualSense's rule, so the haptics and
    // the rumble never stack, and without the stand-in (no v1.0.0) that flag stays 0
    if (!Psvr2PcmReady()) {
        SetupNote("no stand-in: PSVR2Toolkit's PCM haptics not ready (v1.0.0+ with SteamVR running) - the game's ordinary "
                  "rumble instead");
        return r;
    }
    int idx = -1, handle = -1;
    if (!InstallStandInSeh(&idx, &handle)) {
        SetupNote("no stand-in: the game's pad is not a DualSense (the Xbox pad mode) or its pad device is not there");
        return r;
    }
    SetupNote("stand-in output installed (PlayStation pad mode, PS VR2, PSVR2Toolkit)");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // (the game's teardown, FUN_1405fcd60, ends with CoUninitialize)
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 5)
        Log("haptics: no DualSense audio device - the game's haptics engine gets the mod's stand-in output (pad %d, handle "
            "0x%x) and plays on the PS VR2 Sense controllers through PSVR2Toolkit", idx, (unsigned)handle);
    // Wwise Motion: its output re-added for this pad's handle (high bit = AkQuadAudioHapticsSink in pad mode); its device
    // lookup (hk_PadDevice) then gets the stand-in endpoint. The game's teardown removes it again (FUN_1403bf980(0))
    static const bool motionOn = config::GetFloat("haptics_wwise_motion", 1.f) > 0.5f;
    if (motionOn && handle >= 0 && g_motionHooked.load()) {
        FillWwiseScePadTable();
        Fn<PFN_MotionOutput>(0x1403bf980)((uint32_t)handle | 0x80000000u);
        if (logs.load() <= 5) {
            // FUN_1403bf980 does nothing unless both flags are set; DAT_1424ce778 = the Motion output's id (0xffffffff = none)
            uint8_t f1 = 0, f2 = 0;
            uint64_t out = 0;
            ReadMotionStateSeh(&f1, &f2, &out);
            Log("haptics: Wwise Motion output re-added for pad handle 0x%x (DualSense haptics sink, pad mode) - motion flags "
                "%u / %u, output id 0x%llx%s", (unsigned)handle, f1, f2, (unsigned long long)out,
                out == 0xffffffffull || !f1 || !f2 ? " (NOT added)" : "");
        }
    }
    return 1;
}

bool MotionWanted() {
    static const bool on = config::GetFloat("haptics_pcm", 1.f) > 0.5f && config::GetFloat("haptics_wwise_motion", 1.f) > 0.5f;
    return on && vr::XrIsPsvr2() && Psvr2PcmReady();
}

}  // namespace

void HapticsFwdInstall() {
    if (!AddrHave({0x1405fcb70, 0x14187d180, 0x140694700, 0x1406948b0, 0x140694940, 0x140695600, 0x140695690, 0x1403bf980,
                   0x143ac5eb8, 0x144e7dbd0, 0x144e7dbd8, 0x144e7dbf8, 0x144e7dc00})) {
        Log("haptics: not everything they need was found in this build of the game - PS VR2 haptics off, the rumble stays");
        return;
    }
    const bool ok = DetourInstall(kHapticsSetup, (void*)&hk_Setup, (void**)&o_Setup);
    const bool okM = DetourInstall(kMotionPadDevice, (void*)&hk_PadDevice, (void**)&o_PadDevice);
    g_motionHooked = okM;
    Log("haptics: DualSense haptics hooks: the game's engine output %s, Wwise Motion's DualSense endpoint %s (PS VR2 Sense "
        "controllers with PSVR2Toolkit; gowrvr.ini haptics_pcm %.0f, haptics_wwise_motion %.0f)", ok ? "installed" : "NOT installed",
        okM ? "installed" : "NOT installed", config::GetFloat("haptics_pcm", 1.f), config::GetFloat("haptics_wwise_motion", 1.f));
}

}  // namespace gowvr::input
