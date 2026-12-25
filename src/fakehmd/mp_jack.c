// The other player's body: the game's own Jack model.
//
// The campaign never draws a full Jack (the player only sees arms), but the complete skinned model
// - helmet, face, suit, backpack, hands, legs, 188 named bones - sits in the r14_glb_global archive.
// This file reads it from the player's own installation, uploads the vertex/index/BC texture data to
// D3D11 as is, and skins it on the GPU to a pose solved from the remote head and hands.
//
// Archive file: "COMPRESS", u64 raw size, u64 file size, then blocks {u64 raw offset, u64 size, data}
// (Oodle; a block whose size equals its raw size is stored). jack_layout.h has the offsets.

#define COBJMACROS
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mp_jack.h"
#include "jack_layout.h"

#define NMESH (sizeof(kJackMesh) / sizeof(kJackMesh[0]))
#define NPART (sizeof(kJackPart) / sizeof(kJackPart[0]))
#define NMAT 10
#define DECAL_PART 4
#define NBONE 188
#define SKEL_REST 0x7c      // NBONE x {quat xyzw, pos xyz, scale}, relative to the parent
#define SKEL_REC 0x1974     // NBONE x {u64 name, i32 parent, i32 child, i32 sibling, u32 flags}

// bone indices (names in the file: EXP_C1_Head1, EXP_L1_Hand1, ...)
enum { B_NECK1 = 166, B_NECK2 = 167, B_HEAD = 168 };
//                              clav arm  elbow hand  controller stretch twistMid leg shin foot
static const int kSide[2][10] = {{116, 118, 124, 129, 157, 160, 164, 27, 31, 32},
                                 {67, 68, 72, 79, 92, 73, 77, 16, 22, 23}};

// finger joints: index 1-3, middle 1-3, ring 1-3, pinky 1-3, thumb 2-3. All bend about their own -z.
static const int kFinger[2][14] = {{139, 140, 141, 147, 148, 149, 131, 132, 133, 152, 153, 154, 136, 137},
                                   {87, 88, 89, 80, 81, 82, 98, 99, 100, 105, 106, 107, 84, 85}};
static const float kBend[14] = {52, 68, 38, 56, 66, 40, 56, 66, 38, 56, 64, 38, 30, 34};   // degrees when closed

static void (*g_log)(const char*, ...);
static volatile LONG g_state;   // 0 idle, 1 loading, 2 loaded, 3 on the GPU, -1 failed
static BYTE* g_geo;
static BYTE* g_texData[NMAT][5];
static DWORD g_texSize[NMAT][5];
static int g_parent[NBONE];
static float g_restQ[NBONE][4], g_restP[NBONE][3];
static int g_shown[JACKS];
static float g_skinR[JACKS][NBONE][9], g_skinT[JACKS][NBONE][3];   // model rest -> tracking space
static int g_posed;

// ------------------------------------------------------------------ files
typedef INT64(__cdecl* Oodle_t)(const void*, INT64, void*, INT64, int, int, void*, void*, void*, void*);

static BYTE* ReadAll(const char* path, DWORD* size) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD n = GetFileSize(f, NULL), got = 0;
    BYTE* b = (BYTE*)malloc((size_t)n + 64);
    if (b && (!ReadFile(f, b, n, &got, NULL) || got != n)) { free(b); b = NULL; }
    CloseHandle(f);
    *size = n;
    return b;
}

// Decompresses raw bytes [start, start+len) of an archive.
static BYTE* ReadRange(const char* path, UINT64 start, UINT64 len) {
    Oodle_t dec = (Oodle_t)GetProcAddress(GetModuleHandleA("oodle_11_win64.dll"), "OodleLZ_Decompress");
    DWORD fs;
    BYTE* d = dec ? ReadAll(path, &fs) : NULL;
    if (!d) return NULL;
    BYTE *out = (BYTE*)malloc((size_t)len), *tmp = NULL;
    UINT64 raw = *(UINT64*)(d + 8), o = 0x18, done = 0;
    int ok = out && fs > 0x28 && memcmp(d, "COMPRESS", 8) == 0 && start + len <= raw;
    while (ok && o + 16 <= fs) {
        UINT64 ro = *(UINT64*)(d + o), cs = *(UINT64*)(d + o + 8), at = o + 16;
        if (cs > fs - at) { ok = 0; break; }
        o = at + cs;
        UINT64 end = o + 16 <= fs ? *(UINT64*)(d + o) : raw;
        if (end <= start) continue;
        if (ro >= start + len) break;
        if (end <= ro || end - ro > (16u << 20)) { ok = 0; break; }
        UINT64 rl = end - ro;
        const BYTE* src = d + at;
        if (cs != rl) {
            BYTE* t = (BYTE*)realloc(tmp, (size_t)rl + 64);
            if (!t) { ok = 0; break; }
            tmp = t;
            if (dec(d + at, (INT64)cs, tmp, (INT64)rl, 0, 0, NULL, NULL, NULL, NULL) != (INT64)rl) { ok = 0; break; }
            src = tmp;
        }
        UINT64 a = ro > start ? ro : start, b = end < start + len ? end : start + len;
        memcpy(out + (a - start), src + (a - ro), (size_t)(b - a));
        done += b - a;
    }
    free(tmp);
    free(d);
    if (!ok || done != len) { free(out); return NULL; }
    return out;
}

// ------------------------------------------------------------------ maths
static void QMul(float* o, const float* a, const float* b) {
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x; o[1] = y; o[2] = z; o[3] = w;
}
static void QToM(float* m, const float* q) {   // rows
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - z * w); m[2] = 2 * (x * z + y * w);
    m[3] = 2 * (x * y + z * w); m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - x * w);
    m[6] = 2 * (x * z - y * w); m[7] = 2 * (y * z + x * w); m[8] = 1 - 2 * (x * x + y * y);
}
static void MToQ(float* q, const float* m) {
    float t = m[0] + m[4] + m[8];
    if (t > 0) { float s = sqrtf(t + 1) * 2; q[3] = s / 4; q[0] = (m[7] - m[5]) / s; q[1] = (m[2] - m[6]) / s; q[2] = (m[3] - m[1]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { float s = sqrtf(1 + m[0] - m[4] - m[8]) * 2; q[3] = (m[7] - m[5]) / s; q[0] = s / 4; q[1] = (m[1] + m[3]) / s; q[2] = (m[2] + m[6]) / s; }
    else if (m[4] > m[8]) { float s = sqrtf(1 + m[4] - m[0] - m[8]) * 2; q[3] = (m[2] - m[6]) / s; q[0] = (m[1] + m[3]) / s; q[1] = s / 4; q[2] = (m[5] + m[7]) / s; }
    else { float s = sqrtf(1 + m[8] - m[0] - m[4]) * 2; q[3] = (m[3] - m[1]) / s; q[0] = (m[2] + m[6]) / s; q[1] = (m[5] + m[7]) / s; q[2] = s / 4; }
}
static void MMul(float* o, const float* a, const float* b) {
    float r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    memcpy(o, r, sizeof(r));
}
static void MTrans(float* o, const float* a) {
    float r[9] = {a[0], a[3], a[6], a[1], a[4], a[7], a[2], a[5], a[8]};
    memcpy(o, r, sizeof(r));
}
static void MVec(float* o, const float* m, const float* v) {
    float r[3];
    for (int i = 0; i < 3; i++) r[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
    memcpy(o, r, sizeof(r));
}
static float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void Cross(float* o, const float* a, const float* b) {
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x; o[1] = y; o[2] = z;
}
static float Norm(float* a) {
    float l = sqrtf(Dot(a, a));
    if (l > 1e-6f) { a[0] /= l; a[1] /= l; a[2] /= l; }
    return l;
}
static void Sub(float* o, const float* a, const float* b) { o[0] = a[0] - b[0]; o[1] = a[1] - b[1]; o[2] = a[2] - b[2]; }
static void Mad(float* o, const float* a, const float* b, float s) { o[0] = a[0] + b[0] * s; o[1] = a[1] + b[1] * s; o[2] = a[2] + b[2] * s; }
static void Nlerp(float* o, const float* a, const float* b, float t) {
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3], s = d < 0 ? -1.0f : 1.0f, l = 0;
    for (int i = 0; i < 4; i++) { o[i] = a[i] * (1 - t) + b[i] * s * t; l += o[i] * o[i]; }
    l = sqrtf(l);
    for (int i = 0; i < 4; i++) o[i] /= l;
}
static void MLerp(float* o, const float* a, const float* b, float t) {
    float qa[4], qb[4], q[4];
    MToQ(qa, a); MToQ(qb, b); Nlerp(q, qa, qb, t); QToM(o, q);
}
// rotation taking the frame (x0, n0) to (x1, n1); x unit, n perpendicular unit
static void FrameRot(float* o, const float* x0, const float* n0, const float* x1, const float* n1) {
    float a[9], b[9], c0[3], c1[3];
    Cross(c0, x0, n0); Cross(c1, x1, n1);
    for (int i = 0; i < 3; i++) { a[i] = x0[i]; a[3 + i] = n0[i]; a[6 + i] = c0[i]; b[i * 3] = x1[i]; b[i * 3 + 1] = n1[i]; b[i * 3 + 2] = c1[i]; }
    MMul(o, b, a);
}
static void RotX(float* m, float deg) {
    float a = deg * 0.01745329f, c = cosf(a), s = sinf(a), r[9] = {1, 0, 0, 0, c, -s, 0, s, c};
    memcpy(m, r, sizeof(r));
}

// ------------------------------------------------------------------ loading
static int LoadSkeleton(const BYTE* s) {
    for (int i = 0; i < NBONE; i++) {
        const float* l = (const float*)(s + SKEL_REST + i * 32);
        int p = *(const int*)(s + SKEL_REC + i * 24 + 8);
        float n = l[0] * l[0] + l[1] * l[1] + l[2] * l[2] + l[3] * l[3];
        if (p >= i || p < -1 || fabsf(n - 1) > 0.01f) return 0;
        g_parent[i] = p;
        if (p < 0) { memcpy(g_restQ[i], l, 16); memcpy(g_restP[i], l + 4, 12); continue; }
        float m[9], v[3];
        QMul(g_restQ[i], g_restQ[p], l);
        QToM(m, g_restQ[p]);
        MVec(v, m, l + 4);
        Mad(g_restP[i], g_restP[p], v, 1);
    }
    return fabsf(g_restP[B_HEAD][1] - 1.646f) < 0.01f && fabsf(g_restP[129][0] - 0.546f) < 0.01f;
}

static DWORD WINAPI LoadThread(LPVOID arg) {
    (void)arg;
    char root[MAX_PATH], path[MAX_PATH + 128];
    GetModuleFileNameA(NULL, root, sizeof(root));
    for (int i = 0; i < 3; i++) { char* c = strrchr(root, '\\'); if (c) *c = 0; }   // <game>\bin\win7\loneecho.exe
    const char* D = "_data\\5828984418\\win7";
    DWORD t0 = GetTickCount();
    sprintf(path, "%s\\%s\\primary\\e5bd8207135b8887\\v13363680368\\" JACK_ARCHIVE, root, D);
    BYTE* sk = ReadRange(path, JACK_SKEL_OFF, JACK_SKEL_SIZE);
    int ok = sk && LoadSkeleton(sk);
    free(sk);
    if (!ok) { g_log("jack: skeleton not readable from %s", path); g_state = -1; return 0; }
    sprintf(path, "%s\\%s\\GPU\\005a5579fb36b249\\v13363680368\\" JACK_ARCHIVE, root, D);
    g_geo = ReadRange(path, JACK_GPU_BASE, JACK_GPU_SIZE);
    if (!g_geo) { g_log("jack: geometry not readable from %s", path); g_state = -1; return 0; }
    for (int m = 0; m < (int)NMESH; m++) {   // same model as the one the offsets were taken from?
        const unsigned short* ib = (const unsigned short*)(g_geo + kJackMesh[m].ib);
        for (unsigned i = 0; i < kJackMesh[m].ni; i++)
            if (ib[i] >= kJackMesh[m].nv) { g_log("jack: unexpected geometry in mesh %d", m); g_state = -1; return 0; }
    }
    int tex = 0;
    for (int m = 0; m < NMAT; m++)
        for (int k = 0; k < 5; k++) {
            if (!kJackTex[m][k]) continue;
            sprintf(path, "%s\\%s\\primary\\51e6cb2d64c65e4f\\v4487852041\\%s", root, D, kJackTex[m][k]);
            g_texData[m][k] = ReadAll(path, &g_texSize[m][k]);
            tex += g_texData[m][k] != NULL;
        }
    g_log("jack: model read from the game files (%d meshes, %d bones, %d textures, %lu ms)", (int)NMESH, NBONE, tex, GetTickCount() - t0);
    InterlockedExchange(&g_state, 2);
    return 0;
}

void Jack_Start(void (*logfn)(const char*, ...)) {
    g_log = logfn;
    if (InterlockedCompareExchange(&g_state, 1, 0) != 0) return;
    HANDLE h = CreateThread(NULL, 0, LoadThread, NULL, 0, NULL);
    if (h) CloseHandle(h);
}

// ------------------------------------------------------------------ GPU
static const char kHlsl[] =
    "cbuffer Bones : register(b0) { float4 bone[564]; };\n"
    "cbuffer View : register(b1) { float4 proj; float4 zab; float4 key; float4 upv; };\n"
    "struct VI { float3 p : POSITION; float2 uv : TEXCOORD; float4 n : NORMAL; float4 t : TANGENT; uint4 bi : BLENDINDICES; float4 bw : BLENDWEIGHT; };\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float3 v : TEXCOORD1; float3 n : NORMAL; float4 t : TANGENT; };\n"
    "VO vs(VI i) { VO o; float4 a = 0, b = 0, c = 0;\n"
    "  for (int k = 0; k < 4; k++) { uint j = i.bi[k] * 3; a += bone[j] * i.bw[k]; b += bone[j + 1] * i.bw[k]; c += bone[j + 2] * i.bw[k]; }\n"
    "  float4 p4 = float4(i.p, 1); float3 p = float3(dot(a, p4), dot(b, p4), dot(c, p4));\n"
    "  o.n = float3(dot(a.xyz, i.n.xyz), dot(b.xyz, i.n.xyz), dot(c.xyz, i.n.xyz));\n"
    "  o.t = float4(dot(a.xyz, i.t.xyz), dot(b.xyz, i.t.xyz), dot(c.xyz, i.t.xyz), i.t.w < 0 ? -1 : 1);\n"
    "  o.p = float4(proj.x * p.x + proj.y * p.z, proj.z * p.y + proj.w * p.z, zab.x * p.z + zab.y, -p.z);\n"
    "  o.uv = i.uv; o.v = p; return o; }\n"
    "Texture2D tBase : register(t0); Texture2D tNrm : register(t1); Texture2D tSpec : register(t2);\n"
    "Texture2D tMask : register(t3); Texture2D tEmis : register(t4); SamplerState smp : register(s0);\n"
    "float3 ggx(float3 n, float3 v, float3 l, float3 f0, float r) { float3 h = normalize(l + v);\n"
    "  float nl = saturate(dot(n, l)), nv = saturate(dot(n, v)) + 1e-3, nh = saturate(dot(n, h)), a = r * r, a2 = a * a;\n"
    "  float d = nh * nh * (a2 - 1) + 1; float k = a / 2 + 1e-3;\n"
    "  float3 F = f0 + (1 - f0) * pow(1 - saturate(dot(v, h)), 5);\n"
    "  return F * (a2 / (d * d + 1e-5) / 4 / ((nl * (1 - k) + k) * (nv * (1 - k) + k))) * nl; }\n"
    "float4 ps(VO i, bool front : SV_IsFrontFace) : SV_Target {\n"
    "  float3 n = normalize(i.n), t = normalize(i.t.xyz - n * dot(n, i.t.xyz)), v = normalize(-i.v);\n"
    "  float2 m = tNrm.Sample(smp, i.uv).xy * 2 - 1; float mz = sqrt(saturate(1 - dot(m, m)));\n"
    "  n = normalize(t * m.x + cross(n, t) * i.t.w * m.y + n * mz); if (dot(n, v) < 0) n = normalize(n - 1.02 * v * dot(n, v));\n"
    "  float4 alb = tBase.Sample(smp, i.uv), sp = tSpec.Sample(smp, i.uv); float ao = tMask.Sample(smp, i.uv).g;\n"
    "  float r = clamp(1 - sp.a, 0.12, 1); float3 f0 = sp.rgb;\n"
    "  float hemi = dot(n, upv.xyz) * 0.5 + 0.5; float3 amb = lerp(float3(0.16, 0.15, 0.15), float3(0.50, 0.52, 0.56), hemi);\n"
    "  float3 k = float3(1.5, 1.42, 1.3), f = float3(0.35, 0.36, 0.4);\n"
    "  float3 c = alb.rgb * (amb * ao + k * saturate(dot(n, key.xyz)) * 0.55 + f * saturate(dot(n, v)) * 0.6);\n"
    "  c += (ggx(n, v, key.xyz, f0, r) * k + ggx(n, v, v, f0, r) * f * 0.5) * ao;\n"
    "  float3 rl = reflect(-v, n); float rh = saturate(dot(rl, upv.xyz) * 0.5 + 0.5);\n"
    "  c += (f0 + (1 - f0) * 0.4 * pow(1 - saturate(dot(n, v)), 5) * (1 - r)) * lerp(0.12, 0.55, smoothstep(0.35, 0.9, rh)) * ao;\n"
    "  c += tEmis.Sample(smp, i.uv).rgb * 2.5;\n"
    "  return float4(c * 0.55, key.w > 0 ? alb.a : 1); }\n";

typedef HRESULT(WINAPI* Compile_t)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
static ID3D11Buffer *g_vb[NMESH], *g_ib[NMESH], *g_cbBones, *g_cbView;
static ID3D11InputLayout* g_il[NMESH];
static ID3D11ShaderResourceView* g_srv[NMAT][5];
static ID3D11VertexShader* g_vs;
static ID3D11PixelShader* g_ps;
static ID3D11SamplerState* g_smp;

static ID3D11ShaderResourceView* Solid(ID3D11Device* dev, unsigned rgba) {
    D3D11_TEXTURE2D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA sd = {&rgba, 4, 0};
    ID3D11Texture2D* t = NULL;
    ID3D11ShaderResourceView* v = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, &sd, &t))) {
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)t, NULL, &v);
        ID3D11Texture2D_Release(t);
    }
    return v;
}

// Pack file: u32 size, then square BC mips from the largest down to 256 (4 or 8 bits per texel).
static ID3D11ShaderResourceView* MakeTexture(ID3D11Device* dev, const BYTE* d, DWORD size, int slot) {
    static const DXGI_FORMAT fmt[5] = {DXGI_FORMAT_BC1_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB,
                                       DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB};
    if (!d || size < 5) return NULL;
    for (UINT s = 4096, alt = 0; s >= 256; s >>= alt, alt ^= 1) {
        // bytes per 4x4 block; a base colour with transparency (the decals) is BC3 instead of BC1
        int bytes = slot == 1 || slot == 2 || (slot == 0 && alt) ? 16 : 8;
        DWORD total = 0;
        int mips = 0;
        for (UINT q = s; q >= 256; q >>= 1, mips++) total += (q / 4) * (q / 4) * bytes;
        if (total != size - 4) continue;
        D3D11_SUBRESOURCE_DATA sd[8] = {0};
        const BYTE* p = d + 4;
        for (int k = 0; k < mips; k++) {
            UINT q = s >> k;
            sd[k].pSysMem = p;
            sd[k].SysMemPitch = q / 4 * bytes;
            p += (q / 4) * (q / 4) * bytes;
        }
        D3D11_TEXTURE2D_DESC td = {s, s, mips, 1, slot == 0 && bytes == 16 ? DXGI_FORMAT_BC3_UNORM_SRGB : fmt[slot], {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ID3D11Texture2D* t = NULL;
        ID3D11ShaderResourceView* v = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, sd, &t))) {
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)t, NULL, &v);
            ID3D11Texture2D_Release(t);
        }
        return v;
    }
    return NULL;
}

int Jack_Ready(ID3D11Device* dev) {
    if (g_state == 3) return g_posed;
    if (g_state != 2) return 0;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    Compile_t compile = dc ? (Compile_t)GetProcAddress(dc, "D3DCompile") : NULL;
    ID3DBlob *v = NULL, *p = NULL, *err = NULL;
    if (!compile || FAILED(compile(kHlsl, sizeof(kHlsl) - 1, "jack", NULL, NULL, "vs", "vs_4_0", 0, 0, &v, &err)) ||
        FAILED(compile(kHlsl, sizeof(kHlsl) - 1, "jack", NULL, NULL, "ps", "ps_4_0", 0, 0, &p, &err))) {
        g_log("jack: shader failed: %s", err ? (char*)ID3D10Blob_GetBufferPointer(err) : "no compiler");
        g_state = -1;
        return 0;
    }
    int ok = 1, tex = 0;
    ok &= SUCCEEDED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), NULL, &g_vs));
    ok &= SUCCEEDED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), NULL, &g_ps));
    for (int m = 0; m < (int)NMESH; m++) {
        const JackMesh* k = &kJackMesh[m];
        D3D11_BUFFER_DESC bd = {k->nv * k->stride, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA sd = {g_geo + k->vb, 0, 0};
        ok &= SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, &sd, &g_vb[m]));
        bd.ByteWidth = k->ni * 2;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        sd.pSysMem = g_geo + k->ib;
        ok &= SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, &sd, &g_ib[m]));
        D3D11_INPUT_ELEMENT_DESC el[6] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, k->uv, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, k->nrm, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TANGENT", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, k->tan, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, k->bi, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"BLENDWEIGHT", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, k->bw, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        ok &= SUCCEEDED(ID3D11Device_CreateInputLayout(dev, el, 6, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), &g_il[m]));
    }
    D3D11_BUFFER_DESC cb = {NBONE * 48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ok &= SUCCEEDED(ID3D11Device_CreateBuffer(dev, &cb, NULL, &g_cbBones));
    cb.ByteWidth = 64;
    ok &= SUCCEEDED(ID3D11Device_CreateBuffer(dev, &cb, NULL, &g_cbView));
    D3D11_SAMPLER_DESC sd = {D3D11_FILTER_ANISOTROPIC, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP,
                             D3D11_TEXTURE_ADDRESS_WRAP, 0, 4, D3D11_COMPARISON_NEVER, {0}, 0, D3D11_FLOAT32_MAX};
    ok &= SUCCEEDED(ID3D11Device_CreateSamplerState(dev, &sd, &g_smp));
    static const unsigned fallback[5] = {0xffb0b0b0, 0xff008080, 0x60202020, 0xffffffff, 0xff000000};
    for (int m = 0; m < NMAT; m++)
        for (int k = 0; k < 5; k++) {
            g_srv[m][k] = MakeTexture(dev, g_texData[m][k], g_texSize[m][k], k);
            if (g_srv[m][k]) tex++;
            else g_srv[m][k] = Solid(dev, fallback[k]);
            free(g_texData[m][k]);
            g_texData[m][k] = NULL;
        }
    free(g_geo);
    g_geo = NULL;
    ID3D10Blob_Release(v);
    ID3D10Blob_Release(p);
    g_log("jack: %s (%d textures)", ok ? "model ready" : "GPU resources failed", tex);
    g_state = ok ? 3 : -1;
    return ok && g_posed;
}

// ------------------------------------------------------------------ pose
// Everything here is in "engine-handed" tracking space: x left, y up, z forward (OVR rotated half a
// turn about y), which is how the model is authored. D = rotation away from the rest pose.
static void FlipP(float* o, const float* p) { o[0] = -p[0]; o[1] = p[1]; o[2] = -p[2]; }
static void FlipQ(float* o, const float* q) { o[0] = -q[0]; o[1] = q[1]; o[2] = -q[2]; o[3] = q[3]; }

void Jack_Hide(int who) { g_shown[who] = 0; }
void Jack_SetPose(int who, const JackPose* in, double now) {
    if (g_state < 2) return;
    float (*skinR)[9] = g_skinR[who], (*skinT)[3] = g_skinT[who];
    static float D[NBONE][9], P[NBONE][3];
    static char fixed[NBONE];
    static float bodyFs[JACKS][3], curls[JACKS][2][3];
    static double lasts[JACKS];
    float *bodyF = bodyFs[who], (*curl)[3] = curls[who];
    float bend[NBONE] = {0};
    float eye[3], hq[4], H[9], U[3], F[3], X[3], B[9], v[3];
    FlipP(eye, in->headP);
    FlipQ(hq, in->headQ);
    QToM(H, hq);
    FlipP(U, in->up);
    if (Norm(U) < 0.5f) { U[0] = 0; U[1] = 1; U[2] = 0; }
    float hf[3] = {H[2], H[5], H[8]}, hu[3] = {H[1], H[4], H[7]};
    // the body turns with the head's heading, a little behind it
    Mad(F, hf, U, -Dot(hf, U));
    if (Norm(F) < 0.25f) { Mad(F, hu, U, -Dot(hu, U)); if (Dot(hf, U) > 0) { F[0] = -F[0]; F[1] = -F[1]; F[2] = -F[2]; } Norm(F); }
    float dt = (float)(now - lasts[who]);
    lasts[who] = now;
    if (dt > 0 && dt < 0.5f && Dot(bodyF, bodyF) > 0.5f) {
        // angle from the head's heading back to where the body was, shrinking; never more than 55 deg
        float old[3], side[3];
        Mad(old, bodyF, U, -Dot(bodyF, U));
        if (Norm(old) > 1e-3f) {
            Cross(side, U, F);
            float ang = atan2f(Dot(old, side), Dot(old, F)) * expf(-dt * 6.0f);
            ang = fmaxf(-0.96f, fminf(0.96f, ang));
            for (int i = 0; i < 3; i++) F[i] = F[i] * cosf(ang) + side[i] * sinf(ang);
        }
    }
    memcpy(bodyF, F, 12);
    float ck = dt > 0 && dt < 0.5f ? 1 - expf(-dt * 18.0f) : 1;   // smooth the 30 Hz packets
    for (int s = 0; s < 2; s++) {
        for (int k = 0; k < 3; k++) curl[s][k] += (in->curl[s][k] - curl[s][k]) * ck;
        for (int k = 0; k < 14; k++) bend[kFinger[s][k]] = kBend[k] * curl[s][k < 3 ? 0 : k < 12 ? 1 : 2] * 0.01745329f;
    }
    Cross(X, U, F);
    for (int i = 0; i < 3; i++) { B[i * 3] = X[i]; B[i * 3 + 1] = U[i]; B[i * 3 + 2] = F[i]; }

    // the headset sits in front of and above the head joint
    static const float eyeOff[3] = {0, 0.065f, 0.095f};
    float headJ[3], T[3];
    MVec(v, H, eyeOff);
    Sub(headJ, eye, v);
    MVec(v, B, g_restP[B_HEAD]);
    Sub(T, headJ, v);

    memset(fixed, 0, sizeof(fixed));
#define SETD(i) (fixed[i] |= 1, D[i])
#define SETP(i) (fixed[i] |= 2, P[i])
    memcpy(SETD(B_HEAD), H, 36);
    memcpy(SETP(B_HEAD), headJ, 12);
    MLerp(SETD(B_NECK1), B, H, 0.25f);
    MLerp(SETD(B_NECK2), B, H, 0.6f);

    for (int s = 0; s < 2; s++) {
        const int* k = kSide[s];
        float sg = s ? -1.0f : 1.0f, cq[4], C[9], Rt[9], hp[3], W[3], S[3], E[3], pole[3];
        // hand: the skeleton has a joint for where the controller sits in the hand
        FlipP(hp, in->handP[s]);
        FlipQ(cq, in->handQ[s]);
        QToM(C, cq);
        QToM(Rt, g_restQ[k[4]]);
        MTrans(Rt, Rt);
        float* Dh = SETD(k[3]);
        MMul(Dh, C, Rt);
        Sub(v, g_restP[k[4]], g_restP[k[3]]);
        MVec(v, Dh, v);
        Sub(W, hp, v);
        // arm: two bones from the shoulder to the wrist, elbow down and out
        MVec(v, B, g_restP[k[1]]);
        Mad(S, T, v, 1);
        float a[3], b[3], l1, l2, d[3];
        Sub(a, g_restP[k[2]], g_restP[k[1]]);
        Sub(b, g_restP[k[3]], g_restP[k[2]]);
        l1 = sqrtf(Dot(a, a)); l2 = sqrtf(Dot(b, b));
        Sub(d, W, S);
        float dist = Norm(d), reach = l1 + l2 - 0.004f;
        if (dist > reach) {   // let the shoulder follow a little, then stop
            float give = fminf(dist - reach, 0.09f);
            Mad(S, S, d, give);
            memcpy(SETP(k[0]), S, 12);
            MVec(v, B, g_restP[k[0]]); Mad(v, T, v, 1); Mad(P[k[0]], v, d, give);
            if (dist - give > reach) Mad(W, S, d, reach);
            dist = reach;
        }
        if (dist < 0.12f) { dist = 0.12f; Mad(W, S, d, dist); }
        for (int i = 0; i < 3; i++) pole[i] = -U[i] + X[i] * sg * 0.55f - F[i] * 0.35f;
        Mad(pole, pole, d, -Dot(pole, d));
        if (Norm(pole) < 1e-3f) { Mad(pole, F, d, -Dot(F, d)); Norm(pole); }
        float along = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist), h = sqrtf(fmaxf(0, l1 * l1 - along * along));
        for (int i = 0; i < 3; i++) E[i] = S[i] + d[i] * along + pole[i] * h;
        float n0[3], n1[3], x0[3], x1[3], y0[3], y1[3];
        memcpy(x0, a, 12); Norm(x0);
        memcpy(y0, b, 12); Norm(y0);
        Cross(n0, x0, y0); Norm(n0);
        Sub(x1, E, S); Norm(x1);
        Sub(y1, W, E); Norm(y1);
        Cross(n1, d, pole); Norm(n1);          // elbow is on the pole side of the line
        for (int i = 0; i < 3; i++) n1[i] = -n1[i];
        FrameRot(SETD(k[1]), x0, n0, x1, n1);
        FrameRot(SETD(k[2]), y0, n0, y1, n1);
        memcpy(SETP(k[1]), S, 12);
        memcpy(SETP(k[2]), E, 12);
        memcpy(SETP(k[3]), W, 12);
        // half of the wrist's twist about the forearm goes to the middle of the forearm
        float rel[9], q[4], Dt[9];
        MTrans(rel, D[k[2]]);
        MMul(rel, rel, Dh);                    // in the rest pose's axes
        MToQ(q, rel);
        float tw = Dot(q, y0), w = q[3], l = sqrtf(tw * tw + w * w);
        if (l > 1e-4f) {
            if (w < 0) { tw = -tw; w = -w; }
            float ang = atan2f(tw, w);         // half the twist angle: exactly the half we want
            float hs = sinf(ang / 2), qt[4] = {y0[0] * hs, y0[1] * hs, y0[2] * hs, cosf(ang / 2)};
            QToM(Dt, qt);
            MMul(SETD(k[6]), D[k[2]], Dt);
        }
        // legs: relaxed, trailing a little, as in zero g
        float R[9];
        RotX(R, s ? -14.0f : -8.0f); MMul(SETD(k[7]), B, R);
        RotX(R, s ? 24.0f : 14.0f); MMul(SETD(k[8]), B, R);
        RotX(R, s ? 42.0f : 32.0f); MMul(SETD(k[9]), B, R);
    }
    for (int i = 0; i < NBONE; i++) {
        int p = g_parent[i];
        if (!(fixed[i] & 1)) memcpy(D[i], p < 0 ? B : D[p], 36);
        if (bend[i] != 0) {
            float m[9], hs = sinf(-bend[i] / 2);
            QToM(m, g_restQ[i]);
            float qb[4] = {m[2] * hs, m[5] * hs, m[8] * hs, cosf(bend[i] / 2)};
            QToM(m, qb);
            MMul(D[i], D[i], m);
        }
        if (!(fixed[i] & 2)) {
            float r[3];
            if (p < 0) { MVec(r, B, g_restP[i]); Mad(P[i], T, r, 1); }
            else { Sub(r, g_restP[i], g_restP[p]); MVec(r, D[p], r); Mad(P[i], P[p], r, 1); }
        }
        // rest model space -> OVR tracking space (flip x and z back)
        float r[3];
        MVec(r, D[i], g_restP[i]);
        Sub(r, P[i], r);
        for (int c = 0; c < 3; c++) { skinR[i][c] = -D[i][c]; skinR[i][3 + c] = D[i][3 + c]; skinR[i][6 + c] = -D[i][6 + c]; }
        skinT[i][0] = -r[0]; skinT[i][1] = r[1]; skinT[i][2] = -r[2];
    }
    g_shown[who] = 1;
    g_posed = 1;
}

// ------------------------------------------------------------------ draw
static void DrawOne(int who, ID3D11DeviceContext* ctx, const float eyeP[3], const float eyeQ[4], const float proj[4], float zn, float zf) {
    static float bones[NBONE][12];
    float V[9];
    QToM(V, eyeQ);
    MTrans(V, V);
    for (int i = 0; i < NBONE; i++) {
        float R[9], t[3];
        MMul(R, V, g_skinR[who][i]);
        Sub(t, g_skinT[who][i], eyeP);
        MVec(t, V, t);
        for (int r = 0; r < 3; r++) { memcpy(bones[i] + r * 4, R + r * 3, 12); bones[i][r * 4 + 3] = t[r]; }
    }
    // light from above and ahead of the room, in eye space
    float key[3] = {0.35f, 0.85f, 0.4f}, up[3] = {0, 1, 0};
    Norm(key);
    MVec(key, V, key);
    MVec(up, V, up);
    float cb[16] = {proj[0], proj[1], proj[2], proj[3], zf / (zn - zf), zn * zf / (zn - zf), 0, 0,
                    key[0], key[1], key[2], 0, up[0], up[1], up[2], 0};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)g_cbBones, 0, NULL, bones, 0, 0);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)g_cbView, 0, NULL, cb, 0, 0);
    ID3D11Buffer* cbs[2] = {g_cbBones, g_cbView};
    ID3D11DeviceContext_VSSetShader(ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 2, cbs);
    ID3D11DeviceContext_PSSetShader(ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 2, cbs);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &g_smp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (int n = 0; n <= (int)NPART; n++) {   // the decals (material 0) go last, blended
        int i = n < (int)NPART ? n : DECAL_PART;
        if (n == DECAL_PART) continue;
        const JackPart* p = &kJackPart[i];
        if (n == (int)NPART) {
            cb[11] = 1;
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)g_cbView, 0, NULL, cb, 0, 0);
        }
        UINT stride = kJackMesh[p->mesh].stride, off = 0;
        ID3D11DeviceContext_IASetInputLayout(ctx, g_il[p->mesh]);
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &g_vb[p->mesh], &stride, &off);
        ID3D11DeviceContext_IASetIndexBuffer(ctx, g_ib[p->mesh], DXGI_FORMAT_R16_UINT, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 5, g_srv[p->mat]);
        ID3D11DeviceContext_DrawIndexed(ctx, p->count, p->start, 0);
    }
}
void Jack_Draw(ID3D11DeviceContext* ctx, const float eyeP[3], const float eyeQ[4], const float proj[4], float zn, float zf) {
    for (int k = 0; k < JACKS; k++) if (g_shown[k]) DrawOne(k, ctx, eyeP, eyeQ, proj, zn, zf);
}
