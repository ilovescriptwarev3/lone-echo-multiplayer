#pragma once
#include <d3d11_1.h>
#include "ovr112.h"
// The multiplayer menu: opened by the main menu's own MULTIPLAYER button, drawn into the eyes.
#define LEVEL_MENU 0xAC360E41E4EDE056ull
#define MENU_FINGERPRINT 0x7480DA210101DEC6ull   // only the main menu level is enabled

void Menu_Init(void (*logfn)(const char*, ...));
// Called for every script message; 1 = it was a click on MULTIPLAYER, keep it from the game.
int Menu_TakesMessage(const unsigned long long msg[7]);
int Menu_IsOpen(void);
// Reads the controllers for the menu and hides triggers/buttons from the game while it is open.
void Menu_FilterInput(ovrInputState* in);
// Once per frame, tracking-space poses.
void Menu_Frame(const ovrPosef* head, const ovrPosef* lhand, const ovrPosef* rhand, unsigned long long level);
// Draws into the bound render target (blend + rasterizer state already set).
void Menu_Draw(ID3D11Device* dev, ID3D11DeviceContext* ctx, const ovrPosef* eye, const ovrFovPort* fov);
