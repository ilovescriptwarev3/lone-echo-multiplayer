// Lone Echo multiplayer: story sync ("both hear Liv at the same moment", "both are in the same area").
//
// VOICE LINES. Every spoken line is started by the script node PlayDialogue:
//   start RVA 0x360ba0 (node, params), tick RVA 0x360f30 (-1 = still talking, 0 = done, 1 = scene aborted)
//   params {u64 actor, u64 component, u64 scene, char* text, u32 line}
//   node   {ctx, component reference at +8, dialogue scene system at +0x38, "seen playing" at +0x40}
// and goes out through RVA 0x360a90 (dialogue system, component index, line, text, time).
// The host keeps a numbered list of the lines it started. The client gets the list, plays a new line at once, and
// its own scripts follow: a line the host has not reached yet is held, one the host already played counts as
// said. So a client that is behind catches up line by line, one that is ahead waits, and nobody hears a line twice.
//
// ANSWERS. The node DialogueChoice (tick RVA 0x358880: node, params {u64 scene, float timeout, {text, ?}[5] at 0x10,
// count at 0x60}) waits until the scene system's "selected" field (+0x1a68) holds the id of one of its answers (node
// +0x30 + i * 0x38) and returns i. The host's answers travel in the same list as the lines; the client's node gets
// the host's answer selected, and presses on the client's own answer buttons do nothing in either game.
//
// AREAS. RVA 0xad830 (game, slot, file) loads saves/<slot>/<file>.radsave, but only works from the main menu, so a
// player who is in a level is taken there first. (Pausing also shows the menu level, but the story stays in memory.) When
// the client is in the main menu or in other levels than the host, or the host reloaded, the host's newest autosave
// is copied over and loaded from its own slot "mp_host", so the client's own saves are never touched.

// MISSED STEPS. The game autosaves at the story's checkpoints, both games within seconds of each other. When the host
// saved and the client did not, its story is stuck somewhere: it loads the host's save as well.

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mp_net.h"
#include "mp_anim.h"
#include "mp_menu.h"
#include "mp_story.h"
#include "mp_names.h"
#include "mp_hands.h"
#include "mp_expr.h"
int Mp_LevelHere(unsigned long long level);   // fakehmd.c
void MpEvents_NewStory(void);        // mp_events.c: our scripts start again from a save
int Mp_Together(void);              // fakehmd.c: both in the same levels

#define RVA_START 0x360ba0
#define RVA_TICK 0x360f30
#define RVA_PLAY 0x360a90
#define RVA_STOP 0x360b30
#define RVA_CHOICE 0x358880
#define RVA_SELECT 0x3812c0      // node DialogueSelectChoice (node, {u64 id})
#define SCENES_SELECTED 0x1a68
#define RVA_PLAYING 0xa4da80
#define RVA_SCENE_ON 0xa469a0
#define RVA_REF_SYSTEM 0x698c50
#define RVA_REF_INDEX 0x5006c0
#define RVA_REF_VALID 0x35c110
#define RVA_FIND_SPACE 0x2ddef0
#define RVA_FIND_SYSTEM 0xab240
#define RVA_LOAD 0xad830
#define RVA_RELOAD 0xb39a0
#define RVA_GAME_VTBL 0xb8e4b8
#define VT_UPDATE 33
#define VT_PAUSES 86             // the place in the frame where the game itself opens the pause menu ...
#define VT_IS_PAUSED 49
#define VT_STEP 87               // (game, step 0 / 1 / 2) runs the component systems
#define GAME_FLAGS 0x470         // bit 12: pause wanted
#define RVA_QUIT 0xaf5a0         // (game) back to the main menu
#define GAME_STATE 0x1b9c        // 1 or 2 = a menu is up (main or pause), 3 = playing, 4 and 5 = on the way
#define RVA_CLOCK 0x14a72f8      // the clock of the story; +0x38 = its speed, normally 1.0
#define CATCH_UP 2.0f            // a client that is behind runs this fast until it is level with the host
#define WAIT_UP 0.4f             // ... and this fast when it is ahead
#define FROZEN 0.02f             // ... and like this when the host pauses in the middle of a scene
#define GLOBAL_LEVEL 0x6113BD53BD411194ull   // in memory from the moment a story is loaded until it is left
#define GAME_SLOT 0x1c98
#define MP_SLOT "mp_host"

static const BYTE kStartPro[15] = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x81, 0xec, 0x40, 0x02, 0, 0};
static const BYTE kTickPro[14] = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x48, 0x89, 0x6c, 0x24, 0x20, 0x56, 0x57, 0x41, 0x56};
static const BYTE kPlayPro[15] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x44, 0x89, 0x44, 0x24, 0x18, 0x89, 0x54, 0x24, 0x10, 0x57};
static const BYTE kStopPro[14] = {0x44, 0x89, 0x44, 0x24, 0x18, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x20};
static const BYTE kLoadPro[18] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x81, 0xec, 0x20, 0x02, 0, 0};
static const BYTE kChoicePro[14] = {0x40, 0x53, 0x57, 0x41, 0x54, 0x48, 0x83, 0xec, 0x50, 0x33, 0xdb, 0x48, 0x8b, 0xf9};
static const BYTE kSelectPro[15] = {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20};
static const BYTE kReloadPro[20] = {0x4c, 0x8b, 0xdc, 0x53, 0x41, 0x57, 0x48, 0x81, 0xec, 0x88, 0x04, 0, 0,
                                    0x48, 0x8b, 0x81, 0x70, 0x04, 0, 0};

typedef void(__fastcall* Start_t)(BYTE* n, UINT64* p);
typedef INT64(__fastcall* Tick_t)(BYTE* n, UINT64* p);
typedef void(__fastcall* Play_t)(BYTE* cs, UINT idx, UINT line, const char* text, float dt);
typedef void(__fastcall* Stop_t)(BYTE* cs, UINT idx, UINT line);
typedef int(__fastcall* Playing_t)(BYTE* cs, UINT idx, UINT line);
typedef int(__fastcall* SceneOn_t)(BYTE* scenes, UINT64 scene);
typedef BYTE*(__fastcall* RefSystem_t)(void* ref);
typedef int(__fastcall* RefValid_t)(void* ref);
typedef void*(__fastcall* RefIndex_t)(void* ref, UINT* idx);
typedef BYTE*(__fastcall* Find_t)(BYTE* where, UINT64 name);
typedef void(__fastcall* Load_t)(BYTE* game, const char* slot, const char* file);
typedef void(__fastcall* Reload_t)(BYTE* game, int last);
typedef int(__fastcall* GameFn_t)(BYTE* game);
typedef UINT64(__fastcall* Update_t)(BYTE* game, UINT64 b, UINT64 c, UINT64 d);
static Start_t g_startT;
static Tick_t g_tickT;
static Play_t g_playT;
static Stop_t g_stopT;
static Load_t g_loadT;
static Tick_t g_choiceT;
static Start_t g_selectT;
static Reload_t g_reloadT;
static Update_t g_updateT, g_pausesT, g_stepT;
static BYTE* g_exe;
static BYTE* g_game;
static void (*g_log)(const char*, ...);
static CRITICAL_SECTION g_cs;
static int g_noSaves;            // tests: act as if this game never saved
static int g_voiceOn = 1, g_followOn = 1, g_catchUp = 1;
static __declspec(thread) int t_noPlay;     // start a node without its sound
static __declspec(thread) int t_ours;       // this call comes from us, not from a script

#define FN(type, rva) ((type)(g_exe + (rva)))
#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

// ------------------------------------------------------------------ packets
#define STORY_MAGIC 0x594D454C   // 'LEMY'
enum { P_STATE = 1, P_LINES, P_ACK, P_WANT, P_CHUNK, P_EVENTS, P_EVACK };
#define MAX_LINES 16384          // of one epoch; the whole game has a few thousand
#define CHUNK 1000
#define MAX_CHUNKS 8192          // 8 MB
#define MAX_LEVELS 32
#pragma pack(push, 1)
typedef struct { UINT magic; BYTE type, host; UINT session; } Hdr;
typedef struct {
    Hdr h;
    UINT epoch, saveSize, saveCrc;
    UINT base;                          // lines up to here were said before that save
    UINT evBase, evCount;               // the same for events, and how many there are
    float since;                        // s since the moment that save is from (it was written or loaded then)
    float saveAge;                      // s since the game itself saved in this epoch, < 0 = not yet
    BYTE saveOk, paused, nLevels;       // paused: shows the menu level, but the story is still in memory
    UINT64 levels[MAX_LEVELS];
} StatePkt;
typedef struct {
    UINT seq, ageMs;
    BYTE stop;                          // 0 a line starts, 1 it is stopped, 2 an answer was picked (line = which)
    UINT64 actor, comp, scene, space, system, recActor, recComp;
    UINT line;
    unsigned short idx;
} Line;
typedef struct { UINT seq, line, ageMs; BYTE fromClient; UINT64 m[7]; } Ev;     // line: how many lines the host had said by then
#define EVS_PER_PKT 15
typedef struct { Hdr h; UINT epoch; BYTE n; Ev e[EVS_PER_PKT]; } EventsPkt;
#define LINES_PER_PKT 14
typedef struct { Hdr h; UINT epoch; BYTE n; Line l[LINES_PER_PKT]; } LinesPkt;
typedef struct { Hdr h; UINT epoch, got; } AckPkt;
typedef struct { Hdr h; UINT crc, first; BYTE missing[128]; } WantPkt;   // bit k = chunk first+k is missing
typedef struct { Hdr h; UINT crc, index; unsigned short n; BYTE d[CHUNK]; } ChunkPkt;
#pragma pack(pop)

static UINT g_session;                      // ours; a restarted game starts a new list
#define MISSED_AFTER 75.0f       // s
static int g_isHost, g_connected;
void Mp_GameMid(void);              // ... and things that scripts move
void Mp_GameTick(void);             // fakehmd.c: loose objects
double MpLoadingSince(void);        // fakehmd.c: when the engine last started or finished loading a level
static volatile LONG g_story;      // a story is in memory (playing or paused)
static double g_lastConnect;

// ---- lines. Host: what we started. Client: what the host started.
typedef struct { Line l; double t; int used, played; } Entry;   // used: 0 no, 1 our scripts had it, 2 older than our save
#define BEFORE_SAVE 2
#define SAVE_OVERLAP 40          // lines before the save that are still looked at
static Entry g_lines[MAX_LINES];
// ---- events, the same way
#define MAX_EVS 65536
static struct { Ev e; double t; } g_evs[MAX_EVS];
static UINT g_nEvs, g_evAcked, g_evBase;
static UINT g_evDone;                       // client: played up to here
static UINT g_evMine;                       // client: our own ones up to here have to be played again (we loaded a save)
static double g_evPlayed, g_evStuck;
static double g_lag;                        // client: age of what our story is at, gets smaller while we catch up
static int g_lagInit;                       // a save has been loaded: how far behind are we?
static UINT g_nLines;                       // seq = index + 1; the list restarts with every epoch
static UINT g_acked;
static UINT g_epoch = 1;                    // host: counts loads. client: the host's
static double g_epochT;
static UINT g_base;
static double g_savedT;                     // when this game last saved by itself, 0 = not since the last load
static struct { UINT session, epoch; int valid; StatePkt s; double t; UINT64 fp; double fpT, pausedT; } g_rem;

// ---- save transfer
static BYTE* g_file; static UINT g_fileSize, g_fileCrc;            // host: what we serve
static FILETIME g_fileTime; static char g_filePath[MAX_PATH];
static char g_loadedFile[64];
static WantPkt g_want; static double g_wantT;
static BYTE *g_in, *g_inHave; static UINT g_inSize, g_inCrc, g_inGot;   // client: what we are fetching
static UINT g_loadedCrc, g_followEpoch;
static int g_loadNow; static double g_loadT0;
static char g_testSlot[64], g_testFile[64]; static int g_testLoad;
static char g_status[96];
static UINT64 g_level; static double g_levelT;
static UINT64 g_levels[MAX_LEVELS]; static int g_nLevels;

static double Tick(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}
// cs held. Levels stream in and out a little earlier or later in each game: the same area if most of them are shared.
static int SameArea(void) {
    if (!g_rem.valid) return 0;
    if (g_rem.fp == g_level) return 1;
    if (g_level == MENU_FINGERPRINT || g_rem.fp == MENU_FINGERPRINT || !g_nLevels || !g_rem.s.nLevels) return 0;
    int both = 0;
    for (int i = 0; i < g_nLevels; i++)
        for (int k = 0; k < g_rem.s.nLevels; k++) both += g_levels[i] == g_rem.s.levels[k];
    return both * 10 >= (g_nLevels + g_rem.s.nLevels - both) * 6;
}
static UINT Crc(const BYTE* p, UINT n) {
    static UINT tab[256];
    if (!tab[1]) for (UINT i = 0; i < 256; i++) { UINT c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; }
    UINT c = ~0u;
    while (n--) c = tab[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
static void Head(Hdr* h, int type) { h->magic = STORY_MAGIC; h->type = (BYTE)type; h->host = (BYTE)g_isHost; h->session = g_session; }

// ------------------------------------------------------------------ voice lines
static int Same(const Line* a, const UINT64* p) {
    return a->actor == p[0] && a->comp == p[1] && a->scene == p[2] && a->line == (UINT)p[4];
}
// cs held. A line of the host that this game's scripts have not taken yet.
static Entry* Untaken(const UINT64* p) {
    // first what is new, then what was said shortly before the save we started from: the save may begin a scene again
    for (int old = 0; old <= BEFORE_SAVE; old += BEFORE_SAVE)
        for (UINT i = 0; i < g_nLines; i++)
            if (!g_lines[i].l.stop && g_lines[i].used == old && Same(&g_lines[i].l, p)) return &g_lines[i];
    return NULL;
}
static int Following(void) { return g_voiceOn && !g_isHost && g_connected && g_rem.valid && (g_rem.fp != MENU_FINGERPRINT || g_rem.s.paused) && g_level != MENU_FINGERPRINT; }

#define MAX_HELD 64
typedef struct { BYTE* n; UINT64 p[5]; double since, seen; UINT lines; } Held;
static Held g_held[MAX_HELD];
typedef struct { BYTE* n; double t; } Young;      // nodes whose sound we have only just started
static Young g_young[32];
static BYTE* g_scenes;
static double g_tickT0;
static double g_behind;           // s of story still to catch up; negative = this game is ahead
// cs held. Reminders that are said again and again are not progress.
static int Repeated(const Entry* e) {
    for (const Entry* q = g_lines; q < e; q++) if (!q->l.stop && q->l.line == e->l.line && q->l.scene == e->l.scene) return 1;
    return 0;
}
static void Behind(const Entry* e, double s) {
    if (Repeated(e)) return;
    g_behind = s > 1.5 && s < 900 ? min(s - 0.7, 40.0) : s < -0.7 ? max(s, -60.0) : 0;
}
static Held* FindHeld(BYTE* n) { for (int i = 0; i < MAX_HELD; i++) if (g_held[i].n == n) return &g_held[i]; return NULL; }

// {actor, component} of a dialogue component; 0 when the index is not one
static int Record(BYTE* cs, UINT idx, UINT64* actor, UINT64* comp) {
    __try {
        UINT e = *(unsigned short*)(*(BYTE**)(cs + 0xb8) + (idx & 0xffff) * 4);
        if (e == 0xffff) return 0;
        BYTE* ent = *(BYTE**)(cs + 0xe8) + e * 0x30;
        BYTE* rec = **(BYTE***)(cs + 0xa8) + (*(UINT64*)ent << 6);
        *actor = *(UINT64*)(rec + 0x20);
        *comp = *(UINT64*)(rec + 0x28);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int NodeLine(BYTE* n, UINT64* p, Line* l, BYTE** csOut) {
    int ok = 0;
    __try {
        if (*(BYTE**)(n + 0x38) && FN(SceneOn_t, RVA_SCENE_ON)(*(BYTE**)(n + 0x38), p[2]) && FN(RefValid_t, RVA_REF_VALID)(n + 8)) {
            BYTE* cs = FN(RefSystem_t, RVA_REF_SYSTEM)(n + 8);
            UINT idx = 0;
            FN(RefIndex_t, RVA_REF_INDEX)(n + 8, &idx);
            memset(l, 0, sizeof(*l));
            l->actor = p[0]; l->comp = p[1]; l->scene = p[2]; l->line = (UINT)p[4];
            l->space = *(UINT64*)(n + 0x10);
            l->system = *(UINT64*)(n + 0x18);
            l->idx = (unsigned short)idx;
            *csOut = cs;
            ok = cs && Record(cs, idx, &l->recActor, &l->recComp);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

static void HostAdd(const Line* l) {
    EnterCriticalSection(&g_cs);
    if (g_nLines < MAX_LINES) {
        Entry* e = &g_lines[g_nLines++];
        memset(e, 0, sizeof(*e));
        e->l = *l;
        e->l.seq = g_nLines;
        e->t = Tick();
    }
    LeaveCriticalSection(&g_cs);
}

// Start the node, but without its sound: the host's line is (or was) already playing here.
static void Shadow(BYTE* n, UINT64* p) {
    t_noPlay++;
    g_startT(n, p);
    t_noPlay--;
    *(int*)(n + 0x40) = 1;     // "seen playing": it is done as soon as the sound is not playing any more
}

static void __fastcall Hook_Start(BYTE* n, UINT64* p) {
    int follow = Following(), take = 0;
    double now = Tick(), age = 0;
    if (g_isHost || !follow) {
        g_startT(n, p);
        Line l; BYTE* cs;
        if (g_isHost && g_voiceOn && NodeLine(n, p, &l, &cs)) HostAdd(&l);
        return;
    }
    EnterCriticalSection(&g_cs);
    Held* h = FindHeld(n);
    if (h) h->n = NULL;
    Entry* e = Untaken(p);
    if (e) { e->used = take = 1; age = now - e->t; Behind(e, age); if (!Repeated(e)) g_lag = age > 1.5 ? age : 0; }
    else if ((h = FindHeld(NULL)) != NULL) {
        h->n = n; memcpy(h->p, p, sizeof(h->p)); h->since = h->seen = now; h->lines = g_nLines;
    }
    if (take) for (int i = 0, k = 0; i < 32 && !k; i++) if (now - g_young[i].t > 1) { g_young[i].n = n; g_young[i].t = age < 0.5 ? now : 0; k = 1; }
    LeaveCriticalSection(&g_cs);
    if (take) {
        LOG("story: line %08X: the host said it %.1f s ago", (UINT)p[4], age);
        Shadow(n, p);
    } else if (h) LOG("story: line %08X: waiting for the host", (UINT)p[4]);
    else g_startT(n, p);
}

#define HOLD_MAX 60.0      // s: the host never says it (another branch, a reminder): go on without the sound
#define HOLD_PASSED 8.0    // s: ... or it already went on with other lines

static INT64 __fastcall Hook_Tick(BYTE* n, UINT64* p) {
    double now = Tick();
    int act = 0;     // 1 take the host's line, 2 play it ourselves, 3 skip, 4 keep waiting
    double waited = 0;
    EnterCriticalSection(&g_cs);
    if (*(BYTE**)(n + 0x38)) g_scenes = *(BYTE**)(n + 0x38);
    Held* h = FindHeld(n);
    if (h) {
        h->seen = now;
        waited = now - h->since;
        Entry* e = Untaken(p);
        if (g_scenes && !FN(SceneOn_t, RVA_SCENE_ON)(g_scenes, p[2])) act = 5;   // the scene was called off
        else if (g_level == MENU_FINGERPRINT || g_loadNow) act = 4;     // we have paused or are leaving
        else if (!Following()) act = 2;
        else if (e) { e->used = 1; act = 1; g_lag = 0; }
        else if (waited > HOLD_MAX || (waited > HOLD_PASSED && g_nLines > h->lines)) act = 3;
        else act = 4;
        if (g_rem.s.paused) h->since += min(now - g_tickT0, 0.2);   // the host's break does not count
        g_tickT0 = now;
        if (act != 4) h->n = NULL;
    }
    int young = 0;
    for (int i = 0; i < 32; i++) if (g_young[i].n == n && now - g_young[i].t < 0.6) young = 1;
    LeaveCriticalSection(&g_cs);
    if (act == 4) return -1;
    if (act == 5) return 1;
    if (act == 3) { LOG("story: line %08X: the host skipped it (%.0f s)", (UINT)p[4], waited); return 0; }
    if (act == 2) { LOG("story: line %08X: playing it alone", (UINT)p[4]); g_startT(n, p); }
    if (act == 1) {
        LOG("story: line %08X: together with the host after waiting %.1f s", (UINT)p[4], waited);
        EnterCriticalSection(&g_cs);
        for (int i = 0; i < 32; i++) if (now - g_young[i].t > 1) { g_young[i].n = n; g_young[i].t = now; break; }
        LeaveCriticalSection(&g_cs);
        Shadow(n, p);
        young = 1;
    }
    INT64 r = g_tickT(n, p);
    return young && r == 0 ? -1 : r;
}

// ------------------------------------------------------------------ answers
static int g_testAnswer = -1;       // tests: press this answer
static double g_askT;              // the same in the host's own game
static double g_choiceOpenT;       // when an answer node of this game last waited
static UINT64 TextHash(const char* t) {
    UINT64 h = 0xcbf29ce484222325ull;
    __try { for (int i = 0; t && t[i] && i < 400; i++) h = (h ^ (BYTE)t[i]) * 0x100000001b3ull; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return h;
}
typedef struct { UINT64 scene; float timeout; UINT pad; struct { const char* text; UINT64 x; } a[5]; UINT64 count; } ChoiceP;
#define ANSWER_ID(n, i) (*(UINT64*)((n) + 0x30 + (i) * 0x38))
#define ANSWER_ON(n, i) (*(INT64*)((n) + 0x38 + (i) * 0x38) != -1)

static INT64 __fastcall Hook_Choice(BYTE* n, UINT64* params) {
    ChoiceP* p = (ChoiceP*)params;
    UINT count = (UINT)p->count;
    if (count > 5 || !g_voiceOn) return g_choiceT(n, params);
    int alone_ = !g_isHost && !Following();
    if (g_testAnswer >= 0 && (UINT)g_testAnswer < count && ANSWER_ON(n, g_testAnswer) && *(BYTE**)(n + 0x128))
        *(UINT64*)(*(BYTE**)(n + 0x128) + SCENES_SELECTED) = ANSWER_ID(n, g_testAnswer);
    if (g_isHost || alone_) {
        g_askT = Tick();
        INT64 r = g_choiceT(n, params);
        if (r >= 0 && r < count) {
            Line l;
            memset(&l, 0, sizeof(l));
            l.stop = 2; l.scene = p->scene; l.line = (UINT)r; l.actor = TextHash(p->a[r].text);
            if (g_isHost) HostAdd(&l);
            g_testAnswer = -1;
            LOG("story: answer %lld in scene %016llX: %.60s", r, p->scene, p->a[r].text ? p->a[r].text : "");
        }
        return r;
    }
    static BYTE* waitN; static double waitT; static UINT waitLines;
    BYTE* scenes = *(BYTE**)(n + 0x128);
    double now = Tick();
    int pick = -1;
    EnterCriticalSection(&g_cs);
    g_choiceOpenT = now;
    if (waitN != n || now - waitT > 600) { waitN = n; waitT = now; waitLines = g_nLines; LOG("story: scene %016llX asks for an answer", p->scene); }
    for (UINT j = 0; j < 2 * g_nLines && pick < 0; j++) {
        Entry* e = &g_lines[j % g_nLines];
        if (e->l.stop != 2 || e->used != (j < g_nLines ? 0 : BEFORE_SAVE) || e->l.scene != p->scene) continue;
        for (UINT k = 0; k < count; k++) if (ANSWER_ON(n, k) && TextHash(p->a[k].text) == e->l.actor) pick = k;
        if (pick < 0 && e->l.line < count && ANSWER_ON(n, e->l.line)) pick = e->l.line;
        e->used = 1;
    }
    int alone = pick < 0 && now - waitT > 90 && g_nLines > waitLines + 3;      // the host's story went on without it
    LeaveCriticalSection(&g_cs);
    if (pick >= 0) {
        LOG("story: the host's answer %d: %.60s", pick, p->a[pick].text ? p->a[pick].text : "");
        if (scenes) *(UINT64*)(scenes + SCENES_SELECTED) = ANSWER_ID(n, pick);
        waitN = NULL;
        return g_choiceT(n, params);
    }
    if (alone) return g_choiceT(n, params);
    if (scenes) for (UINT k = 0; k < count; k++) if (ANSWER_ON(n, k) && *(UINT64*)(scenes + SCENES_SELECTED) == ANSWER_ID(n, k)) *(INT64*)(scenes + SCENES_SELECTED) = -1;
    ChoiceP c = *p;
    c.timeout = 0;                 // no answer by itself either
    return g_choiceT(n, (UINT64*)&c);
}
// An answer button was pressed.
static void __fastcall Hook_Select(BYTE* n, UINT64* p) {
    if (!g_isHost && g_voiceOn && Following()) {
        MpEvents_DropHeld();       // the press must not reach the host's buttons either
        LOG("story: answer button pressed here: the host decides");
        return;
    }
    g_selectT(n, p);
}
// The dialogue window shows the lines of all scenes that run: scene system +0x1b0, 0x278 bytes each (first the scene),
// how many at +0x1a60; lines from +0x1e0 on, 0x20 bytes each {scene, text, id, ...}, how many at +0x320.
int MpStory_PickLine(int i) {
    int n = 0;
    if (Following()) { LOG("story: line %d picked here: the host decides", i + 1); return 0; }
    __try {
        BYTE* s = g_scenes;
        for (UINT k = 0; s && k < *(UINT*)(s + 0x1a60) && k < 10; k++)
            for (UINT j = 0; j < *(UINT*)(s + k * 0x278 + 0x320) && j < 10; j++, n++) {
                BYTE* l = s + k * 0x278 + 0x1e0 + j * 0x20;
                LOG("story: line %d %s: %.60s", n + 1, n == i ? "(picked)" : "", *(char**)(l + 8) ? *(char**)(l + 8) : "");
                if (n == i) { FN(void(__fastcall*)(BYTE*, UINT64), 0xa472e0)(s, *(UINT64*)(l + 0x10)); return 1; }
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("story: picking a line faulted"); }
    if (n <= i) LOG("story: line %d picked, but there are only %d", i + 1, n);
    return 0;
}
int MpStory_ChoiceOpen(void) { return !g_isHost && Tick() - g_choiceOpenT < 0.5; }

static void __fastcall Hook_Play(BYTE* cs, UINT idx, UINT line, const char* text, float dt) {
    if (t_noPlay) return;
    g_playT(cs, idx, line, text, dt);
}

// A script stops a line. Host: tell the client. Client: not while the host is still saying it.
static void __fastcall Hook_Stop(BYTE* cs, UINT idx, UINT line) {
    if (!t_ours && g_voiceOn) {
        UINT64 a, c;
        int on = 0;
        __try { on = FN(Playing_t, RVA_PLAYING)(cs, idx, line); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (on && Record(cs, idx, &a, &c)) {
            Line l;
            int have = 0;
            EnterCriticalSection(&g_cs);
            for (UINT i = g_nLines; i-- > 0;)
                if (g_lines[i].l.line == line && g_lines[i].l.recActor == a && g_lines[i].l.recComp == c) {
                    have = !g_lines[i].l.stop && Tick() - g_lines[i].t < 60;
                    l = g_lines[i].l;
                    break;
                }
            LeaveCriticalSection(&g_cs);
            if (have && g_isHost) { l.stop = 1; HostAdd(&l); }
            else if (have && Following()) return;
        }
    }
    g_stopT(cs, idx, line);
}

// Client, game thread: say or stop a line the host just did.
static void DoLine(const Line* l) {
    __try {
        BYTE* space = FN(Find_t, RVA_FIND_SPACE)(g_game, l->space);
        BYTE* cs = space ? FN(Find_t, RVA_FIND_SYSTEM)(space, l->system) : NULL;
        if (!cs) { LOG("story: line %08X: level %016llX is not loaded here", l->line, l->space); return; }
        UINT64 a, c;
        int idx = -1;
        if (Record(cs, l->idx, &a, &c) && a == l->recActor && c == l->recComp) idx = l->idx;
        for (int i = 0; i < 1024 && idx < 0; i++)
            if (Record(cs, i, &a, &c) && a == l->recActor && c == l->recComp) idx = i;
        if (idx < 0) { LOG("story: line %08X: its speaker is not here", l->line); return; }
        t_ours++;
        if (l->stop == 1) g_stopT(cs, idx, l->line);
        else if (!FN(Playing_t, RVA_PLAYING)(cs, idx, l->line)) g_playT(cs, idx, l->line, NULL, 0);
        t_ours--;
        LOG("story: %s line %08X with the host (%u ms on the way)", l->stop ? "stopped" : "started", l->line, l->ageMs);
    } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("story: line %08X faulted", l->line); }
}

static void ResetLines(void) {   // cs held
    g_nLines = g_acked = g_base = 0;
    g_nEvs = g_evAcked = g_evBase = g_evDone = g_evMine = 0;
    memset(g_held, 0, sizeof(g_held));
    g_behind = 0;
}

// ------------------------------------------------------------------ loading
static void NewEpoch(const char* why, const char* file) {
    EnterCriticalSection(&g_cs);
    if (g_isHost || !g_connected) {
        double t = Tick();
        if (t - g_epochT > 3) { g_epoch++; ResetLines(); g_savedT = 0; }
        g_epochT = t;
        lstrcpynA(g_loadedFile, file ? file : "", sizeof(g_loadedFile));
    } else {                       // the client died or loaded: its scripts say everything again
        g_epochT = Tick();
        g_savedT = 0;
        g_loadedCrc = 0;
        for (UINT i = 0; i < g_nLines; i++) g_lines[i].used = i < g_rem.s.base ? BEFORE_SAVE : 0;
        g_evDone = min(g_rem.s.evBase, g_nEvs); g_evMine = g_rem.s.evCount; g_evPlayed = 0;
        memset(g_held, 0, sizeof(g_held));
    }
    LeaveCriticalSection(&g_cs);
    LOG("story: %s", why);
}
static void __fastcall Hook_Load(BYTE* game, const char* slot, const char* file) {
    char s[200];
    _snprintf_s(s, sizeof(s), _TRUNCATE, "loading save %.60s / %.60s", slot, file);
    NewEpoch(s, file);
    g_loadT(game, slot, file);
}
static void __fastcall Hook_Reload(BYTE* game, int last) {
    NewEpoch(last ? "starting from the last checkpoint" : "restarting the level", last ? "autosave" : NULL);
    g_reloadT(game, last);
}

static int SavePath(char* out, const char* slot, const char* file) {   // <game>\_local\saves\<slot>\<file>.radsave
    char p[MAX_PATH];
    GetModuleFileNameA(NULL, p, sizeof(p));
    for (int i = 0; i < 3; i++) { char* b = strrchr(p, '\\'); if (!b) return 0; *b = 0; }
    return _snprintf_s(out, MAX_PATH, _TRUNCATE, file ? "%s\\_local\\saves\\%s\\%s.radsave" : "%s\\_local\\saves\\%s", p, slot, file) > 0;
}

// Host: keep the newest save that belongs to what we are playing now in memory. cs NOT held.
static void ReadSave(void) {
    char slot[64] = "", path[MAX_PATH], file[64];
    if (!g_game) return;
    __try { lstrcpynA(slot, (char*)g_game + GAME_SLOT, sizeof(slot)); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!slot[0] || strpbrk(slot, "\\/:")) return;
    WIN32_FILE_ATTRIBUTE_DATA a, b;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG sinceLoad = (ULONGLONG)((Tick() - g_epochT) * 1e7), nowFt = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    // the newest save written since the last load: "autosave", "begin_thread" at the start of a new game, or named
    // after a mission ("calibrations__interrupted")
    ULONGLONG newest = nowFt - sinceLoad;
    int have = 0;
    char dir[MAX_PATH], pat[MAX_PATH + 16];
    WIN32_FIND_DATAA fd;
    file[0] = 0;
    SavePath(dir, slot, NULL);
    _snprintf_s(pat, sizeof(pat), _TRUNCATE, "%s\\*.radsave", dir);
    HANDLE ff = FindFirstFileA(pat, &fd);
    if (ff != INVALID_HANDLE_VALUE) {
        do {
            ULONGLONG w = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            size_t n = strlen(fd.cFileName);
            if (w <= newest || n < 9 || n > 60 || _stricmp(fd.cFileName + n - 8, ".radsave")) continue;
            newest = w;
            memcpy(file, fd.cFileName, n - 8);
            file[n - 8] = 0;
            have = 1;
        } while (FindNextFileA(ff, &fd));
        FindClose(ff);
    }
    if (have) {
        double t = Tick() - (double)(LONGLONG)(nowFt - newest) / 1e7;
        EnterCriticalSection(&g_cs);
        if (t - g_epochT > 3 && t - g_savedT > 1 && !g_noSaves) {
            g_savedT = t;
            if (g_isHost) {
                for (g_base = g_nLines; g_base && g_lines[g_base - 1].t > t; g_base--) {}
                for (g_evBase = g_nEvs; g_evBase && g_evs[g_evBase - 1].t > t; g_evBase--) {}
            }
            LOG("story: the game saved (%s)", file);
        }
        LeaveCriticalSection(&g_cs);
    }
    if (!g_isHost) return;
    if (!have) {                                       // not saved since the load: what was loaded counts
        lstrcpynA(file, g_loadedFile, sizeof(file));
        have = file[0] && !strpbrk(file, "\\/:") && SavePath(path, slot, file) && GetFileAttributesExA(path, GetFileExInfoStandard, &a);
    } else have = SavePath(path, slot, file) && GetFileAttributesExA(path, GetFileExInfoStandard, &a);
    if (!have) {
        EnterCriticalSection(&g_cs); g_fileSize = 0; g_filePath[0] = 0; LeaveCriticalSection(&g_cs);
        return;
    }
    if (!strcmp(path, g_filePath) && !memcmp(&a.ftLastWriteTime, &g_fileTime, 8)) return;
    if (a.nFileSizeHigh || !a.nFileSizeLow || a.nFileSizeLow > CHUNK * MAX_CHUNKS) return;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;             // being written: next time
    BYTE* d = (BYTE*)malloc(a.nFileSizeLow);
    DWORD got = 0;
    int ok = d && ReadFile(f, d, a.nFileSizeLow, &got, NULL) && got == a.nFileSizeLow && GetFileAttributesExA(path, GetFileExInfoStandard, &b) &&
             !memcmp(&a.ftLastWriteTime, &b.ftLastWriteTime, 8) && a.nFileSizeLow == b.nFileSizeLow;
    CloseHandle(f);
    if (!ok) { free(d); return; }
    EnterCriticalSection(&g_cs);
    BYTE* old = g_file;
    g_file = d; g_fileSize = got; g_fileCrc = Crc(d, got); g_fileTime = a.ftLastWriteTime;
    lstrcpynA(g_filePath, path, sizeof(g_filePath));
    LeaveCriticalSection(&g_cs);
    free(old);
    LOG("story: the other player can join from %s (%u KB)", file, got / 1024);
}

static int WriteSave(void) {
    char dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH + 8];
    if (!SavePath(dir, MP_SLOT, NULL) || !SavePath(path, MP_SLOT, "autosave")) return 0;
    CreateDirectoryA(dir, NULL);
    _snprintf_s(tmp, sizeof(tmp), _TRUNCATE, "%s.tmp", path);
    HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { LOG("story: cannot write the host's save (%lu)", GetLastError()); return 0; }
    DWORD w = 0;
    int ok = WriteFile(f, g_in, g_inSize, &w, NULL) && w == g_inSize;
    CloseHandle(f);
    return ok && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

// Client, every frame: do we have to be somewhere else?
static void Follow(double now) {
    static double diffT;
    EnterCriticalSection(&g_cs);
    int paused = g_level == MENU_FINGERPRINT && g_story;
    int hostStory = g_rem.valid && now - g_rem.t < 3 && g_rem.fp && g_rem.fp != MENU_FINGERPRINT;
    int calm = hostStory && now - g_rem.fpT > 3 && now - g_levelT > 6 && now - g_loadT0 > 20 && now - MpLoadingSince() > 3;
    int same = SameArea();
    if (!hostStory || same) diffT = now;
    if (g_rem.valid && same && !g_followEpoch && g_level != MENU_FINGERPRINT) g_followEpoch = g_rem.epoch;        // we met in the same place
    int reloaded = g_followEpoch && g_rem.epoch != g_followEpoch;
    int inMenu = g_level == MENU_FINGERPRINT && !g_story;
    if (g_level == MENU_FINGERPRINT && !inMenu) { diffT = now; calm = 0; }           // our player has paused
    // the host's game saved and ours did not: we missed a step of the story
    double hostSaved = g_rem.t - g_rem.s.saveAge;
    int missed = g_rem.s.saveAge > MISSED_AFTER && !inMenu && hostSaved > g_loadT0 && hostSaved > g_epochT && g_savedT < hostSaved - 40;
    int need = g_followOn && calm && g_rem.s.saveOk &&
               (inMenu || reloaded || ((missed || now - diffT > 15) && g_rem.s.saveCrc != g_loadedCrc));
    if (need && !g_loadNow) {
        if (!g_in || g_inCrc != g_rem.s.saveCrc || g_inSize != g_rem.s.saveSize) {
            free(g_in); free(g_inHave);
            g_inSize = g_rem.s.saveSize; g_inCrc = g_rem.s.saveCrc; g_inGot = 0;
            g_in = (BYTE*)malloc(g_inSize); g_inHave = (BYTE*)calloc(MAX_CHUNKS, 1);
            LOG("story: %s, fetching the host's save (%u KB)", inMenu ? "in the menu while the host plays" : reloaded ? "the host reloaded" : missed ? "we missed a step of the story" : "the host is somewhere else", g_inSize / 1024);
        }
        UINT total = (g_inSize + CHUNK - 1) / CHUNK;
        if (g_in && g_inHave && g_inGot >= total) {
            if (Crc(g_in, g_inSize) == g_inCrc) g_loadNow = 1;
            else { LOG("story: the save arrived damaged, again"); g_inGot = 0; memset(g_inHave, 0, MAX_CHUNKS); }
        } else if (g_in && g_inHave && now - g_wantT > 0.25) {
            WantPkt w;
            memset(&w, 0, sizeof(w));
            Head(&w.h, P_WANT);
            w.crc = g_inCrc;
            while (w.first < total && g_inHave[w.first]) w.first++;
            for (UINT k = 0; k < sizeof(w.missing) * 8 && w.first + k < total; k++)
                if (!g_inHave[w.first + k]) w.missing[k >> 3] |= 1 << (k & 7);
            g_wantT = now;
            Mp_SendRaw(&w, sizeof(w));
        }
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE, "Getting your friend's story: %u%%", total ? g_inGot * 100 / total : 0);
    } else if (g_loadNow || now - g_loadT0 < 10) lstrcpyA(g_status, "Joining your friend in the story...");
    else if (hostStory && !same && !paused) lstrcpyA(g_status, g_rem.s.saveOk ? "Your friend is in another area." : "Waiting for your friend's first save...");
    else if (g_rem.valid && now - g_rem.t < 3 && g_rem.s.paused) lstrcpyA(g_status, "Your friend has paused.");
    else g_status[0] = 0;
    LeaveCriticalSection(&g_cs);
}

// ------------------------------------------------------------------ game thread, once per frame
// Tests: what NEW GAME does (RVA 0xadb40), with other levels.
typedef struct { UINT64 level, minus1; UINT later; float at[3]; } StartLevel;
static struct { StartLevel l[32]; UINT64 n; } g_chapter;
static UINT64 g_chapterSpawn;
static void StartChapter(BYTE* game) {
    ((GameFn_t)(g_exe + 0xafaf0))(game);
    *(UINT64*)(game + GAME_FLAGS) |= 0x40000000000ull;
    ((GameFn_t)(g_exe + 0x2e1ce0))(game);
    *(UINT64*)(game + GAME_FLAGS) &= ~0x1000000000000ull;
    *(UINT64*)(game + 0x4d8) = g_chapterSpawn;
    ((void(__fastcall*)(BYTE*, void*))(*(void***)game)[80])(game, &g_chapter);
    Hook_Reload(game, 1);
}
static int Paused(BYTE* game) { return ((GameFn_t)(*(void***)game)[VT_IS_PAUSED])(game) != 0; }

// Game thread, where the game itself pauses: here no level is being worked on.
static UINT64 __fastcall Hook_Pauses(BYTE* game, UINT64 b, UINT64 c, UINT64 d) {
    static double pausedT;
    double now = Tick();
    if (g_loadNow || g_testLoad) {
        __try {
            // The way a player does it: pause, back to the main menu, load. Loading into levels that are still in
            // memory crashes their scripts, quitting while they run crashes the engine.
            static double stateT;
            static int lastState, asked;
            int state = *(int*)(game + GAME_STATE);
            if (state != lastState) { lastState = state; stateT = now; asked = 0; }
            if (g_story && !Paused(game)) {
                stateT = now;
                if (!asked) LOG("story: pausing to change the area");
                asked = 1;
                *(UINT64*)(game + GAME_FLAGS) |= 0x1000;
                pausedT = now;
            } else if (g_story && now - pausedT > 0.7) {
                stateT = now;
                if (asked != 2) { asked = 2; LOG("story: back to the main menu"); ((GameFn_t)(g_exe + RVA_QUIT))(game); }
            } else if ((state == 1 || state == 2) && now - stateT > 1.5) {
                int own = 0, test = g_testLoad;
                EnterCriticalSection(&g_cs);
                if (g_loadNow) {
                    own = WriteSave();
                    g_loadNow = 0;
                    g_loadT0 = g_epochT = now;
                    g_loadedCrc = g_inCrc;
                    g_followEpoch = g_rem.epoch;
                    g_inGot = 0; g_inCrc = 0;
                    memset(g_held, 0, sizeof(g_held));
                    for (UINT i = 0; i < g_nLines; i++) g_lines[i].used = i < g_rem.s.base ? BEFORE_SAVE : 0;   // our story starts over from the save
                    g_savedT = 0;
                    g_evDone = min(g_rem.s.evBase, g_nEvs); g_evMine = g_rem.s.evCount; g_evPlayed = 0;
                    g_lagInit = 1;
                    MpExpr_Reset();
                    MpEvents_NewStory();
                } else g_testLoad = 0;
                LeaveCriticalSection(&g_cs);
                if (own) { LOG("story: loading the host's save"); g_loadT(game, MP_SLOT, "autosave"); }
                else if (test == 2) StartChapter(game);
                else if (test) Hook_Load(game, g_testSlot, g_testFile);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { LOG("story: changing the area faulted"); g_loadNow = g_testLoad = 0; }
    }
    return g_pausesT(game, b, c, d);
}

static float g_testSpeed;          // tests: the whole game this much faster
void MpStory_TestSpeed(float f) { g_testSpeed = f; }
static UINT64 __fastcall Hook_Step(BYTE* game, UINT64 step, UINT64 c, UINT64 d) {
    if (step) Mp_GameMid();
    return g_stepT(game, step, c, d);
}

static UINT64 __fastcall Hook_Update(BYTE* game, UINT64 b, UINT64 c, UINT64 d) {
    g_game = game;
    g_story = FN(Find_t, RVA_FIND_SPACE)(game, GLOBAL_LEVEL) != NULL;
    if (!g_story) g_scenes = NULL;
    MpExpr_Tick();
    MpAnim_GameTick(game);
    Names_Update(game);
    Mp_GameTick();
    Hands_Tick(game, Mp_Together());
    Line todo[8];
    int n = 0;
    double now = Tick();
    static double last;
    double dt = min(now - last, 0.1);
    last = now;
    BYTE* clock = *(BYTE**)(g_exe + RVA_CLOCK);
    EnterCriticalSection(&g_cs);
    if (g_lagInit && g_story && g_level != MENU_FINGERPRINT && now - g_levelT > 0.2 && now - g_levelT < 60 && now - g_loadT0 > 3) {
        g_lagInit = 0;                  // our story starts where the host's was when it saved
        double lag = g_rem.s.since + (now - g_rem.t);
        if (g_behind <= 0 && lag > 1.5) g_behind = min(lag - 0.7, 40.0);
        g_lag = lag;
        LOG("story: starting %.0f s behind the host, %u events to go", lag, g_nEvs - min(g_evDone, g_nEvs));
    }
    if (clock) {
        static float ours = 1.0f;       // the speed we set
        float* speed = (float*)(clock + 0x38);
        float want = 1.0f;
        if (Following() && g_catchUp) {
            // the host's break in the middle of a scene: nothing goes on here either
            int scene = g_nLines && g_rem.pausedT - g_lines[g_nLines - 1].t < 20;
            want = g_rem.s.paused && scene ? FROZEN : g_behind > 0 ? CATCH_UP : g_behind < 0 ? WAIT_UP : 1.0f;
        }
        if (g_testSpeed > 0 && !Following()) want = g_testSpeed;
        if (*speed == ours || ours == 1.0f) {
            if (want == CATCH_UP && g_lag > 0) g_lag = max(g_lag - dt * 0.6, 0);
            if (want == CATCH_UP && (g_behind -= dt * (CATCH_UP - 1)) < 0) g_behind = 0;
            if (want == WAIT_UP && (g_behind += dt * (1 - WAIT_UP)) > 0) g_behind = 0;
            if (want != ours && (ours != 1.0f || *speed == 1.0f)) {
                LOG(want == 1.0f ? "story: normal speed again" : want == FROZEN ? "story: the host has paused, waiting" :
                    "story: %.0f s %s the host", g_behind < 0 ? -g_behind : g_behind, g_behind < 0 ? "ahead of" : "behind");
                *speed = ours = want;
            }
        } else ours = *speed == 1.0f ? 1.0f : ours;     // the game changed it itself: leave it alone
    }
    if (!g_isHost && g_connected) {
        for (UINT i = 0; i < g_nLines && n < 8; i++) {
            Entry* e = &g_lines[i];
            if (e->played) continue;
            e->played = 1;
            if (e->l.stop == 2) continue;
            for (int k = 0; k < MAX_HELD; k++)                    // our story got here first: by how much?
                if (g_held[k].n && Same(&e->l, g_held[k].p) && !e->l.stop) {
                    if (e->t - g_held[k].since < 60) Behind(e, g_held[k].since - e->t);
                    if (now - g_held[k].seen > 0.5) { e->used = 1; g_held[k].n = NULL; }   // its script went on without it
                    break;
                }
            if (now - e->t < 1.5 && Following()) { todo[n] = e->l; todo[n++].ageMs = (UINT)((now - e->t) * 1000); }
        }
        for (int i = 0; i < MAX_HELD; i++) if (g_held[i].n && now - g_held[i].seen > 60) g_held[i].n = NULL;
    }
    LeaveCriticalSection(&g_cs);
    for (int i = 0; i < n; i++) DoLine(&todo[i]);
    return g_updateT(game, b, c, d);
}

// ------------------------------------------------------------------ once per picture
void MpStory_Frame(int host, int connected, unsigned long long level, const unsigned long long* levels, int nLevels) {
    static double nextState, nextLines, nextRead, nextChunk;
    double now = Tick();
    if (!g_updateT) return;
    EnterCriticalSection(&g_cs);
    if (host != g_isHost) { g_isHost = host; ResetLines(); g_followEpoch = 0; g_rem.valid = 0; }
    if (connected) g_lastConnect = now;
    int was = g_connected;
    g_connected = connected || now - g_lastConnect < 5;
    if (was && !g_connected) { g_rem.valid = 0; g_followEpoch = g_loadedCrc = 0; if (!g_isHost) ResetLines(); g_status[0] = 0; }
    if (level != g_level) { g_level = level; g_levelT = now; }
    g_nLevels = min(nLevels, MAX_LEVELS);
    memcpy(g_levels, levels, g_nLevels * 8);
    LeaveCriticalSection(&g_cs);
    if (!g_connected) { if (!host) return; }
    else if (now > nextState) {
        nextState = now + 0.4;
        StatePkt s;
        memset(&s, 0, sizeof(s));
        Head(&s.h, P_STATE);
        EnterCriticalSection(&g_cs);
        s.epoch = g_epoch;
        s.paused = level == MENU_FINGERPRINT && g_story;
        s.base = g_base;
        s.evBase = g_evBase; s.evCount = g_nEvs;
        s.since = (float)(now - (g_savedT > g_epochT ? g_savedT : g_epochT));
        s.saveAge = g_savedT ? (float)(now - g_savedT) : -1.0f;
        s.saveSize = g_fileSize; s.saveCrc = g_fileCrc; s.saveOk = g_isHost && g_fileSize != 0;
        LeaveCriticalSection(&g_cs);
        for (int i = 0; i < nLevels && i < MAX_LEVELS; i++) s.levels[s.nLevels++] = levels[i];
        Mp_SendRaw(&s, sizeof(s));
    }
    if (now > nextRead && level != MENU_FINGERPRINT) { nextRead = now + 1; ReadSave(); }
    if (!host) { Follow(now); return; }
    if (!g_connected) return;
    if (now > nextLines) {
        LinesPkt p;
        memset(&p, 0, sizeof(p));
        Head(&p.h, P_LINES);
        EnterCriticalSection(&g_cs);
        p.epoch = g_epoch;
        for (UINT i = g_acked; i < g_nLines && p.n < LINES_PER_PKT; i++) {
            p.l[p.n] = g_lines[i].l;
            p.l[p.n++].ageMs = (UINT)((now - g_lines[i].t) * 1000);
        }
        LeaveCriticalSection(&g_cs);
        if (p.n) { nextLines = now + 0.05; Mp_SendRaw(&p, (int)(offsetof(LinesPkt, l) + p.n * sizeof(Line))); }
    }
    static double nextEvs;
    if (now > nextEvs) {
        EventsPkt p;
        memset(&p, 0, sizeof(p));
        Head(&p.h, P_EVENTS);
        EnterCriticalSection(&g_cs);
        p.epoch = g_epoch;
        for (UINT i = g_evAcked; i < g_nEvs && p.n < EVS_PER_PKT; i++) {
            p.e[p.n] = g_evs[i].e;
            p.e[p.n++].ageMs = (UINT)((now - g_evs[i].t) * 1000);
        }
        LeaveCriticalSection(&g_cs);
        if (p.n) { nextEvs = now + 0.05; Mp_SendRaw(&p, (int)(offsetof(EventsPkt, e) + p.n * sizeof(Ev))); }
    }
    // save chunks: about 80 KB/s
    if (nextChunk < now - 0.2) nextChunk = now - 0.2;
    for (int k = 0; k < 16 && nextChunk < now; k++) {
        ChunkPkt c;
        int ok = 0;
        EnterCriticalSection(&g_cs);
        if (g_want.crc && g_want.crc == g_fileCrc && g_fileSize && now - g_wantT < 2)
            for (UINT b = 0; b < sizeof(g_want.missing) * 8 && !ok; b++)
                if (g_want.missing[b >> 3] >> (b & 7) & 1) {
                    g_want.missing[b >> 3] &= ~(1 << (b & 7));
                    UINT i = g_want.first + b;
                    if (i >= MAX_CHUNKS || i * CHUNK >= g_fileSize) continue;
                    Head(&c.h, P_CHUNK);
                    c.crc = g_fileCrc; c.index = i;
                    c.n = (unsigned short)min(CHUNK, g_fileSize - i * CHUNK);
                    memcpy(c.d, g_file + i * CHUNK, c.n);
                    ok = 1;
                }
        LeaveCriticalSection(&g_cs);
        if (!ok) break;
        nextChunk += 1.0 / 80;
        Mp_SendRaw(&c, (int)(offsetof(ChunkPkt, d) + c.n));
    }
}

// ------------------------------------------------------------------ network thread
static UINT64 Mix64s(UINT64 x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; return x ^ (x >> 33); }
void MpStory_Packet(const void* d, int n) {
    const Hdr* h = (const Hdr*)d;
    if (!g_updateT || n < (int)sizeof(Hdr) || h->host == (BYTE)g_isHost) return;
    double now = Tick();
    EnterCriticalSection(&g_cs);
    if (h->type == P_STATE && n == sizeof(StatePkt)) {
        const StatePkt* s = (const StatePkt*)d;
        if (s->nLevels <= MAX_LEVELS && s->saveSize <= CHUNK * MAX_CHUNKS) {
            int fresh = !g_rem.valid || g_rem.session != s->h.session;
            if (fresh || g_rem.epoch != s->epoch) {
                if (!g_isHost) {
                    ResetLines();
                    if (fresh) g_followEpoch = 0;
                    // what was said before the save we start from is not our business
                    while (g_nLines + SAVE_OVERLAP < s->base && g_nLines < MAX_LINES) {
                        memset(&g_lines[g_nLines], 0, sizeof(g_lines[0]));
                        g_lines[g_nLines].l.stop = 1;
                        g_lines[g_nLines].used = g_lines[g_nLines].played = 1;
                        g_nLines++;
                    }
                    g_nEvs = min(s->evBase, MAX_EVS);
                    g_evDone = g_evMine = s->evCount;       // we are in the same place already; loading their save changes that
                }
                else if (fresh) g_acked = g_evAcked = 0; // a new player needs the whole list
            }
            UINT64 fp = 0;
            for (int i = 0; i < s->nLevels; i++) fp += Mix64s(s->levels[i]);
            if (fp != g_rem.fp || fresh) { g_rem.fp = fp; g_rem.fpT = now; }
            if (s->paused && (fresh || !g_rem.s.paused)) g_rem.pausedT = now;
            g_rem.s = *s; g_rem.t = now; g_rem.session = s->h.session; g_rem.epoch = s->epoch; g_rem.valid = 1;
        }
    } else if (h->type == P_LINES && !g_isHost && g_rem.valid && h->session == g_rem.session && n >= (int)offsetof(LinesPkt, l)) {
        const LinesPkt* p = (const LinesPkt*)d;
        if (p->epoch == g_rem.epoch && p->n <= LINES_PER_PKT && n == (int)(offsetof(LinesPkt, l) + p->n * sizeof(Line)))
            for (int i = 0; i < p->n; i++)
                if (p->l[i].seq == g_nLines + 1 && g_nLines < MAX_LINES) {
                    Entry* e = &g_lines[g_nLines++];
                    memset(e, 0, sizeof(*e));
                    e->l = p->l[i];
                    e->t = now - p->l[i].ageMs / 1000.0;
                    if (p->l[i].seq <= g_rem.s.base) e->used = BEFORE_SAVE;
                }
        AckPkt a;
        Head(&a.h, P_ACK);
        a.got = g_nLines;
        a.epoch = g_rem.epoch;
        LeaveCriticalSection(&g_cs);
        Mp_SendRaw(&a, sizeof(a));
        return;
    } else if (h->type == P_EVENTS && !g_isHost && g_rem.valid && h->session == g_rem.session && n >= (int)offsetof(EventsPkt, e)) {
        const EventsPkt* p = (const EventsPkt*)d;
        if (p->epoch == g_rem.epoch && p->n <= EVS_PER_PKT && n == (int)(offsetof(EventsPkt, e) + p->n * sizeof(Ev)))
            for (int i = 0; i < p->n; i++)
                if (p->e[i].seq == g_nEvs + 1 && g_nEvs < MAX_EVS) {
                    g_evs[g_nEvs].e = p->e[i];
                    g_evs[g_nEvs++].t = now - p->e[i].ageMs / 1000.0;
                }
        AckPkt a;
        Head(&a.h, P_EVACK);
        a.got = g_nEvs;
        a.epoch = g_rem.epoch;
        LeaveCriticalSection(&g_cs);
        Mp_SendRaw(&a, sizeof(a));
        return;
    } else if (h->type == P_EVACK && g_isHost && n == sizeof(AckPkt)) {
        UINT got = ((const AckPkt*)d)->got;
        if (((const AckPkt*)d)->epoch == g_epoch && got <= g_nEvs) g_evAcked = got;
    } else if (h->type == P_ACK && g_isHost && n == sizeof(AckPkt)) {
        UINT got = ((const AckPkt*)d)->got;
        if (((const AckPkt*)d)->epoch == g_epoch && got <= g_nLines) g_acked = got;
    } else if (h->type == P_WANT && g_isHost && n == sizeof(WantPkt)) {
        g_want = *(const WantPkt*)d;
        g_wantT = now;
    } else if (h->type == P_CHUNK && !g_isHost && n > (int)offsetof(ChunkPkt, d)) {
        const ChunkPkt* c = (const ChunkPkt*)d;
        UINT total = (g_inSize + CHUNK - 1) / CHUNK;
        if (g_in && g_inHave && g_inCrc && c->crc == g_inCrc && c->index < total && n == (int)(offsetof(ChunkPkt, d) + c->n) &&
            c->n == min(CHUNK, g_inSize - c->index * CHUNK) && !g_inHave[c->index]) {
            memcpy(g_in + c->index * CHUNK, c->d, c->n);
            g_inHave[c->index] = 1;
            g_inGot++;
        }
    }
    LeaveCriticalSection(&g_cs);
}

void MpStory_HostEvent(const UINT64 m[7], int from) {
    if (!g_updateT || !g_story) return;
    EnterCriticalSection(&g_cs);
    if (g_nEvs < MAX_EVS) {
        Ev* e = &g_evs[g_nEvs].e;
        memset(e, 0, sizeof(*e));
        g_evs[g_nEvs].t = Tick();
        e->seq = ++g_nEvs;
        e->line = g_nLines;
        e->fromClient = (BYTE)from;
        memcpy(e->m, m, 56);
    }
    LeaveCriticalSection(&g_cs);
}
int MpStory_NextEvent(UINT64 m[7]) {
    int r = 0;
    double now = Tick();
    if (!g_updateT || g_isHost) return 0;
    EnterCriticalSection(&g_cs);
    if (Following() && !g_loadNow && g_evDone < g_nEvs && now - g_loadT0 > 1) {
        Ev* e = &g_evs[g_evDone].e;
        double t = g_evs[g_evDone].t;
        // what we did ourselves is done, unless we started again from a save since
        if (e->fromClient == 1 && e->seq > g_evMine) g_evDone++;
        else {
            int wait = g_lagInit || now - t < g_lag;      // our story runs this much behind the host's
            // not faster after one another than half the time they took in the host's game
            double gap = g_evDone && g_evs[g_evDone - 1].t > 0 ? min((t - g_evs[g_evDone - 1].t) * 0.5, 4.0) : 0;
            if (now < g_evPlayed + gap) wait = 1;
            else if (!wait && !Mp_LevelHere(e->m[4])) wait = 1;
            if (!wait || (g_evStuck && now - g_evStuck > 45)) {
                if (g_evStuck && now - g_evStuck > 1 && e->fromClient != EV_SCRIPT && e->m[0] != EXPR_EVENT) LOG("story: event %016llX of the host %s", e->m[0], wait ? "never fitted" : "now that our story is that far");
                memcpy(m, e->m, 56);
                g_evDone++;
                g_evPlayed = now;
                g_evStuck = 0;
                r = e->fromClient == EV_SCRIPT ? 2 : 1;
            } else if (!g_evStuck) g_evStuck = now;
        }
    }
    LeaveCriticalSection(&g_cs);
    return r;
}
int MpStory_Shares(void) { return g_updateT && g_story && (g_isHost || Following()); }
int MpStory_StoryLoaded(void) { return g_story; }
int MpStory_SameArea(void) {
    if (!g_updateT) return 0;
    EnterCriticalSection(&g_cs);
    int r = SameArea();
    LeaveCriticalSection(&g_cs);
    return r;
}
int MpStory_RemoteHasLevel(unsigned long long level) {
    int r = 0;
    EnterCriticalSection(&g_cs);
    if (g_rem.valid) for (int i = 0; i < g_rem.s.nLevels; i++) r |= g_rem.s.levels[i] == level;
    LeaveCriticalSection(&g_cs);
    return r;
}
void MpStory_Status(char* out, int n) {
    if (!g_updateT) { out[0] = 0; return; }
    EnterCriticalSection(&g_cs);
    lstrcpynA(out, g_status, n);
    LeaveCriticalSection(&g_cs);
}
void MpStory_Enable(int voice, int follow) { g_voiceOn = voice & 1; g_catchUp = !(voice & 2); g_noSaves = voice & 4; g_followOn = follow; }
int MpStory_Asking(void) { return Tick() - g_askT < 0.5; }
void MpStory_Answer(int i) { g_testAnswer = i; }
void MpStory_Load(const char* slot, const char* file) {
    lstrcpynA(g_testSlot, slot, sizeof(g_testSlot));
    lstrcpynA(g_testFile, file, sizeof(g_testFile));
    g_testLoad = 1;
}
// "spawnlevel level level ... + level level": the ones after the + are loaded but not switched on
void MpStory_Chapter(const char* s) {
    char b[1000];
    int later = 0;
    lstrcpynA(b, s, sizeof(b));
    memset(&g_chapter, 0, sizeof(g_chapter));
    for (int i = 0; i < 32; i++) { g_chapter.l[i].minus1 = ~0ull; for (int k = 0; k < 3; k++) g_chapter.l[i].at[k] = *(float*)(g_exe + 0x144bfe8 + k * 4); g_chapter.l[i].level = *(UINT64*)(g_exe + 0x1436cc8); }
    char* t = strtok(b, " ");
    if (!t) return;
    g_chapterSpawn = _strtoui64(t, NULL, 16);
    while ((t = strtok(NULL, " ")) != NULL && g_chapter.n < 32) {
        if (*t == '+') { later = 1; continue; }
        g_chapter.l[g_chapter.n].level = _strtoui64(t, NULL, 16);
        g_chapter.l[g_chapter.n++].later = later;
    }
    g_testLoad = 2;
}
void MpStory_Dump(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    EnterCriticalSection(&g_cs);
    double now = Tick();
    fprintf(f, "host %d connected %d epoch %u follow %u level %016llX remote %016llX status '%s' slot '%s'\n", g_isHost, g_connected, g_epoch,
            g_followEpoch, g_level, g_rem.fp, g_status, g_game ? (char*)g_game + GAME_SLOT : "");
    for (UINT i = 0; i < g_nLines; i++)
        fprintf(f, "%u line %08X scene %016llX stop %d age %.2f used %d played %d idx %u\n", i + 1, g_lines[i].l.line, g_lines[i].l.scene,
                g_lines[i].l.stop, now - g_lines[i].t, g_lines[i].used, g_lines[i].played, g_lines[i].l.idx);
    LeaveCriticalSection(&g_cs);
    fclose(f);
}

// Tests: every component system of every loaded level: class (vtable RVA), instances, address.
void MpStory_Systems(const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    if (g_game) {
        __try {
            UINT64 n = *(UINT64*)(g_game + 0x658);
            fprintf(f, "game %p exe %p levels %llu\n", g_game, g_exe, n);
            for (UINT64 k = 0; k < n && k < 64; k++) {
                BYTE* level = *(BYTE**)(*(BYTE**)(g_game + 0x630) + k * 16 + 8);
                if (!level) continue;
                fprintf(f, "level %p %016llX\n", level, *(UINT64*)(level + 0xd8));
                UINT64 m = *(UINT64*)(level + 0x510);
                for (UINT64 i = 0; i < m && i < 400; i++) {
                    UINT64 type = *(UINT64*)(*(BYTE**)(level + 0x4e8) + i * 16);
                    BYTE* cs = *(BYTE**)(*(BYTE**)(level + 0x4e8) + i * 16 + 8);
                    if (cs) fprintf(f, "%016llX %p %llX %u\n", type, cs, *(UINT64*)cs - (UINT64)g_exe, *(unsigned short*)(cs + 0xe2));
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { fprintf(f, "fault\n"); }
    }
    fclose(f);
}

// The game's own crash report says nothing useful; note where it happened in our log.
static int Where(BYTE* p, char* out, int n) {
    HMODULE m = NULL;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)p, &m) && m) GetModuleFileNameA(m, path, sizeof(path));
    char* b = strrchr(path, '\\');
    return _snprintf_s(out, n, _TRUNCATE, " %.20s+%llX", (BYTE*)m == g_exe ? "game" : b ? b + 1 : path, (UINT64)p - (UINT64)m);
}
static LONG CALLBACK CrashNote(EXCEPTION_POINTERS* x) {
    static LONG count;
    DWORD code = x->ExceptionRecord->ExceptionCode;
    if ((code >> 28) != 0xC && code != EXCEPTION_BREAKPOINT) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&count) > 6) return EXCEPTION_CONTINUE_SEARCH;
    char b[900];
    int n = _snprintf_s(b, sizeof(b), _TRUNCATE, "fault %08X, address %llX, at", code, x->ExceptionRecord->NumberParameters > 1 ? (UINT64)x->ExceptionRecord->ExceptionInformation[1] : 0);
    n += Where((BYTE*)x->ExceptionRecord->ExceptionAddress, b + n, sizeof(b) - n);
    CONTEXT c = *x->ContextRecord;
    for (int i = 0; i < 18 && n > 0 && n < 840 && c.Rip; i++) {     // walk up from the fault itself
        DWORD64 base; void* hd; DWORD64 ef;
        RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (f) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &hd, &ef, NULL);
        else { __try { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; } __except (EXCEPTION_EXECUTE_HANDLER) { break; } }
        if (c.Rip) n += Where((BYTE*)c.Rip, b + n, sizeof(b) - n);
    }
    LOG("%s", b);
    return EXCEPTION_CONTINUE_SEARCH;
}

int MpStory_Install(void (*logfn)(const char*, ...)) {
    g_log = logfn;
    g_exe = (BYTE*)GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_cs);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    g_session = (UINT)q.LowPart ^ (GetCurrentProcessId() << 16) | 1;
    char old[MAX_PATH], one[MAX_PATH + 32];     // last session's copy of a host's save: CONTINUE must not pick it
    if (SavePath(old, MP_SLOT, NULL)) {
        WIN32_FIND_DATAA fd;
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%s\\*.radsave", old);
        HANDLE ff = FindFirstFileA(one, &fd);
        if (ff != INVALID_HANDLE_VALUE) {
            do { _snprintf_s(one, sizeof(one), _TRUNCATE, "%s\\%s", old, fd.cFileName); DeleteFileA(one); } while (FindNextFileA(ff, &fd));
            FindClose(ff);
        }
        RemoveDirectoryA(old);
    }
    AddVectoredExceptionHandler(1, CrashNote);
    g_startT = (Start_t)MpEvents_Detour(g_exe + RVA_START, kStartPro, sizeof(kStartPro), (void*)Hook_Start);
    g_tickT = (Tick_t)MpEvents_Detour(g_exe + RVA_TICK, kTickPro, sizeof(kTickPro), (void*)Hook_Tick);
    g_playT = (Play_t)MpEvents_Detour(g_exe + RVA_PLAY, kPlayPro, sizeof(kPlayPro), (void*)Hook_Play);
    g_stopT = (Stop_t)MpEvents_Detour(g_exe + RVA_STOP, kStopPro, sizeof(kStopPro), (void*)Hook_Stop);
    g_loadT = (Load_t)MpEvents_Detour(g_exe + RVA_LOAD, kLoadPro, sizeof(kLoadPro), (void*)Hook_Load);
    g_reloadT = (Reload_t)MpEvents_Detour(g_exe + RVA_RELOAD, kReloadPro, sizeof(kReloadPro), (void*)Hook_Reload);
    g_choiceT = (Tick_t)MpEvents_Detour(g_exe + RVA_CHOICE, kChoicePro, sizeof(kChoicePro), (void*)Hook_Choice);
    g_selectT = (Start_t)MpEvents_Detour(g_exe + RVA_SELECT, kSelectPro, sizeof(kSelectPro), (void*)Hook_Select);
    int ok = g_choiceT && g_selectT && g_startT && g_tickT && g_playT && g_stopT && g_loadT && g_reloadT;
    void** vt = (void**)(g_exe + RVA_GAME_VTBL);
    DWORD prot;
    if (ok && vt[VT_UPDATE] == g_exe + 0xb36e0 && vt[VT_PAUSES] == g_exe + 0xb2f50 && vt[VT_STEP] == g_exe + 0xb2d90 && VirtualProtect(vt, 90 * 8, PAGE_READWRITE, &prot)) {
        g_pausesT = (Update_t)vt[VT_PAUSES];
        g_updateT = (Update_t)vt[VT_UPDATE];
        g_stepT = (Update_t)vt[VT_STEP];
        vt[VT_STEP] = (void*)Hook_Step;
        vt[VT_PAUSES] = (void*)Hook_Pauses;
        vt[VT_UPDATE] = (void*)Hook_Update;
        VirtualProtect(vt, 90 * 8, prot, &prot);
    }
    LOG("story: hooks %s", g_updateT ? "ok" : "FAILED - voice lines and areas are not synced");
    return g_updateT != NULL;
}
