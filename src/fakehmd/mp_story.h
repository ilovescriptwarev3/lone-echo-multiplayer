#pragma once
// Story sync (mp_story.c): the client hears each voice line when the host does, and is brought to the host's area.
int MpStory_Install(void (*logfn)(const char*, ...));
void MpStory_Frame(int host, int connected, unsigned long long level, const unsigned long long* levels, int nLevels);
void MpStory_Packet(const void* d, int n);                    // network thread
int MpStory_Shares(void);                                      // host, or a client following one, with a story running
int MpStory_StoryLoaded(void);                                 // a story is in memory
int MpStory_SameArea(void);                                   // most levels run in both games
int MpStory_RemoteHasLevel(unsigned long long level);         // is this level running in the other game too?
// Script events of the host, in order and tied to the lines: the client's story gets each one when it is that far.
#define EV_SCRIPT 2                                            // a message one of the scripts sent (0 the engine, 1 the client)
void MpStory_HostEvent(const unsigned long long m[7], int from);
int MpStory_NextEvent(unsigned long long m[7]);               // client, game thread: 1 = this one is due now, 2 = a script's
void MpStory_Status(char* out, int n);                        // one line for the multiplayer menu, or empty
void MpStory_Enable(int voice, int follow);                   // tests
void MpStory_Load(const char* slot, const char* file);        // tests: load a save
void MpStory_Chapter(const char* levels);                    // tests: start somewhere else in the story
int MpStory_Asking(void);                                      // our own game is waiting for an answer
int MpStory_PickLine(int i);                                 // game thread: the i-th line of the dialogue window, answer or topic
void MpStory_TestSpeed(float f);                              // tests: 0 = off
void MpStory_Answer(int i);                                   // tests: press answer i of the next question
int MpStory_ChoiceOpen(void);                                 // client: an answer is being asked for
void MpStory_Systems(const char* path);
void MpStory_Dump(const char* path);
