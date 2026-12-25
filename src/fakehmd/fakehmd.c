// dinput8.dll for Lone Echo: an early-loaded helper with a built-in fake headset.
//
// The game imports dinput8.dll, so a copy in bin\win7 is loaded before the game
// starts. It forwards the real DirectInput exports to System32\dinput8.dll.
//
// Set LONEECHO_FAKEHMD=1 before launching and this DLL replaces the Oculus runtime: it
// hooks GetProcAddress in loneecho.exe so the LibOVR loader compiled into the
// game gets our ovr_* functions instead of the real runtime's. The game then
// believes a Rift + Touch controllers are connected. The head and hands are
// driven by mouse and keyboard, and the left eye is shown in the desktop window.
// Without it nothing is changed. (The game quits on unknown command-line
// switches, so this is an environment variable.) LONEECHO_FAKEHMD_FPS sets the
// frame rate cap (default 60).
//
// Controls (only while the game window is focused):
//   hold right mouse  look around          W A S D / Q E  move head
//   I J K L           left thumbstick      U / O          right thumbstick x
//   F / G             left / right grip    R / T          left / right trigger
//   1 2               X / Y                3 4            A / B
//   M                 menu (Enter) button  Space          right trigger
//   mouse + left click  point and click in the main menu
//   Z / C (hold)      reach left / right hand forward

#define COBJMACROS
#define _CRT_SECURE_NO_WARNINGS

#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include "ovr112.h"
#include "mp_net.h"
#include "mp_jack.h"
#include "mp_anim.h"
#include "mp_story.h"
#include "mp_names.h"
#include "mp_hands.h"
#include "mp_bots.h"
#include "mp_expr.h"
#include "mp_menu.h"

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "dxguid.lib")

#define EXPORT __declspec(dllexport)

// ---------------------------------------------------------------- logging
static FILE* g_log;
static CRITICAL_SECTION g_lock;

static void Log(const char* fmt, ...) {
    if (!g_log) return;
    va_list va;
    va_start(va, fmt);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    vfprintf(g_log, fmt, va);
    fputc('\n', g_log);
    fflush(g_log);
    va_end(va);
}

// ---------------------------------------------------------------- dinput8 forwarding
static HMODULE g_realDinput;
static FARPROC RealDinput(const char* name) {
    if (!g_realDinput) {
        char path[MAX_PATH];
        GetSystemDirectoryA(path, MAX_PATH);
        lstrcatA(path, "\\dinput8.dll");
        g_realDinput = LoadLibraryA(path);
    }
    return g_realDinput ? GetProcAddress(g_realDinput, name) : NULL;
}
typedef HRESULT(WINAPI* PFN_DI8Create)(HINSTANCE, DWORD, const IID*, void**, void*);
HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE h, DWORD v, const IID* r, void** o, void* u) {
    PFN_DI8Create f = (PFN_DI8Create)RealDinput("DirectInput8Create");
    return f ? f(h, v, r, o, u) : E_FAIL;
}
HRESULT WINAPI Proxy_DllCanUnloadNow(void) {
    HRESULT(WINAPI * f)(void) = (HRESULT(WINAPI*)(void))RealDinput("DllCanUnloadNow");
    return f ? f() : S_FALSE;
}
HRESULT WINAPI Proxy_DllGetClassObject(const CLSID* c, const IID* r, void** o) {
    HRESULT(WINAPI * f)(const CLSID*, const IID*, void**) =
        (HRESULT(WINAPI*)(const CLSID*, const IID*, void**))RealDinput("DllGetClassObject");
    return f ? f(c, r, o) : E_FAIL;
}
HRESULT WINAPI Proxy_DllRegisterServer(void) { return E_NOTIMPL; }
HRESULT WINAPI Proxy_DllUnregisterServer(void) { return E_NOTIMPL; }
const void* WINAPI Proxy_GetdfDIJoystick(void) {
    const void*(WINAPI * f)(void) = (const void*(WINAPI*)(void))RealDinput("GetdfDIJoystick");
    return f ? f() : NULL;
}

// ---------------------------------------------------------------- fake HMD state
static HMODULE g_self;
static int g_trackingOrigin = 0;  // eye level, the real default: the game never sets it, and saves made inside a pod need it
static LARGE_INTEGER g_qpcFreq, g_qpcStart;
static double g_lastInputTime;
static float g_headPos[3] = {0, 1.65f, 0};
static float g_yaw, g_pitch;
static double g_lastSubmit;
static double g_targetFrame = 1.0 / 60.0;
static long long g_frames;
// scripted input (UDP command port), merged with keyboard/mouse
static struct {
    int handSet[2];
    float handPos[2][3];
    int aimSet[2];
    float aimYaw[2], aimPitch[2];
    int reach[2];
    unsigned buttons;
    float trig[2], grip[2], stick[2][2];
    int point[2];   // index finger extended (other fingers curled), for holo-buttons
} g_cmd;
static ovrSession const g_session = (ovrSession)(uintptr_t)0x4C454D50;  // non-null handle

static double g_buzzT = -1e9;      // when the right controller last had to buzz: the hand touches something (desk.c)
static double Now(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_qpcStart.QuadPart) / (double)g_qpcFreq.QuadPart;
}

static int GameFocused(void) {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
static int Key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static ovrQuatf QuatYawPitch(float yaw, float pitch) {
    float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
    float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
    // q = qYaw(Y axis) * qPitch(X axis)
    ovrQuatf q = {cy * sp, sy * cp, -sy * sp, cy * cp};
    return q;
}

static void DeskUpdate(float dt);
static int DeskHand(int hand, ovrPosef* p);
static void UpdateInput(void) {
    double t = Now();
    double dt = t - g_lastInputTime;
    if (dt < 0.001) return;
    if (dt > 0.1) dt = 0.1;
    g_lastInputTime = t;
    DeskUpdate((float)dt);
}

static void RotateVec(ovrQuatf q, const float v[3], float out[3]) {
    // out = q * v * q^-1
    float ux = q.x, uy = q.y, uz = q.z, s = q.w;
    float dotuv = ux * v[0] + uy * v[1] + uz * v[2];
    float dotuu = ux * ux + uy * uy + uz * uz;
    float cx = uy * v[2] - uz * v[1], cy = uz * v[0] - ux * v[2], cz = ux * v[1] - uy * v[0];
    out[0] = 2 * dotuv * ux + (s * s - dotuu) * v[0] + 2 * s * cx;
    out[1] = 2 * dotuv * uy + (s * s - dotuu) * v[1] + 2 * s * cy;
    out[2] = 2 * dotuv * uz + (s * s - dotuu) * v[2] + 2 * s * cz;
}

static float HeadHeightOffset(void) { return g_trackingOrigin == 1 ? 0.0f : -1.65f; }

static void HeadPose(ovrPosef* p) {
    p->Orientation = QuatYawPitch(g_yaw, g_pitch);
    p->Position.x = g_headPos[0];
    p->Position.y = g_headPos[1] + HeadHeightOffset();
    p->Position.z = g_headPos[2];
}

// In the main menu the right hand points at the mouse cursor and left click pulls its trigger.
unsigned long long Mp_LevelFingerprint(void);
static float g_testMouse[3];   // "mouse u v" command: on, u, v (0..1 across the window)
static int MousePoint(float* u, float* v) {
    if (Mp_LevelFingerprint() != MENU_FINGERPRINT || g_cmd.aimSet[1] || g_cmd.handSet[1] || g_cmd.reach[1]) return 0;
    if (g_testMouse[0] > 0) { *u = g_testMouse[1]; *v = g_testMouse[2]; return 1; }
    if (!GameFocused()) return 0;
    POINT m;
    RECT r;
    HWND w = GetForegroundWindow();
    if (!GetCursorPos(&m) || !ScreenToClient(w, &m) || !GetClientRect(w, &r) || r.right < 1 || r.bottom < 1) return 0;
    *u = (float)m.x / r.right;
    *v = (float)m.y / r.bottom;
    return *u >= 0 && *u <= 1 && *v >= 0 && *v <= 1;
}
static int MouseHand(ovrPosef* p) {
    float u, v, aspect = 9.0f / 16.0f;
    if (!MousePoint(&u, &v)) return 0;
    RECT r;
    if (g_testMouse[0] <= 0 && GetClientRect(GetForegroundWindow(), &r) && r.right > 0) aspect = (float)r.bottom / r.right;
    // the window shows the left eye (1.1 tan to each side), cropped to its shape
    float dist = Menu_IsOpen() ? 1.5f : 3.5f, eye[3] = {-0.032f, 0, 0}, off[3] = {0.2f, -0.3f, -0.45f}, eo[3], ho[3], d[3];
    float ray[3] = {(u * 2 - 1) * 1.1f * dist, (1 - v * 2) * 1.1f * aspect * dist, -dist}, t[3];
    ovrQuatf hq = QuatYawPitch(g_yaw, g_pitch);
    RotateVec(hq, eye, eo);
    RotateVec(hq, ray, t);
    RotateVec(QuatYawPitch(g_yaw, 0), off, ho);
    for (int i = 0; i < 3; i++) d[i] = eo[i] + t[i] - ho[i];
    p->Orientation = QuatYawPitch(atan2f(-d[0], -d[2]), atan2f(d[1], sqrtf(d[0] * d[0] + d[2] * d[2])));
    p->Position.x = g_headPos[0] + ho[0];
    p->Position.y = g_headPos[1] + HeadHeightOffset() + ho[1];
    p->Position.z = g_headPos[2] + ho[2];
    return 1;
}

static ovrQuatf QuatMul(ovrQuatf a, ovrQuatf b);
static void WorldToOvr(const float w[3], ovrQuatf rq, const float rp[3], float out[3]);
#include "desk.c"

static void HandPose(int hand, ovrPosef* p) {
    if (hand == 1 && MouseHand(p)) return;
    if (DeskHand(hand, p)) return;
    int reach = g_cmd.reach[hand];
    float hy = g_cmd.aimSet[hand] ? g_cmd.aimYaw[hand] : g_yaw;
    float hp = g_cmd.aimSet[hand] ? g_cmd.aimPitch[hand] : (reach ? g_pitch : -0.3f);
    float shoulder[3] = {hand ? 0.2f : -0.2f, -0.3f, 0.0f}, sh[3];
    RotateVec(QuatYawPitch(g_yaw, 0), shoulder, sh);
    float fwd[3] = {0, 0, reach ? -0.6f : -0.3f}, dir[3];
    p->Orientation = QuatYawPitch(hy, hp);
    if (g_cmd.handSet[hand]) {
        p->Position.x = g_cmd.handPos[hand][0];
        p->Position.y = g_cmd.handPos[hand][1] + HeadHeightOffset();
        p->Position.z = g_cmd.handPos[hand][2];
        return;
    }
    RotateVec(p->Orientation, fwd, dir);
    p->Position.x = g_headPos[0] + sh[0] + dir[0];
    p->Position.y = g_headPos[1] + HeadHeightOffset() + sh[1] + dir[1];
    p->Position.z = g_headPos[2] + sh[2] + dir[2];
}

// Velocity per device (0 head, 1 left, 2 right) from position changes over time.
// The game uses hand velocity for pushing off surfaces, so it must not be zero.
static struct { float pos[3]; float vel[3]; double t; int init; } g_vel[3];

static void FillPoseState(ovrPoseStatef* ps, const ovrPosef* pose, double t, int dev) {
    ZeroMemory(ps, sizeof(*ps));
    ps->ThePose = *pose;
    ps->TimeInSeconds = t;
    double now = Now();
    if (dev >= 0 && dev < 3) {
        float p[3] = {pose->Position.x, pose->Position.y, pose->Position.z};
        double dt = now - g_vel[dev].t;
        if (!g_vel[dev].init) {
            memcpy(g_vel[dev].pos, p, 12);
            g_vel[dev].t = now;
            g_vel[dev].init = 1;
        } else if (dt > 0.008) {
            for (int i = 0; i < 3; i++) {
                float v = (float)((p[i] - g_vel[dev].pos[i]) / dt);
                g_vel[dev].vel[i] = g_vel[dev].vel[i] * 0.3f + v * 0.7f;
            }
            memcpy(g_vel[dev].pos, p, 12);
            g_vel[dev].t = now;
        }
        ps->LinearVelocity.x = g_vel[dev].vel[0];
        ps->LinearVelocity.y = g_vel[dev].vel[1];
        ps->LinearVelocity.z = g_vel[dev].vel[2];
    }
}

// ---------------------------------------------------------------- D3D11 swap chains
typedef struct ovrTextureSwapChainData {
    ovrTextureSwapChainDesc desc;
    int length, current, committed;
    ID3D11Texture2D* tex[3];
    ID3D11ShaderResourceView* srv[3];
    ID3D11RenderTargetView* rtv[3];
} Chain;

typedef struct ovrMirrorTextureData {
    ovrMirrorTextureDesc desc;
    ID3D11Texture2D* tex;
    ID3D11RenderTargetView* rtv;
} Mirror;

static ID3D11Device* g_dev;
static ID3D11DeviceContext* g_ctx;
static ID3D11DeviceContext1* g_ctx1;
static ID3DDeviceContextState* g_blitState;
static ID3D11VertexShader* g_vs;
static ID3D11PixelShader* g_ps;
static ID3D11SamplerState* g_samp;
static ID3D11RasterizerState* g_rast;
static ID3D11Buffer* g_cb;
static ID3D11Buffer* g_mcb;
static Mirror* g_mirror;
static int g_blitBroken;

static DXGI_FORMAT TypedFormat(int f) {
    switch (f) {
        case 1: return DXGI_FORMAT_B5G6R5_UNORM;
        case 2: return DXGI_FORMAT_B5G5R5A1_UNORM;
        case 3: return DXGI_FORMAT_B4G4R4A4_UNORM;
        case 4: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 5: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case 6: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case 7: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case 8: return DXGI_FORMAT_B8G8R8X8_UNORM;
        case 9: return DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
        case 10: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case 11: return DXGI_FORMAT_D16_UNORM;
        case 12: return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case 13: return DXGI_FORMAT_D32_FLOAT;
        case 14: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        case 25: return DXGI_FORMAT_R11G11B10_FLOAT;
        default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}
static DXGI_FORMAT TypelessFormat(int f) {
    switch (f) {
        case 4: case 5: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case 6: case 7: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case 8: case 9: return DXGI_FORMAT_B8G8R8X8_TYPELESS;
        case 10: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case 11: return DXGI_FORMAT_R16_TYPELESS;
        case 12: return DXGI_FORMAT_R24G8_TYPELESS;
        case 13: return DXGI_FORMAT_R32_TYPELESS;
        case 14: return DXGI_FORMAT_R32G8X24_TYPELESS;
        default: return TypedFormat(f);
    }
}
static int IsDepth(int f) { return f >= 11 && f <= 14; }

static int EnsureDevice(IUnknown* d3d) {
    if (g_dev) return 1;
    if (!d3d || FAILED(IUnknown_QueryInterface(d3d, &IID_ID3D11Device, (void**)&g_dev))) return 0;
    ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
    ID3D11DeviceContext_QueryInterface(g_ctx, &IID_ID3D11DeviceContext1, (void**)&g_ctx1);
    Log("D3D11 device %p ctx %p ctx1 %p", g_dev, g_ctx, g_ctx1);
    return 1;
}

static const char* kBlitHlsl =
    "cbuffer C : register(b0) { float4 rect; };\n"
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint id : SV_VertexID) { V o; float2 c = float2((id << 1) & 2, id & 2);\n"
    "  o.p = float4(c * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "  o.uv = rect.xy + c * (rect.zw - rect.xy); return o; }\n"
    "float4 ps(V i) : SV_Target { return float4(t.Sample(s, i.uv).rgb, 1); }\n";

typedef HRESULT(WINAPI* PFN_Compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                     LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

static int InitBlit(void) {
    if (g_blitState) return 1;
    if (g_blitBroken || !g_ctx1) return 0;
    g_blitBroken = 1;  // until proven otherwise
    ID3D11Device1* dev1 = NULL;
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D11Device1, (void**)&dev1))) return 0;
    D3D_FEATURE_LEVEL fl = ID3D11Device_GetFeatureLevel(g_dev), chosen;
    HRESULT hr = ID3D11Device1_CreateDeviceContextState(dev1, 0, &fl, 1, D3D11_SDK_VERSION,
                                                        &IID_ID3D11Device, &chosen, &g_blitState);
    if (FAILED(hr))
        hr = ID3D11Device1_CreateDeviceContextState(dev1, D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED,
                                                    &fl, 1, D3D11_SDK_VERSION, &IID_ID3D11Device, &chosen,
                                                    &g_blitState);
    ID3D11Device1_Release(dev1);
    if (FAILED(hr)) { Log("CreateDeviceContextState failed %08x", hr); return 0; }

    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    PFN_Compile compile = dc ? (PFN_Compile)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!compile) { Log("no d3dcompiler_47"); return 0; }
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    size_t n = strlen(kBlitHlsl);
    if (FAILED(compile(kBlitHlsl, n, "blit", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &err)) ||
        FAILED(compile(kBlitHlsl, n, "blit", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &err))) {
        Log("shader compile failed: %s", err ? (char*)ID3D10Blob_GetBufferPointer(err) : "?");
        return 0;
    }
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_vs);
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_ps);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    D3D11_SAMPLER_DESC sd = {0};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(g_dev, &sd, &g_samp);
    D3D11_RASTERIZER_DESC rd = {0};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_rast);
    D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb);
    bd.ByteWidth = 32;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_mcb);
    if (!g_vs || !g_ps || !g_samp || !g_rast || !g_cb) { Log("blit resource creation failed"); return 0; }
    g_blitBroken = 0;
    Log("blit ready");
    return 1;
}

static void BlitTo(ID3D11RenderTargetView* rtv, int tw, int th, Chain* c, const ovrRecti* vp) {
    if (!rtv || !c || !InitBlit()) return;
    int idx = c->committed;
    if (idx < 0 || idx >= c->length || c->desc.SampleCount > 1) return;
    if (!c->srv[idx]) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0};
        sv.Format = TypedFormat(c->desc.Format);
        if (c->desc.ArraySize > 1) {
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            sv.Texture2DArray.MipLevels = 1;
            sv.Texture2DArray.ArraySize = 1;
        } else {
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
        }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource*)c->tex[idx], &sv, &c->srv[idx]))) {
            Log("eye SRV failed (fmt %d)", c->desc.Format);
            return;
        }
    }
    float W = (float)c->desc.Width, H = (float)c->desc.Height;
    float rect[4] = {vp->Pos.x / W, vp->Pos.y / H, (vp->Pos.x + vp->Size.w) / W, (vp->Pos.y + vp->Size.h) / H};
    ID3DDeviceContextState* prev = NULL;
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_blitState, &prev);
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource*)g_cb, 0, NULL, rect, 0, 0);
    D3D11_VIEWPORT v = {0, 0, (float)tw, (float)th, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &c->srv[idx]);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView* nullsrv = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &nullsrv);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, prev, NULL);
    if (prev) ID3DDeviceContextState_Release(prev);
}

static void BlitToMirror(Chain* c, const ovrRecti* vp) {
    if (g_mirror && g_mirror->rtv) BlitTo(g_mirror->rtv, g_mirror->desc.Width, g_mirror->desc.Height, c, vp);
}

// The game's window shows its own picture, without anything the mod draws. In fake-headset mode the
// window is all there is to look at, so put the finished left eye into it right before Present.
static Chain* g_winEye;
static ovrRecti g_winVp;
typedef HRESULT(STDMETHODCALLTYPE* PFN_Present)(IDXGISwapChain*, UINT, UINT);
static PFN_Present g_realPresent;

static HRESULT STDMETHODCALLTYPE Hook_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    EnterCriticalSection(&g_lock);
    ID3D11Texture2D* bb = NULL;
    if (g_winEye && !(flags & DXGI_PRESENT_TEST) &&
        SUCCEEDED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void**)&bb))) {
        ID3D11Device* dev = NULL;
        ID3D11Texture2D_GetDevice(bb, &dev);
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc(bb, &td);
        if (dev == g_dev && td.SampleDesc.Count == 1 && td.Width && td.Height) {
            D3D11_RENDER_TARGET_VIEW_DESC rv = {0};
            rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rv.Format = td.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB :
                        td.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : td.Format;
            ID3D11RenderTargetView* rtv = NULL;
            HRESULT hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource*)bb, &rv, &rtv);
            static int once;
            if (!once++) Log("window: %ux%u fmt %d, view %08x", td.Width, td.Height, td.Format, hr);
            if (rtv) {
                ovrRecti r = g_winVp;   // the middle of the eye, in the window's shape
                int h = (int)((float)r.Size.w * td.Height / td.Width);
                if (h <= r.Size.h) { r.Pos.y += (r.Size.h - h) / 2; r.Size.h = h; }
                else { int w = (int)((float)r.Size.h * td.Width / td.Height); r.Pos.x += (r.Size.w - w) / 2; r.Size.w = w; }
                BlitTo(rtv, td.Width, td.Height, g_winEye, &r);
                ID3D11RenderTargetView_Release(rtv);
            }
        }
        if (dev) ID3D11Device_Release(dev);
        ID3D11Texture2D_Release(bb);
    }
    LeaveCriticalSection(&g_lock);
    return g_realPresent(sc, sync, flags);
}

// All swap chains share one vtable: patch Present through a throwaway one.
static void HookPresent(void) {
    static int tried;
    if (tried++) return;
    IDXGIDevice* dd = NULL;
    IDXGIAdapter* ad = NULL;
    IDXGIFactory* f = NULL;
    IDXGISwapChain* sc = NULL;
    HWND w = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 16, 16, NULL, NULL, NULL, NULL);
    DXGI_SWAP_CHAIN_DESC d = {0};
    d.BufferDesc.Width = d.BufferDesc.Height = 16;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 1;
    d.OutputWindow = w;
    d.Windowed = TRUE;
    if (w && SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void**)&dd)) &&
        SUCCEEDED(IDXGIDevice_GetAdapter(dd, &ad)) &&
        SUCCEEDED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void**)&f)) &&
        SUCCEEDED(IDXGIFactory_CreateSwapChain(f, (IUnknown*)g_dev, &d, &sc))) {
        void** slot = (void**)&sc->lpVtbl->Present;
        DWORD old;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
            g_realPresent = (PFN_Present)*slot;
            *slot = (void*)Hook_Present;
            VirtualProtect(slot, sizeof(void*), old, &old);
        }
    }
    Log("window: headset picture %s", g_realPresent ? "on" : "FAILED");
    if (sc) IDXGISwapChain_Release(sc);
    if (f) IDXGIFactory_Release(f);
    if (ad) IDXGIAdapter_Release(ad);
    if (dd) IDXGIDevice_Release(dd);
    if (w) DestroyWindow(w);
}

// "snap <path>": save the left eye of the next submitted frame as a 24-bit BMP
static char g_snapPath[MAX_PATH];
static volatile LONG g_snapPending;

static void SnapEye(Chain* c, const ovrRecti* vp) {
    int w = vp->Size.w, h = vp->Size.h;
    if (w <= 0 || h <= 0) return;
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *rt = NULL, *st = NULL;
    ID3D11RenderTargetView* rtv = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &rt))) return;
    ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource*)rt, NULL, &rtv);
    BlitTo(rtv, w, h, c, vp);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &st);
    if (st) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource*)st, (ID3D11Resource*)rt);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
            FILE* f = fopen(g_snapPath, "wb");
            if (f) {
                int row = (w * 3 + 3) & ~3;
                BITMAPFILEHEADER fh = {0x4D42, (DWORD)(54 + row * h), 0, 0, 54};
                BITMAPINFOHEADER ih = {sizeof(ih), w, h, 1, 24, BI_RGB, (DWORD)(row * h), 0, 0, 0, 0};
                fwrite(&fh, sizeof(fh), 1, f);
                fwrite(&ih, sizeof(ih), 1, f);
                unsigned char* line = (unsigned char*)calloc(row, 1);
                for (int y = h - 1; y >= 0; y--) {
                    const unsigned char* src = (const unsigned char*)m.pData + (size_t)y * m.RowPitch;
                    for (int x = 0; x < w; x++) {
                        line[x * 3 + 0] = src[x * 4 + 2];
                        line[x * 3 + 1] = src[x * 4 + 1];
                        line[x * 3 + 2] = src[x * 4 + 0];
                    }
                    fwrite(line, row, 1, f);
                }
                free(line);
                fclose(f);
                Log("snap saved %s (%dx%d)", g_snapPath, w, h);
            }
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource*)st, 0);
        }
        ID3D11Texture2D_Release(st);
    }
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(rt);
}


// ---------------------------------------------------------------- 3D markers drawn into the eyes
// Positions are in tracking space (the same space as ovrTrackingState).
typedef struct { float pos[3]; float radius; float color[4]; int flags; } Marker;  // flags 1 = show at screen edge when out of view
static Marker g_markers[16];
static int g_markerCount;
static Marker g_cmdMarkers[8];   // test markers from the command port (kept every frame)
static int g_cmdMarkerCount;
static ID3D11VertexShader* g_mvs;
static ID3D11PixelShader* g_mps;
static ID3D11BlendState* g_mblend;

static const char* kMarkerHlsl =
    "cbuffer M : register(b0) { float4 cr; float4 col; };\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint id : SV_VertexID) { V o; float2 c = float2(id & 1, id >> 1) * 2 - 1;\n"
    "  o.p = float4(cr.xy + c * cr.zw, 0, 1); o.uv = c; return o; }\n"
    "float4 ps(V i) : SV_Target { float d = length(i.uv); if (d > 1) discard;\n"
    "  float a = saturate((1 - d) * 4) * col.a; float core = d < 0.55 ? 1 : 0.6;\n"
    "  return float4(col.rgb * core, a); }\n";

static int InitMarkers(void) {
    if (g_mvs) return 1;
    if (!InitBlit()) return 0;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    PFN_Compile compile = dc ? (PFN_Compile)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!compile) return 0;
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    size_t n = strlen(kMarkerHlsl);
    if (FAILED(compile(kMarkerHlsl, n, "marker", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &err)) ||
        FAILED(compile(kMarkerHlsl, n, "marker", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &err))) {
        Log("marker shader failed: %s", err ? (char*)ID3D10Blob_GetBufferPointer(err) : "?");
        return 0;
    }
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_mvs);
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_mps);
    D3D11_BLEND_DESC bd = {0};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(g_dev, &bd, &g_mblend);
    Log("markers ready");
    return g_mvs && g_mps && g_mblend;
}

static ovrQuatf QuatConj(ovrQuatf q) { ovrQuatf r = {-q.x, -q.y, -q.z, q.w}; return r; }

static void DrawMarkersEye(ID3D11RenderTargetView* rtv, const ovrRecti* vp, const ovrPosef* eye,
                           const ovrFovPort* fov) {
    if (!rtv || g_markerCount == 0 || !InitMarkers()) return;
    ID3DDeviceContextState* prev = NULL;
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_blitState, &prev);
    D3D11_VIEWPORT v = {(float)vp->Pos.x, (float)vp->Pos.y, (float)vp->Size.w, (float)vp->Size.h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    float bf[4] = {0, 0, 0, 0};
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_mblend, bf, 0xffffffff);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_mvs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 1, &g_mcb);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_mps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_mcb);
    ovrQuatf inv = QuatConj(eye->Orientation);
    for (int i = 0; i < g_markerCount; i++) {
        const Marker* m = &g_markers[i];
        float rel[3] = {m->pos[0] - eye->Position.x, m->pos[1] - eye->Position.y, m->pos[2] - eye->Position.z}, vv[3];
        RotateVec(inv, rel, vv);
        float rx = (fov->RightTan + fov->LeftTan) * 0.5f, ry = (fov->UpTan + fov->DownTan) * 0.5f;
        float cb[8];
        int behind = vv[2] > -0.05f;
        if (!behind) {
            float tx = vv[0] / -vv[2], ty = vv[1] / -vv[2], tr = m->radius / -vv[2];
            cb[0] = (2 * tx - (fov->RightTan - fov->LeftTan)) / (fov->RightTan + fov->LeftTan);
            cb[1] = (2 * ty - (fov->UpTan - fov->DownTan)) / (fov->UpTan + fov->DownTan);
            cb[2] = tr / rx;
            cb[3] = tr / ry;
            // never smaller than ~1% of the view, so far-away players stay visible
            float minr = (m->flags & 1) ? 0.022f : 0.012f;
            if (cb[2] < minr) { cb[3] *= minr / cb[2]; cb[2] = minr; }
        }
        int offscreen = behind || cb[0] < -0.95f || cb[0] > 0.95f || cb[1] < -0.95f || cb[1] > 0.95f;
        if (offscreen) {
            if (!(m->flags & 1)) continue;
            // pin to the edge of the view in the player's direction
            float dx = behind ? vv[0] : cb[0], dy = behind ? vv[1] : cb[1];
            float mx = fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy);
            if (mx < 1e-4f) { dx = 0; dy = -1; mx = 1; }
            cb[0] = dx / mx * 0.9f;
            cb[1] = dy / mx * 0.9f;
            cb[2] = 0.03f;
            cb[3] = 0.03f * rx / ry;
        }
        memcpy(cb + 4, m->color, 16);
        ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource*)g_mcb, 0, NULL, cb, 0, 0);
        ID3D11DeviceContext_Draw(g_ctx, 4, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, prev, NULL);
    if (prev) ID3DDeviceContextState_Release(prev);
}

static void DrawMenuEye(ID3D11RenderTargetView* rtv, const ovrRecti* vp, const ovrPosef* eye, const ovrFovPort* fov) {
    if (!Menu_IsOpen() || !rtv || !InitMarkers()) return;
    ID3DDeviceContextState* prev = NULL;
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_blitState, &prev);
    D3D11_VIEWPORT v = {(float)vp->Pos.x, (float)vp->Pos.y, (float)vp->Size.w, (float)vp->Size.h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    float bf[4] = {0, 0, 0, 0};
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_mblend, bf, 0xffffffff);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    Menu_Draw(g_dev, g_ctx, eye, fov);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, prev, NULL);
    if (prev) ID3DDeviceContextState_Release(prev);
}

// ---------------------------------------------------------------- the other player's body
// A Jack-shaped figure (helmet + dark visor, white plates, dark joints, orange chest light) built
// from ellipsoids every frame and posed from the remote head/hands: torso follows the head's yaw
// around the remote play space's up axis, arms are 2-bone IK from the shoulders to the hands.
// Drawn with its own depth buffer (no self see-through) but over the scene, like the ESP dots.
typedef struct { float p[3], n[3], c[4]; } BV;
#define BODY_MAXV 30000
static BV g_bv[BODY_MAXV], g_bvView[BODY_MAXV];
static int g_bvN;
typedef struct { int valid; float head[3]; ovrQuatf headQ; float hand[2][3]; ovrQuatf handQ[2]; float up[3]; } BodyPose;
static BodyPose g_body;   // viewer tracking space
static ID3D11Buffer *g_bodyVB, *g_bodyCB;
static ID3D11VertexShader* g_bvs;
static ID3D11PixelShader* g_bps;
static ID3D11InputLayout* g_bil;
static ID3D11DepthStencilState* g_bds;
static ID3D11Texture2D* g_bdepth;
static ID3D11DepthStencilView* g_bdsv;
static UINT g_bdw, g_bdh;
static int g_bodyFail;

static const char* kBodyHlsl =
    "cbuffer B : register(b0) { float4 proj; float4 zab; float4 light; };\n"
    "struct VI { float3 p : POSITION; float3 n : NORMAL; float4 c : COLOR; };\n"
    "struct VO { float4 p : SV_Position; float3 n : NORMAL; float4 c : COLOR; float3 v : TEXCOORD0; };\n"
    "VO vs(VI i) { VO o; o.p = float4(proj.x * i.p.x + proj.y * i.p.z, proj.z * i.p.y + proj.w * i.p.z,\n"
    "  zab.x * i.p.z + zab.y, -i.p.z); o.n = i.n; o.c = i.c; o.v = i.p; return o; }\n"
    "float4 ps(VO i) : SV_Target { float3 n = normalize(i.n); float3 v = normalize(-i.v);\n"
    "  if (dot(n, v) < 0) n = -n;\n"
    "  float d = saturate(dot(n, normalize(light.xyz))); float rim = pow(1 - saturate(dot(n, v)), 3);\n"
    "  float3 c = i.c.rgb * (0.38 + 0.62 * d) + rim * 0.3 * float3(0.55, 0.8, 1.0);\n"
    "  if (i.c.a > 1.5) c = i.c.rgb;\n"   // emissive parts (alpha 2)
    "  return float4(c, 0.96); }\n";

static int InitBody(void) {
    if (g_bvs) return 1;
    if (g_bodyFail || !InitBlit() || !InitMarkers()) return 0;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    PFN_Compile compile = dc ? (PFN_Compile)GetProcAddress(dc, "D3DCompile") : NULL;
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    size_t n = strlen(kBodyHlsl);
    if (!compile || FAILED(compile(kBodyHlsl, n, "body", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &err)) ||
        FAILED(compile(kBodyHlsl, n, "body", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &err))) {
        Log("body shader failed: %s", err ? (char*)ID3D10Blob_GetBufferPointer(err) : "?");
        g_bodyFail = 1;
        return 0;
    }
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_bvs);
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_bps);
    D3D11_INPUT_ELEMENT_DESC el[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    ID3D11Device_CreateInputLayout(g_dev, el, 3, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &g_bil);
    D3D11_BUFFER_DESC bd = {sizeof(BV) * BODY_MAXV, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_bodyVB);
    D3D11_BUFFER_DESC cbd = {48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Device_CreateBuffer(g_dev, &cbd, NULL, &g_bodyCB);
    D3D11_DEPTH_STENCIL_DESC dd = {0};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS;
    ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_bds);
    if (!g_bvs || !g_bps || !g_bil || !g_bodyVB || !g_bodyCB || !g_bds) { g_bodyFail = 1; Log("body resources failed"); return 0; }
    Log("body renderer ready");
    return 1;
}

static void V3Add(float* o, const float* a, const float* b, float s) { o[0] = a[0] + b[0] * s; o[1] = a[1] + b[1] * s; o[2] = a[2] + b[2] * s; }
static float V3Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void V3Cross(float* o, const float* a, const float* b) {
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x; o[1] = y; o[2] = z;
}
static float V3Norm(float* a) {
    float l = sqrtf(V3Dot(a, a));
    if (l > 1e-6f) { a[0] /= l; a[1] /= l; a[2] /= l; }
    return l;
}

// ellipsoid: centre c, semi-axes X Y Z (orthogonal vectors with length = radius)
static void Ellipsoid(const float* c, const float* X, const float* Y, const float* Z, const float* col) {
    enum { SL = 14, ST = 9 };
    if (g_bvN + SL * ST * 6 > BODY_MAXV) return;
    float lx = V3Dot(X, X), ly = V3Dot(Y, Y), lz = V3Dot(Z, Z);
    for (int st = 0; st < ST; st++)
        for (int sl = 0; sl < SL; sl++) {
            int idx[6][2] = {{st, sl}, {st + 1, sl}, {st + 1, sl + 1}, {st, sl}, {st + 1, sl + 1}, {st, sl + 1}};
            for (int k = 0; k < 6; k++) {
                float th = 3.14159265f * idx[k][0] / ST, ph = 6.2831853f * idx[k][1] / SL;
                float a = sinf(th) * cosf(ph), b = cosf(th), cc = sinf(th) * sinf(ph);
                BV* v = &g_bv[g_bvN++];
                for (int i = 0; i < 3; i++) {
                    v->p[i] = c[i] + a * X[i] + b * Y[i] + cc * Z[i];
                    v->n[i] = a * X[i] / lx + b * Y[i] / ly + cc * Z[i] / lz;
                }
                memcpy(v->c, col, 16);
            }
        }
}
static void Ball(const float* c, float r, const float* col) {
    float X[3] = {r, 0, 0}, Y[3] = {0, r, 0}, Z[3] = {0, 0, r};
    Ellipsoid(c, X, Y, Z, col);
}
static void Limb(const float* a, const float* b, float r, const float* col) {
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, m[3], Y[3], X[3], Z[3];
    float len = V3Norm(d);
    if (len < 1e-4f) return;
    float ref[3] = {fabsf(d[1]) < 0.9f ? 0.0f : 1.0f, fabsf(d[1]) < 0.9f ? 1.0f : 0.0f, 0};
    V3Cross(X, d, ref); V3Norm(X);
    V3Cross(Z, X, d);
    for (int i = 0; i < 3; i++) { m[i] = (a[i] + b[i]) * 0.5f; Y[i] = d[i] * len * 0.55f; X[i] *= r; Z[i] *= r; }
    Ellipsoid(m, X, Y, Z, col);
}
// 2-bone IK: elbow/knee position for shoulder s, target t, lengths l1 l2, bend hint pole
static void TwoBone(const float* s, const float* t, float l1, float l2, const float* pole, float* mid) {
    float d[3] = {t[0] - s[0], t[1] - s[1], t[2] - s[2]};
    float dist = V3Norm(d);
    if (dist > l1 + l2 - 0.002f) dist = l1 + l2 - 0.002f;
    if (dist < 0.05f) dist = 0.05f;
    float a = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist), h = sqrtf(fmaxf(0, l1 * l1 - a * a));
    float pp[3];
    V3Add(pp, pole, d, -V3Dot(pole, d));
    if (V3Norm(pp) < 1e-4f) { pp[0] = 0; pp[1] = -1; pp[2] = 0; }
    for (int i = 0; i < 3; i++) mid[i] = s[i] + d[i] * a + pp[i] * h;
}

static void BuildBody(void) {
    static const float WHITE[4] = {0.86f, 0.87f, 0.89f, 1}, DARK[4] = {0.11f, 0.12f, 0.14f, 1},
                       GREY[4] = {0.42f, 0.44f, 0.47f, 1}, VISOR[4] = {0.03f, 0.04f, 0.06f, 1},
                       GLOW[4] = {1.0f, 0.55f, 0.12f, 2}, EYES[4] = {0.3f, 0.85f, 1.0f, 2};
    g_bvN = 0;
    if (!g_body.valid) return;
    const BodyPose* b = &g_body;
    float U[3] = {b->up[0], b->up[1], b->up[2]};
    if (V3Norm(U) < 0.5f) { U[0] = 0; U[1] = 1; U[2] = 0; }
    float fz[3] = {0, 0, -1}, F[3], R[3], hR[3], hU[3], hB[3], ex[3] = {1, 0, 0}, ey[3] = {0, 1, 0}, ez[3] = {0, 0, 1};
    RotateVec(b->headQ, fz, F);
    RotateVec(b->headQ, ex, hR);
    RotateVec(b->headQ, ey, hU);
    RotateVec(b->headQ, ez, hB);
    V3Add(F, F, U, -V3Dot(F, U));
    if (V3Norm(F) < 1e-3f) { V3Add(F, hU, U, -V3Dot(hU, U)); F[0] = -F[0]; F[1] = -F[1]; F[2] = -F[2]; V3Norm(F); }
    V3Cross(R, F, U);
    float hc[3], tmp[3], X[3], Y[3], Z[3];
    // head: helmet, dark visor, two eye lights
    V3Add(hc, b->head, hB, 0.06f);
    V3Add(hc, hc, hU, -0.02f);
    for (int i = 0; i < 3; i++) { X[i] = hR[i] * 0.115f; Y[i] = hU[i] * 0.13f; Z[i] = hB[i] * 0.125f; }
    Ellipsoid(hc, X, Y, Z, WHITE);
    V3Add(tmp, hc, hB, -0.075f);
    for (int i = 0; i < 3; i++) { X[i] = hR[i] * 0.088f; Y[i] = hU[i] * 0.062f; Z[i] = hB[i] * 0.06f; }
    Ellipsoid(tmp, X, Y, Z, VISOR);
    for (int s = -1; s <= 1; s += 2) {
        float e[3];
        V3Add(e, tmp, hB, -0.055f);
        V3Add(e, e, hR, 0.035f * s);
        V3Add(e, e, hU, 0.01f);
        Ball(e, 0.012f, EYES);
    }
    // neck, chest, chest light, belly, pelvis
    float N[3], C[3], P[3];
    V3Add(N, hc, U, -0.17f);
    V3Add(tmp, hc, hU, -0.08f);
    Limb(tmp, N, 0.045f, DARK);
    V3Add(C, N, U, -0.16f);
    for (int i = 0; i < 3; i++) { X[i] = R[i] * 0.185f; Y[i] = U[i] * 0.17f; Z[i] = F[i] * 0.12f; }
    Ellipsoid(C, X, Y, Z, WHITE);
    V3Add(tmp, C, F, 0.115f);
    V3Add(tmp, tmp, U, 0.03f);
    Ball(tmp, 0.028f, GLOW);
    V3Add(tmp, N, U, -0.36f);
    for (int i = 0; i < 3; i++) { X[i] = R[i] * 0.13f; Y[i] = U[i] * 0.1f; Z[i] = F[i] * 0.09f; }
    Ellipsoid(tmp, X, Y, Z, DARK);
    V3Add(P, N, U, -0.48f);
    for (int i = 0; i < 3; i++) { X[i] = R[i] * 0.155f; Y[i] = U[i] * 0.08f; Z[i] = F[i] * 0.1f; }
    Ellipsoid(P, X, Y, Z, GREY);
    // arms
    for (int side = 0; side < 2; side++) {
        float sg = side ? 1.0f : -1.0f, S[3], E[3], W[3], hf[3], hr[3], hu[3], pole[3];
        V3Add(S, N, U, -0.06f);
        V3Add(S, S, R, 0.2f * sg);
        Ball(S, 0.075f, WHITE);
        RotateVec(b->handQ[side], fz, hf);
        RotateVec(b->handQ[side], ex, hr);
        RotateVec(b->handQ[side], ey, hu);
        V3Add(W, b->hand[side], hf, -0.07f);
        for (int i = 0; i < 3; i++) pole[i] = -U[i] + R[i] * sg * 0.5f - F[i] * 0.4f;
        TwoBone(S, W, 0.30f, 0.28f, pole, E);
        Limb(S, E, 0.05f, WHITE);
        Ball(E, 0.045f, DARK);
        Limb(E, W, 0.045f, WHITE);
        V3Add(tmp, b->hand[side], hf, 0.02f);
        for (int i = 0; i < 3; i++) { X[i] = hr[i] * 0.045f; Y[i] = hu[i] * 0.028f; Z[i] = hf[i] * 0.08f; }
        Ellipsoid(tmp, X, Y, Z, DARK);
    }
    // legs (relaxed, slightly bent - zero g)
    for (int side = 0; side < 2; side++) {
        float sg = side ? 1.0f : -1.0f, H[3], K[3], A[3];
        V3Add(H, N, U, -0.52f);
        V3Add(H, H, R, 0.09f * sg);
        V3Add(K, H, U, -0.40f);
        V3Add(K, K, F, 0.10f);
        V3Add(K, K, R, 0.02f * sg);
        V3Add(A, K, U, -0.40f);
        V3Add(A, A, F, -0.04f);
        Limb(H, K, 0.065f, WHITE);
        Ball(K, 0.055f, DARK);
        Limb(K, A, 0.055f, WHITE);
        V3Add(tmp, A, F, 0.06f);
        V3Add(tmp, tmp, U, -0.03f);
        for (int i = 0; i < 3; i++) { X[i] = R[i] * 0.05f; Y[i] = U[i] * 0.04f; Z[i] = F[i] * 0.11f; }
        Ellipsoid(tmp, X, Y, Z, DARK);
    }
}

static int g_botsShown;
static int g_beamAt = -1;      // the other player's cutter beam: first vertex in g_bv, -1 = off
static void DrawBodyEye(ID3D11RenderTargetView* rtv, const ovrRecti* vp, const ovrPosef* eye, const ovrFovPort* fov) {
    if (!rtv || ((!g_body.valid || g_bvN == 0) && !g_botsShown) || !InitBody()) return;
    // depth buffer matching the eye texture
    ID3D11Resource* res = NULL;
    ID3D11RenderTargetView_GetResource(rtv, &res);
    if (!res) return;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res, &td);
    ID3D11Resource_Release(res);
    if (!g_bdsv || td.Width != g_bdw || td.Height != g_bdh) {
        if (g_bdsv) ID3D11DepthStencilView_Release(g_bdsv);
        if (g_bdepth) ID3D11Texture2D_Release(g_bdepth);
        g_bdsv = NULL;
        D3D11_TEXTURE2D_DESC dd = {td.Width, td.Height, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_DEPTH_STENCIL, 0, 0};
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &dd, NULL, &g_bdepth)) ||
            FAILED(ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource*)g_bdepth, NULL, &g_bdsv)))
            return;
        g_bdw = td.Width;
        g_bdh = td.Height;
    }
    int jack = Jack_Ready(g_dev);   // the game's own model; the drawn figure stands in until it is loaded
    // vertices into eye space
    ovrQuatf inv = QuatConj(eye->Orientation);
    for (int i = 0; i < g_bvN; i++) {
        float rel[3] = {g_bv[i].p[0] - eye->Position.x, g_bv[i].p[1] - eye->Position.y, g_bv[i].p[2] - eye->Position.z};
        RotateVec(inv, rel, g_bvView[i].p);
        RotateVec(inv, g_bv[i].n, g_bvView[i].n);
        memcpy(g_bvView[i].c, g_bv[i].c, 16);
    }
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource*)g_bodyVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, g_bvView, sizeof(BV) * g_bvN);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource*)g_bodyVB, 0);
    float L = fov->LeftTan, Rt = fov->RightTan, Up = fov->UpTan, Dn = fov->DownTan, n = 0.03f, f = 500.0f;
    float cb[12] = {2 / (Rt + L), (Rt - L) / (Rt + L), 2 / (Up + Dn), (Up - Dn) / (Up + Dn),
                    f / (n - f), n * f / (n - f), 0, 0, 0.35f, 0.6f, 1.0f, 0};
    ID3DDeviceContextState* prev = NULL;
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_blitState, &prev);
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource*)g_bodyCB, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_ClearDepthStencilView(g_ctx, g_bdsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    D3D11_VIEWPORT v = {(float)vp->Pos.x, (float)vp->Pos.y, (float)vp->Size.w, (float)vp->Size.h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, g_bdsv);
    float bf[4] = {0, 0, 0, 0};
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_mblend, bf, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_bds, 0);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    int first = !g_body.valid ? -1 : jack ? g_beamAt : 0;
    if (jack) {
        float eq[4] = {eye->Orientation.x, eye->Orientation.y, eye->Orientation.z, eye->Orientation.w};
        float ep[3] = {eye->Position.x, eye->Position.y, eye->Position.z};
        Jack_Draw(g_ctx, ep, eq, cb, n, f);
    }
    if (first >= 0 && first < g_bvN) {
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_bil);
    UINT stride = sizeof(BV), off = 0;
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_bodyVB, &stride, &off);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_bvs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 1, &g_bodyCB);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_bps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_bodyCB);
    ID3D11DeviceContext_Draw(g_ctx, g_bvN - first, first);
    }
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, prev, NULL);
    if (prev) ID3DDeviceContextState_Release(prev);
}

static ID3D11RenderTargetView* ChainRtv(Chain* c, int idx) {
    if (!c || idx < 0 || idx >= c->length || c->desc.SampleCount > 1 || IsDepth(c->desc.Format)) return NULL;
    if (!c->rtv[idx]) {
        D3D11_RENDER_TARGET_VIEW_DESC rv = {0};
        rv.Format = TypedFormat(c->desc.Format);
        if (c->desc.ArraySize > 1) {
            rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rv.Texture2DArray.ArraySize = 1;
        } else {
            rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        }
        if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource*)c->tex[idx], &rv, &c->rtv[idx])))
            return NULL;
    }
    return c->rtv[idx];
}


// ---------------------------------------------------------------- player world pose (multiplayer)
// The player's room/play-space transform lives in the engine's single CCameraNode:
//   node+0x70 -> owner, owner+0x28 -> transform array, node+0x78 (u16) = index,
//   entry = array + index*0x30: quaternion (x,y,z,w) at +0x00, position at +0x10.
// The engine uses +Z forward, so an OVR pose maps to engine space as (-x, y, -z).
// world = rotate(roomQ, engine(p)) + roomPos.   (verified against the head collision hull)
unsigned long long Mp_LevelFingerprint(void);
long MpEvents_Forwarded(void);
long MpEvents_Applied(void);
#define LE_TIMESTAMP 1585948146u      // loneecho.exe build these offsets belong to
#define RVA_CCameraNode_vtbl 0xbad260
static volatile uintptr_t g_camNode;
static int g_exeOk = -1;

static int ReadSafe(void* dst, uintptr_t src, size_t n) {
    __try { memcpy(dst, (const void*)src, n); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int ExeMatches(void) {
    if (g_exeOk >= 0) return g_exeOk;
    BYTE* b = (BYTE*)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
    g_exeOk = nt->FileHeader.TimeDateStamp == LE_TIMESTAMP;
    if (!g_exeOk) Log("mp: unknown loneecho.exe build (timestamp %u) - world positions disabled", nt->FileHeader.TimeDateStamp);
    return g_exeOk;
}

static int ReadRoom(ovrQuatf* q, float pos[3]);
static int ValidCamNode(uintptr_t node) {
    uintptr_t keep = g_camNode;
    ovrQuatf q;
    float p[3];
    g_camNode = node;
    int ok = ReadRoom(&q, p);
    g_camNode = keep;
    return ok;
}

static uintptr_t ScanForCamNode(void) {
    uintptr_t vt = (uintptr_t)GetModuleHandleA(NULL) + RVA_CCameraNode_vtbl;
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t a = 0x10000;
    while (a < 0x7FFFFFFF0000ull && VirtualQuery((void*)a, &mbi, sizeof(mbi))) {
        uintptr_t next = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD)) {
            __try {
                const uintptr_t* q = (const uintptr_t*)mbi.BaseAddress;
                size_t n = mbi.RegionSize / 8;
                for (size_t i = 0; i < n; i++)
                    if (q[i] == vt && ValidCamNode((uintptr_t)&q[i])) return (uintptr_t)&q[i];
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        a = next;
    }
    return 0;
}

static int ReadRoom(ovrQuatf* q, float pos[3]) {
    uintptr_t node = g_camNode, vt = 0, owner = 0, arr = 0;
    unsigned short idx = 0;
    float e[7];
    if (!node || !ReadSafe(&vt, node, 8) || vt != (uintptr_t)GetModuleHandleA(NULL) + RVA_CCameraNode_vtbl) return 0;
    if (!ReadSafe(&owner, node + 0x70, 8) || !ReadSafe(&idx, node + 0x78, 2) || !owner || (owner & 7)) return 0;
    if (!ReadSafe(&arr, owner + 0x28, 8) || !arr || (arr & 15)) return 0;
    if (!ReadSafe(e, arr + (uintptr_t)idx * 0x30, 16) || !ReadSafe(e + 4, arr + (uintptr_t)idx * 0x30 + 0x10, 12)) return 0;
    float n = e[0] * e[0] + e[1] * e[1] + e[2] * e[2] + e[3] * e[3];
    if (n < 0.98f || n > 1.02f) return 0;
    q->x = e[0]; q->y = e[1]; q->z = e[2]; q->w = e[3];
    pos[0] = e[4]; pos[1] = e[5]; pos[2] = e[6];
    return 1;
}

static DWORD WINAPI CamNodeThread(LPVOID arg) {
    (void)arg;
    for (;;) {
        ovrQuatf q;
        float p[3];
        if (!ReadRoom(&q, p)) {
            uintptr_t n = ScanForCamNode();
            if (n != g_camNode) Log("mp: camera node %s %p", n ? "found at" : "not found", (void*)n);
            g_camNode = n;
        }
        Sleep(g_camNode ? 1000 : 3000);
    }
}

static ovrQuatf QuatMul(ovrQuatf a, ovrQuatf b) {
    ovrQuatf r;
    r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    r.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    r.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    r.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return r;
}

static void OvrToWorld(const ovrPosef* p, ovrQuatf rq, const float rp[3], MpTransform* out) {
    float e[3] = {-p->Position.x, p->Position.y, -p->Position.z}, w[3];
    RotateVec(rq, e, w);
    out->pos[0] = w[0] + rp[0]; out->pos[1] = w[1] + rp[1]; out->pos[2] = w[2] + rp[2];
    ovrQuatf eq = {-p->Orientation.x, p->Orientation.y, -p->Orientation.z, p->Orientation.w};
    ovrQuatf wq = QuatMul(rq, eq);
    out->rot[0] = wq.x; out->rot[1] = wq.y; out->rot[2] = wq.z; out->rot[3] = wq.w;
}

static void WorldToOvr(const float w[3], ovrQuatf rq, const float rp[3], float out[3]) {
    float d[3] = {w[0] - rp[0], w[1] - rp[1], w[2] - rp[2]}, e[3];
    RotateVec(QuatConj(rq), d, e);
    out[0] = -e[0]; out[1] = e[1]; out[2] = -e[2];
}


// ---------------------------------------------------------------- object sync
// Both games load the same save the same way, so transform index N is the same object in
// both. The host sends every transform that changes (doors, robots, props...), skipping
// anything attached to a player; the client keeps applying the host's values.
static int GetArrays(uintptr_t* localArr, uintptr_t* worldArr, unsigned short* camIdx) {
    uintptr_t node = g_camNode, owner = 0;
    if (!node || !ReadSafe(&owner, node + 0x70, 8) || !owner) return 0;
    if (!ReadSafe(camIdx, node + 0x78, 2)) return 0;
    if (!ReadSafe(localArr, owner + 0x28, 8) || !ReadSafe(worldArr, owner + 0x48, 8)) return 0;
    return *localArr && *worldArr;
}

static float Dist2(const float* a, const float* b) {
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}
static int NearPlayer(const float* w, const MpPose* p) {
    if (!p || !p->valid) return 0;
    if (Dist2(w, p->head.pos) < 0.9f * 0.9f) return 1;
    return Dist2(w, p->hands[0].pos) < 0.35f * 0.35f || Dist2(w, p->hands[1].pos) < 0.35f * 0.35f;
}

// Which transforms are this game's own player (body, hands, fingers)? Learned at runtime:
// when the play space or the head moves, every part attached to the body moves by the same
// world offset - those are marked for good. Something that only follows a hand is being held
// (a handle, a tool): it counts as ours only while it keeps following, so a pod handle or a
// lever syncs again a second after it is let go. A tick where a huge number of transforms move
// together is a level shift, not the player, and teaches nothing. Everything resets when the
// set of loaded levels changes.
static unsigned char* g_isPlayer;
static float* g_heldUntil;
static float* g_prevW;
static float g_prevRef[4][3];
static int g_learnPrimed, g_playerCount;
static double g_learnPauseUntil;
static unsigned long long g_learnLevel;
static void ResetSyncState(void);

static int IsOwnPart(int i, double now) {
    if (Hands_Mine(Names_Actor(i))) return 0;      // held things are not part of the body
    return g_isPlayer && (g_isPlayer[i] || g_heldUntil[i] > now && Names_Global(i));
}

static void LearnPlayerParts(const float* W, const float roomPos[3], const MpPose* local,
                             const unsigned char* skip) {
    if (!g_isPlayer) {
        g_isPlayer = (unsigned char*)calloc(MP_MAX_OBJECTS, 1);
        g_heldUntil = (float*)calloc(MP_MAX_OBJECTS, sizeof(float));
        g_prevW = (float*)calloc(MP_MAX_OBJECTS * 3, sizeof(float));
    }
    double now = Now();
    if (local->level != g_learnLevel) {  // different world: forget everything learned
        g_learnLevel = local->level;
        memset(g_isPlayer, 0, MP_MAX_OBJECTS);
        memset(g_heldUntil, 0, MP_MAX_OBJECTS * sizeof(float));
        g_playerCount = 0;
        g_learnPrimed = 0;
        g_learnPauseUntil = now + 3.0;
        ResetSyncState();
    }
    float ref[4][3], d[4][3], dl[4];
    int body[4], nref = 0;
    memcpy(ref[0], roomPos, 12);
    memcpy(ref[1], local->head.pos, 12);
    memcpy(ref[2], local->hands[0].pos, 12);
    memcpy(ref[3], local->hands[1].pos, 12);
    for (int r = 0; r < 4; r++) {
        float l = sqrtf(Dist2(ref[r], g_prevRef[r]));
        if (g_learnPrimed && l > 0.03f && l < 5.0f && now >= g_learnPauseUntil) {
            for (int k = 0; k < 3; k++) d[nref][k] = ref[r][k] - g_prevRef[r][k];
            dl[nref] = l;
            body[nref] = r < 2;
            nref++;
        }
    }
    memcpy(g_prevRef, ref, sizeof(ref));
    if (nref) {  // a level shift moves thousands of transforms at once; the player is ~200
        int moved = 0;
        for (int i = 0; i < MP_MAX_OBJECTS && moved <= 1500; i++)
            if (Dist2(W + i * 12 + 9, g_prevW + i * 3) > 0.02f * 0.02f) moved++;
        if (moved > 1500) nref = 0;
    }
    for (int i = 0; i < MP_MAX_OBJECTS; i++) {
        const float* w = W + i * 12 + 9;
        float* pw = g_prevW + i * 3;
        if (nref && !g_isPlayer[i] && !(skip && skip[i]) && !Hands_Mine(Names_Actor(i)) && Dist2(w, local->head.pos) < 2.5f * 2.5f) {
            float e[3] = {w[0] - pw[0], w[1] - pw[1], w[2] - pw[2]};
            float el = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            if (el > 0.02f)
                for (int r = 0; r < nref; r++) {
                    float x = e[0] - d[r][0], y = e[1] - d[r][1], z = e[2] - d[r][2];
                    if (sqrtf(x * x + y * y + z * z) < 0.1f * dl[r] + 0.01f) {
                        if (body[r]) {
                            g_isPlayer[i] = 1;
                            g_playerCount++;
                        } else {
                            g_heldUntil[i] = (float)(now + 1.0);
                        }
                        break;
                    }
                }
        }
        memcpy(pw, w, 12);
    }
    g_learnPrimed = 1;
}

static float* g_prevLocal;
static unsigned char* g_everChanged;
static MpObj* g_objBuf;
static double g_nextObjTick, g_nextKeyframe;
static int g_objPrimed;
static long long g_objSentTotal;

static unsigned char* g_overridden;
// After a level change indices are reassigned: start change tracking from scratch.
static void ResetSyncState(void) {
    g_objPrimed = 0;
    if (g_everChanged) memset(g_everChanged, 0, MP_MAX_OBJECTS);
    if (g_overridden) memset(g_overridden, 0, MP_MAX_OBJECTS);
}

// Both games must have the same world loaded for indices to mean the same objects. Once a
// second the host samples 32 transforms that have never moved; the client compares them with
// its own and pauses object sync if they disagree (different level, different save, ...).
#define PROBES 32
static unsigned g_probeCursor;
static void SendProbes(const float* L, unsigned short cam) {
    MpObj pr[PROBES];
    int n = 0;
    __try {
        for (int k = 0; k < MP_MAX_OBJECTS && n < PROBES; k++) {
            unsigned i = (g_probeCursor += 7919) % MP_MAX_OBJECTS;
            const float* e = L + i * 12;
            if (i == cam || !Names_Id(i) || g_everChanged[i] || IsOwnPart(i, 0)) continue;
            float m = fabsf(e[4]) + fabsf(e[5]) + fabsf(e[6]);
            if (!(m > 0.01f && m < 1e5f)) continue;  // unused slots are zero in every level
            pr[n].idx = (unsigned short)i;
            memcpy(pr[n].q, e, 16);
            memcpy(pr[n].p, e + 4, 12);
            n++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    static int logged;
    if (!logged++) Log("mp: sending world samples (%d per second)", n);
    if (n) Mp_SendProbes(pr, n);
}

static int g_layoutOk = -1, g_layoutN, g_layoutMatch;
static double g_layoutAge;
static int CheckLayout(const float* L) {
    MpObj pr[PROBES];
    double age;
    int n = Mp_GetProbes(pr, PROBES, &age), match = 0;
    int ok;
    if (n < 8 || age > 3.0) {
        ok = 0;
    } else {
        for (int i = 0; i < n; i++) {
            const float* e = L + pr[i].idx * 12;
            float d = 0;
            for (int k = 0; k < 4; k++) d += fabsf(e[k] - pr[i].q[k]);
            for (int k = 0; k < 3; k++) d += fabsf(e[4 + k] - pr[i].p[k]);
            if (d < 1e-3f) match++;
        }
        ok = match * 10 >= n * 8;
    }
    g_layoutN = n; g_layoutMatch = match; g_layoutAge = age;
    if (ok != g_layoutOk) {
        if (ok) Log("mp: world matches the host (%d/%d static samples) - object sync on", match, n);
        else if (n < 8 || age > 3.0) Log("mp: no world samples from the host - object sync paused");
        else Log("mp: world differs from the host (%d/%d static samples match) - object sync paused", match, n);
        g_layoutOk = ok;
    }
    return ok;
}

static int g_objCopyN;
static void CopyObj(const MpObj* o, void* ctx) {
    (void)ctx;
    if (g_objCopyN < MP_MAX_OBJECTS) g_objBuf[g_objCopyN++] = *o;
}
static int g_levelOk = -1;

// What this player is holding (mp_hands.c knows from the game itself), and where it goes for a moment after it was let
// go. The client sends all parts of it to the host and does not take the host's values for them.
typedef struct { double until; } Carry;
static Carry* g_carry;
static void SendCarried(const float* L, unsigned short cam, double t) {
    static MpObj out[256];
    static int idx[256];
    static double next;
    if (!g_carry) g_carry = (Carry*)calloc(MP_MAX_OBJECTS, sizeof(Carry));
    if (!g_carry) return;
    unsigned act[8];
    int na = Hands_List(act, 8), n = 0;
    int send = t >= next;
    if (send) next = t + 0.05;
    for (int a = 0; a < na; a++)
        for (int k = 0, m = Names_OfActor(act[a], idx, 256); k < m; k++) {
            int i = idx[k];
            if (i == cam) continue;
            g_carry[i].until = t + 0.25;
            if (!send || n >= 256 || !Names_Id(i)) continue;
            const float* e = L + i * 12;
            out[n].idx = (unsigned short)i;
            memcpy(out[n].q, e, 16);
            memcpy(out[n].p, e + 4, 12);
            n++;
        }
    if (n) Mp_SendObjects(out, n);
}

// Host: every 0.1 s send the transforms that changed, plus (once a second) every transform
// that has ever changed, so a late or lossy client still converges.
static void ObjSyncHost(const MpPose* local) {
    double t = Now();
    if (t < g_nextObjTick) return;
    g_nextObjTick = t + 0.1;
    uintptr_t la, wa;
    unsigned short cam;
    if (!GetArrays(&la, &wa, &cam)) return;
    if (!g_prevLocal) {
        g_prevLocal = (float*)calloc(MP_MAX_OBJECTS * 7, sizeof(float));
        g_everChanged = (unsigned char*)calloc(MP_MAX_OBJECTS, 1);
        g_objBuf = (MpObj*)calloc(MP_MAX_OBJECTS, sizeof(MpObj));
    }
    int key = t >= g_nextKeyframe;
    if (key) g_nextKeyframe = t + 1.0;
    int n = 0;
    __try {
        float* L = (float*)la;
        const float* W = (const float*)wa;
        LearnPlayerParts(W, L + cam * 12 + 4, local, NULL);
        int learned = g_playerCount >= 4;
        // what the client is carrying: apply it here, and remember it so it is not echoed back
        g_objCopyN = 0;
        if (g_levelOk == 1) Mp_ForEachObject(0.5, CopyObj, NULL);
        for (int j = 0; j < g_objCopyN; j++) {
            const MpObj* o = &g_objBuf[j];
            if (o->idx == cam || Hands_Mine(Names_Actor(o->idx)) || IsOwnPart(o->idx, t)) continue;
            float* e = L + o->idx * 12;
            float* pv = g_prevLocal + o->idx * 7;
            memcpy(e, o->q, 16);
            memcpy(e + 4, o->p, 12);
            memcpy(pv, o->q, 16);
            memcpy(pv + 4, o->p, 12);
            g_everChanged[o->idx] = 1;
        }
        for (int i = 0; i < MP_MAX_OBJECTS; i++) {
            const float* e = L + i * 12;
            float v[7] = {e[0], e[1], e[2], e[3], e[4], e[5], e[6]};
            float* pv = g_prevLocal + i * 7;
            int ch = 0;
            for (int k = 0; k < 7; k++)
                if (fabsf(v[k] - pv[k]) > 1e-4f) ch = 1;
            memcpy(pv, v, sizeof(v));
            if (!g_objPrimed || !ch && !(key && g_everChanged[i])) continue;
            if (i == cam || !Names_Id(i) || IsOwnPart(i, t)) continue;
            if (ch) g_everChanged[i] = 1;
            // until the player's own parts are known, hold back anything right next to us
            if (!learned && Names_Global(i) && NearPlayer(W + i * 12 + 9, local)) continue;
            g_objBuf[n].idx = (unsigned short)i;
            memcpy(g_objBuf[n].q, v, 16);
            memcpy(g_objBuf[n].p, v + 4, 12);
            n++;
        }
        // and slowly everything else (all of it in ~15 s): loose things may drift away in the client's game only
        static unsigned roll;
        for (int k = 0, sent = 0; k < MP_MAX_OBJECTS && sent < 24 && n < MP_MAX_OBJECTS; k++) {
            unsigned i = roll = (roll + 1) % MP_MAX_OBJECTS;
            if (i == cam || g_everChanged[i] || !Names_Id(i) || IsOwnPart(i, t) || !learned && Names_Global(i)) continue;
            g_objBuf[n].idx = (unsigned short)i;
            memcpy(g_objBuf[n].q, L + i * 12, 16);
            memcpy(g_objBuf[n].p, L + i * 12 + 4, 12);
            n++;
            sent++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_objPrimed = 1;
    if (n) Mp_SendObjects(g_objBuf, n);
    g_objSentTotal += n;
    if (key) SendProbes((const float*)la, cam);
}

static long long g_objApplied;
static double g_nextLearnTick;
// Client: apply the host's values every frame, except to our own player parts and what we carry.
static int LevelsMatch(const MpPose* local, const MpPose* remote) {
    // never in the main menu: one player's clicks must not press the other's buttons
    int ok = remote && local->level && (local->level == remote->level || MpStory_SameArea()) && local->level != MENU_FINGERPRINT;
    if (ok != g_levelOk) {
        Log("mp: levels %s the other player's (ours %016llX, theirs %016llX)%s", ok ? "match" : "differ from",
            local->level, remote ? remote->level : 0ull, ok ? "" : " - sync paused");
        g_levelOk = ok;
    }
    return ok;
}

static void ObjSyncClient(const MpPose* local, const MpPose* remote) {
    uintptr_t la, wa;
    unsigned short cam;
    if (!GetArrays(&la, &wa, &cam)) return;
    if (!g_objBuf) g_objBuf = (MpObj*)calloc(MP_MAX_OBJECTS, sizeof(MpObj));
    if (!g_overridden) g_overridden = (unsigned char*)calloc(MP_MAX_OBJECTS, 1);
    g_objCopyN = 0;
    Mp_ForEachObject(3.0, CopyObj, NULL);
    __try {
        float* L = (float*)la;
        const float* W = (const float*)wa;
        double t = Now();
        static int layoutOk;
        if (t >= g_nextLearnTick) {
            g_nextLearnTick = t + 0.1;
            LearnPlayerParts(W, L + cam * 12 + 4, local, g_overridden);
            layoutOk = CheckLayout(L) & LevelsMatch(local, remote);
        }
        if (layoutOk) SendCarried(L, cam, t);
        int applied = 0;
        if (!layoutOk) g_objCopyN = 0;
        for (int i = 0; i < g_objCopyN; i++) {
            const MpObj* o = &g_objBuf[i];
            if (o->idx == cam || IsOwnPart(o->idx, t) || (g_carry && g_carry[o->idx].until > t)) continue;
            g_overridden[o->idx] = 1;
            float* e = L + o->idx * 12;
            memcpy(e, o->q, 16);
            memcpy(e + 4, o->p, 12);
            applied++;
        }
        g_objApplied = applied;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Debug requests from the command port, run on the render thread in MpFrame.
//   tp x y z      move the play space so it sits at world (x,y,z)
//   tprel dx dy dz   move the play space by a world offset
//   where         log the play-space and head world position
//   near r        log every transform within r metres of the head
//   watch r       remember the transforms within r metres; "diff" logs which of them moved since
static volatile LONG g_dbgOp;           // 1 tp, 2 tprel, 3 where, 4 near, 5 watch, 6 diff, 7 parts
static float g_dbgArg[3];
static float* g_watchSnap;
static int* g_watchIdx;
static int g_watchN;

static void DebugOp(const MpPose* local) {
    LONG op = InterlockedExchange(&g_dbgOp, 0);
    if (!op) return;
    uintptr_t la, wa, node = g_camNode;
    unsigned short cam;
    if (!GetArrays(&la, &wa, &cam)) { Log("dbg: no arrays"); return; }
    __try {
        float* L = (float*)la;
        const float* W = (const float*)wa;
        float* room = L + cam * 12 + 4;
        const float* h = local->head.pos;
        if (op == 1 || op == 2) {
            float old[3] = {room[0], room[1], room[2]};
            for (int k = 0; k < 3; k++) room[k] = (op == 1 ? 0 : room[k]) + g_dbgArg[k];
            Log("dbg: room (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)", old[0], old[1], old[2], room[0], room[1], room[2]);
        } else if (op == 3) {
            Log("dbg: room pos (%.3f %.3f %.3f) quat (%.3f %.3f %.3f %.3f) head (%.3f %.3f %.3f) node %p idx %u",
                room[0], room[1], room[2], L[cam * 12], L[cam * 12 + 1], L[cam * 12 + 2], L[cam * 12 + 3],
                h[0], h[1], h[2], (void*)node, cam);
        } else if (op == 4 || op == 5) {
            float r2 = g_dbgArg[0] * g_dbgArg[0];
            if (op == 5) {
                if (!g_watchIdx) {
                    g_watchIdx = (int*)calloc(MP_MAX_OBJECTS, sizeof(int));
                    g_watchSnap = (float*)calloc(MP_MAX_OBJECTS * 7, sizeof(float));
                }
                g_watchN = 0;
            }
            int cnt = 0;
            for (int i = 0; i < MP_MAX_OBJECTS; i++) {
                const float* w = W + i * 12 + 9;
                if (!(Dist2(w, h) < r2)) continue;
                cnt++;
                if (op == 4 && cnt <= 400)
                    Log("dbg: near %5d world (%.2f %.2f %.2f) local (%.2f %.2f %.2f)", i, w[0], w[1], w[2],
                        L[i * 12 + 4], L[i * 12 + 5], L[i * 12 + 6]);
                if (op == 5) {
                    g_watchIdx[g_watchN] = i;
                    memcpy(g_watchSnap + g_watchN * 7, L + i * 12, 28);
                    g_watchN++;
                }
            }
            Log("dbg: %d transforms within %.1f m of head", cnt, g_dbgArg[0]);
        } else if (op == 6) {
            int moved = 0;
            for (int j = 0; j < g_watchN; j++) {
                int i = g_watchIdx[j];
                const float* s = g_watchSnap + j * 7;
                const float* e = L + i * 12;
                float d = 0;
                for (int k = 0; k < 7; k++) d += fabsf(e[k] - s[k]);
                if (d > 1e-3f) {
                    moved++;
                    if (moved <= 200)
                        Log("dbg: moved %5d d=%.3f pos (%.2f %.2f %.2f)->(%.2f %.2f %.2f) world (%.2f %.2f %.2f)", i, d,
                            s[4], s[5], s[6], e[4], e[5], e[6], W[i * 12 + 9], W[i * 12 + 10], W[i * 12 + 11]);
                }
            }
            Log("dbg: %d of %d watched transforms moved", moved, g_watchN);
        } else if (op == 7) {
            char line[600];
            int len = 0, cnt = 0;
            for (int i = 0; i < MP_MAX_OBJECTS && g_isPlayer; i++)
                if (g_isPlayer[i] && len < 560) { len += sprintf(line + len, " %d", i); cnt++; }
            line[len] = 0;
            Log("dbg: %d own player parts:%s", cnt, line);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("dbg: fault");
    }
}

static int g_mpStarted;
static long long g_mpFrames;

// Finger state for the other player's view of our hands, from the controller's triggers and touch sensors.
static float g_curl[2][3];
static void NoteFingers(const ovrInputState* in) {
    for (int i = 0; i < 2; i++) {
        float trig = fmaxf(0, fminf(1, in->IndexTrigger[i])), grip = fmaxf(0, fminf(1, in->HandTrigger[i]));
        int point = in->Touches & (i ? ovrTouch_RIndexPointing : ovrTouch_LIndexPointing);
        int up = in->Touches & (i ? ovrTouch_RThumbUp : ovrTouch_LThumbUp);
        g_curl[i][0] = point ? -0.35f : trig;
        g_curl[i][1] = grip;
        g_curl[i][2] = up ? -0.35f : fmaxf(grip, trig * 0.6f);
    }
}

static void StoryFrame(int haveRemote);
// In big areas every game moves the origin of its world to its own player (levels hang on a root that is shifted, the
// objects' own values stay the same). Positions go over the network without the shift. It is what most objects'
// world position differs from their own value by.
static float g_shift[3];
static int CmpF(const void* a, const void* b) { float x = *(const float*)a, y = *(const float*)b; return (x > y) - (x < y); }
static void FindShift(void) {
    int ids[101];
    static float d[3][101];
    uintptr_t la, wa;
    unsigned short cam;
    int n = Names_Sample(ids, 101), k = 0;
    if (n < 9 || !GetArrays(&la, &wa, &cam)) { g_shift[0] = g_shift[1] = g_shift[2] = 0; return; }
    for (int i = 0; i < n; i++) {
        float l[3], w[3];
        if (!ReadSafe(l, la + ids[i] * 48 + 16, 12) || !ReadSafe(w, wa + ids[i] * 48 + 36, 12)) continue;
        for (int c = 0; c < 3; c++) d[c][k] = w[c] - l[c];
        k++;
    }
    if (k < 9) return;
    float o[3];
    for (int c = 0; c < 3; c++) { qsort(d[c], k, 4, CmpF); o[c] = d[c][k / 2]; if (fabsf(o[c]) < 0.01f) o[c] = 0; }
    if (Dist2(o, g_shift) > 1) Log("mp: the world is shifted by (%.1f %.1f %.1f)", o[0], o[1], o[2]);
    memcpy(g_shift, o, 12);
}
static void ShiftPose(MpPose* p, float by) {
    for (int c = 0; c < 3; c++) { p->head.pos[c] += g_shift[c] * by; p->hands[0].pos[c] += g_shift[c] * by; p->hands[1].pos[c] += g_shift[c] * by; }
}
static void DumpObjects(const char* path);
static float g_theirHead[3];
static double g_theirHeadT = -1e9;
static float g_handAt[2][2][3];   // tests: [ours, theirs][left, right]
void Mp_HandAt(int whose, int hand, float out[3]) { memcpy(out, g_handAt[whose][hand], 12); }
// Called once per submitted frame with the local tracking-space poses.
static void PoseToBody(const MpPose* p, ovrQuatf rq, const float rp[3], BodyPose* b) {
    ovrQuatf irq = QuatConj(rq);
    const MpTransform* t[3] = {&p->head, &p->hands[0], &p->hands[1]};
    float* dst[3] = {b->head, b->hand[0], b->hand[1]};
    ovrQuatf* dq[3] = {&b->headQ, &b->handQ[0], &b->handQ[1]};
    for (int i = 0; i < 3; i++) {
        WorldToOvr(t[i]->pos, rq, rp, dst[i]);
        ovrQuatf wq = {t[i]->rot[0], t[i]->rot[1], t[i]->rot[2], t[i]->rot[3]};
        ovrQuatf eq = QuatMul(irq, wq);
        dq[i]->x = -eq.x; dq[i]->y = eq.y; dq[i]->z = -eq.z; dq[i]->w = eq.w;
    }
    ovrQuatf room = {p->room[0], p->room[1], p->room[2], p->room[3]};
    if (fabsf(room.x) + fabsf(room.y) + fabsf(room.z) + fabsf(room.w) < 0.5f) room = rq;
    float wup[3], eup[3], yup[3] = {0, 1, 0};
    RotateVec(room, yup, wup);
    RotateVec(irq, wup, eup);
    b->up[0] = -eup[0]; b->up[1] = eup[1]; b->up[2] = -eup[2];
}
static void BodyToJack(const BodyPose* b, const MpPose* p, JackPose* j) {
    memcpy(j->headP, b->head, 12);
    memcpy(j->headQ, &b->headQ, 16);
    memcpy(j->handP, b->hand, 24);
    memcpy(j->handQ, b->handQ, 32);
    memcpy(j->up, b->up, 12);
    memcpy(j->curl, p->curl, sizeof(j->curl));
}
static void MpFrame(const ovrPosef* head, const ovrPosef* lhand, const ovrPosef* rhand) {
    if (!Mp_Enabled() || !ExeMatches()) return;
    Menu_Frame(head, lhand, rhand, Mp_LevelFingerprint());
    if (!g_mpStarted) {
        g_mpStarted = 1;
        CreateThread(NULL, 0, CamNodeThread, NULL, 0, NULL);
    }
    ovrQuatf rq;
    float rp[3];
    memcpy(g_markers, g_cmdMarkers, sizeof(Marker) * g_cmdMarkerCount);
    int n = g_cmdMarkerCount;
    g_markerCount = n;
    if (!ReadRoom(&rq, rp)) return;
    MpPose local;
    ZeroMemory(&local, sizeof(local));
    local.valid = 1;
    local.level = Mp_LevelFingerprint();
    local.room[0] = rq.x; local.room[1] = rq.y; local.room[2] = rq.z; local.room[3] = rq.w;
    OvrToWorld(head, rq, rp, &local.head);
    OvrToWorld(lhand, rq, rp, &local.hands[0]);
    OvrToWorld(rhand, rq, rp, &local.hands[1]);
    memcpy(local.curl, g_curl, sizeof(g_curl));
    FindShift();
    MpPose sent = local;
    ShiftPose(&sent, -1);
    Mp_SetLocal(&sent);
    DebugOp(&local);

    MpPose remote;
    double age = 0;
    char name[16];
    int haveRemote = Mp_GetRemote(&remote, &age, name) && age < 2.0;
    if (haveRemote) { ShiftPose(&remote, 1); memcpy(g_theirHead, remote.head.pos, 12); g_theirHeadT = Now(); }
    for (int h = 0; h < 2; h++) { memcpy(g_handAt[0][h], local.hands[h].pos, 12); if (haveRemote) memcpy(g_handAt[1][h], remote.hands[h].pos, 12); }
    if (Mp_IsHost()) {
        LevelsMatch(&local, haveRemote ? &remote : NULL);
        ObjSyncHost(&local);
    } else ObjSyncClient(&local, haveRemote ? &remote : NULL);
    MpAnim_Frame(Mp_IsHost(), haveRemote);
    StoryFrame(haveRemote);
    Hands_Frame(Mp_IsHost(), haveRemote);
    DeskSnap(head, rhand, rq, rp);
    static MpPose bots[MAX_BOTS];
    MpPose theirs = remote;
    ShiftPose(&theirs, -1);
    g_botsShown = Bots_Frame(Mp_IsHost(), &sent, haveRemote ? &theirs : NULL, bots);
    for (int k = 0; k < g_botsShown; k++) {
        ShiftPose(&bots[k], 1);
        BodyPose bp;
        JackPose jp;
        PoseToBody(&bots[k], rq, rp, &bp);
        BodyToJack(&bp, &bots[k], &jp);
        Jack_Start(Log);
        Jack_SetPose(1 + k, &jp, Now());
        if (Bots_Hidden(k)) Jack_Hide(1 + k);          // behind a wall: only its dot
        if (n < 16) {                                 // a green dot: a bot
            static const float green[4] = {0.35f, 1.0f, 0.45f, 0.7f};
            for (int c = 0; c < 3; c++) g_markers[n].pos[c] = bp.head[c] + bp.up[c] * 0.32f;
            g_markers[n].radius = 0.03f;
            g_markers[n].flags = 0;
            memcpy(g_markers[n].color, green, 16);
            n++;
        }
    }
    for (int k = g_botsShown; k < MAX_BOTS; k++) Jack_Hide(1 + k);
    g_body.valid = 0; Jack_Hide(0);
    float earL = 1, earR = 1;   // voice chat: from Jack's place in the story, plain elsewhere
    if (haveRemote && local.level != MENU_FINGERPRINT && remote.level != MENU_FINGERPRINT) {
        PoseToBody(&remote, rq, rp, &g_body);
        g_body.valid = 1;
        float rel[3], right[3], xax[3] = {1, 0, 0};
        rel[0] = g_body.head[0] - head->Position.x; rel[1] = g_body.head[1] - head->Position.y; rel[2] = g_body.head[2] - head->Position.z;
        RotateVec(head->Orientation, xax, right);
        float dist = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
        if (remote.level == local.level && dist > 0.05f) {
            float side = (rel[0] * right[0] + rel[1] * right[1] + rel[2] * right[2]) / dist;
            float vol = dist < 3 ? 1.0f : 3.0f / dist;
            if (vol < 0.35f) vol = 0.35f;   // it is also a radio: never too quiet to understand
            earL = vol * (side > 0 ? 1 - 0.65f * side : 1);
            earR = vol * (side < 0 ? 1 + 0.65f * side : 1);
        }
        BuildBody();
        float bw[2][3], bt[2][3];
        g_beamAt = -1;
        if (Hands_Beam(bw[0], bw[1])) {
            static const float hot[4] = {1.0f, 0.75f, 0.35f, 0.9f};
            WorldToOvr(bw[0], rq, rp, bt[0]);
            WorldToOvr(bw[1], rq, rp, bt[1]);
            g_beamAt = g_bvN;
            Limb(bt[0], bt[1], 0.006f, hot);
            Ball(bt[1], 0.02f, hot);
        }
        Jack_Start(Log);
        JackPose jp;
        BodyToJack(&g_body, &remote, &jp);
        Jack_SetPose(0, &jp, Now());
        // a dot above the head (pinned to the view edge when off-screen) to find them from afar
        static const float col[4] = {0.2f, 0.9f, 1.0f, 0.9f};
        for (int k = 0; k < 3; k++) g_markers[n].pos[k] = g_body.head[k] + g_body.up[k] * 0.32f;
        g_markers[n].radius = 0.045f;
        g_markers[n].flags = 1;
        memcpy(g_markers[n].color, col, 16);
        n++;
    }
    if (DeskPlaying() && n < 16) {
        float f[3] = {0, 0, -1.6f}, o[3];
        RotateVec(head->Orientation, f, o);
        g_markers[n].pos[0] = head->Position.x + o[0]; g_markers[n].pos[1] = head->Position.y + o[1]; g_markers[n].pos[2] = head->Position.z + o[2];
        g_markers[n].radius = 0.006f;
        g_markers[n].flags = 0;
        g_markers[n].color[0] = g_markers[n].color[1] = g_markers[n].color[2] = 1; g_markers[n].color[3] = 0.8f;
        n++;
    }
    g_markerCount = n;
    Mp_SetVoiceGains(earL, earR);
    static int f9;
    DWORD fgPid = 0;
    int down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (down && !f9) {   // F9 = mute / unmute, while the game window is in front
        GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
        if (fgPid == GetCurrentProcessId()) { MpStatus ms; Mp_GetStatus(&ms); Mp_SetMuted(!ms.muted); }
    }
    f9 = down;
    if (g_mpFrames % 300 == 0) { MpStatus ms; Mp_GetStatus(&ms); if (ms.online && ms.mode) Log("mp: online %s code %s rtt %d voice %d muted %d talking %d hearing %d ears %.2f %.2f %s", ms.viaOnline ? "connected" : "-", ms.code, ms.rtt, ms.voice, ms.muted, ms.talking, ms.hearing, earL, earR, ms.onlineError); }
    if (g_mpFrames++ % 300 == 0)
        Log("mp: local head world (%.2f %.2f %.2f) remote %s age %.2fs head (%.2f %.2f %.2f) | objects %s %lld | own parts %d | samples %d/%d age %.1f | events %s %ld/%ld",
            local.head.pos[0], local.head.pos[1], local.head.pos[2], remote.valid ? name : "-",
            remote.valid ? age : -1.0, remote.head.pos[0], remote.head.pos[1], remote.head.pos[2],
            Mp_IsHost() ? "sent total" : "applying", Mp_IsHost() ? g_objSentTotal : g_objApplied, g_playerCount,
            g_layoutMatch, g_layoutN, g_layoutAge > 1e8 ? -1.0 : g_layoutAge,
            "sent/replayed", MpEvents_Forwarded(), MpEvents_Applied());
}

// "marker i x y z r R G B" from the command port (tracking space) for testing
EXPORT void __cdecl FakeHmd_SetMarkers(const float* data, int count) {
    EnterCriticalSection(&g_lock);
    if (count > 16) count = 16;
    memcpy(g_markers, data, sizeof(Marker) * count);
    g_markerCount = count;
    LeaveCriticalSection(&g_lock);
}

// ---------------------------------------------------------------- the fake runtime
#define OVR_FN(ret) EXPORT ret __cdecl

OVR_FN(ovrResult) ovr_Initialize(const void* params) {
    unsigned minor = params ? ((const unsigned*)params)[1] : 0;
    Log("ovr_Initialize (requested minor %u)", minor);
    return ovrSuccess;
}
OVR_FN(void) ovr_Shutdown(void) { Log("ovr_Shutdown"); }
OVR_FN(void) ovr_GetLastErrorInfo(ovrErrorInfo* e) {
    if (e) { e->Result = 0; e->ErrorString[0] = 0; }
}
OVR_FN(const char*) ovr_GetVersionString(void) { return "1.12.0-fakehmd"; }
OVR_FN(int) ovr_TraceMessage(int level, const char* msg) { (void)level; (void)msg; return 0; }
OVR_FN(ovrResult) ovr_IdentifyClient(const char* id) { Log("ovr_IdentifyClient %s", id ? id : ""); return 0; }
OVR_FN(ovrResult) ovr_ReportClientInfo(void* a, void* b, void* c, void* d) { (void)a; (void)b; (void)c; (void)d; return 0; }
OVR_FN(ovrResult) ovr_Lookup(const char* n, void** d) { (void)n; if (d) *d = NULL; return ovrError_Unsupported; }

OVR_FN(ovrHmdDesc) ovr_GetHmdDesc(ovrSession s) {
    ovrHmdDesc d;
    ZeroMemory(&d, sizeof(d));
    if (!s) return d;
    d.Type = ovrHmd_CV1;
    lstrcpyA(d.ProductName, "Oculus Rift CV1");
    lstrcpyA(d.Manufacturer, "Oculus VR");
    d.VendorId = 0x2833;
    d.ProductId = 0x0031;
    lstrcpyA(d.SerialNumber, "FAKEHMD0001");
    d.FirmwareMajor = 1;
    d.AvailableTrackingCaps = d.DefaultTrackingCaps = 0x0010 | 0x0020 | 0x0040;
    for (int e = 0; e < 2; e++) {
        ovrFovPort f = {1.2f, 1.2f, 1.1f, 1.1f};
        d.DefaultEyeFov[e] = f;
        d.MaxEyeFov[e] = f;
    }
    d.Resolution.w = 2160;
    d.Resolution.h = 1200;
    d.DisplayRefreshRate = 90.0f;
    return d;
}
OVR_FN(unsigned int) ovr_GetTrackerCount(ovrSession s) { (void)s; return 1; }
OVR_FN(ovrTrackerDesc) ovr_GetTrackerDesc(ovrSession s, unsigned int i) {
    (void)s; (void)i;
    ovrTrackerDesc d = {1.75f, 1.2f, 0.4f, 2.5f};
    return d;
}
OVR_FN(ovrTrackerPose) ovr_GetTrackerPose(ovrSession s, unsigned int i) {
    (void)s; (void)i;
    ovrTrackerPose p;
    ZeroMemory(&p, sizeof(p));
    p.TrackerFlags = 0x0020 | 0x0004;
    p.Pose.Orientation.w = p.LeveledPose.Orientation.w = 1;
    p.Pose.Position.y = p.LeveledPose.Position.y = 1.5f;
    p.Pose.Position.z = p.LeveledPose.Position.z = -1.5f;
    return p;
}

OVR_FN(ovrResult) ovr_Create(ovrSession* out, ovrGraphicsLuid* luid) {
    Log("ovr_Create -> fake session");
    if (out) *out = g_session;
    if (luid) ZeroMemory(luid, sizeof(*luid));  // zero LUID = default adapter
    return ovrSuccess;
}
OVR_FN(void) ovr_Destroy(ovrSession s) { (void)s; Log("ovr_Destroy"); }

OVR_FN(ovrResult) ovr_GetSessionStatus(ovrSession s, ovrSessionStatus* st) {
    (void)s;
    if (!st) return ovrError_InvalidParameter;
    st->IsVisible = 1;
    st->HmdPresent = 1;
    st->HmdMounted = 1;
    st->DisplayLost = 0;
    st->ShouldQuit = 0;
    st->ShouldRecenter = 0;
    return ovrSuccess;
}

OVR_FN(ovrResult) ovr_SetTrackingOriginType(ovrSession s, int o) { (void)s; Log("origin type %d", o); g_trackingOrigin = o; return 0; }
OVR_FN(int) ovr_GetTrackingOriginType(ovrSession s) { (void)s; return g_trackingOrigin; }
OVR_FN(ovrResult) ovr_RecenterTrackingOrigin(ovrSession s) { (void)s; g_yaw = 0; g_pitch = 0; g_headPos[0] = g_headPos[2] = 0; return 0; }
OVR_FN(ovrResult) ovr_SpecifyTrackingOrigin(ovrSession s, ovrPosef p) { (void)s; (void)p; return 0; }
OVR_FN(void) ovr_ClearShouldRecenterFlag(ovrSession s) { (void)s; }

OVR_FN(ovrTrackingState) ovr_GetTrackingState(ovrSession s, double absTime, ovrBool marker) {
    (void)s; (void)marker;
    ovrTrackingState ts;
    ZeroMemory(&ts, sizeof(ts));
    EnterCriticalSection(&g_lock);
    UpdateInput();
    ovrPosef head, l, r;
    HeadPose(&head);
    HandPose(0, &l);
    HandPose(1, &r);
    LeaveCriticalSection(&g_lock);
    double t = absTime > 0 ? absTime : Now();
    EnterCriticalSection(&g_lock);
    FillPoseState(&ts.HeadPose, &head, t, 0);
    FillPoseState(&ts.HandPoses[0], &l, t, 1);
    FillPoseState(&ts.HandPoses[1], &r, t, 2);
    LeaveCriticalSection(&g_lock);
    ts.StatusFlags = 3;
    ts.HandStatusFlags[0] = ts.HandStatusFlags[1] = 3;
    ts.CalibratedOrigin.Orientation.w = 1;
    return ts;
}
OVR_FN(ovrTrackingState) ovr_GetTrackingStateWithSensorData(ovrSession s, double t, ovrBool m, void* sd) {
    (void)sd;
    return ovr_GetTrackingState(s, t, m);
}
OVR_FN(ovrResult) ovr_GetDevicePoses(ovrSession s, const int* types, int count, double absTime, ovrPoseStatef* out) {
    (void)s;
    if (!types || !out) return ovrError_InvalidParameter;
    EnterCriticalSection(&g_lock);
    UpdateInput();
    for (int i = 0; i < count; i++) {
        ovrPosef p;
        if (types[i] == ovrTrackedDevice_LTouch) HandPose(0, &p);
        else if (types[i] == ovrTrackedDevice_RTouch) HandPose(1, &p);
        else HeadPose(&p);
        FillPoseState(&out[i], &p, absTime > 0 ? absTime : Now(),
                      types[i] == ovrTrackedDevice_LTouch ? 1 : types[i] == ovrTrackedDevice_RTouch ? 2 : 0);
    }
    LeaveCriticalSection(&g_lock);
    return 0;
}

OVR_FN(unsigned int) ovr_GetConnectedControllerTypes(ovrSession s) { (void)s; return ovrControllerType_Touch; }

OVR_FN(ovrResult) ovr_GetInputState(ovrSession s, int type, ovrInputState* in) {
    (void)s;
    if (!in) return ovrError_InvalidParameter;
    ZeroMemory(in, sizeof(*in));
    in->TimeInSeconds = Now();
    in->ControllerType = type & ovrControllerType_Touch;
    if (!(type & ovrControllerType_Touch)) return 0;
    in->Touches = ovrTouch_LThumbRest | ovrTouch_RThumbRest;
    if (GameFocused()) {
        float mu, mv;
        if (Key(VK_LBUTTON) && MousePoint(&mu, &mv)) in->IndexTrigger[1] = 1.0f;
    }
    if (g_desk.on) DeskButtons(in);
    in->Buttons |= g_cmd.buttons;
    for (int i = 0; i < 2; i++) {
        if (g_cmd.trig[i] > in->IndexTrigger[i]) in->IndexTrigger[i] = g_cmd.trig[i];
        if (g_cmd.grip[i] > in->HandTrigger[i]) in->HandTrigger[i] = g_cmd.grip[i];
        if (g_cmd.stick[i][0] != 0 || g_cmd.stick[i][1] != 0) {
            in->Thumbstick[i].x = g_cmd.stick[i][0];
            in->Thumbstick[i].y = g_cmd.stick[i][1];
        }
    }
    if (in->IndexTrigger[0] > 0) in->Touches |= ovrTouch_LIndexTrigger;
    if (in->IndexTrigger[1] > 0) in->Touches |= ovrTouch_RIndexTrigger;
    for (int i = 0; i < 2; i++)
        if (g_cmd.point[i]) {
            in->HandTrigger[i] = 1.0f;
            in->IndexTrigger[i] = 0.0f;
            in->Touches &= ~(unsigned)(i ? ovrTouch_RIndexTrigger : ovrTouch_LIndexTrigger);
            in->Touches |= i ? ovrTouch_RIndexPointing : ovrTouch_LIndexPointing;
        }
    for (int i = 0; i < 2; i++) {
        in->IndexTriggerNoDeadzone[i] = in->IndexTriggerRaw[i] = in->IndexTrigger[i];
        in->HandTriggerNoDeadzone[i] = in->HandTriggerRaw[i] = in->HandTrigger[i];
        in->ThumbstickNoDeadzone[i] = in->ThumbstickRaw[i] = in->Thumbstick[i];
    }
    NoteFingers(in);
    Menu_FilterInput(in);
    return 0;
}
OVR_FN(ovrTouchHapticsDesc) ovr_GetTouchHapticsDesc(ovrSession s, int t) {
    (void)s; (void)t;
    ovrTouchHapticsDesc d = {320, 1, 4, 1, 256, 20};
    return d;
}
static long g_buzzN;
static void Buzz(int t) { if (t & 2) { g_buzzT = Now(); g_buzzN++; } }
OVR_FN(ovrResult) ovr_SetControllerVibration(ovrSession s, int t, float f, float a) { (void)s; (void)f; if (a > 0.01f) Buzz(t); return 0; }
OVR_FN(ovrResult) ovr_SubmitControllerVibration(ovrSession s, int t, const void* b) {      // b: {samples, how many, mode}
    (void)s;
    const unsigned char* d = b ? *(const unsigned char* const*)b : NULL;
    int n = b ? *(const int*)((const char*)b + 8) : 0;
    for (int i = 0; d && i < n && i < 256; i++) if (d[i] > 2) { Buzz(t); break; }
    return 0;
}
OVR_FN(ovrResult) ovr_GetControllerVibrationState(ovrSession s, int t, void* st) {
    (void)s; (void)t;
    if (st) ZeroMemory(st, 8);  // {int RemainingQueueSpace; int SamplesQueued;}
    return 0;
}

// boundary: a 3 m x 3 m play area that is never triggered
OVR_FN(ovrResult) ovr_TestBoundary(ovrSession s, int dev, int type, ovrBoundaryTestResult* r) {
    (void)s; (void)dev; (void)type;
    if (r) { ZeroMemory(r, sizeof(*r)); r->ClosestDistance = 10.0f; r->ClosestPointNormal.y = 1; }
    return 0;
}
OVR_FN(ovrResult) ovr_TestBoundaryPoint(ovrSession s, const ovrVector3f* p, int type, ovrBoundaryTestResult* r) {
    (void)p;
    return ovr_TestBoundary(s, 0, type, r);
}
OVR_FN(ovrResult) ovr_SetBoundaryLookAndFeel(ovrSession s, const void* l) { (void)s; (void)l; return 0; }
OVR_FN(ovrResult) ovr_ResetBoundaryLookAndFeel(ovrSession s) { (void)s; return 0; }
OVR_FN(ovrResult) ovr_GetBoundaryGeometry(ovrSession s, int type, ovrVector3f* pts, int* count) {
    (void)s; (void)type;
    static const ovrVector3f sq[4] = {{-1.5f, 0, -1.5f}, {1.5f, 0, -1.5f}, {1.5f, 0, 1.5f}, {-1.5f, 0, 1.5f}};
    if (pts) memcpy(pts, sq, sizeof(sq));
    if (count) *count = 4;
    return 0;
}
OVR_FN(ovrResult) ovr_GetBoundaryDimensions(ovrSession s, int type, ovrVector3f* d) {
    (void)s; (void)type;
    if (d) { d->x = 3; d->y = 2.5f; d->z = 3; }
    return 0;
}
OVR_FN(ovrResult) ovr_GetBoundaryVisible(ovrSession s, ovrBool* v) { (void)s; if (v) *v = 0; return 0; }
OVR_FN(ovrResult) ovr_RequestBoundaryVisible(ovrSession s, ovrBool v) { (void)s; (void)v; return 0; }

// texture swap chains
OVR_FN(ovrResult) ovr_CreateTextureSwapChainDX(ovrSession s, IUnknown* d3d, const ovrTextureSwapChainDesc* desc,
                                                ovrTextureSwapChain* out) {
    (void)s;
    if (!desc || !out || !EnsureDevice(d3d)) return ovrError_InvalidParameter;
    Chain* c = (Chain*)calloc(1, sizeof(Chain));
    c->desc = *desc;
    c->length = desc->StaticImage ? 1 : 3;
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = desc->Width;
    td.Height = desc->Height;
    td.MipLevels = desc->MipLevels > 0 ? desc->MipLevels : 1;
    td.ArraySize = desc->ArraySize > 0 ? desc->ArraySize : 1;
    td.SampleDesc.Count = desc->SampleCount > 0 ? desc->SampleCount : 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    int depth = IsDepth(desc->Format);
    int typeless = (desc->MiscFlags & ovrTextureMisc_DX_Typeless) != 0;
    td.Format = (typeless || !depth) ? TypelessFormat(desc->Format) : TypedFormat(desc->Format);
    if (!typeless && !depth) td.Format = TypedFormat(desc->Format);
    if (depth) {
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (typeless) td.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    } else {
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (desc->BindFlags & ovrTextureBind_DX_RenderTarget) td.BindFlags |= D3D11_BIND_RENDER_TARGET;
        if (desc->BindFlags & ovrTextureBind_DX_UnorderedAccess) td.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    }
    if (desc->MiscFlags & ovrTextureMisc_AllowGenerateMips) td.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (desc->Type == 2) td.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
    for (int i = 0; i < c->length; i++) {
        HRESULT hr = ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &c->tex[i]);
        if (FAILED(hr)) {
            Log("CreateTexture2D failed %08x (fmt %d -> %d, %dx%d, bind %x misc %x)", hr, desc->Format, td.Format,
                td.Width, td.Height, td.BindFlags, td.MiscFlags);
            for (int j = 0; j < i; j++) ID3D11Texture2D_Release(c->tex[j]);
            free(c);
            return ovrError_InvalidParameter;
        }
    }
    Log("swapchain %p: %dx%d fmt %d arr %d mips %d samples %d misc %x bind %x", c, desc->Width, desc->Height,
        desc->Format, desc->ArraySize, desc->MipLevels, desc->SampleCount, desc->MiscFlags, desc->BindFlags);
    *out = c;
    return 0;
}
OVR_FN(ovrResult) ovr_CreateTextureSwapChainGL(ovrSession s, const void* d, ovrTextureSwapChain* o) { (void)s; (void)d; (void)o; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_GetTextureSwapChainLength(ovrSession s, ovrTextureSwapChain c, int* n) { (void)s; if (!c || !n) return ovrError_InvalidParameter; *n = c->length; return 0; }
OVR_FN(ovrResult) ovr_GetTextureSwapChainCurrentIndex(ovrSession s, ovrTextureSwapChain c, int* i) { (void)s; if (!c || !i) return ovrError_InvalidParameter; *i = c->current; return 0; }
OVR_FN(ovrResult) ovr_GetTextureSwapChainDesc(ovrSession s, ovrTextureSwapChain c, ovrTextureSwapChainDesc* d) { (void)s; if (!c || !d) return ovrError_InvalidParameter; *d = c->desc; return 0; }
OVR_FN(ovrResult) ovr_GetTextureSwapChainBufferDX(ovrSession s, ovrTextureSwapChain c, int index, IID iid, void** out) {
    (void)s;
    if (!c || !out || index < 0 || index >= c->length) return ovrError_InvalidParameter;
    return SUCCEEDED(ID3D11Texture2D_QueryInterface(c->tex[index], &iid, out)) ? 0 : ovrError_InvalidParameter;
}
OVR_FN(ovrResult) ovr_GetTextureSwapChainBufferGL(ovrSession s, ovrTextureSwapChain c, int i, unsigned* o) { (void)s; (void)c; (void)i; (void)o; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_CommitTextureSwapChain(ovrSession s, ovrTextureSwapChain c) {
    (void)s;
    if (!c) return ovrError_InvalidParameter;
    c->committed = c->current;
    c->current = (c->current + 1) % c->length;
    return 0;
}
OVR_FN(void) ovr_DestroyTextureSwapChain(ovrSession s, ovrTextureSwapChain c) {
    (void)s;
    if (!c) return;
    EnterCriticalSection(&g_lock);
    if (g_winEye == c) g_winEye = NULL;
    LeaveCriticalSection(&g_lock);
    for (int i = 0; i < c->length; i++) {
        if (c->srv[i]) ID3D11ShaderResourceView_Release(c->srv[i]);
        if (c->rtv[i]) ID3D11RenderTargetView_Release(c->rtv[i]);
        if (c->tex[i]) ID3D11Texture2D_Release(c->tex[i]);
    }
    free(c);
}

OVR_FN(ovrResult) ovr_CreateMirrorTextureDX(ovrSession s, IUnknown* d3d, const ovrMirrorTextureDesc* desc, ovrMirrorTexture* out) {
    (void)s;
    if (!desc || !out || !EnsureDevice(d3d)) return ovrError_InvalidParameter;
    Mirror* m = (Mirror*)calloc(1, sizeof(Mirror));
    m->desc = *desc;
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = desc->Width;
    td.Height = desc->Height;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.Format = (desc->MiscFlags & ovrTextureMisc_DX_Typeless) ? TypelessFormat(desc->Format) : TypedFormat(desc->Format);
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &m->tex))) { free(m); return ovrError_InvalidParameter; }
    D3D11_RENDER_TARGET_VIEW_DESC rv = {0};
    rv.Format = TypedFormat(desc->Format);
    rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource*)m->tex, &rv, &m->rtv);
    float black[4] = {0, 0, 0, 1};
    if (m->rtv) ID3D11DeviceContext_ClearRenderTargetView(g_ctx, m->rtv, black);
    Log("mirror %p: %dx%d fmt %d misc %x", m, desc->Width, desc->Height, desc->Format, desc->MiscFlags);
    g_mirror = m;
    *out = m;
    return 0;
}
OVR_FN(ovrResult) ovr_CreateMirrorTextureGL(ovrSession s, const void* d, ovrMirrorTexture* o) { (void)s; (void)d; (void)o; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_GetMirrorTextureBufferDX(ovrSession s, ovrMirrorTexture m, IID iid, void** out) {
    (void)s;
    if (!m || !out) return ovrError_InvalidParameter;
    return SUCCEEDED(ID3D11Texture2D_QueryInterface(m->tex, &iid, out)) ? 0 : ovrError_InvalidParameter;
}
OVR_FN(ovrResult) ovr_GetMirrorTextureBufferGL(ovrSession s, ovrMirrorTexture m, unsigned* o) { (void)s; (void)m; (void)o; return ovrError_Unsupported; }
OVR_FN(void) ovr_DestroyMirrorTexture(ovrSession s, ovrMirrorTexture m) {
    (void)s;
    if (!m) return;
    if (g_mirror == m) g_mirror = NULL;
    if (m->rtv) ID3D11RenderTargetView_Release(m->rtv);
    if (m->tex) ID3D11Texture2D_Release(m->tex);
    free(m);
}

// rendering setup
static float g_pixelsPerTan = 800.0f;  // sharp picture for one copy; tools/two_copies.ps1 lowers it
OVR_FN(ovrSizei) ovr_GetFovTextureSize(ovrSession s, int eye, ovrFovPort fov, float ppdp) {
    (void)s; (void)eye;
    if (ppdp <= 0) ppdp = 1;
    ovrSizei r;
    r.w = (int)((fov.LeftTan + fov.RightTan) * g_pixelsPerTan * ppdp);
    r.h = (int)((fov.UpTan + fov.DownTan) * g_pixelsPerTan * ppdp);
    return r;
}
OVR_FN(ovrEyeRenderDesc) ovr_GetRenderDesc(ovrSession s, int eye, ovrFovPort fov) {
    (void)s;
    ovrEyeRenderDesc d;
    ZeroMemory(&d, sizeof(d));
    d.Eye = eye;
    d.Fov = fov;
    d.DistortedViewport.Pos.x = eye ? 1080 : 0;
    d.DistortedViewport.Size.w = 1080;
    d.DistortedViewport.Size.h = 1200;
    d.PixelsPerTanAngleAtCenter.x = d.PixelsPerTanAngleAtCenter.y = g_pixelsPerTan;
    d.HmdToEyeOffset.x = eye ? 0.032f : -0.032f;
    return d;
}

OVR_FN(ovrResult) ovr_SubmitFrame(ovrSession s, long long frameIndex, const void* viewScale,
                                  const ovrLayerHeader* const* layers, unsigned int count) {
    (void)s; (void)viewScale; (void)frameIndex;
    if (layers && count > 0 && layers[0] &&
        (layers[0]->Type == ovrLayerType_EyeFov || layers[0]->Type == ovrLayerType_EyeFovDepth)) {
        const ovrLayerEyeFov* l = (const ovrLayerEyeFov*)layers[0];
        EnterCriticalSection(&g_lock);
        {
            ovrPosef h, lh, rh;
            HeadPose(&h);
            HandPose(0, &lh);
            HandPose(1, &rh);
            MpFrame(&h, &lh, &rh);
        }
        for (int e = 0; e < 2; e++) {
            Chain* c = l->ColorTexture[e];
            if (c) DrawBodyEye(ChainRtv(c, c->committed), &l->Viewport[e], &l->RenderPose[e], &l->Fov[e]);
            if (c) DrawMarkersEye(ChainRtv(c, c->committed), &l->Viewport[e], &l->RenderPose[e], &l->Fov[e]);
            if (c) DrawMenuEye(ChainRtv(c, c->committed), &l->Viewport[e], &l->RenderPose[e], &l->Fov[e]);
        }
        g_winEye = l->ColorTexture[0];
        g_winVp = l->Viewport[0];
        HookPresent();
        LeaveCriticalSection(&g_lock);
        BlitToMirror(l->ColorTexture[0], &l->Viewport[0]);
        if (InterlockedExchange(&g_snapPending, 0)) SnapEye(l->ColorTexture[0], &l->Viewport[0]);
    }
    if (g_frames++ % 600 == 0) Log("frame %lld (%u layers)", g_frames, count);
    // pace like a headset would
    double t = Now(), wait = g_targetFrame - (t - g_lastSubmit);
    if (wait > 0.0005) Sleep((DWORD)(wait * 1000.0));
    g_lastSubmit = Now();
    return 0;
}
OVR_FN(double) ovr_GetPredictedDisplayTime(ovrSession s, long long f) { (void)s; (void)f; return Now() + g_targetFrame; }
OVR_FN(double) ovr_GetTimeInSeconds(void) { return Now(); }
OVR_FN(ovrResult) ovr_GetPerfStats(ovrSession s, void* p) { (void)s; (void)p; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_ResetPerfStats(ovrSession s) { (void)s; return 0; }

// properties: always "not set", return the caller's default
OVR_FN(ovrBool) ovr_GetBool(ovrSession s, const char* n, ovrBool def) { (void)s; (void)n; return def; }
OVR_FN(ovrBool) ovr_SetBool(ovrSession s, const char* n, ovrBool v) { (void)s; (void)n; (void)v; return 0; }
OVR_FN(int) ovr_GetInt(ovrSession s, const char* n, int def) { (void)s; (void)n; return def; }
OVR_FN(ovrBool) ovr_SetInt(ovrSession s, const char* n, int v) { (void)s; (void)n; (void)v; return 0; }
OVR_FN(float) ovr_GetFloat(ovrSession s, const char* n, float def) {
    (void)s;
    if (n && lstrcmpiA(n, "PlayerHeight") == 0) return 1.778f;
    if (n && lstrcmpiA(n, "EyeHeight") == 0) return 1.675f;
    return def;
}
OVR_FN(ovrBool) ovr_SetFloat(ovrSession s, const char* n, float v) { (void)s; (void)n; (void)v; return 0; }
OVR_FN(unsigned int) ovr_GetFloatArray(ovrSession s, const char* n, float* v, unsigned int sz) { (void)s; (void)n; (void)v; (void)sz; return 0; }
OVR_FN(ovrBool) ovr_SetFloatArray(ovrSession s, const char* n, const float* v, unsigned int sz) { (void)s; (void)n; (void)v; (void)sz; return 0; }
OVR_FN(const char*) ovr_GetString(ovrSession s, const char* n, const char* def) { (void)s; (void)n; return def; }
OVR_FN(ovrBool) ovr_SetString(ovrSession s, const char* n, const char* v) { (void)s; (void)n; (void)v; return 0; }

// audio: report "no Rift audio device" so the game uses the Windows default
OVR_FN(ovrResult) ovr_GetAudioDeviceOutWaveId(UINT* id) { if (id) *id = WAVE_MAPPER; return 0; }
OVR_FN(ovrResult) ovr_GetAudioDeviceInWaveId(UINT* id) { if (id) *id = WAVE_MAPPER; return 0; }
OVR_FN(ovrResult) ovr_GetAudioDeviceOutGuidStr(WCHAR* s) { if (s) s[0] = 0; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_GetAudioDeviceOutGuid(GUID* g) { if (g) ZeroMemory(g, sizeof(*g)); return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_GetAudioDeviceInGuidStr(WCHAR* s) { if (s) s[0] = 0; return ovrError_Unsupported; }
OVR_FN(ovrResult) ovr_GetAudioDeviceInGuid(GUID* g) { if (g) ZeroMemory(g, sizeof(*g)); return ovrError_Unsupported; }

// Direct control for in-process tools (Frida scans): degrees for angles.
EXPORT void __cdecl FakeHmd_SetHead(float x, float y, float z, float yawDeg, float pitchDeg) {
    EnterCriticalSection(&g_lock);
    g_headPos[0] = x; g_headPos[1] = y; g_headPos[2] = z;
    g_yaw = yawDeg * 3.14159265f / 180.0f;
    g_pitch = pitchDeg * 3.14159265f / 180.0f;
    LeaveCriticalSection(&g_lock);
}
EXPORT long long __cdecl FakeHmd_FrameCount(void) { return g_frames; }

// ---------------------------------------------------------------- UDP command port
// One text command per datagram (angles in degrees, hand = l|r):
//   head x y z yaw pitch | aim <hand> yaw pitch | noaim <hand> | reach <hand> 0|1
//   hand <hand> x y z yaw pitch (absolute, tracking space) | nohand <hand>
//   btn <hexmask> | trig <hand> v | grip <hand> v | stick <hand> x y | point <hand> 0|1 | reset
//   snap <path.bmp>   save the left eye of the next frame
static int HandIdx(const char* h) { return (h[0] == 'r' || h[0] == 'R') ? 1 : 0; }

static DWORD WINAPI CommandThread(LPVOID arg) {
    int port = (int)(intptr_t)arg;
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock, (struct sockaddr*)&a, sizeof(a)) != 0) {
        Log("command port %d: bind failed (%d)", port, WSAGetLastError());
        return 0;
    }
    Log("command port listening on 127.0.0.1:%d", port);
    char buf[512];
    for (;;) {
        int n = recv(sock, buf, sizeof(buf) - 1, 0);
        if (n <= 0) continue;
        buf[n] = 0;
        char h[8] = {0};
        float x, y, z, yaw, pitch;
        unsigned mask;
        int v, sf;
        char sa[64], sb[64];
        const float D = 3.14159265f / 180.0f;
        EnterCriticalSection(&g_lock);
        if (sscanf(buf, "head %f %f %f %f %f", &x, &y, &z, &yaw, &pitch) == 5) {
            g_headPos[0] = x; g_headPos[1] = y; g_headPos[2] = z;
            g_yaw = yaw * D; g_pitch = pitch * D;
        } else if (sscanf(buf, "aim %7s %f %f", h, &yaw, &pitch) == 3) {
            int i = HandIdx(h);
            g_cmd.aimSet[i] = 1; g_cmd.aimYaw[i] = yaw * D; g_cmd.aimPitch[i] = pitch * D;
        } else if (sscanf(buf, "hand %7s %f %f %f %f %f", h, &x, &y, &z, &yaw, &pitch) == 6) {
            int i = HandIdx(h);
            g_cmd.handSet[i] = 1;
            g_cmd.handPos[i][0] = x; g_cmd.handPos[i][1] = y; g_cmd.handPos[i][2] = z;
            g_cmd.aimSet[i] = 1; g_cmd.aimYaw[i] = yaw * D; g_cmd.aimPitch[i] = pitch * D;
        } else if (sscanf(buf, "nohand %7s", h) == 1) {
            g_cmd.handSet[HandIdx(h)] = 0;
            g_cmd.aimSet[HandIdx(h)] = 0;
        } else if (sscanf(buf, "noaim %7s", h) == 1) {
            g_cmd.aimSet[HandIdx(h)] = 0;
        } else if (sscanf(buf, "reach %7s %d", h, &v) == 2) {
            g_cmd.reach[HandIdx(h)] = v;
        } else if (sscanf(buf, "mouse %f %f", &x, &y) == 2) {
            g_testMouse[0] = x >= 0; g_testMouse[1] = x; g_testMouse[2] = y;   // "mouse -1 -1" = off
        } else if (sscanf(buf, "point %7s %d", h, &v) == 2) {
            g_cmd.point[HandIdx(h)] = v;
        } else if (sscanf(buf, "btn %x", &mask) == 1) {
            g_cmd.buttons = mask;
        } else if (sscanf(buf, "trig %7s %f", h, &x) == 2) {
            g_cmd.trig[HandIdx(h)] = x;
        } else if (sscanf(buf, "grip %7s %f", h, &x) == 2) {
            g_cmd.grip[HandIdx(h)] = x;
        } else if (sscanf(buf, "stick %7s %f %f", h, &x, &y) == 3) {
            g_cmd.stick[HandIdx(h)][0] = x; g_cmd.stick[HandIdx(h)][1] = y;
        } else if (strncmp(buf, "markers", 7) == 0) {
            // markers x y z r R G B ; x y z r R G B ; ...   (tracking space)
            Marker ms[16];
            int cnt = 0;
            char* q = buf + 7;
            while (cnt < 16) {
                Marker* m = &ms[cnt];
                int used = 0;
                if (sscanf(q, " %f %f %f %f %f %f %f%n", &m->pos[0], &m->pos[1], &m->pos[2], &m->radius,
                           &m->color[0], &m->color[1], &m->color[2], &used) != 7) break;
                m->color[3] = 1;
                m->flags = 1;
                cnt++;
                q += used;
                while (*q == ' ' || *q == ';') q++;
            }
            if (cnt > 8) cnt = 8;
            memcpy(g_cmdMarkers, ms, sizeof(Marker) * cnt);
            g_cmdMarkerCount = cnt;
            memcpy(g_markers, ms, sizeof(Marker) * cnt);
            g_markerCount = cnt;
        } else if (strncmp(buf, "snap ", 5) == 0) {
            lstrcpynA(g_snapPath, buf + 5, MAX_PATH);
            InterlockedExchange(&g_snapPending, 1);
        } else if (sscanf(buf, "tprel %f %f %f", &x, &y, &z) == 3) {
            g_dbgArg[0] = x; g_dbgArg[1] = y; g_dbgArg[2] = z; InterlockedExchange(&g_dbgOp, 2);
        } else if (sscanf(buf, "tp %f %f %f", &x, &y, &z) == 3) {
            g_dbgArg[0] = x; g_dbgArg[1] = y; g_dbgArg[2] = z; InterlockedExchange(&g_dbgOp, 1);
        } else if (strncmp(buf, "where", 5) == 0) {
            InterlockedExchange(&g_dbgOp, 3);
        } else if (sscanf(buf, "anim %d", &v) == 1) {
            MpAnim_Enable(v);
        } else if (strncmp(buf, "objs ", 5) == 0) {
            DumpObjects(buf + 5);
        } else if (strncmp(buf, "handsd ", 7) == 0) {
            Hands_Dump(buf + 7);
        } else if (strncmp(buf, "keys", 4) == 0) {       // tests: hold these keys ("keys 57 02", hex), "keys" lets go
            memset(g_desk.keys, 0, sizeof(g_desk.keys));
            g_desk.test = strncmp(buf, "keys off", 8) != 0;      // "keys off": back to the real ones
            for (char* q = buf + 4; *q;) { char* e; unsigned long k = strtoul(q, &e, 16); if (e == q) break; g_desk.keys[k & 255] = 1; q = e; }
        } else if (sscanf(buf, "speed %f", &x) == 1) {
            MpStory_TestSpeed(x);
        } else if (sscanf(buf, "bots %d", &v) == 1) {        // tests: that many bots
            while (Bots_Count() < v && v <= MAX_BOTS) Bots_Add();
            while (Bots_Count() > v && v >= 0) Bots_Remove();
        } else if (strncmp(buf, "armpose ", 8) == 0) {   // tests: x y z yaw pitch roll of the left hand while B is held
            sscanf(buf + 8, "%f %f %f %f %f %f", &g_armPose[0], &g_armPose[1], &g_armPose[2], &g_armPose[3], &g_armPose[4], &g_armPose[5]);
        } else if (sscanf(buf, "mousemove %f %f", &x, &y) == 2) {
            g_desk.testDx += x; g_desk.testDy += y;
        } else if (sscanf(buf, "logevents %d", &v) == 1) {
            extern int g_logAll;
            g_logAll = v;
        } else if (strncmp(buf, "mphost", 6) == 0) {
            Mp_Host();
        } else if (sscanf(buf, "mpjoin %63s", sa) == 1) {
            Mp_Join(sa);
        } else if (strncmp(buf, "exprs ", 6) == 0) {
            MpExpr_Dump(buf + 6);
        } else if (strncmp(buf, "hands ", 6) == 0) {
            Hands_Test(buf + 6);
        } else if (strncmp(buf, "systems ", 8) == 0) {
            MpStory_Systems(buf + 8);
        } else if (strncmp(buf, "storys ", 7) == 0) {
            MpStory_Dump(buf + 7);
        } else if (sscanf(buf, "story %d %d", &v, &sf) == 2) {
            MpStory_Enable(v, sf);
        } else if (sscanf(buf, "answer %d", &v) == 1) {
            MpStory_Answer(v);
        } else if (strncmp(buf, "chapter ", 8) == 0) {
            MpStory_Chapter(buf + 8);
        } else if (sscanf(buf, "loadsave %63s %63s", sa, sb) == 2) {
            MpStory_Load(sa, sb);
        } else if (strncmp(buf, "anims ", 6) == 0) {
            MpAnim_Dump(buf + 6);
        } else if (sscanf(buf, "near %f", &x) == 1) {
            g_dbgArg[0] = x; InterlockedExchange(&g_dbgOp, 4);
        } else if (sscanf(buf, "watch %f", &x) == 1) {
            g_dbgArg[0] = x; InterlockedExchange(&g_dbgOp, 5);
        } else if (strncmp(buf, "parts", 5) == 0) {
            InterlockedExchange(&g_dbgOp, 7);
        } else if (strncmp(buf, "diff", 4) == 0) {
            InterlockedExchange(&g_dbgOp, 6);
        } else if (strncmp(buf, "reset", 5) == 0) {
            ZeroMemory(&g_cmd, sizeof(g_cmd));
        } else {
            Log("unknown command: %s", buf);
        }
        LeaveCriticalSection(&g_lock);
    }
}

// ---------------------------------------------------------------- real-headset mode
// With a real headset the Oculus runtime stays in charge; we only wrap a few
// calls to see the frames and draw the other player's markers into the eyes.
static int g_fake;
static ovrResult (*r_SubmitFrame)(ovrSession, long long, const void*, const ovrLayerHeader* const*, unsigned int);
static ovrResult (*r_Commit)(ovrSession, ovrTextureSwapChain);
static ovrResult (*r_CreateChainDX)(ovrSession, IUnknown*, const ovrTextureSwapChainDesc*, ovrTextureSwapChain*);
static ovrResult (*r_GetCurIdx)(ovrSession, ovrTextureSwapChain, int*);
static ovrResult (*r_GetChainLen)(ovrSession, ovrTextureSwapChain, int*);
static ovrResult (*r_GetBufDX)(ovrSession, ovrTextureSwapChain, int, IID, void**);
static ovrResult (*r_GetChainDesc)(ovrSession, ovrTextureSwapChain, ovrTextureSwapChainDesc*);
static ovrLayerEyeFov g_lastLayer;
static int g_haveLastLayer;
static struct { ID3D11Texture2D* tex; ID3D11RenderTargetView* rtv; } g_rtvCache[24];

static ID3D11RenderTargetView* RealChainRtv(ovrSession s, ovrTextureSwapChain c, int idx) {
    ID3D11Texture2D* tex = NULL;
    if (!r_GetBufDX || r_GetBufDX(s, c, idx, IID_ID3D11Texture2D, (void**)&tex) != 0 || !tex) return NULL;
    ID3D11Texture2D_Release(tex);  // the chain keeps it alive
    for (int i = 0; i < 24; i++)
        if (g_rtvCache[i].tex == tex) return g_rtvCache[i].rtv;
    ovrTextureSwapChainDesc d;
    if (!r_GetChainDesc || r_GetChainDesc(s, c, &d) != 0 || d.SampleCount > 1 || IsDepth(d.Format)) return NULL;
    D3D11_RENDER_TARGET_VIEW_DESC rv = {0};
    rv.Format = TypedFormat(d.Format);
    rv.ViewDimension = d.ArraySize > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DARRAY : D3D11_RTV_DIMENSION_TEXTURE2D;
    if (d.ArraySize > 1) rv.Texture2DArray.ArraySize = 1;
    ID3D11RenderTargetView* rtv = NULL;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource*)tex, &rv, &rtv))) return NULL;
    for (int i = 0; i < 24; i++)
        if (!g_rtvCache[i].tex) { g_rtvCache[i].tex = tex; g_rtvCache[i].rtv = rtv; break; }
    return rtv;
}

static ovrResult __cdecl Wrap_CreateTextureSwapChainDX(ovrSession s, IUnknown* d3d, const ovrTextureSwapChainDesc* d,
                                                       ovrTextureSwapChain* out) {
    EnsureDevice(d3d);
    return r_CreateChainDX(s, d3d, d, out);
}

static ovrResult __cdecl Wrap_CommitTextureSwapChain(ovrSession s, ovrTextureSwapChain c) {
    EnterCriticalSection(&g_lock);
    if (g_haveLastLayer && (g_markerCount > 0 || Menu_IsOpen()) && g_dev) {
        for (int e = 0; e < 2; e++) {
            if (g_lastLayer.ColorTexture[e] != c) continue;
            int cur = 0;
            if (r_GetCurIdx(s, c, &cur) != 0) continue;
            DrawBodyEye(RealChainRtv(s, c, cur), &g_lastLayer.Viewport[e], &g_lastLayer.RenderPose[e],
                        &g_lastLayer.Fov[e]);
            DrawMarkersEye(RealChainRtv(s, c, cur), &g_lastLayer.Viewport[e], &g_lastLayer.RenderPose[e],
                           &g_lastLayer.Fov[e]);
            DrawMenuEye(RealChainRtv(s, c, cur), &g_lastLayer.Viewport[e], &g_lastLayer.RenderPose[e], &g_lastLayer.Fov[e]);
        }
    }
    LeaveCriticalSection(&g_lock);
    return r_Commit(s, c);
}

static ovrTrackingState (*r_GetTrackingState)(ovrSession, double, ovrBool);
static ovrTrackingState g_lastTs;
static ovrTrackingState __cdecl Wrap_GetTrackingState(ovrSession s, double t, ovrBool m) {
    ovrTrackingState ts = r_GetTrackingState(s, t, m);
    EnterCriticalSection(&g_lock);
    g_lastTs = ts;
    LeaveCriticalSection(&g_lock);
    return ts;
}

static ovrResult __cdecl Wrap_SubmitFrame(ovrSession s, long long frame, const void* vs, const ovrLayerHeader* const* layers,
                                          unsigned int count) {
    if (layers && count > 0 && layers[0] &&
        (layers[0]->Type == ovrLayerType_EyeFov || layers[0]->Type == ovrLayerType_EyeFovDepth)) {
        EnterCriticalSection(&g_lock);
        g_lastLayer = *(const ovrLayerEyeFov*)layers[0];
        g_haveLastLayer = 1;
        MpFrame(&g_lastTs.HeadPose.ThePose, &g_lastTs.HandPoses[0].ThePose, &g_lastTs.HandPoses[1].ThePose);
        LeaveCriticalSection(&g_lock);
    }
    return r_SubmitFrame(s, frame, vs, layers, count);
}

static ovrResult (*r_GetInputState)(ovrSession, int, ovrInputState*);
static ovrResult __cdecl Wrap_GetInputState(ovrSession s, int type, ovrInputState* in) {
    ovrResult r = r_GetInputState(s, type, in);
    if (r >= 0 && in && (type & ovrControllerType_Touch)) { NoteFingers(in); Menu_FilterInput(in); }
    return r;
}

static FARPROC WrapReal(const char* name, FARPROC real) {
#define W(n, fn, var) if (lstrcmpA(name, n) == 0) { *(FARPROC*)&var = real; return (FARPROC)fn; }
    W("ovr_SubmitFrame", Wrap_SubmitFrame, r_SubmitFrame)
    W("ovr_CommitTextureSwapChain", Wrap_CommitTextureSwapChain, r_Commit)
    W("ovr_CreateTextureSwapChainDX", Wrap_CreateTextureSwapChainDX, r_CreateChainDX)
    W("ovr_GetTrackingState", Wrap_GetTrackingState, r_GetTrackingState)
    W("ovr_GetInputState", Wrap_GetInputState, r_GetInputState)
#undef W
    if (lstrcmpA(name, "ovr_GetTextureSwapChainCurrentIndex") == 0) *(FARPROC*)&r_GetCurIdx = real;
    if (lstrcmpA(name, "ovr_GetTextureSwapChainLength") == 0) *(FARPROC*)&r_GetChainLen = real;
    if (lstrcmpA(name, "ovr_GetTextureSwapChainBufferDX") == 0) *(FARPROC*)&r_GetBufDX = real;
    if (lstrcmpA(name, "ovr_GetTextureSwapChainDesc") == 0) *(FARPROC*)&r_GetChainDesc = real;
    return real;
}

// ---------------------------------------------------------------- GetProcAddress hook
typedef FARPROC(WINAPI* PFN_GPA)(HMODULE, LPCSTR);
static PFN_GPA g_realGPA;

static FARPROC WINAPI Hook_GetProcAddress(HMODULE mod, LPCSTR name) {
    FARPROC real = g_realGPA(mod, name);
    if (HIWORD((ULONG_PTR)name) && name[0] == 'o' && name[1] == 'v' && name[2] == 'r' && name[3] == '_' &&
        mod != g_self) {
        if (!g_fake) return real ? WrapReal(name, real) : real;
        FARPROC ours = g_realGPA(g_self, name);
        if (ours) return ours;
        Log("MISSING fake for %s (real %p)", name, real);
    }
    return real;
}

static int HookIat(HMODULE mod, const char* dll, const char* fn, void* hook, void** orig) {
    BYTE* base = (BYTE*)mod;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; d++) {
        if (lstrcmpiA((char*)(base + d->Name), dll) != 0) continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA* iat = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (lstrcmpA((char*)ibn->Name, fn) != 0) continue;
            DWORD old;
            VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            *orig = (void*)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            return 1;
        }
    }
    return 0;
}

// Two fake-headset copies on one PC: make the game's single-instance mutex per-process.
typedef HANDLE(WINAPI* PFN_CreateMutexA)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
static PFN_CreateMutexA g_realCreateMutexA;
static HANDLE WINAPI Hook_CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCSTR name) {
    if (name) {
        char n[300];
        wsprintfA(n, "%.250s_%lu", name, GetCurrentProcessId());
        Log("CreateMutexA('%s') -> '%s'", name, n);
        return g_realCreateMutexA(sa, owner, n);
    }
    return g_realCreateMutexA(sa, owner, name);
}

static void ModPath(const char* file, char* out) {
    DWORD n = GetModuleFileNameA(g_self, out, MAX_PATH);
    while (n > 0 && out[n - 1] != '\\') n--;
    lstrcpyA(out + n, file);
}

static void StartFakeHmd(void) {
    g_fake = 1;
    timeBeginPeriod(1);
    const char* cmd = GetCommandLineA();
    char ppt[16];
    if (GetEnvironmentVariableA("LONEECHO_FAKEHMD_PPT", ppt, sizeof(ppt))) {
        float v = (float)atof(ppt);
        if (v >= 100 && v <= 1000) g_pixelsPerTan = v;
    }
    char fps[16];
    if (GetEnvironmentVariableA("LONEECHO_FAKEHMD_FPS", fps, sizeof(fps))) {
        int f = atoi(fps);
        if (f >= 10 && f <= 240) g_targetFrame = 1.0 / f;
    }
    int ok = HookIat(GetModuleHandleA(NULL), "KERNEL32.dll", "GetProcAddress", (void*)Hook_GetProcAddress,
                     (void**)&g_realGPA);
    Log("fake HMD %s (cmd: %s)", ok ? "armed" : "FAILED to hook GetProcAddress", cmd);
    HookIat(GetModuleHandleA(NULL), "KERNEL32.dll", "CreateMutexA", (void*)Hook_CreateMutexA, (void**)&g_realCreateMutexA);
    char portStr[16];
    int port = 47800;
    if (GetEnvironmentVariableA("LONEECHO_FAKEHMD_PORT", portStr, sizeof(portStr))) port = atoi(portStr);
    CreateThread(NULL, 0, CommandThread, (LPVOID)(intptr_t)port, 0, NULL);
    g_desk.on = 1;
    CreateThread(NULL, 0, DeskHelpThread, NULL, 0, NULL);
}

// ---------------------------------------------------------------- which levels are loaded
// The engine logs "[LEVELLOAD] Enabling level '0x...'" / "Disabling level '0x...'" through
// WriteFile; watching those lines gives the exact set of enabled levels. Their combined
// fingerprint goes into every pose packet, and object sync only runs when both match.
static BOOL (WINAPI* g_realWriteFile)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
static unsigned long long g_levels[32];
static int g_levelCount;
static volatile unsigned long long g_levelPrint;
static CRITICAL_SECTION g_levelLock;

static unsigned long long Mix64(unsigned long long x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33;
    return x;
}

static int g_loading;                 // levels on their way in
static double g_loadingT = -1e9;
double MpLoadingSince(void) {         // when that last changed (now, while something loads); clock = QPC seconds
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    double now = (double)t.QuadPart / g_qpcFreq.QuadPart;
    return g_loading > 0 && now - g_loadingT < 60 ? now : g_loadingT;
}
static void LoadLine(const char* p, const char* end) {
    for (; p + 28 <= end; p++) {
        int a = memcmp(p, "] Loading level '", 17) == 0 || memcmp(p, "] Loading dynamic level '", 25) == 0;
        int b = memcmp(p, "] Finished loading ", 19) == 0, c = memcmp(p, "] Unloading level '", 19) == 0;
        if (!a && !b && !c) continue;
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        if (a) g_loading++;
        if (b && g_loading > 0) g_loading--;
        g_loadingT = (double)t.QuadPart / g_qpcFreq.QuadPart;
    }
}
static DWORD g_levelSince[32];
int Mp_LevelSettled(unsigned long long level) {
    int r = 1;
    EnterCriticalSection(&g_levelLock);
    for (int k = 0; k < g_levelCount; k++) if (g_levels[k] == level) r = GetTickCount() - g_levelSince[k] > 3000;
    LeaveCriticalSection(&g_levelLock);
    return r;
}
int Mp_LevelHere(unsigned long long level) {
    int r = 0;
    EnterCriticalSection(&g_levelLock);
    for (int k = 0; k < g_levelCount; k++) r |= g_levels[k] == level;
    LeaveCriticalSection(&g_levelLock);
    return r;
}
static void LevelLine(const char* p, const char* end) {
    LoadLine(p, end);
    static const char en[] = "Enabling level '0x", dis[] = "Disabling level '0x";
    for (; p + 34 <= end; p++) {
        int on = memcmp(p, en, sizeof(en) - 1) == 0;
        int off = !on && memcmp(p, dis, sizeof(dis) - 1) == 0;
        if (!on && !off) continue;
        if (p + (on ? 34 : 35) > end) break;
        const char* h = p + (on ? sizeof(en) : sizeof(dis)) - 1;
        unsigned long long v = 0;
        for (int i = 0; i < 16 && h < end; i++, h++) {
            char c = *h;
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) break;
            v = v << 4 | (unsigned)d;
        }
        EnterCriticalSection(&g_levelLock);
        int k;
        for (k = 0; k < g_levelCount && g_levels[k] != v; k++) {}
        if (on && k == g_levelCount && g_levelCount < 32) { g_levelSince[g_levelCount] = GetTickCount(); g_levels[g_levelCount++] = v; }
        if (off && k < g_levelCount) { g_levels[k] = g_levels[--g_levelCount]; g_levelSince[k] = g_levelSince[g_levelCount]; }
        unsigned long long fp = 0;
        for (k = 0; k < g_levelCount; k++) fp += Mix64(g_levels[k]);
        g_levelPrint = fp;
        int cnt = g_levelCount;
        LeaveCriticalSection(&g_levelLock);
        Log("mp: level %016llX %s, %d enabled, fingerprint %016llX", v, on ? "enabled" : "disabled", cnt, fp);
        if (v == 0x6113BD53BD411194ull && on) Desk_NewPlayer();
        p = h;
    }
}

static BOOL WINAPI Hook_WriteFile(HANDLE f, LPCVOID buf, DWORD n, LPDWORD written, LPOVERLAPPED ov) {
    if (buf && n > 40 && n < 8192) {
        __try { LevelLine((const char*)buf, (const char*)buf + n); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return g_realWriteFile(f, buf, n, written, ov);
}

unsigned long long Mp_LevelFingerprint(void) { return g_levelPrint; }

int MpEvents_Install(void (*logfn)(const char*, ...), int (*allowed)(void), int (*shared)(unsigned long long));
float Mp_TheirDistance(unsigned actor) {
    float w[3];
    int i = Names_ActorIndex(actor);
    if (Now() - g_theirHeadT > 1 || g_levelOk != 1 || i < 0 || !Mp_WorldPos(i, w)) return -1;
    return sqrtf(Dist2(w, g_theirHead));
}
int Mp_Together(void) { return g_levelOk == 1; }
void Mp_WorldShift(float out[3]) { memcpy(out, g_shift, 12); }
int Mp_WorldPos(int i, float out[3]);
int Mp_LocalPos(int i, float out[7]) {
    uintptr_t la, wa;
    unsigned short cam;
    return GetArrays(&la, &wa, &cam) && ReadSafe(out, la + i * 48, 28);
}
int Mp_WorldPos(int i, float out[3]) {
    uintptr_t la, wa;
    unsigned short cam;
    return GetArrays(&la, &wa, &cam) && ReadSafe(out, wa + i * 48 + 36, 12);
}
static int EventsAllowed(void) { return g_levelOk == 1; }
// Client, game thread: put loose things where the host has them.
static struct { int idx; float q[4], p[3]; } g_bodyWant[2048];
static int g_bodyN;
static void WantBody(const MpObj* o, void* ctx) {
    (void)ctx;
    if (g_bodyN >= 2048 || !Names_HasBody(o->idx)) return;
    g_bodyWant[g_bodyN].idx = o->idx;
    memcpy(g_bodyWant[g_bodyN].q, o->q, 16);
    memcpy(g_bodyWant[g_bodyN++].p, o->p, 12);
}
// Client, game thread, between the steps of a frame: scripts have moved things their way, the world matrices are not
// made yet. (ObjSyncClient does the same once per picture; characters that a script moves need it here.)
static MpObj* g_midBuf;
static int g_midN;
static void CopyMid(const MpObj* o, void* ctx) { (void)ctx; if (g_midN < MP_MAX_OBJECTS) g_midBuf[g_midN++] = *o; }
void Mp_GameMid(void) {
    if (g_levelOk != 1 || !Mp_IsHost() && g_layoutOk != 1) return;
    uintptr_t la, wa;
    unsigned short cam;
    double t = Now();
    if (!GetArrays(&la, &wa, &cam)) return;
    if (!g_midBuf) g_midBuf = (MpObj*)calloc(MP_MAX_OBJECTS, sizeof(MpObj));
    if (!g_midBuf) return;
    g_midN = 0;
    Mp_ForEachObject(Mp_IsHost() ? 0.4 : 3.0, CopyMid, NULL);
    __try {
        for (int i = 0; i < g_midN; i++) {
            const MpObj* o = &g_midBuf[i];
            if (o->idx == cam || IsOwnPart(o->idx, t) || (g_carry && g_carry[o->idx].until > t)) continue;
            float* e = (float*)la + o->idx * 12;
            memcpy(e, o->q, 16);
            memcpy(e + 4, o->p, 12);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static long g_bodyMoves;
// World matrices: three rows = where the object's own x, y and z point, then its place.
static void QuatRows(const float* q, float m[9]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y + z * w); m[2] = 2 * (x * z - y * w);
    m[3] = 2 * (x * y - z * w); m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z + x * w);
    m[6] = 2 * (x * z + y * w); m[7] = 2 * (y * z - x * w); m[8] = 1 - 2 * (x * x + y * y);
}
static void RowsQuat(const float m[9], float* q) {
    float t = m[0] + m[4] + m[8];
    if (t > 0) { float s = sqrtf(t + 1) * 2; q[3] = s / 4; q[0] = (m[5] - m[7]) / s; q[1] = (m[6] - m[2]) / s; q[2] = (m[1] - m[3]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { float s = sqrtf(1 + m[0] - m[4] - m[8]) * 2; q[3] = (m[5] - m[7]) / s; q[0] = s / 4; q[1] = (m[3] + m[1]) / s; q[2] = (m[6] + m[2]) / s; }
    else if (m[4] > m[8]) { float s = sqrtf(1 + m[4] - m[0] - m[8]) * 2; q[3] = (m[6] - m[2]) / s; q[0] = (m[3] + m[1]) / s; q[1] = s / 4; q[2] = (m[7] + m[5]) / s; }
    else { float s = sqrtf(1 + m[8] - m[0] - m[4]) * 2; q[3] = (m[1] - m[3]) / s; q[0] = (m[6] + m[2]) / s; q[1] = (m[7] + m[5]) / s; q[2] = s / 4; }
}
static int SameTurn(uintptr_t w, const float* q) {
    float m[9], r[9], d = 0;
    if (!ReadSafe(m, w, 36)) return 1;
    QuatRows(q, r);
    for (int i = 0; i < 9; i++) d += fabsf(m[i] - r[i]);
    return d < 0.05f;
}
// From "where it is on its parent" to "where it is in the world", for an object that is at L on its parent now.
static int ThroughParent(const float* L, uintptr_t w, float pos[3], float quat[4]) {
    float W[12], l[9], P[9], o[3], t[9], r[9];
    if (!ReadSafe(W, w, 48)) return 0;
    for (int i = 0; i < 3; i++) { float n = W[i * 3] * W[i * 3] + W[i * 3 + 1] * W[i * 3 + 1] + W[i * 3 + 2] * W[i * 3 + 2]; if (n < 0.9f || n > 1.1f) return 0; }
    QuatRows(L, l);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) P[i * 3 + j] = l[i] * W[j] + l[3 + i] * W[3 + j] + l[6 + i] * W[6 + j];   // inverse(l) * W
    for (int j = 0; j < 3; j++) o[j] = W[9 + j] - g_shift[j] - (L[4] * P[j] + L[5] * P[3 + j] + L[6] * P[6 + j]);
    float p[3] = {pos[0], pos[1], pos[2]};
    for (int j = 0; j < 3; j++) pos[j] = o[j] + p[0] * P[j] + p[1] * P[3 + j] + p[2] * P[6 + j];
    QuatRows(quat, t);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r[i * 3 + j] = t[i * 3] * P[j] + t[i * 3 + 1] * P[3 + j] + t[i * 3 + 2] * P[6 + j];
    RowsQuat(r, quat);
    return 1;
}
void Mp_GameTick(void) {
    static double next, last;
    static struct { float p[3]; double t; } *seen;    // the host's last position, for the speed
    double t = Now();
    if (t < next || g_levelOk != 1 || !Mp_IsHost() && g_layoutOk != 1) return;
    next = t + 0.05;
    uintptr_t la, wa;
    unsigned short cam;
    if (!GetArrays(&la, &wa, &cam)) return;
    if (!seen) seen = calloc(MP_MAX_OBJECTS, sizeof(*seen));
    if (!seen) return;
    g_bodyN = 0;
    Mp_ForEachObject(0.4, WantBody, NULL);
    for (int i = 0; i < g_bodyN; i++) {
        int k = g_bodyWant[i].idx;
        float L[7], w[3], sp[3] = {0, 0, 0};
        const float* p = g_bodyWant[i].p;
        if (k == cam || IsOwnPart(k, t) || (g_carry && g_carry[k].until > t)) continue;
        if (!ReadSafe(L, la + k * 48, 28) || !ReadSafe(w, wa + k * 48 + 36, 12)) continue;
        for (int c = 0; c < 3; c++) w[c] -= g_shift[c];
        float want[3], wq[4];
        int hangs = Dist2(L + 4, w) > 4e-4f || !SameTurn(wa + k * 48, L);
        memcpy(want, p, 12);
        memcpy(wq, g_bodyWant[i].q, 16);
        if (hangs && !ThroughParent(L, wa + k * 48, want, wq)) continue;
        double dt = t - seen[k].t;
        if (dt > 0.02 && dt < 1.0) for (int c = 0; c < 3; c++) sp[c] = (float)((want[c] - seen[k].p[c]) / dt);
        memcpy(seen[k].p, want, 12);
        seen[k].t = t;
        if (sp[0] * sp[0] + sp[1] * sp[1] + sp[2] * sp[2] > 400) sp[0] = sp[1] = sp[2] = 0;
        float dq = fabsf(L[0] * g_bodyWant[i].q[0] + L[1] * g_bodyWant[i].q[1] + L[2] * g_bodyWant[i].q[2] + L[3] * g_bodyWant[i].q[3]);
        if (Dist2(w, want) < (hangs ? 0.01f * 0.01f : 0.03f * 0.03f) && dq > (hangs ? 0.9998f : 0.999f)) continue;
        float at[3] = {want[0] + g_shift[0], want[1] + g_shift[1], want[2] + g_shift[2]};
        int r = Names_MoveBody(k, at, wq, sp);
        if (r > 0) g_bodyMoves++;
        static int bad;
        if (r < 0 && !bad++) Log("mp: moving a physics object faulted");
    }
    if (t - last > 15) { if (g_bodyMoves) Log("mp: %ld corrections of loose objects", g_bodyMoves); g_bodyMoves = 0; last = t; }
}
static void DumpObjects(const char* path) {   // tests: {u32 name, float q[4], p[3], world[3]} of every named object
    uintptr_t la, wa;
    unsigned short cam;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    if (GetArrays(&la, &wa, &cam))
        for (int i = 0; i < MP_MAX_OBJECTS; i++) {
            struct { unsigned id; float v[10]; } o;
            o.id = Names_Id(i);
            if (!o.id || !ReadSafe(o.v, la + i * 48, 28) || !ReadSafe(o.v + 7, wa + i * 48 + 36, 12)) continue;
            for (int c = 0; c < 3; c++) o.v[7 + c] -= g_shift[c];
            fwrite(&o, sizeof(o), 1, f);
        }
    fclose(f);
}
static void StoryFrame(int haveRemote) {
    unsigned long long lv[32];
    EnterCriticalSection(&g_levelLock);
    int n = g_levelCount;
    memcpy(lv, g_levels, sizeof(lv));
    LeaveCriticalSection(&g_levelLock);
    MpStory_Frame(Mp_IsHost(), haveRemote, Mp_LevelFingerprint(), lv, n);
}
// Does this level run in both games? Then its buttons and triggers count for both, even while one of us has
// already loaded the next area. Not the menu, and not the global level (its messages are about one player).
static int LevelShared(unsigned long long level) {
    if (level == 0xAC360E41E4EDE056ull || level == 0x6113BD53BD411194ull) return 0;
    int here = 0;
    EnterCriticalSection(&g_levelLock);
    for (int k = 0; k < g_levelCount; k++) here |= g_levels[k] == level;
    LeaveCriticalSection(&g_levelLock);
    return here && MpStory_RemoteHasLevel(level);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_lock);
        InitializeCriticalSection(&g_levelLock);
        char v[8], path[MAX_PATH], nm[24], logname[64];
        if (GetEnvironmentVariableA("LONEECHO_MP_NAME", nm, sizeof(nm))) wsprintfA(logname, "loneecho_mp_%s.log", nm);
        else lstrcpyA(logname, "loneecho_mp.log");
        ModPath(logname, path);
        g_log = fopen(path, "w");
        QueryPerformanceFrequency(&g_qpcFreq);
        QueryPerformanceCounter(&g_qpcStart);
        ModPath("loneecho_mp.ini", path);
        GetEnvironmentVariableA("LONEECHO_MP_INI", path, sizeof(path));   // tests: separate settings per copy
        Menu_Init(Log);
        Bots_Init((unsigned char*)GetModuleHandleA(NULL), Log);
        int mp = Mp_Init(path, Log);
        if (mp) {
            int ok = HookIat(GetModuleHandleA(NULL), "KERNEL32.dll", "WriteFile", (void*)Hook_WriteFile,
                             (void**)&g_realWriteFile);
            Log("mp: level tracking %s", ok ? "on" : "FAILED");
            if (ExeMatches()) {
                MpEvents_Install(Log, EventsAllowed, LevelShared);
                MpAnim_Install(Log, EventsAllowed);
                MpStory_Install(Log);
                Hands_Install(Log);
                MpExpr_Install(Log);
            }
        }
        if (GetEnvironmentVariableA("LONEECHO_FAKEHMD", v, sizeof(v)) && v[0] == '1') {
            StartFakeHmd();
        } else if (mp) {
            int ok = HookIat(GetModuleHandleA(NULL), "KERNEL32.dll", "GetProcAddress", (void*)Hook_GetProcAddress,
                             (void**)&g_realGPA);
            Log("real headset mode, frame hooks %s", ok ? "installed" : "FAILED");
        }
    }
    return TRUE;
}
