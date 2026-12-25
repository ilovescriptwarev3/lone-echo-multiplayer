// Lone Echo multiplayer: the menu behind the main menu's MULTIPLAYER button.
//
// The stock button leads to a dead end ("Echo Arena is no longer part of Lone Echo"). Its click is
// a script message (key CLICK_KEY, sender CLICK_SENDER, main menu level); mp_events.c asks us
// about each message and we swallow that one and open this panel instead. The panel is a
// GDI-drawn texture on a quad in front of the player, used with a controller ray + trigger.

#define COBJMACROS
#include <winsock2.h>
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "mp_menu.h"
#include "mp_bots.h"
#include "mp_net.h"
#include "mp_story.h"

#pragma comment(lib, "gdi32.lib")

#define CLICK_KEY 0x37EE801E3FFE9063ull
#define CLICK_SENDER 0x53D6DDEF923AF202ull

#define PW 1200
#define PH 780
#define PANEL_W 1.5f
#define PANEL_H (PANEL_W * PH / PW)

static void (*g_log)(const char*, ...);
static volatile LONG g_open, g_wantOpen, g_drain;
static volatile float g_trig[2];
static volatile LONG g_back;

// ------------------------------------------------------------------ opening it
int Menu_TakesMessage(const unsigned long long m[7]) {
    if (m[0] != CLICK_KEY || m[1] != CLICK_SENDER || m[4] != LEVEL_MENU) return 0;
    InterlockedExchange(&g_wantOpen, 1);
    return 1;
}
int Menu_IsOpen(void) { return g_open; }

void Menu_FilterInput(ovrInputState* in) {
    for (int i = 0; i < 2; i++) g_trig[i] = in->IndexTrigger[i];
    int back = (in->Buttons & (ovrButton_B | ovrButton_Y)) != 0;
    InterlockedExchange(&g_back, back);
    if (!g_open) {
        if (!g_drain) return;
        // just closed: the game must not see the end of that trigger pull
        if (g_trig[0] < 0.1f && g_trig[1] < 0.1f && !back) { InterlockedExchange(&g_drain, 0); return; }
    }
    in->Buttons = 0;
    in->Touches &= ~(unsigned)(ovrTouch_LIndexTrigger | ovrTouch_RIndexTrigger);
    for (int i = 0; i < 2; i++) {
        in->IndexTrigger[i] = in->IndexTriggerNoDeadzone[i] = in->IndexTriggerRaw[i] = 0;
        in->HandTrigger[i] = in->HandTriggerNoDeadzone[i] = in->HandTriggerRaw[i] = 0;
        in->Thumbstick[i].x = in->Thumbstick[i].y = 0;
        in->ThumbstickNoDeadzone[i] = in->ThumbstickRaw[i] = in->Thumbstick[i];
    }
}

// ------------------------------------------------------------------ pages
enum { PAGE_MAIN, PAGE_JOIN, PAGE_NAME, PAGE_CODE };
enum { B_HOST = 1000, B_JOIN, B_NAME, B_STOP, B_CLOSE, B_CONNECT, B_PASTE, B_DEL, B_CLEAR, B_BACK, B_SAVE, B_MIC, B_USEIP, B_ADDBOT, B_DELBOT };
typedef struct { int x, y, w, h, id, style; char text[40]; } Btn;   // style 0 normal, 1 accent, 2 warning
typedef struct { int x, y, size, color; char text[96]; } Line;      // color 0 white, 1 dim, 2 teal, 3 amber
typedef struct { int page, hover, nb, nl, box; char edit[64]; Btn b[48]; Line l[12]; } View;
static View g_view, g_drawn;
static int g_page;
static char g_addr[64], g_name[16], g_code[8];

static void AddB(View* v, int x, int y, int w, int h, int id, int style, const char* text) {
    if (v->nb >= 48) return;
    Btn* b = &v->b[v->nb++];
    b->x = x; b->y = y; b->w = w; b->h = h; b->id = id; b->style = style;
    lstrcpynA(b->text, text, sizeof(b->text));
}
static void AddL(View* v, int x, int y, int size, int color, const char* fmt, ...) {
    if (v->nl >= 12) return;
    Line* l = &v->l[v->nl++];
    l->x = x; l->y = y; l->size = size; l->color = color;
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(l->text, sizeof(l->text) - 1, fmt, ap);
    va_end(ap);
}

static const char kCodeKeys[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // no I, O, 0, 1: easy to mix up

static void BuildView(View* v) {
    ZeroMemory(v, sizeof(*v));
    v->page = g_page;
    v->hover = -1;
    MpStatus s;
    Mp_GetStatus(&s);
    if (g_page == PAGE_MAIN) {
        int y = 170, up = s.age < 3.0;
        if (s.mode == 0) {
            AddL(v, 60, y, 44, 0, "Not connected");
            AddL(v, 60, y + 60, 30, 1, "One of you hosts, the other one joins.");
        } else if (s.error[0]) {
            AddL(v, 60, y, 44, 3, s.mode == 1 ? "Can't host" : "Can't connect");
            AddL(v, 60, y + 60, 30, 1, "%s", s.error);
        } else if (up) {
            AddL(v, 60, y, 44, 2, "Connected to %s", s.remoteName[0] ? s.remoteName : "your friend");
            if (s.remoteLevel == MENU_FINGERPRINT) AddL(v, 60, y + 60, 30, 1, "They are in the main menu too.");
            else AddL(v, 60, y + 60, 30, 1, "They are already in the story.");
            char st[96];
            MpStory_Status(st, sizeof(st));
            if (st[0]) AddL(v, 60, y + 104, 30, 2, "%s", st);
            else if (s.mode == 1) {
                AddL(v, 60, y + 104, 30, 0, "Close this, pick SINGLEPLAYER and start.");
                AddL(v, 60, y + 140, 30, 0, "Your friend is brought to you automatically.");
            } else {
                AddL(v, 60, y + 104, 30, 0, "Just wait here: when they are in the story,");
                AddL(v, 60, y + 140, 30, 0, "you are brought to them automatically.");
            }
            if (s.viaOnline && s.voiceError[0]) AddL(v, 60, y + 196, 28, 3, "Voice: %s", s.voiceError);
            else if (s.viaOnline && s.voice == 1) AddL(v, 60, y + 196, 28, 1, "Voice chat is connecting...");
            else if (s.viaOnline && s.voice == 2) AddL(v, 60, y + 196, 28, 1, s.hearing ? "Voice chat is on. Your friend is talking." : "Voice chat is on.");
            else if (!s.viaOnline) AddL(v, 60, y + 196, 28, 1, "Connected by address, so there is no voice chat.");
        } else if (s.mode == 1) {
            AddL(v, 60, y, 44, 2, "Hosting. Waiting for your friend...");
            if (s.code[0]) {
                AddL(v, 60, y + 60, 30, 1, "They press JOIN A GAME and type this code:");
                AddL(v, 60, y + 98, 96, 0, "%s", s.code);
                if (s.nAddr) AddL(v, 60, y + 206, 26, 1, s.port == 6800 ? "or %s" : "or %s port %d", s.addr[0], s.port);
            } else {
                if (s.online && !s.onlineError[0]) AddL(v, 60, y + 60, 30, 1, "Getting a room code...");
                else if (s.online) AddL(v, 60, y + 60, 28, 3, "No room code: %s", s.onlineError);
                else AddL(v, 60, y + 60, 30, 1, "They press JOIN and type one of these:");
                for (int i = 0; i < s.nAddr && i < 3; i++)
                    if (s.port == 6800) AddL(v, 60, y + 108 + i * 40, 36, 0, "%s", s.addr[i]);
                    else AddL(v, 60, y + 108 + i * 40, 36, 0, "%s port %d", s.addr[i], s.port);
                if (!s.nAddr) AddL(v, 60, y + 108, 30, 3, "No network found on this PC.");
            }
        } else {
            AddL(v, 60, y, 44, 0, s.joinOnline ? "Joining room %s" : "Connecting to %s", s.peer);
            if (s.joinOnline && s.onlineError[0]) AddL(v, 60, y + 60, 30, 3, "%s", s.onlineError);
            else if (s.tryTime > (s.joinOnline ? 15 : 6)) AddL(v, 60, y + 60, 30, 3, "No answer yet. Is your friend hosting?");
            else AddL(v, 60, y + 60, 30, 1, "Waiting for an answer...");
        }
        AddB(v, 60, 440, 520, 95, B_HOST, s.mode == 1, s.mode == 1 ? "HOSTING" : "HOST A GAME");
        AddB(v, 620, 440, 520, 95, B_JOIN, s.mode == 2, "JOIN A GAME");
        char t[40];
        wsprintfA(t, "NAME: %s", s.name);
        AddB(v, 60, 550, 520, 85, B_NAME, 0, t);
        if (s.online) AddB(v, 620, 550, 520, 85, B_MIC, s.muted ? 2 : s.talking, s.muted ? "MICROPHONE: MUTED" : "MICROPHONE: ON");
        if (s.mode) AddB(v, 60, 650, 520, 85, B_STOP, 2, "DISCONNECT");
        if (s.mode == 1) {               // bots fly around where the host is; both players see them
            wsprintfA(t, Bots_Count() < MAX_BOTS ? "ADD BOT (%d)" : "BOTS: %d", Bots_Count());
            AddB(v, 620, 650, Bots_Count() ? 350 : 520, 85, B_ADDBOT, Bots_Count() > 0, t);
            if (Bots_Count()) AddB(v, 990, 650, 150, 85, B_DELBOT, 0, "LESS");
        }
        AddB(v, 960, 24, 180, 70, B_CLOSE, 0, "CLOSE");
    } else if (g_page == PAGE_CODE) {
        AddL(v, 60, 130, 32, 1, "Type the 5-letter code from your friend's HOST screen");
        v->box = 180;
        lstrcpynA(v->edit, g_code, sizeof(v->edit));
        for (int i = 0; i < 32; i++) {
            char t[2] = {kCodeKeys[i], 0};
            AddB(v, 60 + (i % 11) * 98, 290 + (i / 11) * 98, 90, 90, kCodeKeys[i], 0, t);
        }
        AddB(v, 940, 486, 200, 90, B_DEL, 0, "DELETE");
        AddB(v, 60, 610, 250, 92, B_BACK, 0, "BACK");
        AddB(v, 330, 610, 250, 92, B_PASTE, 0, "PASTE");
        AddB(v, 600, 610, 250, 92, B_USEIP, 0, "USE AN IP");
        AddB(v, 870, 610, 270, 92, B_CONNECT, 1, "JOIN");
    } else if (g_page == PAGE_JOIN) {
        AddL(v, 60, 130, 32, 1, "Type the address your friend sees on their HOST screen");
        v->box = 180;
        lstrcpynA(v->edit, g_addr, sizeof(v->edit));
        static const char keys[] = "123456789.0:";
        for (int i = 0; i < 12; i++) {
            char t[2] = {keys[i], 0};
            AddB(v, 60 + (i % 3) * 180, 300 + (i / 3) * 105, 165, 92, keys[i], 0, t);
        }
        AddB(v, 660, 300, 230, 92, B_DEL, 0, "DELETE");
        AddB(v, 910, 300, 230, 92, B_CLEAR, 0, "CLEAR");
        AddB(v, 660, 405, 480, 92, B_PASTE, 0, "PASTE FROM PC");
        AddB(v, 660, 510, 480, 92, B_CONNECT, 1, "CONNECT");
        AddB(v, 660, 615, 480, 92, B_BACK, 0, "BACK");
    } else {
        AddL(v, 60, 130, 32, 1, "The name your friend sees");
        v->box = 180;
        lstrcpynA(v->edit, g_name, sizeof(v->edit));
        static const char keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        for (int i = 0; i < 36; i++) {
            char t[2] = {keys[i], 0};
            AddB(v, 60 + (i % 12) * 90, 300 + (i / 12) * 95, 82, 85, keys[i], 0, t);
        }
        AddB(v, 60, 610, 250, 92, B_DEL, 0, "DELETE");
        AddB(v, 330, 610, 250, 92, B_CLEAR, 0, "CLEAR");
        AddB(v, 620, 610, 250, 92, B_BACK, 0, "BACK");
        AddB(v, 890, 610, 250, 92, B_SAVE, 1, "SAVE");
    }
}

static void Paste(char* dst, int cap, int code) {
    if (!OpenClipboard(NULL)) return;
    HANDLE h = GetClipboardData(CF_TEXT);
    const char* p = h ? (const char*)GlobalLock(h) : NULL;
    if (p) {
        int n = 0;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        for (; *p && n < cap; p++) {   // one address or code, nothing else
            char c = *p;
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == ':' || c == '-')) break;
            if (code && c >= 'a' && c <= 'z') c -= 32;
            if (code && !strchr(kCodeKeys, c)) break;
            dst[n++] = c;
        }
        dst[n] = 0;
        GlobalUnlock(h);
    }
    CloseClipboard();
}

static void Close(void) {
    InterlockedExchange(&g_drain, 1);
    InterlockedExchange(&g_open, 0);
    if (g_log) g_log("menu: closed");
}

static void Press(int id) {
    char* e = g_page == PAGE_JOIN ? g_addr : g_page == PAGE_CODE ? g_code : g_name;
    int cap = g_page == PAGE_JOIN ? 63 : g_page == PAGE_CODE ? 5 : 15, n = lstrlenA(e);
    MpStatus s;
    Mp_GetStatus(&s);
    if (id < 256) {
        if (n < cap) { e[n] = (char)id; e[n + 1] = 0; }
        return;
    }
    if (g_log) g_log("menu: button %d", id);
    switch (id) {
    case B_HOST: if (s.mode != 1 || s.error[0]) Mp_Host(); break;
    case B_JOIN:
        g_code[0] = g_addr[0] = 0;
        if (Mp_IsRoomCode(s.peer)) lstrcpynA(g_code, s.peer, sizeof(g_code)); else lstrcpynA(g_addr, s.peer, sizeof(g_addr));
        g_page = s.online ? PAGE_CODE : PAGE_JOIN;
        break;
    case B_USEIP: g_page = PAGE_JOIN; break;
    case B_MIC: Mp_SetMuted(!s.muted); break;
    case B_ADDBOT: Bots_Add(); break;
    case B_DELBOT: Bots_Remove(); break;
    case B_NAME: lstrcpynA(g_name, s.name, sizeof(g_name)); g_page = PAGE_NAME; break;
    case B_STOP: Mp_Disconnect(); break;
    case B_CLOSE: Close(); break;
    case B_DEL: if (n) e[n - 1] = 0; break;
    case B_CLEAR: e[0] = 0; break;
    case B_PASTE: Paste(e, cap, g_page == PAGE_CODE); break;
    case B_CONNECT: if (g_page == PAGE_CODE ? n == 5 : n) { Mp_Join(e); g_page = PAGE_MAIN; } break;
    case B_SAVE: if (n) { Mp_SetName(g_name); g_page = PAGE_MAIN; } break;
    case B_BACK: g_page = PAGE_MAIN; break;
    }
}

// ------------------------------------------------------------------ the hint under the button
// "Echo Arena is no longer part of Lone Echo" sits in the loaded text table; overwrite it there.
static const char kHintOld[] = "Echo Arena is no longer part of Lone Echo";
static const char kHintNew[] = "Play the story with a friend";
static DWORD WINAPI HintThread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const SIZE_T chunk = 1 << 20, len = sizeof(kHintOld) - 1;
    BYTE* buf = (BYTE*)VirtualAlloc(NULL, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    HANDLE me = GetCurrentProcess();
    int found = 0;
    DWORD t0 = GetTickCount();
    for (int attempt = 0; buf && attempt < 4 && !found; attempt++) {
        if (attempt) Sleep(1500);
        MEMORY_BASIC_INFORMATION mi;
        for (BYTE* a = NULL; VirtualQuery(a, &mi, sizeof(mi)) == sizeof(mi); a = (BYTE*)mi.BaseAddress + mi.RegionSize) {
            if (mi.State != MEM_COMMIT || mi.Type != MEM_PRIVATE || mi.Protect != PAGE_READWRITE ||
                mi.BaseAddress == (void*)buf) continue;
            for (SIZE_T off = 0; off < mi.RegionSize; off += chunk - len) {
                SIZE_T want = mi.RegionSize - off < chunk ? mi.RegionSize - off : chunk, got = 0;
                BYTE* at = (BYTE*)mi.BaseAddress + off;
                if (!ReadProcessMemory(me, at, buf, want, &got) || got < len) break;
                for (BYTE *p = buf, *end = buf + got - len; p <= end && (p = (BYTE*)memchr(p, 'E', end - p + 1)) != NULL; p++) {
                    if (memcmp(p, kHintOld, len) != 0) continue;
                    char neu[sizeof(kHintOld)] = {0};
                    memcpy(neu, kHintNew, sizeof(kHintNew));
                    if (WriteProcessMemory(me, at + (p - buf), neu, len, &got)) found++;
                }
            }
        }
    }
    if (buf) VirtualFree(buf, 0, MEM_RELEASE);
    if (g_log) g_log("menu: button hint replaced in %d places (%lu ms)", found, GetTickCount() - t0);
    return 0;
}

// ------------------------------------------------------------------ per frame
static float g_org[3], g_ax[3], g_ay[3], g_az[3];   // panel centre and axes (az towards the player)
static float g_hand[2][3], g_hit[2][3];
static int g_hits[2], g_active = 1, g_armed, g_held, g_backHeld;

static void Rot(const ovrQuatf* q, const float v[3], float o[3]) {
    float tx = 2 * (q->y * v[2] - q->z * v[1]), ty = 2 * (q->z * v[0] - q->x * v[2]), tz = 2 * (q->x * v[1] - q->y * v[0]);
    o[0] = v[0] + q->w * tx + q->y * tz - q->z * ty;
    o[1] = v[1] + q->w * ty + q->z * tx - q->x * tz;
    o[2] = v[2] + q->w * tz + q->x * ty - q->y * tx;
}
static float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void Menu_Init(void (*logfn)(const char*, ...)) { g_log = logfn; }

void Menu_Frame(const ovrPosef* head, const ovrPosef* lh, const ovrPosef* rh, unsigned long long level) {
    static unsigned long long lastLevel;
    if (level != lastLevel) {
        lastLevel = level;
        if (level == MENU_FINGERPRINT) CloseHandle(CreateThread(NULL, 0, HintThread, NULL, 0, NULL));
        else if (g_open && level) Close();
    }
    if (InterlockedExchange(&g_wantOpen, 0) && !g_open) {
        float f[3], fz[3] = {0, 0, -1};
        Rot(&head->Orientation, fz, f);
        float l = sqrtf(f[0] * f[0] + f[2] * f[2]);
        if (l < 1e-3f) { f[0] = 0; f[2] = -1; l = 1; }
        f[0] /= l; f[2] /= l;
        g_az[0] = -f[0]; g_az[1] = 0; g_az[2] = -f[2];
        g_ay[0] = 0; g_ay[1] = 1; g_ay[2] = 0;
        g_ax[0] = -f[2]; g_ax[1] = 0; g_ax[2] = f[0];
        g_org[0] = head->Position.x + f[0] * 1.5f;
        g_org[1] = head->Position.y - 0.12f;
        g_org[2] = head->Position.z + f[2] * 1.5f;
        g_page = PAGE_MAIN;
        g_armed = 0;
        g_active = 1;
        InterlockedExchange(&g_open, 1);
        if (g_log) g_log("menu: opened by the MULTIPLAYER button");
    }
    if (!g_open) return;

    const ovrPosef* h[2] = {lh, rh};
    float uv[2][2] = {0};
    for (int i = 0; i < 2; i++) {
        float d[3], fz[3] = {0, 0, -1}, rel[3];
        g_hand[i][0] = h[i]->Position.x; g_hand[i][1] = h[i]->Position.y; g_hand[i][2] = h[i]->Position.z;
        Rot(&h[i]->Orientation, fz, d);
        for (int k = 0; k < 3; k++) rel[k] = g_org[k] - g_hand[i][k];
        float dn = Dot(d, g_az), t = fabsf(dn) > 1e-4f ? Dot(rel, g_az) / dn : -1;
        g_hits[i] = 0;
        if (dn < 0 && t > 0) {
            for (int k = 0; k < 3; k++) { g_hit[i][k] = g_hand[i][k] + d[k] * t; rel[k] = g_hit[i][k] - g_org[k]; }
            uv[i][0] = (Dot(rel, g_ax) / PANEL_W + 0.5f) * PW;
            uv[i][1] = (0.5f - Dot(rel, g_ay) / PANEL_H) * PH;
            g_hits[i] = uv[i][0] >= 0 && uv[i][0] < PW && uv[i][1] >= 0 && uv[i][1] < PH;
        }
    }
    int other = 1 - g_active;
    if (g_trig[other] > 0.6f && g_trig[g_active] < 0.3f && g_hits[other]) g_active = other;
    if (!g_hits[g_active] && g_hits[other]) g_active = other;

    BuildView(&g_view);
    if (g_hits[g_active])
        for (int i = 0; i < g_view.nb; i++) {
            const Btn* b = &g_view.b[i];
            if (uv[g_active][0] >= b->x && uv[g_active][0] < b->x + b->w && uv[g_active][1] >= b->y && uv[g_active][1] < b->y + b->h)
                g_view.hover = i;
        }
    float tr = g_trig[g_active];
    if (!g_armed) {   // the pull that opened the menu must end first
        g_armed = g_trig[0] < 0.3f && g_trig[1] < 0.3f;
        g_held = 0;
    } else if (!g_held && tr > 0.6f) {
        g_held = 1;
        if (g_view.hover >= 0) Press(g_view.b[g_view.hover].id);
    } else if (g_held && g_trig[0] < 0.3f && g_trig[1] < 0.3f) g_held = 0;
    int back = g_back;
    if (back && !g_backHeld) {
        if (g_page == PAGE_MAIN) Close(); else g_page = PAGE_MAIN;
    }
    g_backHeld = back;
}

// ------------------------------------------------------------------ drawing
static HDC g_dc;
static DWORD* g_bits;
static HFONT Font(int size) {
    static struct { int size; HFONT f; } cache[16];
    for (int i = 0; i < 16; i++) {
        if (cache[i].f && cache[i].size == size) return cache[i].f;
        if (!cache[i].f) {
            cache[i].size = size;
            return cache[i].f = CreateFontA(-size, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                            ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
        }
    }
    return (HFONT)GetStockObject(SYSTEM_FONT);
}
static void Poly(int x, int y, int w, int h, int cut, COLORREF fill, COLORREF line, int lw) {
    POINT p[6] = {{x + cut, y}, {x + w, y}, {x + w, y + h - cut}, {x + w - cut, y + h}, {x, y + h}, {x, y + cut}};
    HBRUSH b = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, lw, line);
    HGDIOBJ ob = SelectObject(g_dc, b), op = SelectObject(g_dc, pen);
    Polygon(g_dc, p, 6);
    SelectObject(g_dc, ob);
    SelectObject(g_dc, op);
    DeleteObject(b);
    DeleteObject(pen);
}
static void Text(int x, int y, int size, COLORREF c, const char* s) {
    SelectObject(g_dc, Font(size));
    SetTextColor(g_dc, c);
    TextOutA(g_dc, x, y, s, lstrlenA(s));
}

static int Paint(const View* v) {
    if (!g_dc) {
        g_dc = CreateCompatibleDC(NULL);
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), PW, -PH, 1, 32, BI_RGB}};
        HBITMAP bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, (void**)&g_bits, NULL, 0);
        if (!bmp) { DeleteDC(g_dc); g_dc = NULL; return 0; }
        SelectObject(g_dc, bmp);
        SetBkMode(g_dc, TRANSPARENT);
    }
    static const COLORREF col[4] = {RGB(240, 244, 246), RGB(150, 165, 175), RGB(90, 220, 215), RGB(255, 180, 80)};
    RECT all = {0, 0, PW, PH};
    FillRect(g_dc, &all, (HBRUSH)GetStockObject(BLACK_BRUSH));
    Poly(3, 3, PW - 7, PH - 7, 34, RGB(24, 29, 36), RGB(150, 165, 175), 4);
    static const char* title[4] = {"MULTIPLAYER", "JOIN BY ADDRESS", "YOUR NAME", "JOIN A GAME"};
    Text(60, 32, 56, col[0], title[v->page]);
    RECT rule = {60, 108, PW - 60, 111};
    HBRUSH teal = CreateSolidBrush(col[2]);
    FillRect(g_dc, &rule, teal);
    for (int i = 0; i < v->nl; i++) Text(v->l[i].x, v->l[i].y, v->l[i].size, col[v->l[i].color], v->l[i].text);
    if (v->box) {
        Poly(60, v->box, PW - 120, 90, 12, RGB(10, 13, 17), col[2], 3);
        char t[72];
        wsprintfA(t, "%s_", v->edit);
        Text(84, v->box + 18, lstrlenA(t) > 34 ? 26 : 54, col[0], t);
    }
    for (int i = 0; i < v->nb; i++) {
        const Btn* b = &v->b[i];
        int hot = i == v->hover;
        COLORREF fill = b->style == 1 ? RGB(20, 100, 105) : b->style == 2 ? RGB(105, 48, 34) : RGB(48, 60, 76);
        if (hot) fill = RGB(225, 232, 236);
        Poly(b->x, b->y, b->w, b->h, 16, fill, hot ? RGB(255, 255, 255) : RGB(130, 146, 158), hot ? 5 : 3);
        int size = lstrlenA(b->text) == 1 ? 52 : 40;
        SelectObject(g_dc, Font(size));
        SetTextColor(g_dc, hot ? RGB(20, 26, 34) : col[0]);
        RECT r = {b->x, b->y, b->x + b->w, b->y + b->h};
        DrawTextA(g_dc, b->text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    DeleteObject(teal);
    GdiFlush();
    for (int y = 0; y < PH; y++)   // opaque, except the two cut corners
        for (int x = 0; x < PW; x++) {
            int out = x + y < 36 || (PW - 1 - x) + (PH - 1 - y) < 36;
            g_bits[y * PW + x] = out ? 0 : g_bits[y * PW + x] | 0xFF000000u;
        }
    return 1;
}

static const char* kHlsl =
    "cbuffer M : register(b0) { float4 c[4]; float4 col; float4 mode; };\n"
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint id : SV_VertexID) { V o; o.p = c[id]; o.uv = float2(id & 1, id >> 1); return o; }\n"
    "float4 ps(V i) : SV_Target { if (mode.x < 0.5) return t.Sample(s, i.uv);\n"
    "  if (mode.x < 1.5) return col; float d = length(i.uv * 2 - 1); if (d > 1) discard;\n"
    "  return d < 0.65 ? col : float4(0.02, 0.05, 0.06, 1); }\n";
static ID3D11VertexShader* g_vs;
static ID3D11PixelShader* g_ps;
static ID3D11Buffer* g_cb;
static ID3D11SamplerState* g_samp;
static ID3D11Texture2D* g_tex;
static ID3D11ShaderResourceView* g_srv;
static int g_state;   // 0 not tried, 1 ready, -1 failed

static int InitGpu(ID3D11Device* dev) {
    if (g_state) return g_state > 0;
    g_state = -1;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    pD3DCompile compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : NULL;
    ID3DBlob *a = NULL, *b = NULL, *err = NULL;
    if (!compile || FAILED(compile(kHlsl, strlen(kHlsl), "menu", NULL, NULL, "vs", "vs_4_0", 0, 0, &a, &err)) ||
        FAILED(compile(kHlsl, strlen(kHlsl), "menu", NULL, NULL, "ps", "ps_4_0", 0, 0, &b, &err))) {
        if (g_log) g_log("menu: shader failed: %s", err ? (char*)ID3D10Blob_GetBufferPointer(err) : "?");
        return 0;
    }
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), NULL, &g_vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_ps);
    ID3D10Blob_Release(a);
    ID3D10Blob_Release(b);
    D3D11_BUFFER_DESC bd = {96, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_cb);
    D3D11_SAMPLER_DESC sd = {0};
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(dev, &sd, &g_samp);
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = PW; td.Height = PH; td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &g_tex)))
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)g_tex, NULL, &g_srv);
    if (g_vs && g_ps && g_cb && g_samp && g_srv) g_state = 1;
    if (g_log) g_log("menu: panel %s", g_state > 0 ? "ready" : "resources FAILED");
    return g_state > 0;
}

static void Quad(ID3D11DeviceContext* ctx, const ovrPosef* eye, const ovrFovPort* fov, const float pt[4][3], const float* col, float mode) {
    float cb[24];
    ovrQuatf inv = {-eye->Orientation.x, -eye->Orientation.y, -eye->Orientation.z, eye->Orientation.w};
    for (int i = 0; i < 4; i++) {
        float r[3] = {pt[i][0] - eye->Position.x, pt[i][1] - eye->Position.y, pt[i][2] - eye->Position.z}, v[3];
        Rot(&inv, r, v);
        float w = -v[2];
        cb[i * 4 + 0] = (2 * v[0] - (fov->RightTan - fov->LeftTan) * w) / (fov->RightTan + fov->LeftTan);
        cb[i * 4 + 1] = (2 * v[1] - (fov->UpTan - fov->DownTan) * w) / (fov->UpTan + fov->DownTan);
        cb[i * 4 + 2] = w * 0.5f;
        cb[i * 4 + 3] = w;
    }
    for (int k = 0; k < 4; k++) { cb[16 + k] = col[k]; cb[20 + k] = mode; }
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)g_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_Draw(ctx, 4, 0);
}

void Menu_Draw(ID3D11Device* dev, ID3D11DeviceContext* ctx, const ovrPosef* eye, const ovrFovPort* fov) {
    if (!g_open || !InitGpu(dev)) return;
    if (memcmp(&g_view, &g_drawn, sizeof(g_view)) != 0 && Paint(&g_view)) {
        g_drawn = g_view;
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)g_tex, 0, NULL, g_bits, PW * 4, 0);
        ID3D11DeviceContext_GenerateMips(ctx, g_srv);
    }
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShader(ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &g_srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &g_samp);
    float p[4][3];
    static const float white[4] = {1, 1, 1, 1}, beam[4] = {0.35f, 0.9f, 0.9f, 0.55f}, dot[4] = {0.0f, 0.75f, 0.72f, 1};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 3; k++)
            p[i][k] = g_org[k] + g_ax[k] * ((i & 1) - 0.5f) * PANEL_W + g_ay[k] * (0.5f - (i >> 1)) * PANEL_H;
    Quad(ctx, eye, fov, p, white, 0);
    int a = g_active;
    if (g_hits[a]) {
        // ray: a thin ribbon turned towards the eye
        float d[3], e[3], s[3];
        for (int k = 0; k < 3; k++) d[k] = g_hit[a][k] - g_hand[a][k];
        e[0] = eye->Position.x - g_hand[a][0]; e[1] = eye->Position.y - g_hand[a][1]; e[2] = eye->Position.z - g_hand[a][2];
        s[0] = d[1] * e[2] - d[2] * e[1]; s[1] = d[2] * e[0] - d[0] * e[2]; s[2] = d[0] * e[1] - d[1] * e[0];
        float l = sqrtf(Dot(s, s));
        if (l > 1e-5f) {
            for (int i = 0; i < 4; i++)
                for (int k = 0; k < 3; k++)
                    p[i][k] = g_hand[a][k] + d[k] * ((i >> 1) ? 1.0f : 0.06f) + s[k] / l * ((i & 1) ? 0.0015f : -0.0015f);
            Quad(ctx, eye, fov, p, beam, 1);
        }
        for (int i = 0; i < 4; i++)
            for (int k = 0; k < 3; k++)
                p[i][k] = g_hit[a][k] + g_ax[k] * ((i & 1) - 0.5f) * 0.026f + g_ay[k] * (0.5f - (i >> 1)) * 0.026f;
        Quad(ctx, eye, fov, p, dot, 2);
    }
    ID3D11ShaderResourceView* none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
}
