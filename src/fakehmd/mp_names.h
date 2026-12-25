#pragma once
// Which object is transform N? (mp_names.c) The engine's list is filled in a different order in every game.
void Names_Update(unsigned char* game);         // game thread, every frame
unsigned Names_Id(unsigned index);              // 0 = no name, or not to be synced
int Names_Index(unsigned id);                   // -1 = not here
int Names_Count(void);
int Names_HasBody(unsigned index);
unsigned char* Names_Body(unsigned index);       // game thread: its physics body, NULL = none
int Names_MoveBody(unsigned index, const float pos[3], const float quat[4], const float speed[3]);
int Names_Sample(int* out, int n);
unsigned Names_Hash(unsigned long long level, unsigned long long actor, unsigned long long comp);
unsigned Names_ActorHash(unsigned long long level, unsigned long long actor);
unsigned Names_Actor(unsigned index);           // which actor a transform belongs to, 0 = none
int Names_Global(unsigned index);                // from the level that holds the players' own bodies and tools
int Names_ActorIndex(unsigned actor);           // its first transform, -1 = not here
int Names_OfActor(unsigned actor, int* out, int max);
