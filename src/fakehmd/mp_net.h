#pragma once

typedef struct {
    float pos[3];
    float rot[4];  // quaternion x y z w
} MpTransform;

typedef struct {
    int valid;
    unsigned long long level;  // hash of the level the player is in
    MpTransform head;
    MpTransform hands[2];
    float room[4];  // world rotation of the player's play space (its "up" is the body's up)
    float curl[2][3];  // left/right: index, other fingers, thumb. 0 relaxed, 1 closed, negative = straight
} MpPose;

int Mp_Init(const char* iniPath, void (*logfn)(const char*, ...));
int Mp_Enabled(void);
void Mp_SetLocal(const MpPose* p);
int Mp_GetRemote(MpPose* out, double* ageSeconds, char name[16]);

// ---- object sync (host -> client)
#define MP_MAX_OBJECTS 60000
#pragma pack(push, 1)
typedef struct {
    unsigned short idx;  // index in the engine transform array
    float q[4];          // local rotation
    float p[3];          // local position
} MpObj;
#pragma pack(pop)

#define MP_VERSION 7  // both players need the same version
int Mp_IsHost(void);
void Mp_SendRaw(const void* d, int n);   // any other packet (animation), unreliable
void Mp_SendObjects(const MpObj* objs, int n);
// Host: a sample of transforms that never moved, so the client can check it has the same world.
void Mp_SendProbes(const MpObj* objs, int n);
int Mp_GetProbes(MpObj* out, int max, double* ageSeconds);
// Script events (mp_events.c): 7 x u64 message, host -> client, sent 3x, de-duplicated by sequence.
void Mp_SendEvent(const unsigned long long msg[7]);
// Client: calls fn once for every event received since the last call.
void Mp_TakeEvents(void (*fn)(const unsigned long long* msg, void* ctx), void* ctx);
// Calls fn for every override received within maxAge seconds. Holds the network lock.
void Mp_ForEachObject(double maxAge, void (*fn)(const MpObj* o, void* ctx), void* ctx);

// ---- used by the in-game menu; changes apply at once and are saved to loneecho_mp.ini
typedef struct {
    int mode, port, nAddr;           // mode 0 off, 1 host, 2 join
    double age, tryTime;             // seconds since the last packet / since we started waiting
    unsigned long long remoteLevel;
    char name[16], remoteName[16], peer[64], error[100], addr[4][40];
    // online rooms (Photon, loneecho_photon.dll)
    int online;                      // 1 = available on this PC
    int joinOnline;                  // mode 2: joining a room code, not an address
    int viaOnline;                   // the friend's packets come through the room
    int rtt, voice, muted, talking, hearing;   // voice 0 off, 1 connecting, 2 on
    char code[12], onlineError[100], voiceError[100];
} MpStatus;
void Mp_GetStatus(MpStatus* s);
void Mp_Host(void);
void Mp_Join(const char* addr);     // an address, or a 5-letter room code
int Mp_IsRoomCode(const char* s);
void Mp_SetMuted(int muted);
void Mp_SetVoiceGains(float left, float right);
void Mp_Disconnect(void);
void Mp_SetName(const char* name);
