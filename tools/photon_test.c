// photon_test.exe <dll> <ini> host|join <code or -> <seconds> <codefile>
// Talks to Photon through loneecho_photon.dll without the game: 30 numbered packets per second.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "../src/photon/le_photon.h"
typedef struct { unsigned seq; unsigned kind; char pad[192]; } Pkt;
static volatile long got, gotRel, lastSeq = -1, firstSeq = -1, bad, ooo;
static void lg(const char* f, ...) { va_list a; va_start(a, f); printf("   [%6.1f] ", GetTickCount() % 100000 / 1000.0); vprintf(f, a); printf("\n"); fflush(stdout); va_end(a); }
static void onData(const void* d, int n) {
    const Pkt* p = (const Pkt*)d;
    if (n != sizeof(Pkt) || p->pad[7] != (char)(p->seq * 7)) { bad++; return; }
    if (p->kind) { gotRel++; return; }
    if (firstSeq < 0) firstSeq = p->seq;
    if ((long)p->seq < lastSeq) ooo++; else lastSeq = p->seq;
    got++;
}
int main(int c, char** v) {
    if (c < 7) return 2;
    char rt[64], vo[64];
    GetPrivateProfileStringA("photon", "realtime", "", rt, 64, v[2]);
    GetPrivateProfileStringA("photon", "voice", "", vo, 64, v[2]);
    HMODULE m = LoadLibraryA(v[1]);
    PhGetApi_t g = m ? (PhGetApi_t)GetProcAddress(m, "PhGetApi") : NULL;
    const PhApi* a = g ? g(PH_API_VERSION) : NULL;
    if (!a) { printf("cannot load dll %lu\n", GetLastError()); return 1; }
    if (!a->start(rt, vo, lg, onData)) { printf("no app id\n"); return 1; }
    int host = !strcmp(v[3], "host");
    a->open(host, strcmp(v[4], "-") ? v[4] : "", v[3]);
    unsigned seq = 0, rel = 0, muteAt = getenv("MUTE_AT") ? atoi(getenv("MUTE_AT")) : 0;
    DWORD t0 = GetTickCount(), end = t0 + atoi(v[5]) * 1000, nextP = t0;
    int wrote = 0;
    PhStatus s;
    while (GetTickCount() < end) {
        a->status(&s);
        if (host && s.state >= 2 && !wrote) { FILE* f = fopen(v[6], "w"); if (f) { fputs(s.code, f); fclose(f); } wrote = 1; }
        if (muteAt && GetTickCount() - t0 > muteAt * 1000) { a->setMuted(1); muteAt = 0; lg("MUTED"); }
        Pkt p = {0};
        if (s.state == 3) {
            p.seq = seq++; p.pad[7] = (char)(p.seq * 7); a->send(&p, sizeof p, 0);
            if (seq % 30 == 0) { p.seq = rel++; p.kind = 1; p.pad[7] = (char)(p.seq * 7); a->send(&p, sizeof p, 1); }
        }
        if (GetTickCount() >= nextP) {
            nextP += 2000;
            lg("%s state %d code %s rtt %d voice %d talk %d hear %d | sent %u+%u got %ld+%ld err '%s' '%s'", v[3], s.state, s.code, s.rtt, s.voice, s.talking, s.hearing, seq, rel, got, gotRel, s.error, s.voiceError);
        }
        Sleep(33);
    }
    printf("RESULT %s: sent %u unreliable %u reliable; got %ld of %ld unreliable (%ld out of order), %ld reliable, %ld bad\n", v[3], seq, rel, got, lastSeq - firstSeq + 1, ooo, gotRel, bad);
    a->leave();
    Sleep(1500);
    return 0;
}
