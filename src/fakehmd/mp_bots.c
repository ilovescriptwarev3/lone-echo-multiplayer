// BOTS. Up to three extra Jacks that roam around where the host is. The host's game moves them (Bots_Tick, game thread),
// sends where they are 20 times a second ('LEMB') and both games draw them (mp_jack.c). They are only pictures: nothing in
// the game reacts to them, they open no doors and press no buttons.
//
// Walls: RVA 0x1bd050 (physics system, query) is the ray the cutter's beam uses. Query: from +0, to +0xc, options from +0x18 on
// (filled in as the cutter does, RVA 0x501b86), what it hit +0x80 (-1 = nothing), where +0x88, normal +0x94.
// The physics system: RVA 0x157e70 of the 0x18-byte handle at [[exe+0x14a73b0]+0xeec8]+0x98.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "mp_bots.h"
#include "mp_menu.h"

#define BOTS_MAGIC 0x424D454C     // 'LEMB'
#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)
void Mp_WorldShift(float out[3]);   // fakehmd.c

static BYTE* g_exe;
static void (*g_log)(const char*, ...);
static CRITICAL_SECTION g_cs;
static volatile LONG g_want;

enum { M_LOOK, M_ROAM, M_FOLLOW, M_RETURN };
enum { G_IDLE, G_WAVE, G_FLY };
#pragma pack(push, 1)
typedef struct { float pos[3], vel[3], yaw, pitch, phase; BYTE gesture; } Look;       // all that is needed to draw one
typedef struct { UINT magic; UINT64 level; float room[4]; BYTE n; Look b[MAX_BOTS]; } BotsPkt;
#pragma pack(pop)
typedef struct {
    int alive, mode, who;
    Look s;
    float goal[3], eyes[3];      // where to, what to look at
    double until, seen, stuck, nextWave;
    float best;
    float moved, closest;        // for the log: metres flown, nearest the head came to a wall
    int through;                 // steps that went through one (should stay 0)
} Bot;
static Bot g_bot[MAX_BOTS];
// what the picture thread tells the game thread
static struct { int valid, theirs; double t; UINT64 level; float room[4], head[2][3], fwd[2][3]; } g_people;
#define TRAIL 256
static float g_trail[TRAIL][3];    // where the host has been: the way back
static int g_trailN;
static BotsPkt g_rx;
static double g_rxT;
static Look g_shown[MAX_BOTS];
static int g_shownN;
static volatile LONG g_hidden[MAX_BOTS];

static double Tick(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}
static float Rnd(float a, float b) { return a + (b - a) * rand() / (float)RAND_MAX; }
static float Len(const float* a) { return sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
static float Dist(const float* a, const float* b) { float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; return Len(d); }
static void QMul(float* o, const float* a, const float* b) {
    float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                  a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    memcpy(o, r, 16);
}
static void QRot(float* o, const float* q, const float* v) {
    float t[3] = {2 * (q[1] * v[2] - q[2] * v[1]), 2 * (q[2] * v[0] - q[0] * v[2]), 2 * (q[0] * v[1] - q[1] * v[0])};
    float r[3] = {v[0] + q[3] * t[0] + q[1] * t[2] - q[2] * t[1], v[1] + q[3] * t[1] + q[2] * t[0] - q[0] * t[2], v[2] + q[3] * t[2] + q[0] * t[1] - q[1] * t[0]};
    memcpy(o, r, 12);
}
// yaw about y, then pitch (up is positive); forward is +z
static void QLook(float* q, float yaw, float pitch) {
    float a[4] = {0, sinf(yaw / 2), 0, cosf(yaw / 2)}, b[4] = {-sinf(pitch / 2), 0, 0, cosf(pitch / 2)};
    QMul(q, a, b);
}

// ------------------------------------------------------------------ walls
typedef void(__fastcall* Ray_t)(void* physics, void* query);
typedef void*(__fastcall* Get_t)(void* handle);
int Bots_Ray(const float from[3], const float to[3], float hit[3], float normal[3]) {
    __declspec(align(16)) BYTE q[0x240];
    __declspec(align(16)) BYTE h[0x20];
    int r = -1;
    __try {
        BYTE* w = *(BYTE**)(g_exe + 0x14a73b0);
        w = w ? *(BYTE**)(w + 0xeec8) : NULL;
        if (!w) return -1;
        memcpy(h, w + 0x98, 0x18);
        void* phys = ((Get_t)(g_exe + 0x157e70))(h);
        if (!phys) return -1;
        memset(q, 0, sizeof(q));
        memcpy(q, from, 12);
        memcpy(q + 0xc, to, 12);
        *(UINT*)(q + 0x18) = 0xffffffff;
        *(void**)(q + 0x30) = ((void*(__fastcall*)(void))(g_exe + 0x8cde0))();
        ((void(__fastcall*)(void*, UINT))(g_exe + 0x8a070))(q + 0x20, 0);
        *(UINT64*)(q + 0x38) = 0x40;
        *(UINT*)(q + 0x6c) = 0x13;
        *(UINT*)(q + 0x80) = 0xffffffff;
        *(UINT*)(q + 0x84) = *(UINT*)(g_exe + 0xb91324);
        *(UINT*)(q + 0xa0) = 0xffffffff;
        *(UINT64*)(q + 0xa4) = 3;
        *(UINT*)(q + 0xb4) = 0xffffffff;
        ((Ray_t)(g_exe + 0x1bd050))(phys, q);
        r = *(int*)(q + 0x80) != -1;
        if (r) { memcpy(hit, q + 0x88, 12); if (normal) memcpy(normal, q + 0x94, 12); }
        static int told;
        if (*(UINT64*)(q + 0x28) && !told) { told = 1; LOG("bots: the ray keeps memory"); }
    } __except (EXCEPTION_EXECUTE_HANDLER) { static int n; if (n++ < 3) LOG("bots: ray faulted"); return -1; }
    return r;
}
static float g_shiftNow[3];
static volatile float g_sight = 6;
float Bots_Sight(void) { return g_sight; }
// How far it is free from a in direction d (at most far_), positions without the world shift.
static float Free(const float* a, const float* d, float far_, float* normal) {
    float f[3], t[3], h[3], l = Len(d);
    if (l < 1e-5f) return far_;
    for (int c = 0; c < 3; c++) { f[c] = a[c] + g_shiftNow[c]; t[c] = f[c] + d[c] / l * far_; }
    if (Bots_Ray(f, t, h, normal) != 1) return far_;
    return Dist(f, h);
}
static int Sees(const float* a, const float* b) {
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, l = Len(d);
    return l < 0.1f || Free(a, d, l, NULL) > l - 0.05f;
}

// ------------------------------------------------------------------ thinking
static void RoomDir(float* o, float x, float y, float z) { float v[3] = {x, y, z}; QRot(o, g_people.room, v); }
static int Spawn(Bot* b, int k, double now) {
    const float* h = g_people.head[0];
    float best = 0, at[3] = {0};
    for (int i = 0; i < 14; i++) {
        float a = Rnd(0, 6.283f), d[3];
        RoomDir(d, sinf(a), Rnd(-0.25f, 0.3f), cosf(a));
        float f = Free(h, d, 4, NULL), at_ = fminf(f - 0.75f, 2.6f);
        // rather not right in front of the host's eyes
        float l = Len(d), score = at_ - 0.7f * (d[0] * g_people.fwd[0][0] + d[1] * g_people.fwd[0][1] + d[2] * g_people.fwd[0][2]) / l + Rnd(0, 0.4f);
        if (at_ < 0.6f || score < best) continue;
        best = score;
        for (int c = 0; c < 3; c++) at[c] = h[c] + d[c] / l * at_;
    }
    if (best <= 0) return 0;
    memset(b, 0, sizeof(*b));
    b->alive = 1;
    memcpy(b->s.pos, at, 12);
    memcpy(b->goal, at, 12);
    b->s.phase = Rnd(0, 50);
    b->mode = M_LOOK;
    memcpy(b->eyes, h, 12);
    b->until = now + Rnd(2, 4);
    b->seen = b->stuck = now;
    b->nextWave = now + 0.8;
    b->closest = 9;
    LOG("bots: %d appears at %.2f %.2f %.2f", k + 1, at[0], at[1], at[2]);
    return 1;
}
static void NewGoal(Bot* b, double now) {
    const float* p = b->s.pos;
    float best = -1e9f;
    for (int i = 0; i < 14; i++) {
        float a = Rnd(0, 6.283f), d[3], at[3];
        RoomDir(d, sinf(a), Rnd(-0.45f, 0.45f), cosf(a));
        float l = Len(d), f = Free(p, d, 9, NULL), go = fminf(f - 0.8f, Rnd(2, 7));
        if (go < 0.5f) continue;
        for (int c = 0; c < 3; c++) at[c] = p[c] + d[c] / l * go;
        float home = Dist(at, g_people.head[0]), s = fminf(go, 4) + Rnd(0, 2) - (home > 9 ? (home - 9) * 1.5f : 0);
        if (s > best) { best = s; memcpy(b->goal, at, 12); }
    }
    b->mode = best > -1e8f ? M_ROAM : M_LOOK;
    b->until = now + (b->mode == M_ROAM ? 12 : 2);
    b->best = 1e9f;
    b->stuck = now;
}
static void Think(Bot* b, int k, float dt, double now) {
    float* p = b->s.pos;
    float home = Dist(p, g_people.head[0]), want[3] = {0}, top = 1.1f;
    if (home > 40) { b->alive = 0; return; }
    if (home < 3 || Sees(p, g_people.head[0])) b->seen = now;
    if (b->mode != M_RETURN && (home > 15 || now - b->seen > 25)) { b->mode = M_RETURN; b->until = now + 45; b->stuck = now; }
    switch (b->mode) {
    case M_LOOK:
        if (now > b->until) {
            float r = Rnd(0, 1);
            if (r < 0.22f) { b->mode = M_FOLLOW; b->who = g_people.theirs && Rnd(0, 1) < 0.5f; b->until = now + Rnd(8, 18); }
            else NewGoal(b, now);
        }
        break;
    case M_ROAM: {
        float d = Dist(p, b->goal);
        if (d < b->best - 0.1f) { b->best = d; b->stuck = now; }
        if (d < 0.35f || now > b->until || now - b->stuck > 2.5) {
            b->mode = M_LOOK;
            b->until = now + Rnd(1.5f, 6);
            int who = g_people.theirs && Rnd(0, 1) < 0.5f;
            if (Rnd(0, 1) < 0.45f) memcpy(b->eyes, g_people.head[who], 12);
            else { float a = Rnd(0, 6.283f), dir[3]; RoomDir(dir, sinf(a), Rnd(-0.4f, 0.4f), cosf(a)); for (int c = 0; c < 3; c++) b->eyes[c] = p[c] + dir[c] * 4; }
            memcpy(b->goal, p, 12);
        }
        break; }
    case M_FOLLOW: {
        const float* h = g_people.head[g_people.theirs ? b->who : 0];
        float d = Dist(p, h);
        memcpy(b->eyes, h, 12);
        for (int c = 0; c < 3; c++) b->goal[c] = d > 2.4f ? h[c] : p[c];
        top = 1.6f;
        if (now > b->until || (d > 2.4f && !Sees(p, h) && now - b->seen > 4)) { b->mode = M_LOOK; b->until = now + 1; }
        break; }
    case M_RETURN: {                             // back along where the host has flown
        int at = -1;
        if (Sees(p, g_people.head[0])) memcpy(b->goal, g_people.head[0], 12);
        else {
            static int turn; turn++;
            if ((turn & 7) == 0 || Dist(p, b->goal) < 0.5f) {
                for (int i = 0; i < TRAIL && i < g_trailN && at < 0; i += 2) {      // the newest place it can see
                    const float* t = g_trail[(g_trailN - 1 - i) % TRAIL];
                    if (Dist(p, t) < 12 && Sees(p, t)) at = (g_trailN - 1 - i) % TRAIL;
                }
                if (at >= 0) memcpy(b->goal, g_trail[at], 12);
            }
        }
        top = 2.4f;
        if (home < 5 && Sees(p, g_people.head[0])) { b->mode = M_LOOK; memcpy(b->eyes, g_people.head[0], 12); b->until = now + 2; b->nextWave = now + 0.5; }
        else if (now > b->until) { b->alive = 0; return; }
        break; }
    }
    float d[3] = {b->goal[0] - p[0], b->goal[1] - p[1], b->goal[2] - p[2]}, l = Len(d);
    if (l > 0.05f) for (int c = 0; c < 3; c++) want[c] = d[c] / l * fminf(top, l * 1.1f);
    // away from walls: the body hangs 1.5 m below the head
    static const struct { float x, y, z, keep; } feel[8] = {{1, 0, 0, 0.6f}, {-1, 0, 0, 0.6f}, {0, 0, 1, 0.6f}, {0, 0, -1, 0.6f}, {0, 1, 0, 0.35f}, {0, -1, 0, 1.45f}, {0.7f, -0.7f, 0, 0.6f}, {-0.7f, -0.7f, 0, 0.6f}};
    for (int i = 0; i < 8; i++) {
        float dir[3];
        RoomDir(dir, feel[i].x, feel[i].y, feel[i].z);
        float f = Free(p, dir, feel[i].keep, NULL);
        if (i < 5) b->closest = fminf(b->closest, f);
        if (f < feel[i].keep) for (int c = 0; c < 3; c++) want[c] -= dir[c] * (feel[i].keep - f) * (i == 5 ? 0.7f : 2.2f);
    }
    // and from people and each other
    for (int i = 0; i < 2 + MAX_BOTS; i++) {
        const float* o = i < 2 ? g_people.head[i] : g_bot[i - 2].s.pos;
        if (i == 1 ? !g_people.theirs : i >= 2 && (i - 2 == k || !g_bot[i - 2].alive)) continue;
        float e[3] = {p[0] - o[0], p[1] - o[1], p[2] - o[2]}, m = Len(e);
        if (m < 1.1f && m > 1e-3f) for (int c = 0; c < 3; c++) want[c] += e[c] / m * (1.1f - m) * 2.5f;
        if (i < 2 && m < 3.2f && m > 0.2f) {         // not between a player and what they look at
            const float* w = g_people.fwd[i];
            float along = (e[0] * w[0] + e[1] * w[1] + e[2] * w[2]) / m, s[3];
            if (along > 0.86f) {
                for (int c = 0; c < 3; c++) s[c] = e[c] / m - w[c] * along;
                float sl = Len(s);
                if (sl < 0.03f) { RoomDir(s, k & 1 ? 1.0f : -1.0f, 0.2f, 0); sl = Len(s); }
                for (int c = 0; c < 3; c++) want[c] += s[c] / sl * 1.3f * (3.2f - m) / 3.2f * (along - 0.86f) / 0.14f * 1.5f;
            }
        }
    }
    float acc = 2.2f * dt, dv[3], m;
    for (int c = 0; c < 3; c++) dv[c] = want[c] - b->s.vel[c];
    m = Len(dv);
    for (int c = 0; c < 3; c++) b->s.vel[c] += m > acc ? dv[c] / m * acc : dv[c];
    float speed = Len(b->s.vel), n[3];
    if (speed > 0.02f && Free(p, b->s.vel, 0.3f + speed * 0.25f, n) < 0.3f + speed * 0.25f) {       // slide along it
        float in = b->s.vel[0] * n[0] + b->s.vel[1] * n[1] + b->s.vel[2] * n[2];
        if (in < 0) for (int c = 0; c < 3; c++) b->s.vel[c] -= n[c] * in * 1.05f;
        else for (int c = 0; c < 3; c++) b->s.vel[c] *= 0.5f;
        speed = Len(b->s.vel);
        if (speed > 0.02f && Free(p, b->s.vel, 0.22f, NULL) < 0.22f) { memset(b->s.vel, 0, 12); speed = 0; }
    }
    float was[3];
    memcpy(was, p, 12);
    for (int c = 0; c < 3; c++) p[c] += b->s.vel[c] * dt;
    b->moved += speed * dt;
    if (speed > 0.01f && !Sees(was, p)) b->through++;
    // the head: where it flies, or what it looks at
    float inv[4] = {-g_people.room[0], -g_people.room[1], -g_people.room[2], g_people.room[3]}, to[3], v[3];
    int flying = speed > 0.35f && b->mode != M_FOLLOW;
    for (int c = 0; c < 3; c++) v[c] = flying ? b->s.vel[c] : b->eyes[c] - p[c];
    QRot(to, inv, v);
    if (Len(to) > 0.05f) {
        float ty = atan2f(to[0], to[2]), tp = atan2f(to[1], sqrtf(to[0] * to[0] + to[2] * to[2])), dy = remainderf(ty - b->s.yaw, 6.2831853f), kk = 1 - expf(-dt * 2.6f);
        b->s.yaw = remainderf(b->s.yaw + dy * kk, 6.2831853f);
        b->s.pitch += (fmaxf(-0.9f, fminf(0.9f, tp)) * (flying ? 0.6f : 1) - b->s.pitch) * kk;
    }
    b->s.phase += dt;
    if (now > b->nextWave + 2.4) b->nextWave = now + Rnd(18, 45);
    int near_ = home < 6 || (g_people.theirs && Dist(p, g_people.head[1]) < 6);
    b->s.gesture = now > b->nextWave && near_ && b->mode != M_ROAM ? G_WAVE : speed > 0.3f ? G_FLY : G_IDLE;
}

void Bots_Tick(void) {
    static double last, shiftT;
    static UINT64 level;
    static double levelT;
    double now = Tick();
    float dt = (float)(now - last);
    if (dt < 0.012f) return;
    last = now;
    dt = fminf(dt, 0.06f);
    static double nextSight;
    if (now > nextSight) {
        nextSight = now + 0.03;
        Mp_WorldShift(g_shiftNow);
        float e[3], d[3];
        EnterCriticalSection(&g_cs);
        int ok = g_people.valid && now - g_people.t < 0.5;
        memcpy(e, g_people.head[0], 12); memcpy(d, g_people.fwd[0], 12);
        LeaveCriticalSection(&g_cs);
        if (ok) g_sight = Free(e, d, 12, NULL);
    }
    static double nextSee;
    if (g_shownN && now > nextSee) {                 // both players: which of them stand behind a wall?
        nextSee = now + 0.08;
        Mp_WorldShift(g_shiftNow);
        EnterCriticalSection(&g_cs);
        for (int k = 0; k < g_shownN && k < MAX_BOTS; k++) {
            float a[3], b[3], down[3];
            memcpy(a, g_shown[k].pos, 12);
            RoomDir(down, 0, -0.75f, 0);
            for (int c = 0; c < 3; c++) b[c] = a[c] + down[c];
            InterlockedExchange(&g_hidden[k], g_people.valid && !Sees(g_people.head[0], a) && !Sees(g_people.head[0], b));
        }
        LeaveCriticalSection(&g_cs);
    }
    LONG want = g_want;
    if (!want && !g_bot[0].alive && !g_bot[1].alive && !g_bot[2].alive) return;
    MpStatus st;
    Mp_GetStatus(&st);
    float sh[3];
    Mp_WorldShift(sh);
    EnterCriticalSection(&g_cs);
    if (st.mode != 1) want = 0;
    if (memcmp(sh, g_shiftNow, 12)) { memcpy(g_shiftNow, sh, 12); shiftT = now; }
    if (g_people.valid && g_people.level != level) { level = g_people.level; levelT = now; }
    for (int k = want; k < MAX_BOTS; k++) g_bot[k].alive = 0;
    // not in the menu, and only when the world has come to rest
    if (g_people.valid && now - g_people.t < 0.5 && level && level != MENU_FINGERPRINT && now - shiftT > 1) {
        float* h = g_people.head[0];
        if (!g_trailN || Dist(g_trail[(g_trailN - 1) % TRAIL], h) > 0.6f) memcpy(g_trail[g_trailN++ % TRAIL], h, 12);
        for (int k = 0; k < want; k++) {
            if (g_bot[k].alive) Think(&g_bot[k], k, dt, now);
            else if (now - levelT > 3 + k) { static double next[MAX_BOTS]; if (now > next[k]) { next[k] = now + 1; Spawn(&g_bot[k], k, now); } }
        }
    }
    static double nextLog;
    if (now > nextLog) {
        nextLog = now + 15;
        for (int k = 0; k < MAX_BOTS; k++) if (g_bot[k].alive) LOG("bots: %d %s at %.1f %.1f %.1f, %.1f m from the host, flown %.0f m, closest to a wall %.2f m, through walls %d",
            k + 1, g_bot[k].mode == M_LOOK ? "looks around" : g_bot[k].mode == M_ROAM ? "roams" : g_bot[k].mode == M_FOLLOW ? "follows" : "comes back",
            g_bot[k].s.pos[0], g_bot[k].s.pos[1], g_bot[k].s.pos[2], Dist(g_bot[k].s.pos, g_people.head[0]), g_bot[k].moved, g_bot[k].closest, g_bot[k].through);
    }
    LeaveCriticalSection(&g_cs);
}

// ------------------------------------------------------------------ pictures
static void ToPose(const Look* b, const float room[4], UINT64 level, MpPose* o) {
    float t = b->phase, q[4], v[3];
    memset(o, 0, sizeof(*o));
    o->valid = 1;
    o->level = level;
    memcpy(o->room, room, 16);
    QLook(q, b->yaw + 0.05f * sinf(t * 0.7f), b->pitch + 0.03f * sinf(t * 0.9f + 1));
    QMul(o->head.rot, room, q);
    float bob[3] = {0, 0.025f * sinf(t * 1.1f), 0};
    QRot(v, room, bob);
    for (int c = 0; c < 3; c++) o->head.pos[c] = b->pos[c] + v[c];
    float body[4], by[4];
    QLook(by, b->yaw, 0);
    QMul(body, room, by);
    for (int s = 0; s < 2; s++) {
        float sg = s ? -1.0f : 1.0f, w = t * 1.3f + s * 1.7f;      // x is to the left
        float at[3] = {sg * (0.24f + 0.015f * sinf(w)), -0.45f + 0.02f * sinf(w * 0.8f), 0.27f + 0.02f * cosf(w)}, yaw = -sg * 0.15f, pitch = -0.35f + 0.06f * sinf(w), roll = 0;
        if (b->gesture == G_FLY) { at[0] = sg * 0.31f; at[1] = -0.55f; at[2] = 0.10f; pitch = -0.9f; }
        if (b->gesture == G_WAVE && s) { at[0] = -0.36f + 0.07f * sinf(t * 8); at[1] = 0.06f; at[2] = 0.25f; pitch = 1.2f; yaw = 0; roll = 0.35f * sinf(t * 8); }
        float hq[4], r[4] = {0, 0, sinf(roll / 2), cosf(roll / 2)}, z[4] = {0, 0, -sg * 0.0f, 1};
        (void)z;
        QLook(hq, yaw, pitch);
        QMul(hq, r, hq);
        QMul(o->hands[s].rot, body, hq);
        QRot(v, body, at);
        for (int c = 0; c < 3; c++) o->hands[s].pos[c] = o->head.pos[c] + v[c];
        float curl = b->gesture == G_WAVE && s ? -0.1f : 0.3f + 0.1f * sinf(w * 0.5f);
        o->curl[s][0] = o->curl[s][1] = curl; o->curl[s][2] = curl * 0.6f;
    }
}

int Bots_Hidden(int k) { return g_hidden[k]; }
int Bots_Frame(int host, const MpPose* ours, const MpPose* theirs, MpPose out[MAX_BOTS]) {
    static double last, nextSend;
    double now = Tick();
    float dt = (float)fmin(now - last, 0.1);
    last = now;
    int n = 0;
    BotsPkt p;
    EnterCriticalSection(&g_cs);
    g_people.valid = ours->valid; g_people.t = now; g_people.level = ours->level;
    memcpy(g_people.room, ours->room, 16);
    if (fabsf(ours->room[0]) + fabsf(ours->room[1]) + fabsf(ours->room[2]) + fabsf(ours->room[3]) < 0.5f) g_people.valid = 0;
    static const float ahead[3] = {0, 0, 1};
    memcpy(g_people.head[0], ours->head.pos, 12);
    QRot(g_people.fwd[0], ours->head.rot, ahead);
    g_people.theirs = theirs && theirs->level == ours->level;
    if (theirs) { memcpy(g_people.head[1], theirs->head.pos, 12); QRot(g_people.fwd[1], theirs->head.rot, ahead); }
    // everybody's shown place runs smoothly after the real one
    Look src[MAX_BOTS];
    float room[4];
    UINT64 level = ours->level;
    if (host) {
        for (int k = 0; k < MAX_BOTS; k++) if (g_bot[k].alive && level != MENU_FINGERPRINT) src[n++] = g_bot[k].s;
        memcpy(room, ours->room, 16);
        memset(&p, 0, sizeof(p));
        p.magic = BOTS_MAGIC; p.level = level; p.n = (BYTE)n;
        memcpy(p.room, room, 16);
        memcpy(p.b, src, n * sizeof(Look));
    } else if (now - g_rxT < 2 && g_rx.level == level && level != MENU_FINGERPRINT) {
        n = g_rx.n;
        memcpy(src, g_rx.b, sizeof(src));
        memcpy(room, g_rx.room, 16);
        float age = (float)fmin(now - g_rxT, 0.3);
        for (int k = 0; k < n; k++) { for (int c = 0; c < 3; c++) src[k].pos[c] += src[k].vel[c] * age; src[k].phase += age; }
    }
    LeaveCriticalSection(&g_cs);
    float k_ = 1 - expf(-dt * 12);
    for (int k = 0; k < n; k++) {
        Look* s = &g_shown[k];
        if (k >= g_shownN || Dist(s->pos, src[k].pos) > 1.5f) *s = src[k];
        for (int c = 0; c < 3; c++) s->pos[c] += (src[k].pos[c] - s->pos[c]) * k_;
        s->yaw = remainderf(s->yaw + remainderf(src[k].yaw - s->yaw, 6.2831853f) * k_, 6.2831853f);
        s->pitch += (src[k].pitch - s->pitch) * k_;
        s->phase = src[k].phase; s->gesture = src[k].gesture;
        memcpy(s->vel, src[k].vel, 12);
        ToPose(s, room, level, &out[k]);
    }
    g_shownN = n;
    static int sentAny;
    if (host && now > nextSend && (n || sentAny)) { nextSend = now + 0.05; sentAny = n; Mp_SendRaw(&p, (int)(offsetof(BotsPkt, b) + n * sizeof(Look))); }
    return n;
}

void Bots_Packet(const void* d, int n) {
    BotsPkt p;
    if (n < (int)offsetof(BotsPkt, b) || n > (int)sizeof(p)) return;
    memset(&p, 0, sizeof(p));
    memcpy(&p, d, n);
    if (p.n > MAX_BOTS || n != (int)(offsetof(BotsPkt, b) + p.n * sizeof(Look))) return;
    for (int k = 0; k < p.n; k++) for (int c = 0; c < 9; c++) if (!isfinite(((float*)&p.b[k])[c]) || fabsf(((float*)&p.b[k])[c]) > 1e6f) return;
    for (int c = 0; c < 4; c++) if (!isfinite(p.room[c]) || fabsf(p.room[c]) > 1.1f) return;
    EnterCriticalSection(&g_cs);
    if (!Mp_IsHost()) { g_rx = p; g_rxT = Tick(); }
    LeaveCriticalSection(&g_cs);
}

void Bots_Init(unsigned char* exe, void (*logfn)(const char*, ...)) { g_exe = exe; g_log = logfn; InitializeCriticalSection(&g_cs); srand(GetTickCount()); }
void Bots_Add(void) { if (g_want < MAX_BOTS) InterlockedIncrement(&g_want); LOG("bots: %ld wanted", g_want); }
void Bots_Remove(void) { if (g_want > 0) InterlockedDecrement(&g_want); LOG("bots: %ld wanted", g_want); }
int Bots_Count(void) { return Mp_IsHost() ? (int)g_want : Tick() - g_rxT < 2 ? g_rx.n : 0; }
