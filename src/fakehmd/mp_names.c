// Lone Echo multiplayer: names for the objects in the engine's transform pool.
//
// Two games that got to the same place in a different way (walked there / loaded a save) have the same objects at
// different places of the 60,000-entry pool: only 813 of 3,360 matched in a test. So objects travel by name:
// level + actor + component. Every level has a CTransformCS (system "ncaTransform"): +0xe2 u16 count, +0xe8 instances
// (0x80 each, +8 = node, node+0x78 u16 = index in the pool), +0xf0 handles (0x10 each: u16 actor, +8 u64 component);
// actor names at [[level+0x448]+0x80][actor]. Levels: game+0x630 {u64 name, level*}[], count +0x658.

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "mp_names.h"

// Loose things belong to the physics, which puts them back every step: their body has to be moved. Physics system
// ("ncaPhysics"): +0xb8 {u16 instance, ..}[] by component index, same count and handles as above. Echo Arena's network
// code does it like this: 0x2a03d0 (system, &handle, index) -> 0x1579b0 (&handle) = body -> 0x181910 (body, pos, quat).
// body+0x938 middle of the body, +0x950 speed, +0x95c the speed the physics goes on with (float[3] each).
#define RVA_PHYSICS_NAME 0xb8e2f8
#define RVA_BODY_HANDLE 0x2a03d0
#define RVA_BODY 0x1579b0
#define RVA_BODY_MOVE 0x181910

#define RVA_FIND_SYSTEM 0xab240
#define RVA_TRANSFORM_NAME 0xb90fd8      // hash of "ncaTransform"
#define JACK 0x3f69cb294349a470ull       // the player's own body
#define MENU_LEVEL 0xAC360E41E4EDE056ull
#define MAPN 16384
typedef struct { unsigned idOf[65536], actorOf[65536]; struct { unsigned id; int idx; } map[MAPN]; int count; struct { BYTE* cs; unsigned short idx; } body[65536]; unsigned char global[65536]; } Table;
static Table* g_t[2];
static int g_cur;
static SRWLOCK g_lock = SRWLOCK_INIT;

static UINT64 Mix(UINT64 x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; return x ^ (x >> 33); }

unsigned Names_Hash(UINT64 level, UINT64 actor, UINT64 comp) { return (unsigned)Mix(Mix(Mix(level) ^ actor) ^ comp); }
unsigned Names_ActorHash(UINT64 level, UINT64 actor) { return (unsigned)Mix(Mix(level) ^ actor) | 1; }

static void Add(Table* t, UINT64 level, UINT64 actor, UINT64 comp, unsigned idx) {
    unsigned id = (unsigned)Mix(Mix(Mix(level) ^ actor) ^ comp);
    if (!id || actor == JACK || t->count > MAPN / 2) return;
    unsigned h = id & (MAPN - 1);
    while (t->map[h].id && t->map[h].id != id) h = (h + 1) & (MAPN - 1);
    if (t->map[h].id) {                           // the same name twice: we cannot tell them apart
        if (t->map[h].idx >= 0) t->idOf[t->map[h].idx] = 0;
        t->map[h].idx = -1;
        return;
    }
    t->map[h].id = id;
    t->map[h].idx = (int)idx;
    t->idOf[idx] = id;
    t->count++;
}

void Names_Update(unsigned char* game) {
    static ULONGLONG next;
    ULONGLONG now = GetTickCount64();
    static UINT64 lastSum;
    UINT64 sum = 0;                               // the set of loaded levels: when it changes the table is stale at once
    __try {
        UINT64 n = *(UINT64*)(game + 0x658);
        for (UINT64 k = 0; k < n && k < 64; k++) sum = Mix(sum ^ *(UINT64*)(*(BYTE**)(game + 0x630) + k * 16 + 8));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (now < next && sum == lastSum) return;
    lastSum = sum;
    next = now + 500;
    for (int i = 0; i < 2; i++) if (!g_t[i]) g_t[i] = (Table*)calloc(1, sizeof(Table));
    Table* t = g_t[!g_cur];
    if (!t || !g_t[g_cur]) return;
    AcquireSRWLockExclusive(&g_lock);             // nobody may still be reading the old table
    ReleaseSRWLockExclusive(&g_lock);
    memset(t, 0, sizeof(*t));
    unsigned char* exe = (unsigned char*)GetModuleHandleA(NULL);
    UINT64 type = *(UINT64*)(exe + RVA_TRANSFORM_NAME);
    __try {
        UINT64 n = *(UINT64*)(game + 0x658);
        for (UINT64 k = 0; k < n && k < 64; k++) {
            BYTE* level = *(BYTE**)(*(BYTE**)(game + 0x630) + k * 16 + 8);
            UINT64 name = level ? *(UINT64*)(level + 0xd8) : 0;
            if (!level || name == MENU_LEVEL) continue;
            __try {
                BYTE* cs = ((BYTE*(__fastcall*)(BYTE*, UINT64))(exe + RVA_FIND_SYSTEM))(level, type);
                if (!cs) continue;
                unsigned cnt = *(unsigned short*)(cs + 0xe2);
                BYTE *inst = *(BYTE**)(cs + 0xe8), *hnd = *(BYTE**)(cs + 0xf0);
                UINT64* actors = *(UINT64**)(*(BYTE**)(level + 0x448) + 0x80);
                static unsigned short at[65536];              // actor -> transform
                memset(at, 0xff, sizeof(at));
                for (unsigned i = 0; i < cnt; i++) {
                    BYTE* node = *(BYTE**)(inst + i * 0x80 + 8);
                    unsigned a = *(unsigned short*)(hnd + i * 16);
                    if (!node || a == 0xffff) continue;
                    if (at[a] == 0xffff) at[a] = *(unsigned short*)(node + 0x78);
                    t->global[*(unsigned short*)(node + 0x78)] = name == 0x6113BD53BD411194ull;
                    if (actors[a] != JACK) t->actorOf[*(unsigned short*)(node + 0x78)] = Names_ActorHash(name, actors[a]);
                    Add(t, name, actors[a], *(UINT64*)(hnd + i * 16 + 8), *(unsigned short*)(node + 0x78));
                }
                BYTE* ph = ((BYTE*(__fastcall*)(BYTE*, UINT64))(exe + RVA_FIND_SYSTEM))(level, *(UINT64*)(exe + RVA_PHYSICS_NAME));
                if (!ph) continue;
                cnt = *(unsigned short*)(ph + 0xe2);
                hnd = *(BYTE**)(ph + 0xf0);
                for (unsigned i = 0; i < cnt; i++) {
                    unsigned e = *(unsigned short*)(*(BYTE**)(ph + 0xb8) + i * 4);
                    unsigned a = e < cnt ? *(unsigned short*)(hnd + e * 16) : 0xffff;
                    if (a == 0xffff || at[a] == 0xffff || t->body[at[a]].cs) continue;
                    t->body[at[a]].cs = ph;
                    t->body[at[a]].idx = (unsigned short)i;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    AcquireSRWLockExclusive(&g_lock);
    g_cur = !g_cur;
    ReleaseSRWLockExclusive(&g_lock);
}

unsigned Names_Id(unsigned index) {
    AcquireSRWLockShared(&g_lock);
    unsigned r = g_t[g_cur] && index < 65536 ? g_t[g_cur]->idOf[index] : 0;
    ReleaseSRWLockShared(&g_lock);
    return r;
}
unsigned Names_Actor(unsigned index) {
    AcquireSRWLockShared(&g_lock);
    unsigned r = g_t[g_cur] && index < 65536 ? g_t[g_cur]->actorOf[index] : 0;
    ReleaseSRWLockShared(&g_lock);
    return r;
}
int Names_OfActor(unsigned actor, int* out, int max) {
    int n = 0;
    AcquireSRWLockShared(&g_lock);
    Table* t = g_t[g_cur];
    if (t && actor)
        for (int i = 0; i < 65536 && n < max; i++) if (t->actorOf[i] == actor) out[n++] = i;
    ReleaseSRWLockShared(&g_lock);
    return n;
}
int Names_Global(unsigned index) {
    AcquireSRWLockShared(&g_lock);
    int r = !g_t[g_cur] || index >= 65536 || !g_t[g_cur]->idOf[index] || g_t[g_cur]->global[index];
    ReleaseSRWLockShared(&g_lock);
    return r;
}
int Names_ActorIndex(unsigned actor) { int i; return Names_OfActor(actor, &i, 1) ? i : -1; }
int Names_Index(unsigned id) {
    int r = -1;
    AcquireSRWLockShared(&g_lock);
    Table* t = g_t[g_cur];
    if (t && id)
        for (unsigned h = id & (MAPN - 1); t->map[h].id; h = (h + 1) & (MAPN - 1))
            if (t->map[h].id == id) { r = t->map[h].idx; break; }
    ReleaseSRWLockShared(&g_lock);
    return r;
}
int Names_Count(void) {
    AcquireSRWLockShared(&g_lock);
    int r = g_t[g_cur] ? g_t[g_cur]->count : 0;
    ReleaseSRWLockShared(&g_lock);
    return r;
}

int Names_HasBody(unsigned index) {
    AcquireSRWLockShared(&g_lock);
    int r = g_t[g_cur] && index < 65536 && g_t[g_cur]->body[index].cs != NULL;
    ReleaseSRWLockShared(&g_lock);
    return r;
}
unsigned char* Names_Body(unsigned index) {
    AcquireSRWLockShared(&g_lock);
    BYTE* cs = g_t[g_cur] && index < 65536 ? g_t[g_cur]->body[index].cs : NULL;
    unsigned idx = cs ? g_t[g_cur]->body[index].idx : 0;
    ReleaseSRWLockShared(&g_lock);
    if (!cs) return NULL;
    unsigned char* exe = (unsigned char*)GetModuleHandleA(NULL);
    __try {
        UINT64 h[4] = {0};
        return ((BYTE*(__fastcall*)(void*))(exe + RVA_BODY))(((void*(__fastcall*)(BYTE*, void*, unsigned))(exe + RVA_BODY_HANDLE))(cs, h, idx));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}
// Game thread, start of a frame.
int Names_MoveBody(unsigned index, const float pos[3], const float quat[4], const float speed[3]) {
    AcquireSRWLockShared(&g_lock);
    BYTE* cs = g_t[g_cur] && index < 65536 ? g_t[g_cur]->body[index].cs : NULL;
    unsigned idx = cs ? g_t[g_cur]->body[index].idx : 0;
    ReleaseSRWLockShared(&g_lock);
    if (!cs) return 0;
    unsigned char* exe = (unsigned char*)GetModuleHandleA(NULL);
    __try {
        UINT64 h[4] = {0};
        void* hp = ((void*(__fastcall*)(BYTE*, void*, unsigned))(exe + RVA_BODY_HANDLE))(cs, h, idx);
        BYTE* body = ((BYTE*(__fastcall*)(void*))(exe + RVA_BODY))(hp);
        if (!body) return 0;
        float p[4] = {pos[0], pos[1], pos[2], 1}, q[4] = {quat[0], quat[1], quat[2], quat[3]};
        ((void(__fastcall*)(BYTE*, const float*, const float*))(exe + RVA_BODY_MOVE))(body, p, q);
        for (int k = 0; k < 3; k++) ((float*)(body + 0x950))[k] = ((float*)(body + 0x95c))[k] = speed[k];
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// Up to n indices spread over all named objects.
int Names_Sample(int* out, int n) {
    int k = 0;
    AcquireSRWLockShared(&g_lock);
    Table* t = g_t[g_cur];
    if (t && t->count) {
        int step = t->count / n + 1, c = 0;
        for (int h = 0; h < MAPN && k < n; h++)
            if (t->map[h].id && t->map[h].idx >= 0 && c++ % step == 0) out[k++] = t->map[h].idx;
    }
    ReleaseSRWLockShared(&g_lock);
    return k;
}
