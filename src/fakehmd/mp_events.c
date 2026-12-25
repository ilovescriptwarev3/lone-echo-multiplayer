// Lone Echo multiplayer: script event sync ("the host pressed a button -> the client's game
// presses it too").
//
// The engine talks to the compiled level scripts (one native DLL per level/actor script, named
// by a 16-hex-digit hash) through messages: SendMessage (RVA 0x2d5410) builds a 0x38-byte message
// {key, sender actor, sender component, ..., level hash, payload, ...} - only hashes, no
// pointers - and each script-message bus (vtable RVA 0xb8f870) later hands it to the subscribers
// of the channel whose key matches (Deliver, RVA 0x158f80), from the bus dispatcher (RVA 0xab600)
// on the game thread.
//
// Both players, both directions:
// Sending: a message the engine itself raised (no script DLL on the call stack - a holo-button
// press, a lever, a trigger volume) is tagged at send time and forwarded when it is delivered.
// Messages that scripts send are not forwarded: the other game's scripts regenerate them.
// Receiving: forwarded messages are delivered from inside the dispatcher of every script bus that
// has a channel for the key, so the scripts run the same reaction (door opens, dialogue...).
// Echoes: a message is not sent back within 10 s of receiving it, and not replayed within 10 s of
// raising it ourselves.
// Verified 2026-12-21 on the M-205 door console with a Frida prototype (tools/fr_inject.py).

#include <windows.h>
#include <string.h>
#include "mp_net.h"
#include "mp_menu.h"
#include "mp_story.h"
#include "mp_expr.h"
int Mp_LevelSettled(unsigned long long level);      // fakehmd.c: not only just loaded (then both games raise the same things)

#define RVA_SEND 0x2d5410
#define RVA_DELIVER 0x158f80
#define RVA_DISPATCH 0xab600
#define RVA_BUS_VTBL 0xb8f870
#define RVA_BUS_TAG 0x9f940

static const BYTE kSendPro[16] = {0x48, 0x8b, 0xc4, 0x55, 0x41, 0x54, 0x41, 0x55,
                                  0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0x68, 0xa1};
static const BYTE kDeliverPro[15] = {0x4c, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54,
                                     0x24, 0x10, 0x53, 0x56, 0x57, 0x41, 0x54};
static const BYTE kDispatchPro[15] = {0x40, 0x57, 0x41, 0x57, 0x48, 0x83, 0xec, 0x28,
                                      0x48, 0x8b, 0xf9, 0x48, 0x83, 0xc1, 0x08};

typedef UINT64(__fastcall* Send_t)(void*, UINT64, UINT64, UINT64, UINT64, UINT64);
typedef INT64(__fastcall* Deliver_t)(void*, UINT64, void*);
typedef void(__fastcall* Dispatch_t)(void*, UINT64, UINT64, UINT64);
static Send_t g_sendT;
static Deliver_t g_deliverT;
static Dispatch_t g_dispatchT;

static void (*g_log)(const char*, ...);
static int (*g_allowed)(void);   // same levels as the other player?
static int (*g_shared)(unsigned long long level);   // or at least this one
static BYTE* g_exe;
static CRITICAL_SECTION g_tagLock;

// ------------------------------------------------------------------ detours
static void* MakeDetour(BYTE* target, const BYTE* expect, int n, void* hook) {
    if (memcmp(target, expect, n) != 0) return NULL;
    BYTE* tr = (BYTE*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) return NULL;
    memcpy(tr, target, n);                       // the prologue is position-independent
    BYTE jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};
    *(UINT64*)(jmp + 6) = (UINT64)(target + n);
    memcpy(tr + n, jmp, 14);
    DWORD old;
    if (!VirtualProtect(target, n, PAGE_EXECUTE_READWRITE, &old)) return NULL;
    *(UINT64*)(jmp + 6) = (UINT64)hook;
    memcpy(target, jmp, 14);
    for (int i = 14; i < n; i++) target[i] = 0x90;
    VirtualProtect(target, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, n);
    return tr;
}

void* MpEvents_Detour(unsigned char* target, const unsigned char* expect, int n, void* hook) { return MakeDetour(target, expect, n, hook); }

// ------------------------------------------------------------------ helpers
static int IsScriptBus(const void* bus) {
    __try {
        return *(BYTE* const*)bus == g_exe + RVA_BUS_VTBL && *(BYTE* const*)((const BYTE*)bus + 0x170) == g_exe + RVA_BUS_TAG;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Script DLLs are named like "f4a679d87ba89dd9.dll". Cache by module base.
static HMODULE g_modCache[1024];      // by address; the game has 561 scripts
static char g_modIsScript[1024];
static int IsScriptAddress(void* pc) {
    HMODULE m = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)pc, &m) || !m)
        return 0;
    unsigned slot = (unsigned)(((UINT64)m >> 16) * 2654435761u >> 22) & 1023;
    if (g_modCache[slot] == m) return g_modIsScript[slot];
    char path[MAX_PATH];
    int script = 0;
    if (GetModuleFileNameA(m, path, sizeof(path))) {
        const char* b = strrchr(path, '\\');
        b = b ? b + 1 : path;
        if (strlen(b) == 20 && _stricmp(b + 16, ".dll") == 0) {
            script = 1;
            for (int i = 0; i < 16; i++) {
                char c = b[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) script = 0;
            }
        }
    }
    g_modIsScript[slot] = (char)script;
    g_modCache[slot] = m;
    return script;
}

// ------------------------------------------------------------------ sending
#define SEEN_N 256
#define TAGS 256
typedef struct { UINT64 key, payload; DWORD tick; } Tag;
static Tag g_tags[TAGS];
static int g_tagPos;
static struct { UINT64 key, payload, level; DWORD tick; } g_sent[SEEN_N];
static int g_sentPos;
static long g_forwarded;
int g_logAll;      // tests
// Some engine messages repeat on a timer (a heartbeat every 0.5 s); those are not player actions
// and the client raises them itself. A key forwarded 8+ times, spread over at least 4 s of a 10 s
// window, is muted until it has been quiet for 20 s. Short bursts (several pods reacting at once) are still forwarded.
// Counted per sender and payload: one busy tool must not mute every button of the same kind.
typedef struct { UINT64 key; DWORD start, last; int count, muted; } Rate;
static Rate g_rate[128];
static int Periodic(const UINT64* m, DWORD now) {
    UINT64 key = m[0] ^ m[1] * 3 ^ m[2] * 5 ^ m[5] * 7;
    int free = 0;
    for (int i = 0; i < 128; i++) {
        if (g_rate[i].key == key) {
            DWORD quiet = now - g_rate[i].last;
            g_rate[i].last = now;
            if (g_rate[i].muted) { if (quiet < 20000) return 1; g_rate[i].muted = 0; g_rate[i].start = now; g_rate[i].count = 0; }
            if (now - g_rate[i].start > 10000) { g_rate[i].start = now; g_rate[i].count = 0; }
            if (++g_rate[i].count >= 8 && now - g_rate[i].start >= 4000) {
                g_rate[i].muted = 1;
                if (g_log) g_log("events: %016llX repeats on its own - not forwarded for now", m[0]);
                return 1;
            }
            return 0;
        }
        if (now - g_rate[i].last > now - g_rate[free].last) free = i;      // the oldest makes room
    }
    g_rate[free].key = key; g_rate[free].start = g_rate[free].last = now; g_rate[free].count = 1; g_rate[free].muted = 0;
    return 0;
}

typedef struct { UINT64 key, payload, level; DWORD tick; } Seen;
static Seen g_recv[SEEN_N];   // recently received from the other player
static int g_recvPos;
static int Recently(const Seen* list, const UINT64* m, DWORD now, DWORD ms) {
    for (int i = 0; i < SEEN_N; i++)
        if (list[i].key == m[0] && list[i].payload == m[5] && list[i].level == m[4] && now - list[i].tick < ms) return 1;
    return 0;
}

// While the client is asked for an answer its button presses wait a moment: if one turns out to be an answer button
// it is dropped (the host decides), otherwise it is sent.
static struct { UINT64 m[7]; DWORD tick; } g_wait[16];
static int g_waitN;
static void Forward(const UINT64* m, DWORD now) {
    if (Mp_IsHost()) { MpStory_HostEvent(m, 0); return; }
    if (MpStory_ChoiceOpen()) {
        EnterCriticalSection(&g_tagLock);
        int k = g_waitN < 16 ? g_waitN++ : -1;
        if (k >= 0) { memcpy(g_wait[k].m, m, 56); g_wait[k].tick = now; }
        LeaveCriticalSection(&g_tagLock);
        if (k >= 0) return;
    }
    Mp_SendEvent(m);
}
static void SendWaiting(DWORD now) {
    EnterCriticalSection(&g_tagLock);
    int w = 0;
    for (int i = 0; i < g_waitN; i++)
        if (now - g_wait[i].tick > 350) Mp_SendEvent(g_wait[i].m);
        else g_wait[w++] = g_wait[i];
    g_waitN = w;
    LeaveCriticalSection(&g_tagLock);
}
void MpEvents_DropHeld(void) {
    EnterCriticalSection(&g_tagLock);
    g_waitN = 0;
    LeaveCriticalSection(&g_tagLock);
}

// Messages are hashes of names ("delegate_OnEnter"). Not all of them concern the other player:
// what each game works out for itself (plugs and cuts are synced as such, see mp_hands.c; objectives follow the scripts;
// a player's own death, thrusters, ...),
static const UINT64 kNever[] = {
    0xA4C5B1E4DA7B2D3Dull, /* CanLink */ 0xA4C5B1E4C56B2D35ull, /* CanSync */
    0x8E12A80D9392666Dull, /* CannotLink */ 0x8E12A80D8C826665ull, /* CannotSync */
    0xA36D9C55474DA68Cull, /* OnLinked */ 0x988765B44182CC10ull, /* OnLinkChanged */
    0xC61C5C08425C3A52ull, /* OnUnlinked */ 0x6D9AB92438063CE4ull, /* OnSeperated */
    0xA14D86D2CE27A025ull, /* BecameActive */ 0xAF6C9D4C4543B78Dull, /* Complete */
    0x504F81BBA48047C5ull, /* CompleteFirstTime */ 0x769BA7DAF44364E3ull, /* CompleteWhileActive */
    0x8AB8B14645D8CD87ull, /* CompleteWhileActiveFirstTime */ 0x3AB3C6D6E6B0E989ull, /* Uncomplete */
    0xA8709281630C5D76ull, /* UIObjectivesChanged */ 0x07BB42FA7DC0FFC8ull, /* Teleported */
    0xF13EA67BA9302D10ull, /* HuskSpawned */ 0x271F6680354363B2ull, /* Killed */
    0xA36D82594B49AC9Cull, /* OnReboot */ 
     
    0x3B8A126A9DE1BA0Eull, /* event_global_allow_death */ 0xC68389853122F6D2ull, /* event_player_recentered */
};
// ... and what only the host's player may cause: where he goes decides which area is loaded, what power there is, ...
static const UINT64 kHostOnly[] = {
    0xA4C4BFE5C5662C38ull, /* BoostOn */ 0xAE6C9F4F5D49A58Eull, /* BoostOff */
    0xA4C9BEEFD8662624ull, /* OnEnter */ 0x271F62873C576FA2ull, /* OnExit */
    0x2007C500B7F17160ull, /* OnPowerChanged */ 0x271F62873F5A6ABAull, /* OnFull */
    0xA4C9BEEFDB62372Full, /* OnEmpty */ 0xDA1C5102585E2953ull, /* OnInactive */
    0xD21144085A562B53ull, /* OnActivate */ 0xA4C8BFFAD9652624ull, /* NoPower */
    0xD7DADC68FF22E99Bull, /* OnVisible */ 0xDF75AE2CCCFABEC1ull, /* OnInvisible */
    0xD7CFDA75E221E68Aull, /* OnContact */ 0xA36D99515947A09Cull, /* OnImpact */
    0xE7E66EE62EC67F88ull, /* OnHit */ 0xA36D83485B47AA86ull, /* OnStrain */
    0xD7DED068E621F290ull, /* OnRespawn */
};
static int Concerns(UINT64 key) {
    for (int i = 0; i < sizeof(kNever) / 8; i++) if (kNever[i] == key) return 0;
    if (!Mp_IsHost()) for (int i = 0; i < sizeof(kHostOnly) / 8; i++) if (kHostOnly[i] == key) return 0;
    return 1;
}

static UINT64 __fastcall Hook_Send(void* world, UINT64 key, UINT64 sender, UINT64 payload, UINT64 a5, UINT64 a6) {
    {
        void* frames[24];
        USHORT n = RtlCaptureStackBackTrace(1, 24, frames, NULL);
        int fromScript = 0;
        for (USHORT i = 0; i < n && !fromScript; i++) fromScript = IsScriptAddress(frames[i]);
        if (!fromScript) {
            EnterCriticalSection(&g_tagLock);
            g_tags[g_tagPos].key = key;
            g_tags[g_tagPos].payload = payload;
            g_tags[g_tagPos].tick = GetTickCount();
            g_tagPos = (g_tagPos + 1) % TAGS;
            LeaveCriticalSection(&g_tagLock);
        }
    }
    return g_sendT(world, key, sender, payload, a5, a6);
}

// ------------------------------------------------------------------ messages from script to script
// "The handle has been pulled", "the puzzle is solved": the other game's scripts normally find that out by themselves.
// When they do not (they joined later, something was in another place), the story would stop there. So the host also
// lists what his scripts send, and what the client's scripts have not sent 1.5 s after it was due is sent for them.
#define SAID_N 2048
typedef struct { UINT64 id; int ours, host, given; DWORD last, swallow, gave; } Said;
static Said g_said[SAID_N];
static struct { UINT64 m[7]; int nth; DWORD due; } g_check[256];
static int g_checkN;
static Said* FindSaid(const UINT64* m) {
    UINT64 id = (m[0] ^ m[1] * 0x9E3779B97F4A7C15ull ^ m[2] * 0xC2B2AE3D27D4EB4Full ^ m[4] * 0x165667B19E3779F9ull ^ m[5] * 0x27D4EB2F165667C5ull) | 1;
    for (unsigned h = (unsigned)(id >> 32) & (SAID_N - 1), n = 0; n < 64; h = (h + 1) & (SAID_N - 1), n++) {
        if (g_said[h].id == id) return &g_said[h];
        if (!g_said[h].id) { g_said[h].id = id; return &g_said[h]; }
    }
    return NULL;
}
void MpEvents_NewStory(void) { memset(g_said, 0, sizeof(g_said)); g_checkN = 0; }
// Game thread. 1 = this message has been given to our scripts already, they must not hear it twice.
static int ScriptSaid(const UINT64* m, DWORD now) {
    if (m[4] == 0x6113BD53BD411194ull || m[4] == 0xAC360E41E4EDE056ull || !MpStory_Shares()) return 0;
    Said* s = FindSaid(m);
    if (!s) return 0;
    if (s->swallow && now - s->swallow < 100) return 1;                  // the same one on another bus
    if (s->last && now - s->last < 100) return 0;
    s->last = now;
    if (Mp_IsHost()) {
        if (Mp_LevelSettled(m[4]) && !Periodic(m, now)) MpStory_HostEvent(m, EV_SCRIPT);
        return 0;
    }
    if (s->given > 0 && now - s->gave < 60000) { s->given--; s->swallow = now; return 1; }
    s->ours++;
    return 0;
}

static INT64 __fastcall Hook_Deliver(void* bus, UINT64 ch, void* msg) {
    if (msg && IsScriptBus(bus)) {
        UINT64 c[7];
        int got = 0;
        __try { memcpy(c, msg, sizeof(c)); got = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (got && Menu_TakesMessage(c)) return 0;   // a click on MULTIPLAYER opens our menu instead
    }
    if (msg && IsScriptBus(bus) && g_allowed) {
        UINT64 m[7];
        int ok = 0;
        __try { memcpy(m, msg, sizeof(m)); ok = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ok && (Mp_IsHost() ? MpStory_StoryLoaded() : g_allowed() || (g_shared && g_shared(m[4])))) {
            DWORD now = GetTickCount();
            int tagged = 0;
            EnterCriticalSection(&g_tagLock);
            for (int i = 0; i < TAGS; i++)
                if (g_tags[i].key == m[0] && g_tags[i].payload == m[5] && now - g_tags[i].tick < 3000) tagged = 1;
            LeaveCriticalSection(&g_tagLock);
            int dup = Recently((const Seen*)g_sent, m, now, 500);     // one broadcast reaches several buses
            if (!tagged && ScriptSaid(m, now)) return 0;
            int echo = Recently(g_recv, m, now, 10000);                // don't bounce it back
            int nobody = m[1] == ~0ull && m[2] == ~0ull && m[5] == ~0ull;   // the engine's own clock ticks, in every game
            nobody |= !Concerns(m[0]) || !Mp_LevelSettled(m[4]);
            if (g_logAll && !dup) g_log("events: seen %016llX (sender %016llX %016llX, level %016llX, payload %016llX) engine %d kept %d echo %d", m[0], m[1], m[2], m[4], m[5], tagged, nobody, echo);
            if (tagged && !nobody && !dup && !echo && !Periodic(m, now)) {
                g_sent[g_sentPos].key = m[0];
                g_sent[g_sentPos].payload = m[5];
                g_sent[g_sentPos].level = m[4];
                g_sent[g_sentPos].tick = now;
                g_sentPos = (g_sentPos + 1) % SEEN_N;
                Forward(m, now);
                g_forwarded++;
                if (g_log) g_log("events: forwarded %016llX (sender %016llX %016llX, level %016llX, payload %016llX)",
                                 m[0], m[1], m[2], m[4], m[5]);
            }
        }
    }
    return g_deliverT(bus, ch, msg);
}

// ------------------------------------------------------------------ receiving
#define MAX_BUSES 256   // a station level has dozens of script buses; each may run an event only once
typedef struct { UINT64 msg[8]; DWORD tick; void* done[MAX_BUSES]; int nDone; } Pending;
#define MAX_PEND 128
static Pending g_pend[MAX_PEND];
static int g_pendN;
static long g_applied;

static void TakeNew(const UINT64* msg, void* ctx) {
    (void)ctx;
    DWORD now = GetTickCount();
    if (msg[0] == EXPR_EVENT) { MpExpr_Event(msg); return; }
    if (Recently((const Seen*)g_sent, msg, now, 10000)) {   // we already did this ourselves
        if (g_log) g_log("events: %016llX already happened here - not replayed", msg[0]);
        return;
    }
    g_recv[g_recvPos].key = msg[0];
    g_recv[g_recvPos].payload = msg[5];
    g_recv[g_recvPos].level = msg[4];
    g_recv[g_recvPos].tick = now;
    g_recvPos = (g_recvPos + 1) % SEEN_N;
    if (Mp_IsHost()) MpStory_HostEvent(msg, 1);
    if (g_pendN >= MAX_PEND) return;
    Pending* p = &g_pend[g_pendN++];
    memset(p, 0, sizeof(*p));
    memcpy(p->msg, msg, 7 * 8);
    p->tick = GetTickCount();
    if (g_log) g_log("events: received %016llX (level %016llX, payload %016llX)", msg[0], msg[4], msg[5]);
}

static void HostScriptSaid(const UINT64* m) {       // client: the host's scripts sent this, about now in our story
    Said* s = FindSaid(m);
    if (!s || g_checkN >= 256) return;
    memcpy(g_check[g_checkN].m, m, 56);
    g_check[g_checkN].nth = ++s->host;
    g_check[g_checkN++].due = GetTickCount();
}
static void CheckScripts(DWORD now) {
    int w = 0;
    for (int i = 0; i < g_checkN; i++) {
        if (now - g_check[i].due < 1500) { g_check[w++] = g_check[i]; continue; }
        Said* s = FindSaid(g_check[i].m);
        if (!s || s->ours >= g_check[i].nth || (s->gave && now - s->gave < 3000) || g_pendN >= MAX_PEND) continue;
        s->given++;
        s->ours++;
        s->gave = now;
        Pending* p = &g_pend[g_pendN++];
        memset(p, 0, sizeof(*p));
        memcpy(p->msg, g_check[i].m, 56);
        p->tick = now;
        if (g_log) g_log("events: script message %016llX (sender %016llX %016llX, level %016llX) did not come here - given", p->msg[0], p->msg[1], p->msg[2], p->msg[4]);
    }
    g_checkN = w;
}

static INT64 ChannelForKey(void* bus, UINT64 key) {
    __try {
        BYTE* heads = *(BYTE**)((BYTE*)bus + 0x180);
        UINT64 n = *(UINT64*)((BYTE*)bus + 0x188) / 16;
        for (UINT64 c = 0; c < n; c++)
            if (*(UINT64*)(heads + c * 16) == key) return (INT64)c;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

static void __fastcall Hook_Dispatch(void* bus, UINT64 a2, UINT64 a3, UINT64 a4) {
    if (g_deliverT && IsScriptBus(bus)) {
        Mp_TakeEvents(TakeNew, NULL);
        UINT64 due[7];
        for (int k = 0, r; k < 8 && (r = MpStory_NextEvent(due)) != 0; k++) {
            if (r == 2) HostScriptSaid(due);
            else if (due[0] == EXPR_EVENT) MpExpr_Event(due);
            else TakeNew(due, NULL);
        }
        if (g_waitN) SendWaiting(GetTickCount());
        if (g_checkN) CheckScripts(GetTickCount());
        if (g_pendN) {
            DWORD now = GetTickCount();
            int allowed = g_allowed ? g_allowed() : 0;
            for (int i = 0; i < g_pendN; i++) {
                Pending* p = &g_pend[i];
                if (!allowed && !(g_shared && g_shared(p->msg[4]))) continue;
                int seen = 0;
                for (int k = 0; k < p->nDone; k++) seen |= p->done[k] == bus;
                if (seen) continue;
                INT64 ch = ChannelForKey(bus, p->msg[0]);
                if (ch < 0 || p->nDone >= MAX_BUSES) continue;
                p->done[p->nDone++] = bus;
                __declspec(align(16)) UINT64 buf[8];
                memcpy(buf, p->msg, sizeof(buf));
                __try {
                    g_deliverT(bus, (UINT64)ch, buf);
                    g_applied++;
                    if (g_log) g_log("events: replayed %016llX on bus %p channel %lld", p->msg[0], bus, ch);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    if (g_log) g_log("events: replay of %016llX faulted", p->msg[0]);
                }
            }
            int w = 0;   // keep each event ~1 s so every bus gets a chance to run it
            for (int i = 0; i < g_pendN; i++)
                if (now - g_pend[i].tick < 1000) g_pend[w++] = g_pend[i];
            g_pendN = w;
        }
    }
    g_dispatchT(bus, a2, a3, a4);
}

// ------------------------------------------------------------------ install
int MpEvents_Install(void (*logfn)(const char*, ...), int (*allowed)(void), int (*shared)(unsigned long long)) {
    g_log = logfn;
    g_shared = shared;
    g_allowed = allowed;
    g_exe = (BYTE*)GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_tagLock);
    g_sendT = (Send_t)MakeDetour(g_exe + RVA_SEND, kSendPro, sizeof(kSendPro), (void*)Hook_Send);
    g_deliverT = (Deliver_t)MakeDetour(g_exe + RVA_DELIVER, kDeliverPro, sizeof(kDeliverPro), (void*)Hook_Deliver);
    g_dispatchT = (Dispatch_t)MakeDetour(g_exe + RVA_DISPATCH, kDispatchPro, sizeof(kDispatchPro), (void*)Hook_Dispatch);
    if (g_log)
        g_log("events: hooks send %s, deliver %s, dispatch %s", g_sendT ? "ok" : "FAILED",
              g_deliverT ? "ok" : "FAILED", g_dispatchT ? "ok" : "FAILED");
    return g_sendT && g_deliverT && g_dispatchT;
}

long MpEvents_Forwarded(void) { return g_forwarded; }
long MpEvents_Applied(void) { return g_applied; }
