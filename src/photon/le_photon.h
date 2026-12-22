#pragma once
// loneecho_photon.dll: online rooms and voice chat through Photon, as a plain C interface.
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int state;          // 0 off, 1 connecting, 2 alone in the room, 3 the friend is in the room
    int rtt;            // ms to Photon's server
    int voice;          // 0 off, 1 connecting, 2 on
    int muted;
    int talking;        // our microphone is being sent right now
    int hearing;        // the friend's voice is playing right now
    long sent, received;
    char code[12];
    char error[96];
    char voiceError[96];
} PhStatus;
typedef struct {
    // dir: folder-independent settings; log gets one line per call; onData runs on Photon's thread
    int(__cdecl* start)(const char* appRealtime, const char* appVoice, void (*log)(const char*, ...),
                        void (*onData)(const void* data, int n));
    // host != 0: opens a room (code empty = make a new one). Keeps retrying until leave().
    void(__cdecl* open)(int host, const char* code, const char* playerName);
    void(__cdecl* leave)(void);
    void(__cdecl* send)(const void* data, int n, int reliable);
    void(__cdecl* setMuted)(int muted);
    void(__cdecl* setGains)(float left, float right);   // how loud the friend is in each ear
    void(__cdecl* status)(PhStatus* out);
} PhApi;
typedef const PhApi*(__cdecl* PhGetApi_t)(int version);   // export "PhGetApi"; NULL = other version
#define PH_API_VERSION 1
#ifdef __cplusplus
}
#endif
