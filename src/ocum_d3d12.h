// src/ocum_d3d12.h — Next-gen Deferred 3D Depth-Projected Volumetric Fluid Renderer for OStimGTA (OCum v7.0).
//
// True RAGE9 / GTA VI Pre-DoF Linear HDR Engine Integration:
//   - Intercepts GTA VI's live D3D12 Enhanced Barriers (`ID3D12GraphicsCommandList7::Barrier`) to locate the
//     exact Post-DLSS-RR / Pre-Depth-of-Field Linear HDR Scene Color target (`R16G16B16A16_FLOAT`, `RENDER_TARGET`)
//     right before the DoF/Bloom PostFX command list executes in `ExecuteCommandLists`!
//   - Splits `ExecuteCommandLists` cleanly at the command-list boundary (ZERO game CL state interference!),
//     copies the non-swapchain HDR Scene Color (`CopyResource` — 100% Streamline DLSS-G safe!), binds:
//       * t0 = Live hardware D32_FLOAT scene depth (`1280x720 R32G8X24_TYPELESS`, direct zero-copy SRV)
//       * t1 = Live Linear HDR lit scene color copy (`1920x1080 R16G16B16A16_FLOAT` — Snell refraction + real shadows!)
//       * t2 = Live GBuffer Diffuse Albedo (`1280x720 R8G8B8A8_UNORM_SRGB`, zero-barrier `GENERIC_READ`!)
//     and renders OCum fluid directly into GTA VI's Linear HDR Scene Color buffer (RGB-only write mask so
//     GTA VI's Alpha/CoC channel stays 100% untouched!).
//   - Result: GTA VI's own native Depth of Field (Autofocus / Bokeh), Bloom, Auto-Exposure, ACES Filmic
//     Tonemapping, HUD/UI layering, AND Streamline DLSS-G Frame Generation apply natively to OCum fluid,
//     while real cascaded sun shadows, RTGI, hair/nose/building shadows, neon & indoor lights transfer 1:1
//     from `HDR_LitScene / GBuffer_Albedo`!
//   - Automatic graceful fallback to Streamline-safe `Present` Mode B if the Pre-DoF HDR target is unavailable.
#pragma once

#if !defined(OSTIM_PENGVIN)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "ocum_fluid_shader.h"

namespace ostim::ocum_gfx {

static constexpr int kFrameRingCount = 8;

// Camera state published by scriptMain or refreshed at 80+ FPS from RAGE9 Render-Thread grcViewport
struct FluidCamState {
    float pos[3]   = {};
    float right[3] = {1.0f, 0.0f, 0.0f};
    float up[3]    = {0.0f, 0.0f, 1.0f};
    float fwd[3]   = {0.0f, 1.0f, 0.0f};
    float fovDeg   = 55.0f;
    float nearClip = 0.15f;
    float farClip  = 10000.0f;
    float aspect   = 0.0f;   // 0 = fallback to W/H; >0 = exact grcViewport aspect (ultrawide/DRS!)
    float shearX   = 0.0f;   // exact grcViewport m_Projection[2][0] (TAA/DLSS sub-pixel jitter X)
    float shearY   = 0.0f;   // exact grcViewport m_Projection[2][1] (TAA/DLSS sub-pixel jitter Y)
    bool  valid    = false;
};

// Per-primitive metadata for 80+ FPS zero-lag OBB & hanging-filament bone-lock refresh inside D3D12 hook
struct FluidPrimSyncMeta {
    int8_t  actorSlotIdx   = -1;   // skeleton_engine actor slot (0..3), -1 = no live sync
    int8_t  zoneIdx        = -1;   // 0..12 CumZone (incl. 10=RightThigh, 11=Vulva, 12=Perineum)
    uint8_t invertNormal   = 0;
    uint8_t isHair         = 0;
    uint8_t isHangingKind2 = 0;    // 1 = Kind 2 hanging creampie filament anchored to live zoneIdx (Vulva) pos!
    float   baseFwdOff     = 0.0f; // zone base forward offset (meters; overridden by live faceFwd for Face)
    float   baseUpOff      = 0.0f; // zone base up offset (meters)
    float   localAnchorT   = 0.0f; // OBB center offset along zone T (meters, incl. mid-drip shift)
    float   localAnchorB   = 0.0f; // OBB center offset along zone B (meters, incl. mid-drip shift)
    float   localAnchorN   = 0.0f; // OBB center offset along zone N (meters, curved surface + shift)
    float   locT[3]        = {1.0f, 0.0f, 0.0f}; // OBB right axis expressed in (zoneT, zoneB, zoneN) (or hangRelA for Kind 2)
    float   locB[3]        = {0.0f, 1.0f, 0.0f}; // OBB up axis expressed in (zoneT, zoneB, zoneN)    (or hangRelB for Kind 2)
    float   locN[3]        = {0.0f, 0.0f, 1.0f}; // OBB normal axis expressed in (zoneT, zoneB, zoneN)
    float   jawWeight      = 0.0f; // 0..1 lower-lip/chin jaw-tracking weight
    float   spawnMouthOpen = 0.0f; // mouthOpen01 at impact time
};

using PresentSyncFn  = void(*)(FluidFrameCB& ioCB, FluidCamState& ioCam, const FluidPrimSyncMeta* meta, int& ioPrimCount, uint64_t recordedRtSeq);
using QueryRtSeqFn   = uint64_t(*)();

// Exact double-precision 4x4 matrix inverse (matches HLSL column-major mul(float4(wp,1), M))
inline bool invert4x4(const float m[16], float out[16]) {
    double inv[16];
    double a[16];
    for (int i = 0; i < 16; ++i) a[i] = static_cast<double>(m[i]);

    inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];

    inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];

    inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
    inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
    inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];

    inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
    inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
    inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];

    const double det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
    if (std::fabs(det) < 1e-14) return false;
    const double invDet = 1.0 / det;
    for (int i = 0; i < 16; ++i) out[i] = static_cast<float>(inv[i] * invDet);
    return true;
}

// Builds exact HLSL column-major CAMERA-RELATIVE viewProj & invViewProj (origin at camPos -> 0,0,0 on GPU!).
// Eliminates IEEE-754 float32 cancellation error at large GTA VI world coords (16,000x higher normal/depth precision!),
// and includes exact grcViewport aspect + TAA/DLSS sub-pixel shear/jitter matching RAGE9's projection bit-for-bit!
inline bool buildViewProjAndInvCameraRelative(const FluidCamState& cam, float fbAspect, bool reversedZ,
                                              float outVP[16], float outInvVP[16]) {
    const float aspect = (std::isfinite(cam.aspect) && cam.aspect >= 0.45f && cam.aspect <= 5.5f)
                             ? cam.aspect
                             : fbAspect;
    if (!cam.valid || aspect < 0.3f || aspect > 6.0f) return false;
    const float fovDeg = std::clamp(cam.fovDeg, 8.0f, 145.0f);
    const float tanHalfY = std::tan(fovDeg * 0.5f * (3.14159265358979323846f / 180.0f));
    const float tanHalfX = tanHalfY * aspect;
    if (tanHalfY <= 1e-4f || tanHalfX <= 1e-4f) return false;

    const float cotX = 1.0f / tanHalfX;
    const float cotY = 1.0f / tanHalfY;
    const float shX  = (std::isfinite(cam.shearX) && std::fabs(cam.shearX) < 0.25f) ? cam.shearX : 0.0f;
    const float shY  = (std::isfinite(cam.shearY) && std::fabs(cam.shearY) < 0.25f) ? cam.shearY : 0.0f;

    const float nearZ = std::clamp(cam.nearClip, 0.005f, 5.0f);
    const float farZ  = std::max(nearZ + 50.0f, std::clamp(cam.farClip, 50.0f, 200000.0f));

    // Standard-Z: near -> 0, far -> 1; Reversed-Z (RAGE 9): near -> 1, far -> 0
    const float zA = reversedZ ? (-nearZ / (farZ - nearZ))         : ( farZ / (farZ - nearZ));
    const float zB = reversedZ ? ( nearZ * farZ / (farZ - nearZ))  : (-nearZ * farZ / (farZ - nearZ));

    // In RAGE9 grcViewport::RegenerateMatrices (0x04FA2370):
    //   z_view = -dot(p, fwd), clip.x = cotX*x_view + shearX*z_view = cotX*x_view - shearX*dot(p, fwd)
    //   clip.y = cotY*y_view + shearY*z_view = cotY*y_view - shearY*dot(p, fwd), clip.w = +dot(p, fwd)
    outVP[0]  = cam.right[0] * cotX - cam.fwd[0] * shX;
    outVP[1]  = cam.right[1] * cotX - cam.fwd[1] * shX;
    outVP[2]  = cam.right[2] * cotX - cam.fwd[2] * shX;
    outVP[3]  = 0.0f;
    outVP[4]  = cam.up[0] * cotY - cam.fwd[0] * shY;
    outVP[5]  = cam.up[1] * cotY - cam.fwd[1] * shY;
    outVP[6]  = cam.up[2] * cotY - cam.fwd[2] * shY;
    outVP[7]  = 0.0f;
    outVP[8]  = cam.fwd[0] * zA;       outVP[9]  = cam.fwd[1] * zA;       outVP[10] = cam.fwd[2] * zA;       outVP[11] = zB;
    outVP[12] = cam.fwd[0];            outVP[13] = cam.fwd[1];            outVP[14] = cam.fwd[2];            outVP[15] = 0.0f;

    return invert4x4(outVP, outInvVP);
}

// ============================================================================
//  Dynamic D3D12 / DXGI / D3DCompiler Function Pointers & Enhanced Barrier ABI
// ============================================================================
using PFN_D3D12CreateDevice           = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
using PFN_CreateDXGIFactory1          = HRESULT(WINAPI*)(REFIID, void**);
using PFN_D3DCompile                  = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

using PFN_Present               = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_ResizeBuffers         = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using PFN_ExecuteCommandLists   = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using PFN_CmdListReset          = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using PFN_CmdListCopyResource   = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*);
using PFN_CmdListRSSetViewports = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_VIEWPORT*);
using PFN_CmdListResourceBarrier= void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
using PFN_CmdListClearDSV       = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, const D3D12_RECT*);

// Verified DirectX 12 Enhanced Barriers ABI (ID3D12GraphicsCommandList7::Barrier @ vtable[80])
static constexpr uint32_t kEnhSyncAll          = 0x1u;
static constexpr uint32_t kEnhSyncPixelShading = 0x10u;
static constexpr uint32_t kEnhSyncRenderTarget = 0x40u;
static constexpr uint32_t kEnhSyncCopy         = 0x200u;

static constexpr uint32_t kEnhAccRenderTarget  = 0x8u;
static constexpr uint32_t kEnhAccUAV           = 0x10u;
static constexpr uint32_t kEnhAccDepthWrite    = 0x20u;
static constexpr uint32_t kEnhAccShaderRes     = 0x80u;
static constexpr uint32_t kEnhAccCopyDest      = 0x400u;
static constexpr uint32_t kEnhAccCopySource    = 0x800u;
static constexpr uint32_t kEnhAccGenericRead   = 0x880u; // SHADER_RESOURCE | COPY_SOURCE (matches RAGE9!)

static constexpr uint32_t kEnhLayUndefined     = 0xFFFFFFFFu;
static constexpr uint32_t kEnhLayCommon        = 0u;
static constexpr uint32_t kEnhLayGenericRead   = 1u;
static constexpr uint32_t kEnhLayRenderTarget  = 2u;
static constexpr uint32_t kEnhLayUAV           = 3u;
static constexpr uint32_t kEnhLayDepthWrite    = 4u;
static constexpr uint32_t kEnhLayDepthRead     = 5u;
static constexpr uint32_t kEnhLayShaderRes     = 6u;
static constexpr uint32_t kEnhLayCopySource    = 7u;
static constexpr uint32_t kEnhLayCopyDest      = 8u;

struct D3D12BarrierSubresRange {
    uint32_t IndexOrFirstMipLevel;
    uint32_t NumMipLevels;
    uint32_t FirstArraySlice;
    uint32_t NumArraySlices;
    uint32_t FirstPlane;
    uint32_t NumPlanes;
};
struct D3D12TexBarrier {
    uint32_t                SyncBefore;
    uint32_t                SyncAfter;
    uint32_t                AccessBefore;
    uint32_t                AccessAfter;
    uint32_t                LayoutBefore;
    uint32_t                LayoutAfter;
    ID3D12Resource*         pResource;
    D3D12BarrierSubresRange Subresources;
    uint32_t                Flags;
};
struct D3D12BarGroup {
    uint32_t Type; // 0=GLOBAL, 1=TEXTURE, 2=BUFFER
    uint32_t NumBarriers;
    union {
        const void*            pGlobalBarriers;
        const D3D12TexBarrier* pTextureBarriers;
        const void*            pBufferBarriers;
    };
};
using PFN_CmdListEnhBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT32, const D3D12BarGroup*);

// Process-persistent, ViceHook Insert-reload-safe COM vtable relay stub (64 bytes = 1 cache line).
// Why this is required: D3D12Core Agility SDK memcpy's the shared .data CL vtable (e.g. 0x45A720)
// into per-instance embedded heap vtables ([cl + 0x5D8]). Routing vtable slots through this
// process-persistent page guarantees:
//   1. When OStimGTA.asi is loaded: 4-instruction (~1ns) tail-jump to live hook function.
//   2. When OStimGTA.asi unloads: activeHook is atomically nulled -> stub seamlessly tail-jumps
//      straight to origFn (zero dangling pointers in live heap CLs, zero crash on Insert reload!).
//   3. When OStimGTA.asi reloads: rediscovers page via env var and atomically rebinds activeHook!
enum OcD3D12StubSlot : int {
    kStubPresent           = 0,
    kStubResizeBuffers     = 1,
    kStubExecCmdLists      = 2,
    kStubCmdReset          = 3,
    kStubCmdCopyRes        = 4,
    kStubCmdRSSetVps       = 5,
    kStubCmdUmdRSSetVps    = 6,
    kStubCmdBarrier        = 7,
    kStubCmdClearDSV       = 8,
    kStubCmdEnhBarrier     = 9,
    kStubCmdUmdCopyRes     = 10,
    kStubCmdUmdBarrier     = 11,
    kStubCmdUmdClearDSV    = 12,
    kStubCmdUmdEnhBarrier  = 13,
    kStubCount             = 14,
};

struct alignas(64) OcD3D12StubEntry {
    // x64 leaf tail-jump stub (zero stack/register side effects; RAX is volatile in Win64 ABI):
    //   +0x00: 48 8B 05 19 00 00 00   mov rax, qword ptr [rip + 0x19]  ; -> +0x20 (activeHook)
    //   +0x07: 48 85 C0               test rax, rax
    //   +0x0A: 74 02                  jz +0x02                         ; -> +0x0E
    //   +0x0C: FF E0                  jmp rax                          ; tail-jump to live hook
    //   +0x0E: FF 25 14 00 00 00      jmp qword ptr [rip + 0x14]       ; -> +0x28 (origFn)
    //   +0x14: CC * 12                int3 padding (12 bytes)
    uint8_t            code[32];
    std::atomic<void*> activeHook;
    std::atomic<void*> origFn;
    uint64_t           reserved[2];
};
static_assert(sizeof(OcD3D12StubEntry) == 64, "OcD3D12StubEntry must be 64 bytes");
static_assert(offsetof(OcD3D12StubEntry, activeHook) == 0x20, "activeHook offset must be 0x20");
static_assert(offsetof(OcD3D12StubEntry, origFn) == 0x28, "origFn offset must be 0x28");

inline void initOcD3D12StubEntry(OcD3D12StubEntry& e) {
    static constexpr uint8_t kStubCode[32] = {
        0x48, 0x8B, 0x05, 0x19, 0x00, 0x00, 0x00, // mov rax, [rip + 0x19] -> +0x20
        0x48, 0x85, 0xC0,                         // test rax, rax
        0x74, 0x02,                               // jz +2 -> +0x0E
        0xFF, 0xE0,                               // jmp rax
        0xFF, 0x25, 0x14, 0x00, 0x00, 0x00,       // jmp [rip + 0x14] -> +0x28
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC
    };
    std::memcpy(e.code, kStubCode, sizeof(kStubCode));
    e.activeHook.store(nullptr, std::memory_order_relaxed);
    e.origFn.store(nullptr, std::memory_order_relaxed);
    e.reserved[0] = 0u;
    e.reserved[1] = 0u;
}

struct OcD3D12StubPage {
    static constexpr uint64_t kMagic   = 0x4F43554D31325354ULL; // "OCUM12ST"
    static constexpr uint32_t kVersion = 2u;
    uint64_t         magic;
    uint32_t         version;
    uint32_t         reserved;
    uint8_t          pad[48]; // align entries[] to +0x40 (64-byte aligned)
    OcD3D12StubEntry entries[kStubCount];

    void* codePtr(OcD3D12StubSlot s) {
        return static_cast<void*>(entries[static_cast<int>(s)].code);
    }
};
static_assert(offsetof(OcD3D12StubPage, entries) == 64, "entries must be 64-byte aligned");

class D3D12FluidRenderer {
public:
    static D3D12FluidRenderer& instance() {
        static D3D12FluidRenderer inst;
        return inst;
    }

    // Register 80+ FPS render-time sync callback (refreshes bone-locked OBB transforms + live camera pose)
    void setPresentSyncCallback(PresentSyncFn fn) {
        presentSyncFn_.store(fn, std::memory_order_release);
    }

    // Register lock-free RenderDrawList frame sequence provider for CL recording-time frame stamping
    void setRenderFrameSeqCallback(QueryRtSeqFn fn) {
        queryRtSeqFn_.store(fn, std::memory_order_release);
    }

    // Publishes latest 3D camera + fluid primitives from scriptMain fiber (lock-free copy under short mutex).
    void publishFrame(const FluidFrameCB& cb, const FluidCamState& cam, int primCount,
                      const FluidPrimSyncMeta* meta = nullptr, bool forceActive = false) {
        std::lock_guard<std::mutex> lk(frameMtx_);
        pendingCB_    = cb;
        pendingCam_   = cam;
        pendingCount_ = std::clamp(primCount, 0, kMaxFluidPrimitives);
        pendingCB_.camPosCount[3] = static_cast<float>(pendingCount_);
        if (meta && pendingCount_ > 0) {
            std::memcpy(pendingMeta_, meta, static_cast<size_t>(pendingCount_) * sizeof(FluidPrimSyncMeta));
            hasPendingMeta_ = true;
        } else {
            hasPendingMeta_ = false;
        }
        hasActivePrims_.store(pendingCount_ > 0 || forceActive, std::memory_order_release);
    }

    void clearFrame() {
        hasActivePrims_.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lk(frameMtx_);
        pendingCount_ = 0;
    }

    bool install(void (*logFn)(const char*)) {
        logFn_ = logFn;
        if (installed_.load(std::memory_order_acquire)) return true;

        HMODULE hD3D12 = GetModuleHandleA("d3d12.dll");
        HMODULE hDXGI  = GetModuleHandleA("dxgi.dll");
        if (!hD3D12 || !hDXGI) {
            log("OCumD3D12: d3d12.dll or dxgi.dll not loaded in process");
            return false;
        }
        HMODULE hComp = GetModuleHandleA("d3dcompiler_47.dll");
        if (!hComp) hComp = LoadLibraryA("d3dcompiler_47.dll");
        if (!hComp) {
            log("OCumD3D12: d3dcompiler_47.dll not available");
            return false;
        }

        auto fnCreateDev  = reinterpret_cast<PFN_D3D12CreateDevice>(GetProcAddress(hD3D12, "D3D12CreateDevice"));
        fnSerializeRS_    = reinterpret_cast<PFN_D3D12SerializeRootSignature>(GetProcAddress(hD3D12, "D3D12SerializeRootSignature"));
        auto fnCreateFac  = reinterpret_cast<PFN_CreateDXGIFactory1>(GetProcAddress(hDXGI, "CreateDXGIFactory1"));
        fnD3DCompile_     = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(hComp, "D3DCompile"));
        if (!fnCreateDev || !fnSerializeRS_ || !fnCreateFac || !fnD3DCompile_) {
            log("OCumD3D12: failed to resolve D3D12/DXGI/D3DCompile exports");
            return false;
        }

        if (!ensureStubPage()) {
            log("OCumD3D12: failed to allocate process-persistent D3D12 stub page");
            return false;
        }

        WNDCLASSEXA wc{};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DefWindowProcA;
        wc.hInstance     = GetModuleHandleA(nullptr);
        wc.lpszClassName = "OStimOCumDummyD3D12V7";
        RegisterClassExA(&wc);
        HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
                                    0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd) {
            UnregisterClassA(wc.lpszClassName, wc.hInstance);
            return false;
        }

        IDXGIFactory4*             fac  = nullptr;
        ID3D12Device*              dev  = nullptr;
        ID3D12CommandQueue*        que  = nullptr;
        IDXGISwapChain1*           sc1  = nullptr;
        ID3D12CommandAllocator*    dAll = nullptr;
        ID3D12GraphicsCommandList* dCl  = nullptr;

        bool ok = false;
        if (SUCCEEDED(fnCreateFac(IID_PPV_ARGS(&fac))) &&
            SUCCEEDED(fnCreateDev(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
            D3D12_COMMAND_QUEUE_DESC qd{};
            qd.Type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
            qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
            if (SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&que)))) {
                DXGI_SWAP_CHAIN_DESC1 sd{};
                sd.Width       = 16;
                sd.Height      = 16;
                sd.Format      = DXGI_FORMAT_R8G8B8A8_UNORM;
                sd.SampleDesc  = {1, 0};
                sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                sd.BufferCount = 2;
                sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                if (SUCCEEDED(fac->CreateSwapChainForHwnd(que, hwnd, &sd, nullptr, nullptr, &sc1))) {
                    scVtable_    = *reinterpret_cast<void***>(sc1);
                    queueVtable_ = *reinterpret_cast<void***>(que);

                    if (SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&dAll))) &&
                        SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, dAll, nullptr, IID_PPV_ARGS(&dCl)))) {
                        dCl->Close();
                    }

                    // Non-blocking background HLSL compilation (0ms ViceHook startup stall)
                    shadersReady_.store(false, std::memory_order_release);
                    shadersFailed_.store(false, std::memory_order_release);
                    compileThread_ = std::thread([this]() { this->compileShadersAsync(); });

                    active_.store(true, std::memory_order_release);
                    origPresent_ = reinterpret_cast<PFN_Present>(
                        resolveOrigOrSlot(scVtable_[8], kStubPresent));
                    origResize_  = reinterpret_cast<PFN_ResizeBuffers>(
                        resolveOrigOrSlot(scVtable_[13], kStubResizeBuffers));
                    origExec_    = reinterpret_cast<PFN_ExecuteCommandLists>(
                        resolveOrigOrSlot(queueVtable_[10], kStubExecCmdLists));
                    std::atomic_thread_fence(std::memory_order_release);

                    // Rebind UMD/proxy fast-path stubs if populated during an earlier reload
                    auto rebindUmd = [&](OcD3D12StubSlot slot, void* fn) {
                        if (stubPage_->entries[slot].origFn.load(std::memory_order_acquire) != nullptr) {
                            stubPage_->entries[slot].activeHook.store(fn, std::memory_order_release);
                        }
                    };
                    rebindUmd(kStubCmdUmdRSSetVps,   reinterpret_cast<void*>(&hookCmdUmdRSSetViewports));
                    rebindUmd(kStubCmdUmdCopyRes,    reinterpret_cast<void*>(&hookCmdUmdCopyRes));
                    rebindUmd(kStubCmdUmdBarrier,    reinterpret_cast<void*>(&hookCmdUmdBarrier));
                    rebindUmd(kStubCmdUmdClearDSV,   reinterpret_cast<void*>(&hookCmdUmdClearDSV));
                    rebindUmd(kStubCmdUmdEnhBarrier, reinterpret_cast<void*>(&hookCmdUmdEnhBarrier));

                    ok = bindAndPatchSlot(&scVtable_[8],     kStubPresent,       reinterpret_cast<void*>(&hookPresent),       reinterpret_cast<void**>(&origPresent_)) &&
                         bindAndPatchSlot(&scVtable_[13],    kStubResizeBuffers, reinterpret_cast<void*>(&hookResizeBuffers), reinterpret_cast<void**>(&origResize_)) &&
                         bindAndPatchSlot(&queueVtable_[10], kStubExecCmdLists,  reinterpret_cast<void*>(&hookExecCmdLists),  reinterpret_cast<void**>(&origExec_));
                    if (ok && dCl) {
                        patchCmdListVtable(dCl);
                    }
                    if (!ok) {
                        active_.store(false, std::memory_order_release);
                        detachAllStubHooks();
                    }
                }
            }
        }

        if (dCl)  dCl->Release();
        if (dAll) dAll->Release();
        if (sc1)  sc1->Release();
        if (que)  que->Release();
        if (dev)  dev->Release();
        if (fac)  fac->Release();
        DestroyWindow(hwnd);
        UnregisterClassA(wc.lpszClassName, wc.hInstance);

        if (ok) {
            installed_.store(true, std::memory_order_release);
            log("OCumD3D12: v7.0 Pre-DoF Linear HDR Volumetric Fluid Renderer (Enhanced Barriers + GBuffer Albedo Shadows + Native DoF/Bloom/Tonemap) hooked cleanly");
        } else {
            if (compileThread_.joinable()) compileThread_.join();
            log("OCumD3D12: failed to hook D3D12 SwapChain/Queue");
        }
        return ok;
    }

    void shutdown(bool processTerminating) {
        active_.store(false, std::memory_order_release);
        hasActivePrims_.store(false, std::memory_order_release);

        if (installed_.exchange(false, std::memory_order_acq_rel)) {
            // 1. Immediately disarm ALL process-persistent stubs so even per-CL embedded heap vtables
            //    ([cl + 0x5D8]) seamlessly tail-jump straight to D3D12Core origFn across Insert reload!
            detachAllStubHooks();
            if (scVtable_ && origPresent_ && stubPage_) {
                unpatchVtableSlotSafe(&scVtable_[8], stubPage_->codePtr(kStubPresent), reinterpret_cast<void*>(origPresent_));
            }
            if (scVtable_ && origResize_ && stubPage_) {
                unpatchVtableSlotSafe(&scVtable_[13], stubPage_->codePtr(kStubResizeBuffers), reinterpret_cast<void*>(origResize_));
            }
            if (queueVtable_ && origExec_ && stubPage_) {
                unpatchVtableSlotSafe(&queueVtable_[10], stubPage_->codePtr(kStubExecCmdLists), reinterpret_cast<void*>(origExec_));
            }
            unpatchAllCmdListVtables();

            for (int i = 0; i < 60 && inFlight_.load(std::memory_order_acquire) > 0; ++i) {
                Sleep(1);
            }
        }

        if (compileThread_.joinable()) {
            // shutdown() runs inside DllMain(DLL_PROCESS_DETACH) under the Windows Loader Lock.
            // std::thread (_beginthreadex) pins our DLL refcount via GetModuleHandleEx until
            // FreeLibraryAndExitThread: if a ViceHook reload happened while shaders were still
            // compiling, compileThread_ ITSELF executes DllMain(DLL_PROCESS_DETACH) on exit
            // (joining itself throws resource_deadlock_would_occur and aborts CRT FlsFree ->
            // crash in OStimGTA.asi_unloaded!), and joining from another thread under Loader
            // Lock can deadlock with ExitThread's LdrShutdownThread. Detaching is completely
            // safe because compileShadersAsync() has already returned before refcount hits 0.
            compileThread_.detach();
        }

        if (!processTerminating) {
            releaseGpuResources();
            if (vsDropBlob_)  { vsDropBlob_->Release();  vsDropBlob_  = nullptr; }
            if (psDropBlob_)  { psDropBlob_->Release();  psDropBlob_  = nullptr; }
            if (vsDecalBlob_) { vsDecalBlob_->Release(); vsDecalBlob_ = nullptr; }
            if (psDecalBlob_) { psDecalBlob_->Release(); psDecalBlob_ = nullptr; }
            if (vsSweatBlob_) { vsSweatBlob_->Release(); vsSweatBlob_ = nullptr; }
            if (psSweatBlob_) { psSweatBlob_->Release(); psSweatBlob_ = nullptr; }
        }
    }

    uint32_t drawCalls() const { return drawCalls_.load(std::memory_order_relaxed); }
    uint32_t hdrDrawCalls() const { return hdrDrawCalls_.load(std::memory_order_relaxed); }
    uint32_t hdrSavedLayoutMismatchCount() const { return hdrSavedLayoutMismatch_.load(std::memory_order_relaxed); }
    uint32_t hdrSkipDepthCount() const { return hdrSkipDepth_.load(std::memory_order_relaxed); }
    uint32_t hdrDupSeqSkipCount() const { return hdrDupSeqSkip_.load(std::memory_order_relaxed); }
    uint32_t hdrDofCycleCount() const { return dofCycleCount_.load(std::memory_order_relaxed); }
    uint32_t hdrMissedDofCycleCount() const { return missedDofCycles_.load(std::memory_order_relaxed); }
    uint32_t hdrClEvictActiveCount() const { return clEvictActiveCount_.load(std::memory_order_relaxed); }
    uint32_t hdrPatchedRecVtCount() const { return patchedRecVtCount_.load(std::memory_order_relaxed); }
    uint32_t hdrTier1Count() const { return tier1Draws_.load(std::memory_order_relaxed); }
    uint32_t hdrTier1bCount() const { return tier1bDraws_.load(std::memory_order_relaxed); }
    uint32_t hdrTier1cCount() const { return tier1cDraws_.load(std::memory_order_relaxed); }
    uint32_t hdrTier1dCount() const { return tier1dDraws_.load(std::memory_order_relaxed); }
    bool isInstalled() const { return installed_.load(std::memory_order_acquire); }
    bool hasCapturedDepth() const { return lastHadDepth_.load(std::memory_order_relaxed); }

private:
    D3D12FluidRenderer() = default;

    // ---- Lightweight Spinlock (zero heap allocs, safe in high-frequency D3D12 hooks) ----
    struct SpinLock {
        std::atomic_flag f = ATOMIC_FLAG_INIT;
        void lock()   { while (f.test_and_set(std::memory_order_acquire)) { _mm_pause(); } }
        void unlock() { f.clear(std::memory_order_release); }
    };

    // ---- Depth Resource Tracking Structures ----
    struct DepthFormatInfo {
        bool        supported = false;
        bool        typeless  = false;
        DXGI_FORMAT srvFmt    = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT copyFmt   = DXGI_FORMAT_UNKNOWN;
        uint8_t     numPlanes = 1;
    };

    static DepthFormatInfo classifyDepthFormat(DXGI_FORMAT fmt) {
        switch (fmt) {
            case DXGI_FORMAT_R32_TYPELESS:
                return {true, true,  DXGI_FORMAT_R32_FLOAT,                  DXGI_FORMAT_R32_TYPELESS,       1};
            case DXGI_FORMAT_D32_FLOAT:
                return {true, false, DXGI_FORMAT_R32_FLOAT,                  DXGI_FORMAT_R32_TYPELESS,       1};
            case DXGI_FORMAT_R32G8X24_TYPELESS:
                return {true, true,  DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,   DXGI_FORMAT_R32G8X24_TYPELESS,  2};
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
                return {true, false, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,   DXGI_FORMAT_R32G8X24_TYPELESS,  2};
            case DXGI_FORMAT_R24G8_TYPELESS:
                return {true, true,  DXGI_FORMAT_R24_UNORM_X8_TYPELESS,      DXGI_FORMAT_R24G8_TYPELESS,     2};
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
                return {true, false, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,      DXGI_FORMAT_R24G8_TYPELESS,     2};
            case DXGI_FORMAT_R16_TYPELESS:
                return {true, true,  DXGI_FORMAT_R16_UNORM,                  DXGI_FORMAT_R16_TYPELESS,       1};
            case DXGI_FORMAT_D16_UNORM:
                return {true, false, DXGI_FORMAT_R16_UNORM,                  DXGI_FORMAT_R16_TYPELESS,       1};
            default:
                return {};
        }
    }

    struct DepthResInfo {
        ID3D12Resource*       res             = nullptr;
        UINT64                width           = 0;
        UINT                  height          = 0;
        UINT16                arraySize       = 1;
        UINT16                mipLevels       = 1;
        UINT                  sampleCount     = 1;
        DXGI_FORMAT           rawFmt          = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT           srvFmt          = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT           copyFmt         = DXGI_FORMAT_UNKNOWN;
        D3D12_RESOURCE_FLAGS  flags           = D3D12_RESOURCE_FLAG_NONE;
        uint8_t               numPlanes       = 1;
        bool                  directSrv       = false;
        bool                  isEnhanced      = false;
        D3D12_RESOURCE_STATES lastState       = D3D12_RESOURCE_STATE_COMMON;
        uint32_t              lastEnhLayout   = kEnhLayUndefined;
        uint32_t              depthWriteCount = 0;
        uint32_t              transitionCount = 0;
        uint64_t              lastFrameSeq    = 0;
    };

    struct ClDepthEvent {
        ID3D12Resource*       res           = nullptr;
        D3D12_RESOURCE_STATES stateAfter    = D3D12_RESOURCE_STATE_COMMON;
        uint32_t              enhLayout     = kEnhLayUndefined;
        bool                  isEnhanced    = false;
        bool                  hadDepthWrite = false;
    };

    struct ClTrackEntry {
        ID3D12CommandList* cl       = nullptr;
        uint32_t           evCount  = 0;
        static constexpr uint32_t kMaxEv = 32;
        ClDepthEvent       events[kMaxEv]{};

        // Pre-DoF PostFX seam detection (e.g., RAGE9 CL[12]: bbW x bbH R16G16B16A16_FLOAT RT/UAV->GENERIC_READ + half-res DoF / quarter-res Bloom!)
        ID3D12Resource*    preDofHdrRes      = nullptr;
        UINT64             preDofHdrW        = 0;
        UINT               preDofHdrH        = 0;
        DXGI_FORMAT        preDofHdrFmt      = DXGI_FORMAT_UNKNOWN;
        uint32_t           preDofHdrEntryLay = kEnhLayRenderTarget;
        bool               preDofHdrFullSwap = false;
        bool               hasPostFxBarriers = false;

        // Track ALL transitions on render-res & display-res HDR RTs (e.g. 1280x720 scene720 & 1920x1080 hdrA):
        //  Tier 1 (PRIMARY — TRUE PRE-DOF): RAGE9 runs 640x360 bokeh DoF on `sceneRT` (`1280x720 fmt=10` under DLSS,
        //    or native `bbW x bbH fmt=10` under DLAA/Native) in `CL[k-3]..CL[k]` BEFORE DLSS-RR (`nv.ngx.dlssd.Evaluate`)!
        //    * CL[k-3] (e.g. CL[18]): `sceneRT` enters in RENDER_TARGET (2) and transitions 2 -> 1 (GENERIC_READ)
        //    * CL[k-2] (e.g. CL[19]): `sceneRT` transitions 1 -> 3 (UAV)
        //    * CL[k]   (e.g. CL[21]): `sceneRT` cycles 3 -> 1 (DoF read) -> 2 (DoF composite) -> 1 (DLSS-RR read)
        //    Injecting right before CL[k-3] puts OCum directly into sharp 1:1 `sceneRT` BEFORE DoF, DLSS-RR, Motion Blur,
        //    Bloom, Auto-Exposure, ACES Tonemapping, HUD/UI, and Streamline DLSS-G!
        //  Tier 2 (FALLBACK): Post-DLSS / Pre-Bloom full-res `hdrA` if Tier 1 wasn't matched.
        static constexpr uint32_t kMaxHdrEv = 48;
        uint32_t           hdrEvCount          = 0;
        ID3D12Resource*    hdrEvRes[kMaxHdrEv]{};
        UINT64             hdrEvW[kMaxHdrEv]{};
        UINT               hdrEvH[kMaxHdrEv]{};
        DXGI_FORMAT        hdrEvFmt[kMaxHdrEv]{};
        uint32_t           hdrEvFirstLayBefore[kMaxHdrEv]{};
        uint32_t           hdrEvLayAfter[kMaxHdrEv]{};
        bool               hdrEvEndedWrite[kMaxHdrEv]{};
        uint8_t            hdrEvDofMask[kMaxHdrEv]{}; // bit0=3->1, bit1=1->2, bit2=2->1, bit3=entry2->1, bit4=1->3

        // GBuffer Diffuse Albedo layout tracking inside this CL
        ID3D12Resource*    albedoRes         = nullptr;
        uint32_t           albedoLayoutAfter = kEnhLayUndefined;

        // Exact RAGE9 RenderDrawList frame sequence stamped at CL recording time + active D3D12_VIEWPORT
        uint64_t           recordedRtSeq     = 0;
        float              vpW               = 0.0f;
        float              vpH               = 0.0f;
    };

    static constexpr int kMaxKnownDepth = 128;
    static constexpr int kMaxClTrack    = 1024;

    bool isKnownDepthPtr(ID3D12Resource* res) const {
        const int n = knownDepthCount_.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i) {
            if (knownDepthPtrs_[i].load(std::memory_order_relaxed) == res) return true;
        }
        return false;
    }

    void resetTracking() {
        depthSpin_.lock();
        knownDepthCount_.store(0, std::memory_order_release);
        for (int i = 0; i < kMaxKnownDepth; ++i) {
            knownDepthPtrs_[i].store(nullptr, std::memory_order_relaxed);
            depthTable_[i] = DepthResInfo{};
        }
        depthTableCount_ = 0;
        albedoRes_.store(nullptr, std::memory_order_release);
        albedoLastLayout_ = kEnhLayUndefined;
        albedoLastSeq_    = 0;
        albedoSizeForHdr_.store(0, std::memory_order_relaxed);
        albedoW_          = 0;
        albedoH_          = 0;
        hdrTrackCount_    = 0;
        for (int i = 0; i < kMaxHdrTrack; ++i) hdrTrack_[i] = HdrLayoutTrack{};
        for (int i = 0; i < kRecentHdrRing; ++i) recentHdrRing_[i] = RecentHdrCl{};
        recentHdrHead_ = 0;
        lastTier1SceneRT_.store(nullptr, std::memory_order_release);
        lastTier1SceneSeq_.store(0, std::memory_order_release);
        lastTier3Seq_.store(0, std::memory_order_release);
        lastDrawnRtSeq_.store(0, std::memory_order_release);
        drawnInDofCycle_.store(false, std::memory_order_release);
        activeVpW_.store(0.0f, std::memory_order_release);
        activeVpH_.store(0.0f, std::memory_order_release);
        loggedPassiveSceneRT_.store(false, std::memory_order_release);
        loggedDepthCapture_.store(false, std::memory_order_release);
        loggedAlbedoOnce_.store(false, std::memory_order_release);
        lastLoggedSeamSig_.store(0, std::memory_order_release);
        seamLogCount_.store(0, std::memory_order_release);
        skipDiagCount_.store(0, std::memory_order_release);
        savedLayLogCount_.store(0, std::memory_order_release);
        diagNoSplitTicks_.store(0, std::memory_order_release);
        depthSpin_.unlock();

        clSpin_.lock();
        for (int i = 0; i < kMaxClTrack; ++i) {
            clTrack_[i]    = ClTrackEntry{};
            clKeys_[i]     = nullptr;
            clExecuted_[i] = 0u;
            clTouchSeq_[i] = 0u;
        }
        clTouchCounter_ = 0u;
        clSpin_.unlock();
    }

    bool registerOrValidateDepthRes(ID3D12Resource* res, bool isEnhanced = false) {
        if (!res) return false;
        if (isKnownDepthPtr(res)) return true;

        D3D12_RESOURCE_DESC desc = res->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return false;
        if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) return false;
        if (desc.SampleDesc.Count != 1) return false;
        if (desc.Width < 480 || desc.Height < 270) return false;
        if (desc.Width == desc.Height) return false; // skip square shadow maps

        const DepthFormatInfo dfi = classifyDepthFormat(desc.Format);
        if (!dfi.supported) return false;

        depthSpin_.lock();
        for (int i = 0; i < depthTableCount_; ++i) {
            if (depthTable_[i].res == res) {
                depthSpin_.unlock();
                return true;
            }
        }
        if (depthTableCount_ < kMaxKnownDepth) {
            const int idx = depthTableCount_++;
            auto& e = depthTable_[idx];
            e.res           = res;
            e.width         = desc.Width;
            e.height        = desc.Height;
            e.arraySize     = desc.DepthOrArraySize;
            e.mipLevels     = desc.MipLevels;
            e.sampleCount   = desc.SampleDesc.Count;
            e.rawFmt        = desc.Format;
            e.srvFmt        = dfi.srvFmt;
            e.copyFmt       = dfi.copyFmt;
            e.flags         = desc.Flags;
            e.numPlanes     = dfi.numPlanes;
            e.directSrv     = dfi.typeless && ((desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0);
            e.isEnhanced    = isEnhanced;
            e.lastState     = D3D12_RESOURCE_STATE_COMMON;
            e.lastEnhLayout = kEnhLayUndefined;
            knownDepthPtrs_[idx].store(res, std::memory_order_release);
            knownDepthCount_.store(depthTableCount_, std::memory_order_release);
            depthSpin_.unlock();
            return true;
        }
        depthSpin_.unlock();
        return false;
    }

    ClTrackEntry* getOrAllocClSlotLocked(ID3D12CommandList* cl) {
        int emptyIdx    = -1;
        int bestExecIdx = -1;
        uint64_t bestExecSeq = UINT64_MAX;
        int bestAnyIdx  = -1;
        uint64_t bestAnySeq  = UINT64_MAX;
        for (int i = 0; i < kMaxClTrack; ++i) {
            ID3D12CommandList* k = clKeys_[i];
            if (k == cl) {
                clExecuted_[i] = 0u;
                clTouchSeq_[i] = ++clTouchCounter_;
                return &clTrack_[i];
            }
            if (!k) {
                if (emptyIdx < 0) emptyIdx = i;
            } else {
                const uint64_t ts = clTouchSeq_[i];
                if (clExecuted_[i]) {
                    if (ts < bestExecSeq) { bestExecSeq = ts; bestExecIdx = i; }
                } else {
                    if (ts < bestAnySeq)  { bestAnySeq  = ts; bestAnyIdx  = i; }
                }
            }
        }
        int pick = emptyIdx;
        if (pick < 0) pick = bestExecIdx;
        if (pick < 0) {
            pick = (bestAnyIdx >= 0) ? bestAnyIdx : 0;
            clEvictActiveCount_.fetch_add(1u, std::memory_order_relaxed);
        }
        clTrack_[pick]    = ClTrackEntry{};
        clTrack_[pick].cl = cl;
        clKeys_[pick]     = cl;
        clExecuted_[pick] = 0u;
        clTouchSeq_[pick] = ++clTouchCounter_;
        return &clTrack_[pick];
    }

    void recordClDepthEvent(ID3D12CommandList* cl, ID3D12Resource* res,
                            D3D12_RESOURCE_STATES stateAfter, uint32_t enhLayout,
                            bool isEnhanced, bool hadDepthWrite) {
        clSpin_.lock();
        ClTrackEntry* slot = getOrAllocClSlotLocked(cl);
        if (slot->evCount > 0 && slot->events[slot->evCount - 1].res == res) {
            auto& prev = slot->events[slot->evCount - 1];
            prev.stateAfter    = stateAfter;
            prev.enhLayout     = enhLayout;
            prev.isEnhanced    = isEnhanced;
            prev.hadDepthWrite = prev.hadDepthWrite || hadDepthWrite;
        } else if (slot->evCount < ClTrackEntry::kMaxEv) {
            slot->events[slot->evCount++] = {res, stateAfter, enhLayout, isEnhanced, hadDepthWrite};
        } else {
            slot->events[ClTrackEntry::kMaxEv - 1] = {res, stateAfter, enhLayout, isEnhanced, hadDepthWrite};
        }
        clSpin_.unlock();
    }

    void recordClHdrTouch(ID3D12CommandList* cl, ID3D12Resource* hdrRes,
                          UINT64 w, UINT h, DXGI_FORMAT fmt, uint32_t layBefore, uint32_t layAfter,
                          bool isFullSwapSize) {
        clSpin_.lock();
        ClTrackEntry* slot = getOrAllocClSlotLocked(cl);
        const bool isReadableAfter =
            (layAfter == kEnhLayGenericRead || layAfter == kEnhLayShaderRes || layAfter == kEnhLayCommon);
        const bool isReadableBefore =
            (layBefore == kEnhLayGenericRead || layBefore == kEnhLayShaderRes || layBefore == kEnhLayCommon);
        const bool isWriteToRead =
            (layBefore == kEnhLayUAV || layBefore == kEnhLayRenderTarget) && isReadableAfter;

        uint8_t stepBits = 0u;
        if (layBefore == kEnhLayUAV && isReadableAfter)                  stepBits |= 0x01u; // 3->1/6/0
        if (isReadableBefore && layAfter == kEnhLayRenderTarget)         stepBits |= 0x02u; // 1/6/0->2
        if (layBefore == kEnhLayRenderTarget && isReadableAfter)         stepBits |= 0x04u; // 2->1/6/0
        if (isReadableBefore && layAfter == kEnhLayUAV)                  stepBits |= 0x10u; // 1/6/0->3

        bool touchedBeforeInCl = false;
        for (uint32_t i = 0; i < slot->hdrEvCount; ++i) {
            if (slot->hdrEvRes[i] == hdrRes) {
                touchedBeforeInCl = true;
                slot->hdrEvLayAfter[i] = layAfter;
                slot->hdrEvDofMask[i] |= stepBits;
                if (isWriteToRead)         slot->hdrEvEndedWrite[i] = true;
                else if (!isReadableAfter) slot->hdrEvEndedWrite[i] = false;
                break;
            }
        }
        if (!touchedBeforeInCl) {
            uint32_t idx = slot->hdrEvCount;
            if (idx < ClTrackEntry::kMaxHdrEv) {
                slot->hdrEvCount++;
            } else {
                // VIP protection: never drop the locked Pre-DoF sceneRT even if a CL touches >48 HDR RTs
                ID3D12Resource* vipRT = lastTier1SceneRT_.load(std::memory_order_relaxed);
                if (vipRT && hdrRes == vipRT) {
                    idx = ClTrackEntry::kMaxHdrEv - 1u;
                } else {
                    idx = ClTrackEntry::kMaxHdrEv;
                }
            }
            if (idx < ClTrackEntry::kMaxHdrEv) {
                slot->hdrEvRes[idx]            = hdrRes;
                slot->hdrEvW[idx]              = w;
                slot->hdrEvH[idx]              = h;
                slot->hdrEvFmt[idx]            = fmt;
                slot->hdrEvFirstLayBefore[idx] = layBefore;
                slot->hdrEvLayAfter[idx]       = layAfter;
                slot->hdrEvEndedWrite[idx]     = isWriteToRead;
                uint8_t m = stepBits;
                if (layBefore == kEnhLayRenderTarget && isReadableAfter) m |= 0x08u; // entered CL in RT (2) -> READ
                slot->hdrEvDofMask[idx]        = m;
            }
        }
        // Flag PostFX Bloom CL candidate (Tier 2 fallback: HDR RT entering in RT(2) or UAV(3) -> READ).
        // Prefer full-swapchain-sized R16G16B16A16_FLOAT over render-res or R11G11B10_FLOAT candidates.
        if (!touchedBeforeInCl && isWriteToRead &&
            (layBefore == kEnhLayRenderTarget || layBefore == kEnhLayUAV)) {
            const bool betterCand =
                (!slot->preDofHdrRes) ||
                (isFullSwapSize && !slot->preDofHdrFullSwap) ||
                (isFullSwapSize == slot->preDofHdrFullSwap &&
                 fmt == DXGI_FORMAT_R16G16B16A16_FLOAT &&
                 slot->preDofHdrFmt != DXGI_FORMAT_R16G16B16A16_FLOAT);
            if (betterCand) {
                slot->preDofHdrRes      = hdrRes;
                slot->preDofHdrW        = w;
                slot->preDofHdrH        = h;
                slot->preDofHdrFmt      = fmt;
                slot->preDofHdrEntryLay = layBefore;
                slot->preDofHdrFullSwap = isFullSwapSize;
            }
        }
        clSpin_.unlock();
    }

    bool clHasPreDofCand(ID3D12CommandList* cl) {
        bool res = false;
        clSpin_.lock();
        for (int i = 0; i < kMaxClTrack; ++i) {
            if (clKeys_[i] == cl) {
                res = (clTrack_[i].preDofHdrRes != nullptr && !clTrack_[i].hasPostFxBarriers);
                break;
            }
        }
        clSpin_.unlock();
        return res;
    }

    void markClPostFxSignal(ID3D12CommandList* cl, UINT64 texW, UINT texH, UINT16 mips, UINT64 swapW, UINT swapH) {
        clSpin_.lock();
        ClTrackEntry* s = getOrAllocClSlotLocked(cl);
        if (!s->hasPostFxBarriers) {
            const UINT64 refW = s->preDofHdrRes ? s->preDofHdrW : swapW;
            const UINT   refH = s->preDofHdrRes ? s->preDofHdrH : swapH;
            if (refW >= 320u && refH >= 180u) {
                const auto dW2 = std::llabs(static_cast<long long>(texW * 2u) - static_cast<long long>(refW));
                const auto dH2 = std::llabs(static_cast<long long>(texH * 2u) - static_cast<long long>(refH));
                const auto dW4 = std::llabs(static_cast<long long>(texW * 4u) - static_cast<long long>(refW));
                const auto dH4 = std::llabs(static_cast<long long>(texH * 4u) - static_cast<long long>(refH));
                const bool isHalfDoF  = (dW2 <= 4 && dH2 <= 4);
                const bool isQtrBloom = (mips >= 4u && dW4 <= 8 && dH4 <= 8);
                if (isHalfDoF || isQtrBloom) {
                    s->hasPostFxBarriers = true;
                }
            }
        }
        clSpin_.unlock();
    }

    void recordClAlbedoEvent(ID3D12CommandList* cl, ID3D12Resource* res, uint32_t layAfter) {
        clSpin_.lock();
        ClTrackEntry* slot = getOrAllocClSlotLocked(cl);
        slot->albedoRes         = res;
        slot->albedoLayoutAfter = layAfter;
        clSpin_.unlock();
    }

    void clearClEntry(ID3D12CommandList* cl) {
        clSpin_.lock();
        for (int i = 0; i < kMaxClTrack; ++i) {
            if (clKeys_[i] == cl) {
                clTrack_[i]    = ClTrackEntry{};
                clTrack_[i].cl = cl;
                clExecuted_[i] = 0u;
                clTouchSeq_[i] = ++clTouchCounter_;
                break;
            }
        }
        clSpin_.unlock();
    }

    const ClTrackEntry* findClEntryLocked(ID3D12CommandList* cl) const {
        if (!cl) return nullptr;
        for (int i = 0; i < kMaxClTrack; ++i) {
            if (clKeys_[i] == cl) return &clTrack_[i];
        }
        return nullptr;
    }

    void recordClViewport(ID3D12CommandList* cl, float w, float h) {
        clSpin_.lock();
        ClTrackEntry* slot = getOrAllocClSlotLocked(cl);
        if (w >= slot->vpW && h >= slot->vpH) {
            slot->vpW = w;
            slot->vpH = h;
        }
        clSpin_.unlock();
    }

    void stampClRtSeq(ID3D12CommandList* cl, uint64_t rtSeq) {
        if (rtSeq == 0u) return;
        clSpin_.lock();
        ClTrackEntry* slot = getOrAllocClSlotLocked(cl);
        if (slot->recordedRtSeq == 0u) {
            slot->recordedRtSeq = rtSeq;
        }
        clSpin_.unlock();
    }

    // seamKind: 1 = PRE-DOF-SCENE (1280x720 / native render-res BEFORE RAGE9 DoF + DLSS-RR!),
    //           2 = POST-DLSS-FALLBACK, 3 = PRE-BLOOM-FALLBACK
    // seamSubTier (for seamKind==1): 0=T1 (CL[k-3..k] exact trio), 1=T1b (CL[k-3]+CL[k-2] confirmed pair),
    //                                2=T1c (CL[k-2] 1->3 UAV split-batch catcher), 3=T1d (CL[k] 3->1 last-chance)
    bool findPreDofSplitIndex(UINT num, ID3D12CommandList* const* lists,
                              UINT& outSplitIdx, ID3D12Resource*& outHdrRes,
                              UINT64& outHdrW, UINT& outHdrH, DXGI_FORMAT& outHdrFmt,
                              uint32_t& outExpectedEntryLayout, uint8_t& outSeamKind,
                              uint8_t& outSeamSubTier,
                              uint64_t& outRecordedRtSeq, bool& outHasHwEntryProof) {
        outRecordedRtSeq   = 0u;
        outHasHwEntryProof = false;
        outSeamSubTier     = 0u;
        clSpin_.lock();

        // GPU-queue-serial per-frame gate (replaces race-prone async recordedRtSeq dedup!):
        // If we ALREADY drew during the current GPU DoF cycle, only look AFTER the previous frame's
        // CL[k] (0x07 DoF pass) inside this batch (or return false until CL[k] executes).
        UINT searchStart = 0u;
        ID3D12Resource* knownRT = lastTier1SceneRT_.load(std::memory_order_acquire);
        const uint64_t curSeqT1 = frameSeq_.load(std::memory_order_relaxed);
        const uint64_t seenSeqT1 = lastTier1SceneSeq_.load(std::memory_order_acquire);
        if (knownRT && seenSeqT1 > 0 && curSeqT1 > seenSeqT1 && (curSeqT1 - seenSeqT1) > 180u) {
            lastTier1SceneRT_.store(nullptr, std::memory_order_release);
            lastTier1SceneSeq_.store(0, std::memory_order_release);
            drawnInDofCycle_.store(false, std::memory_order_release);
            knownRT = nullptr;
        }
        if (drawnInDofCycle_.load(std::memory_order_acquire)) {
            UINT prevDofIdx = num;
            for (UINT i = 0u; i < num; ++i) {
                const ClTrackEntry* clI = findClEntryLocked(lists[i]);
                if (!clI || clI->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clI->hdrEvCount; ++h) {
                    if ((clI->hdrEvDofMask[h] & 0x07u) == 0x07u &&
                        (!knownRT || clI->hdrEvRes[h] == knownRT)) {
                        prevDofIdx = i;
                        break;
                    }
                }
                if (prevDofIdx < num) break;
            }
            if (prevDofIdx >= num || prevDofIdx + 1u >= num) {
                clSpin_.unlock();
                return false;
            }
            searchStart = prevDofIdx + 1u;
        }

        // ---- TIER 1 (PRIMARY — TRUE PRE-DOF RENDER-RES SCENE TARGET, EXACT TRIO!) ----
        //   CL[k-3]: `sceneRT` enters in RENDER_TARGET (2) -> GENERIC_READ (1)  (bit 0x08)
        //   CL[k-2]: `sceneRT` transitions GENERIC_READ (1) -> UAV (3)          (bit 0x10)
        //   CL[k]:   `sceneRT` runs 640x360 Bokeh DoF cycle: 3->1, 1->2, 2->1   (bits 0x07)
        for (UINT k = searchStart + 3u; k < num; ++k) {
            const ClTrackEntry* clK = findClEntryLocked(lists[k]);
            if (!clK || clK->hdrEvCount == 0) continue;
            for (uint32_t h = 0; h < clK->hdrEvCount; ++h) {
                if ((clK->hdrEvDofMask[h] & 0x07u) != 0x07u) continue;
                ID3D12Resource* sceneRT = clK->hdrEvRes[h];
                if (!sceneRT) continue;

                const ClTrackEntry* clM2 = findClEntryLocked(lists[k - 2u]);
                const ClTrackEntry* clM3 = findClEntryLocked(lists[k - 3u]);
                if (!clM2 || !clM3) continue;

                bool okM2 = false;
                for (uint32_t j = 0; j < clM2->hdrEvCount; ++j) {
                    if (clM2->hdrEvRes[j] == sceneRT && (clM2->hdrEvDofMask[j] & 0x10u) != 0u) {
                        okM2 = true; break;
                    }
                }
                if (!okM2) continue;

                bool okM3 = false;
                bool hwProofM3 = false;
                for (uint32_t j = 0; j < clM3->hdrEvCount; ++j) {
                    if (clM3->hdrEvRes[j] == sceneRT && (clM3->hdrEvDofMask[j] & 0x08u) != 0u) {
                        okM3 = true;
                        hwProofM3 = (clM3->hdrEvFirstLayBefore[j] == kEnhLayRenderTarget);
                        break;
                    }
                }
                if (!okM3) continue;

                lastTier1SceneRT_.store(sceneRT, std::memory_order_release);
                lastTier1SceneW_.store(clK->hdrEvW[h], std::memory_order_release);
                lastTier1SceneH_.store(clK->hdrEvH[h], std::memory_order_release);
                lastTier1SceneSeq_.store(curSeqT1, std::memory_order_release);
                outSplitIdx            = k - 3u;
                outHdrRes              = sceneRT;
                outHdrW                = clK->hdrEvW[h];
                outHdrH                = clK->hdrEvH[h];
                outHdrFmt              = clK->hdrEvFmt[h];
                outExpectedEntryLayout = kEnhLayRenderTarget;
                outSeamKind            = 1u; // TRUE PRE-DOF-SCENE!
                outSeamSubTier         = 0u; // T1
                outRecordedRtSeq       = clM3->recordedRtSeq ? clM3->recordedRtSeq
                                       : (clM2->recordedRtSeq ? clM2->recordedRtSeq : clK->recordedRtSeq);
                outHasHwEntryProof     = hwProofM3;
                clSpin_.unlock();
                return true;
            }
        }

        // ---- TIER 1b (FLEXIBLE-SPACING PRE-DOF `2->1` + `1->3` + `0x07` DOF PROOF — ZERO EARLY-PASS HIJACK!) ----
        // RAGE9 ALSO has an early `CL[1](2->1) + CL[2](1->3)` pair followed by `CL[3/4](3->3) + CL[8](3->2)`!
        // Strictly require `CL[k]` (`0x07` Bokeh DoF) within `m+1..m+5` after `1->3` (and NO `1->2`/`3->2` in between)
        // so Tier 1b ONLY catches true Pre-DoF `CL[k-3]` when LARP inserts extra CLs between CL[k-3], CL[k-2], CL[k]!
        // When LARP splits CL[k-3] into an earlier batch without CL[k], Tier 1c / Tier 1d catches CL[k-2] / CL[k] in the next batch!
        if (knownRT) {
            for (UINT j = searchStart; j < num; ++j) {
                const ClTrackEntry* clJ = findClEntryLocked(lists[j]);
                if (!clJ || clJ->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clJ->hdrEvCount; ++h) {
                    if (clJ->hdrEvRes[h] == knownRT && (clJ->hdrEvDofMask[h] & 0x08u) != 0u) {
                        bool sawReturnToRT = false;
                        bool sawPostUav    = ((clJ->hdrEvDofMask[h] & 0x10u) != 0u);
                        bool sawDofAfter   = false;
                        UINT uavIdx        = j;
                        uint64_t uavSeq    = 0u;
                        const UINT lookEnd = std::min<UINT>(num, j + 9u);
                        for (UINT m = j + 1u; m < lookEnd; ++m) {
                            const ClTrackEntry* clM = findClEntryLocked(lists[m]);
                            if (!clM) continue;
                            for (uint32_t hm = 0; hm < clM->hdrEvCount; ++hm) {
                                if (clM->hdrEvRes[hm] != knownRT) continue;
                                if (!sawPostUav) {
                                    if ((clM->hdrEvDofMask[hm] & 0x10u) != 0u) {
                                        sawPostUav = true;
                                        uavIdx = m;
                                        uavSeq = clM->recordedRtSeq;
                                        break;
                                    }
                                    if ((clM->hdrEvDofMask[hm] & 0x02u) != 0u || clM->hdrEvLayAfter[hm] == kEnhLayRenderTarget) {
                                        sawReturnToRT = true;
                                        break;
                                    }
                                } else {
                                    if ((clM->hdrEvDofMask[hm] & 0x07u) == 0x07u) {
                                        sawDofAfter = true;
                                        break;
                                    }
                                    if ((clM->hdrEvDofMask[hm] & 0x02u) != 0u ||
                                        clM->hdrEvLayAfter[hm] == kEnhLayRenderTarget ||
                                        (m - uavIdx) > 5u) {
                                        sawReturnToRT = true;
                                        break;
                                    }
                                }
                            }
                            if (sawDofAfter || sawReturnToRT) break;
                        }
                        if (!sawPostUav || !sawDofAfter || sawReturnToRT) continue;

                        outSplitIdx            = j;
                        outHdrRes              = knownRT;
                        outHdrW                = clJ->hdrEvW[h];
                        outHdrH                = clJ->hdrEvH[h];
                        outHdrFmt              = clJ->hdrEvFmt[h];
                        outExpectedEntryLayout = kEnhLayRenderTarget;
                        outSeamKind            = 1u; // TRUE PRE-DOF-SCENE!
                        outSeamSubTier         = 1u; // T1b
                        outRecordedRtSeq       = clJ->recordedRtSeq ? clJ->recordedRtSeq : uavSeq;
                        outHasHwEntryProof     = (clJ->hdrEvFirstLayBefore[h] == kEnhLayRenderTarget);
                        clSpin_.unlock();
                        return true;
                    }
                }
            }

            // ---- TIER 1c (SPLIT-BATCH `CL[k-2]` `1->3` UAV + `CL[k]` `0x07` CONFIRMATION — ZERO EARLY-LIGHTING UAV!) ----
            // RAGE9 has an EARLY `1->3` UAV barrier on `sceneRT` during deferred lighting (`CL 7/33`) long before Pre-DoF!
            // Strictly require `CL[k]` (`0x07` Bokeh DoF) within `j+1 .. j+4` (with no intervening `1->2` RT return) so
            // Tier 1c ONLY matches the true Pre-DoF `CL[k-2]` when LARP splits `CL[k-3]` into the previous batch!
            for (UINT j = searchStart; j < num; ++j) {
                const ClTrackEntry* clJ = findClEntryLocked(lists[j]);
                if (!clJ || clJ->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clJ->hdrEvCount; ++h) {
                    if (clJ->hdrEvRes[h] == knownRT &&
                        (clJ->hdrEvDofMask[h] & 0x10u) != 0u &&
                        (clJ->hdrEvDofMask[h] & 0x07u) != 0x07u &&
                        (clJ->hdrEvFirstLayBefore[h] == kEnhLayGenericRead ||
                         clJ->hdrEvFirstLayBefore[h] == kEnhLayShaderRes)) {
                        bool sawDofAfter   = false;
                        bool sawReturnToRT = false;
                        uint64_t dofSeq    = 0u;
                        const UINT lookEnd = std::min<UINT>(num, j + 5u);
                        for (UINT m = j + 1u; m < lookEnd; ++m) {
                            const ClTrackEntry* clM = findClEntryLocked(lists[m]);
                            if (!clM) continue;
                            for (uint32_t hm = 0; hm < clM->hdrEvCount; ++hm) {
                                if (clM->hdrEvRes[hm] != knownRT) continue;
                                if ((clM->hdrEvDofMask[hm] & 0x07u) == 0x07u) { sawDofAfter = true; dofSeq = clM->recordedRtSeq; break; }
                                if ((clM->hdrEvDofMask[hm] & 0x02u) != 0u)    { sawReturnToRT = true; break; }
                            }
                            if (sawDofAfter || sawReturnToRT) break;
                        }
                        if (!sawDofAfter || sawReturnToRT) continue;

                        outSplitIdx            = j;
                        outHdrRes              = knownRT;
                        outHdrW                = clJ->hdrEvW[h];
                        outHdrH                = clJ->hdrEvH[h];
                        outHdrFmt              = clJ->hdrEvFmt[h];
                        outExpectedEntryLayout = clJ->hdrEvFirstLayBefore[h];
                        outSeamKind            = 1u; // TRUE PRE-DOF-SCENE (CL[k-2]+CL[k] split-batch)!
                        outSeamSubTier         = 2u; // T1c
                        outRecordedRtSeq       = clJ->recordedRtSeq ? clJ->recordedRtSeq : dofSeq;
                        outHasHwEntryProof     = true; // Proven by CL[k-2]'s own Enhanced Barrier LayoutBefore!
                        clSpin_.unlock();
                        return true;
                    }
                }
            }

            // ---- TIER 1d (LAST-CHANCE PRE-DOF `CL[k]` `3->1` CATCHER — ZERO MISSED FRAMES!) ----
            // If CL[k-3] and CL[k-2] both failed to match earlier in this frame, inject right before CL[k] (0x07 DoF)!
            for (UINT j = searchStart; j < num; ++j) {
                const ClTrackEntry* clJ = findClEntryLocked(lists[j]);
                if (!clJ || clJ->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clJ->hdrEvCount; ++h) {
                    if (clJ->hdrEvRes[h] == knownRT &&
                        (clJ->hdrEvDofMask[h] & 0x07u) == 0x07u &&
                        clJ->hdrEvFirstLayBefore[h] == kEnhLayUAV) {
                        outSplitIdx            = j;
                        outHdrRes              = knownRT;
                        outHdrW                = clJ->hdrEvW[h];
                        outHdrH                = clJ->hdrEvH[h];
                        outHdrFmt              = clJ->hdrEvFmt[h];
                        outExpectedEntryLayout = kEnhLayUAV;
                        outSeamKind            = 1u; // TRUE PRE-DOF-SCENE (CL[k] last-chance)!
                        outSeamSubTier         = 3u; // T1d
                        outRecordedRtSeq       = clJ->recordedRtSeq;
                        outHasHwEntryProof     = true; // Proven by CL[k]'s own Enhanced Barrier LayoutBefore=3!
                        clSpin_.unlock();
                        return true;
                    }
                }
            }
        }

        // ---- TIER 2 (FALLBACK — ONLY when Tier 1 Pre-DoF is inactive for >8 frames!) ----
        // Keeps PostFX PRE-BLOOM-FALLBACK from colliding with pipelined PRE-DOF-SCENE frames!
        const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
        const uint64_t lastT1 = lastPreDofSceneSeq_.load(std::memory_order_acquire);
        if (lastT1 > 0 && curSeq >= lastT1 && (curSeq - lastT1) <= 8u) {
            clSpin_.unlock();
            return false; // Tier 1 / Tier 1b Pre-DoF is active — never double-draw in PostFX!
        }
        if (lastHdrDrawSeq_.load(std::memory_order_acquire) == curSeq) {
            clSpin_.unlock();
            return false; // Already drew via Tier 2 / Tier 3 this frame!
        }

        UINT bloomIdx = num;
        ID3D12Resource* hdrA = nullptr;
        UINT64 hdrW = 0;
        UINT   hdrH = 0;
        DXGI_FORMAT hdrFmt = DXGI_FORMAT_UNKNOWN;
        uint32_t hdrEntryLay = kEnhLayRenderTarget;
        uint64_t hdrRecSeq = 0u;

        for (UINT li = 0; li < num; ++li) {
            const ClTrackEntry* e = findClEntryLocked(lists[li]);
            if (e && e->preDofHdrRes && e->hasPostFxBarriers) {
                bloomIdx    = li;
                hdrA        = e->preDofHdrRes;
                hdrW        = e->preDofHdrW;
                hdrH        = e->preDofHdrH;
                hdrFmt      = e->preDofHdrFmt;
                hdrEntryLay = e->preDofHdrEntryLay;
                hdrRecSeq   = e->recordedRtSeq;
                break;
            }
        }
        if (hdrA && bloomIdx < num) {
            for (int k = static_cast<int>(bloomIdx) - 1; k >= 0; --k) {
                const ClTrackEntry* s = findClEntryLocked(lists[k]);
                if (!s) continue;
                for (uint32_t h = 0; h < s->hdrEvCount; ++h) {
                    if (s->hdrEvRes[h] == hdrA && s->hdrEvEndedWrite[h] &&
                        (s->hdrEvLayAfter[h] == kEnhLayGenericRead ||
                         s->hdrEvLayAfter[h] == kEnhLayShaderRes ||
                         s->hdrEvLayAfter[h] == kEnhLayCommon)) {
                        outSplitIdx            = static_cast<UINT>(k + 1);
                        outHdrRes              = hdrA;
                        outHdrW                = hdrW;
                        outHdrH                = hdrH;
                        outHdrFmt              = hdrFmt;
                        outExpectedEntryLayout = s->hdrEvLayAfter[h];
                        outSeamKind            = 2u; // POST-DLSS-FALLBACK
                        outRecordedRtSeq       = s->recordedRtSeq ? s->recordedRtSeq : hdrRecSeq;
                        outHasHwEntryProof     = true;
                        clSpin_.unlock();
                        return true;
                    }
                }
            }

            outSplitIdx            = bloomIdx;
            outHdrRes              = hdrA;
            outHdrW                = hdrW;
            outHdrH                = hdrH;
            outHdrFmt              = hdrFmt;
            outExpectedEntryLayout = hdrEntryLay;
            outSeamKind            = 3u; // PRE-BLOOM-FALLBACK
            outRecordedRtSeq       = hdrRecSeq;
            outHasHwEntryProof     = true;
            clSpin_.unlock();
            return true;
        }

        clSpin_.unlock();

        // ---- TIER 3 (DARNER / DOF-OFF GENERIC HDR SCENE RT FALLBACK) ----
        // Only activates when Tier 1 has been inactive >16 frames AND Tier 2 did not match,
        // after >=15 direct-exec misses (or once already locked onto Tier 3). Zero impact on VODKA!
        const bool t1Inactive = (lastT1 == 0u || curSeq < lastT1 || (curSeq - lastT1) > 16u);
        const bool t3Allowed  = t1Inactive &&
                                (diagNoSplitTicks_.load(std::memory_order_relaxed) >= 15u ||
                                 lastTier3Seq_.load(std::memory_order_acquire) > 0u);
        if (!t3Allowed) return false;

        return findTier3HdrFallback(num, lists, curSeq, outSplitIdx, outHdrRes, outHdrW, outHdrH,
                                    outHdrFmt, outExpectedEntryLayout, outSeamKind,
                                    outRecordedRtSeq, outHasHwEntryProof);
    }

    bool findTier3HdrFallback(UINT num, ID3D12CommandList* const* lists, uint64_t curSeq,
                              UINT& outSplitIdx, ID3D12Resource*& outHdrRes,
                              UINT64& outHdrW, UINT& outHdrH, DXGI_FORMAT& outHdrFmt,
                              uint32_t& outExpectedEntryLayout, uint8_t& outSeamKind,
                              uint64_t& outRecordedRtSeq, bool& outHasHwEntryProof) {
        UINT64 swapW = swapChainW_.load(std::memory_order_relaxed);
        UINT   swapH = swapChainH_.load(std::memory_order_relaxed);
        if (swapW == 0 && swapH == 0) {
            const UINT64 packed = albedoSizeForHdr_.load(std::memory_order_relaxed);
            swapW = packed >> 32;
            swapH = static_cast<UINT>(packed);
        }

        struct ScoredCand {
            ID3D12Resource* res   = nullptr;
            int             score = -1;
        };
        ScoredCand top[4]{};
        int topCnt = 0;

        depthSpin_.lock();
        UINT64 bestDepthW = 0;
        UINT   bestDepthH = 0;
        uint32_t bestDepthTr = 0;
        for (int i = 0; i < depthTableCount_; ++i) {
            const auto& d = depthTable_[i];
            if (!d.res || d.lastFrameSeq == 0 || curSeq < d.lastFrameSeq || (curSeq - d.lastFrameSeq) > 12u) continue;
            if (d.transitionCount >= bestDepthTr) {
                bestDepthTr = d.transitionCount;
                bestDepthW  = d.width;
                bestDepthH  = d.height;
            }
        }
        for (int i = 0; i < hdrTrackCount_; ++i) {
            const auto& e = hdrTrack_[i];
            if (!e.res || e.width < 320u || e.height < 180u) continue;
            if (e.lastSeq == 0 || curSeq < e.lastSeq || (curSeq - e.lastSeq) > 8u) continue;
            if ((e.seenMask & 0x05u) == 0u) continue; // must have transitioned write(RT/UAV)->read at least once

            int sc = 0;
            if ((e.seenMask & 0x07u) == 0x07u)      sc += 4000; // full 3->1, 1->2, 2->1 lifecycle (even if split across CLs)
            else if ((e.seenMask & 0x15u) == 0x15u) sc += 2500; // multi-pass RT + UAV scene color buffer
            else if ((e.seenMask & 0x06u) == 0x06u) sc += 1500; // read->RT->read composited scene buffer
            else if ((e.seenMask & 0x04u) != 0u)    sc += 800;  // RT->read
            else                                    sc += 400;  // UAV->read

            if (e.fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) sc += 1000;
            else if (e.fmt == DXGI_FORMAT_R11G11B10_FLOAT) sc += 400;

            if (bestDepthW > 0u && e.width == bestDepthW && e.height == bestDepthH) sc += 800;
            if (swapW > 0u && swapH > 0u &&
                std::llabs(static_cast<long long>(e.width)  - static_cast<long long>(swapW)) <= 32 &&
                std::llabs(static_cast<long long>(e.height) - static_cast<long long>(swapH)) <= 32) {
                sc += 700;
            }
            sc += static_cast<int>(std::min<uint32_t>(e.touchCount, 200u));

            int ins = topCnt;
            if (topCnt < 4) {
                topCnt++;
            } else if (sc <= top[3].score) {
                continue;
            } else {
                ins = 3;
            }
            while (ins > 0 && sc > top[ins - 1].score) {
                top[ins] = top[ins - 1];
                --ins;
            }
            top[ins] = {e.res, sc};
        }
        depthSpin_.unlock();

        if (topCnt == 0) return false;

        clSpin_.lock();
        for (int c = 0; c < topCnt; ++c) {
            ID3D12Resource* cand = top[c].res;
            // Pass A: inject right BEFORE the last CL in this batch where cand enters in RT(2)/UAV(3) -> READ(1/6)
            for (int j = static_cast<int>(num) - 1; j >= 0; --j) {
                const ClTrackEntry* clJ = findClEntryLocked(lists[j]);
                if (!clJ || clJ->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clJ->hdrEvCount; ++h) {
                    if (clJ->hdrEvRes[h] == cand &&
                        (clJ->hdrEvFirstLayBefore[h] == kEnhLayRenderTarget ||
                         clJ->hdrEvFirstLayBefore[h] == kEnhLayUAV) &&
                        (clJ->hdrEvDofMask[h] & 0x05u) != 0u) {
                        outSplitIdx            = static_cast<UINT>(j);
                        outHdrRes              = cand;
                        outHdrW                = clJ->hdrEvW[h];
                        outHdrH                = clJ->hdrEvH[h];
                        outHdrFmt              = clJ->hdrEvFmt[h];
                        outExpectedEntryLayout = clJ->hdrEvFirstLayBefore[h];
                        outSeamKind            = 4u; // HDR-FALLBACK(T3)
                        outRecordedRtSeq       = clJ->recordedRtSeq;
                        outHasHwEntryProof     = true;
                        clSpin_.unlock();
                        return true;
                    }
                }
            }
            // Pass B: inject right AFTER the last CL in this batch where cand ended write(RT/UAV)->READ(1/6)
            for (int j = static_cast<int>(num) - 1; j >= 0; --j) {
                const ClTrackEntry* clJ = findClEntryLocked(lists[j]);
                if (!clJ || clJ->hdrEvCount == 0) continue;
                for (uint32_t h = 0; h < clJ->hdrEvCount; ++h) {
                    if (clJ->hdrEvRes[h] == cand && clJ->hdrEvEndedWrite[h] &&
                        (clJ->hdrEvLayAfter[h] == kEnhLayGenericRead ||
                         clJ->hdrEvLayAfter[h] == kEnhLayShaderRes ||
                         clJ->hdrEvLayAfter[h] == kEnhLayCommon)) {
                        outSplitIdx            = static_cast<UINT>(j + 1);
                        outHdrRes              = cand;
                        outHdrW                = clJ->hdrEvW[h];
                        outHdrH                = clJ->hdrEvH[h];
                        outHdrFmt              = clJ->hdrEvFmt[h];
                        outExpectedEntryLayout = clJ->hdrEvLayAfter[h];
                        outSeamKind            = 4u; // HDR-FALLBACK(T3)
                        outRecordedRtSeq       = clJ->recordedRtSeq;
                        outHasHwEntryProof     = true;
                        clSpin_.unlock();
                        return true;
                    }
                }
            }
        }
        clSpin_.unlock();
        return false;
    }

    uint32_t queryCommittedHdrLayout(ID3D12Resource* hdrRes) {
        uint32_t lay = kEnhLayUndefined;
        depthSpin_.lock();
        for (int i = 0; i < hdrTrackCount_; ++i) {
            if (hdrTrack_[i].res == hdrRes) { lay = hdrTrack_[i].layout; break; }
        }
        depthSpin_.unlock();
        return lay;
    }

    void commitExecutedCmdLists(UINT num, ID3D12CommandList* const* lists) {
        if (num == 0 || !lists) return;
        const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
        ClDepthEvent tmp[32];
        ID3D12Resource* hResTmp[ClTrackEntry::kMaxHdrEv];
        UINT64          hWTmp[ClTrackEntry::kMaxHdrEv];
        UINT            hHTmp[ClTrackEntry::kMaxHdrEv];
        DXGI_FORMAT     hFmtTmp[ClTrackEntry::kMaxHdrEv];
        uint32_t        hLayTmp[ClTrackEntry::kMaxHdrEv];
        uint8_t         hMaskTmp[ClTrackEntry::kMaxHdrEv];
        for (UINT li = 0; li < num; ++li) {
            ID3D12CommandList* cl = lists[li];
            if (!cl) continue;
            uint32_t cnt = 0;
            uint32_t hCnt = 0;
            ID3D12Resource* albRes = nullptr;
            uint32_t albLay = kEnhLayUndefined;
            float clVpW = 0.0f, clVpH = 0.0f;

            clSpin_.lock();
            for (int i = 0; i < kMaxClTrack; ++i) {
                if (clKeys_[i] == cl) {
                    clExecuted_[i] = 1u;
                    cnt = std::min<uint32_t>(clTrack_[i].evCount, 32u);
                    if (cnt > 0) {
                        std::memcpy(tmp, clTrack_[i].events, cnt * sizeof(ClDepthEvent));
                    }
                    hCnt = std::min<uint32_t>(clTrack_[i].hdrEvCount, ClTrackEntry::kMaxHdrEv);
                    for (uint32_t h = 0; h < hCnt; ++h) {
                        hResTmp[h]  = clTrack_[i].hdrEvRes[h];
                        hWTmp[h]    = clTrack_[i].hdrEvW[h];
                        hHTmp[h]    = clTrack_[i].hdrEvH[h];
                        hFmtTmp[h]  = clTrack_[i].hdrEvFmt[h];
                        hLayTmp[h]  = clTrack_[i].hdrEvLayAfter[h];
                        hMaskTmp[h] = clTrack_[i].hdrEvDofMask[h];
                    }
                    albRes = clTrack_[i].albedoRes;
                    albLay = clTrack_[i].albedoLayoutAfter;
                    clVpW  = clTrack_[i].vpW;
                    clVpH  = clTrack_[i].vpH;
                    break;
                }
            }
            clSpin_.unlock();

            if (clVpW >= 320.0f && clVpH >= 180.0f) {
                const UINT64 tW = lastTier1SceneW_.load(std::memory_order_relaxed);
                const UINT   tH = lastTier1SceneH_.load(std::memory_order_relaxed);
                if (tW > 0u && tH > 0u &&
                    clVpW <= static_cast<float>(tW) + 0.5f && clVpW >= static_cast<float>(tW) - 32.5f &&
                    clVpH <= static_cast<float>(tH) + 0.5f && clVpH >= static_cast<float>(tH) - 32.5f) {
                    activeVpW_.store(clVpW, std::memory_order_release);
                    activeVpH_.store(clVpH, std::memory_order_release);
                }
            }

            if (cnt == 0 && hCnt == 0 && !albRes) continue;
            ID3D12Resource* newlyLockedSceneRT = nullptr;
            UINT64 newlyLockedW = 0;
            UINT   newlyLockedH = 0;
            DXGI_FORMAT newlyLockedFmt = DXGI_FORMAT_UNKNOWN;

            depthSpin_.lock();
            for (uint32_t ei = 0; ei < cnt; ++ei) {
                for (int d = 0; d < depthTableCount_; ++d) {
                    if (depthTable_[d].res == tmp[ei].res) {
                        auto& entry = depthTable_[d];
                        if (entry.lastFrameSeq != curSeq) {
                            entry.depthWriteCount = 0;
                            entry.transitionCount = 0;
                            entry.lastFrameSeq    = curSeq;
                        }
                        entry.isEnhanced = tmp[ei].isEnhanced;
                        if (tmp[ei].isEnhanced) entry.lastEnhLayout = tmp[ei].enhLayout;
                        else                    entry.lastState     = tmp[ei].stateAfter;
                        entry.transitionCount++;
                        if (tmp[ei].hadDepthWrite) entry.depthWriteCount++;
                        break;
                    }
                }
            }
            ID3D12Resource* curLockedForEvict = lastTier1SceneRT_.load(std::memory_order_relaxed);
            for (uint32_t hi = 0; hi < hCnt; ++hi) {
                bool found = false;
                for (int k = 0; k < hdrTrackCount_; ++k) {
                    if (hdrTrack_[k].res == hResTmp[hi]) {
                        hdrTrack_[k].width      = hWTmp[hi];
                        hdrTrack_[k].height     = hHTmp[hi];
                        hdrTrack_[k].fmt        = hFmtTmp[hi];
                        hdrTrack_[k].layout     = hLayTmp[hi];
                        hdrTrack_[k].lastSeq    = curSeq;
                        hdrTrack_[k].touchCount++;
                        hdrTrack_[k].seenMask  |= hMaskTmp[hi];
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    const HdrLayoutTrack rec{hResTmp[hi], hWTmp[hi], hHTmp[hi], hFmtTmp[hi],
                                             hLayTmp[hi], curSeq, 1u, hMaskTmp[hi]};
                    if (hdrTrackCount_ < kMaxHdrTrack) {
                        hdrTrack_[hdrTrackCount_++] = rec;
                    } else {
                        // LRU eviction (never evict the active locked Pre-DoF sceneRT!)
                        int evictIdx = -1;
                        uint64_t oldestSeq = UINT64_MAX;
                        for (int k = 0; k < kMaxHdrTrack; ++k) {
                            if (curLockedForEvict && hdrTrack_[k].res == curLockedForEvict) continue;
                            if (hdrTrack_[k].lastSeq <= oldestSeq) {
                                oldestSeq = hdrTrack_[k].lastSeq;
                                evictIdx  = k;
                            }
                        }
                        if (evictIdx >= 0) {
                            hdrTrack_[evictIdx] = rec;
                        }
                    }
                }
            }

            // Passive cross-batch Pre-DoF `sceneRT` discovery + GPU-serial DoF cycle boundary reset!
            bool completedDofCycle = false;
            if (hCnt > 0) {
                ID3D12Resource* curLockedRT = lastTier1SceneRT_.load(std::memory_order_relaxed);
                for (uint32_t hi = 0; hi < hCnt; ++hi) {
                    if (curLockedRT && hResTmp[hi] == curLockedRT && (hMaskTmp[hi] & 0x08u) != 0u) {
                        lastTier1SceneSeq_.store(curSeq, std::memory_order_release);
                    }
                    if ((hMaskTmp[hi] & 0x07u) == 0x07u && hResTmp[hi]) {
                        if (curLockedRT && hResTmp[hi] == curLockedRT) {
                            completedDofCycle = true;
                        }
                        bool seenUav = false;
                        bool seenEntry21 = false;
                        for (uint32_t back = 1u; back <= 12u; ++back) {
                            const uint32_t idx = (recentHdrHead_ + kRecentHdrRing - back) % kRecentHdrRing;
                            const auto& prev = recentHdrRing_[idx];
                            for (uint32_t p = 0; p < prev.count; ++p) {
                                if (prev.res[p] == hResTmp[hi]) {
                                    if ((prev.mask[p] & 0x10u) != 0u) seenUav = true;
                                    if ((prev.mask[p] & 0x0Cu) != 0u) seenEntry21 = true;
                                }
                            }
                        }
                        if (seenUav && seenEntry21) {
                            if (curLockedRT != hResTmp[hi]) {
                                lastTier1SceneRT_.store(hResTmp[hi], std::memory_order_release);
                                lastTier1SceneW_.store(hWTmp[hi], std::memory_order_release);
                                lastTier1SceneH_.store(hHTmp[hi], std::memory_order_release);
                                newlyLockedSceneRT = hResTmp[hi];
                                newlyLockedW       = hWTmp[hi];
                                newlyLockedH       = hHTmp[hi];
                                newlyLockedFmt     = hFmtTmp[hi];
                                completedDofCycle  = true;
                            }
                            lastTier1SceneSeq_.store(curSeq, std::memory_order_release);
                        }
                    }
                }
                auto& dstR = recentHdrRing_[recentHdrHead_];
                dstR.count = std::min<uint32_t>(hCnt, RecentHdrCl::kMaxEv);
                for (uint32_t hi = 0; hi < dstR.count; ++hi) {
                    dstR.res[hi]  = hResTmp[hi];
                    dstR.mask[hi] = hMaskTmp[hi];
                }
                recentHdrHead_ = (recentHdrHead_ + 1u) % kRecentHdrRing;
            }

            if (albRes && albRes == albedoRes_.load(std::memory_order_relaxed)) {
                albedoLastLayout_ = albLay;
                albedoLastSeq_    = curSeq;
            }
            depthSpin_.unlock();

            if (completedDofCycle) {
                const bool drewThisFrame = drawnInDofCycle_.exchange(false, std::memory_order_acq_rel);
                if (hasActivePrims_.load(std::memory_order_acquire) &&
                    shadersReady_.load(std::memory_order_acquire) &&
                    hdrDrawCalls_.load(std::memory_order_relaxed) > 0u) {
                    dofCycleCount_.fetch_add(1u, std::memory_order_relaxed);
                    if (!drewThisFrame) {
                        const uint32_t mc = missedDofCycles_.fetch_add(1u, std::memory_order_relaxed);
                        if (mc < 4u) {
                            char mmsg[224];
                            std::snprintf(mmsg, sizeof(mmsg),
                                          "OCumD3D12: [diag] missed DoF cycle #%u (hdrDraws=%u skipDepth=%u clEvict=%u)",
                                          mc + 1u,
                                          hdrDrawCalls_.load(std::memory_order_relaxed),
                                          hdrSkipDepth_.load(std::memory_order_relaxed),
                                          clEvictActiveCount_.load(std::memory_order_relaxed));
                            log(mmsg);
                        }
                    }
                }
            }

            if (newlyLockedSceneRT && !loggedPassiveSceneRT_.exchange(true, std::memory_order_acq_rel)) {
                char msg[224];
                std::snprintf(msg, sizeof(msg),
                              "OCumD3D12: locked Pre-DoF sceneRT=%p %llux%u fmt=%d (passive cross-batch discovery)",
                              static_cast<void*>(newlyLockedSceneRT),
                              static_cast<unsigned long long>(newlyLockedW), newlyLockedH,
                              static_cast<int>(newlyLockedFmt));
                log(msg);
            }
        }
    }

    bool selectBestDepthForFrame(UINT64 rtW, UINT rtH, DepthResInfo& outCand) {
        const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
        const float rtAspect = static_cast<float>(rtW) / static_cast<float>(std::max<UINT>(1u, rtH));

        DepthResInfo snap[kMaxKnownDepth]{};
        int cnt = 0;
        depthSpin_.lock();
        cnt = depthTableCount_;
        for (int i = 0; i < cnt; ++i) snap[i] = depthTable_[i];
        depthSpin_.unlock();

        int bestIdx = -1;
        double bestScore = -1.0;

        for (int i = 0; i < cnt; ++i) {
            const auto& e = snap[i];
            if (!e.res) continue;
            // Allow up to 64 Present ticks slack for Kerosene / DLSS-G 2x/3x/4x Multi-Frame Generation pipelining
            // (scoring below still strongly prioritizes fresh age <= 6u depth buffers!)
            if (e.lastFrameSeq == 0 || curSeq < e.lastFrameSeq || (curSeq - e.lastFrameSeq) > 64u) continue;
            // Accept ALL pixel-shader-readable Enhanced depth layouts (0=COMMON on Darner, 1=GENERIC_READ,
            // 5=DEPTH_READ, 6=SHADER_RESOURCE, 19=0x13 RAGE9 combined DEPTH_STENCIL_READ|SHADER_RESOURCE)
            const bool enhDepthReadable = (e.lastEnhLayout == kEnhLayCommon ||
                                           e.lastEnhLayout == kEnhLayGenericRead ||
                                           e.lastEnhLayout == kEnhLayShaderRes ||
                                           e.lastEnhLayout == kEnhLayDepthRead ||
                                           e.lastEnhLayout == 19u);
            if (e.isEnhanced && !enhDepthReadable) continue;

            const float texAspect = static_cast<float>(e.width) / static_cast<float>(std::max<UINT>(1u, e.height));
            if (std::fabs(texAspect - rtAspect) > 0.22f) continue;
            if (e.width < static_cast<UINT64>(rtW * 0.35) || e.width > static_cast<UINT64>(rtW * 2.20)) continue;

            const uint64_t age = curSeq - e.lastFrameSeq;
            double score = 0.0;
            // Prioritize exact 1:1 RT-resolution scene depth FIRST (immune to DLSS-G 4x Present-tick skew),
            // then recency so MainDepth (1280x720) is never displaced by a mismatched-res depth!
            if (e.width == rtW && e.height == rtH && age <= 6u) score += 4e10;
            else if (e.width == rtW && e.height == rtH)         score += 1.5e10;
            if (age == 0u)      score += 1e10;
            else if (age <= 4u) score += 6e9;
            if (e.depthWriteCount > 0) score += 4e9;
            if (!e.isEnhanced) score += 2e9;
            if (e.arraySize == 1) score += 1e8;
            score += static_cast<double>(e.width) * static_cast<double>(e.height);
            if (e.directSrv) score += 2e6;
            score += static_cast<double>(std::min<uint32_t>(e.transitionCount, 100u)) * 1e4;

            if (score > bestScore) {
                bestScore = score;
                bestIdx   = i;
            }
        }

        if (bestIdx >= 0) {
            outCand = snap[bestIdx];
            if (!loggedDepthCapture_.exchange(true, std::memory_order_acq_rel)) {
                char msg[384];
                std::snprintf(msg, sizeof(msg),
                              "OCumD3D12: captured scene depth res=%p %llux%u fmt=%d srvFmt=%d planes=%u directSrv=%d enh=%d st=0x%X lay=%u seq=%llu/%llu",
                              static_cast<void*>(outCand.res),
                              static_cast<unsigned long long>(outCand.width), outCand.height,
                              static_cast<int>(outCand.rawFmt), static_cast<int>(outCand.srvFmt),
                              static_cast<unsigned>(outCand.numPlanes), outCand.directSrv ? 1 : 0,
                              outCand.isEnhanced ? 1 : 0,
                              static_cast<unsigned>(outCand.lastState), outCand.lastEnhLayout,
                              static_cast<unsigned long long>(outCand.lastFrameSeq),
                              static_cast<unsigned long long>(curSeq));
                log(msg);
            }
            return true;
        }
        return false;
    }

    ID3D12Resource* selectLiveAlbedoForFrame(UINT64 wantW, UINT wantH) {
        const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
        depthSpin_.lock();
        ID3D12Resource* res = albedoRes_.load(std::memory_order_relaxed);
        const UINT64   aw   = albedoW_;
        const UINT     ah   = albedoH_;
        const uint32_t lay  = albedoLastLayout_;
        const uint64_t seq  = albedoLastSeq_;
        depthSpin_.unlock();
        if (!res || aw == 0 || ah == 0) return nullptr;
        if (seq == 0 || curSeq < seq || (curSeq - seq) > 12u) return nullptr;
        // Require aspect compatibility (avoids binding stale DRS/resized Albedo)
        const float wantAsp = static_cast<float>(wantW) / static_cast<float>(std::max<UINT>(1u, wantH));
        const float albAsp  = static_cast<float>(aw) / static_cast<float>(ah);
        if (std::fabs(wantAsp - albAsp) > 0.15f) return nullptr;
        // ONLY bind if ALREADY in GENERIC_READ (1) or SHADER_RESOURCE (6) -> ZERO barrier needed!
        if (lay != kEnhLayGenericRead && lay != kEnhLayShaderRes) return nullptr;
        return res;
    }

    // ---- Process-Persistent Stub Page Management (ViceHook Insert-reload safe!) ----
    static constexpr const char* kStubEnvName = "__OSTIMGTA_OCUM_D3D12_STUB_V1";

    bool ensureStubPage() {
        if (stubPage_) return true;
        char envBuf[64] = {};
        const DWORD n = GetEnvironmentVariableA(kStubEnvName, envBuf, static_cast<DWORD>(sizeof(envBuf)));
        if (n > 0 && n < sizeof(envBuf)) {
            const uintptr_t addr = static_cast<uintptr_t>(std::strtoull(envBuf, nullptr, 16));
            MEMORY_BASIC_INFORMATION mbi{};
            if (addr >= 0x10000u &&
                VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) &&
                mbi.State == MEM_COMMIT &&
                (mbi.Protect & (PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_READ)) != 0) {
                auto* cand = reinterpret_cast<OcD3D12StubPage*>(addr);
                if (cand->magic == OcD3D12StubPage::kMagic && cand->version == OcD3D12StubPage::kVersion) {
                    stubPage_ = cand;
                    return true;
                }
            }
        }
        void* mem = VirtualAlloc(nullptr, 0x1000u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!mem) return false;
        std::memset(mem, 0, 0x1000u);
        auto* page = reinterpret_cast<OcD3D12StubPage*>(mem);
        for (int i = 0; i < kStubCount; ++i) {
            initOcD3D12StubEntry(page->entries[i]);
        }
        FlushInstructionCache(GetCurrentProcess(), page, 0x1000u);
        page->version = OcD3D12StubPage::kVersion;
        std::atomic_thread_fence(std::memory_order_release);
        page->magic = OcD3D12StubPage::kMagic;
        char hex[32];
        std::snprintf(hex, sizeof(hex), "%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(page)));
        SetEnvironmentVariableA(kStubEnvName, hex);
        stubPage_ = page;
        return true;
    }

    void* resolveOrigOrSlot(void* curSlotVal, OcD3D12StubSlot s) const {
        if (stubPage_ && curSlotVal == stubPage_->codePtr(s)) {
            return stubPage_->entries[static_cast<int>(s)].origFn.load(std::memory_order_acquire);
        }
        return curSlotVal;
    }

    bool bindAndPatchSlot(void** vtSlot, OcD3D12StubSlot s, void* hookFn, void** outOrig) {
        if (!stubPage_ || !vtSlot) return false;
        auto& entry = stubPage_->entries[static_cast<int>(s)];
        void* stubPtr = static_cast<void*>(entry.code);
        void* cur = *vtSlot;
        if (cur == stubPtr) {
            void* orig = entry.origFn.load(std::memory_order_acquire);
            entry.activeHook.store(hookFn, std::memory_order_release);
            if (outOrig) *outOrig = orig;
            return orig != nullptr;
        }
        void* expectedNull = nullptr;
        entry.origFn.compare_exchange_strong(expectedNull, cur, std::memory_order_acq_rel);
        entry.activeHook.store(hookFn, std::memory_order_release);
        void* prev = nullptr;
        const bool ok = patchVtableSlotSafe(vtSlot, stubPtr, &prev);
        if (outOrig) {
            *outOrig = (prev == stubPtr) ? entry.origFn.load(std::memory_order_acquire) : prev;
        }
        return ok;
    }

    void detachAllStubHooks() {
        if (!stubPage_) return;
        for (int i = 0; i < kStubCount; ++i) {
            stubPage_->entries[i].activeHook.store(nullptr, std::memory_order_release);
        }
    }

    // ---- Command List Vtable Patching (shared .data vtables + per-CL embedded recording vtables!) ----
    static constexpr int kMaxClVts = 8;
    struct ClVtableSlot {
        void**                      vt             = nullptr;
        PFN_CmdListReset            origReset      = nullptr;
        PFN_CmdListCopyResource     origCopyRes    = nullptr;
        PFN_CmdListRSSetViewports   origRSSetVps   = nullptr;
        PFN_CmdListResourceBarrier  origBarrier    = nullptr;
        PFN_CmdListClearDSV         origClear      = nullptr;
        PFN_CmdListEnhBarrier       origEnhBarrier = nullptr;
    };

    bool isKnownClVtable(void** vt) const {
        const int n = clVtCountAtom_.load(std::memory_order_acquire);
        for (int i = 0; i < n && i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt) return true;
        }
        return false;
    }

    void patchCmdListVtable(ID3D12CommandList* rawCl) {
        if (!rawCl || !stubPage_) return;
        void** vt = *reinterpret_cast<void***>(rawCl);
        if (!vt || isKnownClVtable(vt)) return;
        std::lock_guard<std::mutex> lk(clVtMtx_);
        for (int i = 0; i < clVtCount_; ++i) {
            if (clVts_[i].vt == vt) return;
        }
        if (clVtCount_ >= kMaxClVts) return;

        // Safely verify ID3D12GraphicsCommandList7 (Enhanced Barrier @ vtable[80]) via QueryInterface
        static const GUID kIidCL7 = {0xdd171223, 0x8b61, 0x4769, {0x90, 0xe3, 0x16, 0x0c, 0xcd, 0xe4, 0xe2, 0xc1}};
        bool hasCL7 = false;
        IUnknown* q7 = nullptr;
        if (SUCCEEDED(rawCl->QueryInterface(kIidCL7, reinterpret_cast<void**>(&q7))) && q7) {
            hasCL7 = (reinterpret_cast<void*>(q7) == reinterpret_cast<void*>(rawCl));
            q7->Release();
        }

        auto& s = clVts_[clVtCount_];
        s.origReset    = reinterpret_cast<PFN_CmdListReset>(resolveOrigOrSlot(vt[10], kStubCmdReset));
        s.origCopyRes  = reinterpret_cast<PFN_CmdListCopyResource>(resolveOrigOrSlot(vt[17], kStubCmdCopyRes));
        s.origRSSetVps = reinterpret_cast<PFN_CmdListRSSetViewports>(resolveOrigOrSlot(vt[21], kStubCmdRSSetVps));
        s.origBarrier  = reinterpret_cast<PFN_CmdListResourceBarrier>(resolveOrigOrSlot(vt[26], kStubCmdBarrier));
        s.origClear    = reinterpret_cast<PFN_CmdListClearDSV>(resolveOrigOrSlot(vt[47], kStubCmdClearDSV));
        if (hasCL7) s.origEnhBarrier = reinterpret_cast<PFN_CmdListEnhBarrier>(resolveOrigOrSlot(vt[80], kStubCmdEnhBarrier));
        s.vt           = vt;
        if (!primaryOrigReset_.load(std::memory_order_relaxed))      primaryOrigReset_.store(s.origReset, std::memory_order_release);
        if (!primaryOrigCopyRes_.load(std::memory_order_relaxed))    primaryOrigCopyRes_.store(s.origCopyRes, std::memory_order_release);
        if (!primaryOrigRSSetVps_.load(std::memory_order_relaxed))   primaryOrigRSSetVps_.store(s.origRSSetVps, std::memory_order_release);
        if (!primaryOrigBarrier_.load(std::memory_order_relaxed))    primaryOrigBarrier_.store(s.origBarrier, std::memory_order_release);
        if (!primaryOrigClear_.load(std::memory_order_relaxed))      primaryOrigClear_.store(s.origClear, std::memory_order_release);
        if (hasCL7 && !primaryOrigEnhBarrier_.load(std::memory_order_relaxed)) primaryOrigEnhBarrier_.store(s.origEnhBarrier, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);

        const bool okR = bindAndPatchSlot(&vt[10], kStubCmdReset,    reinterpret_cast<void*>(&hookCmdReset),          reinterpret_cast<void**>(&s.origReset));
        bindAndPatchSlot(&vt[17], kStubCmdCopyRes,  reinterpret_cast<void*>(&hookCmdCopyRes),        reinterpret_cast<void**>(&s.origCopyRes));
        bindAndPatchSlot(&vt[21], kStubCmdRSSetVps, reinterpret_cast<void*>(&hookCmdRSSetViewports), reinterpret_cast<void**>(&s.origRSSetVps));
        const bool okB = bindAndPatchSlot(&vt[26], kStubCmdBarrier,  reinterpret_cast<void*>(&hookCmdBarrier),        reinterpret_cast<void**>(&s.origBarrier));
        const bool okC = bindAndPatchSlot(&vt[47], kStubCmdClearDSV, reinterpret_cast<void*>(&hookCmdClearDSV),       reinterpret_cast<void**>(&s.origClear));
        if (hasCL7) {
            bindAndPatchSlot(&vt[80], kStubCmdEnhBarrier, reinterpret_cast<void*>(&hookCmdEnhBarrier), reinterpret_cast<void**>(&s.origEnhBarrier));
        }
        if (okR && okB && okC) {
            ++clVtCount_;
            clVtCountAtom_.store(clVtCount_, std::memory_order_release);
            char msg[160];
            std::snprintf(msg, sizeof(msg), "OCumD3D12: hooked CL vtable[%d]=%p cl7=%d (persistent stub)",
                          clVtCount_ - 1, static_cast<void*>(vt), hasCL7 ? 1 : 0);
            log(msg);
        }
    }

    // CRITICAL FIX (v7.23): D3D12Core Agility SDK's CGraphicsCommandList::SetupVTable() memcpy's
    // the shared .data vtable (e.g. 0x45A720) into a PER-INSTANCE embedded heap vtable ([cl + 0x5D8])
    // ONCE at CreateCommandList() time, and switches `*(void***)cl` to that embedded vtable inside Reset()!
    // Therefore, any CL created BEFORE OStimGTA initialized (~7-10 CLs in GTA VI's worker pool!) had
    // unpatched slots [17, 21, 26, 47, 80] during recording while still hitting our Reset() hook via
    // the shared closed vtable — causing ~12% of random CLs (including 0x07 Bokeh DoF) to be invisible
    // and silently dropping ~4-8% of frames!
    // Checking `recVt` right after `origReset()` returns S_OK catches 100.0% of pre-existing CLs AND
    // UMD fast-path slot[21] (RSSetViewports) with a lock-free ~1ns fast path on all subsequent frames!
    void ensureRecordingVtablePatched(ID3D12GraphicsCommandList* cl) {
        if (!cl || !stubPage_) return;
        void** recVt = *reinterpret_cast<void***>(cl);
        if (!recVt) return;

        void* const stubEnh  = stubPage_->codePtr(kStubCmdEnhBarrier);
        void* const stubUEnh = stubPage_->codePtr(kStubCmdUmdEnhBarrier);
        void* const stubBar  = stubPage_->codePtr(kStubCmdBarrier);
        void* const stubUBar = stubPage_->codePtr(kStubCmdUmdBarrier);
        void* const stubClr  = stubPage_->codePtr(kStubCmdClearDSV);
        void* const stubUClr = stubPage_->codePtr(kStubCmdUmdClearDSV);
        void* const stubCpy  = stubPage_->codePtr(kStubCmdCopyRes);
        void* const stubUCpy = stubPage_->codePtr(kStubCmdUmdCopyRes);
        void* const stubVp   = stubPage_->codePtr(kStubCmdRSSetVps);
        void* const stubUVp  = stubPage_->codePtr(kStubCmdUmdRSSetVps);
        void* const origEnh  = reinterpret_cast<void*>(primaryOrigEnhBarrier_.load(std::memory_order_acquire));
        void* const origBar  = reinterpret_cast<void*>(primaryOrigBarrier_.load(std::memory_order_acquire));
        void* const origClr  = reinterpret_cast<void*>(primaryOrigClear_.load(std::memory_order_acquire));

        const bool isDirect = (cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT);
        const bool enhOk = (!origEnh || recVt[80] == stubEnh || recVt[80] == stubUEnh);
        const bool barOk = (!origBar || recVt[26] == stubBar || recVt[26] == stubUBar);
        const bool clrOk = (!origClr || recVt[47] == stubClr || recVt[47] == stubUClr);
        const bool vpOk  = (!isDirect || recVt[21] == stubVp || recVt[21] == stubUVp);
        if (enhOk && barOk && clrOk && vpOk) return;

        std::lock_guard<std::mutex> lk(clVtMtx_);
        void* const origRst = reinterpret_cast<void*>(primaryOrigReset_.load(std::memory_order_acquire));
        void* const origCpy = reinterpret_cast<void*>(primaryOrigCopyRes_.load(std::memory_order_acquire));
        void* const origVp  = reinterpret_cast<void*>(primaryOrigRSSetVps_.load(std::memory_order_acquire));

        bool patchedCore = false;
        uint32_t umdMask = 0u;
        auto patchOrUmd = [&](void** slotPtr, void* origPrimary, void* stubPrimary,
                              OcD3D12StubSlot umdSlot, void* umdHookFn, uint32_t bit) {
            void* cur = *slotPtr;
            void* stubUmd = stubPage_->codePtr(umdSlot);
            if (!cur || cur == stubPrimary || cur == stubUmd) return;
            if (origPrimary && cur == origPrimary) {
                if (patchVtableSlotSafe(slotPtr, stubPrimary, nullptr)) patchedCore = true;
            } else {
                auto& uEntry = stubPage_->entries[umdSlot];
                void* expectedNull = nullptr;
                uEntry.origFn.compare_exchange_strong(expectedNull, cur, std::memory_order_acq_rel);
                if (uEntry.origFn.load(std::memory_order_acquire) == cur) {
                    uEntry.activeHook.store(umdHookFn, std::memory_order_release);
                    if (patchVtableSlotSafe(slotPtr, stubUmd, nullptr)) {
                        patchedCore = true;
                        umdMask |= bit;
                    }
                }
            }
        };

        if (origRst && recVt[10] == origRst) {
            patchVtableSlotSafe(&recVt[10], stubPage_->codePtr(kStubCmdReset), nullptr);
            patchedCore = true;
        }
        patchOrUmd(&recVt[17], origCpy, stubCpy, kStubCmdUmdCopyRes,    reinterpret_cast<void*>(&hookCmdUmdCopyRes),    1u);
        patchOrUmd(&recVt[26], origBar, stubBar, kStubCmdUmdBarrier,    reinterpret_cast<void*>(&hookCmdUmdBarrier),    2u);
        patchOrUmd(&recVt[47], origClr, stubClr, kStubCmdUmdClearDSV,   reinterpret_cast<void*>(&hookCmdUmdClearDSV),   4u);
        if (origEnh) {
            patchOrUmd(&recVt[80], origEnh, stubEnh, kStubCmdUmdEnhBarrier, reinterpret_cast<void*>(&hookCmdUmdEnhBarrier), 8u);
        }
        if (isDirect) {
            patchOrUmd(&recVt[21], origVp, stubVp, kStubCmdUmdRSSetVps, reinterpret_cast<void*>(&hookCmdUmdRSSetViewports), 16u);
        }
        if (patchedCore) {
            const uint32_t cnt = patchedRecVtCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
            if (cnt <= 3u) {
                char msg[224];
                std::snprintf(msg, sizeof(msg),
                              "OCumD3D12: patched pre-init per-CL recording vtable #%u (cl=%p recVt=%p umd=0x%X)",
                              cnt, static_cast<void*>(cl), static_cast<void*>(recVt), umdMask);
                log(msg);
            }
        }
    }

    void unpatchAllCmdListVtables() {
        std::lock_guard<std::mutex> lk(clVtMtx_);
        if (stubPage_) {
            for (int i = 0; i < clVtCount_; ++i) {
                auto& s = clVts_[i];
                if (!s.vt) continue;
                if (s.origReset)      unpatchVtableSlotSafe(&s.vt[10], stubPage_->codePtr(kStubCmdReset),      reinterpret_cast<void*>(s.origReset));
                if (s.origCopyRes)    unpatchVtableSlotSafe(&s.vt[17], stubPage_->codePtr(kStubCmdCopyRes),    reinterpret_cast<void*>(s.origCopyRes));
                if (s.origRSSetVps)   unpatchVtableSlotSafe(&s.vt[21], stubPage_->codePtr(kStubCmdRSSetVps),   reinterpret_cast<void*>(s.origRSSetVps));
                if (s.origBarrier)    unpatchVtableSlotSafe(&s.vt[26], stubPage_->codePtr(kStubCmdBarrier),    reinterpret_cast<void*>(s.origBarrier));
                if (s.origClear)      unpatchVtableSlotSafe(&s.vt[47], stubPage_->codePtr(kStubCmdClearDSV),   reinterpret_cast<void*>(s.origClear));
                if (s.origEnhBarrier) unpatchVtableSlotSafe(&s.vt[80], stubPage_->codePtr(kStubCmdEnhBarrier), reinterpret_cast<void*>(s.origEnhBarrier));
            }
        }
        clVtCount_ = 0;
        clVtCountAtom_.store(0, std::memory_order_release);
    }

    PFN_CmdListReset findOrigReset(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origReset) return clVts_[i].origReset;
        }
        return primaryOrigReset_.load(std::memory_order_acquire);
    }
    PFN_CmdListCopyResource findOrigCopyRes(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origCopyRes) return clVts_[i].origCopyRes;
        }
        return primaryOrigCopyRes_.load(std::memory_order_acquire);
    }
    PFN_CmdListRSSetViewports findOrigRSSetVps(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origRSSetVps) return clVts_[i].origRSSetVps;
        }
        return primaryOrigRSSetVps_.load(std::memory_order_acquire);
    }
    PFN_CmdListResourceBarrier findOrigBarrier(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origBarrier) return clVts_[i].origBarrier;
        }
        return primaryOrigBarrier_.load(std::memory_order_acquire);
    }
    PFN_CmdListClearDSV findOrigClear(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origClear) return clVts_[i].origClear;
        }
        return primaryOrigClear_.load(std::memory_order_acquire);
    }
    PFN_CmdListEnhBarrier findOrigEnhBarrier(ID3D12GraphicsCommandList* cl) const {
        void** vt = *reinterpret_cast<void***>(cl);
        for (int i = 0; i < kMaxClVts; ++i) {
            if (clVts_[i].vt == vt && clVts_[i].origEnhBarrier) return clVts_[i].origEnhBarrier;
        }
        return primaryOrigEnhBarrier_.load(std::memory_order_acquire);
    }

    void emitOwnEnhTexBarrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* res,
                              uint32_t syncB, uint32_t syncA, uint32_t accB, uint32_t accA,
                              uint32_t layB, uint32_t layA, uint32_t subres = 0xFFFFFFFFu) {
        auto fn = findOrigEnhBarrier(cl);
        if (!fn) return;
        D3D12TexBarrier tb{};
        tb.SyncBefore   = syncB;
        tb.SyncAfter    = syncA;
        tb.AccessBefore = accB;
        tb.AccessAfter  = accA;
        tb.LayoutBefore = layB;
        tb.LayoutAfter  = layA;
        tb.pResource    = res;
        tb.Subresources = {subres, 0u, 0u, 0u, 0u, 0u};
        tb.Flags        = 0u;
        D3D12BarGroup grp{};
        grp.Type             = 1u; // D3D12_BARRIER_TYPE_TEXTURE
        grp.NumBarriers      = 1u;
        grp.pTextureBarriers = &tb;
        fn(cl, 1u, &grp);
    }

    void log(const char* msg) {
        if (logFn_ && msg) logFn_(msg);
    }

    static bool isWritablePage(const void* addr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(addr, &mbi, sizeof(mbi))) return false;
        constexpr DWORD kWriteMask = PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
        return (mbi.Protect & kWriteMask) != 0 && (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
    }

    static bool patchVtableSlotSafe(void** slot, void* replacement, void** outOrig) {
        if (isWritablePage(slot)) {
            void* prev = InterlockedExchangePointer(slot, replacement);
            if (outOrig) *outOrig = prev;
            return prev != nullptr;
        }
        DWORD oldProt = 0;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
        void* prev = InterlockedExchangePointer(slot, replacement);
        VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
        if (outOrig) *outOrig = prev;
        return prev != nullptr;
    }

    static void unpatchVtableSlotSafe(void** slot, void* expectedCurrent, void* restoreOrig) {
        if (isWritablePage(slot)) {
            InterlockedCompareExchangePointer(slot, restoreOrig, expectedCurrent);
            return;
        }
        DWORD oldProt = 0;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return;
        InterlockedCompareExchangePointer(slot, restoreOrig, expectedCurrent);
        VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    }

    void compileShadersAsync() {
        const std::string hlslSrc = getFluidHlslV4Source();
        ID3DBlob* vsDrp = nullptr;
        ID3DBlob* psDrp = nullptr;
        ID3DBlob* vsDec = nullptr;
        ID3DBlob* psDec = nullptr;
        ID3DBlob* vsSw  = nullptr;
        ID3DBlob* psSw  = nullptr;
        ID3DBlob* err   = nullptr;

        auto compileOne = [&](const char* entry, const char* target, UINT opt,
                              const D3D_SHADER_MACRO* macros, ID3DBlob** outBlob) -> bool {
            err = nullptr;
            HRESULT hr = fnD3DCompile_(hlslSrc.c_str(), hlslSrc.size(), "ocum_fluid_v7.hlsl",
                                       macros, nullptr, entry, target, opt, 0, outBlob, &err);
            if (FAILED(hr)) {
                if (err) { log(static_cast<const char*>(err->GetBufferPointer())); err->Release(); err = nullptr; }
                return false;
            }
            if (err) { err->Release(); err = nullptr; }
            return (*outBlob != nullptr);
        };

        // Dedicated split HDR shaders:
        //   - Drop/Stream (Kind 0+2): ~22 temps, 0 indexableTemps
        //   - Skin/Floor Decal (Kind 1): ~28 temps, 0 indexableTemps, 0 nested loops (prevents AMD RDNA2 0x887A0006 TDR!)
        //   - OSweat v2.0: ~34 temps
        static const D3D_SHADER_MACRO kDropMacros[] = {
            {"OCUM_PASS_DROP", "1"}, {"OCUM_HDR_ONLY", "1"}, {nullptr, nullptr}
        };
        static const D3D_SHADER_MACRO kDecalMacros[] = {
            {"OCUM_PASS_DECAL", "1"}, {"OCUM_HDR_ONLY", "1"}, {nullptr, nullptr}
        };

        if (!compileOne("VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, kDropMacros, &vsDrp) ||
            !compileOne("PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL2, kDropMacros, &psDrp) ||
            !compileOne("VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, kDecalMacros, &vsDec) ||
            !compileOne("PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL2, kDecalMacros, &psDec)) {
            if (vsDrp) vsDrp->Release();
            if (psDrp) psDrp->Release();
            if (vsDec) vsDec->Release();
            if (psDec) psDec->Release();
            shadersFailed_.store(true, std::memory_order_release);
            return;
        }

        // Compile lightweight OSweat v2.0 shaders (VSSweatMain + PSSweatMain) right alongside OCum
        if (compileOne("VSSweatMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, nullptr, &vsSw)) {
            if (!compileOne("PSSweatMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL2, nullptr, &psSw)) {
                vsSw->Release(); vsSw = nullptr;
            }
        }

        {
            std::lock_guard<std::mutex> lk(gpuMtx_);
            vsDropBlob_  = vsDrp;
            psDropBlob_  = psDrp;
            vsDecalBlob_ = vsDec;
            psDecalBlob_ = psDec;
            vsSweatBlob_ = vsSw;
            psSweatBlob_ = psSw;
        }
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "OCumD3D12: compiled split HDR shaders cleanly (DropPS=%zu B, DecalPS=%zu B | SweatPS=%zu B)",
                      psDrp->GetBufferSize(), psDec->GetBufferSize(),
                      psSw ? psSw->GetBufferSize() : 0u);
        log(msg);

        // Pre-warm R16G16B16A16_FLOAT PSOs (Drop + Decal + OSweat) ON THIS BACKGROUND THREAD (0ms hitch!)
        for (int waitMs = 0; waitMs < 4000 && active_.load(std::memory_order_acquire) &&
                             !targetDevice_.load(std::memory_order_acquire); waitMs += 25) {
            Sleep(25);
        }
        ID3D12Device* dev = targetDevice_.load(std::memory_order_acquire);
        if (dev && active_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lk(gpuMtx_);
            if (ensureCoreGpuReadyLocked(dev)) {
                if (!psoDropHdr_) {
                    if (createPsoForFormatLocked(DXGI_FORMAT_R16G16B16A16_FLOAT, true, vsDropBlob_, psDropBlob_, psoDropHdr_)) {
                        psoDropHdrFormat_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    }
                }
                if (!psoDecalHdr_) {
                    if (createPsoForFormatLocked(DXGI_FORMAT_R16G16B16A16_FLOAT, true, vsDecalBlob_, psDecalBlob_, psoDecalHdr_)) {
                        psoDecalHdrFormat_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    }
                }
                if (!psoSweatHdr_ && vsSweatBlob_ && psSweatBlob_) {
                    if (createPsoForFormatLocked(DXGI_FORMAT_R16G16B16A16_FLOAT, true, vsSweatBlob_, psSweatBlob_, psoSweatHdr_)) {
                        psoSweatHdrFormat_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    }
                }
                if (psoDropHdr_ && psoDecalHdr_) {
                    log(psoSweatHdr_
                            ? "OCumD3D12: pre-warmed Drop + Decal + OSweat HDR PSOs (fmt=10) on background thread (0ms hitch)"
                            : "OCumD3D12: pre-warmed Drop + Decal HDR PSOs (fmt=10) on background thread (0ms climax hitch)");
                }
            }
        }
        shadersReady_.store(true, std::memory_order_release);
    }

    void releaseDepthCopyLocked() {
        if (depthCopy_) { depthCopy_->Release(); depthCopy_ = nullptr; }
        depthCopyW_ = 0; depthCopyH_ = 0; depthCopyFmt_ = DXGI_FORMAT_UNKNOWN;
    }

    void releaseHdrCopyLocked() {
        if (hdrCopy_) { hdrCopy_->Release(); hdrCopy_ = nullptr; }
        hdrCopyW_ = 0; hdrCopyH_ = 0; hdrCopyFmt_ = DXGI_FORMAT_UNKNOWN;
        hdrCopyLayout_ = kEnhLayCommon;
    }

    bool ensureDepthCopyLocked(UINT64 w, UINT h, DXGI_FORMAT typelessFmt) {
        if (depthCopy_ && depthCopyW_ == w && depthCopyH_ == h && depthCopyFmt_ == typelessFmt) return true;
        releaseDepthCopyLocked();
        if (!device_) return false;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = typelessFmt; rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                    nullptr, IID_PPV_ARGS(&depthCopy_)))) {
            return false;
        }
        depthCopyW_ = w; depthCopyH_ = h; depthCopyFmt_ = typelessFmt;
        return true;
    }

    bool ensureHdrCopyLocked(UINT64 w, UINT h, DXGI_FORMAT fmt) {
        if (hdrCopy_ && hdrCopyW_ == w && hdrCopyH_ == h && hdrCopyFmt_ == fmt) return true;
        releaseHdrCopyLocked();
        if (!device_) return false;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = fmt; rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        // Create in COMMON layout (0) so Enhanced Barriers (COMMON -> COPY_DEST -> SHADER_RESOURCE) are 100% spec-exact!
        if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                    D3D12_RESOURCE_STATE_COMMON,
                                                    nullptr, IID_PPV_ARGS(&hdrCopy_)))) {
            return false;
        }
        hdrCopyW_ = w; hdrCopyH_ = h; hdrCopyFmt_ = fmt;
        hdrCopyLayout_ = kEnhLayCommon;
        return true;
    }

    void releaseSwapChainTargets() {
        for (int i = 0; i < 8; ++i) {
            if (backBuffers_[i]) { backBuffers_[i]->Release(); backBuffers_[i] = nullptr; }
        }
        backBufferCount_ = 0;
        if (rtvHeap_) { rtvHeap_->Release(); rtvHeap_ = nullptr; }
        releaseDepthCopyLocked();
        releaseHdrCopyLocked();
    }

    void releaseGpuResources() {
        std::lock_guard<std::mutex> lk(gpuMtx_);
        if (fence_ && fenceEvent_) {
            const UINT64 cur = fence_->GetCompletedValue();
            if (cur < fenceVal_) {
                fence_->SetEventOnCompletion(fenceVal_, fenceEvent_);
                WaitForSingleObject(fenceEvent_, 50);
            }
        }
        releaseSwapChainTargets();
        resetTracking();
        for (int i = 0; i < kFrameRingCount; ++i) {
            if (allocs_[i]) { allocs_[i]->Release(); allocs_[i] = nullptr; }
            if (cbRes_[i])  { cbRes_[i]->Unmap(0, nullptr); cbRes_[i]->Release(); cbRes_[i] = nullptr; cbPtr_[i] = nullptr; }
        }
        if (hdrRtvHeap_) { hdrRtvHeap_->Release(); hdrRtvHeap_ = nullptr; }
        if (srvHeap_)    { srvHeap_->Release(); srvHeap_ = nullptr; }
        ownCmdList_.store(nullptr, std::memory_order_release);
        if (cmdList_)     { cmdList_->Release();     cmdList_ = nullptr; }
        if (psoSweatHdr_) { psoSweatHdr_->Release(); psoSweatHdr_ = nullptr; }
        if (psoDropHdr_)  { psoDropHdr_->Release();  psoDropHdr_  = nullptr; }
        if (psoDecalHdr_) { psoDecalHdr_->Release(); psoDecalHdr_ = nullptr; }
        if (rootSig_)     { rootSig_->Release();     rootSig_     = nullptr; }
        if (fence_)       { fence_->Release();       fence_       = nullptr; }
        if (fenceEvent_)  { CloseHandle(fenceEvent_); fenceEvent_ = nullptr; }
        if (device_)      { device_->Release();      device_      = nullptr; }
        gpuCoreReady_      = false;
        psoDropHdrFormat_  = DXGI_FORMAT_UNKNOWN;
        psoDecalHdrFormat_ = DXGI_FORMAT_UNKNOWN;
        psoSweatHdrFormat_ = DXGI_FORMAT_UNKNOWN;
    }

    bool createPsoForFormatLocked(DXGI_FORMAT fmt, bool preserveAlpha,
                                  ID3DBlob* vs, ID3DBlob* ps, ID3D12PipelineState*& outPso) {
        if (!device_ || !rootSig_ || !vs || !ps) return false;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rootSig_;
        pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        pd.BlendState.AlphaToCoverageEnable  = FALSE;
        pd.BlendState.IndependentBlendEnable = FALSE;
        auto& rt = pd.BlendState.RenderTarget[0];
        rt.BlendEnable           = TRUE;
        rt.SrcBlend              = D3D12_BLEND_ONE;
        rt.DestBlend             = D3D12_BLEND_INV_SRC_ALPHA;
        rt.BlendOp               = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha         = D3D12_BLEND_ONE;
        rt.DestBlendAlpha        = D3D12_BLEND_INV_SRC_ALPHA;
        rt.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
        // CRITICAL for GTA VI HDR SceneColor (R16G16B16A16_FLOAT): preserve engine's Alpha/CoC channel untouched!
        rt.RenderTargetWriteMask = preserveAlpha
            ? (D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE)
            : D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.FrontCounterClockwise = TRUE;
        pd.RasterizerState.CullMode              = D3D12_CULL_MODE_FRONT;
        pd.RasterizerState.DepthClipEnable       = FALSE;
        pd.DepthStencilState.DepthEnable         = FALSE;
        pd.DepthStencilState.StencilEnable       = FALSE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets      = 1;
        pd.RTVFormats[0]         = fmt;
        pd.SampleDesc            = {1, 0};
        return SUCCEEDED(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&outPso)));
    }

    // Initializes device-wide objects shared by BOTH Pre-DoF HDR path and Present fallback path
    bool ensureCoreGpuReadyLocked(ID3D12Device* dev) {
        if (!dev || !vsDropBlob_ || !psDropBlob_ || !vsDecalBlob_ || !psDecalBlob_) return false;
        if (device_ && device_ != dev) return false;
        if (!device_) {
            device_ = dev;
            device_->AddRef();
            targetDevice_.store(device_, std::memory_order_release);
        }

        if (!srvHeap_) {
            D3D12_DESCRIPTOR_HEAP_DESC shd{};
            shd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            shd.NumDescriptors = kFrameRingCount * 3; // per-ring-slot [t0=gSceneDepth, t1=gSceneColor, t2=gSceneAlbedo]
            shd.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(device_->CreateDescriptorHeap(&shd, IID_PPV_ARGS(&srvHeap_)))) return false;
            srvStep_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            D3D12_SHADER_RESOURCE_VIEW_DESC nullDepth{};
            nullDepth.Format = DXGI_FORMAT_R32_FLOAT;
            nullDepth.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            nullDepth.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            nullDepth.Texture2D.MipLevels = 1;

            D3D12_SHADER_RESOURCE_VIEW_DESC nullColor{};
            nullColor.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            nullColor.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            nullColor.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            nullColor.Texture2D.MipLevels = 1;

            D3D12_SHADER_RESOURCE_VIEW_DESC nullAlb{};
            nullAlb.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            nullAlb.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            nullAlb.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            nullAlb.Texture2D.MipLevels = 1;

            D3D12_CPU_DESCRIPTOR_HANDLE ch = srvHeap_->GetCPUDescriptorHandleForHeapStart();
            for (int i = 0; i < kFrameRingCount; ++i) {
                device_->CreateShaderResourceView(nullptr, &nullDepth, ch); ch.ptr += srvStep_;
                device_->CreateShaderResourceView(nullptr, &nullColor, ch); ch.ptr += srvStep_;
                device_->CreateShaderResourceView(nullptr, &nullAlb,   ch); ch.ptr += srvStep_;
            }
        }

        if (!hdrRtvHeap_) {
            D3D12_DESCRIPTOR_HEAP_DESC rd{};
            rd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            rd.NumDescriptors = kFrameRingCount;
            if (FAILED(device_->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&hdrRtvHeap_)))) return false;
            rtvStep_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        }

        if (!rootSig_) {
            // Exact match to ocum_fluid_shader.h v7.0: b0 (CBV) + DescriptorTable(t0, t1, t2) + s0 (LinearClamp)
            D3D12_DESCRIPTOR_RANGE range{};
            range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            range.NumDescriptors     = 3;
            range.BaseShaderRegister = 0;
            range.RegisterSpace      = 0;

            D3D12_ROOT_PARAMETER rp[2]{};
            rp[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            rp[0].Descriptor.ShaderRegister = 0;
            rp[0].Descriptor.RegisterSpace  = 0;
            rp[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            rp[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            rp[1].DescriptorTable.NumDescriptorRanges = 1;
            rp[1].DescriptorTable.pDescriptorRanges   = &range;
            rp[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC ss{};
            ss.Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            ss.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            ss.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            ss.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            ss.ShaderRegister   = 0;
            ss.RegisterSpace    = 0;
            ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_ROOT_SIGNATURE_DESC rsd{};
            rsd.NumParameters     = 2;
            rsd.pParameters       = rp;
            rsd.NumStaticSamplers = 1;
            rsd.pStaticSamplers   = &ss;
            rsd.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;

            ID3DBlob* sigBlob = nullptr;
            ID3DBlob* errBlob = nullptr;
            HRESULT hr = fnSerializeRS_(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
            if (errBlob) errBlob->Release();
            if (FAILED(hr) || !sigBlob) return false;
            hr = device_->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig_));
            sigBlob->Release();
            if (FAILED(hr)) return false;
        }

        if (!allocs_[0]) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = (sizeof(FluidFrameCB) + 255u) & ~255ull;
            rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
            rd.SampleDesc = {1, 0}; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            for (int i = 0; i < kFrameRingCount; ++i) {
                if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs_[i])))) return false;
                if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                            IID_PPV_ARGS(&cbRes_[i])))) return false;
                D3D12_RANGE rr{0, 0};
                cbRes_[i]->Map(0, &rr, reinterpret_cast<void**>(&cbPtr_[i]));
                ringFence_[i] = 0;
            }
        }

        if (!cmdList_) {
            if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs_[0], nullptr, IID_PPV_ARGS(&cmdList_)))) return false;
            cmdList_->Close();
            ownCmdList_.store(cmdList_, std::memory_order_release);
        }
        if (!fence_) {
            if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
            fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }

        gpuCoreReady_ = true;
        return true;
    }

    // Populates camera-relative CB matrices & world-space positions in double precision
    bool prepareCameraRelativeCB(FluidFrameCB& snap, const FluidCamState& camSnap, int count,
                                 float W, float H, float vpW, float vpH, bool reversedZ,
                                 bool hasDepth, float sceneColorMode, bool hasAlbedo) {
        const float effVpW   = (vpW >= 320.0f && vpW <= W + 0.5f) ? vpW : W;
        const float effVpH   = (vpH >= 180.0f && vpH <= H + 0.5f) ? vpH : H;
        const float fbAspect = effVpW / effVpH;
        const float effAspect = (std::isfinite(camSnap.aspect) && camSnap.aspect >= 0.45f && camSnap.aspect <= 5.5f)
                                    ? camSnap.aspect
                                    : fbAspect;
        if (!buildViewProjAndInvCameraRelative(camSnap, fbAspect, reversedZ, snap.viewProj, snap.invViewProj)) {
            return false;
        }
        const double cx = static_cast<double>(camSnap.pos[0]);
        const double cy = static_cast<double>(camSnap.pos[1]);
        const double cz = static_cast<double>(camSnap.pos[2]);
        for (int pi = 0; pi < count; ++pi) {
            auto& pr = snap.prims[pi];
            pr.posRadius[0] = static_cast<float>(static_cast<double>(pr.posRadius[0]) - cx);
            pr.posRadius[1] = static_cast<float>(static_cast<double>(pr.posRadius[1]) - cy);
            pr.posRadius[2] = static_cast<float>(static_cast<double>(pr.posRadius[2]) - cz);
            if (pr.rightKind[3] > 1.5f && pr.rightKind[3] < 2.5f) {
                pr.rightKind[0] = static_cast<float>(static_cast<double>(pr.rightKind[0]) - cx);
                pr.rightKind[1] = static_cast<float>(static_cast<double>(pr.rightKind[1]) - cy);
                pr.rightKind[2] = static_cast<float>(static_cast<double>(pr.rightKind[2]) - cz);
            }
        }
        if (snap.sceneLightPos[3] > 0.0f) {
            snap.sceneLightPos[0] = static_cast<float>(static_cast<double>(snap.sceneLightPos[0]) - cx);
            snap.sceneLightPos[1] = static_cast<float>(static_cast<double>(snap.sceneLightPos[1]) - cy);
            snap.sceneLightPos[2] = static_cast<float>(static_cast<double>(snap.sceneLightPos[2]) - cz);
        }
        if (snap.faceMouth[3] > 0.0f) {
            snap.faceMouth[0] = static_cast<float>(static_cast<double>(snap.faceMouth[0]) - cx);
            snap.faceMouth[1] = static_cast<float>(static_cast<double>(snap.faceMouth[1]) - cy);
            snap.faceMouth[2] = static_cast<float>(static_cast<double>(snap.faceMouth[2]) - cz);
        }
        if (snap.oralShaftB[3] > 0.5f) {
            snap.oralShaftA[0] = static_cast<float>(static_cast<double>(snap.oralShaftA[0]) - cx);
            snap.oralShaftA[1] = static_cast<float>(static_cast<double>(snap.oralShaftA[1]) - cy);
            snap.oralShaftA[2] = static_cast<float>(static_cast<double>(snap.oralShaftA[2]) - cz);
            snap.oralShaftB[0] = static_cast<float>(static_cast<double>(snap.oralShaftB[0]) - cx);
            snap.oralShaftB[1] = static_cast<float>(static_cast<double>(snap.oralShaftB[1]) - cy);
            snap.oralShaftB[2] = static_cast<float>(static_cast<double>(snap.oralShaftB[2]) - cz);
        }
        snap.camPosCount[0]  = 0.0f; snap.camPosCount[1] = 0.0f; snap.camPosCount[2] = 0.0f;
        snap.camPosCount[3]  = static_cast<float>(count);
        snap.camRightFov[0]  = camSnap.right[0]; snap.camRightFov[1] = camSnap.right[1]; snap.camRightFov[2] = camSnap.right[2];
        snap.camRightFov[3]  = effAspect;
        snap.camUpTime[0]    = camSnap.up[0];    snap.camUpTime[1]   = camSnap.up[1];    snap.camUpTime[2]   = camSnap.up[2];
        snap.screenInfo[0]   = 1.0f / W;         snap.screenInfo[1]  = 1.0f / H;
        snap.screenInfo[2]   = W;                snap.screenInfo[3]  = H;
        snap.viewportInfo[0] = 1.0f / effVpW;    snap.viewportInfo[1] = 1.0f / effVpH;
        snap.viewportInfo[2] = effVpW / W;       snap.viewportInfo[3] = effVpH / H;
        snap.depthParams[0]  = hasDepth ? 1.0f : 0.0f;
        snap.depthParams[1]  = sceneColorMode;   // 0=ModeB, 1=SDR ModeA, 2=Linear HDR ModeA
        snap.depthParams[2]  = reversedZ ? 1.0f : 0.0f;
        snap.depthParams[3]  = hasAlbedo ? 1.0f : 0.0f;
        return true;
    }

    struct PreparedHdrDraw {
        FluidFrameCB snap{};
        FluidCamState camSnap{};
        int count = 0;
        float vpW = 0.0f;
        float vpH = 0.0f;
        D3D12_BOX copyBox{};
        D3D12_RECT scissor{};
        bool useFullCopy = true;
    };

    static bool computeVisibleScreenBox(const FluidFrameCB& snap, const FluidCamState& camSnap,
                                        int count, float vpW, float vpH, UINT64 hdrW, UINT hdrH,
                                        D3D12_BOX& outCopyBox, D3D12_RECT& outScissor, bool& outUseFullCopy) {
        if (count <= 0 || !camSnap.valid || vpW < 320.0f || vpH < 180.0f) return false;
        const float fbAspect = vpW / vpH;
        const float aspect = (std::isfinite(camSnap.aspect) && camSnap.aspect >= 0.45f && camSnap.aspect <= 5.5f)
                                 ? camSnap.aspect : fbAspect;
        const float fovDeg = std::clamp(camSnap.fovDeg, 8.0f, 145.0f);
        const float tanHalfY = std::tan(fovDeg * 0.5f * (3.14159265358979323846f / 180.0f));
        const float tanHalfX = tanHalfY * aspect;
        if (tanHalfY <= 1e-4f || tanHalfX <= 1e-4f) return false;

        const float cotX = 1.0f / tanHalfX;
        const float cotY = 1.0f / tanHalfY;
        const float shX  = (std::isfinite(camSnap.shearX) && std::fabs(camSnap.shearX) < 0.25f) ? camSnap.shearX : 0.0f;
        const float shY  = (std::isfinite(camSnap.shearY) && std::fabs(camSnap.shearY) < 0.25f) ? camSnap.shearY : 0.0f;
        const float nearZ = std::clamp(camSnap.nearClip, 0.005f, 5.0f);

        float minX = vpW, minY = vpH, maxX = 0.0f, maxY = 0.0f;
        bool anyVis = false;
        bool fullScreen = false;

        for (int pi = 0; pi < count; ++pi) {
            const auto& pr = snap.prims[pi];
            const float kind = pr.rightKind[3];
            float wx = pr.posRadius[0], wy = pr.posRadius[1], wz = pr.posRadius[2];
            float rad = 0.15f;
            float maxDist = 18.0f;
            if (kind < 0.5f) {
                rad = std::max(pr.posRadius[3] * 4.0f, 0.06f);
            } else if (kind > 1.5f && kind < 2.5f) {
                const float bx = pr.rightKind[0], by = pr.rightKind[1], bz = pr.rightKind[2];
                const float ex = bx - wx, ey = by - wy, ez = bz - wz;
                wx = 0.5f * (wx + bx);
                wy = 0.5f * (wy + by);
                wz = 0.5f * (wz + bz);
                const float halfLen = 0.5f * std::sqrt(ex * ex + ey * ey + ez * ez);
                rad = halfLen + std::max(pr.posRadius[3], pr.upAge[0]) * 2.5f + 0.03f;
            } else {
                const float hx = pr.posRadius[3], hy = pr.upAge[3], hz = pr.normAlpha[3];
                rad = std::sqrt(hx * hx + hy * hy + hz * hz) + 0.02f;
                if (kind > 2.5f) maxDist = 7.5f;
            }
            if (!std::isfinite(wx + wy + wz + rad)) continue;

            const float dx = wx - camSnap.pos[0];
            const float dy = wy - camSnap.pos[1];
            const float dz = wz - camSnap.pos[2];
            const float z  = dx * camSnap.fwd[0] + dy * camSnap.fwd[1] + dz * camSnap.fwd[2];
            if (z + rad <= nearZ) continue;
            if (z - rad > maxDist) continue;
            if (z - rad <= nearZ + 0.02f) {
                fullScreen = true;
                anyVis = true;
                break;
            }

            const float x = dx * camSnap.right[0] + dy * camSnap.right[1] + dz * camSnap.right[2];
            const float y = dx * camSnap.up[0]    + dy * camSnap.up[1]    + dz * camSnap.up[2];
            const float ndcCx = (x * cotX) / z - shX;
            const float ndcCy = (y * cotY) / z - shY;
            const float zMin  = std::max(z - rad, 0.05f);
            const float ndcRx = (rad * cotX) / zMin;
            const float ndcRy = (rad * cotY) / zMin;
            if (ndcCx + ndcRx < -1.0f || ndcCx - ndcRx > 1.0f ||
                ndcCy + ndcRy < -1.0f || ndcCy - ndcRy > 1.0f) {
                continue;
            }

            const float px0 = ((ndcCx - ndcRx) * 0.5f + 0.5f) * vpW;
            const float px1 = ((ndcCx + ndcRx) * 0.5f + 0.5f) * vpW;
            const float py0 = (0.5f - (ndcCy + ndcRy) * 0.5f) * vpH;
            const float py1 = (0.5f - (ndcCy - ndcRy) * 0.5f) * vpH;
            if (px0 < minX) minX = px0;
            if (px1 > maxX) maxX = px1;
            if (py0 < minY) minY = py0;
            if (py1 > maxY) maxY = py1;
            anyVis = true;
        }

        if (!anyVis) return false;

        const LONG maxW = static_cast<LONG>(hdrW);
        const LONG maxH = static_cast<LONG>(hdrH);
        const LONG vpMaxW = std::min<LONG>(maxW, static_cast<LONG>(std::lround(vpW)));
        const LONG vpMaxH = std::min<LONG>(maxH, static_cast<LONG>(std::lround(vpH)));
        if (fullScreen) {
            outCopyBox     = {0u, 0u, 0u, static_cast<UINT>(hdrW), hdrH, 1u};
            outScissor     = {0, 0, vpMaxW, vpMaxH};
            outUseFullCopy = true;
            return true;
        }

        constexpr LONG kPadPx = 48;
        const LONG left   = std::max<LONG>(0, static_cast<LONG>(std::floor(minX)) - kPadPx) & ~7L;
        const LONG top    = std::max<LONG>(0, static_cast<LONG>(std::floor(minY)) - kPadPx) & ~7L;
        const LONG right  = std::min<LONG>(maxW, (static_cast<LONG>(std::ceil(maxX)) + kPadPx + 7L) & ~7L);
        const LONG bottom = std::min<LONG>(maxH, (static_cast<LONG>(std::ceil(maxY)) + kPadPx + 7L) & ~7L);
        if (right <= left || bottom <= top) return false;

        outCopyBox = {static_cast<UINT>(left), static_cast<UINT>(top), 0u,
                      static_cast<UINT>(right), static_cast<UINT>(bottom), 1u};
        outScissor = {left, top, std::min<LONG>(right, vpMaxW), std::min<LONG>(bottom, vpMaxH)};
        if (outScissor.right <= outScissor.left || outScissor.bottom <= outScissor.top) return false;

        const uint64_t boxArea  = static_cast<uint64_t>(right - left) * static_cast<uint64_t>(bottom - top);
        const uint64_t fullArea = hdrW * static_cast<uint64_t>(hdrH);
        outUseFullCopy = (fullArea == 0u || (boxArea * 100u >= fullArea * 82u));
        return true;
    }

    bool prepareHdrDrawFrame(UINT64 hdrW, UINT hdrH, uint8_t seamKind, uint64_t recordedRtSeq,
                             PreparedHdrDraw& out) {
        if (hdrW < 320 || hdrH < 180) return false;
        if (!hasActivePrims_.load(std::memory_order_acquire)) return false;
        if (!shadersReady_.load(std::memory_order_acquire)) return false;

        FluidPrimSyncMeta metaSnap[kMaxFluidPrimitives]{};
        bool hasMeta = false;
        {
            std::lock_guard<std::mutex> lk(frameMtx_);
            out.count   = pendingCount_;
            out.snap    = pendingCB_;
            out.camSnap = pendingCam_;
            hasMeta     = hasPendingMeta_;
            if (hasMeta && out.count > 0) {
                std::memcpy(metaSnap, pendingMeta_, static_cast<size_t>(out.count) * sizeof(FluidPrimSyncMeta));
            }
        }

        // Full native render-FPS fluid physics step + exact Frame-K bone/camera sync & primitive repack!
        if (auto syncFn = presentSyncFn_.load(std::memory_order_acquire)) {
            syncFn(out.snap, out.camSnap, (hasMeta && out.count > 0) ? metaSnap : nullptr, out.count, recordedRtSeq);
            out.count = std::clamp(out.count, 0, kMaxFluidPrimitives);
            out.snap.camPosCount[3] = static_cast<float>(out.count);
        }
        if (out.count <= 0) return false;

        const float W = static_cast<float>(hdrW);
        const float H = static_cast<float>(hdrH);
        float vpW = activeVpW_.load(std::memory_order_acquire);
        float vpH = activeVpH_.load(std::memory_order_acquire);
        if (seamKind != 1u || vpW < W - 32.5f || vpW > W + 0.5f || vpH < H - 32.5f || vpH > H + 0.5f) {
            vpW = W;
            vpH = H;
        }
        out.vpW = vpW;
        out.vpH = vpH;

        return computeVisibleScreenBox(out.snap, out.camSnap, out.count, vpW, vpH, hdrW, hdrH,
                                       out.copyBox, out.scissor, out.useFullCopy);
    }

    // ========================================================================
    //  PRIMARY v7.0 PATH: PRE-DOF LINEAR HDR INJECTION (on main graphics queue)
    // ========================================================================
    bool renderIntoHdrTarget(ID3D12CommandQueue* queue, ID3D12Resource* hdrRT,
                             UINT64 hdrW, UINT hdrH, DXGI_FORMAT hdrFmt,
                             uint32_t entryLayout, uint8_t seamKind, uint8_t seamSubTier,
                             UINT splitIdx, UINT totalLists, uint64_t recordedRtSeq,
                             PreparedHdrDraw& prep) {
        if (!queue || !hdrRT || hdrW < 320 || hdrH < 180 || prep.count <= 0) return false;
        if (!hasActivePrims_.load(std::memory_order_acquire)) return false;
        if (!shadersReady_.load(std::memory_order_acquire)) return false;

        FluidFrameCB& snap = prep.snap;
        const FluidCamState& camSnap = prep.camSnap;
        const int count = prep.count;
        const float vpW = prep.vpW;
        const float vpH = prep.vpH;

        std::lock_guard<std::mutex> glk(gpuMtx_);
        if (deviceRemoved_) return false;
        ID3D12Device* qDev = nullptr;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&qDev))) || !qDev) return false;
        const bool coreOk = ensureCoreGpuReadyLocked(qDev);
        qDev->Release();
        if (!coreOk || !fence_) return false;

        const UINT64 completedFence = fence_->GetCompletedValue();
        if (completedFence == UINT64_MAX) {
            deviceRemoved_ = true;
            char reason[160];
            std::snprintf(reason, sizeof(reason),
                          "OCumD3D12: device removed (0x%08X), stopping fluid renderer cleanly",
                          static_cast<unsigned>(device_ ? device_->GetDeviceRemovedReason() : 0u));
            log(reason);
            return false;
        }

        const int sweatCount = std::clamp(static_cast<int>(std::lround(snap.sweatInfo[0])), 0, count);
        const int cumCount   = count - sweatCount;
        const int dropCount  = std::clamp(static_cast<int>(std::lround(snap.sweatInfo[3])), 0, cumCount);
        const int decalCount = cumCount - dropCount;
        const bool needPsoDrop  = (dropCount > 0 && (!psoDropHdr_ || psoDropHdrFormat_ != hdrFmt));
        const bool needPsoDecal = (decalCount > 0 && (!psoDecalHdr_ || psoDecalHdrFormat_ != hdrFmt));
        const bool needPsoSweat = (sweatCount > 0 && vsSweatBlob_ && psSweatBlob_ &&
                                   (!psoSweatHdr_ || psoSweatHdrFormat_ != hdrFmt));
        const bool needHdrCopy  = (!hdrCopy_ || hdrCopyW_ != hdrW || hdrCopyH_ != hdrH || hdrCopyFmt_ != hdrFmt);
        const bool replacingInFlight =
            (needPsoDrop && psoDropHdr_ != nullptr) ||
            (needPsoDecal && psoDecalHdr_ != nullptr) ||
            (needPsoSweat && psoSweatHdr_ != nullptr) ||
            (needHdrCopy && hdrCopy_ != nullptr);
        if (replacingInFlight && fenceVal_ > 0 && completedFence < fenceVal_) {
            fence_->SetEventOnCompletion(fenceVal_, fenceEvent_);
            if (WaitForSingleObject(fenceEvent_, 50) != WAIT_OBJECT_0 ||
                fence_->GetCompletedValue() < fenceVal_) {
                return false;
            }
        }

        if (needPsoDrop) {
            if (psoDropHdr_) { psoDropHdr_->Release(); psoDropHdr_ = nullptr; }
            if (!createPsoForFormatLocked(hdrFmt, true /*preserveAlpha*/, vsDropBlob_, psDropBlob_, psoDropHdr_)) return false;
            psoDropHdrFormat_ = hdrFmt;
        }
        if (needPsoDecal) {
            if (psoDecalHdr_) { psoDecalHdr_->Release(); psoDecalHdr_ = nullptr; }
            if (!createPsoForFormatLocked(hdrFmt, true /*preserveAlpha*/, vsDecalBlob_, psDecalBlob_, psoDecalHdr_)) return false;
            psoDecalHdrFormat_ = hdrFmt;
        }
        if (needPsoSweat) {
            if (psoSweatHdr_) { psoSweatHdr_->Release(); psoSweatHdr_ = nullptr; }
            if (createPsoForFormatLocked(hdrFmt, true /*preserveAlpha*/, vsSweatBlob_, psSweatBlob_, psoSweatHdr_)) {
                psoSweatHdrFormat_ = hdrFmt;
            }
        }
        if (!ensureHdrCopyLocked(hdrW, hdrH, hdrFmt)) return false;

        const float W = static_cast<float>(hdrW);
        const float H = static_cast<float>(hdrH);
        const uint32_t c0 = clearZeroCount_.load(std::memory_order_relaxed);
        const uint32_t c1 = clearOneCount_.load(std::memory_order_relaxed);
        const bool reversedZ = (c0 > 0u) ? true : ((c1 > 0u) ? false : true);

        DepthResInfo depthCand{};
        bool hasDepth = selectBestDepthForFrame(hdrW, hdrH, depthCand);
        lastHadDepth_.store(hasDepth, std::memory_order_relaxed);
        if (!hasDepth) {
            hdrSkipDepth_.fetch_add(1u, std::memory_order_relaxed);
            if (skipDiagCount_.fetch_add(1u, std::memory_order_relaxed) < 4u) {
                char dmsg[224];
                std::snprintf(dmsg, sizeof(dmsg),
                              "OCumD3D12: [diag] skip HDR draw: no readable depth for %llux%u (depthTable=%d curSeq=%llu)",
                              static_cast<unsigned long long>(hdrW), hdrH,
                              knownDepthCount_.load(std::memory_order_relaxed),
                              static_cast<unsigned long long>(frameSeq_.load(std::memory_order_relaxed)));
                log(dmsg);
            }
            return false;
        }

        ID3D12Resource* albedoRes = selectLiveAlbedoForFrame(hdrW, hdrH);
        const bool hasAlbedo = (albedoRes != nullptr);

        if (!prepareCameraRelativeCB(snap, camSnap, count, W, H, vpW, vpH, reversedZ, hasDepth, 2.0f /*Linear HDR*/, hasAlbedo)) {
            return false;
        }

        const int slot = ringIdx_;
        ringIdx_ = (ringIdx_ + 1) % kFrameRingCount;

        if (ringFence_[slot] > 0 && fence_->GetCompletedValue() < ringFence_[slot]) {
            fence_->SetEventOnCompletion(ringFence_[slot], fenceEvent_);
            WaitForSingleObject(fenceEvent_, 200);
        }

        // Write per-ring-slot SRVs: [t0=gSceneDepth, t1=gSceneColor(hdrCopy_), t2=gSceneAlbedo]
        if (!depthCand.directSrv) return false; // GTA VI depth (fmt=19) always supports direct zero-copy SRV
        ID3D12Resource* depthSrvRes = depthCand.res;
        const bool usingDepthCopy = false;
        {
            D3D12_CPU_DESCRIPTOR_HANDLE hSrv = srvHeap_->GetCPUDescriptorHandleForHeapStart();
            hSrv.ptr += static_cast<SIZE_T>(slot * 3) * srvStep_;

            // t0: Depth SRV
            D3D12_SHADER_RESOURCE_VIEW_DESC dSrv{};
            dSrv.Format                  = depthCand.srvFmt;
            dSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (!usingDepthCopy && depthCand.arraySize > 1) {
                dSrv.ViewDimension                  = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                dSrv.Texture2DArray.MipLevels       = 1;
                dSrv.Texture2DArray.ArraySize       = 1;
            } else {
                dSrv.ViewDimension       = D3D12_SRV_DIMENSION_TEXTURE2D;
                dSrv.Texture2D.MipLevels = 1;
            }
            device_->CreateShaderResourceView(depthSrvRes, &dSrv, hSrv);
            hSrv.ptr += srvStep_;

            // t1: Linear HDR Scene Color Copy SRV
            D3D12_SHADER_RESOURCE_VIEW_DESC cSrv{};
            cSrv.Format                  = hdrFmt;
            cSrv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            cSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            cSrv.Texture2D.MipLevels     = 1;
            device_->CreateShaderResourceView(hdrCopy_, &cSrv, hSrv);
            hSrv.ptr += srvStep_;

            // t2: Live GBuffer Diffuse Albedo SRV (sRGB -> auto-linearized by hardware!) or Null SRV
            D3D12_SHADER_RESOURCE_VIEW_DESC aSrv{};
            aSrv.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            aSrv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            aSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            aSrv.Texture2D.MipLevels     = 1;
            device_->CreateShaderResourceView(hasAlbedo ? albedoRes : nullptr, &aSrv, hSrv);
        }

        // Write per-ring-slot RTV for hdrRT (supports ping-pong / pointer changes seamlessly!)
        D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv = hdrRtvHeap_->GetCPUDescriptorHandleForHeapStart();
        hdrRtv.ptr += static_cast<SIZE_T>(slot) * rtvStep_;
        D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format        = hdrFmt;
        rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device_->CreateRenderTargetView(hdrRT, &rtvd, hdrRtv);

        std::memcpy(cbPtr_[slot], &snap, sizeof(FluidFrameCB));

        ID3D12PipelineState* initPso = (sweatCount > 0 && psoSweatHdr_) ? psoSweatHdr_
                                     : ((dropCount > 0 && psoDropHdr_) ? psoDropHdr_ : psoDecalHdr_);
        if (!initPso) return false;
        if (FAILED(allocs_[slot]->Reset())) return false;
        if (FAILED(cmdList_->Reset(allocs_[slot], initPso))) return false;

        // ---- 1. Copy non-swapchain HDR Scene Color (`hdrRT` -> `hdrCopy_`) using pure Enhanced Barriers! ----
        const bool hasEnhFn = (findOrigEnhBarrier(cmdList_) != nullptr);
        const uint32_t entrySync = (entryLayout == kEnhLayRenderTarget) ? kEnhSyncRenderTarget : kEnhSyncAll;
        const uint32_t entryAcc  = (entryLayout == kEnhLayRenderTarget) ? kEnhAccRenderTarget
                                 : ((entryLayout == kEnhLayUAV)         ? kEnhAccUAV
                                 : ((entryLayout == kEnhLayCommon)      ? 0u
                                 : ((entryLayout == kEnhLayGenericRead) ? kEnhAccGenericRead : kEnhAccShaderRes)));
        const D3D12_RESOURCE_STATES legacyEntryState =
            (entryLayout == kEnhLayRenderTarget) ? D3D12_RESOURCE_STATE_RENDER_TARGET
          : ((entryLayout == kEnhLayUAV)         ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
          : ((entryLayout == kEnhLayCommon)      ? D3D12_RESOURCE_STATE_COMMON
                                                 : D3D12_RESOURCE_STATE_GENERIC_READ));

        if (hasEnhFn) {
            const uint32_t copySyncB = (hdrCopyLayout_ == kEnhLayCommon) ? kEnhSyncAll : kEnhSyncPixelShading;
            const uint32_t copyAccB  = (hdrCopyLayout_ == kEnhLayCommon) ? 0u : kEnhAccShaderRes;
            emitOwnEnhTexBarrier(cmdList_, hdrRT,
                                 entrySync,            kEnhSyncCopy,
                                 entryAcc,             kEnhAccCopySource,
                                 entryLayout,          kEnhLayCopySource);
            emitOwnEnhTexBarrier(cmdList_, hdrCopy_,
                                 copySyncB,            kEnhSyncCopy,
                                 copyAccB,             kEnhAccCopyDest,
                                 hdrCopyLayout_,       kEnhLayCopyDest);
        } else {
            D3D12_RESOURCE_BARRIER b[2]{};
            b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[0].Transition = {hdrRT, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               legacyEntryState, D3D12_RESOURCE_STATE_COPY_SOURCE};
            b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[1].Transition = {hdrCopy_, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               (hdrCopyLayout_ == kEnhLayCommon) ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                               D3D12_RESOURCE_STATE_COPY_DEST};
            cmdList_->ResourceBarrier(2, b);
        }

        if (prep.useFullCopy) {
            cmdList_->CopyResource(hdrCopy_, hdrRT);
        } else {
            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource        = hdrCopy_;
            dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0u;
            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource        = hdrRT;
            srcLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            srcLoc.SubresourceIndex = 0u;
            cmdList_->CopyTextureRegion(&dstLoc, prep.copyBox.left, prep.copyBox.top, 0u, &srcLoc, &prep.copyBox);
        }

        // Transition `hdrRT` -> RENDER_TARGET (for fluid draw) & `hdrCopy_` -> SHADER_RESOURCE (for t1 Snell refraction + lighting)
        if (hasEnhFn) {
            emitOwnEnhTexBarrier(cmdList_, hdrRT,
                                 kEnhSyncCopy,         kEnhSyncRenderTarget,
                                 kEnhAccCopySource,    kEnhAccRenderTarget,
                                 kEnhLayCopySource,    kEnhLayRenderTarget);
            emitOwnEnhTexBarrier(cmdList_, hdrCopy_,
                                 kEnhSyncCopy,         kEnhSyncPixelShading,
                                 kEnhAccCopyDest,      kEnhAccShaderRes,
                                 kEnhLayCopyDest,      kEnhLayShaderRes);
        } else {
            D3D12_RESOURCE_BARRIER b[2]{};
            b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[0].Transition = {hdrRT, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
            b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[1].Transition = {hdrCopy_, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
            cmdList_->ResourceBarrier(2, b);
        }
        hdrCopyLayout_ = kEnhLayShaderRes;

        // ---- 2. Prepare Depth SRV barrier (Plane 0 only; Enhanced depth & Albedo are ALREADY readable -> 0 barriers!) ----
        const UINT depthSubres = (depthCand.numPlanes > 1) ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bool transitionedLegacyDepth = false;
        if (!usingDepthCopy && !depthCand.isEnhanced) {
            if ((depthCand.lastState & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) == 0) {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition = {depthCand.res, depthSubres, depthCand.lastState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
                cmdList_->ResourceBarrier(1, &b);
                transitionedLegacyDepth = true;
            }
        }

        // ---- 3. Draw 3D Volumetric OCum Fluid into GTA VI's Pre-DoF Linear HDR Scene Color! ----
        cmdList_->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
        D3D12_VIEWPORT vp{0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f};
        cmdList_->RSSetViewports(1, &vp);
        cmdList_->RSSetScissorRects(1, &prep.scissor);

        ID3D12DescriptorHeap* heaps[] = {srvHeap_};
        cmdList_->SetDescriptorHeaps(1, heaps);
        cmdList_->SetGraphicsRootSignature(rootSig_);
        cmdList_->SetGraphicsRootConstantBufferView(0, cbRes_[slot]->GetGPUVirtualAddress());
        D3D12_GPU_DESCRIPTOR_HANDLE gSrv = srvHeap_->GetGPUDescriptorHandleForHeapStart();
        gSrv.ptr += static_cast<UINT64>(slot * 3) * srvStep_;
        cmdList_->SetGraphicsRootDescriptorTable(1, gSrv);

        cmdList_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12PipelineState* curPso = initPso;
        // Pass 1: OSweat v2.0 bare-skin micro-film + 3D refractive sweat beads + gravity rollers (drawn UNDER OCum!)
        if (sweatCount > 0 && psoSweatHdr_) {
            if (curPso != psoSweatHdr_) { cmdList_->SetPipelineState(psoSweatHdr_); curPso = psoSweatHdr_; }
            cmdList_->DrawInstanced(kObbVertsPerInst, static_cast<UINT>(sweatCount), 0u, 0u);
        }
        // Pass 2: OCum airborne droplets & viscoelastic streams/filaments (Kind 0 + Kind 2, dedicated 22-temp shader!)
        if (dropCount > 0 && psoDropHdr_) {
            if (curPso != psoDropHdr_) { cmdList_->SetPipelineState(psoDropHdr_); curPso = psoDropHdr_; }
            cmdList_->DrawInstanced(6u, static_cast<UINT>(dropCount), 0u, 0u);
        }
        // Pass 3: OCum skin & floor decals (Kind 1, dedicated 28-temp single-pass shader — zero RDNA2 VGPR spill!)
        if (decalCount > 0 && psoDecalHdr_) {
            if (curPso != psoDecalHdr_) { cmdList_->SetPipelineState(psoDecalHdr_); curPso = psoDecalHdr_; }
            cmdList_->DrawInstanced(kObbVertsPerInst, static_cast<UINT>(decalCount), 0u, 0u);
        }

        // ---- 4. Restore `hdrRT` to EXACT `entryLayout` (e.g. GENERIC_READ (1) for CL[9] DoF!) + restore Depth state ----
        if (entryLayout != kEnhLayRenderTarget) {
            if (hasEnhFn) {
                emitOwnEnhTexBarrier(cmdList_, hdrRT,
                                     kEnhSyncRenderTarget, kEnhSyncAll,
                                     kEnhAccRenderTarget,  entryAcc,
                                     kEnhLayRenderTarget,  entryLayout);
            } else {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition = {hdrRT, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                D3D12_RESOURCE_STATE_RENDER_TARGET, legacyEntryState};
                cmdList_->ResourceBarrier(1, &b);
            }
        }
        if (transitionedLegacyDepth) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {depthCand.res, depthSubres, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, depthCand.lastState};
            cmdList_->ResourceBarrier(1, &b);
        }

        if (SUCCEEDED(cmdList_->Close())) {
            ID3D12CommandList* list = cmdList_;
            if (origExec_) origExec_(queue, 1, &list);
            else           queue->ExecuteCommandLists(1, &list);
            ++fenceVal_;
            if (FAILED(queue->Signal(fence_, fenceVal_))) {
                deviceRemoved_ = true;
                log("OCumD3D12: queue->Signal failed, stopping fluid renderer cleanly");
                return false;
            }
            ringFence_[slot] = fenceVal_;
            drawCalls_.fetch_add(1u, std::memory_order_relaxed);
            hdrDrawCalls_.fetch_add(1u, std::memory_order_relaxed);
            const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
            lastHdrDrawSeq_.store(curSeq, std::memory_order_release);
            if (seamKind == 1u) {
                lastPreDofSceneSeq_.store(curSeq, std::memory_order_release);
                if (recordedRtSeq > 0u) {
                    lastDrawnRtSeq_.store(recordedRtSeq, std::memory_order_release);
                }
                if (seamSubTier == 0u)      tier1Draws_.fetch_add(1u, std::memory_order_relaxed);
                else if (seamSubTier == 1u) tier1bDraws_.fetch_add(1u, std::memory_order_relaxed);
                else if (seamSubTier == 2u) tier1cDraws_.fetch_add(1u, std::memory_order_relaxed);
                else if (seamSubTier == 3u) tier1dDraws_.fetch_add(1u, std::memory_order_relaxed);
            } else if (seamKind == 4u) {
                lastTier3Seq_.store(curSeq, std::memory_order_release);
            }

            const uint64_t seamSig = (static_cast<uint64_t>(seamKind) << 56) ^
                                     (static_cast<uint64_t>(seamSubTier) << 52) ^
                                     (static_cast<uint64_t>(entryLayout & 0xFFu) << 44) ^
                                     (static_cast<uint64_t>(hdrW & 0xFFFFu) << 28) ^
                                     (static_cast<uint64_t>(hdrH & 0xFFFFu) << 12) ^
                                     (reinterpret_cast<uintptr_t>(hdrRT) & 0xFFFu);
            if (lastLoggedSeamSig_.exchange(seamSig, std::memory_order_acq_rel) != seamSig &&
                seamLogCount_.fetch_add(1u, std::memory_order_relaxed) < 8u) {
                const char* seamName = (seamKind == 1u)
                                     ? ((seamSubTier == 0u) ? "PRE-DOF-SCENE(T1)"
                                      : ((seamSubTier == 1u) ? "PRE-DOF-SCENE(T1b)"
                                      : ((seamSubTier == 2u) ? "PRE-DOF-SCENE(T1c-UAV)" : "PRE-DOF-SCENE(T1d-DoF)")))
                                     : ((seamKind == 2u) ? "POST-DLSS-FALLBACK"
                                      : ((seamKind == 3u) ? "PRE-BLOOM-FALLBACK" : "HDR-FALLBACK(T3)"));
                char msg[512];
                std::snprintf(msg, sizeof(msg),
                              "OCumD3D12: v7.24 LINEAR HDR draw active! seam=%s entryLay=%u hdrRT=%p %llux%u(vp=%.0fx%.0f) box=(%u,%u,%u,%u,full=%d) fmt=%d hasDepth=%d hasAlbedo=%d(%p) split=%u/%u rtRec=%llu cam=(%.2f,%.2f,%.2f) fov=%.1f near=%.3f asp=%.3f(vp=%.3f) sh=(%.5f,%.5f) prims=%d(sweat=%d,cum=%d)",
                              seamName,
                              entryLayout,
                              static_cast<void*>(hdrRT), static_cast<unsigned long long>(hdrW), hdrH, vpW, vpH,
                              prep.copyBox.left, prep.copyBox.top, prep.copyBox.right, prep.copyBox.bottom,
                              prep.useFullCopy ? 1 : 0,
                              static_cast<int>(hdrFmt), hasDepth ? 1 : 0, hasAlbedo ? 1 : 0,
                              static_cast<void*>(albedoRes), splitIdx, totalLists,
                              static_cast<unsigned long long>(recordedRtSeq),
                              camSnap.pos[0], camSnap.pos[1], camSnap.pos[2], camSnap.fovDeg,
                              camSnap.nearClip, camSnap.aspect, vpW / vpH, camSnap.shearX, camSnap.shearY,
                              count, sweatCount, cumCount);
                log(msg);
            }
            return true;
        }
        return false;
    }

    // ========================================================================
    //  Present Hook Bookkeeping ONLY — NEVER write DXGI SwapChain backbuffers!
    //  (Writing/barriering swapchain backbuffers inside Present() crashes NVIDIA
    //   Streamline DLSS-G 2x/3x/4x Frame Generation with DXGI_ERROR_ACCESS_DENIED 0x887A002B!)
    //  All OCum fluid rendering runs strictly on GTA VI's internal non-swapchain
    //  Linear HDR targets (PRE-DOF-SCENE / Tier 2 HDR) via ExecuteCommandLists!
    // ========================================================================
    void onPresentTick(IDXGISwapChain* /*sc*/) {
        frameSeq_.fetch_add(1u, std::memory_order_acq_rel);
    }

    // ---- Static COM Vtable Hooks ----
    static HRESULT STDMETHODCALLTYPE hookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire)) {
            if (!self.targetDevice_.load(std::memory_order_acquire)) {
                ID3D12Device* d = nullptr;
                if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&d)))) {
                    self.targetDevice_.store(d, std::memory_order_release);
                    self.mainSwapChain_.store(sc, std::memory_order_release);
                    d->Release();
                }
            }
            IDXGISwapChain* mainSc = self.mainSwapChain_.load(std::memory_order_acquire);
            if (!mainSc || sc == mainSc) {
                if (self.swapChainW_.load(std::memory_order_relaxed) == 0) {
                    DXGI_SWAP_CHAIN_DESC sd{};
                    if (SUCCEEDED(sc->GetDesc(&sd)) && sd.BufferDesc.Width >= 640 && sd.BufferDesc.Height >= 360) {
                        self.swapChainW_.store(sd.BufferDesc.Width, std::memory_order_release);
                        self.swapChainH_.store(sd.BufferDesc.Height, std::memory_order_release);
                    }
                }
                self.onPresentTick(sc);
            }
        }
        HRESULT hr = self.origPresent_(sc, sync, flags);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
        return hr;
    }

    static HRESULT STDMETHODCALLTYPE hookResizeBuffers(IDXGISwapChain* sc, UINT cnt, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> lk(self.gpuMtx_);
            self.swapChainW_.store(w, std::memory_order_release);
            self.swapChainH_.store(h, std::memory_order_release);
            self.releaseSwapChainTargets();
            self.resetTracking();
        }
        HRESULT hr = self.origResize_(sc, cnt, w, h, fmt, flags);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
        return hr;
    }

    static void STDMETHODCALLTYPE hookExecCmdLists(ID3D12CommandQueue* q, UINT num, ID3D12CommandList* const* lists) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        bool handledSplit = false;

        if (self.active_.load(std::memory_order_acquire) && q && num > 0 && lists) {
            ID3D12Device* wantDev = self.targetDevice_.load(std::memory_order_acquire);
            if (wantDev && !self.directQueue_.load(std::memory_order_acquire)) {
                if (q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    ID3D12Device* qDev = nullptr;
                    if (SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&qDev)))) {
                        if (qDev == wantDev) {
                            self.directQueue_.store(q, std::memory_order_release);
                        }
                        qDev->Release();
                    }
                }
            }

            bool hasDirect = false;
            const D3D12_COMMAND_LIST_TYPE qType = q->GetDesc().Type;
            for (UINT i = 0; i < num; ++i) {
                if (lists[i] && lists[i] != self.ownCmdList_.load(std::memory_order_relaxed)) {
                    const D3D12_COMMAND_LIST_TYPE lt = lists[i]->GetType();
                    if (lt == D3D12_COMMAND_LIST_TYPE_DIRECT) hasDirect = true;
                    if (lt == D3D12_COMMAND_LIST_TYPE_DIRECT || lt == D3D12_COMMAND_LIST_TYPE_COMPUTE) {
                        void** vt = *reinterpret_cast<void***>(lists[i]);
                        if (!self.isKnownClVtable(vt)) {
                            self.patchCmdListVtable(lists[i]);
                        }
                    }
                }
            }

            if (hasDirect && qType == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                const bool isTargetQ = self.isTargetDeviceDirectQueue(q);
                UINT splitIdx = 0;
                ID3D12Resource* hdrRes = nullptr;
                UINT64 hdrW = 0; UINT hdrH = 0;
                DXGI_FORMAT hdrFmt = DXGI_FORMAT_UNKNOWN;
                uint32_t expectedEntryLay = kEnhLayRenderTarget;
                uint8_t seamKind = 0u;
                uint8_t seamSubTier = 0u;
                uint64_t recordedRtSeq = 0u;
                bool hasHwEntryProof = false;

                const bool wantDraw = self.hasActivePrims_.load(std::memory_order_acquire) &&
                                      self.shadersReady_.load(std::memory_order_acquire);

                if (isTargetQ && wantDraw &&
                    self.findPreDofSplitIndex(num, lists, splitIdx, hdrRes, hdrW, hdrH, hdrFmt,
                                              expectedEntryLay, seamKind, seamSubTier, recordedRtSeq, hasHwEntryProof)) {
                    // 0. Check deduplication & CPU frustum/distance culling BEFORE splitting GTA VI's ExecuteCommandLists batch!
                    //    NOTE: Never let a fallback tier (seamKind != 1) block PRE-DOF-SCENE(T1) on the same rtRec!
                    const bool alreadyDrewRt =
                        (seamKind != 1u && recordedRtSeq > 0u &&
                         self.lastDrawnRtSeq_.load(std::memory_order_acquire) == recordedRtSeq);
                    const bool alreadyDrewCycle =
                        (seamKind == 1u && self.drawnInDofCycle_.load(std::memory_order_acquire));
                    if (alreadyDrewRt || (alreadyDrewCycle && splitIdx == 0u)) {
                        self.hdrDupSeqSkip_.fetch_add(1u, std::memory_order_relaxed);
                        self.commitExecutedCmdLists(num, lists);
                    } else {
                        PreparedHdrDraw prep{};
                        if (!self.prepareHdrDrawFrame(hdrW, hdrH, seamKind, recordedRtSeq, prep)) {
                            if (seamKind == 1u) {
                                self.drawnInDofCycle_.store(true, std::memory_order_release);
                                if (recordedRtSeq > 0u) {
                                    self.lastDrawnRtSeq_.store(recordedRtSeq, std::memory_order_release);
                                }
                            }
                            self.commitExecutedCmdLists(num, lists);
                        } else {
                            // 1. Commit & execute all CLs BEFORE our Pre-DoF seam (also resets drawnInDofCycle_ if prev frame's CL[k] < splitIdx!)
                            if (splitIdx > 0) {
                                self.commitExecutedCmdLists(splitIdx, lists);
                                self.origExec_(q, splitIdx, lists);
                            }
                            // 2. GPU-queue-serial per-DoF-cycle deduplication + D3D12 hardware entry proof:
                            const bool stillDupCycle =
                                (seamKind == 1u && self.drawnInDofCycle_.load(std::memory_order_acquire));
                            if (stillDupCycle) {
                                self.hdrDupSeqSkip_.fetch_add(1u, std::memory_order_relaxed);
                            } else {
                                const uint32_t actualLay = self.queryCommittedHdrLayout(hdrRes);
                                if (actualLay == expectedEntryLay || hasHwEntryProof) {
                                    if (actualLay != expectedEntryLay) {
                                        self.hdrSavedLayoutMismatch_.fetch_add(1u, std::memory_order_relaxed);
                                        if (self.savedLayLogCount_.fetch_add(1u, std::memory_order_relaxed) < 2u) {
                                            char smsg[256];
                                            std::snprintf(smsg, sizeof(smsg),
                                                          "OCumD3D12: [flicker-fix] saved Pre-DoF frame via CL LayoutBefore=%u proof (sub=%u trackedLay=%u split=%u/%u rtRec=%llu)",
                                                          expectedEntryLay, static_cast<unsigned>(seamSubTier),
                                                          actualLay, splitIdx, num, static_cast<unsigned long long>(recordedRtSeq));
                                            self.log(smsg);
                                        }
                                    }
                                    if (self.renderIntoHdrTarget(q, hdrRes, hdrW, hdrH, hdrFmt,
                                                                 expectedEntryLay, seamKind, seamSubTier, splitIdx, num, recordedRtSeq,
                                                                 prep)) {
                                        if (seamKind == 1u) {
                                            self.drawnInDofCycle_.store(true, std::memory_order_release);
                                        }
                                    }
                                } else if (self.skipDiagCount_.fetch_add(1u, std::memory_order_relaxed) < 4u) {
                                    char dmsg[256];
                                    std::snprintf(dmsg, sizeof(dmsg),
                                                  "OCumD3D12: [diag] skip Pre-DoF seam=%u sub=%u split=%u/%u hdrRT=%p actualLay=%u != expected=%u hdrTrack=%d",
                                                  static_cast<unsigned>(seamKind), static_cast<unsigned>(seamSubTier),
                                                  splitIdx, num, static_cast<void*>(hdrRes), actualLay, expectedEntryLay,
                                                  self.hdrTrackCount_);
                                    self.log(dmsg);
                                }
                            }
                            // 3. Commit & execute ALL remaining CLs (DoF CL[k] resets drawnInDofCycle_ = false for next frame!)
                            if (splitIdx < num) {
                                self.commitExecutedCmdLists(num - splitIdx, lists + splitIdx);
                                self.origExec_(q, num - splitIdx, lists + splitIdx);
                            }
                            handledSplit = true;
                        }
                    }
                } else {
                    if (wantDraw && self.hdrDrawCalls_.load(std::memory_order_relaxed) == 0u) {
                        const uint32_t missN = self.diagNoSplitTicks_.fetch_add(1u, std::memory_order_relaxed);
                        if (missN == 120u) {
                            self.logHdrTrackDiagnostics(isTargetQ, num);
                        }
                    }
                    self.commitExecutedCmdLists(num, lists);
                }
            }
        }

        if (!handledSplit) {
            self.origExec_(q, num, lists);
        }
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static HRESULT STDMETHODCALLTYPE hookCmdReset(ID3D12GraphicsCommandList* cl,
                                                  ID3D12CommandAllocator* alloc,
                                                  ID3D12PipelineState* pso) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        const bool isOwn = (cl == self.ownCmdList_.load(std::memory_order_relaxed));
        if (self.active_.load(std::memory_order_acquire) && !isOwn) {
            self.resetCalls_.fetch_add(1u, std::memory_order_relaxed);
            self.clearClEntry(cl);
        }
        auto orig = self.findOrigReset(cl);
        HRESULT hr = orig ? orig(cl, alloc, pso) : E_FAIL;
        if (SUCCEEDED(hr) && self.active_.load(std::memory_order_acquire) && !isOwn) {
            self.ensureRecordingVtablePatched(cl);
        }
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
        return hr;
    }

    static void hookCmdCopyResImpl(ID3D12GraphicsCommandList* cl,
                                   ID3D12Resource* pDst,
                                   ID3D12Resource* pSrc,
                                   bool isUmdFastPath) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire) &&
            pDst && pSrc &&
            cl != self.ownCmdList_.load(std::memory_order_relaxed)) {
            // 1. Also capture CL[8]'s standalone legacy depth copy (1280x720 fmt=19 left in 0x40 NON_PIXEL_SHADER_RESOURCE)
            //    so we ALWAYS have a clean readable depth buffer even if Streamline wraps main depth in 4->7->4!
            if (self.isKnownDepthPtr(pSrc) && !self.isKnownDepthPtr(pDst)) {
                self.registerOrValidateDepthRes(pDst, false);
            }
            // 2. Detect RAGE9 GBuffer Diffuse Albedo: COPY dst(R8G8B8A8_UNORM_SRGB=29) <- src(R8G8B8A8_TYPELESS=27)
            if (self.albedoRes_.load(std::memory_order_relaxed) != pSrc) {
                const D3D12_RESOURCE_DESC dstD = pDst->GetDesc();
                if (dstD.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                    dstD.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
                    dstD.Width >= 480 && dstD.Height >= 270 && dstD.Width != dstD.Height &&
                    dstD.SampleDesc.Count == 1) {
                    const D3D12_RESOURCE_DESC srcD = pSrc->GetDesc();
                    if (srcD.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                        srcD.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS &&
                        (srcD.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0 &&
                        srcD.Width == dstD.Width && srcD.Height == dstD.Height) {
                        self.depthSpin_.lock();
                        self.albedoRes_.store(pSrc, std::memory_order_release);
                        self.albedoW_ = srcD.Width;
                        self.albedoH_ = srcD.Height;
                        self.albedoSizeForHdr_.store((srcD.Width << 32) | srcD.Height, std::memory_order_relaxed);
                        self.depthSpin_.unlock();
                        if (!self.loggedAlbedoOnce_.exchange(true, std::memory_order_acq_rel)) {
                            char msg[192];
                            std::snprintf(msg, sizeof(msg),
                                          "OCumD3D12: captured GBuffer Diffuse Albedo res=%p %llux%u fmt=%d",
                                          static_cast<void*>(pSrc), static_cast<unsigned long long>(srcD.Width),
                                          srcD.Height, static_cast<int>(srcD.Format));
                            self.log(msg);
                        }
                    }
                }
            }
        }
        PFN_CmdListCopyResource orig = nullptr;
        if (isUmdFastPath && self.stubPage_) {
            orig = reinterpret_cast<PFN_CmdListCopyResource>(
                self.stubPage_->entries[kStubCmdUmdCopyRes].origFn.load(std::memory_order_acquire));
        }
        if (!orig) orig = self.findOrigCopyRes(cl);
        if (orig) orig(cl, pDst, pSrc);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static void STDMETHODCALLTYPE hookCmdCopyRes(ID3D12GraphicsCommandList* cl,
                                                 ID3D12Resource* pDst,
                                                 ID3D12Resource* pSrc) {
        hookCmdCopyResImpl(cl, pDst, pSrc, false);
    }

    static void STDMETHODCALLTYPE hookCmdUmdCopyRes(ID3D12GraphicsCommandList* cl,
                                                    ID3D12Resource* pDst,
                                                    ID3D12Resource* pSrc) {
        hookCmdCopyResImpl(cl, pDst, pSrc, true);
    }

    static void hookCmdRSSetViewportsImpl(ID3D12GraphicsCommandList* cl,
                                          UINT numViewports,
                                          const D3D12_VIEWPORT* pViewports,
                                          bool isUmdFastPath) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire) &&
            numViewports >= 1u && pViewports &&
            cl != self.ownCmdList_.load(std::memory_order_relaxed)) {
            const auto& vp0 = pViewports[0];
            if (vp0.TopLeftX == 0.0f && vp0.TopLeftY == 0.0f &&
                vp0.Width >= 320.0f && vp0.Height >= 180.0f && vp0.Width != vp0.Height) {
                const UINT64 tW = self.lastTier1SceneW_.load(std::memory_order_relaxed);
                const UINT   tH = self.lastTier1SceneH_.load(std::memory_order_relaxed);
                if (tW > 0u && tH > 0u &&
                    vp0.Width <= static_cast<float>(tW) + 0.5f && vp0.Width >= static_cast<float>(tW) - 32.5f &&
                    vp0.Height <= static_cast<float>(tH) + 0.5f && vp0.Height >= static_cast<float>(tH) - 32.5f &&
                    cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    self.recordClViewport(cl, vp0.Width, vp0.Height);
                }
            }
        }
        PFN_CmdListRSSetViewports orig = nullptr;
        if (isUmdFastPath && self.stubPage_) {
            orig = reinterpret_cast<PFN_CmdListRSSetViewports>(
                self.stubPage_->entries[kStubCmdUmdRSSetVps].origFn.load(std::memory_order_acquire));
        }
        if (!orig) orig = self.findOrigRSSetVps(cl);
        if (orig) orig(cl, numViewports, pViewports);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static void STDMETHODCALLTYPE hookCmdRSSetViewports(ID3D12GraphicsCommandList* cl,
                                                        UINT numViewports,
                                                        const D3D12_VIEWPORT* pViewports) {
        hookCmdRSSetViewportsImpl(cl, numViewports, pViewports, false);
    }

    static void STDMETHODCALLTYPE hookCmdUmdRSSetViewports(ID3D12GraphicsCommandList* cl,
                                                           UINT numViewports,
                                                           const D3D12_VIEWPORT* pViewports) {
        hookCmdRSSetViewportsImpl(cl, numViewports, pViewports, true);
    }

    static void hookCmdBarrierImpl(ID3D12GraphicsCommandList* cl,
                                   UINT num,
                                   const D3D12_RESOURCE_BARRIER* barriers,
                                   bool isUmdFastPath) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire) &&
            num > 0 && barriers &&
            cl != self.ownCmdList_.load(std::memory_order_relaxed)) {
            const uint32_t rbN = self.rbCalls_.fetch_add(1u, std::memory_order_relaxed);
            const bool allowFallback = (self.knownDepthCount_.load(std::memory_order_relaxed) == 0 && (rbN & 31u) == 0u);

            ID3D12Resource* trackedSceneRT = self.lastTier1SceneRT_.load(std::memory_order_relaxed);
            auto legacyStateToEnhLay = [](D3D12_RESOURCE_STATES st) -> uint32_t {
                if ((st & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0)    return kEnhLayRenderTarget;
                if ((st & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != 0) return kEnhLayUAV;
                if ((st & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) != 0) return kEnhLayGenericRead;
                if ((st & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0)      return kEnhLayCopySource;
                if ((st & D3D12_RESOURCE_STATE_COPY_DEST) != 0)        return kEnhLayCopyDest;
                return kEnhLayCommon;
            };

            bool anyMatch = false;
            for (UINT i = 0; i < num; ++i) {
                if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
                if (barriers[i].Flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) continue;
                const auto& tr = barriers[i].Transition;
                if (!tr.pResource) continue;
                if (tr.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && tr.Subresource != 0u) continue;
                const auto mask = tr.StateBefore | tr.StateAfter;
                if ((trackedSceneRT && tr.pResource == trackedSceneRT) ||
                    (mask & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ)) != 0 ||
                    self.isKnownDepthPtr(tr.pResource) || allowFallback) {
                    anyMatch = true;
                    break;
                }
            }
            if (anyMatch && cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                for (UINT i = 0; i < num; ++i) {
                    if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
                    if (barriers[i].Flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) continue;
                    const auto& tr = barriers[i].Transition;
                    if (!tr.pResource) continue;
                    if (tr.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && tr.Subresource != 0u) continue;
                    if (trackedSceneRT && tr.pResource == trackedSceneRT) {
                        const UINT64 sw = self.lastTier1SceneW_.load(std::memory_order_relaxed);
                        const UINT   sh = self.lastTier1SceneH_.load(std::memory_order_relaxed);
                        self.recordClHdrTouch(cl, tr.pResource, sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                              legacyStateToEnhLay(tr.StateBefore), legacyStateToEnhLay(tr.StateAfter), false);
                        continue;
                    }
                    const auto mask = tr.StateBefore | tr.StateAfter;
                    const bool hasDepthMask = ((mask & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ)) != 0);
                    const bool isKnown      = self.isKnownDepthPtr(tr.pResource);
                    if (hasDepthMask || isKnown || allowFallback) {
                        if (self.registerOrValidateDepthRes(tr.pResource, false)) {
                            const bool hadDW = ((mask & D3D12_RESOURCE_STATE_DEPTH_WRITE) != 0);
                            self.recordClDepthEvent(cl, tr.pResource, tr.StateAfter, kEnhLayUndefined, false, hadDW);
                        }
                    }
                }
            }
        }
        PFN_CmdListResourceBarrier orig = nullptr;
        if (isUmdFastPath && self.stubPage_) {
            orig = reinterpret_cast<PFN_CmdListResourceBarrier>(
                self.stubPage_->entries[kStubCmdUmdBarrier].origFn.load(std::memory_order_acquire));
        }
        if (!orig) orig = self.findOrigBarrier(cl);
        if (orig) orig(cl, num, barriers);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static void STDMETHODCALLTYPE hookCmdBarrier(ID3D12GraphicsCommandList* cl,
                                                 UINT num,
                                                 const D3D12_RESOURCE_BARRIER* barriers) {
        hookCmdBarrierImpl(cl, num, barriers, false);
    }

    static void STDMETHODCALLTYPE hookCmdUmdBarrier(ID3D12GraphicsCommandList* cl,
                                                    UINT num,
                                                    const D3D12_RESOURCE_BARRIER* barriers) {
        hookCmdBarrierImpl(cl, num, barriers, true);
    }

    static void hookCmdEnhBarrierImpl(ID3D12GraphicsCommandList* cl,
                                      UINT32 numGroups,
                                      const D3D12BarGroup* groups,
                                      bool isUmdFastPath) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire) &&
            numGroups > 0 && groups &&
            cl != self.ownCmdList_.load(std::memory_order_relaxed) &&
            cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            self.enhCalls_.fetch_add(1u, std::memory_order_relaxed);
            ID3D12Resource* trackedSceneRT = self.lastTier1SceneRT_.load(std::memory_order_relaxed);
            ID3D12Resource* trackedAlb     = self.albedoRes_.load(std::memory_order_relaxed);
            UINT64 swapW = self.swapChainW_.load(std::memory_order_relaxed);
            UINT   swapH = self.swapChainH_.load(std::memory_order_relaxed);
            const bool useGBufferSize = (swapW == 0 && swapH == 0);
            if (useGBufferSize) {
                const UINT64 packed = self.albedoSizeForHdr_.load(std::memory_order_relaxed);
                swapW = packed >> 32;
                swapH = static_cast<UINT>(packed);
            }

            for (UINT32 g = 0; g < numGroups; ++g) {
                if (groups[g].Type != 1u || !groups[g].pTextureBarriers) continue; // 1 = TEXTURE
                const auto* tbs = groups[g].pTextureBarriers;
                for (UINT32 b = 0; b < groups[g].NumBarriers; ++b) {
                    const auto& tb = tbs[b];
                    if (!tb.pResource) continue;

                    // 1. Track GBuffer Diffuse Albedo layout (zero GetDesc overhead via pointer compare!)
                    if (trackedAlb && tb.pResource == trackedAlb) {
                        self.recordClAlbedoEvent(cl, tb.pResource, tb.LayoutAfter);
                    }

                    // 2. Track render-res & display-res HDR RTs (e.g. 1280x720 Pre-DoF sceneRT + 1920x1080 Post-DLSS hdrA)
                    //    + PostFX Bloom signals + Depth Plane 0!
                    const bool isVipSceneRT = (trackedSceneRT && tb.pResource == trackedSceneRT);
                    const bool isHdrLay     = isVipSceneRT ||
                                              (tb.LayoutBefore == kEnhLayRenderTarget || tb.LayoutAfter == kEnhLayRenderTarget ||
                                               tb.LayoutBefore == kEnhLayUAV          || tb.LayoutAfter == kEnhLayUAV ||
                                               tb.LayoutAfter  == kEnhLayUndefined);
                    const bool isDepthLay = (tb.LayoutBefore == kEnhLayDepthWrite || tb.LayoutAfter == kEnhLayDepthWrite ||
                                             tb.LayoutBefore == kEnhLayDepthRead  || tb.LayoutAfter == kEnhLayDepthRead);
                    const bool isKnownD   = self.isKnownDepthPtr(tb.pResource);
                    const bool isPostFxLay = (tb.LayoutAfter == kEnhLayGenericRead || tb.LayoutAfter == kEnhLayUAV) &&
                                             self.clHasPreDofCand(cl);

                    if (isHdrLay || isDepthLay || isKnownD || isPostFxLay) {
                        const D3D12_RESOURCE_DESC d = tb.pResource->GetDesc();
                        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count != 1) continue;
                        if (d.Width == d.Height || d.Width < 320 || d.Height < 180) continue;

                        if (isHdrLay && swapW > 0 && swapH > 0 &&
                            (!useGBufferSize || (d.Width == swapW && d.Height == swapH)) &&
                            d.Width >= (swapW / 3u) && d.Width <= (swapW * 2u) &&
                            d.Height >= (swapH / 3u) && d.Height <= (swapH * 2u) &&
                            d.MipLevels == 1 && d.DepthOrArraySize == 1 &&
                            (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
                            (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || d.Format == DXGI_FORMAT_R11G11B10_FLOAT)) {
                            const auto aspDiff = std::llabs(static_cast<long long>(d.Width * swapH) -
                                                            static_cast<long long>(swapW * d.Height));
                            if (aspDiff <= static_cast<long long>(swapW * 24u)) {
                                const bool isFullSwap = !useGBufferSize &&
                                    (std::llabs(static_cast<long long>(d.Width)  - static_cast<long long>(swapW)) <= 32 &&
                                     std::llabs(static_cast<long long>(d.Height) - static_cast<long long>(swapH)) <= 32);
                                self.recordClHdrTouch(cl, tb.pResource, d.Width, d.Height, d.Format,
                                                      tb.LayoutBefore, tb.LayoutAfter, isFullSwap);
                                if (isVipSceneRT &&
                                    ((tb.LayoutBefore == kEnhLayRenderTarget && (tb.LayoutAfter == kEnhLayGenericRead || tb.LayoutAfter == kEnhLayShaderRes)) ||
                                     ((tb.LayoutBefore == kEnhLayGenericRead || tb.LayoutBefore == kEnhLayShaderRes) && tb.LayoutAfter == kEnhLayUAV) ||
                                     (tb.LayoutBefore == kEnhLayUAV && (tb.LayoutAfter == kEnhLayGenericRead || tb.LayoutAfter == kEnhLayShaderRes)))) {
                                    if (auto qFn = self.queryRtSeqFn_.load(std::memory_order_acquire)) {
                                        self.stampClRtSeq(cl, qFn());
                                    }
                                }
                            }
                        }
                        if ((isPostFxLay || (isHdrLay && swapW > 32u && swapH > 32u && d.Width + 32u < swapW)) &&
                            (d.Format == DXGI_FORMAT_R11G11B10_FLOAT || d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)) {
                            self.markClPostFxSignal(cl, d.Width, d.Height, d.MipLevels, swapW, swapH);
                        }

                        if ((isDepthLay || isKnownD) &&
                            (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0) {
                            // Strictly verify Plane 0 (Depth), NEVER let Plane 1 (Stencil) overwrite Plane 0 layout!
                            const bool touchesPlane0 = (tb.Subresources.NumMipLevels == 0u)
                                ? (tb.Subresources.IndexOrFirstMipLevel == 0xFFFFFFFFu || tb.Subresources.IndexOrFirstMipLevel == 0u)
                                : (tb.Subresources.FirstPlane == 0u);
                            if (touchesPlane0 && self.registerOrValidateDepthRes(tb.pResource, true)) {
                                const bool hadDW = (tb.LayoutBefore == kEnhLayDepthWrite || tb.LayoutAfter == kEnhLayDepthWrite);
                                self.recordClDepthEvent(cl, tb.pResource, D3D12_RESOURCE_STATE_COMMON, tb.LayoutAfter, true, hadDW);
                            }
                        }
                    }
                }
            }
        }
        PFN_CmdListEnhBarrier orig = nullptr;
        if (isUmdFastPath && self.stubPage_) {
            orig = reinterpret_cast<PFN_CmdListEnhBarrier>(
                self.stubPage_->entries[kStubCmdUmdEnhBarrier].origFn.load(std::memory_order_acquire));
        }
        if (!orig) orig = self.findOrigEnhBarrier(cl);
        if (orig) orig(cl, numGroups, groups);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static void STDMETHODCALLTYPE hookCmdEnhBarrier(ID3D12GraphicsCommandList* cl,
                                                    UINT32 numGroups,
                                                    const D3D12BarGroup* groups) {
        hookCmdEnhBarrierImpl(cl, numGroups, groups, false);
    }

    static void STDMETHODCALLTYPE hookCmdUmdEnhBarrier(ID3D12GraphicsCommandList* cl,
                                                       UINT32 numGroups,
                                                       const D3D12BarGroup* groups) {
        hookCmdEnhBarrierImpl(cl, numGroups, groups, true);
    }

    static void hookCmdClearDSVImpl(ID3D12GraphicsCommandList* cl,
                                    D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                    D3D12_CLEAR_FLAGS flags,
                                    FLOAT depth,
                                    UINT8 stencil,
                                    UINT numRects,
                                    const D3D12_RECT* rects,
                                    bool isUmdFastPath) {
        auto& self = instance();
        self.inFlight_.fetch_add(1, std::memory_order_acq_rel);
        if (self.active_.load(std::memory_order_acquire) &&
            (flags & D3D12_CLEAR_FLAG_DEPTH) != 0 &&
            numRects == 0u &&
            cl != self.ownCmdList_.load(std::memory_order_relaxed)) {
            if (depth <= 0.001f)      self.clearZeroCount_.fetch_add(1u, std::memory_order_relaxed);
            else if (depth >= 0.999f) self.clearOneCount_.fetch_add(1u, std::memory_order_relaxed);
        }
        PFN_CmdListClearDSV orig = nullptr;
        if (isUmdFastPath && self.stubPage_) {
            orig = reinterpret_cast<PFN_CmdListClearDSV>(
                self.stubPage_->entries[kStubCmdUmdClearDSV].origFn.load(std::memory_order_acquire));
        }
        if (!orig) orig = self.findOrigClear(cl);
        if (orig) orig(cl, dsv, flags, depth, stencil, numRects, rects);
        self.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
    }

    static void STDMETHODCALLTYPE hookCmdClearDSV(ID3D12GraphicsCommandList* cl,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                                  D3D12_CLEAR_FLAGS flags,
                                                  FLOAT depth,
                                                  UINT8 stencil,
                                                  UINT numRects,
                                                  const D3D12_RECT* rects) {
        hookCmdClearDSVImpl(cl, dsv, flags, depth, stencil, numRects, rects, false);
    }

    static void STDMETHODCALLTYPE hookCmdUmdClearDSV(ID3D12GraphicsCommandList* cl,
                                                     D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                                     D3D12_CLEAR_FLAGS flags,
                                                     FLOAT depth,
                                                     UINT8 stencil,
                                                     UINT numRects,
                                                     const D3D12_RECT* rects) {
        hookCmdClearDSVImpl(cl, dsv, flags, depth, stencil, numRects, rects, true);
    }

    // Lock-free cached verification that a Direct queue belongs to GTA VI's main ID3D12Device
    // (supports multi-queue / Streamline proxy Direct queues without pinning to a single queue!)
    bool isTargetDeviceDirectQueue(ID3D12CommandQueue* q) {
        if (!q) return false;
        ID3D12Device* wantDev = targetDevice_.load(std::memory_order_acquire);
        if (!wantDev) return true;
        const int n = verifiedQueuesCount_.load(std::memory_order_acquire);
        for (int i = 0; i < n && i < kMaxVerifiedQueues; ++i) {
            if (verifiedQueues_[i].load(std::memory_order_relaxed) == q) return true;
        }
        ID3D12Device* qDev = nullptr;
        bool match = false;
        if (SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&qDev))) && qDev) {
            match = (qDev == wantDev);
            qDev->Release();
        }
        if (match) {
            std::lock_guard<std::mutex> lk(clVtMtx_);
            const int cur = verifiedQueuesCount_.load(std::memory_order_relaxed);
            for (int i = 0; i < cur && i < kMaxVerifiedQueues; ++i) {
                if (verifiedQueues_[i].load(std::memory_order_relaxed) == q) return true;
            }
            if (cur < kMaxVerifiedQueues) {
                verifiedQueues_[cur].store(q, std::memory_order_release);
                verifiedQueuesCount_.store(cur + 1, std::memory_order_release);
            }
        }
        return match;
    }

    void logHdrTrackDiagnostics(bool isTargetQ, UINT num) {
        const UINT64 swapW = swapChainW_.load(std::memory_order_relaxed);
        const UINT   swapH = swapChainH_.load(std::memory_order_relaxed);
        const uint64_t curSeq = frameSeq_.load(std::memory_order_relaxed);
        ID3D12Resource* lockedRT = lastTier1SceneRT_.load(std::memory_order_relaxed);

        HdrLayoutTrack hSnap[kMaxHdrTrack]{};
        int hCnt = 0;
        DepthResInfo dSnap[kMaxKnownDepth]{};
        int dCnt = 0;
        depthSpin_.lock();
        hCnt = hdrTrackCount_;
        for (int i = 0; i < hCnt; ++i) hSnap[i] = hdrTrack_[i];
        dCnt = depthTableCount_;
        for (int i = 0; i < dCnt; ++i) dSnap[i] = depthTable_[i];
        depthSpin_.unlock();

        char dmsg[360];
        std::snprintf(dmsg, sizeof(dmsg),
                      "OCumD3D12: [diag] 120 direct execs w/ active prims but 0 HDR draws (isTargetQ=%d lockedRT=%p hdrTrack=%d depthTable=%d num=%u swap=%llux%u seq=%llu rst=%u rb=%u enh=%u clVt=%d)",
                      isTargetQ ? 1 : 0, static_cast<void*>(lockedRT),
                      hCnt, dCnt, num,
                      static_cast<unsigned long long>(swapW), swapH,
                      static_cast<unsigned long long>(curSeq),
                      resetCalls_.load(std::memory_order_relaxed),
                      rbCalls_.load(std::memory_order_relaxed),
                      enhCalls_.load(std::memory_order_relaxed),
                      clVtCountAtom_.load(std::memory_order_relaxed));
        log(dmsg);

        if (hCnt > 0) {
            std::sort(hSnap, hSnap + hCnt, [](const HdrLayoutTrack& a, const HdrLayoutTrack& b) {
                if (a.touchCount != b.touchCount) return a.touchCount > b.touchCount;
                return a.lastSeq > b.lastSeq;
            });
            char hbuf[512];
            int pos = std::snprintf(hbuf, sizeof(hbuf), "OCumD3D12: [diag] top HDR RTs:");
            const int showH = std::min(hCnt, 6);
            for (int i = 0; i < showH && pos < static_cast<int>(sizeof(hbuf)) - 72; ++i) {
                const auto& e = hSnap[i];
                const uint64_t age = (curSeq >= e.lastSeq) ? (curSeq - e.lastSeq) : 0u;
                pos += std::snprintf(hbuf + pos, sizeof(hbuf) - static_cast<size_t>(pos),
                                     " [%d]%llux%u/f%d/n%u/m%02X/l%u/a%llu",
                                     i, static_cast<unsigned long long>(e.width), e.height,
                                     static_cast<int>(e.fmt), e.touchCount,
                                     static_cast<unsigned>(e.seenMask), e.layout,
                                     static_cast<unsigned long long>(age));
            }
            log(hbuf);
        }
        if (dCnt > 0) {
            std::sort(dSnap, dSnap + dCnt, [](const DepthResInfo& a, const DepthResInfo& b) {
                if (a.lastFrameSeq != b.lastFrameSeq) return a.lastFrameSeq > b.lastFrameSeq;
                return a.transitionCount > b.transitionCount;
            });
            char dbuf[448];
            int pos = std::snprintf(dbuf, sizeof(dbuf), "OCumD3D12: [diag] top Depth RTs:");
            const int showD = std::min(dCnt, 4);
            for (int i = 0; i < showD && pos < static_cast<int>(sizeof(dbuf)) - 72; ++i) {
                const auto& e = dSnap[i];
                const uint64_t age = (curSeq >= e.lastFrameSeq) ? (curSeq - e.lastFrameSeq) : 0u;
                pos += std::snprintf(dbuf + pos, sizeof(dbuf) - static_cast<size_t>(pos),
                                     " [%d]%llux%u/f%d/e%d/l%u/s%X/a%llu",
                                     i, static_cast<unsigned long long>(e.width), e.height,
                                     static_cast<int>(e.rawFmt), e.isEnhanced ? 1 : 0,
                                     e.lastEnhLayout, static_cast<unsigned>(e.lastState),
                                     static_cast<unsigned long long>(age));
            }
            log(dbuf);
        }
    }

    void (*logFn_)(const char*) = nullptr;
    PFN_D3D12SerializeRootSignature fnSerializeRS_ = nullptr;
    PFN_D3DCompile                  fnD3DCompile_  = nullptr;

    OcD3D12StubPage* stubPage_ = nullptr;

    void** scVtable_    = nullptr;
    void** queueVtable_ = nullptr;
    PFN_Present             origPresent_ = nullptr;
    PFN_ResizeBuffers       origResize_  = nullptr;
    PFN_ExecuteCommandLists origExec_    = nullptr;

    std::mutex   clVtMtx_;
    ClVtableSlot clVts_[kMaxClVts]{};
    int          clVtCount_ = 0;
    std::atomic<int>                         clVtCountAtom_{0};
    std::atomic<PFN_CmdListReset>            primaryOrigReset_{nullptr};
    std::atomic<PFN_CmdListCopyResource>     primaryOrigCopyRes_{nullptr};
    std::atomic<PFN_CmdListRSSetViewports>   primaryOrigRSSetVps_{nullptr};
    std::atomic<PFN_CmdListResourceBarrier>  primaryOrigBarrier_{nullptr};
    std::atomic<PFN_CmdListClearDSV>         primaryOrigClear_{nullptr};
    std::atomic<PFN_CmdListEnhBarrier>       primaryOrigEnhBarrier_{nullptr};

    std::atomic<bool>     installed_{false};
    std::atomic<bool>     active_{false};
    std::atomic<int>      inFlight_{0};
    std::atomic<bool>     hasActivePrims_{false};
    std::atomic<uint32_t> drawCalls_{0};
    std::atomic<uint32_t> hdrDrawCalls_{0};
    std::atomic<uint32_t> hdrSavedLayoutMismatch_{0};
    std::atomic<uint32_t> hdrSkipDepth_{0};
    std::atomic<uint32_t> hdrDupSeqSkip_{0};
    std::atomic<uint32_t> dofCycleCount_{0};
    std::atomic<uint32_t> missedDofCycles_{0};
    std::atomic<uint32_t> clEvictActiveCount_{0};
    std::atomic<uint32_t> patchedRecVtCount_{0};
    std::atomic<uint32_t> tier1Draws_{0};
    std::atomic<uint32_t> tier1bDraws_{0};
    std::atomic<uint32_t> tier1cDraws_{0};
    std::atomic<uint32_t> tier1dDraws_{0};
    std::atomic<bool>     drawnInDofCycle_{false};
    std::atomic<uint32_t> fbDrawCalls_{0};
    std::atomic<uint64_t> lastHdrDrawSeq_{0};
    std::atomic<uint64_t> lastPreDofSceneSeq_{0};
    std::atomic<uint64_t> lastDrawnRtSeq_{0};
    std::atomic<ID3D12Resource*> lastTier1SceneRT_{nullptr};
    std::atomic<UINT64>          lastTier1SceneW_{0};
    std::atomic<UINT>            lastTier1SceneH_{0};
    std::atomic<float>           activeVpW_{0.0f};
    std::atomic<float>           activeVpH_{0.0f};
    std::atomic<uint64_t>        lastTier1SceneSeq_{0};
    std::atomic<uint64_t>        lastTier3Seq_{0};
    std::atomic<bool>     loggedPassiveSceneRT_{false};
    std::atomic<uint64_t> lastLoggedSeamSig_{0};
    std::atomic<uint32_t> seamLogCount_{0};
    std::atomic<uint32_t> skipDiagCount_{0};
    std::atomic<uint32_t> savedLayLogCount_{0};
    std::atomic<uint32_t> diagNoSplitTicks_{0};
    std::atomic<uint32_t> resetCalls_{0};
    std::atomic<uint32_t> rbCalls_{0};
    std::atomic<uint32_t> enhCalls_{0};
    std::atomic<uint32_t> clearZeroCount_{0};
    std::atomic<uint32_t> clearOneCount_{0};
    std::atomic<bool>     lastHadDepth_{false};
    std::atomic<bool>     loggedDepthCapture_{false};
    std::atomic<bool>     loggedAlbedoOnce_{false};
    std::atomic<bool>     loggedHdrDrawOnce_{false};

    std::thread       compileThread_;
    std::atomic<bool> shadersReady_{false};
    std::atomic<bool> shadersFailed_{false};

    std::atomic<ID3D12Device*>              targetDevice_{nullptr};
    std::atomic<IDXGISwapChain*>            mainSwapChain_{nullptr};
    std::atomic<ID3D12CommandQueue*>        directQueue_{nullptr};
    static constexpr int                    kMaxVerifiedQueues = 8;
    std::atomic<ID3D12CommandQueue*>        verifiedQueues_[kMaxVerifiedQueues]{};
    std::atomic<int>                        verifiedQueuesCount_{0};
    std::atomic<ID3D12GraphicsCommandList*> ownCmdList_{nullptr};
    std::atomic<UINT64>                     swapChainW_{0};
    std::atomic<UINT>                       swapChainH_{0};

    // Depth, Albedo & Full-Res HDR Layout tracking state
    struct HdrLayoutTrack {
        ID3D12Resource* res        = nullptr;
        UINT64          width      = 0;
        UINT            height     = 0;
        DXGI_FORMAT     fmt        = DXGI_FORMAT_UNKNOWN;
        uint32_t        layout     = kEnhLayUndefined;
        uint64_t        lastSeq    = 0;
        uint32_t        touchCount = 0;
        uint8_t         seenMask   = 0; // union of hdrEvDofMask bits (0x01=3->1,0x02=1->2,0x04=2->1,0x08=entry2->1,0x10=1->3)
    };
    static constexpr int         kMaxHdrTrack = 256;
    struct RecentHdrCl {
        static constexpr uint32_t kMaxEv = 32;
        uint32_t        count = 0;
        ID3D12Resource* res[kMaxEv]{};
        uint8_t         mask[kMaxEv]{};
    };
    static constexpr int         kRecentHdrRing = 16;
    std::atomic<uint64_t>        frameSeq_{1};
    SpinLock                     depthSpin_;
    std::atomic<int>             knownDepthCount_{0};
    std::atomic<ID3D12Resource*> knownDepthPtrs_[kMaxKnownDepth]{};
    DepthResInfo                 depthTable_[kMaxKnownDepth]{};
    int                          depthTableCount_ = 0;
    HdrLayoutTrack               hdrTrack_[kMaxHdrTrack]{};
    int                          hdrTrackCount_   = 0;
    RecentHdrCl                  recentHdrRing_[kRecentHdrRing]{};
    uint32_t                     recentHdrHead_   = 0;

    std::atomic<ID3D12Resource*> albedoRes_{nullptr};
    std::atomic<UINT64>          albedoSizeForHdr_{0};
    UINT64                       albedoW_          = 0;
    UINT                         albedoH_          = 0;
    uint32_t                     albedoLastLayout_ = kEnhLayUndefined;
    uint64_t                     albedoLastSeq_    = 0;
    bool                         deviceRemoved_    = false;

    SpinLock                     clSpin_;
    ID3D12CommandList*           clKeys_[kMaxClTrack]{};
    uint8_t                      clExecuted_[kMaxClTrack]{};
    uint64_t                     clTouchSeq_[kMaxClTrack]{};
    uint64_t                     clTouchCounter_ = 0u;
    ClTrackEntry                 clTrack_[kMaxClTrack]{};

    // Frame publication state
    std::mutex        frameMtx_;
    FluidFrameCB      pendingCB_{};
    FluidCamState     pendingCam_{};
    FluidPrimSyncMeta pendingMeta_[kMaxFluidPrimitives]{};
    bool              hasPendingMeta_ = false;
    int               pendingCount_   = 0;
    std::atomic<PresentSyncFn> presentSyncFn_{nullptr};
    std::atomic<QueryRtSeqFn>  queryRtSeqFn_{nullptr};

    // GPU pipeline resources (guarded by gpuMtx_)
    std::mutex              gpuMtx_;
    ID3DBlob*               vsDropBlob_        = nullptr;
    ID3DBlob*               psDropBlob_        = nullptr;
    ID3DBlob*               vsDecalBlob_       = nullptr;
    ID3DBlob*               psDecalBlob_       = nullptr;
    ID3DBlob*               vsSweatBlob_       = nullptr;
    ID3DBlob*               psSweatBlob_       = nullptr;
    ID3D12Device*           device_            = nullptr;
    ID3D12RootSignature*    rootSig_           = nullptr;
    ID3D12PipelineState*    psoDropHdr_        = nullptr;
    DXGI_FORMAT             psoDropHdrFormat_  = DXGI_FORMAT_UNKNOWN;
    ID3D12PipelineState*    psoDecalHdr_       = nullptr;
    DXGI_FORMAT             psoDecalHdrFormat_ = DXGI_FORMAT_UNKNOWN;
    ID3D12PipelineState*    psoSweatHdr_       = nullptr;
    DXGI_FORMAT             psoSweatHdrFormat_ = DXGI_FORMAT_UNKNOWN;
    ID3D12DescriptorHeap*   rtvHeap_      = nullptr;
    ID3D12DescriptorHeap*   hdrRtvHeap_   = nullptr;
    UINT                    rtvStep_      = 0;
    ID3D12DescriptorHeap*   srvHeap_      = nullptr;
    UINT                    srvStep_      = 0;
    ID3D12Resource*         backBuffers_[8] = {};
    UINT                    backBufferCount_ = 0;
    ID3D12Resource*         depthCopy_    = nullptr;
    UINT64                  depthCopyW_   = 0;
    UINT                    depthCopyH_   = 0;
    DXGI_FORMAT             depthCopyFmt_ = DXGI_FORMAT_UNKNOWN;
    ID3D12Resource*         hdrCopy_      = nullptr;
    UINT64                  hdrCopyW_     = 0;
    UINT                    hdrCopyH_     = 0;
    DXGI_FORMAT             hdrCopyFmt_   = DXGI_FORMAT_UNKNOWN;
    uint32_t                hdrCopyLayout_= kEnhLayCommon;
    ID3D12CommandAllocator* allocs_[kFrameRingCount] = {};
    ID3D12Resource*         cbRes_[kFrameRingCount]  = {};
    uint8_t*                cbPtr_[kFrameRingCount]  = {};
    UINT64                  ringFence_[kFrameRingCount] = {};
    int                     ringIdx_      = 0;
    ID3D12GraphicsCommandList* cmdList_   = nullptr;
    ID3D12Fence*            fence_        = nullptr;
    HANDLE                  fenceEvent_   = nullptr;
    UINT64                  fenceVal_     = 0;
    bool                    gpuCoreReady_ = false;
};

}  // namespace ostim::ocum_gfx

#endif  // !OSTIM_PENGVIN
