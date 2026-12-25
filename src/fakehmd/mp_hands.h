#pragma once
// What the players do with their hands (mp_hands.c): grabs, plugs, cutting.
int Hands_Install(void (*logfn)(const char*, ...));
void Hands_Tick(unsigned char* game, int together);   // game thread, every frame
void Hands_Frame(int host, int connected);            // every picture
// The button (holo-buttons, holo-table points, arm computer, dialogue window ...) nearest to a line of sight, engine world. 1 = found.
// Not the buttons on the arm that points (Hands_OwnButtons, while it hangs down). wide: 0.07 = 4 degrees off the crosshair at most.
int Hands_NearButton(const float eye[3], const float dir[3], float wide, float out[3], int* id);
void Hands_OwnButtons(const float hand[3]);
// The tool button on the back of the wrist of a hand: where, how it is turned; returns its state (3 = pressed), -1 = none.
int Hands_ToolButton(const float hand[3], float at[3], float turn[4]);
void Hands_Packet(const void* d, int n);              // network thread
int Hands_Holds(int hand);                             // 0 nothing, 1 a wall or handrail, 2 a thing
int Hands_Mine(unsigned actor);                       // held by our player, or let go a moment ago
int Hands_List(unsigned* out, int max);
int Hands_Beam(float from[3], float hit[3]);          // the other player's cutter
void Hands_Dump(const char* path);                    // tests
void Hands_Test(const char* cmd);
void Mp_WorldShift(float out[3]);                     // fakehmd.c
void Mp_HandAt(int whose, int hand, float out[3]);
int Mp_LocalPos(int index, float out[7]);
int Mp_WorldPos(int index, float out[3]);
