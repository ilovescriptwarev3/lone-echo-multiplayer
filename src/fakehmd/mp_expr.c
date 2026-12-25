// Lone Echo multiplayer: what scripts ask about the player.
//
// Besides reacting to messages (mp_events.c) scripts ask questions every frame: "is the player using a thruster?", "is he
// holding the battery?", "is he in this room?". For the other player the honest answer is no, and his story stops there.
// Such a question ("expression") is registered by name with RVA 0x386e40 (name hash, function). The function gets
// (context, script, set output, get input): inputs and outputs go by name hash through the two callbacks, so all of them
// can be wrapped the same way. When the host's scripts hear "yes" (1.0) that is told to the client, whose scripts then hear
// yes too, once they are that far (the list of events in mp_story.c). Where the player is and what he looks at is
// answered with the host's yes or no altogether; hands and tools are a yes if either player does it, and also count the
// other way round. The scripts of the player's own body and tools (the global level) are left alone.

#include <windows.h>
#include <string.h>
#include <stdio.h>
#include "mp_net.h"
#include "mp_story.h"
#include "mp_expr.h"
#include "mp_names.h"
#include "mp_hands.h"
float Mp_TheirDistance(unsigned actor);     // fakehmd.c: from the other player's head to an actor, < 0 = no idea

#define RVA_REGISTER 0x386e40
static const BYTE kRegPro[17] = {0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0xd1, 0x4c, 0x8d, 0x44, 0x24, 0x38};
#define GLOBAL_LEVEL 0x6113BD53BD411194ull
#define MENU_LEVEL 0xAC360E41E4EDE056ull

// number, name hash, counts in both directions, name
#define EXPRESSIONS(X) \
    X(0, 0x3E266A424807CAFAull, 1, "R14IsPlayerGrabbingActor") \
    X(1, 0x552A593618EB071Eull, 1, "R14TouchInteractHeld") \
    X(2, 0xAA68335E24E7944Aull, 1, "R14HeldObjectHasTag") \
    X(3, 0x2E5A8550A0596240ull, 1, "R14HackHeldObjectIsPoweredBattery") \
    X(4, 0xE826C4C2D8AAC01Eull, 1, "R14IsAimingCutterAtActor") \
    X(5, 0xF8B4CB689AEEEADCull, 1, "R14IsFiringCutterAtActor") \
    X(6, 0xA9FC10131398A558ull, 1, "R14IsAimingScannerAtActor") \
    X(7, 0x8E61DF64DECB51F8ull, 1, "R14IsFiringScannerAtActor") \
    X(8, 0x39555CACF7623FEAull, 1, "R14IsAimingAtCuttable") \
    X(9, 0x602C57011AAFC6A8ull, 1, "R14IsCutterOn") \
    X(10, 0xF6DB95B66795321Cull, 1, "R14ToolActive") \
    X(11, 0xF2033E581CB6A258ull, 1, "R14ToolActiveArm") \
    X(12, 0x2AD8D992A644FAB4ull, 1, "R14ButtonInteract") \
    X(13, 0x89FF41D2F3081E6Cull, 1, "R14IsActorTargetOfGesture") \
    X(14, 0x0E6DD8646E9FA4EEull, 1, "R14ObjectThrownAtActor") \
    X(15, 0xDF54C6DDA2726B6Aull, 1, "R14ObjectThrownNearActor") \
    X(16, 0xE402C3A977D66668ull, 1, "R14Cutter") \
    X(17, 0x638C2D32743C9988ull, 1, "R14Scanner") \
    X(18, 0xB39AC805FBE90C78ull, 1, "R14ObjectCollidedWithActor") \
    X(19, 0xCA93E591A842C2B0ull, 0, "Input") \
    X(20, 0xEC8B8D6DD95F6B02ull, 0, "R14Player") \
    X(21, 0x8D1EEC2F00468386ull, 0, "R14CameraLookingAtActor") \
    X(22, 0xEA2B443846A50262ull, 0, "R14CameraLookingAtShape") \
    X(23, 0x0EBF91377806FECCull, 0, "ActorLookingAtShape") \
    X(24, 0x21232911892D4850ull, 0, "ActorInVolume") \
    X(25, 0x8F583BEC3C3BBFB0ull, 0, "PointInVolume") \
    X(26, 0x1DE9C8F3A39FAA0Cull, 0, "ActorInEvent") \
    X(27, 0xEB67C6AF983E7FF0ull, 0, "R14IsInFrontOfPlayer") \
    X(28, 0x19C46E2D7ED86A76ull, 0, "R14IsBehindPlayer") \
    X(29, 0x30EDA892A83E30D6ull, 0, "R14IsAbovePlayer") \
    X(30, 0x9FEEB4D04FE5B808ull, 0, "R14IsBelowPlayer") \
    X(31, 0x472A26BB65352BA2ull, 0, "R14IsLeftOfPlayer") \
    X(32, 0xF038EA23A77AFBCEull, 0, "R14IsRightOfPlayer") \
    X(33, 0xAFD166C8F0BBC182ull, 0, "R14InAtmosphere") \
    X(34, 0x6171A0EACF59D92Eull, 0, "R14DialoguePOI") \
    X(35, 0x5A371796C0EB5A8Aull, 0, "R14Objective") \
    X(36, 0x6A3F837D7D886924ull, 0, "R14IsObjectiveActive") \
    X(37, 0x6D0F9147006BBDA6ull, 0, "R14IsObjectiveComplete") \
    X(38, 0x3A8BDEF798FCE6F6ull, 0, "R14PowerIsActive") \
    X(39, 0xA1362529C881422Cull, 0, "R14DistanceToPlayer") \

#define N_EXPR 40
#define PLAYER 0xEC8B8D6DD95F6B02ull         // R14Player
static const struct { UINT64 name; int n; } kPlace[3] = {{0xEDB163FAAC02EC8Aull, 3}, {0xEFB164F2AC02EC8Aull, 4}, {0x20E898182AF6907Full, 3}};   // finalposition, finalrotation, velocity
#define DISTANCE 0xA1362529C881422Cull       // R14DistanceToPlayer

typedef void(__fastcall* Access_t)(void* script, UINT64 name, int type, void* v);
typedef void(__fastcall* Expr_t)(void* ctx, void* script, Access_t set, Access_t get);
typedef void(__fastcall* Reg_t)(UINT64 name, Expr_t fn);
static Reg_t g_regT;
static Expr_t g_orig[N_EXPR];
static void (*g_log)(const char*, ...);
static CRITICAL_SECTION g_cs;

typedef struct Call { UINT64 key, level, first, name; int i; Access_t set, get; struct Call* up; } Call;
static __declspec(thread) Call* t_call;

static UINT64 Mix(UINT64 x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; return x ^ (x >> 33); }
static double Tick(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}

// What our player makes true (told to the other game), and what the other one does.
#define MAX_YES 4096
typedef struct { UINT64 key, level; int on, changes; double yes, asked, since; } Mine;
typedef struct { UINT64 key; int on; double t, off, heard; } Theirs;    // on: 1 yes, 0 no, 2 not asked any more
static Mine g_mine[MAX_YES];
static Theirs g_theirs[MAX_YES];
static const char kBoth[N_EXPR] = {
#define X(i, h, b, nm) b,
    EXPRESSIONS(X)
#undef X
};

static const char* const kName[N_EXPR] = {
#define X(i, h, b, nm) nm,
    EXPRESSIONS(X)
#undef X
};
static struct { UINT64 key, first, out; int i, own, other, said, yes; double t, tYes, tFirst; } g_seen[512];     // for tests: who asked what
static void Note(UINT64 key, UINT64 out, const Call* c, int own, int other, int said) {
    unsigned h = (unsigned)(key >> 20) & 511;
    if (g_seen[h].key != key) { memset(&g_seen[h], 0, sizeof(g_seen[h])); g_seen[h].tFirst = Tick(); }
    g_seen[h].out = out;
    if (said) { if (!g_seen[h].said) g_seen[h].yes++; g_seen[h].tYes = Tick(); }
    g_seen[h].key = key; g_seen[h].first = c->first; g_seen[h].i = c->i; g_seen[h].own = own; g_seen[h].other = other; g_seen[h].said = said; g_seen[h].t = Tick();
}
void MpExpr_Dump(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    for (int k = 0; k < 512; k++) if (g_seen[k].key)
        fprintf(f, "%s key %016llX about %016llX output %016llX own %d other %d answer %d yes %dx last %.1f first %.1f asked %.1f s ago\n", kName[g_seen[k].i], g_seen[k].key, g_seen[k].first, g_seen[k].out, g_seen[k].own, g_seen[k].other, g_seen[k].said, g_seen[k].yes, g_seen[k].tYes ? Tick() - g_seen[k].tYes : -1, Tick() - g_seen[k].tFirst, Tick() - g_seen[k].t);
    fclose(f);
}

static struct { UINT64 key; float v[4]; double t; } g_place[32];
static void Tell(Mine* m, int on) {
    UINT64 e[7] = {EXPR_EVENT, m->key, (UINT64)on, 0, m->level, m->key, 0};
    m->on = on;
    if (Mp_IsHost()) MpStory_HostEvent(e, 0);
    else Mp_SendEvent(e);
}
static int Ours(UINT64 key, UINT64 level, int yes) {     // g_cs held
    double now = Tick();
    Mine* m = NULL;
    for (unsigned h = (unsigned)key & (MAX_YES - 1), n = 0; n < 32 && !m; h = (h + 1) & (MAX_YES - 1), n++) {
        if (g_mine[h].key == key) m = &g_mine[h];
        else if (!g_mine[h].key || now - g_mine[h].asked > 60) {
            if (!yes && !Mp_IsHost()) return 0;          // never been true: nothing to remember
            memset(&g_mine[h], 0, sizeof(Mine));
            g_mine[h].key = key; g_mine[h].level = level; g_mine[h].since = now;
            m = &g_mine[h];
            if (!yes) Tell(m, 0);                        // the host also says no once
        }
    }
    if (!m) return 0;
    m->asked = now;
    if (now - m->since > 30) { m->since = now; m->changes = 0; }
    if (yes) {
        m->yes = now;
        if (m->on != 1 && m->changes < 12) { m->changes++; Tell(m, 1); }     // things that flicker are told less often
    } else if (m->on == 2 || (m->on == 1 && now - m->yes > 0.3)) {
        if (m->on == 1 || m->changes < 12) { m->changes += m->on == 2; Tell(m, 0); }
    }
    return 0;
}
static int Other(UINT64 key) {                          // g_cs held: does the other player make this true? 1 yes, -1 he says no, 0 no idea
    double now = Tick();
    for (unsigned h = (unsigned)key & (MAX_YES - 1), n = 0; n < 32 && g_theirs[h].key; h = (h + 1) & (MAX_YES - 1), n++)
        if (g_theirs[h].key == key) {
            Theirs* t = &g_theirs[h];
            if (t->on == 1) { if (!t->heard) t->heard = now; return now - t->t < 600; }
            // over already: a script that was not listening at that moment still hears it, for a moment
            if (!t->off) return t->on == 0 ? -1 : 0;
            if (!t->heard && now - t->off < 15) t->heard = now;
            if (t->heard && now - t->heard < 0.4) return 1;
            t->off = 0;
            return t->on == 0 ? -1 : 0;
        }
    return 0;
}
void MpExpr_Event(const UINT64* e) {
    EnterCriticalSection(&g_cs);
    UINT64 key = e[1];
    double now = Tick();
    if (e[2] == 3) {
        int at = 0;
        for (int k = 0; k < 32; k++) { if (g_place[k].key == key) { at = k; break; } if (g_place[k].t < g_place[at].t) at = k; }
        g_place[at].key = key;
        memcpy(g_place[at].v, &e[3], 8);
        memcpy(g_place[at].v + 2, &e[6], 8);
        g_place[at].t = now;
        LeaveCriticalSection(&g_cs);
        return;
    }
    for (unsigned h = (unsigned)key & (MAX_YES - 1), n = 0; n < 32; h = (h + 1) & (MAX_YES - 1), n++) {
        Theirs* t = &g_theirs[h];
        if (t->key && t->key != key && (t->on != 2 || now - t->t < 60)) continue;
        if (t->key != key) { memset(t, 0, sizeof(*t)); t->on = 2; }
        t->key = key;
        if (e[2] == 1) { t->on = 1; t->heard = t->off = 0; }
        else { if (t->on == 1) t->off = now; t->on = (int)e[2]; }
        t->t = now;
        break;
    }
    LeaveCriticalSection(&g_cs);
}
void MpExpr_Reset(void) {
    EnterCriticalSection(&g_cs);
    memset(g_theirs, 0, sizeof(g_theirs));
    memset(g_mine, 0, sizeof(g_mine));
    memset(g_place, 0, sizeof(g_place));
    LeaveCriticalSection(&g_cs);
}
void MpExpr_Tick(void) {
    if (!MpStory_Shares()) return;
    double now = Tick();
    EnterCriticalSection(&g_cs);
    // nobody asks any more: we do not know. (A yes has ended.)
    for (int i = 0; i < MAX_YES; i++) if (g_mine[i].key && g_mine[i].on != 2 && now - g_mine[i].asked > 1.5) Tell(&g_mine[i], 2);
    LeaveCriticalSection(&g_cs);
}

// Where the player is, how he is turned and how fast he goes: the host's, for the client's scripts.
static int Place(UINT64 key, UINT64 level, int n, float* v) {        // g_cs held
    double now = Tick();
    int at = -1;
    for (int k = 0; k < 32; k++) if (g_place[k].key == key) at = k;
    if (!Mp_IsHost()) {
        if (at < 0) return 0;
        memcpy(v, g_place[at].v, n * 4);
        return 1;
    }
    for (int k = 0; k < 32 && at < 0; k++) if (!g_place[k].key || now - g_place[k].t > 60) { at = k; g_place[k].key = key; g_place[k].t = 0; }
    if (at < 0) return 0;
    float d = 0;
    for (int k = 0; k < n; k++) { float e = v[k] - g_place[at].v[k]; d += e * e; }
    if (!g_place[at].t || (d > 0.04f && now - g_place[at].t > 0.4) || (d > 4e-4f && now - g_place[at].t > 2)) {
        UINT64 e[7] = {EXPR_EVENT, key, 3, 0, level, key, 0};
        memset(g_place[at].v, 0, 16);
        memcpy(g_place[at].v, v, n * 4);
        memcpy(&e[3], g_place[at].v, 8);
        memcpy(&e[6], g_place[at].v + 2, 8);
        g_place[at].t = now;
        MpStory_HostEvent(e, 0);
    }
    return 0;
}

static void __fastcall Get(void* script, UINT64 name, int type, void* v) {
    Call* c = t_call;
    if (!c) return;
    c->get(script, name, type, v);                       // may ask other questions
    t_call = c;
    UINT64 x = 0;                                        // numbers and places (type 1) differ from game to game
    __try { x = type == 2 ? *(UINT64*)v : type == 0 ? *(UINT*)v : 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (type == 2 && !c->first) c->first = x;
    c->key = Mix(c->key ^ Mix(name) ^ x);
}
static void __fastcall Set(void* script, UINT64 name, int type, void* v) {
    Call* c = t_call;
    if (!c) return;
    __try {
        float* f = (float*)v;
        int host = Mp_IsHost();
        int place = -1;
        if (c->name == PLAYER) for (int k = 0; k < 3; k++) if (kPlace[k].name == name) place = k;
        if (place >= 0) {
            float s[3] = {0, 0, 0};
            if (!place) Mp_WorldShift(s);
            float p[4] = {0};
            memcpy(p, f, kPlace[place].n * 4);
            for (int k = 0; k < 3; k++) p[k] -= s[k];
            EnterCriticalSection(&g_cs);
            int r = Place(Mix(c->key ^ name) | 1, c->level, kPlace[place].n, p);
            LeaveCriticalSection(&g_cs);
            for (int k = 0; k < 3; k++) p[k] += s[k];
            if (r) memcpy(f, p, kPlace[place].n * 4);
        } else if (c->name == DISTANCE) {                       // near enough if the host's player is
            float d = host ? -1 : Mp_TheirDistance(Names_ActorHash(c->level, c->first));
            if (type == 1 && d >= 0 && d < *f) *f = d;
        } else if ((type == 1 && (*f == 0.0f || *f == 1.0f)) || (type == 4 && *(BYTE*)v <= 1)) {      // yes or no
            UINT64 key = Mix(c->key ^ name) | 1;
            int yes = type == 4 ? *(BYTE*)v : *f == 1.0f, say = yes;
            EnterCriticalSection(&g_cs);
            if (host || kBoth[c->i]) Ours(key, c->level, yes);
            if (!host || kBoth[c->i]) {
                int o = Other(key);
                if (!yes && o > 0) say = 1;
                if (yes && o < 0 && !kBoth[c->i]) say = 0;       // where the player is: the story follows the host
            }
            Note(key, name, c, yes, host && !kBoth[c->i] ? 9 : Other(key), say);
            LeaveCriticalSection(&g_cs);
            if (say != yes) { if (type == 4) *(BYTE*)v = (BYTE)say; else *f = (float)say; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    c->set(script, name, type, v);
    t_call = c;
}
static UINT64 LevelOf(void* ctx) {
    __try {
        BYTE* a = *(BYTE**)ctx;
        BYTE* b = *(BYTE**)(*(BYTE**)(a + 0x28));
        return *(UINT64*)(*(BYTE**)(b + 0x80) + 0xd8);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static void Ask(int i, UINT64 name, void* ctx, void* script, Access_t set, Access_t get) {
    UINT64 level = MpStory_Shares() ? LevelOf(ctx) : 0;
    if (!level || level == GLOBAL_LEVEL || level == MENU_LEVEL) { g_orig[i](ctx, script, set, get); return; }
    Call c = {Mix(name) ^ level, level, 0, name, i, set, get, t_call};
    t_call = &c;
    g_orig[i](ctx, script, Set, Get);
    t_call = c.up;
}
#define X(i, h, b, nm) static void __fastcall Expr##i(void* ctx, void* script, Access_t set, Access_t get) { Ask(i, h, ctx, script, set, get); }
EXPRESSIONS(X)
#undef X

static void __fastcall Hook_Register(UINT64 name, Expr_t fn) {
    static int n;
#define X(i, h, b, nm) if (name == h) { g_orig[i] = fn; fn = Expr##i; n++; }
    EXPRESSIONS(X)
#undef X
    g_regT(name, fn);
    if (n == N_EXPR) { n++; if (g_log) g_log("expr: all %d questions about the player are shared", N_EXPR); }
}

void* MpEvents_Detour(unsigned char* target, const unsigned char* expect, int n, void* hook);
int MpExpr_Install(void (*logfn)(const char*, ...)) {
    g_log = logfn;
    InitializeCriticalSection(&g_cs);
    g_regT = (Reg_t)MpEvents_Detour((BYTE*)GetModuleHandleA(NULL) + RVA_REGISTER, kRegPro, sizeof(kRegPro), (void*)Hook_Register);
    if (g_log) g_log("expr: hook %s", g_regT ? "ok" : "FAILED");
    return g_regT != NULL;
}
