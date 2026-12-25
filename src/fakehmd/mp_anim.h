#pragma once
// Animation sync (mp_anim.c): characters, robots and doors take the host's pose.
int MpAnim_Install(void (*logfn)(const char*, ...), int (*allowed)(void));
void MpAnim_Frame(int host, int connected);
void MpAnim_GameTick(unsigned char* game);
void MpAnim_Packet(const void* d, int n);   // network thread
void MpAnim_Enable(int on);
void MpAnim_Dump(const char* path);
void MpEvents_DropHeld(void);
void* MpEvents_Detour(unsigned char* target, const unsigned char* expect, int n, void* hook);
