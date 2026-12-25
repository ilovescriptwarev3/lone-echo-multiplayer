#pragma once
#include "mp_net.h"
#define MAX_BOTS 3
void Bots_Init(unsigned char* exe, void (*logfn)(const char*, ...));
void Bots_Add(void);                    // host
void Bots_Remove(void);
int Bots_Hidden(int k);                 // behind a wall, seen from here
int Bots_Count(void);                   // how many there are (on the friend's side: how many the host has)
void Bots_Packet(const void* d, int n); // network thread
void Bots_Tick(void);                   // game thread, every frame: the host's bots think and move here
// Once per picture. ours / theirs: without world shift, theirs NULL when there is no friend. Returns how many poses it wrote.
int Bots_Frame(int host, const MpPose* ours, const MpPose* theirs, MpPose out[MAX_BOTS]);
float Bots_Sight(void);                  // how far away the thing under the crosshair is (at most 12 m)
int Bots_Ray(const float from[3], const float to[3], float hit[3], float normal[3]);   // game thread; engine world; 1 = something is in the way
