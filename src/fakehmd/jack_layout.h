// Where Jack lives in the installed game's own archives (Lone Echo 3.17.4). Generated; offsets only,
// no game data. The model is read from the player's own install at run time.
#pragma once

#define JACK_ARCHIVE "6113bd53bd411194"
#define JACK_GPU_BASE 88131536u
#define JACK_GPU_SIZE 4650056u
#define JACK_SKEL_OFF 1991152u
#define JACK_SKEL_SIZE 28304u

typedef struct { unsigned vb, nv, stride, ib, ni; unsigned char uv, nrm, tan, bi, bw; } JackMesh;
static const JackMesh kJackMesh[] = {
    {0, 9781, 64, 625984, 33975, 20, 40, 48, 56, 60},
    {693936, 12201, 72, 1572408, 49764, 20, 48, 56, 64, 68},
    {1671936, 2549, 72, 1855464, 12048, 20, 48, 56, 64, 68},
    {1879560, 22615, 72, 3507840, 83310, 20, 48, 56, 64, 68},
    {3674460, 388, 52, 3694636, 1233, 16, 28, 36, 44, 48},
    {3697104, 2803, 52, 3842860, 10530, 16, 28, 36, 44, 48},
    {3863920, 2870, 56, 4024640, 10044, 20, 32, 40, 48, 52},
    {4044728, 7124, 52, 4415176, 29127, 16, 28, 36, 44, 48},
    {4473432, 2468, 64, 4631384, 9336, 20, 40, 48, 56, 60},
};
typedef struct { unsigned char mesh, mat; unsigned start, count; } JackPart;
static const JackPart kJackPart[] = {
    {0, 5, 0, 33975},
    {1, 4, 0, 49764},
    {2, 3, 0, 12048},
    {3, 7, 0, 83310},
    {4, 0, 0, 1233},
    {5, 1, 0, 10530},
    {6, 9, 0, 10044},
    {7, 2, 0, 10038},
    {7, 6, 10038, 19089},
    {8, 8, 0, 9336},
};
// base colour, normal, specular+gloss, mask, emissive
static const char* const kJackTex[10][5] = {
    {"8cd58ef1b6314b03", "e86b87d8bde459e3", "9f7970fc866bdfa6", "a68b671d8a7b4a5e", NULL},  // c7842ca1cefde379
    {"23c2379a7e0be458", "e48da4d76ea68ff3", "059baaa913736053", "e41a31c69ba4a9f0", "8921cfc348f9d473"},  // jck_backpack
    {"5ed4c52c53377f55", "8f1d0665fce4adcb", "0c5524d080cb3555", "5757895a4685bc60", NULL},  // jck_helmet
    {"506cf67f046e866f", "25518996febd3e9a", "a9a89d237f74bced", "ba0f530f62409dcf", NULL},  // 2e79fd0c0d25f9f3
    {"2cae45029e0d4299", "72821691d12dc31b", "1f54913e1f4c6deb", "7f2fa9ade57a7343", NULL},  // jck_arm
    {"49ee58412f4f10c1", "1e8bc1a8856ce8cc", "721fa2245d4e98a7", "39fc991d813b5351", NULL},  // jck_leg
    {"50a017418b767aa0", "b6619d87935e2c20", "f3f39a735f63aadc", "9117a3abab535917", "d62225039a8b1939"},  // jck_head
    {"33c0bf78b378c27b", "f4c6fd7f5092e223", "922593860e38d6b0", "3b4220a3dfcc7b07", NULL},  // jck_hand
    {"f92ac2ab35115d78", "fa1cbfc96cad63ce", "236338e56ed16716", "985530190923d4ef", NULL},  // jck_body
    {"b217b54c61ca3638", "19539a0f3db6f687", "e5d8318d53931bd2", "5ffdf77b64c17b11", "ceecf12ed6945a37"},  // 3cee9f283df08b6a
};
