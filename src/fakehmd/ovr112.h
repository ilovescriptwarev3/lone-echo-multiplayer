// LibOVR 1.12 types used by Lone Echo (64-bit layouts).
// Sizes verified against the shim compiled into loneecho.exe:
//   ovrTrackingState 0x138, ovrHmdDesc 0x108, ovrInputState 0x78, ovrEyeRenderDesc 0x38.
#pragma once
#include <stdint.h>

typedef int32_t ovrResult;
typedef char ovrBool;
typedef struct ovrHmdStruct* ovrSession;
typedef struct ovrTextureSwapChainData* ovrTextureSwapChain;
typedef struct ovrMirrorTextureData* ovrMirrorTexture;

#define ovrSuccess 0
#define ovrError_NotInitialized (-1004)
#define ovrError_InvalidParameter (-1005)
#define ovrError_Unsupported (-1009)

typedef struct { int x, y; } ovrVector2i;
typedef struct { int w, h; } ovrSizei;
typedef struct { ovrVector2i Pos; ovrSizei Size; } ovrRecti;
typedef struct { float x, y, z, w; } ovrQuatf;
typedef struct { float x, y; } ovrVector2f;
typedef struct { float x, y, z; } ovrVector3f;
typedef struct { ovrQuatf Orientation; ovrVector3f Position; } ovrPosef;  // 28
typedef struct { float UpTan, DownTan, LeftTan, RightTan; } ovrFovPort;

typedef struct __declspec(align(8)) {
    ovrPosef ThePose;                // 0
    ovrVector3f AngularVelocity;     // 28
    ovrVector3f LinearVelocity;      // 40
    ovrVector3f AngularAcceleration; // 52
    ovrVector3f LinearAcceleration;  // 64
    char pad0[4];                    // 76
    double TimeInSeconds;            // 80
} ovrPoseStatef;                     // 88

typedef struct __declspec(align(8)) {
    ovrPoseStatef HeadPose;          // 0
    unsigned int StatusFlags;        // 88
    char pad0[4];
    ovrPoseStatef HandPoses[2];      // 96
    unsigned int HandStatusFlags[2]; // 272
    ovrPosef CalibratedOrigin;       // 280
} ovrTrackingState;                  // 312

typedef struct __declspec(align(8)) {
    int Type;                        // 0
    char pad0[4];
    char ProductName[64];            // 8
    char Manufacturer[64];           // 72
    short VendorId;                  // 136
    short ProductId;                 // 138
    char SerialNumber[24];           // 140
    short FirmwareMajor;             // 164
    short FirmwareMinor;             // 166
    unsigned int AvailableHmdCaps;   // 168
    unsigned int DefaultHmdCaps;
    unsigned int AvailableTrackingCaps;
    unsigned int DefaultTrackingCaps;
    ovrFovPort DefaultEyeFov[2];     // 184
    ovrFovPort MaxEyeFov[2];         // 216
    ovrSizei Resolution;             // 248
    float DisplayRefreshRate;        // 256
    char pad1[4];
} ovrHmdDesc;                        // 264

typedef struct {
    int Eye;
    ovrFovPort Fov;
    ovrRecti DistortedViewport;
    ovrVector2f PixelsPerTanAngleAtCenter;
    ovrVector3f HmdToEyeOffset;
} ovrEyeRenderDesc;                  // 56

typedef struct __declspec(align(8)) {
    double TimeInSeconds;            // 0
    unsigned int Buttons;            // 8
    unsigned int Touches;            // 12
    float IndexTrigger[2];           // 16
    float HandTrigger[2];            // 24
    ovrVector2f Thumbstick[2];       // 32
    int ControllerType;              // 48
    float IndexTriggerNoDeadzone[2]; // 52
    float HandTriggerNoDeadzone[2];  // 60
    ovrVector2f ThumbstickNoDeadzone[2]; // 68
    float IndexTriggerRaw[2];        // 84
    float HandTriggerRaw[2];         // 92
    ovrVector2f ThumbstickRaw[2];    // 100
} ovrInputState;                     // 120

typedef struct {
    ovrBool IsVisible, HmdPresent, HmdMounted, DisplayLost, ShouldQuit, ShouldRecenter;
} ovrSessionStatus;                  // 1.12: 6 bools

typedef struct {
    int Type;          // ovrTextureType
    int Format;        // ovrTextureFormat
    int ArraySize;
    int Width;
    int Height;
    int MipLevels;
    int SampleCount;
    ovrBool StaticImage;
    unsigned int MiscFlags;
    unsigned int BindFlags;
} ovrTextureSwapChainDesc;           // 40

typedef struct {
    int Format;
    int Width;
    int Height;
    unsigned int MiscFlags;
} ovrMirrorTextureDesc;

typedef struct __declspec(align(8)) { int Type; unsigned Flags; } ovrLayerHeader;

typedef struct __declspec(align(8)) {
    ovrLayerHeader Header;               // 0
    ovrTextureSwapChain ColorTexture[2]; // 8
    ovrRecti Viewport[2];                // 24
    ovrFovPort Fov[2];                   // 56
    ovrPosef RenderPose[2];              // 88
    double SensorSampleTime;             // 144
} ovrLayerEyeFov;

typedef struct { unsigned int TrackerFlags; ovrPosef Pose; ovrPosef LeveledPose; char pad0[4]; } ovrTrackerPose;
typedef struct { float FrustumHFovInRadians, FrustumVFovInRadians, FrustumNearZInMeters, FrustumFarZInMeters; } ovrTrackerDesc;
typedef struct { int SampleRateHz, SampleSizeInBytes, QueueMinSizeToAvoidStarvation, SubmitMinSamples, SubmitMaxSamples, SubmitOptimalSamples; } ovrTouchHapticsDesc;
typedef struct { ovrBool IsTriggering; char pad[3]; float ClosestDistance; ovrVector3f ClosestPoint; ovrVector3f ClosestPointNormal; } ovrBoundaryTestResult;
typedef struct { int Result; char ErrorString[512]; } ovrErrorInfo;
typedef struct { char Reserved[8]; } ovrGraphicsLuid;

// enums
#define ovrHmd_CV1 14
#define ovrControllerType_LTouch 0x01
#define ovrControllerType_RTouch 0x02
#define ovrControllerType_Touch 0x03
#define ovrTrackedDevice_HMD 0x0001
#define ovrTrackedDevice_LTouch 0x0002
#define ovrTrackedDevice_RTouch 0x0004
#define ovrLayerType_EyeFov 1
#define ovrLayerType_EyeFovDepth 2
#define ovrTextureMisc_DX_Typeless 0x0001
#define ovrTextureMisc_AllowGenerateMips 0x0002
#define ovrTextureBind_DX_RenderTarget 0x0001
#define ovrTextureBind_DX_UnorderedAccess 0x0002
#define ovrTextureBind_DX_DepthStencil 0x0004

// buttons / touches
#define ovrButton_A 0x00000001
#define ovrButton_B 0x00000002
#define ovrButton_RThumb 0x00000004
#define ovrButton_X 0x00000100
#define ovrButton_Y 0x00000200
#define ovrButton_LThumb 0x00000400
#define ovrButton_Enter 0x00100000
#define ovrTouch_RIndexTrigger 0x00000010
#define ovrTouch_LIndexTrigger 0x00001000
#define ovrTouch_RThumbRest 0x00000008
#define ovrTouch_LThumbRest 0x00000800
#define ovrTouch_RIndexPointing 0x00000020
#define ovrTouch_LIndexPointing 0x00002000
#define ovrTouch_RThumbUp 0x00000040
#define ovrTouch_LThumbUp 0x00004000
