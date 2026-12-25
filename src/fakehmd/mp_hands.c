// Lone Echo multiplayer: what the players do with their hands.
//
// GRABS. The player's body simulation (player-nav instance +0x938) keeps a component reference to what each hand holds
// at +0xf80 + hand * 0x30. Everything of that actor belongs to the player who holds it: fakehmd.c sends its place to
// the other game (both ways) and does not take the other game's.
//
// PLUGS (batteries, cables, tools in holders). Class CR14SocketPlugCS: instances of 0x4d0 bytes, +0x80 = reference to
// the socket it is in. Plug in: RVA 0x655c50 (system, index, &socket, mode 2), take out: 0x659550 (system, index, mode 2).
// Each game watches its own plugs; a change is told to the other one, which does the same until it is so. The host also
// repeats the whole state, so a game that missed something catches up.
//
// CUTTING. A panel is a grid of cells that burn down to 0; what one game burns is burnt in the other too, so the same
// pieces come off (see below).
//
// CUTTER BEAM. Cutter instance (0x410 bytes) +0x294 bit 2 = firing, +0x298 start, +0x2a4 direction, +0xe0 where it hits.

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mp_net.h"
#include "mp_bots.h"
#include "mp_names.h"
#include "mp_story.h"
#include "mp_hands.h"

#define RVA_VT_NAV 0xc25fc0
#define RVA_VT_PLUG 0xc3f6b8
#define RVA_VT_SOCKET 0xbfa3d0
#define RVA_VT_CUTTABLE 0xbf80c8
#define RVA_VT_CUTTER 0xc249e0
#define RVA_VT_OUTPUT 0xc34930
#define RVA_VT_POWER 0xbf6d50
#define RVA_VT_RINGS 0xbf8b68
#define RVA_VT_BUTTON 0xc2f690   // CR14ButtonInteractCS: +0xf8 (u16) how many, +0x100 -> 0x190 bytes each: +0xf0 where, +0x134 half its size
                                 // (all 0 = switched off), +0xe0 state (4 = a finger is in it)
#define RVA_REF_SYSTEM 0x698c50
#define RVA_REF_INDEX 0x5006c0
#define RVA_REF_VALID 0x35c110
#define RVA_REF_MAKE 0x65e780
#define RVA_LINK 0x655c50
#define RVA_UNLINK 0x659550
#define RVA_BURN 0x5b1c00
#define RVA_PUSH_BURN 0x8dedd0
#define RVA_KILL 0x50fd90

static const BYTE kBurnPro[18] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x89, 0x50, 0x10, 0x57, 0x48, 0x81, 0xec, 0x80, 0, 0, 0};
static const BYTE kLinkPro[8] = {0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41};
static const BYTE kUnlinkPro[8] = {0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41};

typedef void(__fastcall* Burn_t)(BYTE*, UINT, UINT, float, const float*);
static Burn_t g_burnT;
static BYTE* g_exe;
static void (*g_log)(const char*, ...);
static CRITICAL_SECTION g_cs;
#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)
#define FN(type, rva) ((type)(g_exe + (rva)))

static double Tick(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}

// ------------------------------------------------------------------ a small list of things that must arrive, in order
#define HANDS_MAGIC 0x544D454C   // 'LEMT'
enum { T_ITEMS = 1, T_ACK, T_STATE, T_PLUGS, T_VALUES };
enum { I_PLUG = 1, I_BURN };
#pragma pack(push, 1)
typedef struct { UINT magic; BYTE type, host; UINT session; } Hdr;
typedef struct { BYTE kind; UINT a, b; float v[4]; } Item;
#define PER_PKT 36
typedef struct { Hdr h; UINT first, oldest; BYTE n; Item i[PER_PKT]; } ItemsPkt;
typedef struct { Hdr h; UINT to, got; } AckPkt;
typedef struct { Hdr h; UINT held[2]; BYTE beam; float from[3], hit[3]; } StatePkt;
#define PLUGS_PKT 120
typedef struct { Hdr h; UINT round; BYTE n; struct { UINT plug, socket; } p[PLUGS_PKT]; } PlugsPkt;
#define VALUES_PKT 120
typedef struct { Hdr h; BYTE n; struct { UINT id; float v; } p[VALUES_PKT]; } ValuesPkt;
#pragma pack(pop)
#define RING 4096
static Item g_out[RING];
static UINT g_outN, g_acked;          // numbers of the newest item and the newest one the other side has
static Item g_in[RING];
static UINT g_inN, g_inDone, g_inSession;
static UINT g_session;
static int g_isHost, g_connected;
static struct { StatePkt s; double t; } g_rem;

static void Head(Hdr* h, int type) { h->magic = HANDS_MAGIC; h->type = (BYTE)type; h->host = (BYTE)g_isHost; h->session = g_session; }
static void Add(const Item* i) {      // g_cs held
    if (!g_connected) return;
    g_out[g_outN % RING] = *i;
    g_outN++;
    if (g_outN - g_acked > RING - 1) g_acked = g_outN - (RING - 1);
}

// ------------------------------------------------------------------ systems of the loaded levels
#define MAX_SYS 200
typedef struct { BYTE* cs[MAX_SYS]; double since[MAX_SYS]; int n; } SysList;
static SysList g_outputs, g_rings, g_powers, g_buttons;
static SysList g_plugs, g_sockets, g_cuttables, g_cutters, g_misc;   // misc: levers and the like, for tests
static const UINT kMisc[] = {0xc3db28, 0xc39278, 0xc45a88, 0xbf8e18, 0xbf8b68, 0xc36ac8, 0xbf6d50, 1, 1, 0xc411e8, 0xc285b0};
static const int kMiscAt[] = {0, 0, 0, 0x38, 0x68, 0, 0, 0, 0, 0, 0};
static const char* kMiscName[] = {"turn", "pull", "slider", "induction", "rings", "junction", "power", "fury", "syncgrab", "static", "touch"};
static BYTE *g_nav, *g_tools;
void Desk_GameTick(unsigned char* nav, unsigned char* tools);     // desk.c
static void Note(SysList* l, BYTE* cs, double now, const SysList* old) {
    if (l->n >= MAX_SYS) return;
    double t = now;
    for (int i = 0; i < old->n; i++) if (old->cs[i] == cs) t = old->since[i];
    l->cs[l->n] = cs;
    l->since[l->n++] = t;
}
static void FindSystems(BYTE* game, double now) {
    static SysList o[4];
    o[0] = g_plugs; o[1] = g_sockets; o[2] = g_cuttables; o[3] = g_cutters;
    g_outputs.n = g_rings.n = g_powers.n = g_buttons.n = 0;
    g_plugs.n = g_sockets.n = g_cuttables.n = g_cutters.n = g_misc.n = 0;
    g_nav = g_tools = NULL;
    __try {
        UINT64 n = *(UINT64*)(game + 0x658);
        for (UINT64 k = 0; k < n && k < 64; k++) {
            BYTE* level = *(BYTE**)(*(BYTE**)(game + 0x630) + k * 16 + 8);
            if (!level) continue;
            UINT64 m = *(UINT64*)(level + 0x510);
            for (UINT64 i = 0; i < m && i < 400; i++) {
                BYTE* cs = *(BYTE**)(*(BYTE**)(level + 0x4e8) + i * 16 + 8);
                if (!cs) continue;
                BYTE* vt = *(BYTE**)cs;
                if (vt == g_exe + RVA_VT_RINGS) Note(&g_rings, cs, now, &o[3]);
                if (vt == g_exe + RVA_VT_BUTTON) Note(&g_buttons, cs, now, &o[3]);
                if (vt == g_exe + 0xc315b8) g_tools = cs;
                if (vt == g_exe + RVA_VT_POWER) Note(&g_powers, cs, now, &o[3]);
                if (vt == g_exe + RVA_VT_NAV) g_nav = cs;
                else if (vt == g_exe + RVA_VT_OUTPUT) Note(&g_outputs, cs, now, &o[3]);
                else if (vt == g_exe + RVA_VT_PLUG) Note(&g_plugs, cs, now, &o[0]);
                else if (vt == g_exe + RVA_VT_SOCKET) Note(&g_sockets, cs, now, &o[1]);
                else if (vt == g_exe + RVA_VT_CUTTABLE) Note(&g_cuttables, cs, now, &o[2]);
                else if (vt == g_exe + RVA_VT_CUTTER) Note(&g_cutters, cs, now, &o[3]);
                else for (int q = 0; q < 11; q++) if (vt == g_exe + kMisc[q]) Note(&g_misc, cs, now, &o[3]);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_plugs.n = g_sockets.n = g_cuttables.n = g_cutters.n = 0; g_nav = NULL; }
}
// Name of a component: level + actor + component. at = 0 for normal systems, 0x68 for those with a second base class.
static UINT Name(BYTE* cs, UINT idx, int at, UINT* actorId) {
    __try {
        UINT cnt = *(unsigned short*)(cs + 0xe2 + at);
        UINT e = *(unsigned short*)(*(BYTE**)(cs + 0xb8 + at) + (idx & 0xffff) * 4);
        if (e >= cnt) return 0;
        BYTE* h = *(BYTE**)(cs + 0xf0 + at) + e * 16;
        UINT a = *(unsigned short*)h;
        if (a == 0xffff) return 0;
        BYTE* level = *(BYTE**)(cs + 0x80);
        UINT64 lv = *(UINT64*)(level + 0xd8), actor = (*(UINT64**)(*(BYTE**)(level + 0x448) + 0x80))[a];
        if (actorId) *actorId = Names_ActorHash(lv, actor);
        return Names_Hash(lv, actor, *(UINT64*)(h + 8));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static UINT Count(BYTE* cs, int at) { __try { return *(unsigned short*)(cs + 0xe2 + at); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }
static int Lookup(const SysList* l, UINT id, int at, BYTE** cs, UINT* idx) {
    for (int s = 0; s < l->n; s++)
        for (UINT i = 0, n = Count(l->cs[s], at); i < n; i++)
            if (Name(l->cs[s], i, at, NULL) == id) { *cs = l->cs[s]; *idx = i; return 1; }
    return 0;
}
// what a component reference points at
static UINT RefName(void* ref, UINT* actorId) {
    __try {
        if (!FN(int(__fastcall*)(void*), RVA_REF_VALID)(ref)) return 0;
        BYTE* cs = FN(BYTE*(__fastcall*)(void*), RVA_REF_SYSTEM)(ref);
        UINT i = 0;
        FN(void*(__fastcall*)(void*, UINT*), RVA_REF_INDEX)(ref, &i);
        return cs ? Name(cs, i, 0, actorId) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// ------------------------------------------------------------------ grabs
static volatile int g_holds[2];
int Hands_Holds(int hand) { return g_holds[hand]; }
static volatile UINT g_held[2];       // actors in our hands now
static struct { UINT actor; double until; } g_mine[8];   // ... and just let go
#define LET_GO 1.5                    // s: where a thrown thing goes is still ours to tell
static void ReadGrabs(double now) {
    UINT h[2] = {0, 0};
    __try {
        if (g_nav) {
            UINT e = *(unsigned short*)(*(BYTE**)(g_nav + 0xb8));
            BYTE* sim = e == 0xffff ? NULL : *(BYTE**)(*(BYTE**)(g_nav + 0xe8) + e * 0x988 + 0x938);
            for (int k = 0; k < 2 && sim; k++) {
                BYTE ref[0x30];
                memcpy(ref, sim + 0xf80 + k * 0x30, 0x30);
                int is = 0;
                if (RefName(ref, &h[k]) && h[k]) {
                    BYTE* vt = *(BYTE**)FN(BYTE*(__fastcall*)(void*), RVA_REF_SYSTEM)(ref);
                    is = vt == g_exe + 0xc411e8 || vt == g_exe + 0xc37818 ? 1 : 2;       // static art / level geometry
                }
                g_holds[k] = is;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    EnterCriticalSection(&g_cs);
    for (int k = 0; k < 2; k++) {
        if (h[k] != g_held[k]) LOG("hands: %s hand %s %08X", k ? "right" : "left", h[k] ? "holds" : "let go of", h[k] ? h[k] : g_held[k]);
        g_held[k] = h[k];
        if (!h[k]) continue;
        int at = -1;
        for (int i = 0; i < 8; i++) if (g_mine[i].actor == h[k]) at = i;
        for (int i = 0; i < 8 && at < 0; i++) if (g_mine[i].until < now) at = i;
        if (at < 0) at = 0;
        g_mine[at].actor = h[k];
        g_mine[at].until = now + LET_GO;
    }
    LeaveCriticalSection(&g_cs);
}
// Does the actor belong to the other player / to us right now? The host wins if both hold it.
static int TheyHold(UINT actor, double now) { return now - g_rem.t < 1 && (g_rem.s.held[0] == actor || g_rem.s.held[1] == actor); }
int Hands_Mine(unsigned actor) {
    if (!actor) return 0;
    double now = Tick();
    for (int i = 0; i < 8; i++)
        if (g_mine[i].actor == actor && g_mine[i].until > now) {
            int holding = g_held[0] == actor || g_held[1] == actor;
            return !TheyHold(actor, now) || (g_isHost && holding);
        }
    return 0;
}
int Hands_List(unsigned* out, int max) {
    int n = 0;
    double now = Tick();
    for (int i = 0; i < 8 && n < max; i++) if (g_mine[i].actor && g_mine[i].until > now && Hands_Mine(g_mine[i].actor)) out[n++] = g_mine[i].actor;
    return n;
}

// ------------------------------------------------------------------ plugs
#define MAX_PLUGS 1024
typedef struct { UINT plug, socket, want; int hasWant; double wantT, tryT, changed, diffT; } Plug;
static Plug g_plug[MAX_PLUGS];
static int g_plugN;
static Plug* FindPlug(UINT id, int add) {
    for (int i = 0; i < g_plugN; i++) if (g_plug[i].plug == id) return &g_plug[i];
    if (!add || g_plugN >= MAX_PLUGS) return NULL;
    memset(&g_plug[g_plugN], 0, sizeof(Plug));
    g_plug[g_plugN].plug = id;
    return &g_plug[g_plugN++];
}
static void SetPlug(BYTE* cs, UINT idx, Plug* p, double now) {      // one step towards what the other game has
    if (now - p->tryT < 0.4) return;
    p->tryT = now;
    __try {
        if (p->socket) {
            FN(int(__fastcall*)(BYTE*, UINT, int), RVA_UNLINK)(cs, idx, 2);
            LOG("hands: plug %08X taken out like in the other game", p->plug);
            return;
        }
        BYTE* sc; UINT si;
        if (!Lookup(&g_sockets, p->want, 0, &sc, &si)) return;
        for (int i = 0; i < g_plugN; i++) if (g_plug[i].socket == p->want) return;      // still taken: that plug comes out first
        __declspec(align(16)) BYTE ref[0x40];
        memset(ref, 0, sizeof(ref));
        FN(void*(__fastcall*)(void*, BYTE*, UINT), RVA_REF_MAKE)(ref, sc, si);
        int ok = FN(int(__fastcall*)(BYTE*, UINT, void*, int), RVA_LINK)(cs, idx, ref, 2);
        LOG("hands: plug %08X into %08X like in the other game%s", p->plug, p->want, ok ? "" : " - refused");
    } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("hands: plug %08X faulted", p->plug); p->hasWant = 0; }
}
static void Plugs(double now, int together) {
    EnterCriticalSection(&g_cs);
    for (int s = 0; s < g_plugs.n; s++) {
        BYTE* cs = g_plugs.cs[s];
        int settled = now - g_plugs.since[s] > 4;      // a level that has just come in is still putting its plugs in place
        for (UINT i = 0, n = Count(cs, 0); i < n; i++) {
            UINT id = Name(cs, i, 0, NULL), sock = 0;
            if (!id) continue;
            __try {
                UINT e = *(unsigned short*)(*(BYTE**)(cs + 0xb8) + i * 4);
                BYTE ref[0x30];
                memcpy(ref, *(BYTE**)(cs + 0xe8) + e * 0x4d0 + 0x80, 0x30);
                sock = RefName(ref, NULL);
            } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
            Plug* p = FindPlug(id, 1);
            if (!p) continue;
            if (sock != p->socket) {
                int ours = settled && !(p->hasWant && (sock == p->want || !sock));
                if (ours && together) {
                    Item it = {I_PLUG, id, sock};
                    Add(&it);
                    LOG("hands: plug %08X %s %08X", id, sock ? "went into" : "came out of", sock ? sock : p->socket);
                    p->hasWant = 0;
                }
                p->socket = sock;
                p->changed = now;
            }
            if (p->hasWant && together) {
                if (p->want == p->socket || now - p->wantT > 10) p->hasWant = 0;
                else if (settled) SetPlug(cs, i, p, now);
            }
        }
    }
    LeaveCriticalSection(&g_cs);
}

// ------------------------------------------------------------------ cutting
// A cuttable panel (0x2b8 bytes) is a grid: cells of 40 bytes at +0x120 (count +0x148, width +0x1d0, first corner
// +0x1c8, cells per metre +0x1e4), cell +8 = the piece it belongs to, +0xc = how much is left to burn. At 0 it is cut
// through; the panel comes apart along those cells. Pieces: 0x44 bytes at +0xb0 (+4 turn, +0x14 place in the level).
typedef struct { UINT id; int n; float* left; double t; } Panel;
static Panel g_panel[128];
static long g_burnsOut, g_burnsIn;
typedef void(__fastcall* Push_t)(void*, const void*);
static void __fastcall Hook_Burn(BYTE* cs, UINT idx, UINT piece, float amount, const float* pos) {
    if (g_connected) {
        UINT id = Name(cs, idx, 0x68, NULL);
        EnterCriticalSection(&g_cs);
        for (int k = 0; k < 128; k++) if (g_panel[k].id == id) g_panel[k].t = Tick();
        LeaveCriticalSection(&g_cs);
    }
    g_burnT(cs, idx, piece, amount, pos);
}
static BYTE* PanelAt(BYTE* cs, UINT idx) { return *(BYTE**)(cs + 0x150) + *(unsigned short*)(*(BYTE**)(cs + 0x120) + idx * 4) * 0x2b8; }
static int Cells(BYTE* inst) { UINT64 n = *(UINT64*)(inst + 0x148); return n > 0 && n <= 20000 && *(BYTE**)(inst + 0x120) ? (int)n : 0; }
static Panel* FindPanel(UINT id, int n) {          // g_cs held
    int at = -1;
    for (int k = 0; k < 128; k++) if (g_panel[k].id == id) at = k;
    if (at >= 0 && g_panel[at].n == n) return &g_panel[at];
    if (at < 0) for (int k = 0; k < 128 && at < 0; k++) if (!g_panel[k].id) at = k;
    if (at < 0) return NULL;
    free(g_panel[at].left);
    memset(&g_panel[at], 0, sizeof(Panel));
    g_panel[at].left = (float*)malloc(n * 4);
    if (!g_panel[at].left) return NULL;
    g_panel[at].id = id; g_panel[at].n = n;
    for (int i = 0; i < n; i++) g_panel[at].left[i] = -1;       // -1 = not looked at yet
    return &g_panel[at];
}
static void Panels(double now, int together) {     // what was burnt here since the last look?
    EnterCriticalSection(&g_cs);
    if (!g_cuttables.n) for (int k = 0; k < 128; k++) if (g_panel[k].id) { free(g_panel[k].left); memset(&g_panel[k], 0, sizeof(Panel)); }
    for (int s = 0; s < g_cuttables.n; s++)
        for (UINT i = 0, m = Count(g_cuttables.cs[s], 0x68); i < m; i++) {
            UINT id = Name(g_cuttables.cs[s], i, 0x68, NULL);
            if (!id) continue;
            __try {
                BYTE* inst = PanelAt(g_cuttables.cs[s], i);
                int n = Cells(inst);
                Panel* p = n ? FindPanel(id, n) : NULL;
                if (!p || (p->left[0] >= 0 && now - p->t > 3 && (now * 2 - (int)(now * 2)) > 0.1)) continue;   // idle ones: now and then
                BYTE* c = *(BYTE**)(inst + 0x120);
                for (int k = 0; k < n; k++, c += 40) {
                    float v = *(float*)(c + 0xc), was = p->left[k];
                    p->left[k] = v;
                    if (was < 0 || v >= was || !together) continue;
                    if (was - v < 0.02f && v > 0) { p->left[k] = was; continue; }       // tell it when it adds up
                    Item it = {I_BURN, id, (UINT)k, {v}};
                    Add(&it);
                    g_burnsOut++;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    LeaveCriticalSection(&g_cs);
}
static void DoBurn(const Item* it) {               // the other game burnt this cell down to it->v[0]: so do we
    BYTE* cs; UINT idx;
    if (!Lookup(&g_cuttables, it->a, 0x68, &cs, &idx)) return;
    __try {
        BYTE* inst = PanelAt(cs, idx);
        int n = Cells(inst), w = *(int*)(inst + 0x1d0);
        if ((int)it->b >= n || w <= 0) return;
        BYTE* c = *(BYTE**)(inst + 0x120) + it->b * 40;
        float left = *(float*)(c + 0xc), burn = left - it->v[0];
        UINT piece = *(UINT*)(c + 8);
        EnterCriticalSection(&g_cs);
        Panel* p = FindPanel(it->a, n);
        if (p && (p->left[it->b] < 0 || p->left[it->b] > it->v[0])) p->left[it->b] = max(it->v[0], 0);
        LeaveCriticalSection(&g_cs);
        if (burn <= 0 || piece >= *(UINT64*)(inst + 0xa0)) return;
        BYTE* pc = *(BYTE**)(inst + 0xb0) + piece * 0x44;
        float *q = (float*)(pc + 4), *o = (float*)(pc + 0x14), sc = *(float*)(inst + 0x1e4);
        float v[3] = {*(float*)(inst + 0x1c8) + (it->b % w + 0.5f) / sc, *(float*)(inst + 0x1cc) + (it->b / w + 0.5f) / sc, 0}, t[3];
        t[0] = 2 * (q[1] * v[2] - q[2] * v[1]); t[1] = 2 * (q[2] * v[0] - q[0] * v[2]); t[2] = 2 * (q[0] * v[1] - q[1] * v[0]);
        struct { UINT idx, piece; float burn, pos[3]; } r;
        r.idx = idx; r.piece = piece; r.burn = it->v[0] <= 0 ? burn + 0.001f : burn;
        r.pos[0] = v[0] + q[3] * t[0] + q[1] * t[2] - q[2] * t[1] + o[0];
        r.pos[1] = v[1] + q[3] * t[1] + q[2] * t[0] - q[0] * t[2] + o[1];
        r.pos[2] = v[2] + q[3] * t[2] + q[0] * t[1] - q[1] * t[0] + o[2];
        FN(Push_t, RVA_PUSH_BURN)(cs + 0x560, &r);      // the list 0x5b1c00 puts it into
        g_burnsIn++;
    } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("hands: cut faulted"); }
}

// ------------------------------------------------------------------ buttons, for the pointing finger (desk.c)
static BYTE* g_own[8];
static int g_ownN;
void Hands_OwnButtons(const float hand[3]) {
    EnterCriticalSection(&g_cs);
    g_ownN = 0;
    __try {
        for (int k = 0; k < g_buttons.n; k++) {
            int n = *(unsigned short*)(g_buttons.cs[k] + 0xf8);
            BYTE* a = *(BYTE**)(g_buttons.cs[k] + 0x100);
            for (int i = 0; a && i < n && i < 2000 && g_ownN < 8; i++, a += 0x190) {
                const float* p = (float*)(a + 0xf0);
                float x = p[0] - hand[0], y = p[1] - hand[1], z = p[2] - hand[2];
                if (x * x + y * y + z * z < 0.3f * 0.3f) g_own[g_ownN++] = a;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_ownN = 0; }
    LeaveCriticalSection(&g_cs);
}
int Hands_ToolButton(const float hand[3], float at[3], float turn[4]) {
    float best = 0.25f * 0.25f;
    int state = -1;
    EnterCriticalSection(&g_cs);
    __try {
        for (int k = 0; k < g_buttons.n; k++) {
            int n = *(unsigned short*)(g_buttons.cs[k] + 0xf8);
            BYTE* a = *(BYTE**)(g_buttons.cs[k] + 0x100);
            for (int i = 0; a && i < n && i < 2000; i++, a += 0x190) {
                const float* p = (float*)(a + 0xf0);
                if (fabsf(*(float*)(a + 0x134) - 0.027f) > 0.003f) continue;       // the other one on the arm is 4.5 cm
                float x = p[0] - hand[0], y = p[1] - hand[1], z = p[2] - hand[2], d = x * x + y * y + z * z;
                if (d < best) { best = d; memcpy(at, p, 12); memcpy(turn, a + 0x124, 16); state = *(int*)(a + 0xe0); }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { state = -1; }
    LeaveCriticalSection(&g_cs);
    return state;
}
int Hands_NearButton(const float eye[3], const float dir[3], float wide, float out[3], int* id) {
    float best = 1e9f;
    int found = 0;
    EnterCriticalSection(&g_cs);
    __try {
        for (int k = 0; k < g_buttons.n; k++) {
            BYTE* cs = g_buttons.cs[k];
            int n = *(unsigned short*)(cs + 0xf8);
            BYTE* a = *(BYTE**)(cs + 0x100);
            for (int i = 0; a && i < n && i < 2000; i++, a += 0x190) {
                const float *p = (float*)(a + 0xf0), *h = (float*)(a + 0x134);
                float big = max(h[0], max(h[1], h[2])), v[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
                if (!(big > 0.004f) || big > 0.4f) continue;
                float along = v[0] * dir[0] + v[1] * dir[1] + v[2] * dir[2];
                if (!(along > 0.14f) || along > 1.3f) continue;
                float off2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - along * along, off = off2 > 0 ? sqrtf(off2) : 0;
                if (off > big + 0.02f + along * wide) continue;
                int own = 0;
                for (int q = 0; q < g_ownN; q++) own |= g_own[q] == a;
                if (own) continue;
                float score = off / (big + 0.03f) + along * 0.4f;
                if (score < best) { best = score; memcpy(out, p, 12); *id = (int)(((ULONG_PTR)a >> 2) & 0x7fffffff); found = 1; }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = 0; }
    LeaveCriticalSection(&g_cs);
    return found;
}

// ------------------------------------------------------------------ the cutter's beam, for the other player's eyes
static struct { int on; float from[3], hit[3]; } g_beam;
static double g_beamTest;
static float g_beamDir[3];
static void ReadBeam(void) {
    int on = 0;
    float f[3], h[3], s[3];
    __try {
        for (int k = 0; k < g_cutters.n && !on; k++) {
            BYTE* cs = g_cutters.cs[k];
            BYTE* map = *(BYTE**)(cs + 0x160);
            if (!map || !*(BYTE**)(map + 8)) continue;
            UINT e = *(unsigned short*)(*(BYTE**)(map + 8));
            if (e == 0xffff) continue;
            BYTE* i = *(BYTE**)(cs + 0x170) + e * 0x410;
            if (!(*(UINT*)(i + 0x294) & 4)) continue;
            on = 1;
            memcpy(f, i + 0x298, 12);
            if (*(int*)(i + 0xec) != 1) memcpy(h, i + 0xe0, 12);
            else for (int c = 0; c < 3; c++) h[c] = f[c] + ((float*)(i + 0x2a4))[c];
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { on = 0; }
    if (on) { Mp_WorldShift(s); for (int c = 0; c < 3; c++) { g_beam.from[c] = f[c] - s[c]; g_beam.hit[c] = h[c] - s[c]; } }
    if (Tick() < g_beamTest) {                          // tests: from the right hand, 1.5 m to where it was told
        on = 1;
        Mp_HandAt(0, 1, f);
        Mp_WorldShift(s);
        for (int c = 0; c < 3; c++) { g_beam.from[c] = f[c] - s[c]; g_beam.hit[c] = f[c] - s[c] + g_beamDir[c]; }
    }
    if (on != g_beam.on) LOG("hands: cutter %s", on ? "on" : "off");
    g_beam.on = on;
}
int Hands_Beam(float from[3], float hit[3]) {   // the other player's, with our world shift
    float s[3];
    if (!g_connected || Tick() - g_rem.t > 0.5 || !g_rem.s.beam) return 0;
    Mp_WorldShift(s);
    for (int c = 0; c < 3; c++) { from[c] = g_rem.s.from[c] + s[c]; hit[c] = g_rem.s.hit[c] + s[c]; }
    return 1;
}

// ------------------------------------------------------------------ dials, sliders, levers: one number each
// Class CR14InteractOutputCS holds one float per control (0..1, instances of 4 bytes); the controls write it, the scripts
// read it. The alien ring dials (CR14HoloRingsInteractCS, 0x218 bytes) also have an angle per ring: +0x60 + ring * 0x58,
// their number at +0x170. The host's numbers count, except while the other player's hand is at the control.
#define MAX_VALUES 1024
typedef struct { UINT id; float last, got; double changed, gotT, seen; } Value;
static Value g_val[MAX_VALUES];
static int g_valN;
static Value* FindValue(UINT id, int add) {
    for (int i = 0; i < g_valN; i++) if (g_val[i].id == id) return &g_val[i];
    if (!add || g_valN >= MAX_VALUES) return NULL;
    memset(&g_val[g_valN], 0, sizeof(Value));
    g_val[g_valN].id = id;
    return &g_val[g_valN++];
}
static int HandNear(UINT actor) {
    float w[3], h[3];
    if (!actor) return 0;
    if (Hands_Mine(actor)) return 1;
    int i = Names_ActorIndex(actor);
    if (i < 0 || !Mp_WorldPos(i, w)) return 0;
    for (int k = 0; k < 2; k++) {
        Mp_HandAt(0, k, h);
        float d = 0;
        for (int c = 0; c < 3; c++) d += (h[c] - w[c]) * (h[c] - w[c]);
        if (d < 1.0f) return 1;
    }
    return 0;
}
static void OneValue(UINT id, UINT actor, float* at, double now, int together, ValuesPkt* out, int angle) {
    Value* v = FindValue(id, 1);
    if (!v) return;
    __try {
        float cur = *at;
        if (now - v->seen > 2) { v->last = cur; v->changed = 0; }             // new here
        v->seen = now;
        float d = cur - v->last;
        if (angle) d -= 6.2831853f * floorf(d / 6.2831853f + 0.5f);
        float least = max(0.002f, fabsf(cur) * 0.002f);
        if (!(fabsf(cur) < 1e9f)) return;
        int moved = fabsf(d) > least;
        int theirs = now - v->gotT < (g_isHost ? 0.4 : 3.0);
        if (theirs && !(moved && HandNear(actor))) {                          // the other game says what it is
            float e = v->got - cur;
            if (angle) e -= 6.2831853f * floorf(e / 6.2831853f + 0.5f);
            if (together && fabsf(e) > least) *at = v->got;
            v->last = v->got;
            return;
        }
        if (moved) { v->last = cur; if (g_isHost || HandNear(actor)) { v->changed = now; v->gotT = 0; } }
        if (now - v->changed < 0.4 && out->n < VALUES_PKT) { out->p[out->n].id = id; out->p[out->n++].v = cur; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void Values(double now, int together) {
    static ValuesPkt p;
    static double next;
    static UINT roll;
    memset(&p, 0, sizeof(p));
    EnterCriticalSection(&g_cs);
    for (int s = 0; s < g_outputs.n; s++)
        for (UINT i = 0, n = Count(g_outputs.cs[s], 0); i < n; i++) {
            BYTE* cs = g_outputs.cs[s];
            UINT a = 0, id = Name(cs, i, 0, &a);
            if (id) __try { OneValue(id, a, *(float**)(cs + 0xe8) + *(unsigned short*)(*(BYTE**)(cs + 0xb8) + i * 4), now, together, &p, 0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    for (int s = 0; s < g_rings.n; s++)
        for (UINT i = 0, n = Count(g_rings.cs[s], 0x68); i < n; i++) {
            BYTE* cs = g_rings.cs[s];
            UINT a = 0, id = Name(cs, i, 0x68, &a);
            if (id) __try {
                BYTE* r = *(BYTE**)(cs + 0x150) + *(unsigned short*)(*(BYTE**)(cs + 0x120) + i * 4) * 0x218;
                for (UINT k = 0, m = *(UINT*)(r + 0x170); k < m && k < 3; k++) OneValue(id + k + 1, a, (float*)(r + 0x60 + k * 0x58), now, together, &p, 1);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    // batteries and generators (0x58 bytes, +0xc = how much is in there): the host's
    for (int s = 0; s < g_powers.n; s++)
        for (UINT i = 0, n = Count(g_powers.cs[s], 0); i < n; i++) {
            BYTE* cs = g_powers.cs[s];
            UINT id = Name(cs, i, 0, NULL);
            if (id) __try { OneValue(id, 0, (float*)(*(BYTE**)(cs + 0xe8) + *(unsigned short*)(*(BYTE**)(cs + 0xb8) + i * 4) * 0x58 + 0xc), now, together, &p, 0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    int send = now > next && g_connected && together;
    if (send && g_isHost)                              // slowly, all of them
        for (int k = 0; k < 6 && g_valN && p.n < VALUES_PKT; k++) {
            Value* v = &g_val[roll++ % g_valN];
            if (now - v->seen < 1 && now - v->gotT > 1) { p.p[p.n].id = v->id; p.p[p.n++].v = v->last; }
        }
    LeaveCriticalSection(&g_cs);
    if (!send || !p.n) return;
    next = now + 0.05;
    Head(&p.h, T_VALUES);
    Mp_SendRaw(&p, (int)(offsetof(ValuesPkt, p) + p.n * 8));
}

// ------------------------------------------------------------------ tests
static volatile LONG g_die, g_plugTest;
static UINT g_testPlug, g_testSocket;
static volatile LONG g_burnTest, g_giveTest, g_trace;
static UINT g_traceActor;
static volatile LONG g_goto;
static float g_gotoAt[3];
static float g_burnAt[3], g_burnAmount;
void Hands_Test(const char* s) {
    int who;
    unsigned tr;
    if (sscanf(s, "beam %f %f %f", &g_beamDir[0], &g_beamDir[1], &g_beamDir[2]) == 3) { g_beamTest = Tick() + 20; return; }
    if (sscanf(s, "goto %f %f %f", &g_gotoAt[0], &g_gotoAt[1], &g_gotoAt[2]) == 3) { g_goto = 400; return; }
    if (sscanf(s, "trace %x %d", &tr, &who) == 2) { g_traceActor = tr; g_trace = who; return; }
    if (!strncmp(s, "die", 3)) g_die = 1;
    else if (sscanf(s, "give %x %d", &g_testPlug, &who) == 2) g_giveTest = who + 1;   // actor into our (0) / their (1) right hand
    else if (sscanf(s, "plug %x %x", &g_testPlug, &g_testSocket) == 2) g_plugTest = 1;
    else if (sscanf(s, "burn %x %u %f %f %f %f", &g_testPlug, &g_testSocket, &g_burnAt[0], &g_burnAt[1], &g_burnAt[2], &g_burnAmount) == 6) g_burnTest = 1;
}
void Hands_Dump(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    EnterCriticalSection(&g_cs);
    fprintf(f, "held %08X %08X  theirs %08X %08X  sent %u acked %u got %u  burns out %ld in %ld  systems: nav %d plugs %d sockets %d cuttables %d cutters %d\n", g_held[0], g_held[1],
            g_rem.s.held[0], g_rem.s.held[1], g_outN, g_acked, g_inN, g_burnsOut, g_burnsIn, g_nav != NULL, g_plugs.n, g_sockets.n, g_cuttables.n, g_cutters.n);
    for (int s = 0; s < g_plugs.n; s++)
        for (UINT i = 0, n = Count(g_plugs.cs[s], 0); i < n; i++) {
            UINT a = 0, id = Name(g_plugs.cs[s], i, 0, &a);
            Plug* p = id ? FindPlug(id, 0) : NULL;
            int t = Names_ActorIndex(a);
            float w[3] = {0};
            if (t >= 0) Mp_WorldPos(t, w);
            if (p) fprintf(f, "%splug %08X socket %08X actor %08X at %.2f %.2f %.2f\n", t >= 0 && Names_HasBody(t) ? "" : "nobody ", id, p->socket, a, w[0], w[1], w[2]);
        }
    for (int s = 0; s < g_sockets.n; s++)
        for (UINT i = 0, n = Count(g_sockets.cs[s], 0); i < n; i++) {
            UINT a = 0, id = Name(g_sockets.cs[s], i, 0, &a);
            int t = Names_ActorIndex(a);
            float w[3] = {0};
            if (t >= 0) Mp_WorldPos(t, w);
            if (id) fprintf(f, "socket %08X actor %08X at %.2f %.2f %.2f\n", id, a, w[0], w[1], w[2]);
        }
    for (int i = 0; i < g_valN; i++) if (Tick() - g_val[i].seen < 1) fprintf(f, "value %08X %.4f\n", g_val[i].id, g_val[i].last);
    for (int s = 0; s < g_misc.n; s++) {
        BYTE* cs = g_misc.cs[s];
        int kind = 0;
        while (kind < 10 && *(BYTE**)cs != g_exe + kMisc[kind]) kind++;
        for (UINT i = 0, n = Count(cs, kMiscAt[kind]); i < n; i++) {
            UINT a = 0, id = Name(cs, i, kMiscAt[kind], &a);
            int idx[24], m = Names_OfActor(a, idx, 24);
            float w[3] = {0};
            if (!id) continue;
            if (m) Mp_WorldPos(idx[0], w);
            fprintf(f, "%s %08X actor %08X at %.2f %.2f %.2f parts", kMiscName[kind], id, a, w[0], w[1], w[2]);
            for (int k = 0; k < m; k++) fprintf(f, " %08X%s", Names_Id(idx[k]), Names_HasBody(idx[k]) ? "b" : "");
            fprintf(f, "\n");
        }
    }
    for (int s = 0; s < g_cuttables.n; s++)
        for (UINT i = 0, n = Count(g_cuttables.cs[s], 0x68); i < n; i++) {
            UINT a = 0, id = Name(g_cuttables.cs[s], i, 0x68, &a);
            int t = Names_ActorIndex(a);
            float w[3] = {0};
            if (t >= 0) Mp_WorldPos(t, w);
            if (id) fprintf(f, "cuttable %08X actor %08X at %.2f %.2f %.2f\n", id, a, w[0], w[1], w[2]);
        }
    LeaveCriticalSection(&g_cs);
    fclose(f);
}

// ------------------------------------------------------------------ game thread, once per frame
void Hands_Tick(unsigned char* game, int together) {
    static double nextSys, nextPlugs;
    double now = Tick();
    if (!g_burnT) return;
    if (now > nextSys || !MpStory_StoryLoaded()) { nextSys = now + 0.25; EnterCriticalSection(&g_cs); FindSystems(game, now); LeaveCriticalSection(&g_cs); }
    if (!MpStory_StoryLoaded()) return;
    Desk_GameTick(g_nav, g_tools);
    Bots_Tick();
    ReadGrabs(now);
    ReadBeam();
    Panels(now, together);
    for (int k = 0; k < 200; k++) {                    // what the other player did
        Item it;
        int have = 0;
        EnterCriticalSection(&g_cs);
        if (g_inDone < g_inN) { it = g_in[g_inDone++ % RING]; have = 1; }
        if (have && it.kind == I_PLUG && together) {
            Plug* p = FindPlug(it.a, 0);
            if (p) { p->want = it.b; p->hasWant = 1; p->wantT = now; p->tryT = 0; p->changed = now; }
            LOG("hands: the other player's plug %08X %s %08X%s", it.a, it.b ? "into" : "out", it.b, p ? "" : " - not here");
        }
        LeaveCriticalSection(&g_cs);
        if (!have) break;
        if (it.kind == I_BURN && together) DoBurn(&it);
    }
    if (now > nextPlugs) { nextPlugs = now + 0.1; Plugs(now, together); }
    Values(now, together);
    if (InterlockedExchange(&g_die, 0) && g_nav) {
        LOG("hands: test: this player dies");
        __try { FN(void(__fastcall*)(BYTE*, UINT, UINT, UINT, UINT64), RVA_KILL)(g_nav, 0, 0, 0, *(UINT64*)(*(BYTE**)(g_nav + 0x80) + 0xd8)); } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("hands: die faulted"); }
    }
    if (g_goto > 0 && g_nav) {                         // fly there, walls stop us
        InterlockedDecrement(&g_goto);
        __try {
            float* p = (float*)(*(BYTE**)(g_nav + 0xe8) + *(unsigned short*)(*(BYTE**)(g_nav + 0xb8)) * 0x988 + 0x420), d[3], s[3], len = 0;
            Mp_WorldShift(s);
            for (int c = 0; c < 3; c++) { d[c] = g_gotoAt[c] + s[c] - p[c]; len += d[c] * d[c]; }
            len = sqrtf(len);
            if (len < 0.03f) g_goto = 0;
            for (int c = 0; c < 3; c++) p[c] += len > 0.4f ? d[c] * 0.4f / len : d[c];
        } __except (EXCEPTION_EXECUTE_HANDLER) { g_goto = 0; }
    }
    if (g_trace > 0) {
        InterlockedDecrement(&g_trace);
        int i = Names_ActorIndex(g_traceActor);
        float l[7] = {0}, w[3] = {0};
        BYTE* b = i >= 0 ? Names_Body(i) : NULL;
        if (i >= 0) { Mp_LocalPos(i, l); Mp_WorldPos(i, w); }
        __try {
            if (b) LOG("hands: trace %08X local %.3f %.3f %.3f world %.3f %.3f %.3f mid %.3f %.3f %.3f v %.3f %.3f %.3f next %.3f %.3f %.3f", g_traceActor, l[4], l[5], l[6], w[0], w[1], w[2],
                       ((float*)(b + 0x938))[0], ((float*)(b + 0x938))[1], ((float*)(b + 0x938))[2], ((float*)(b + 0x950))[0], ((float*)(b + 0x950))[1], ((float*)(b + 0x950))[2], *(float*)(b + 0x95c), *(float*)(b + 0x960), *(float*)(b + 0x964));
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    int give = InterlockedExchange(&g_giveTest, 0);
    if (give) {
        float p[3], q[4] = {0, 0, 0, 1}, v[3] = {0, 0, 0};
        int idx[64], n = Names_OfActor(g_testPlug, idx, 64), r = 0;
        Mp_HandAt(give - 1, 1, p);
        for (int i = 0; i < n && !r; i++) if (Names_HasBody(idx[i])) r = Names_MoveBody(idx[i], p, q, v);
        LOG("hands: test: %08X (%d parts) to hand at %.2f %.2f %.2f: %d", g_testPlug, n, p[0], p[1], p[2], r);
    }
    if (InterlockedExchange(&g_burnTest, 0)) {
        BYTE* cs; UINT i;
        if (Lookup(&g_cuttables, g_testPlug, 0x68, &cs, &i)) {      // "burn panel firstcell cells 0 0 left": without telling, like the real tool
            __try {
                BYTE* c = *(BYTE**)(PanelAt(cs, i) + 0x120) + g_testSocket * 40;
                for (int k = 0; k < (int)g_burnAt[0]; k++, c += 40) {
                    Item it = {I_BURN, g_testPlug, g_testSocket + k, {g_burnAmount}};
                    float keep;
                    Panel* p = FindPanel(g_testPlug, Cells(PanelAt(cs, i)));
                    keep = p ? p->left[g_testSocket + k] : 0;
                    DoBurn(&it);
                    if (p) { p->left[g_testSocket + k] = keep; p->t = now; }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    if (InterlockedExchange(&g_plugTest, 0)) {         // as if our player did it: no want, so it counts as ours
        BYTE *cs, *sc; UINT i, si;
        __declspec(align(16)) BYTE ref[0x40] = {0};
        __try {
            if (Lookup(&g_plugs, g_testPlug, 0, &cs, &i)) {
                if (!g_testSocket) FN(int(__fastcall*)(BYTE*, UINT, int), RVA_UNLINK)(cs, i, 2);
                else if (Lookup(&g_sockets, g_testSocket, 0, &sc, &si)) { FN(void*(__fastcall*)(void*, BYTE*, UINT), RVA_REF_MAKE)(ref, sc, si); FN(int(__fastcall*)(BYTE*, UINT, void*, int), RVA_LINK)(cs, i, ref, 2); }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("hands: test plug faulted"); }
    }
}

// ------------------------------------------------------------------ once per picture
void Hands_Frame(int host, int connected) {
    static double nextItems, nextState, nextPlugs, lastConn;
    static UINT cursor;
    double now = Tick();
    if (!g_burnT) return;
    EnterCriticalSection(&g_cs);
    g_isHost = host;
    if (connected) lastConn = now;
    int was = g_connected;
    g_connected = connected || now - lastConn < 5;
    if (was && !g_connected) { g_acked = g_outN; g_rem.t = 0; for (int i = 0; i < g_plugN; i++) g_plug[i].hasWant = 0; }
    LeaveCriticalSection(&g_cs);
    if (!g_connected) return;
    if (now > nextItems && g_acked != g_outN) {
        ItemsPkt p;
        memset(&p, 0, sizeof(p));
        Head(&p.h, T_ITEMS);
        EnterCriticalSection(&g_cs);
        p.first = p.oldest = g_acked + 1;
        for (UINT i = g_acked; i < g_outN && p.n < PER_PKT; i++) p.i[p.n++] = g_out[i % RING];
        LeaveCriticalSection(&g_cs);
        nextItems = now + 0.05;
        Mp_SendRaw(&p, (int)(offsetof(ItemsPkt, i) + p.n * sizeof(Item)));
    }
    if (now > nextState) {
        StatePkt s;
        memset(&s, 0, sizeof(s));
        Head(&s.h, T_STATE);
        s.held[0] = g_held[0]; s.held[1] = g_held[1];
        s.beam = (BYTE)g_beam.on;
        memcpy(s.from, g_beam.from, 12);
        memcpy(s.hit, g_beam.hit, 12);
        nextState = now + (g_beam.on ? 0.05 : 0.1);
        Mp_SendRaw(&s, sizeof(s));
    }
    if (host && now > nextPlugs) {                     // slowly, all of them
        PlugsPkt p;
        memset(&p, 0, sizeof(p));
        Head(&p.h, T_PLUGS);
        EnterCriticalSection(&g_cs);
        for (int k = 0; k < g_plugN && p.n < PLUGS_PKT; k++) {
            Plug* q = &g_plug[cursor++ % g_plugN];
            if (now - q->changed < 2) continue;
            p.p[p.n].plug = q->plug;
            p.p[p.n++].socket = q->socket;
        }
        LeaveCriticalSection(&g_cs);
        nextPlugs = now + 1;
        if (p.n) Mp_SendRaw(&p, (int)(offsetof(PlugsPkt, p) + p.n * 8));
    }
}

// ------------------------------------------------------------------ network thread
void Hands_Packet(const void* d, int n) {
    const Hdr* h = (const Hdr*)d;
    if (!g_burnT || n < (int)sizeof(Hdr) || h->magic != HANDS_MAGIC || h->host == (BYTE)g_isHost) return;
    double now = Tick();
    AckPkt a;
    int ack = 0;
    EnterCriticalSection(&g_cs);
    if (h->type == T_ITEMS && n >= (int)offsetof(ItemsPkt, i)) {
        const ItemsPkt* p = (const ItemsPkt*)d;
        if (p->n <= PER_PKT && n == (int)(offsetof(ItemsPkt, i) + p->n * sizeof(Item)) && p->first) {
            if (h->session != g_inSession) { g_inSession = h->session; g_inN = g_inDone = p->first - 1; }
            if (p->oldest > g_inN + 1) g_inN = g_inDone = p->oldest - 1;
            for (int i = 0; i < p->n; i++)
                if (p->first + i == g_inN + 1 && g_inN - g_inDone < RING) g_in[g_inN++ % RING] = p->i[i];
            Head(&a.h, T_ACK);
            a.to = h->session;
            a.got = g_inN;
            ack = 1;
        }
    } else if (h->type == T_ACK && n == sizeof(AckPkt)) {
        const AckPkt* p = (const AckPkt*)d;
        if (p->to == g_session && p->got <= g_outN && p->got > g_acked) g_acked = p->got;
    } else if (h->type == T_STATE && n == sizeof(StatePkt)) {
        g_rem.s = *(const StatePkt*)d;
        g_rem.t = now;
    } else if (h->type == T_VALUES && n >= (int)offsetof(ValuesPkt, p)) {
        const ValuesPkt* p = (const ValuesPkt*)d;
        if (p->n <= VALUES_PKT && n == (int)(offsetof(ValuesPkt, p) + p->n * 8))
            for (int i = 0; i < p->n; i++) {
                Value* v = FindValue(p->p[i].id, 0);
                if (v && p->p[i].v == p->p[i].v && now - v->changed > (g_isHost ? 0.2 : 1.0)) { v->got = p->p[i].v; v->gotT = now; }
            }
    } else if (h->type == T_PLUGS && !g_isHost && n >= (int)offsetof(PlugsPkt, p)) {
        const PlugsPkt* p = (const PlugsPkt*)d;
        if (p->n <= PLUGS_PKT && n == (int)(offsetof(PlugsPkt, p) + p->n * 8))
            for (int i = 0; i < p->n; i++) {
                Plug* q = FindPlug(p->p[i].plug, 0);
                if (!q || q->hasWant) continue;
                if (q->socket == p->p[i].socket || now - q->changed < 4) { q->diffT = 0; continue; }
                if (!q->diffT) q->diffT = now;                 // different for a while: like the host
                else if (now - q->diffT > 4) { q->want = p->p[i].socket; q->hasWant = 1; q->wantT = now; q->tryT = 0; q->diffT = 0; }
            }
    }
    LeaveCriticalSection(&g_cs);
    if (ack) Mp_SendRaw(&a, sizeof(a));
}

void* MpEvents_Detour(unsigned char* target, const unsigned char* expect, int n, void* hook);
int Hands_Install(void (*logfn)(const char*, ...)) {
    g_log = logfn;
    g_exe = (BYTE*)GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_cs);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    g_session = (UINT)q.LowPart ^ (GetCurrentProcessId() << 15) | 1;
    if (memcmp(g_exe + RVA_LINK, kLinkPro, 8) || memcmp(g_exe + RVA_UNLINK, kUnlinkPro, 8)) { LOG("hands: another version of the game - off"); return 0; }
    g_burnT = (Burn_t)MpEvents_Detour(g_exe + RVA_BURN, kBurnPro, sizeof(kBurnPro), (void*)Hook_Burn);
    LOG("hands: hooks %s", g_burnT ? "ok" : "FAILED");
    return g_burnT != NULL;
}
