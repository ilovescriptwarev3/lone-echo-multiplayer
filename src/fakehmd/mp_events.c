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

// ------------------------------------------------------------------ helpers
static int IsScriptBus(const void* bus) {
    __try {
        return *(BYTE* const*)bus == g_exe + RVA_BUS_VTBL && *(BYTE* const*)((const BYTE*)bus + 0x170) == g_exe + RVA_BUS_TAG;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Script DLLs are named like "f4a679d87ba89dd9.dll". Cache by module base.
static HMODULE g_modCache[64];
static char g_modIsScript[64];
static int g_modN;
static int IsScriptAddress(void* pc) {
    HMODULE m = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)pc, &m) || !m)
        return 0;
    for (int i = 0; i < g_modN; i++)
        if (g_modCache[i] == m) return g_modIsScript[i];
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
    if (g_modN < 64) { g_modCache[g_modN] = m; g_modIsScript[g_modN] = (char)script; g_modN++; }
    return script;
}

// ------------------------------------------------------------------ sending
typedef struct { UINT64 key, payload; DWORD tick; } Tag;
static Tag g_tags[64];
static int g_tagPos;
static struct { UINT64 key, payload, level; DWORD tick; } g_sent[32];
static int g_sentPos;
static long g_forwarded;
// Some engine messages repeat on a timer (a heartbeat every 0.5 s); those are not player actions
// and the client raises them itself. A key forwarded 8+ times, spread over at least 4 s of a 10 s
// window, is muted. Short bursts (several pods reacting at once) are still forwarded.
typedef struct { UINT64 key; DWORD start; int count, muted; } Rate;
static Rate g_rate[64];
static int Periodic(UINT64 key, DWORD now) {
    int free = -1;
    for (int i = 0; i < 64; i++) {
        if (g_rate[i].key == key) {
            if (g_rate[i].muted) return 1;
            if (now - g_rate[i].start > 10000) { g_rate[i].start = now; g_rate[i].count = 0; }
            if (++g_rate[i].count >= 8 && now - g_rate[i].start >= 4000) {
                g_rate[i].muted = 1;
                if (g_log) g_log("events: %016llX repeats on its own - no longer forwarded", key);
                return 1;
            }
            return 0;
        }
        if (free < 0 && !g_rate[i].key) free = i;
    }
    if (free >= 0) { g_rate[free].key = key; g_rate[free].start = now; g_rate[free].count = 1; }
    return 0;
}

typedef struct { UINT64 key, payload, level; DWORD tick; } Seen;
static Seen g_recv[32];   // recently received from the other player
static int g_recvPos;
static int Recently(const Seen* list, const UINT64* m, DWORD now, DWORD ms) {
    for (int i = 0; i < 32; i++)
        if (list[i].key == m[0] && list[i].payload == m[5] && list[i].level == m[4] && now - list[i].tick < ms) return 1;
    return 0;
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
            g_tagPos = (g_tagPos + 1) % 64;
            LeaveCriticalSection(&g_tagLock);
        }
    }
    return g_sendT(world, key, sender, payload, a5, a6);
}

static INT64 __fastcall Hook_Deliver(void* bus, UINT64 ch, void* msg) {
    if (msg && IsScriptBus(bus)) {
        UINT64 c[7];
        int got = 0;
        __try { memcpy(c, msg, sizeof(c)); got = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (got && Menu_TakesMessage(c)) return 0;   // a click on MULTIPLAYER opens our menu instead
    }
    if (msg && IsScriptBus(bus) && g_allowed && g_allowed()) {
        UINT64 m[7];
        int ok = 0;
        __try { memcpy(m, msg, sizeof(m)); ok = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ok) {
            DWORD now = GetTickCount();
            int tagged = 0;
            EnterCriticalSection(&g_tagLock);
            for (int i = 0; i < 64; i++)
                if (g_tags[i].key == m[0] && g_tags[i].payload == m[5] && now - g_tags[i].tick < 3000) tagged = 1;
            LeaveCriticalSection(&g_tagLock);
            int dup = Recently((const Seen*)g_sent, m, now, 500);     // one broadcast reaches several buses
            int echo = Recently(g_recv, m, now, 10000);                // don't bounce it back
            if (tagged && !dup && !echo && !Periodic(m[0], now)) {
                g_sent[g_sentPos].key = m[0];
                g_sent[g_sentPos].payload = m[5];
                g_sent[g_sentPos].level = m[4];
                g_sent[g_sentPos].tick = now;
                g_sentPos = (g_sentPos + 1) % 32;
                Mp_SendEvent(m);
                g_forwarded++;
                if (g_log) g_log("events: forwarded %016llX (sender %016llX %016llX, level %016llX, payload %016llX)",
                                 m[0], m[1], m[2], m[4], m[5]);
            }
        }
    }
    return g_deliverT(bus, ch, msg);
}

// ------------------------------------------------------------------ receiving
typedef struct { UINT64 msg[8]; DWORD tick; void* done[8]; int nDone; } Pending;
static Pending g_pend[16];
static int g_pendN;
static long g_applied;

static void TakeNew(const UINT64* msg, void* ctx) {
    (void)ctx;
    DWORD now = GetTickCount();
    if (Recently((const Seen*)g_sent, msg, now, 10000)) {   // we already did this ourselves
        if (g_log) g_log("events: %016llX already happened here - not replayed", msg[0]);
        return;
    }
    g_recv[g_recvPos].key = msg[0];
    g_recv[g_recvPos].payload = msg[5];
    g_recv[g_recvPos].level = msg[4];
    g_recv[g_recvPos].tick = now;
    g_recvPos = (g_recvPos + 1) % 32;
    if (g_pendN >= 16) return;
    Pending* p = &g_pend[g_pendN++];
    memset(p, 0, sizeof(*p));
    memcpy(p->msg, msg, 7 * 8);
    p->tick = GetTickCount();
    if (g_log) g_log("events: received %016llX (level %016llX, payload %016llX)", msg[0], msg[4], msg[5]);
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
        if (g_pendN) {
            DWORD now = GetTickCount();
            int allowed = g_allowed ? g_allowed() : 0;
            for (int i = 0; i < g_pendN; i++) {
                Pending* p = &g_pend[i];
                if (!allowed) continue;
                int seen = 0;
                for (int k = 0; k < p->nDone; k++) seen |= p->done[k] == bus;
                if (seen) continue;
                if (p->nDone < 8) p->done[p->nDone++] = bus;
                INT64 ch = ChannelForKey(bus, p->msg[0]);
                if (ch < 0) continue;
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
int MpEvents_Install(void (*logfn)(const char*, ...), int (*allowed)(void)) {
    g_log = logfn;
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
