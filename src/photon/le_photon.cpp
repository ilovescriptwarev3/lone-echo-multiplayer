// loneecho_photon.dll: rooms with short codes and voice chat for the Lone Echo multiplayer mod.
//
// One service thread owns two Photon clients: the Realtime app carries the mod's packets, the
// Voice app carries the microphone. Both join a room named after the code, in the same region.
// Photon keeps every region separate, so the first letter of the code says which region to use.

#include <winsock2.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <vector>
#include "RealtimeCore/Matchmaking/RealtimeClient.h"
#include "RealtimeCore/Voice/VoiceClient.h"
#include "le_photon.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

namespace mm = RealtimeCore::Matchmaking;
namespace vo = RealtimeCore::Voice;
using RealtimeCore::Common::StringType;
using RealtimeCore::Common::Subscription;

static void (*g_log)(const char*, ...);
static void (*g_onData)(const void*, int);
static std::string g_appRt, g_appVo;
#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

static StringType U(const std::string& s) { return StringType(reinterpret_cast<const char8_t*>(s.data()), s.size()); }
template <class S> static std::string A(const S& s) { return std::string(reinterpret_cast<const char*>(s.data()), s.size()); }
static double Now() { static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }(); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart / f.QuadPart; }

// ------------------------------------------------------------------ room codes
static const char kAlpha[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // no I, O, 0, 1
static const char* const kRegions[] = {"us", "usw", "ussc", "eu", "asia", "jp", "kr", "au", "in", "sa", "cae", "za", "tr", "uae", "hk", "ru", "rue", "cn"};
static int RegionIndex(const std::string& r) {
    for (int i = 0; i < (int)(sizeof(kRegions) / sizeof(*kRegions)); i++) if (r == kRegions[i]) return i;
    return -1;
}
static std::string RegionOf(const std::string& code) {
    const char* p = code.empty() ? nullptr : strchr(kAlpha, code[0]);
    size_t i = p && *p ? p - kAlpha : 999;
    return i < sizeof(kRegions) / sizeof(*kRegions) ? kRegions[i] : "";
}
static std::string NewCode(int region) {
    std::random_device rd;
    std::string c(1, kAlpha[region]);
    for (int i = 0; i < 4; i++) c += kAlpha[rd() % 32];
    return c;
}

// ------------------------------------------------------------------ shared state
static std::mutex g_mx;            // guards everything in this block
static int g_want;                 // 0 nothing, 1 host, 2 join
static int g_gen;                  // changes with every open()/leave()
static std::string g_code, g_name;
static PhStatus g_st;
struct Out { std::vector<uint8_t> d; bool rel; };
static std::deque<Out> g_out;

static std::atomic<bool> g_muted{false}, g_inVoice{false}, g_friend{false};
static std::atomic<int> g_blip{0};          // samples left of the mute / unmute sound
static std::atomic<float> g_gain[2] = {1.f, 1.f};
static std::atomic<int> g_heard{0};
static std::mutex g_audioMx;       // guards the two below against the audio threads
static vo::LocalVoice* g_local;
static std::vector<std::shared_ptr<vo::RemoteVoice>> g_remote;

static void SetErr(char* dst, const char* text) { std::lock_guard<std::mutex> l(g_mx); lstrcpynA(dst, text, 96); }

static const char* Explain(int code) {
    switch ((mm::ErrorCode)code) {
    case mm::ErrorCode::RoomNotFound: return "No game with that code yet. Is your friend hosting?";
    case mm::ErrorCode::RoomFull: return "That game already has two players.";
    case mm::ErrorCode::CustomAuthenticationFailed: return "Photon refuses guests: allow anonymous clients in its dashboard.";
    case mm::ErrorCode::RoomClosed: return "That game is closed.";
    case mm::ErrorCode::InvalidAuthentication: return "Photon doesn't accept the App ID in loneecho_mp.ini.";
    case mm::ErrorCode::MaxCCUReached: case mm::ErrorCode::ServerFull: return "The Photon plan is full right now.";
    case mm::ErrorCode::InvalidRegion: return "That code isn't valid. Check the letters.";
    default: return "Can't reach Photon. Check your internet.";
    }
}

// ------------------------------------------------------------------ one connection to one room
struct Link {
    const char* tag;
    std::string app;
    char* err;
    std::unique_ptr<mm::RealtimeClient> c;
    using ConnTask = decltype(std::declval<mm::RealtimeClient&>().Connect());
    using RegTask = decltype(std::declval<mm::RealtimeClient&>().AvailableRegions());
    using SelTask = decltype(std::declval<mm::RealtimeClient&>().SelectRegion({}));
    using JoinTask = decltype(std::declval<mm::RealtimeClient&>().JoinRoom({}));
    std::optional<ConnTask> conn;
    std::optional<RegTask> reg;
    std::optional<SelTask> sel;
    std::optional<JoinTask> join;
    std::vector<Subscription> subs;
    double retryAt = 0, since = 0;
    std::string region;
    bool in = false;

    void Drop() {
        in = false;
        subs.clear();
        if (c) {
            // say goodbye, so the room does not keep a ghost of us for ten seconds
            if (c->IsConnected()) {
                auto bye = c->Disconnect();
                for (double t = Now(); !bye.IsReady() && Now() - t < 1.0;) { c->Service(); Sleep(5); }
            }
        }
        conn.reset(); reg.reset(); sel.reset(); join.reset();
        c.reset();
    }
    void Fail(int code, const std::string& msg) {
        LOG("photon %s: %s (code %d)", tag, msg.c_str(), code);
        if (err) SetErr(err, Explain(code));
        Drop();
        retryAt = Now() + 3.0;
    }
    void Connect(const std::string& wantRegion) {   // empty = the closest one
        mm::ClientConstructOptions o;
        o.AppId = U(app);
        o.AppVersion = U("lonecho-1");
        o.RegionSelection = wantRegion.empty() ? mm::RegionSelectionMode::Best : mm::RegionSelectionMode::Select;
        region = wantRegion;
        c = std::make_unique<mm::RealtimeClient>(o);
        mm::ConnectOptions co;
        { std::lock_guard<std::mutex> l(g_mx); co.Username = U(g_name); }
        subs.push_back(c->OnError.Subscribe([this](auto e, auto m) { LOG("photon %s: error %d %s", tag, (int)e, A(m).c_str()); }));
        subs.push_back(c->OnDisconnected.Subscribe([this](mm::DisconnectCause k) { LOG("photon %s: disconnected (cause %d)", tag, (int)k); }));
        since = Now();
        conn.emplace(c->Connect(std::move(co)));
        if (!wantRegion.empty()) reg.emplace(c->AvailableRegions());
    }
    // returns true once connected and ready to enter a room
    bool Pump() {
        c->Service();
        if (reg && reg->IsReady()) {
            auto r = reg->Get();
            reg.reset();
            if (r.IsOk()) sel.emplace(c->SelectRegion(U(region)));
            else { Fail((int)r.GetErrorCode(), "no region list"); return false; }
        }
        if (sel && sel->IsReady()) {
            auto r = sel->Get();
            sel.reset();
            if (r.IsErr()) { Fail((int)r.GetErrorCode(), "region " + region + " refused"); return false; }
        }
        if (conn && conn->IsReady()) {
            auto r = conn->Get();
            conn.reset();
            if (r.IsErr()) { Fail((int)r.GetErrorCode(), "connect failed: " + A(r.GetError().Message)); return false; }
            LOG("photon %s: connected in %.1f s, region %s", tag, Now() - since, region.empty() ? A(c->GetBestRegion()).c_str() : region.c_str());
            return true;
        }
        if (conn && Now() - since > 20) { Fail(1, "connect timed out"); return false; }
        return false;
    }
    bool Joined() {   // polls the room request
        if (!join || !join->IsReady()) return false;
        auto r = join->Get();
        join.reset();
        if (r.IsErr()) { Fail((int)r.GetErrorCode(), "room: " + A(r.GetError().Message)); return false; }
        in = true;
        if (err) SetErr(err, "");
        return true;
    }
};

// ------------------------------------------------------------------ audio devices
// Tests: LONEECHO_MP_MIC=tone:<Hz> sends a tone instead of the microphone, LONEECHO_MP_SPK=<file>
// writes what would be played (stereo float, 48 kHz) to a file instead of the speakers.
static WAVEFORMATEX FloatFormat(int ch) {
    WAVEFORMATEX f = {WAVE_FORMAT_IEEE_FLOAT, (WORD)ch, 48000, (DWORD)(48000 * 4 * ch), (WORD)(4 * ch), 32, 0};
    return f;
}
static IAudioClient* OpenDevice(EDataFlow flow, ERole role, int channels, HANDLE ev, HRESULT* why) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* ac = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(flow, role, &dev);
    if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac);
    WAVEFORMATEX f = FloatFormat(channels);
    if (SUCCEEDED(hr))
        hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 400000, 0, &f, nullptr);
    if (SUCCEEDED(hr)) hr = ac->SetEventHandle(ev);
    if (FAILED(hr) && ac) { ac->Release(); ac = nullptr; }
    if (dev) dev->Release();
    if (en) en->Release();
    *why = hr;
    return ac;
}
static void Push(const float* s, size_t n) {
    std::lock_guard<std::mutex> l(g_audioMx);
    if (g_local) g_local->PushAudio(std::span<const float>(s, n));
}

static DWORD WINAPI MicThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    char mode[64] = "";
    GetEnvironmentVariableA("LONEECHO_MP_MIC", mode, sizeof(mode));
    if (strncmp(mode, "tone:", 5) == 0) {
        double w = atof(mode + 5) * 6.283185307 / 48000, ph = 0, next = Now();
        float b[480];
        for (;;) {
            for (float& x : b) { x = 0.3f * (float)sin(ph); ph += w; }
            if (g_inVoice && g_friend && !g_muted) Push(b, 480);
            next += 0.01;
            double d = next - Now();
            if (d > 0) Sleep((DWORD)(d * 1000)); else if (d < -0.5) next = Now();
        }
    }
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    for (;;) {   // the microphone is only open while a friend is in the room and we are not muted
        if (!g_inVoice || !g_friend || g_muted) { Sleep(50); continue; }
        HRESULT hr;
        IAudioClient* ac = OpenDevice(eCapture, eCommunications, 1, ev, &hr);
        IAudioCaptureClient* cap = nullptr;
        if (ac && SUCCEEDED(ac->GetService(IID_PPV_ARGS(&cap)))) hr = ac->Start();
        if (!cap || FAILED(hr)) {
            static HRESULT last;
            if (last != hr) LOG("voice: microphone unavailable (%08lx)", hr);
            last = hr;
            SetErr(g_st.voiceError, "No microphone, or Windows blocks it for this game.");
        } else {
            LOG("voice: microphone on");
            SetErr(g_st.voiceError, "");
            std::vector<float> zero;
            bool ok = true;
            while (ok && g_inVoice && g_friend && !g_muted) {
                WaitForSingleObject(ev, 100);
                UINT32 n = 0;
                while (ok && (ok = SUCCEEDED(cap->GetNextPacketSize(&n))) && n) {
                    BYTE* d;
                    UINT32 got;
                    DWORD fl;
                    if (FAILED(cap->GetBuffer(&d, &got, &fl, nullptr, nullptr))) { ok = false; break; }
                    if (fl & AUDCLNT_BUFFERFLAGS_SILENT) { zero.assign(got, 0.f); Push(zero.data(), got); }
                    else Push((const float*)d, got);
                    cap->ReleaseBuffer(got);
                }
            }
            ac->Stop();
            LOG("voice: microphone off%s", ok ? "" : " (device lost)");
        }
        if (ac) ac->Stop();
        if (cap) cap->Release();
        if (ac) ac->Release();
        if (!cap) Sleep(2000);
    }
}

static bool Mix(float* out, size_t frames) {   // stereo; true if somebody was audible
    static std::vector<float> tmp;
    std::fill(out, out + frames * 2, 0.f);
    std::vector<std::shared_ptr<vo::RemoteVoice>> list;
    { std::lock_guard<std::mutex> l(g_audioMx); list = g_remote; }
    float gl = g_gain[0], gr = g_gain[1];
    float peak = 0;
    for (auto& v : list) {
        if (v->GetInfo().SamplingRate != 48000 || v->GetInfo().Channels != 1) continue;
        tmp.resize(frames);
        v->GetPlaybackBuffer().Read(std::span<float>(tmp.data(), frames));
        for (size_t i = 0; i < frames; i++) {
            float s = tmp[i];
            if (!(s > -4.f && s < 4.f)) s = 0;
            peak = (std::max)(peak, std::fabs(s));
            out[i * 2] += s * gl;
            out[i * 2 + 1] += s * gr;
        }
    }
    int blip = g_blip;
    if (blip > 0) {
        double w = (g_muted ? 330 : 660) * 6.283185307 / 48000;
        for (size_t i = 0; i < frames && blip > 0; i++, blip--) {
            float b = 0.12f * (float)(sin(blip * w) * sin(blip * 3.14159265 / 6000));
            out[i * 2] += b;
            out[i * 2 + 1] += b;
        }
        g_blip = blip;
    }
    for (size_t i = 0; i < frames * 2; i++) out[i] = (std::min)(1.f, (std::max)(-1.f, out[i]));
    return peak > 0.01f;
}

static DWORD WINAPI SpeakerThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    char file[MAX_PATH] = "";
    GetEnvironmentVariableA("LONEECHO_MP_SPK", file, sizeof(file));
    if (file[0]) {
        FILE* f = nullptr;
        fopen_s(&f, file, "wb");
        double next = Now();
        float b[960];
        for (;;) {
            if (g_inVoice) {
                if (Mix(b, 480)) g_heard = (int)GetTickCount();
                if (f) { fwrite(b, 4, 960, f); fflush(f); }
            }
            next += 0.01;
            double d = next - Now();
            if (d > 0) Sleep((DWORD)(d * 1000)); else if (d < -0.5) next = Now();
        }
    }
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    for (;;) {
        if (!g_inVoice) { Sleep(50); continue; }
        HRESULT hr;
        IAudioClient* ac = OpenDevice(eRender, eConsole, 2, ev, &hr);
        IAudioRenderClient* r = nullptr;
        UINT32 size = 0;
        if (ac && SUCCEEDED(ac->GetBufferSize(&size)) && SUCCEEDED(ac->GetService(IID_PPV_ARGS(&r)))) hr = ac->Start();
        if (!r || FAILED(hr)) LOG("voice: speakers unavailable (%08lx)", hr);
        else {
            LOG("voice: speakers on");
            DWORD task = 0;
            HANDLE mmcss = AvSetMmThreadCharacteristicsA("Pro Audio", &task);
            bool ok = true;
            while (ok && g_inVoice) {
                WaitForSingleObject(ev, 100);
                UINT32 pad;
                BYTE* d;
                if (FAILED(ac->GetCurrentPadding(&pad))) break;
                UINT32 n = size - pad;
                if (!n) continue;
                if (FAILED(r->GetBuffer(n, &d))) break;
                if (Mix((float*)d, n)) g_heard = (int)GetTickCount();
                ok = SUCCEEDED(r->ReleaseBuffer(n, 0));
            }
            ac->Stop();
            if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        }
        if (r) r->Release();
        if (ac) ac->Release();
        if (g_inVoice) Sleep(1000);
    }
}

// ------------------------------------------------------------------ the service thread
static void Session(int gen, int want) {
    Link rt{"rooms", g_appRt, g_st.error}, v{"voice", g_appVo, nullptr};
    std::unique_ptr<vo::VoiceClient> vc;
    std::unique_ptr<vo::LocalVoice> mic;
    std::vector<Subscription> vsubs;
    std::string code;
    { std::lock_guard<std::mutex> l(g_mx); code = g_code; }
    double nextStat = 0;

    auto stopVoice = [&] {
        g_inVoice = false;
        { std::lock_guard<std::mutex> l(g_audioMx); g_local = nullptr; g_remote.clear(); }
        vsubs.clear();
        mic.reset();
        vc.reset();
        v.Drop();
    };
    auto current = [&] { std::lock_guard<std::mutex> l(g_mx); return g_gen == gen; };

    if (want == 1 && RegionOf(code).empty()) code.clear();
    if (want == 2 && RegionOf(code).empty()) {
        SetErr(g_st.error, Explain((int)mm::ErrorCode::InvalidRegion));
        while (current()) Sleep(20);
        return;
    }
    while (current()) {
        // ---- rooms
        if (!rt.c) {
            if (Now() >= rt.retryAt) rt.Connect(code.empty() ? "" : RegionOf(code));
        } else if (!rt.in && !rt.join) {
            if (rt.Pump()) {
                if (code.empty()) {
                    int r = RegionIndex(A(rt.c->GetBestRegion()));
                    if (r < 0) { code = NewCode(0); rt.Drop(); continue; }   // unknown region: use "us"
                    code = NewCode(r);
                }
                { std::lock_guard<std::mutex> l(g_mx); g_code = code; }
                rt.subs.push_back(rt.c->SubscribeEvent<std::span<const uint8_t>>((uint8_t)1, [](uint8_t, int, std::span<const uint8_t> d) {
                    { std::lock_guard<std::mutex> l(g_mx); g_st.received++; }
                    if (g_onData) g_onData(d.data(), (int)d.size());
                }));
                if (want == 1) {
                    mm::CreateRoomOptions o;
                    o.MaxPlayers = 2;
                    o.IsVisible = false;
                    rt.join.emplace(rt.c->JoinOrCreateRoom(U(code), std::move(o)));
                } else rt.join.emplace(rt.c->JoinRoom(U(code)));
                rt.since = Now();
            }
        } else {
            rt.c->Service();
            if (rt.join) {
                if (rt.Joined()) LOG("photon rooms: in room %s", code.c_str());
                else if (rt.join && Now() - rt.since > 15) rt.Fail(1, "room request timed out");
            } else if (!rt.c->IsInRoom()) rt.Fail(1, "lost the room");
        }
        if (rt.in) {
            std::deque<Out> q;
            { std::lock_guard<std::mutex> l(g_mx); q.swap(g_out); g_st.sent += (long)q.size(); }
            for (Out& m : q) {
                mm::EventOptions o;
                o.Reliable = m.rel;
                rt.c->SendEvent((uint8_t)1, std::span<const uint8_t>(m.d), o);
            }
            if (!q.empty()) rt.c->SendOutgoingCommands();
        }
        // ---- voice: follows the room
        if (!g_appVo.empty()) {
            if (!rt.in) { if (v.c && Now() - rt.retryAt > 10) stopVoice(); if (v.c) v.c->Service(); }
            else if (!v.c) { if (Now() >= v.retryAt) v.Connect(RegionOf(code)); }
            else if (!v.in && !v.join) {
                if (v.Pump()) {
                    vc = std::make_unique<vo::VoiceClient>(*v.c);
                    vsubs.push_back(vc->OnRemoteVoiceAdded.Subscribe([](const std::shared_ptr<vo::RemoteVoice>& r) {
                        LOG("voice: friend's microphone arrived (%d Hz, %d ch)", r->GetInfo().SamplingRate, r->GetInfo().Channels);
                        std::lock_guard<std::mutex> l(g_audioMx);
                        g_remote.push_back(r);
                    }));
                    vsubs.push_back(vc->OnRemoteVoiceRemoved.Subscribe([](const std::shared_ptr<vo::RemoteVoice>& r) {
                        LOG("voice: friend's microphone gone");
                        std::lock_guard<std::mutex> l(g_audioMx);
                        std::erase(g_remote, r);
                    }));
                    mm::CreateRoomOptions o;
                    o.MaxPlayers = 2;
                    o.IsVisible = false;
                    v.join.emplace(v.c->JoinOrCreateRoom(U(code), std::move(o)));
                    v.since = Now();
                }
            } else {
                v.c->Service();
                if (vc) vc->Service();
                if (v.join) {
                    if (v.Joined()) {
                        vo::LocalVoiceOptions o;
                        o.VoiceDetection = true;
                        mic = vc->CreateLocalVoice(o);
                        if (mic) { mic->SetTransmitEnabled(!g_muted); std::lock_guard<std::mutex> l(g_audioMx); g_local = mic.get(); }
                        g_inVoice = true;
                        LOG("photon voice: in room %s", code.c_str());
                    } else if (v.join && Now() - v.since > 15) v.Fail(1, "room request timed out");
                } else if (!v.c->IsInRoom()) { LOG("photon voice: lost the room"); stopVoice(); v.retryAt = Now() + 3; }
                if (mic && mic->GetTransmitEnabled() == g_muted.load()) mic->SetTransmitEnabled(!g_muted);
            }
            if (!v.c && vc) stopVoice();   // a failed join dropped the client
        }
        if (Now() >= nextStat) {
            nextStat = Now() + 0.1;
            int players = 0, rtt = 0;
            if (rt.in) {
                if (auto room = rt.c->GetCurrentRoom()) players = (int)room->GetPlayers().size();
                rtt = rt.c->GetStats().RoundTripTimeMs;
            }
            g_friend = players > 1;
            std::lock_guard<std::mutex> l(g_mx);
            if (g_gen == gen) {
                g_st.state = !rt.in ? 1 : players > 1 ? 3 : 2;
                g_st.rtt = rtt;
                g_st.voice = g_appVo.empty() ? 0 : v.in ? 2 : 1;
                g_st.talking = mic && !g_muted && mic->IsTransmitting();
            }
        }
        Sleep(4);
    }
    g_friend = false;
    stopVoice();
    rt.Drop();
}

static DWORD WINAPI ServiceThread(LPVOID) {
    for (;;) {
        int gen, want;
        { std::lock_guard<std::mutex> l(g_mx); gen = g_gen; want = g_want; }
        if (!want) { Sleep(20); continue; }
        try { Session(gen, want); }
        catch (const std::exception& e) { LOG("photon: %s", e.what()); Sleep(1000); }
    }
}

// ------------------------------------------------------------------ the C interface
static int __cdecl Start(const char* rt, const char* voice, void (*log)(const char*, ...), void (*onData)(const void*, int)) {
    static int once;
    g_log = log;
    g_onData = onData;
    if (once++) return 1;
    g_appRt = rt ? rt : "";
    g_appVo = voice ? voice : "";
    if (g_appRt.empty()) return 0;
    CreateThread(nullptr, 0, ServiceThread, nullptr, 0, nullptr);
    if (!g_appVo.empty()) {
        CreateThread(nullptr, 0, MicThread, nullptr, 0, nullptr);
        CreateThread(nullptr, 0, SpeakerThread, nullptr, 0, nullptr);
    }
    return 1;
}
static void Reset(int want, const char* code, const char* name) {
    std::lock_guard<std::mutex> l(g_mx);
    g_want = want;
    g_gen++;
    g_code = code ? code : "";
    if (name) g_name = name;
    g_out.clear();
    int muted = g_st.muted;
    ZeroMemory(&g_st, sizeof(g_st));
    g_st.muted = muted;
    g_st.state = want ? 1 : 0;
}
static void __cdecl Open(int host, const char* code, const char* name) { Reset(host ? 1 : 2, code, name); }
static void __cdecl Leave() { Reset(0, nullptr, nullptr); }
static void __cdecl Send(const void* d, int n, int reliable) {
    std::lock_guard<std::mutex> l(g_mx);
    if (g_st.state != 3 || g_out.size() > 300) return;
    g_out.push_back({std::vector<uint8_t>((const uint8_t*)d, (const uint8_t*)d + n), reliable != 0});
}
static void __cdecl SetMuted(int m) {
    if ((m != 0) != g_muted && g_friend) g_blip = 6000;
    g_muted = m != 0; std::lock_guard<std::mutex> l(g_mx); g_st.muted = m != 0;
}
static void __cdecl SetGains(float l, float r) { g_gain[0] = l; g_gain[1] = r; }
static void __cdecl Status(PhStatus* o) {
    std::lock_guard<std::mutex> l(g_mx);
    *o = g_st;
    lstrcpynA(o->code, g_code.c_str(), sizeof(o->code));
    o->hearing = g_heard && GetTickCount() - (DWORD)g_heard < 400;
}
extern "C" __declspec(dllexport) const PhApi* __cdecl PhGetApi(int version) {
    static const PhApi api = {Start, Open, Leave, Send, SetMuted, SetGains, Status};
    return version == PH_API_VERSION ? &api : nullptr;
}
