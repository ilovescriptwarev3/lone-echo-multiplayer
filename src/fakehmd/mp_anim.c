// Lone Echo multiplayer: animation sync ("Liv, robots and doors are in the host's pose").
//
// Every animated thing is an instance of CAnimationCS (0xC0 bytes each; +8 = controller). The
// controller's animation tree sits at controller+0x18, its pose stack at tree+0x28. After the
// blend jobs have run, RVA 0x93c660 (commands, pose stack) leaves the finished LOCAL pose in entry 0
// of the stack, right before the engine turns it into bone matrices. That is where we read (host)
// and write (client):
//   pose+0x08 floats[nF] (blend shapes...)   pose+0x10 joints[nJ] {quat, pos, scale} (0x20 each)
//   pose+0x28/0x38/0x48/0x58 "this channel is set" bits for floats / rotation / position / scale
// The number of channels comes from the rig at stack+0x40 (+0x70 floats, +0xa8 joints).
// Instances are created in RVA 0x2bbf30 (system, instance, resource, {u16 actor, u64 component});
// actor name hash + component hash is the same in both games, so it identifies the instance.
// An instance that is not playing anything is not evaluated; flags at tree+0x56c |= 5 wake it up.

#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mp_net.h"
#include "mp_anim.h"

#define RVA_BLEND 0x93c660
#define RVA_CREATE 0x2bbf30
static const BYTE kBlendPro[20] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10,
                                   0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20};
static const BYTE kCreatePro[19] = {0x48, 0x8b, 0xc4, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
                                    0x41, 0x57, 0x48, 0x8d, 0xa8, 0xf8, 0xfe, 0xff, 0xff};
typedef void(__fastcall* Blend_t)(void* cmds, BYTE* stack);
typedef UINT64(__fastcall* Create_t)(BYTE* cs, BYTE* inst, void* res, BYTE* handle, UINT64 a5, UINT64 a6, UINT64 a7);
static Blend_t g_blendT;
static Create_t g_createT;
static void (*g_log)(const char*, ...);
static int (*g_allowed)(void);

#define PLAYER_ACTOR 0x3f69cb294349a470ull   // this game's own Jack: follows our head and hands, never synced
#define MAX_SLOTS 4096
#define MAX_J 512
#define MAX_F 512
#define ANIM_MAGIC 0x414D454C  // 'LEMA'
#define KEEP 14.0          // s: hold the host's pose this long without news
#define F_POS 0x8000
#define F_ROT 0x4000
#define F_SCALE 0x2000
#define F_FLOAT 0x1000

typedef struct {
    UINT64 id, actor, comp;
    BYTE* tree;
    int nJ, nF;
    SRWLOCK lock;
    LONG evals;          // how often the engine blended it
    // host: latest finished pose, what was last sent, and how often each channel is still to be sent
    float *pose, *sent;  // nJ*8 then nF
    BYTE* todo;
    int fresh;
    // client: the host's pose and the smoothed one we show
    float *want, *show;
    BYTE* have;          // channel bits per joint: 1 pos, 2 rot, 4 scale; 8 = shown before
    double wantT, showT;
    unsigned live;       // number of the last frame in which the engine still had it
    int applied, packets;   // packets: sent (host) or received (client)
    double moved;        // last time anything changed (statistics)
} Slot;
static Slot* g_slots;
static int g_nSlots;
static SRWLOCK g_tabLock = SRWLOCK_INIT;
#define HASHN 16384
static struct { BYTE* tree; int slot; } g_byTree[HASHN];

static double Tick(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}
static UINT64 Mix(UINT64 x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}
static unsigned TreeHash(BYTE* t) { return (unsigned)(Mix((UINT64)t) & (HASHN - 1)); }

// table lock held (shared is enough)
static Slot* FindTree(BYTE* tree) {
    for (unsigned h = TreeHash(tree), k = 0; k < HASHN; k++, h = (h + 1) & (HASHN - 1)) {
        if (g_byTree[h].tree == tree) return &g_slots[g_byTree[h].slot];
        if (!g_byTree[h].tree) return NULL;
    }
    return NULL;
}
static Slot* FindId(UINT64 id) {
    for (int i = 0; i < g_nSlots; i++)
        if (g_slots[i].id == id) return &g_slots[i];
    return NULL;
}
static void RebuildTreeTable(void) {
    memset(g_byTree, 0, sizeof(g_byTree));
    for (int i = 0; i < g_nSlots; i++) {
        BYTE* t = g_slots[i].tree;
        if (!t) continue;
        unsigned h = TreeHash(t);
        while (g_byTree[h].tree) h = (h + 1) & (HASHN - 1);
        g_byTree[h].tree = t;
        g_byTree[h].slot = i;
    }
}

static void Register(BYTE* tree, UINT64 actor, UINT64 comp) {
    UINT64 id = Mix(actor) ^ comp;
    AcquireSRWLockExclusive(&g_tabLock);
    Slot* s = FindId(id);
    Slot* old = FindTree(tree);      // the engine reuses the memory of removed instances
    if (old && old != s) old->tree = NULL;
    if (!s && g_nSlots < MAX_SLOTS) {
        s = &g_slots[g_nSlots++];
        InitializeSRWLock(&s->lock);
        s->id = id; s->actor = actor; s->comp = comp;
    }
    if (s) {
        AcquireSRWLockExclusive(&s->lock);
        s->tree = tree;
        s->fresh = s->applied = 0;
        s->wantT = 0;
        if (s->have) memset(s->have, 0, s->nJ);
        if (s->todo) memset(s->todo, 0, s->nJ + s->nF);
        ReleaseSRWLockExclusive(&s->lock);
    }
    RebuildTreeTable();
    ReleaseSRWLockExclusive(&g_tabLock);
}

static UINT64 __fastcall Hook_Create(BYTE* cs, BYTE* inst, void* res, BYTE* handle, UINT64 a5, UINT64 a6, UINT64 a7) {
    UINT64 actor = 0, comp = 0;
    __try {
        unsigned a = *(unsigned short*)handle;
        comp = *(UINT64*)(handle + 8);
        BYTE* space = *(BYTE**)(cs + 0x80);
        BYTE* names = *(BYTE**)(*(BYTE**)(space + 0x448) + 0x80);
        actor = *(UINT64*)(names + a * 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    UINT64 r = g_createT(cs, inst, res, handle, a5, a6, a7);
    __try {
        BYTE* ctl = *(BYTE**)(inst + 8);
        if (ctl && actor) Register(ctl + 0x18, actor, comp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return r;
}

// slot lock held exclusively
static int EnsureBuffers(Slot* s, int nJ, int nF) {
    if (s->pose && s->nJ == nJ && s->nF == nF) return 1;
    int n = nJ * 8 + nF;
    free(s->pose); free(s->sent); free(s->want); free(s->show); free(s->todo); free(s->have);
    s->pose = (float*)calloc(n, 4);
    s->sent = (float*)calloc(n, 4);
    s->want = (float*)calloc(n, 4);
    s->show = (float*)calloc(n, 4);
    s->todo = (BYTE*)calloc(nJ + nF, 1);
    s->have = (BYTE*)calloc(nJ + nF, 1);
    s->nJ = nJ; s->nF = nF;
    s->fresh = 0;
    return s->pose && s->sent && s->want && s->show && s->todo && s->have;
}

static void Nlerp(float* q, const float* to, float k) {
    float d = q[0] * to[0] + q[1] * to[1] + q[2] * to[2] + q[3] * to[3], n = 0;
    for (int i = 0; i < 4; i++) { q[i] += ((d < 0 ? -to[i] : to[i]) - q[i]) * k; n += q[i] * q[i]; }
    n = n > 1e-12f ? 1 / sqrtf(n) : 0;
    for (int i = 0; i < 4; i++) q[i] *= n;
}

static volatile LONG g_hits, g_wrote;
static volatile int g_role;      // 0 nothing, 1 host reads, 2 client writes
static int g_off;                // "anim 0" command: leave the client's own animation alone (tests)

static void After(BYTE* stack) {
    BYTE* tree = stack - 0x28;
    AcquireSRWLockShared(&g_tabLock);
    Slot* s = FindTree(tree);
    if (s) {
        __try {
            BYTE* rig = *(BYTE**)(stack + 0x40);
            BYTE* pose = **(BYTE***)(stack + 0x1c0);
            UINT64 nF = *(UINT64*)(rig + 0x70), nJ = *(UINT64*)(rig + 0xa8);
            float* fl = *(float**)(pose + 0x08);
            float* jt = *(float**)(pose + 0x10);
            if (nJ >= 1 && nJ <= MAX_J && nF <= MAX_F && jt) {
                AcquireSRWLockExclusive(&s->lock);
                s->evals++;
                if (EnsureBuffers(s, (int)nJ, (int)nF)) {
                    double t = Tick();
                    if (g_role == 2 && s->wantT > 0 && t - s->wantT < KEEP && !g_off) {
                        float k = 1 - expf(-(float)(t - s->showT) / 0.05f);
                        DWORD *mr = *(DWORD**)(pose + 0x38), *mp = *(DWORD**)(pose + 0x48), *ms = *(DWORD**)(pose + 0x58);
                        DWORD* mf = *(DWORD**)(pose + 0x28);
                        for (int j = 0; j < (int)nJ; j++) {
                            BYTE h = s->have[j];
                            if (!(h & 7)) continue;
                            float *e = jt + j * 8, *w = s->want + j * 8, *v = s->show + j * 8;
                            if (!(h & 8)) { memcpy(v, e, 32); s->have[j] |= 8; }   // blend from our own pose
                            if (h & 2) { Nlerp(v, w, k); memcpy(e, v, 16); mr[j >> 5] |= 1u << (j & 31); }
                            if (h & 1) {
                                for (int c = 4; c < 7; c++) { v[c] += (w[c] - v[c]) * k; e[c] = v[c]; }
                                mp[j >> 5] |= 1u << (j & 31);
                            }
                            if (h & 4) { v[7] += (w[7] - v[7]) * k; e[7] = v[7]; ms[j >> 5] |= 1u << (j & 31); }
                        }
                        for (int f = 0; f < (int)nF; f++) {
                            BYTE h = s->have[nJ + f];
                            float *w = s->want + nJ * 8 + f, *v = s->show + nJ * 8 + f;
                            if (!h) continue;
                            if (!(h & 8)) { *v = fl[f]; s->have[nJ + f] |= 8; }
                            *v += (*w - *v) * k;
                            fl[f] = *v;
                            mf[f >> 5] |= 1u << (f & 31);
                        }
                        s->showT = t;
                        s->applied++;
                        InterlockedIncrement(&g_wrote);
                    } else s->showT = t;
                    memcpy(s->pose, jt, nJ * 32);   // host: to send; client: for the "anims" command
                    if (nF) memcpy(s->pose + nJ * 8, fl, nF * 4);
                    s->fresh = 1;
                }
                ReleaseSRWLockExclusive(&s->lock);
                InterlockedIncrement(&g_hits);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            static LONG once;
            if (!InterlockedExchange(&once, 1) && g_log) g_log("anim: fault reading a pose");
        }
    }
    ReleaseSRWLockShared(&g_tabLock);
}

static void __fastcall Hook_Blend(void* cmds, BYTE* stack) {
    g_blendT(cmds, stack);
    After(stack);
}

// ------------------------------------------------------------------ network
#pragma pack(push, 1)
typedef struct { unsigned int magic; unsigned short version, bytes; UINT64 id; unsigned short nJ, nF; } Head;
#pragma pack(pop)
#define MAX_PKT 1150
#define TICK_BUDGET 5000      // bytes per tick (15 per second)
static int g_cursor;
static long long g_bytesSent;
static int g_slotsSent, g_pktsIn;

static int Flush(BYTE* pkt, int n) {
    if (n <= (int)sizeof(Head)) return 0;
    ((Head*)pkt)->bytes = (unsigned short)(n - sizeof(Head));
    Mp_SendRaw(pkt, n);
    g_bytesSent += n;
    return n;
}

static void HostTick(double t) {
    static double nextRefresh;
    static int refresh, round_;
    int budget = TICK_BUDGET, n = g_nSlots, i;
    // Every 2 s everything that ever moved goes out again (lost packets). Every third time that
    // includes things that never moved since we connected: a door opened before the friend joined.
    if (t >= nextRefresh) { nextRefresh = t + 2.0; refresh = n; round_++; }
    int all = round_ % 3 == 0;
    AcquireSRWLockShared(&g_tabLock);
    for (i = 0; i < n && budget > 0; i++) {
        Slot* s = &g_slots[(g_cursor + i) % n];
        BYTE pkt[MAX_PKT];
        Head* h = (Head*)pkt;
        int at = sizeof(Head), any = 0;
        if (!s->tree || !s->pose || s->actor == PLAYER_ACTOR) continue;
        AcquireSRWLockExclusive(&s->lock);
        if (!s->fresh) { ReleaseSRWLockExclusive(&s->lock); continue; }
        h->magic = ANIM_MAGIC; h->version = MP_VERSION; h->id = s->id;
        h->nJ = (unsigned short)s->nJ; h->nF = (unsigned short)s->nF;
        int again = refresh > 0 && (s->moved > 0 || all);
        for (int j = 0; j < s->nJ; j++) {
            float *a = s->pose + j * 8, *b = s->sent + j * 8;
            float dr = 0, dp = 0, ds = fabsf(a[7] - b[7]);
            for (int c = 0; c < 4; c++) dr += fabsf(a[c] - b[c]);
            for (int c = 4; c < 7; c++) dp += fabsf(a[c] - b[c]);
            int primed = s->todo[j] & 0x80;
            if (!primed || dr > 0.002f || dp > 0.0005f || ds > 0.002f) {
                if (primed) s->moved = t;
                memcpy(b, a, 32);
                s->todo[j] = 0x80 | (dp > 0.0005f ? 0x40 : s->todo[j] & 0x40) | (ds > 0.002f ? 0x20 : s->todo[j] & 0x20) | 3;
                // the very first pose is sent once the instance moves: both games start the same
                if (!primed) s->todo[j] = 0x80;
            }
            // 0x40/0x20: position/scale has moved at least once, so they are worth sending
            int left = s->todo[j] & 0x1f;
            if (!left && !again) continue;
            if (left) s->todo[j]--;
            if (at + 2 + 8 + 12 + 4 > MAX_PKT) { budget -= Flush(pkt, at); at = sizeof(Head); }
            unsigned short tag = (unsigned short)j | F_ROT;
            int posToo = again || (s->todo[j] & 0x40);   // most joints only rotate
            if (posToo) tag |= F_POS;
            if (s->todo[j] & 0x20) tag |= F_SCALE;
            memcpy(pkt + at, &tag, 2); at += 2;
            for (int c = 0; c < 4; c++) {
                float q = a[c] < -1 ? -1 : a[c] > 1 ? 1 : a[c];
                short v = (short)(q * 32767);
                memcpy(pkt + at, &v, 2); at += 2;
            }
            if (posToo) { memcpy(pkt + at, a + 4, 12); at += 12; }
            if (tag & F_SCALE) { memcpy(pkt + at, a + 7, 4); at += 4; }
            any = 1;
        }
        for (int f = 0; f < s->nF; f++) {
            float a = s->pose[s->nJ * 8 + f], *b = &s->sent[s->nJ * 8 + f];
            BYTE* td = &s->todo[s->nJ + f];
            if (!(*td & 0x80)) { *b = a; *td = 0x80; }
            else if (fabsf(a - *b) > 0.003f) { *b = a; *td = 0x80 | 3; s->moved = t; }
            int left = *td & 0x1f;
            if (!left && !again) continue;
            if (left) (*td)--;
            if (at + 6 > MAX_PKT) { budget -= Flush(pkt, at); at = sizeof(Head); }
            unsigned short tag = (unsigned short)f | F_FLOAT;
            memcpy(pkt + at, &tag, 2);
            memcpy(pkt + at + 2, &a, 4);
            at += 6;
            any = 1;
        }
        ReleaseSRWLockExclusive(&s->lock);
        if (any) { budget -= Flush(pkt, at); g_slotsSent++; s->packets++; }
    }
    ReleaseSRWLockShared(&g_tabLock);
    if (n) g_cursor = (g_cursor + i) % n;
    refresh -= i;
}

static int Differs(const Slot* s) {
    for (int j = 0; j < s->nJ; j++) {
        const float *a = s->pose + j * 8, *b = s->want + j * 8;
        float d = 0;
        if (s->have[j] & 2) {
            for (int c = 0; c < 4; c++) d += a[c] * b[c];
            if (fabsf(d) < 0.99999f) return 1;       // about half a degree
        }
        if (s->have[j] & 1)
            for (int c = 4; c < 7; c++) if (fabsf(a[c] - b[c]) > 0.002f) return 1;
        if ((s->have[j] & 4) && fabsf(a[7] - b[7]) > 0.005f) return 1;
    }
    for (int f = 0; f < s->nF; f++)
        if (s->have[s->nJ + f] && fabsf(s->pose[s->nJ * 8 + f] - s->want[s->nJ * 8 + f]) > 0.01f) return 1;
    return 0;
}

void MpAnim_Packet(const void* d, int n) {
    const BYTE* p = (const BYTE*)d;
    Head h;
    if (n < (int)sizeof(h)) return;
    memcpy(&h, p, sizeof(h));
    if (h.version != MP_VERSION || (int)sizeof(h) + h.bytes != n || h.nJ < 1 || h.nJ > MAX_J || h.nF > MAX_F) return;
    if (g_role != 2) return;
    AcquireSRWLockShared(&g_tabLock);
    Slot* s = FindId(h.id);
    if (s && s->tree && s->actor != PLAYER_ACTOR) {
        AcquireSRWLockExclusive(&s->lock);
        s->packets++;
        // sizes are checked against our own rig when it has been evaluated before
        if ((!s->pose || (s->nJ == h.nJ && s->nF == h.nF)) && EnsureBuffers(s, h.nJ, h.nF)) {
            int at = sizeof(h);
            while (at + 2 <= n) {
                unsigned short tag;
                memcpy(&tag, p + at, 2); at += 2;
                int j = tag & 0xfff;
                if (tag & F_FLOAT) {
                    if (at + 4 > n || j >= h.nF) break;
                    float v;
                    memcpy(&v, p + at, 4); at += 4;
                    if (_finite(v)) { s->want[h.nJ * 8 + j] = v; s->have[h.nJ + j] |= 1; }
                    continue;
                }
                int need = (tag & F_ROT ? 8 : 0) + (tag & F_POS ? 12 : 0) + (tag & F_SCALE ? 4 : 0);
                if (at + need > n || j >= h.nJ) break;
                float* w = s->want + j * 8;
                if (tag & F_ROT) {
                    short q[4];
                    float l = 0;
                    memcpy(q, p + at, 8); at += 8;
                    for (int c = 0; c < 4; c++) { w[c] = q[c] / 32767.0f; l += w[c] * w[c]; }
                    if (l > 0.5f) s->have[j] |= 2;
                }
                if (tag & F_POS) {
                    float v[3];
                    memcpy(v, p + at, 12); at += 12;
                    if (_finite(v[0]) && _finite(v[1]) && _finite(v[2])) { memcpy(w + 4, v, 12); s->have[j] |= 1; }
                }
                if (tag & F_SCALE) {
                    float v;
                    memcpy(&v, p + at, 4); at += 4;
                    if (_finite(v)) { w[7] = v; s->have[j] |= 4; }
                }
            }
            // Already the same here (most still things): leave it asleep.
            if (s->wantT > 0 || !s->fresh || Differs(s)) s->wantT = Tick();
        }
        ReleaseSRWLockExclusive(&s->lock);
        g_pktsIn++;
    }
    ReleaseSRWLockShared(&g_tabLock);
}

// Once per frame, from the render thread.
// Game thread, every frame, before anything else runs. When an area is unloaded its instances are gone and their
// memory belongs to someone else at once (waking one then wrote into a level script's data and crashed it later),
// so look up what exists NOW and only wake those.
#define RVA_FIND_SYSTEM 0xab240
#define RVA_ANIM_NAME 0xbc2ff0          // hash of "ncaAnimation"
void MpAnim_GameTick(BYTE* game) {
    static unsigned frame;
    static struct { BYTE* tree; UINT64 actor, comp; } fresh[256];
    int nNew = 0;
    if (!g_blendT || !g_createT) return;
    BYTE* exe = (BYTE*)GetModuleHandleA(NULL);
    UINT64 type = *(UINT64*)(exe + RVA_ANIM_NAME);
    double t = Tick();
    int gone = 0;
    frame++;
    AcquireSRWLockExclusive(&g_tabLock);
    __try {
        UINT64 n = *(UINT64*)(game + 0x658);
        for (UINT64 k = 0; k < n && k < 64; k++) {
            BYTE* level = *(BYTE**)(*(BYTE**)(game + 0x630) + k * 16 + 8);
            BYTE* cs = level ? ((BYTE*(__fastcall*)(BYTE*, UINT64))(exe + RVA_FIND_SYSTEM))(level, type) : NULL;
            if (!cs) continue;
            unsigned cnt = *(unsigned short*)(cs + 0xea);
            BYTE* inst = *(BYTE**)(cs + 0xf0);
            for (unsigned i = 0; i < cnt && inst; i++) {
                BYTE* ctl = *(BYTE**)(inst + i * 0xc0 + 8);
                Slot* s = ctl ? FindTree(ctl + 0x18) : NULL;
                if (s) s->live = frame;
                else if (ctl && nNew < 256) {       // created while its level was not in the list yet
                    BYTE* h = *(BYTE**)(cs + 0xf8) + i * 16;
                    UINT64* names = *(UINT64**)(*(BYTE**)(level + 0x448) + 0x80);
                    if (*(unsigned short*)h == 0xffff) continue;
                    fresh[nNew].tree = ctl + 0x18;
                    fresh[nNew].actor = names[*(unsigned short*)h];
                    fresh[nNew++].comp = *(UINT64*)(h + 8);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    for (int i = 0; i < g_nSlots; i++) {
        Slot* s = &g_slots[i];
        if (!s->tree) continue;
        if (s->live != frame) { s->tree = NULL; gone++; continue; }
        if (g_role == 2 && s->wantT > 0 && t - s->wantT <= KEEP)      // it may be asleep: have it evaluated
            __try { InterlockedOr((LONG*)(s->tree + 0x56c), 5); } __except (EXCEPTION_EXECUTE_HANDLER) { s->tree = NULL; gone++; }
    }
    if (gone) RebuildTreeTable();
    ReleaseSRWLockExclusive(&g_tabLock);
    for (int i = 0; i < nNew; i++) if (fresh[i].actor) Register(fresh[i].tree, fresh[i].actor, fresh[i].comp);
    static int told;
    if (gone && told++ < 20 && g_log) g_log("anim: %d animated things are gone, %d are new", gone, nNew);
}

void MpAnim_Frame(int host, int connected) {
    static double next, nextLog;
    if (!g_blendT || !g_createT) return;
    double t = Tick();
    int role = !connected || !g_allowed() ? 0 : host ? 1 : 2;
    g_role = role;
    if (role == 1 && t >= next) { next = t + 1.0 / 15; HostTick(t); }
    if (t >= nextLog) {
        if (nextLog && g_log && g_nSlots)
            g_log("anim: %d animated things, role %d, %ld blends, %ld replaced, sent %lld KB in %d updates, got %d packets",
                  g_nSlots, role, g_hits, g_wrote, g_bytesSent / 1024, g_slotsSent, g_pktsIn);
        nextLog = t + 10;
    }
}

void MpAnim_Enable(int on) { g_off = !on; }

// "anims <file>": every instance with its finished pose, to compare two games.
void MpAnim_Dump(const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    AcquireSRWLockShared(&g_tabLock);
    for (int i = 0; i < g_nSlots; i++) {
        Slot* s = &g_slots[i];
        AcquireSRWLockShared(&s->lock);
        UINT64 h[3] = {s->id, s->actor, s->comp};
        int k[6] = {s->nJ, s->nF, s->evals, s->applied, s->tree ? 1 + s->packets : 0, s->pose && s->fresh};
        fwrite(h, 8, 3, f);
        fwrite(k, 4, 6, f);
        if (k[5]) fwrite(s->pose, 4, s->nJ * 8 + s->nF, f);
        ReleaseSRWLockShared(&s->lock);
    }
    ReleaseSRWLockShared(&g_tabLock);
    fclose(f);
    if (g_log) g_log("anim: dumped %d to %s", g_nSlots, path);
}

int MpAnim_Install(void (*logfn)(const char*, ...), int (*allowed)(void)) {
    g_log = logfn;
    g_allowed = allowed;
    BYTE* exe = (BYTE*)GetModuleHandleA(NULL);
    g_slots = (Slot*)calloc(MAX_SLOTS, sizeof(Slot));
    if (!g_slots) return 0;
    g_createT = (Create_t)MpEvents_Detour(exe + RVA_CREATE, kCreatePro, sizeof(kCreatePro), (void*)Hook_Create);
    g_blendT = (Blend_t)MpEvents_Detour(exe + RVA_BLEND, kBlendPro, sizeof(kBlendPro), (void*)Hook_Blend);
    if (g_log) g_log("anim: hooks create %s, blend %s", g_createT ? "ok" : "FAILED", g_blendT ? "ok" : "FAILED");
    return g_createT && g_blendT;
}
