// Lone Echo multiplayer: UDP pose exchange between two players.
//
// Config: bin\win7\loneecho_mp.ini
//   [mp]
//   enabled=1
//   name=Jack
//   port=6800              ; UDP port this game listens on
//   peer=192.168.1.20:6800 ; the other player's address (LAN IP, Tailscale IP, ...)
//
// Each game sends its local player's world-space head and hand poses about
// 30 times a second to the peer and keeps the latest pose it received.
// Packets are tiny (~150 bytes); no server is needed.
//
// With loneecho_photon.dll and the [photon] App IDs present, the same packets can also travel
// through an online room with a 5-letter code. A host listens on both at once.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mp_net.h"
#include "mp_bots.h"
#include "mp_anim.h"
#include "mp_story.h"
#include "mp_hands.h"
#include "mp_names.h"
#include "../photon/le_photon.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

#define MP_MAGIC 0x504D454C  // 'LEMP'
#define MP_OBJ_MAGIC 0x4F4D454C  // 'LEMO'
#define MP_PROBE_MAGIC 0x534D454C  // 'LEMS': samples of the host's static transforms
#define MP_EVT_MAGIC 0x454D454C  // 'LEME': a script event to replay
#define MP_OBJS_PER_PACKET 40

#pragma pack(push, 1)
typedef struct {
    unsigned int magic;
    unsigned short version;
    unsigned short flags;
    unsigned int seq;
    char name[16];
    unsigned long long level;
    float head[7];      // x y z qx qy qz qw (world)
    float hands[2][7];  // left, right
    float room[4];      // play-space rotation (world)
    signed char curl[2][3];  // fingers, 1/100
    char pad[2];
} MpPacket;
typedef struct {
    unsigned int magic;
    unsigned short version;
    unsigned short count;
    struct { unsigned int id; float q[4], p[3]; } objs[MP_OBJS_PER_PACKET];   // by name (mp_names.c)
} MpObjPacket;
#define OBJ_WIRE 32
typedef struct {
    unsigned int magic;
    unsigned short version;
    unsigned short pad;
    unsigned int seq;
    unsigned long long msg[7];
} MpEvtPacket;
#pragma pack(pop)

static CRITICAL_SECTION g_mpLock;
#define MAX_EVTS 256           // an area that switches on raises dozens at once
static unsigned long long g_evts[MAX_EVTS][7];
static int g_evtN;
static unsigned int g_evtSeen[512];
static int g_evtSeenPos;
static unsigned int g_evtSeq;
static int g_host;
static struct { MpObj o; double t; unsigned int id; } *g_objs;  // overrides from the host, by index
static MpObj g_probes[MP_OBJS_PER_PACKET];
static int g_probeN;
static double g_probeTime;
static MpPose g_local, g_remote;
static double g_remoteTime;
static char g_remoteName[16];
static int g_enabled;
static SOCKET g_sock = INVALID_SOCKET;
static struct sockaddr_in g_peer;
static int g_havePeer;
static char g_name[16] = "Player";
static LARGE_INTEGER g_freq;
static void (*g_log)(const char*, ...);

static double MpNow(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)g_freq.QuadPart;
}

static void PackPose(float* dst, const MpTransform* t) {
    memcpy(dst, t->pos, 12);
    memcpy(dst + 3, t->rot, 16);
}
static void UnpackPose(MpTransform* t, const float* src) {
    memcpy(t->pos, src, 12);
    memcpy(t->rot, src + 3, 16);
}

static int g_port = 6800;
static char g_peerStr[128];      // the address we join
static char g_fixedPeer[128];    // host only: a peer given by LONEECHO_MP_PEER (tests)
static char g_ini[MAX_PATH];
static volatile LONG g_reconf;   // the menu changed something: reopen the socket
static int g_mode;               // 0 off, 1 host, 2 join
static char g_error[100];
static char g_addrs[4][40];
static int g_nAddr;
static double g_since;
#define PEER_LOST 5.0
static int MpSetupSocket(void);
static void Save(const char* key, const char* val);

// ---- online rooms
static const PhApi* g_ph;        // NULL = not available
static PhStatus g_phs;           // refreshed by the network thread
static int g_joinOnline;         // mode 2 with a room code
static int g_via;                // how the friend's packets arrive: 1 UDP, 2 room
static int g_muted;
static char g_room[12];          // our own code, kept for the next time we host

int Mp_IsRoomCode(const char* s) {
    if (lstrlenA(s) != 5) return 0;
    for (int i = 0; i < 5; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '2' && s[i] <= '9'))) return 0;
    return 1;
}

static void HandlePacket(const char* buf, int n, const struct sockaddr_in* from);
static void __cdecl OnRoomData(const void* d, int n) {
    char buf[2048];
    if (n < 8 || n > (int)sizeof(buf)) return;
    memcpy(buf, d, n);
    HandlePacket(buf, n, NULL);
}

static void LoadPhoton(void) {
    char rt[64], vo[64], path[MAX_PATH];
    HMODULE me = NULL;
    GetPrivateProfileStringA("photon", "realtime", "", rt, sizeof(rt), g_ini);
    GetPrivateProfileStringA("photon", "voice", "", vo, sizeof(vo), g_ini);
    if (!rt[0]) { if (g_log) g_log("mp: no [photon] realtime id: direct connections only"); return; }
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)LoadPhoton, &me);
    GetModuleFileNameA(me, path, sizeof(path));
    char* sl = strrchr(path, '\\');
    if (!sl || sl - path > MAX_PATH - 32) return;
    lstrcpyA(sl + 1, "loneecho_photon.dll");
    HMODULE m = LoadLibraryA(path);
    PhGetApi_t get = m ? (PhGetApi_t)GetProcAddress(m, "PhGetApi") : NULL;
    const PhApi* api = get ? get(PH_API_VERSION) : NULL;
    if (!api || !api->start(rt, vo, g_log, OnRoomData)) {
        if (g_log) g_log("mp: loneecho_photon.dll not usable (%lu): direct connections only", GetLastError());
        return;
    }
    api->setMuted(g_muted);
    g_ph = api;
    if (g_log) g_log("mp: online rooms available%s", vo[0] ? ", with voice" : "");
}

// Sends one packet to the friend, whichever way they are connected.
static void NetSend(const void* d, int n, int reliable) {
    EnterCriticalSection(&g_mpLock);
    int fresh = g_remote.valid && MpNow() - g_remoteTime < PEER_LOST;
    int room = g_phs.state == 3 && (g_joinOnline || g_via == 2 || !fresh);
    int udp = g_havePeer && !g_joinOnline && !(g_via == 2 && fresh);
    struct sockaddr_in to = g_peer;
    SOCKET s = g_sock;
    LeaveCriticalSection(&g_mpLock);
    if (room && g_ph) g_ph->send(d, n, reliable);
    if (udp && s != INVALID_SOCKET)
        for (int i = 0; i < (reliable ? 3 : 1); i++) sendto(s, (const char*)d, n, 0, (struct sockaddr*)&to, sizeof(to));
}

// from: the sender's address, NULL = came through the room.
static void HandlePacket(const char* buf, int n, const struct sockaddr_in* from) {
    int via = from ? 1 : 2;
    if (n < 8 || !g_mode) return;
    if (g_mode == 2 && g_joinOnline != !from) return;
    if (g_mode == 1) {
        EnterCriticalSection(&g_mpLock);
        int fresh = g_remote.valid && MpNow() - g_remoteTime <= PEER_LOST, drop = 0;
        if (fresh && g_via != via) drop = 1;                    // one friend at a time
        else if (from && g_havePeer && !g_fixedPeer[0]) {
            if (!fresh) { g_havePeer = 0; g_remote.valid = 0; }  // they left: the next player may join
            else if (from->sin_addr.s_addr != g_peer.sin_addr.s_addr || from->sin_port != g_peer.sin_port) drop = 1;
        }
        LeaveCriticalSection(&g_mpLock);
        if (drop) return;
    }
    if (((const MpPacket*)buf)->magic == MP_MAGIC && ((const MpPacket*)buf)->version != MP_VERSION) {
        lstrcpyA(g_error, "Your friend has a different version of the mod.");
        return;
    }
    if (n >= 8 && ((const MpObjPacket*)buf)->magic == MP_OBJ_MAGIC && g_objs) {
        const MpObjPacket* op = (const MpObjPacket*)buf;
        int cnt = op->count;
        if (op->version == MP_VERSION && cnt <= MP_OBJS_PER_PACKET && n >= 8 + cnt * OBJ_WIRE) {
            double now = MpNow();
            EnterCriticalSection(&g_mpLock);
            for (int i = 0; i < cnt; i++) {
                int idx = Names_Index(op->objs[i].id);
                if (idx < 0 || idx >= MP_MAX_OBJECTS) continue;      // not here
                g_objs[idx].o.idx = (unsigned short)idx;
                memcpy(g_objs[idx].o.q, op->objs[i].q, 28);
                g_objs[idx].id = op->objs[i].id;
                g_objs[idx].t = now;
            }
            LeaveCriticalSection(&g_mpLock);
        }
    } else if (n == (int)sizeof(MpEvtPacket) && ((const MpEvtPacket*)buf)->magic == MP_EVT_MAGIC) {
        const MpEvtPacket* ep = (const MpEvtPacket*)buf;
        if (ep->version == MP_VERSION) {
            EnterCriticalSection(&g_mpLock);
            int dup = 0;
            for (int i = 0; i < 512; i++) dup |= g_evtSeen[i] == ep->seq;
            if (!dup) {
                g_evtSeen[g_evtSeenPos] = ep->seq;
                g_evtSeenPos = (g_evtSeenPos + 1) % 512;
                if (g_evtN < MAX_EVTS) memcpy(g_evts[g_evtN++], ep->msg, sizeof(ep->msg));
            }
            LeaveCriticalSection(&g_mpLock);
        }
    } else if (n >= 8 && ((const MpObjPacket*)buf)->magic == MP_PROBE_MAGIC) {
        const MpObjPacket* op = (const MpObjPacket*)buf;
        int cnt = op->count;
        if (op->version == MP_VERSION && cnt <= MP_OBJS_PER_PACKET && n >= 8 + cnt * OBJ_WIRE) {
            EnterCriticalSection(&g_mpLock);
            g_probeN = 0;
            for (int i = 0; i < cnt; i++) {
                int idx = Names_Index(op->objs[i].id);
                if (idx < 0) continue;
                g_probes[g_probeN].idx = (unsigned short)idx;
                memcpy(g_probes[g_probeN++].q, op->objs[i].q, 28);
            }
            g_probeTime = MpNow();
            LeaveCriticalSection(&g_mpLock);
            static int logged;
            if (!logged++ && g_log) g_log("mp: world samples arriving (%d)", cnt);
        }
    } else if (((const MpObjPacket*)buf)->magic == 0x594D454C) {  // 'LEMY'
        MpStory_Packet(buf, n);
    } else if (((const MpObjPacket*)buf)->magic == 0x544D454C) {  // 'LEMT'
        Hands_Packet(buf, n);
    } else if (((const MpObjPacket*)buf)->magic == 0x424D454C) {  // 'LEMB'
        Bots_Packet(buf, n);
    } else if (((const MpObjPacket*)buf)->magic == 0x414D454C) {  // 'LEMA'
        MpAnim_Packet(buf, n);
    } else if (n == (int)sizeof(MpPacket)) {
        const MpPacket* p = (const MpPacket*)buf;
        if (p->magic == MP_MAGIC && p->version == MP_VERSION) {
            EnterCriticalSection(&g_mpLock);
            UnpackPose(&g_remote.head, p->head);
            UnpackPose(&g_remote.hands[0], p->hands[0]);
            UnpackPose(&g_remote.hands[1], p->hands[1]);
            memcpy(g_remote.room, p->room, sizeof(p->room));
            for (int k = 0; k < 6; k++) g_remote.curl[k / 3][k % 3] = p->curl[k / 3][k % 3] / 100.0f;
            g_remote.level = p->level;
            g_remote.valid = 1;
            memcpy(g_remoteName, p->name, sizeof(g_remoteName));
            g_remoteName[15] = 0;
            g_remoteTime = MpNow();
            g_error[0] = 0;
            g_via = via;
            if (from && !g_havePeer) {  // no peer configured: answer whoever talks to us
                g_peer = *from;
                g_havePeer = 1;
                if (g_log) g_log("mp: peer learned from first packet");
            }
            LeaveCriticalSection(&g_mpLock);
        }
    }
}

static DWORD WINAPI MpThread(LPVOID arg) {
    (void)arg;
    unsigned int seq = 0;
    double nextSend = 0, nextPh = 0, retry = 0;
    char buf[2048];
    LoadPhoton();
    for (;;) {
        if (InterlockedExchange(&g_reconf, 0) || (g_mode && !g_joinOnline && g_sock == INVALID_SOCKET && MpNow() > retry)) {
            MpSetupSocket();
            retry = MpNow() + 3.0;
        }
        if (g_ph && MpNow() >= nextPh) {
            PhStatus st;
            nextPh = MpNow() + 0.1;
            g_ph->status(&st);
            EnterCriticalSection(&g_mpLock);
            g_phs = st;
            int newCode = g_mode == 1 && st.state >= 2 && st.code[0] && lstrcmpA(st.code, g_room);
            if (newCode) lstrcpynA(g_room, st.code, sizeof(g_room));
            LeaveCriticalSection(&g_mpLock);
            if (newCode) Save("room", g_room);
        }
        if (g_sock == INVALID_SOCKET) {
            Sleep(g_mode ? 5 : 20);
            if (!g_mode || !g_ph) continue;
        } else {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(g_sock, &rs);
            struct timeval tv = {0, 5000};
            if (select(0, &rs, NULL, NULL, &tv) > 0) {
                struct sockaddr_in from;
                int fl = sizeof(from);
                int n = recvfrom(g_sock, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
                if (n >= 8) HandlePacket(buf, n, &from);
            }
        }
        double t = MpNow();
        if (t >= nextSend) {
            nextSend = t + 1.0 / 30.0;
            MpPacket p;
            memset(&p, 0, sizeof(p));
            EnterCriticalSection(&g_mpLock);
            int ok = g_local.valid;
            p.magic = MP_MAGIC;
            p.version = MP_VERSION;
            p.seq = seq++;
            memcpy(p.name, g_name, sizeof(p.name));
            p.level = g_local.level;
            PackPose(p.head, &g_local.head);
            PackPose(p.hands[0], &g_local.hands[0]);
            PackPose(p.hands[1], &g_local.hands[1]);
            memcpy(p.room, g_local.room, sizeof(p.room));
            for (int k = 0; k < 6; k++) p.curl[k / 3][k % 3] = (signed char)(g_local.curl[k / 3][k % 3] * 100.0f);
            LeaveCriticalSection(&g_mpLock);
            if (ok) NetSend(&p, sizeof(p), 0);
        }
    }
}

// This PC's addresses for the "tell your friend" list: adapters with a gateway, plus Tailscale.
static void FindAddrs(void) {
    ULONG size = 32768;
    IP_ADAPTER_ADDRESSES* list = (IP_ADAPTER_ADDRESSES*)malloc(size);
    char out[4][40];
    int n = 0;
    if (list && GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                     GAA_FLAG_SKIP_DNS_SERVER, NULL, list, &size) == NO_ERROR)
        for (IP_ADAPTER_ADDRESSES* a = list; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u && n < 4; u = u->Next) {
                const BYTE* b = (const BYTE*)&((struct sockaddr_in*)u->Address.lpSockaddr)->sin_addr;
                int ts = b[0] == 100 && b[1] >= 64 && b[1] < 128;
                if ((b[0] == 169 && b[1] == 254) || (!a->FirstGatewayAddress && !ts)) continue;
                int lan = b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] < 32) || (b[0] == 192 && b[1] == 168);
                char where[20];
                if (lan) lstrcpyA(where, "same network");
                else if (ts) lstrcpyA(where, "Tailscale");
                else wsprintfA(where, "%.16ls", a->FriendlyName);   // Radmin VPN, Hamachi...
                int at = lan ? 0 : n;                                // home network first
                memmove(out + at + 1, out + at, (n < 3 ? n - at : 3 - at) * sizeof(out[0]));
                wsprintfA(out[at], "%d.%d.%d.%d (%s)", b[0], b[1], b[2], b[3], where);
                n++;
            }
        }
    free(list);
    EnterCriticalSection(&g_mpLock);
    memcpy(g_addrs, out, sizeof(out));
    g_nAddr = n;
    LeaveCriticalSection(&g_mpLock);
}

// (Re)opens the socket for the current mode. Network thread only.
static int MpSetupSocket(void) {
    static int started;
    WSADATA wd;
    if (!started) { WSAStartup(MAKEWORD(2, 2), &wd); started = 1; }
    EnterCriticalSection(&g_mpLock);
    SOCKET old = g_sock;
    g_sock = INVALID_SOCKET;
    int mode = g_mode;
    char host[128];
    lstrcpynA(host, mode == 2 ? g_peerStr : g_fixedPeer, sizeof(host));
    g_havePeer = 0;
    g_remote.valid = 0;
    g_probeN = 0;
    g_evtN = 0;
    g_via = 0;
    ZeroMemory(&g_phs, sizeof(g_phs));
    g_joinOnline = mode == 2 && Mp_IsRoomCode(g_peerStr);
    if (g_objs) memset(g_objs, 0, MP_MAX_OBJECTS * sizeof(*g_objs));
    g_error[0] = 0;
    g_since = MpNow();
    LeaveCriticalSection(&g_mpLock);
    if (old != INVALID_SOCKET) closesocket(old);
    if (g_ph) {
        if (mode == 1 && !host[0]) g_ph->open(1, g_room, g_name);
        else if (mode == 2 && g_joinOnline) g_ph->open(0, host, g_name);
        else g_ph->leave();
    }
    if (mode == 2 && g_joinOnline) {
        if (g_log) g_log("mp: joining room %s as '%s'", host, g_name);
        if (!g_ph) lstrcpyA(g_error, "Room codes need loneecho_photon.dll and its App IDs.");
        return 0;
    }
    if (!mode) { if (g_log) g_log("mp: not connected"); return 0; }
    if (mode == 1) FindAddrs();

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)g_port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr*)&a, sizeof(a)) != 0) {
        if (g_log) g_log("mp: cannot bind UDP port %d (%d)", g_port, WSAGetLastError());
        wsprintfA(g_error, "UDP port %d is used by another program.", g_port);
        closesocket(s);
        return 0;
    }
    if (host[0]) {
        char full[128];
        int pport = 6800;
        lstrcpynA(full, host, sizeof(full));
        char* colon = strrchr(host, ':');
        if (colon) { *colon = 0; pport = atoi(colon + 1); }
        struct addrinfo hints = {0}, *res = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (pport > 0 && pport < 65536 && getaddrinfo(host, NULL, &hints, &res) == 0 && res) {
            EnterCriticalSection(&g_mpLock);
            g_peer = *(struct sockaddr_in*)res->ai_addr;
            g_peer.sin_port = htons((u_short)pport);
            g_havePeer = 1;
            LeaveCriticalSection(&g_mpLock);
            freeaddrinfo(res);
        } else {
            if (g_log) g_log("mp: cannot resolve peer '%s'", full);
            lstrcpyA(g_error, "That address doesn't work. Check the numbers.");
            closesocket(s);
            return 0;
        }
    }
    g_sock = s;
    if (g_log) g_log("mp: %s as '%s' on UDP %d, peer %s", mode == 1 ? "HOSTING" : "joining", g_name, g_port,
                     host[0] ? host : "(whoever joins)");
    return 1;
}

static void Save(const char* key, const char* val) {
    if (!WritePrivateProfileStringA("mp", key, val, g_ini) && g_log)
        g_log("mp: could not save %s to the ini (%lu)", key, GetLastError());
}
static void SetMode(int mode) {
    EnterCriticalSection(&g_mpLock);
    g_mode = mode;
    g_joinOnline = mode == 2 && Mp_IsRoomCode(g_peerStr);
    g_host = mode == 1;
    g_fixedPeer[0] = 0;
    g_error[0] = 0;
    g_remote.valid = 0;
    g_since = MpNow();
    LeaveCriticalSection(&g_mpLock);
    InterlockedExchange(&g_reconf, 1);
}
void Mp_Host(void) {
    SetMode(1);
    Save("host", "1");
    Save("connect", "1");
}
void Mp_Join(const char* addr) {
    EnterCriticalSection(&g_mpLock);
    lstrcpynA(g_peerStr, addr, sizeof(g_peerStr));
    LeaveCriticalSection(&g_mpLock);
    SetMode(2);
    Save("peer", addr);
    Save("host", "0");
    Save("connect", "1");
}
void Mp_SetMuted(int muted) {
    g_muted = muted != 0;
    if (g_ph) g_ph->setMuted(g_muted);
    Save("mute", g_muted ? "1" : "0");
}
void Mp_SetVoiceGains(float left, float right) { if (g_ph) g_ph->setGains(left, right); }

void Mp_Disconnect(void) {
    SetMode(0);
    Save("connect", "0");
}
void Mp_SetName(const char* name) {
    EnterCriticalSection(&g_mpLock);
    ZeroMemory(g_name, sizeof(g_name));
    lstrcpynA(g_name, name, sizeof(g_name));
    LeaveCriticalSection(&g_mpLock);
    Save("name", name);
}
void Mp_GetStatus(MpStatus* s) {
    ZeroMemory(s, sizeof(*s));
    EnterCriticalSection(&g_mpLock);
    s->mode = g_mode;
    s->port = g_port;
    s->age = g_remote.valid ? MpNow() - g_remoteTime : 1e9;
    s->tryTime = MpNow() - (g_remote.valid ? g_remoteTime : g_since);
    s->remoteLevel = g_remote.level;
    lstrcpynA(s->name, g_name, sizeof(s->name));
    lstrcpynA(s->remoteName, g_remoteName, sizeof(s->remoteName));
    lstrcpynA(s->peer, g_peerStr, sizeof(s->peer));
    lstrcpynA(s->error, g_error, sizeof(s->error));
    s->online = g_ph != NULL;
    s->joinOnline = g_joinOnline;
    s->viaOnline = g_via == 2;
    s->rtt = g_phs.rtt;
    s->voice = g_phs.voice;
    s->muted = g_muted;
    s->talking = g_phs.talking;
    s->hearing = g_phs.hearing;
    if (g_mode == 1 && g_phs.state >= 2) lstrcpynA(s->code, g_phs.code, sizeof(s->code));
    lstrcpynA(s->onlineError, g_phs.error, sizeof(s->onlineError));
    lstrcpynA(s->voiceError, g_phs.voiceError, sizeof(s->voiceError));
    s->nAddr = g_nAddr;
    memcpy(s->addr, g_addrs, sizeof(s->addr));
    LeaveCriticalSection(&g_mpLock);
}

int Mp_Init(const char* iniPath, void (*logfn)(const char*, ...)) {
    g_log = logfn;
    lstrcpynA(g_ini, iniPath, sizeof(g_ini));
    QueryPerformanceFrequency(&g_freq);
    InitializeCriticalSection(&g_mpLock);
    g_enabled = GetPrivateProfileIntA("mp", "enabled", 0, iniPath);
    if (!g_enabled) {
        if (g_log) g_log("mp: disabled (no [mp] enabled=1 in %s)", iniPath);
        return 0;
    }
    char peer[128] = "";
    GetPrivateProfileStringA("mp", "name", "Player", g_name, sizeof(g_name), iniPath);
    GetPrivateProfileStringA("mp", "peer", "", peer, sizeof(peer), iniPath);
    GetPrivateProfileStringA("mp", "room", "", g_room, sizeof(g_room), iniPath);
    if (!Mp_IsRoomCode(g_room)) g_room[0] = 0;
    g_muted = GetPrivateProfileIntA("mp", "mute", 0, iniPath);
    int port = GetPrivateProfileIntA("mp", "port", 6800, iniPath);
    char envPort[16], envPeer[128];
    if (GetEnvironmentVariableA("LONEECHO_MP_PORT", envPort, sizeof(envPort))) port = atoi(envPort);
    int env = 0;
    if (GetEnvironmentVariableA("LONEECHO_MP_PEER", envPeer, sizeof(envPeer))) {
        lstrcpynA(peer, envPeer, sizeof(peer));
        env = 1;
    }
    if (GetEnvironmentVariableA("LONEECHO_MP_NAME", envPeer, sizeof(envPeer))) lstrcpynA(g_name, envPeer, sizeof(g_name));

    g_port = port;
    lstrcpynA(g_peerStr, peer, sizeof(g_peerStr));
    g_host = GetPrivateProfileIntA("mp", "host", 0, iniPath);
    char envHost[8];
    if (GetEnvironmentVariableA("LONEECHO_MP_HOST", envHost, sizeof(envHost))) { g_host = atoi(envHost); env = 1; }
    if (g_host && env) lstrcpynA(g_fixedPeer, GetEnvironmentVariableA("LONEECHO_MP_PEER", envPeer, sizeof(envPeer)) ? envPeer : "", sizeof(g_fixedPeer));
    if (env || GetPrivateProfileIntA("mp", "connect", 1, iniPath)) g_mode = g_host ? 1 : peer[0] ? 2 : 0;
    if (!g_mode) g_host = 0;
    g_reconf = 1;
    g_objs = calloc(MP_MAX_OBJECTS, sizeof(*g_objs));
    g_evtSeq = GetTickCount() * 131u + GetCurrentProcessId();  // a restarted peer must not reuse numbers
    if (g_log) g_log("mp: role %s", !g_mode ? "none yet (use the MULTIPLAYER button)" : g_host ? "HOST (sends objects)" : "client (receives objects)");
    CreateThread(NULL, 0, MpThread, NULL, 0, NULL);
    return 1;
}

int Mp_Enabled(void) { return g_enabled; }

void Mp_SetLocal(const MpPose* p) {
    if (!g_enabled) return;
    EnterCriticalSection(&g_mpLock);
    g_local = *p;
    LeaveCriticalSection(&g_mpLock);
}

int Mp_GetRemote(MpPose* out, double* ageSeconds, char name[16]) {
    if (!g_enabled) return 0;
    EnterCriticalSection(&g_mpLock);
    *out = g_remote;
    if (ageSeconds) *ageSeconds = g_remote.valid ? MpNow() - g_remoteTime : 1e9;
    if (name) memcpy(name, g_remoteName, 16);
    LeaveCriticalSection(&g_mpLock);
    return out->valid;
}

int Mp_IsHost(void) { return g_enabled && g_host; }

void Mp_SendRaw(const void* d, int n) { if (g_enabled && g_mode) NetSend(d, n, 0); }

static void SendObjPackets(unsigned int magic, const MpObj* objs, int n);
void Mp_SendObjects(const MpObj* objs, int n) { SendObjPackets(MP_OBJ_MAGIC, objs, n); }
void Mp_SendProbes(const MpObj* objs, int n) {
    if (!g_host) return;
    if (n > MP_OBJS_PER_PACKET) n = MP_OBJS_PER_PACKET;
    SendObjPackets(MP_PROBE_MAGIC, objs, n);
}

void Mp_SendEvent(const unsigned long long msg[7]) {
    if (!g_enabled || !g_mode) return;
    EnterCriticalSection(&g_mpLock);
    MpEvtPacket p;
    p.magic = MP_EVT_MAGIC;
    p.version = MP_VERSION;
    p.pad = 0;
    p.seq = ++g_evtSeq;
    memcpy(p.msg, msg, sizeof(p.msg));
    LeaveCriticalSection(&g_mpLock);
    NetSend(&p, sizeof(p), 1);
}

void Mp_TakeEvents(void (*fn)(const unsigned long long* msg, void* ctx), void* ctx) {
    if (!g_enabled) return;
    static __declspec(thread) unsigned long long tmp[MAX_EVTS][7];
    EnterCriticalSection(&g_mpLock);
    int n = g_evtN;
    memcpy(tmp, g_evts, n * sizeof(tmp[0]));
    g_evtN = 0;
    LeaveCriticalSection(&g_mpLock);
    for (int i = 0; i < n; i++) fn(tmp[i], ctx);
}

int Mp_GetProbes(MpObj* out, int max, double* ageSeconds) {
    if (!g_enabled) return 0;
    EnterCriticalSection(&g_mpLock);
    int n = g_probeN < max ? g_probeN : max;
    memcpy(out, g_probes, n * sizeof(MpObj));
    *ageSeconds = g_probeN ? MpNow() - g_probeTime : 1e9;
    LeaveCriticalSection(&g_mpLock);
    return n;
}

static void SendObjPackets(unsigned int magic, const MpObj* objs, int n) {
    if (!g_enabled || !g_mode) return;
    MpObjPacket p;
    p.magic = magic;
    p.version = MP_VERSION;
    int c = 0;
    for (int i = 0; i < n; i++) {
        p.objs[c].id = Names_Id(objs[i].idx);
        if (p.objs[c].id) memcpy(p.objs[c++].q, objs[i].q, 28);
        if (c == MP_OBJS_PER_PACKET || (i == n - 1 && c)) {
            p.count = (unsigned short)c;
            NetSend(&p, 8 + c * OBJ_WIRE, 0);
            c = 0;
        }
    }
}

void Mp_ForEachObject(double maxAge, void (*fn)(const MpObj* o, void* ctx), void* ctx) {
    if (!g_enabled || !g_objs) return;
    double now = MpNow();
    EnterCriticalSection(&g_mpLock);
    for (int i = 0; i < MP_MAX_OBJECTS; i++)
        if (g_objs[i].t > 0 && now - g_objs[i].t < maxAge && Names_Id(i) == g_objs[i].id) fn(&g_objs[i].o, ctx);
    LeaveCriticalSection(&g_mpLock);
}
