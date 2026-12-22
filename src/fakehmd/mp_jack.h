#pragma once
#include <d3d11_1.h>
// Poses are in the viewer's OVR tracking space (x right, y up, -z forward), metres.
typedef struct { float headP[3], headQ[4], handP[2][3], handQ[2][4], up[3], curl[2][3]; } JackPose;   // curl: index, other fingers, thumb
void Jack_Start(void (*logfn)(const char*, ...));              // begins loading in the background
int Jack_Ready(ID3D11Device* dev);                             // 1 once the model can be drawn
void Jack_SetPose(const JackPose* p, double now);
// Draws into the bound render target + depth buffer. proj = {2/(R+L), (R-L)/(R+L), 2/(U+D), (U-D)/(U+D)}
void Jack_Draw(ID3D11DeviceContext* ctx, const float eyeP[3], const float eyeQ[4], const float proj[4],
               float zNear, float zFar);
