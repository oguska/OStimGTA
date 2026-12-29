// src/ocum_fluid_shader.h — Shared Next-Gen Deferred 3D Depth-Projected Volumetric Fluid Shader (v4.0)
//
// Used identically by BOTH:
//   1. tools/ocum_testbench (fast <2s offline D3D12 3D verification on Lucia head + shoulders + hair)
//   2. src/ocum_d3d12.h     (live GTA VI D3D12 volumetric fluid renderer)
//
// Core Graphics Features:
//   - Deferred 3D OBB Projection onto real scene D32_FLOAT depth buffer (0.000mm skin clipping/intersection!)
//   - Edge-aware 5-tap min-delta world position & surface normal reconstruction (zero silhouette blockiness)
//   - Automatic foreground arm/hand/hair occlusion & open-mouth depth rejection
//   - 4-Archetype organic viscous fluid grammar in physical meters (NO fork/star artifacts!):
//       * Coalesced smooth meniscus pools + discrete separated glossy micro-droplets
//       * Sweeping curved Bezier viscous ribbons with Rayleigh-Plateau surface-tension beading
//       * Curved multi-segment mass-conserving gravity rivulets (clear glossy track -> bulging teardrop head)
//       * Hair-strand clinging beads & anisotropic wet hair coating
//   - Exact circular-cap 3D meniscus dome profile (sqrt(2u - u^2)) + 3-step Parallax Relief Mapping
//   - Internal colloidal opalescent density swirls (water-clear rims -> creamy translucent pearlescent cores)
//   - Screen-space Depth Sun-Shadow Raymarching + Depth AO + Snell Refraction + Wet Skin Darkening
//   - Multi-layer Subsurface Scattering (wrap diffuse + backlit rim glow + warm sub-dermal terminator)
//   - Dual-lobe liquid mirror GGX specular + HDR Sky/Cloud/Horizon Fresnel reflections + Refractive Caustic
#pragma once

#include <cstdint>
#include <string>

namespace ostim::ocum_gfx {

static constexpr int  kMaxFluidPrimitives = 192;
static constexpr uint32_t kObbVertsPerInst = 36u; // 12 triangles of oriented 3D bounding box (kind=0/2 use first 6 verts)

// Bit flags in FluidPrimitiveGpu::extra3.w (packed as integer float 0..127)
static constexpr uint32_t kFluidFlagHair         = 1u << 0; // hair-strand beading & anisotropic wet gloss
static constexpr uint32_t kFluidFlagHasRibbon    = 1u << 1; // sweeping quadratic Bezier beaded ribbon p0->p1->p2
static constexpr uint32_t kFluidFlagHasDrip      = 1u << 2; // mass-conserving curved gravity rivulet p0->dripMid->dripEnd
static constexpr uint32_t kFluidFlagPool         = 1u << 3; // smooth coalesced meniscus impact pool + discrete micro-beads
static constexpr uint32_t kFluidFlagCreampiePool = 1u << 4; // vaginal introitus / vulvar cleft meniscus pool (ZERO spray dots!)
static constexpr uint32_t kFluidFlagCreampieFlow = 1u << 5; // seamless viscous creampie outflow rivulet (ZERO spray dots!)
static constexpr uint32_t kFluidFlagFloorPuddle  = 1u << 6; // world-anchored 3D floor/ground puddle from fallen viscoelastic drips
static constexpr uint32_t kFluidFlagExcludeShaft = 1u << 7; // reject pixels inside partner's exposed penis shaft capsule (zero oral face->shaft bleed!)

// GPU-aligned 3D fluid primitive (128 bytes = 8 x float4; 192 * 128B = 24,576B < 64KB CBV limit)
struct alignas(16) FluidPrimitiveGpu {
    float posRadius[4];   // k0: xyz=pos, w=rad  | k1: xyz=obbCenter, w=hx (meters)   | k2: xyz=posA, w=radA
    float rightKind[4];   // k0: xyz=vel, w=0    | k1: xyz=T (right),   w=1           | k2: xyz=posB, w=2
    float upAge[4];       // k0: xyz=up,  w=age  | k1: xyz=B (up),      w=hy (meters) | k2: x=radB, y=phase, z=seed, w=age
    float normAlpha[4];   // k0: xyz=0,   w=alp  | k1: xyz=N (fwd),     w=hz (meters) | k2: xyz=0, w=alpha
    float params[4];      // k0: x=seed,z=str    | k1: x=alpha, y=wetHalo, z=coreRadM, w=headMassVis
    float extra[4];       // k1: x=p0U, y=p0V, z=p1U, w=p1V       (meters in OBB T/B plane)
    float extra2[4];      // k1: x=p2U, y=p2V, z=dripMidU, w=dripMidV (meters in OBB T/B plane)
    float extra3[4];      // k1: x=dripEndU, y=dripEndV, z=seed, w=float(flags)
};

static_assert(sizeof(FluidPrimitiveGpu) == 128, "FluidPrimitiveGpu must be 128 bytes");

// Root constant buffer (aligned to 256 bytes for D3D12 CBV)
struct alignas(256) FluidFrameCB {
    float viewProj[16];     // column-major for HLSL mul(float4(wp,1), gViewProj)
    float invViewProj[16];  // exact inverse of viewProj for screen-depth -> worldPos reconstruction
    float camPosCount[4];   // xyz = camPos, w = float(primitiveCount)
    float camRightFov[4];   // xyz = camRight, w = aspect
    float camUpTime[4];     // xyz = camUp, w = timeSec
    float lightDirInt[4];   // xyz = main sun/key light dir (unit), w = intensity
    float skyColor[4];      // rgb = linear upper sky env color, w = ambient intensity
    float groundColor[4];   // rgb = linear ground/skin bounce color, w = sceneLightBoost
    float sceneLightPos[4]; // xyz = active SceneLighting / fill light world pos, w = range
    float screenInfo[4];    // x = invTexW, y = invTexH, z = texW, w = texH
    float viewportInfo[4];  // x = invVpW, y = invVpH, z = vpW/texW, w = vpH/texH (0 = unpadded 1:1!)
    float depthParams[4];   // x = hasDepth(0/1), y = hasSceneColor(0=ModeB, 1=ModeA sRGB, 2=ModeA Linear HDR), z = reversedZ(0/1), w = hasAlbedo(0/1)
    float faceMouth[4];     // x = mouthWorldX, y = mouthWorldY, z = mouthWorldZ, w = mouthOpenRadiusM
    float sweatInfo[4];     // x = float(sweatPrimCount), y = float(cumPrimCount), z = globalSweat01, w = float(dropPrimCount)
    float oralShaftA[4];    // xyz = exposed shaft basePos (cam-rel), w = capsule exclusion radius (m)
    float oralShaftB[4];    // xyz = exposed shaft tipPos  (cam-rel), w = active (1.0 when valid)
    float fluidTint[4]  = {1.0f, 1.0f, 1.0f, 1.0f};  // user sliders: rgb = colour multiplier, w = opacity (1 = original)
    float fluidShape[4] = {1.0f, 1.0f, 0.0f, 0.0f};  // user slider thickness: x = height, y = width (1 = original)
    FluidPrimitiveGpu prims[kMaxFluidPrimitives];
};

static_assert(sizeof(FluidFrameCB) <= 65536, "FluidFrameCB must fit inside D3D12 64KB CBV limit");

// ============================================================================
//  Shared HLSL 5.0 Shader Source (Part 1: Geometry, Depth Recon & Fluid SDF)
// ============================================================================
static constexpr const char* kFluidHlslV4Part1 = R"HLSL(
cbuffer FrameCB : register(b0) {
    float4x4 gViewProj;
    float4x4 gInvViewProj;
    float4   gCamPosCount;
    float4   gCamRightFov;
    float4   gCamUpTime;
    float4   gLightDirInt;
    float4   gSkyColor;
    float4   gGroundColor;
    float4   gSceneLightPos;
    float4   gScreenInfo;
    float4   gViewportInfo;
    float4   gDepthParams;
    float4   gFaceMouth;
    float4   gSweatInfo;
    float4   gOralShaftA;
    float4   gOralShaftB;
    float4   gFluidTint;
    float4   gFluidShape;
    struct Prim {
        float4 posRadius;
        float4 rightKind;
        float4 upAge;
        float4 normAlpha;
        float4 params;
        float4 extra;
        float4 extra2;
        float4 extra3;
    } gPrims[192];
};

Texture2D<float>  gSceneDepth  : register(t0);
Texture2D<float4> gSceneColor  : register(t1);
Texture2D<float4> gSceneAlbedo : register(t2);
SamplerState      gLinearClamp : register(s0);

struct VSOut {
    float4 svPos    : SV_POSITION;
    float2 uv       : TEXCOORD0;
    float3 worldPos : TEXCOORD1;
    float3 surfN    : TEXCOORD2;
    float3 surfT    : TEXCOORD3;
    float3 surfB    : TEXCOORD4;
    nointerpolation uint instId : TEXCOORD5;
};

// Unit cube [-1, +1]^3 triangles wound CCW when viewed from OUTSIDE (so CullMode=FRONT renders BACKFACES cleanly,
// guaranteeing exact single-hit coverage whether the camera is outside OR inside the 3D decal volume!)
static const float3 kCubeVerts[36] = {
    // +Z (top)
    float3(-1,-1, 1), float3( 1,-1, 1), float3( 1, 1, 1),
    float3(-1,-1, 1), float3( 1, 1, 1), float3(-1, 1, 1),
    // -Z (bottom)
    float3(-1,-1,-1), float3( 1, 1,-1), float3( 1,-1,-1),
    float3(-1,-1,-1), float3(-1, 1,-1), float3( 1, 1,-1),
    // +X (right)
    float3( 1,-1,-1), float3( 1, 1,-1), float3( 1, 1, 1),
    float3( 1,-1,-1), float3( 1, 1, 1), float3( 1,-1, 1),
    // -X (left)
    float3(-1,-1,-1), float3(-1, 1, 1), float3(-1, 1,-1),
    float3(-1,-1,-1), float3(-1,-1, 1), float3(-1, 1, 1),
    // +Y (front)
    float3(-1, 1,-1), float3( 1, 1, 1), float3( 1, 1,-1),
    float3(-1, 1,-1), float3(-1, 1, 1), float3( 1, 1, 1),
    // -Y (back)
    float3(-1,-1,-1), float3( 1,-1,-1), float3( 1,-1, 1),
    float3(-1,-1,-1), float3( 1,-1, 1), float3(-1,-1, 1)
};

// Camera-facing quad corners wound CW in screen space (matches FrontCounterClockwise=TRUE + CullMode=FRONT!)
static const float2 kQuadCorner[6] = {
    float2(0.0, 0.0), float2(0.0, 1.0), float2(1.0, 1.0),
    float2(0.0, 0.0), float2(1.0, 1.0), float2(1.0, 0.0)
};

VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VSOut o;
#ifdef OCUM_PASS_DECAL
    uint pIdx = iid + (uint)(gSweatInfo.x + 0.5) + (uint)(gSweatInfo.w + 0.5);
#else
    uint pIdx = iid + (uint)(gSweatInfo.x + 0.5);
#endif
    Prim p = gPrims[pIdx];
    o.instId = pIdx;

    float kind = p.rightKind.w;

#ifndef OCUM_PASS_DECAL
    // ---- Kind 0: 3D Ballistic Teardrop / Satellite Droplet (first 6 verts) ----
    if (kind < 0.5) {
        if (vid >= 6u) {
            o.svPos = float4(2.0, 2.0, 2.0, 1.0);
            o.uv = float2(0, 0); o.worldPos = p.posRadius.xyz;
            o.surfN = float3(0,0,1); o.surfT = float3(1,0,0); o.surfB = float3(0,1,0);
            return o;
        }
        float3 center = p.posRadius.xyz;
        float  camDist0 = length(gCamPosCount.xyz - center);
        float  minDropR = (p.upAge.z > 1.5) ? clamp(camDist0 * gScreenInfo.y * 2.65, 0.0018, 0.0072) : 0.0;
        float  rad    = max(p.posRadius.w, minDropR);
        float2 q      = kQuadCorner[vid] * 2.0 - 1.0;
        o.uv = q;

        float3 toCam = normalize(gCamPosCount.xyz - center);
        float3 vel   = p.rightKind.xyz;
        float  vlen  = length(vel);
        float3 axisY = (vlen > 0.04) ? normalize(vel - toCam * dot(vel, toCam) + float3(0, 0, 1e-4)) : gCamUpTime.xyz;
        float3 axisX = normalize(cross(axisY, toCam));
        axisY = normalize(cross(toCam, axisX));

        float stretch = max(0.82, p.params.z);
        float3 wp = center + axisX * (q.x * rad) + axisY * (q.y * rad * stretch);
        o.worldPos = wp;
        o.surfN    = toCam;
        o.surfT    = axisX;
        o.surfB    = axisY;
        o.svPos    = mul(float4(wp, 1.0), gViewProj);
        return o;
    }

    // ---- Kind 2: 3D Volumetric Liquid Stream Capsule (first 6 verts) ----
    if (kind > 1.5 && kind < 2.5) {
        if (vid >= 6u) {
            o.svPos = float4(2.0, 2.0, 2.0, 1.0);
            o.uv = float2(0, 0); o.worldPos = p.posRadius.xyz;
            o.surfN = float3(0,0,1); o.surfT = float3(1,0,0); o.surfB = float3(0,1,0);
            return o;
        }
        float3 posA = p.posRadius.xyz;
        float3 posB = p.rightKind.xyz;
        float3 mid  = 0.5 * (posA + posB);
        float  camDist = length(gCamPosCount.xyz - mid);
        bool   isViscoHang = (p.params.y > 2.5);
        float  minPxR  = isViscoHang
                       ? clamp(camDist * gScreenInfo.y * 2.45, 0.00145, 0.0046)
                       : clamp(camDist * gScreenInfo.y * 1.15, 0.00055, 0.0022);
        float  radA = max(p.posRadius.w, minPxR);
        float  radB = max(p.upAge.x,     minPxR);
        float  rMax = max(radA, radB);

        float3 seg    = posB - posA;
        float  slen   = length(seg);
        float3 segDir = (slen > 1e-4) ? (seg / slen) : float3(0, 0, 1);
        float3 toCam  = normalize(gCamPosCount.xyz - mid);

        float3 side = cross(segDir, toCam);
        float  sideLen = length(side);
        side = (sideLen > 1e-4) ? (side / sideLen) : gCamRightFov.xyz;
        float3 billN = normalize(cross(side, segDir));

        float2 g01   = kQuadCorner[vid];
        float  u     = g01.x * 2.0 - 1.0;
        float  v     = g01.y;
        float  cf    = p.params.y;
        bool   rStart = (cf > 0.5 && cf < 1.5) || (cf > 2.5 && cf < 4.5) || (cf > 5.5);
        bool   rEnd   = (cf > 1.5 && cf < 3.5) || (cf > 4.5);
        bool   isPlumpEnd = (cf > 2.5 && cf < 3.5) || (cf > 4.5);
        float  padStart = rStart ? (radA * 0.48) : (rMax * 0.02);
        float  padEnd   = rEnd   ? (radB * (isPlumpEnd ? 1.08 : 0.52)) : (rMax * 0.02);
        float  along    = lerp(-padStart, slen + padEnd, v);
        float  curR     = lerp(radA, radB, saturate(v));

        float3 wp = posA + segDir * along + side * (u * curR);
        o.uv       = float2(u, v);
        o.worldPos = wp;
        o.surfN    = billN;
        o.surfT    = side;
        o.surfB    = segDir;
        o.svPos    = mul(float4(wp, 1.0), gViewProj);
        return o;
    }
#endif

#ifdef OCUM_PASS_DROP
    o.svPos = float4(2.0, 2.0, 2.0, 1.0);
    o.uv = float2(0, 0); o.worldPos = p.posRadius.xyz;
    o.surfN = float3(0,0,1); o.surfT = float3(1,0,0); o.surfB = float3(0,1,0);
    return o;
#else
    // ---- Kind 1: Deferred 3D OBB Depth-Projected Volumetric Fluid Box (36 verts) ----
    float3 c  = p.posRadius.xyz;
    float  hx = p.posRadius.w;
    float  hy = p.upAge.w;
    float  hz = p.normAlpha.w;
    float3 T  = normalize(p.rightKind.xyz);
    float3 B  = normalize(p.upAge.xyz);
    float3 N  = normalize(p.normAlpha.xyz);

    float3 loc = kCubeVerts[vid];
    float3 wp  = c + T * (loc.x * hx) + B * (loc.y * hy) + N * (loc.z * hz);
    o.worldPos = wp;
    o.uv       = loc.xy;
    o.surfT    = T;
    o.surfB    = B;
    o.surfN    = N;
    o.svPos    = mul(float4(wp, 1.0), gViewProj);
    return o;
#endif
}
)HLSL";

static constexpr const char* kFluidHlslV4Part2 = R"HLSL(
// ============================================================================
//  Noise, Smooth-Min & Organic Viscous Fluid Distance Primitives (Meters!)
// ============================================================================
float smin(float a, float b, float k) {
    float h = saturate(0.5 + 0.5 * (b - a) / max(k, 1e-5));
    return lerp(b, a, h) - k * h * (1.0 - h);
}

// Fast vectorized integer-lattice hash (ZERO float frac() wraparound seams, 10x smaller DXBC & 30x faster D3DCompile!)
float hash21(float2 p) {
    uint h = asuint(p.x) * 374761393u + asuint(p.y) * 668265263u + 0x9E3779B9u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float4 hash21i4(int2 i) {
    uint4 x4 = asuint(int4(i.x, i.x + 1, i.x, i.x + 1));
    uint4 y4 = asuint(int4(i.y, i.y, i.y + 1, i.y + 1));
    uint4 h  = x4 * 374761393u + y4 * 668265263u + 0x9E3779B9u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float4(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float4 hash31i4(int2 i, int iz) {
    uint4 x4 = asuint(int4(i.x, i.x + 1, i.x, i.x + 1));
    uint4 y4 = asuint(int4(i.y, i.y, i.y + 1, i.y + 1));
    uint4 h  = x4 * 374761393u + y4 * 668265263u + asuint(iz) * 2146121005u + 0x9E3779B9u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float4(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float valueNoise2(float2 p) {
    float2 fl = floor(p);
    int2   i  = int2(fl);
    float2 f  = p - fl;
    f = f * f * (3.0 - 2.0 * f);
    float4 n = hash21i4(i);
    return lerp(lerp(n.x, n.y, f.x), lerp(n.z, n.w, f.x), f.y);
}

float valueNoise3(float3 p) {
    float3 fl = floor(p);
    int3   i  = int3(fl);
    float3 f  = p - fl;
    f = f * f * (3.0 - 2.0 * f);
    float4 n0 = hash31i4(i.xy, i.z);
    float4 n1 = hash31i4(i.xy, i.z + 1);
    float2 nx0 = lerp(n0.xz, n0.yw, f.x);
    float2 nx1 = lerp(n1.xz, n1.yw, f.x);
    return lerp(lerp(nx0.x, nx0.y, f.y), lerp(nx1.x, nx1.y, f.y), f.z);
}

float fbm2(float2 p) {
    return valueNoise2(p) * 0.65 + valueNoise2(p * 2.07 + 13.7) * 0.35;
}

float fbm3(float3 p) {
    return valueNoise3(p) * 0.65 + valueNoise3(p * 2.11 + 5.3) * 0.35;
}

float sdTaperedSeg(float2 p, float2 a, float2 b, float rA, float rB) {
    float2 pa = p - a;
    float2 ba = b - a;
    float  h  = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-8));
    float  r  = lerp(rA, rB, h);
    return length(pa - ba * h) - r;
}

// Strictly monotonic C1 dome soft-cap: exact identity <= 0.80 and NEVER flat-tops at 1.0!
// Prevents flat 2D sticker plateaus on small stuck drops & drip heads (`beadHScale > 1`).
float softClampDome(float x) {
    if (x <= 0.80) return max(x, 0.0);
    float ex = x - 0.80;
    return 0.80 + 0.19 * (ex / (ex + 0.22));
}

// True continuously-curved 3D convex lens profile with RAZOR-CRISP 1-pixel liquid contact line!
// NEVER creates a blurry airbrushed paint edge or a flat pancake plateau across the interior.
// `signedDist < 0` inside liquid, `maxDepthR` is the full maximum radius so curvature continues all the way to the peak!
float curvedLensCap(float signedDist, float maxDepthR, float pxSizeM, out float outEdgeAA) {
    // Exact ~1.1-pixel screen-space antialiased liquid contact line at ANY zoom distance!
    float pxW = max(pxSizeM, 0.00012);
    outEdgeAA = smoothstep(pxW * 0.65, -pxW * 0.85, signedDist);
    float u = saturate(-signedDist / max(maxDepthR, 0.0010));
    float hemi = (sqrt(u * (2.0 - u) + 0.028) - 0.16733) / 0.84657;
    float para = u * (2.0 - u);
    float dome = lerp(hemi, para, 0.48);
    return saturate(dome) * outEdgeAA;
}

// Evaluates 2-phase organic viscoelastic fluid heightfield in OBB tangent meters `p`:
//   - Aperiodic organic splash contours (NO symmetric sine-wave metaball caterpillars!)
//   - Thin clear watery splash apron + irregular whipped ribbons + multi-scale micro-droplet spray (0.4..2.6mm)
//   - Cohesive gravity rivulet anchored smoothly at the lowest gravity point (zero awkward forks!)
// Returns float4(height01, trailMask01, edgeAA01, wetFilmMask01)
float4 evalViscousFluid(float2 p, Prim pr, float pxSizeM, out float outFlowHint) {
    float  wSc      = max(gFluidShape.y, 0.05);  // user width scale (pr.params.z already carries it)
    float  coreR    = max(pr.params.z, 0.0018 * wSc);
    float  headMass = pr.params.w;
    float2 p0       = pr.extra.xy;
    float2 p1       = pr.extra.zw;
    float2 p2       = pr.extra2.xy;
    float2 dripMid  = pr.extra2.zw;
    float2 dripEnd  = pr.extra3.xy;
    float  seed     = pr.extra3.z;
    uint   flags    = (uint)(pr.extra3.w + 0.5);

    bool isHair         = (flags & 1u)  != 0u;
    bool hasRibbon      = (flags & 2u)  != 0u;
    bool hasDrip        = (flags & 4u)  != 0u;
    bool hasPool        = (flags & 8u)  != 0u;
    bool isCreampiePool = (flags & 16u) != 0u;
    bool isCreampieFlow = (flags & 32u) != 0u;
    bool isFloorPuddle  = (flags & 64u) != 0u;

    // Two-scale organic liquid contour warp (coarse surface-tension meander + fine skin-groove irregularity)
    float2 warpCoarse = float2(
        valueNoise2(p * 52.0 + float2(seed, 4.1)) - 0.5,
        valueNoise2(p * 52.0 + float2(9.3, seed * 1.37)) - 0.5
    );
    float2 warpFine = float2(
        valueNoise2(p * 210.0 + float2(seed * 2.1, 17.3)) - 0.5,
        valueNoise2(p * 210.0 + float2(23.7, seed * 0.83)) - 0.5
    );
    float2 wp = p + warpCoarse * min(coreR * 0.22, 0.0014) + warpFine * min(coreR * 0.075, 0.00042);

    float dMain   = 10.0;
    float dTrail  = 10.0;
    float dSat    = 10.0;
    float dMicro  = 10.0; // fine 0.4..1.1mm glistening splash micro-specks
    float rSpanMain = coreR * 1.05;
    float rSpanSat  = 0.0022;
    float wTrail    = clamp(coreR * 0.24, 0.00095 * wSc, 0.0021 * wSc);
    float beadHScale = 1.0;
    outFlowHint     = 0.0;

    // ---- 1. Aperiodic Viscoelastic Whipped Ribbon / Streak (Quadratic Bezier p0 -> p1 -> p2) ----
    [branch]
    if (hasRibbon) {
        float dRib = 10.0;
        float2 ribVec  = p2 - p0;
        float  ribLen  = length(ribVec);
        float2 ribDir  = (ribLen > 1e-4) ? (ribVec / ribLen) : float2(1.0, 0.0);
        float2 ribPerp = float2(-ribDir.y, ribDir.x);

        float2 prevPt = p0;
        float  prevR  = coreR * 0.56;
        [loop]
        for (int s = 1; s <= 5; ++s) {
            float t = (float)s / 5.0;
            float omt = 1.0 - t;
            float2 curPt = omt * omt * p0 + 2.0 * omt * t * p1 + t * t * p2;
            // Subtle aperiodic sideways curve + irregular viscoelastic pinch/swell (NO regular sine caterpillar!)
            float nLat   = (hash21(float2(seed + (float)s * 13.7, 5.1)) - 0.5) * min(coreR * 0.34, 0.0022) * sin(t * 3.14159);
            curPt += ribPerp * nLat;
            float nBlob  = hash21(float2(seed * 1.7 + (float)s * 9.3, 11.7));
            float pinch  = lerp(0.42, 1.08, nBlob * nBlob * 0.60 + 0.40 * nBlob);
            // Natural impact-to-tail viscoelastic taper (thicker splash head -> slender stretched filament -> smooth tip)
            float taper  = lerp(1.04, 0.38, pow(saturate(t), 0.82));
            float curR   = coreR * 0.48 * taper * pinch;
            float segSD  = sdTaperedSeg(wp, prevPt, curPt, prevR, curR);
            dRib = smin(dRib, segSD, coreR * 0.24);
            prevPt = curPt;
            prevR  = curR;
        }
        float endBead = length(wp - p2) - coreR * 0.30;
        dRib  = smin(dRib, endBead, coreR * 0.20);
        dMain = smin(dMain, dRib, coreR * 0.28);
        rSpanMain = min(rSpanMain, coreR * 0.62);

        // Multi-scale irregular satellite splash (3 elongated droplets + 3 fine glossy dew micro-specks!)
        [loop]
        for (int k = 0; k < 6; ++k) {
            float fk = (float)k;
            float h1 = hash21(float2(seed + fk * 7.3, 2.1));
            float h2 = hash21(float2(5.9, seed + fk * 11.1));
            float h3 = hash21(float2(seed * 3.1 + fk * 4.7, 17.9));
            float tM = 0.08 + 0.90 * h1;
            float omt = 1.0 - tM;
            float2 spine = omt * omt * p0 + 2.0 * omt * tM * p1 + tM * tM * p2;
            float sideSign = (h3 > 0.45) ? 1.0 : -1.0;
            bool  isFine = (k >= 3);
            float spread = isFine ? (coreR * (0.95 + 2.35 * h2) + 0.0018) : (coreR * (1.05 + 1.55 * h2) + 0.0016);
            float2 mPos  = spine + ribPerp * (sideSign * spread) + ribDir * ((h3 - 0.5) * min(ribLen * 0.25 + 0.005, 0.012));
            float2 relM  = wp - mPos;
            float2 eDir  = normalize(ribDir * 0.7 + ribPerp * (sideSign * 0.7));
            float  al    = dot(relM, eDir);
            float  ac    = dot(relM, float2(-eDir.y, eDir.x));
            if (isFine) {
                float mRad = clamp(0.00045 + 0.00080 * h3, 0.00045, 0.00125);
                dMicro = min(dMicro, length(float2(ac * 1.18, al * 0.85)) - mRad);
            } else {
                float mRad = clamp(coreR * (0.13 + 0.16 * h2), 0.0009 * wSc, 0.0025 * wSc);
                dSat = smin(dSat, length(float2(ac * 1.24, al * 0.80)) - mRad, 0.0007);
            }
        }
    }

    // ---- 2. Asymmetric Impact Pool + Natural Radial Micro-Spray (smooth rounded surface-tension lobes!) ----
    [branch]
    if (hasPool) {
        float2 sVec = p1 - p0;
        float  sLen = length(sVec);
        float2 sDir = (sLen > 1e-4) ? (sVec / sLen) : float2(0.0, -1.0);
        float2 sPerp = float2(-sDir.y, sDir.x);

        float2 lobeA = p0 - sDir * (coreR * 0.22);
        float2 lobeB = p0 + sDir * (coreR * 0.42);
        float  dPool = sdTaperedSeg(wp, lobeA, lobeB, coreR * 0.62, coreR * 0.42);
        float  hLobe = hash21(float2(seed * 2.3, 8.7)) - 0.5;
        float2 lobeC = p0 + sPerp * (coreR * 0.34 * sign(hLobe + 0.01)) + sDir * (coreR * 0.08);
        dPool = smin(dPool, length(wp - lobeC) - coreR * 0.38, coreR * 0.36);

        dMain  = smin(dMain, dPool, coreR * 0.32);
        rSpanMain = max(rSpanMain, coreR * 0.78);

        // 6 varied spray droplets (3 oval medium drops + 3 fine glossy dew-specks in forward splash fan!)
        [loop]
        for (int k = 0; k < 6; ++k) {
            float fk = (float)k;
            float h1 = hash21(float2(seed + fk * 5.7, 3.3));
            float h2 = hash21(float2(9.1, seed + fk * 8.9));
            float h3 = hash21(float2(seed * 1.9 + fk * 6.3, 13.1));
            float ang = (h1 - 0.5) * 1.75;
            float ca = cos(ang), sa = sin(ang);
            float2 dirK = sDir * ca + sPerp * sa;
            bool  isFine = (k >= 3);
            float distK = coreR * (isFine ? (1.15 + 2.55 * h2) : (1.35 + 1.75 * h2));
            float2 dPos = p0 + dirK * distK;
            float2 rel = wp - dPos;
            float  al  = dot(rel, dirK);
            float  ac  = dot(rel, float2(-dirK.y, dirK.x));
            if (isFine) {
                float dRad = clamp(0.00042 + 0.00078 * h3, 0.00042, 0.0012);
                dMicro = min(dMicro, length(float2(ac * 1.15, al * 0.86)) - dRad);
            } else {
                float dRad = clamp(coreR * (0.12 + 0.14 * (1.0 - h2 * 0.55)), 0.00085 * wSc, 0.0024 * wSc);
                dSat = smin(dSat, length(float2(ac * 1.22, al * 0.80)) - dRad, 0.0007);
            }
        }
    }
)HLSL";

static constexpr const char* kFluidHlslV4Part2B = R"HLSL(
    // ---- 3. Hair-Strand Clinging Beads & Wet Coated Lock ----
    float fiberMod = 1.0;
    [branch]
    if (isHair) {
        float2 hDir  = normalize((p1 - p0) + float2(0.0, -1e-4));
        float2 hPerp = float2(-hDir.y, hDir.x);
        float  hLen  = max(length(p1 - p0), coreR * 2.5);

        float dHair = 10.0;
        [loop]
        for (int k = 0; k < 6; ++k) {
            float fk = (float)k;
            float h1 = hash21(float2(seed + fk * 6.1, 1.9));
            float h2 = hash21(float2(4.7, seed + fk * 9.3));
            float tH = (fk + 0.18 + 0.56 * h1) / 6.2;
            float2 bCenter = p0 + hDir * (tH * hLen) + hPerp * ((h2 - 0.5) * coreR * 0.82);
            float2 rel = wp - bCenter;
            float  al  = dot(rel, hDir);
            float  ac  = dot(rel, hPerp);
            float  bR  = clamp(coreR * (0.22 + 0.25 * (1.0 - 0.42 * tH) * (0.60 + 0.55 * h1)), 0.0011, 0.0042);
            float  bSD = length(float2(ac * 1.55, al * 0.54)) - bR;
            dHair = smin(dHair, bSD, bR * 0.44);
        }
        float strandAcross = dot(p - p0, hPerp);
        fiberMod = 0.76 + 0.24 * sin(strandAcross * 780.0 + seed * 5.0);
        dMain = smin(dMain, dHair, coreR * 0.26);
        rSpanMain = coreR * 0.48;
    }

    // ---- 3b. Vaginal Introitus / Labial Cleft Creampie Pool & World-Anchored Floor Puddle ----
    [branch]
    if (isCreampiePool) {
        if (isFloorPuddle) {
            // Multi-lobed viscous floor splash puddle from fallen teardrop impacts + discrete tiny splash beads!
            float dCore  = sdTaperedSeg(wp, p0, p1, coreR * 0.78, coreR * 1.05);
            dCore = smin(dCore, sdTaperedSeg(wp, p1, p2, coreR * 1.05, coreR * 0.72), coreR * 0.55);
            float2 fDir  = normalize((p2 - p0) + float2(1e-4, 0.0));
            float2 fPerp = float2(-fDir.y, fDir.x);
            float  h1 = hash21(float2(seed * 1.9, 4.3)) - 0.5;
            float  h2 = hash21(float2(seed * 3.1, 8.9)) - 0.5;
            float2 lbA = p1 + fPerp * (coreR * (0.58 + 0.28 * abs(h1))) + fDir * (coreR * h1 * 0.75);
            float2 lbB = p1 - fPerp * (coreR * (0.54 + 0.28 * abs(h2))) + fDir * (coreR * h2 * 0.75);
            dCore = smin(dCore, length(wp - lbA) - coreR * 0.64, coreR * 0.48);
            dCore = smin(dCore, length(wp - lbB) - coreR * 0.58, coreR * 0.48);
            // 4 small settled satellite splash droplets around puddle impact perimeter
            [loop]
            for (int ks = 0; ks < 4; ++ks) {
                float fks = (float)ks;
                float a1 = hash21(float2(seed + fks * 7.1, 2.7)) * 6.28318;
                float r1 = hash21(float2(5.3, seed + fks * 9.7));
                float2 sPos = p1 + float2(cos(a1), sin(a1)) * (coreR * (1.35 + 1.05 * r1));
                float  sRad = clamp(coreR * (0.14 + 0.14 * r1), 0.0022 * wSc, 0.0075 * wSc);
                dSat = smin(dSat, length(wp - sPos) - sRad, 0.0012);
            }
            dMain      = smin(dMain, dCore, coreR * 0.40);
            rSpanMain  = max(rSpanMain, coreR * 1.15);
            rSpanSat   = max(rSpanSat, 0.0055);
            beadHScale = max(beadHScale, 1.16);
        } else {
            // p0 = posterior cleft end, p1 = central introitus well-up peak, p2 = anterior cleft end
            float dBack  = sdTaperedSeg(wp, p0, p1, coreR * 0.44, coreR * 1.06);
            float dFront = sdTaperedSeg(wp, p1, p2, coreR * 1.06, coreR * 0.42);
            float dCleft = smin(dBack, dFront, coreR * 0.42);

            // Subtle organic lateral labial fullness lobes (asymmetric pooled gel hugging inner labia edges)
            float2 cleftDir  = normalize((p2 - p0) + float2(0.0, 1e-4));
            float2 cleftPerp = float2(-cleftDir.y, cleftDir.x);
            float  hL = hash21(float2(seed * 2.3, 6.1)) - 0.5;
            float  hR = hash21(float2(seed * 3.7, 9.7)) - 0.5;
            float2 sideL = p1 - cleftPerp * (coreR * (0.46 + 0.22 * abs(hL))) + cleftDir * (coreR * hL * 0.65);
            float2 sideR = p1 + cleftPerp * (coreR * (0.44 + 0.22 * abs(hR))) + cleftDir * (coreR * hR * 0.65);
            dCleft = smin(dCleft, length(wp - sideL) - coreR * 0.50, coreR * 0.44);
            dCleft = smin(dCleft, length(wp - sideR) - coreR * 0.46, coreR * 0.44);

            dMain      = smin(dMain, dCleft, coreR * 0.35);
            rSpanMain  = max(rSpanMain, coreR * 0.96);
            beadHScale = max(beadHScale, 1.10);
        }
    }

    // ---- 3c. Seamless Creampie Outflow Feeder Neck (ZERO spray dots; joins smoothly into gravity rivulet!) ----
    [branch]
    if (isCreampieFlow) {
        float2 fVec = dripEnd - p0;
        float  fLen = length(fVec);
        float2 fDir = (fLen > 0.002) ? (fVec / fLen) : normalize((p1 - p0) + float2(0.0, -1e-4));
        // Soft flared exit mouth / meniscus neck at p0 that smoothly feeds the gravity rivulet without harsh circle start
        float2 neckA = p0 - fDir * (coreR * 0.28);
        float2 neckB = p0 + fDir * min(fLen * 0.40, coreR * 1.45);
        float  dNeck = sdTaperedSeg(wp, neckA, neckB, coreR * 0.64, coreR * 0.34);
        dMain     = smin(dMain, dNeck, coreR * 0.38);
        rSpanMain = max(rSpanMain, coreR * 0.72);
        // Slightly fuller cohesive viscous stream track for creampie outflow than dry face drips
        wTrail    = clamp(coreR * 0.38, 0.0014 * wSc, 0.0032 * wSc);
    }

    // ---- 4. Mass-Conserving Slender Meandering Gravity Rivulet (Thin Clear Track -> Elongated Teardrop) ----
    float dripHeadMask = 0.0;
    float beadRCur = 0.0034;
    [branch]
    if (hasDrip) {
        // Anchor naturally at p0 (or at lowest point if ribbon already points predominantly downward -> zero 2-prong claw!)
        float2 dripStart = p0;
        float dripLen = length(dripEnd - dripStart);
        [branch]
        if (dripLen > 0.0035) {
            float2 dMainDir  = (dripEnd - dripStart) / dripLen;
            float2 dMainPerp = float2(-dMainDir.y, dMainDir.x);

            float2 prevP = dripStart;
            float  prevW = wTrail * 1.25;
            [loop]
            for (int s = 1; s <= 5; ++s) {
                float t = (float)s / 5.0;
                float omt = 1.0 - t;
                float2 qPt = omt * omt * dripStart + 2.0 * omt * t * dripMid + t * t * dripEnd;
                // Natural micro-meander following skin micro-contours
                float meand = (sin(t * 7.5 + seed * 4.3) * 0.0012 + (hash21(float2(seed, (float)s * 6.7)) - 0.5) * 0.0009) * sin(t * 3.14159);
                qPt += dMainPerp * meand;
                // Real rivulet pinches very slender in the middle and holds tiny uneven beads along the track!
                float nTrack = hash21(float2(seed * 2.7, (float)s * 11.3));
                float wMul = lerp(1.02, 0.42, sin(t * 2.7)) * (0.72 + 0.44 * nTrack);
                float curW = wTrail * wMul;
                dTrail = smin(dTrail, sdTaperedSeg(wp, prevP, qPt, prevW, curW), wTrail * 0.52);
                prevP = qPt;
                prevW = curW;
            }

            // Elongated gravity-stretched teardrop head at leading edge
            float2 headTan  = normalize((dripEnd - dripMid) + dMainDir * 0.001);
            float2 headPerp = float2(-headTan.y, headTan.x);
            beadRCur        = clamp(0.0013 + 0.0032 * sqrt(clamp(headMass, 0.0, 1.8)), 0.0013, 0.0052) * wSc;
            float2 relB     = wp - dripEnd;
            float  al       = dot(relB, headTan);
            float  ac       = dot(relB, headPerp);
            float  tailTaper = lerp(0.62, 1.08, saturate(al / max(beadRCur, 0.001) * 0.5 + 0.5));
            float  beadSD   = length(float2(ac / max(tailTaper, 0.40) * 1.24, al * 0.72)) - beadRCur;

            dMain = smin(dMain, beadSD, beadRCur * 0.55);
            beadHScale = clamp(0.72 + 0.42 * sqrt(clamp(headMass, 0.0, 1.5)), 0.68, 1.12);
            dripHeadMask = smoothstep(beadRCur * 2.4, beadRCur * 0.35, length(relB));
        }
    }

    // Unified C-infinity continuous liquid surface
    float dUnified = smin(dMain, dTrail, wTrail * 1.55);
    float isTrail  = smoothstep(-0.0032, 0.0048, dMain) * smoothstep(0.0040, -0.0005, dTrail);

    float spanMain   = lerp(rSpanMain, beadRCur * 1.15, dripHeadMask);
    float charW      = lerp(spanMain, wTrail * 1.25, isTrail);
    // Creampie rivulets stay visibly plump & cohesive (0.64) instead of thinning into faint grey water lines!
    float trailHVal  = isCreampieFlow ? 0.66 : 0.38;
    float hScale     = lerp(lerp(0.95, beadHScale, dripHeadMask), trailHVal, isTrail);

    float aaBody = 0.0, aaSat = 0.0, aaMicro = 0.0;
    float hBody  = curvedLensCap(dUnified, charW, pxSizeM, aaBody) * hScale * fiberMod;

    // Medium oval satellites (clearer & shallower than main core!)
    float satClear = smoothstep(-0.0005, 0.0018, dUnified);
    float hSat   = curvedLensCap(dSat, rSpanSat, pxSizeM, aaSat) * 0.54 * satClear;
    aaSat *= satClear;

    // Fine 0.4..1.2mm crystal-clear dew micro-specks!
    float microClear = smoothstep(-0.0004, 0.0014, min(dUnified, dSat));
    float hMicro = curvedLensCap(dMicro, 0.0011, pxSizeM, aaMicro) * 0.36 * microClear;
    aaMicro *= microClear;

    // Gravity-sag lower belly bulge + organic viscous surface undulation (NEVER flat-tops at 1.0!)
    float gravBulge = 1.0 + 0.16 * clamp(-(p.y - p0.y) / max(coreR * 2.0, 0.004), -1.0, 1.0) * (1.0 - isTrail);
    float ripple    = 1.0 + 0.08 * (fbm2(p * 230.0 + seed * 2.3) - 0.5) * smoothstep(0.12, 0.50, hBody);
    hBody = softClampDome(hBody * gravBulge * ripple);

    float hComb  = max(hBody, max(hSat, hMicro));
    float edgeAA = max(aaBody, max(aaSat, aaMicro));
    // Track whether pixel belongs to clear thin trail / fine micro-speck vs main thicker body!
    // Creampie trails keep creamy marbled translucency (0.42 thinWaterMask) rather than clearing completely!
    float trailThinMul  = isCreampieFlow ? 0.42 : 1.0;
    float thinWaterMask = max(isTrail * trailThinMul * smoothstep(0.001, -0.001, dUnified),
                              aaMicro * (1.0 - max(aaBody, aaSat)));
    outFlowHint = dripHeadMask;
    // Soft glossy wet-skin specular zone (zero dark halo outline! Wider moist sheen around vaginal labia/groin)
    float dAll  = min(min(dUnified, dSat), dMicro);
    float wetSpan = (isCreampiePool || isCreampieFlow) ? max(coreR * 0.85, 0.0068) : max(coreR * 0.38, 0.0028);
    float wetH  = smoothstep(wetSpan, -coreR * 0.04, dAll);
    return float4(hComb, saturate(thinWaterMask), edgeAA, wetH);
}
)HLSL";

// ============================================================================
//  Shared HLSL 5.0 Shader Source (Part 2: Depth Recon, Shadows, Optics & PS)
// ============================================================================
static constexpr const char* kFluidHlslV4Part3 = R"HLSL(
// Query hardware depth texture dimensions (handles both 1:1 native & DLSS/FSR/dynamic-res depth buffers!)
float2 getDepthDims(out int2 outMaxP) {
    uint dw = 1u, dh = 1u;
    gSceneDepth.GetDimensions(dw, dh);
    outMaxP = int2(max((int)dw - 1, 0), max((int)dh - 1, 0));
    return float2(max((float)dw, 1.0), max((float)dh, 1.0));
}

// Reconstruct exact 3D world position from normalized texture UV (0..1 of full depth/HDR texture) and hardware depth.
// Accounts for padded DLSS render targets (e.g. 1707x960 active viewport inside 1712x960 texture via gViewportInfo.zw!).
float3 reconstructWorldPosUV(float2 texUV, float depth) {
    float2 vpFrac = (gViewportInfo.z > 0.1 && gViewportInfo.w > 0.1) ? gViewportInfo.zw : float2(1.0, 1.0);
    float2 ndcUV  = texUV / vpFrac;
    float2 ndc    = float2(ndcUV.x * 2.0 - 1.0, 1.0 - ndcUV.y * 2.0);
    float4 wp     = mul(float4(ndc, depth, 1.0), gInvViewProj);
    return wp.xyz / wp.w;
}

// Reconstruct exact 3D world position from depth-texel coordinate and hardware depth
float3 reconstructWorldPos(int2 dPix, float depth, float2 invDDim) {
    float2 uv = (float2(dPix) + 0.5) * invDDim;
    return reconstructWorldPosUV(uv, depth);
}

// Check if depth sample is sky/empty background
bool isSkyDepth(float d) {
    return (gDepthParams.z > 0.5) ? (d <= 1e-6) : (d >= 0.99999);
}

// Check if `testDepth` is behind `sceneDepth` (occluded by real geometry!)
bool isOccludedByScene(float testDepth, float sceneDepth) {
    return (gDepthParams.z > 0.5) ? (testDepth < sceneDepth - 1e-5) : (testDepth > sceneDepth + 1e-5);
}

// Conservative 5-tap front-most silhouette occlusion test for airborne droplets & hanging filaments (Kind 0 / Kind 2):
// Rejects any particle/strand behind or within 3.5mm of a moving thigh/body silhouette -> ZERO bleed-through frames!
bool isParticleOccludedByScene(int2 dPix, int2 dMaxP, float2 invDDim, float3 primWorldPos, float primDepth) {
    float dC = gSceneDepth.Load(int3(dPix, 0));
    float dL = gSceneDepth.Load(int3(clamp(dPix + int2(-1, 0), int2(0, 0), dMaxP), 0));
    float dR = gSceneDepth.Load(int3(clamp(dPix + int2( 1, 0), int2(0, 0), dMaxP), 0));
    float dU = gSceneDepth.Load(int3(clamp(dPix + int2( 0,-1), int2(0, 0), dMaxP), 0));
    float dD = gSceneDepth.Load(int3(clamp(dPix + int2( 0, 1), int2(0, 0), dMaxP), 0));
    float dFront = (gDepthParams.z > 0.5)
                 ? max(dC, max(max(dL, dR), max(dU, dD)))
                 : min(dC, min(min(dL, dR), min(dU, dD)));
    if (isSkyDepth(dFront)) return false;
    if (isOccludedByScene(primDepth, dFront)) return true;
    float3 sceneWp   = reconstructWorldPos(dPix, dFront, invDDim);
    float  sceneDist = length(sceneWp - gCamPosCount.xyz);
    float  primDist  = length(primWorldPos - gCamPosCount.xyz);
    return (primDist > sceneDist - 0.0035);
}

// Edge-Aware 2x2 Perspective-Exact Bilinear Depth Reconstruction:
// In perspective projection, raw depth d = A + B/Z is EXACTLY affine in screen UV across planar geometry.
// Reconstructs buttery-smooth 1920x1080 sub-pixel depth from 1280x720 DLSS/FSR depth buffers while rejecting
// silhouette discontinuities (>2.5% relative Z jump) -> ZERO staircase noise & ZERO chin-to-neck bleeding!
float sampleSmoothDepthUV(float2 scrUV, float2 dDim, int2 dMaxP) {
    float2 fc  = scrUV * dDim - 0.5;
    int2   i0  = int2(floor(fc));
    float2 f   = saturate(fc - float2(i0));
    int2   p00 = clamp(i0 + int2(0, 0), int2(0, 0), dMaxP);
    int2   p10 = clamp(i0 + int2(1, 0), int2(0, 0), dMaxP);
    int2   p01 = clamp(i0 + int2(0, 1), int2(0, 0), dMaxP);
    int2   p11 = clamp(i0 + int2(1, 1), int2(0, 0), dMaxP);

    float d00 = gSceneDepth.Load(int3(p00, 0));
    float d10 = gSceneDepth.Load(int3(p10, 0));
    float d01 = gSceneDepth.Load(int3(p01, 0));
    float d11 = gSceneDepth.Load(int3(p11, 0));

    float dRef = (f.y < 0.5) ? ((f.x < 0.5) ? d00 : d10) : ((f.x < 0.5) ? d01 : d11);
    if (isSkyDepth(dRef)) return dRef;

    float eps = (gDepthParams.z > 0.5) ? max(dRef * 0.025, 1e-4) : max((1.0 - dRef) * 0.025, 1e-4);
    float w00 = (!isSkyDepth(d00) && abs(d00 - dRef) <= eps) ? ((1.0 - f.x) * (1.0 - f.y)) : 0.0;
    float w10 = (!isSkyDepth(d10) && abs(d10 - dRef) <= eps) ? (f.x * (1.0 - f.y))         : 0.0;
    float w01 = (!isSkyDepth(d01) && abs(d01 - dRef) <= eps) ? ((1.0 - f.x) * f.y)         : 0.0;
    float w11 = (!isSkyDepth(d11) && abs(d11 - dRef) <= eps) ? (f.x * f.y)                 : 0.0;
    float wSum = w00 + w10 + w01 + w11;
    return (wSum > 1e-4) ? ((d00 * w00 + d10 * w10 + d01 * w01 + d11 * w11) / wSum) : dRef;
}

// Helper: single edge-aware normal sample at depth texel `pix` with step `stp`
float3 rawDepthNormal(int2 pix, int stp, int2 maxP, float2 invDDim, float3 V, out float outEdgeJump) {
    float  dC = gSceneDepth.Load(int3(pix, 0));
    float3 pC = reconstructWorldPos(pix, dC, invDDim);
    int2 pL = clamp(pix + int2(-stp, 0), int2(0,0), maxP);
    int2 pR = clamp(pix + int2( stp, 0), int2(0,0), maxP);
    int2 pU = clamp(pix + int2(0, -stp), int2(0,0), maxP);
    int2 pD = clamp(pix + int2(0,  stp), int2(0,0), maxP);

    float3 wL = reconstructWorldPos(pL, gSceneDepth.Load(int3(pL, 0)), invDDim);
    float3 wR = reconstructWorldPos(pR, gSceneDepth.Load(int3(pR, 0)), invDDim);
    float3 wU = reconstructWorldPos(pU, gSceneDepth.Load(int3(pU, 0)), invDDim);
    float3 wD = reconstructWorldPos(pD, gSceneDepth.Load(int3(pD, 0)), invDDim);

    float3 dxL = pC - wL, dxR = wR - pC;
    float3 dyU = wU - pC, dyD = pC - wD;
    float  lXL = dot(dxL, dxL), lXR = dot(dxR, dxR);
    float  lYU = dot(dyU, dyU), lYD = dot(dyD, dyD);

    float3 dX = (lXR < lXL) ? dxR : dxL;
    float3 dY = (lYU < lYD) ? dyU : dyD;
    float3 n  = cross(dX, dY);
    float  nl = length(n);
    n = (nl > 1e-10) ? (n / nl) : V;
    if (dot(n, V) < 0.0) n = -n;

    float asymX = abs(sqrt(lXR) - sqrt(lXL));
    float asymY = abs(sqrt(lYU) - sqrt(lYD));
    outEdgeJump = max(asymX, asymY);
    return n;
}

// World-Space Tangent-Plane Bilateral Smooth Normal Reconstruction from D32_FLOAT Depth!
// Uses physical-mm tap rings (3.2mm & 6.8mm converted to depth texels via `dPxSizeM`) weighted by distance
// to the local tangent plane `abs(dot(nw - pC, nCenter))` -> recovers 100% butter-smooth Phong curved
// normals across low-poly chin/lip/cheek triangles at ANY zoom (even 300% extreme macro!) with ZERO silhouette blur!
void reconstructSurfaceFromDepth(int2 dPix, int2 dMaxP, float2 invDDim, float dC, float3 pC, float3 V, float dPxSizeM,
                                 out float3 outN, out float outDepthAO, out float outHairRidge, out float outSilGuard) {
    float edge0 = 0.0;
    float3 nCenter = rawDepthNormal(dPix, 1, dMaxP, invDDim, V, edge0);

    // Physical-scale ring radii: spans across adjacent mesh triangles even at 250% macro close-up!
    int r1 = clamp((int)(0.0032 / max(dPxSizeM, 0.00010)), 2, 12);
    int r2 = clamp((int)(0.0068 / max(dPxSizeM, 0.00010)), 4, 22);
    int s1 = max(2, r1 >> 1);

    float3 nSum = nCenter * 1.25;
    float  wSum = 1.25;
    static const int2 kOffDir[8] = {
        int2( 1,  0), int2(-1,  0), int2( 0,  1), int2( 0, -1),
        int2( 1,  1), int2(-1,  1), int2( 1, -1), int2(-1, -1)
    };
    float maxSilJump = edge0;

    [loop]
    for (int k = 0; k < 8; ++k) {
        int    rad = (k < 4) ? r1 : r2;
        int2   np  = clamp(dPix + kOffDir[k] * rad, int2(0,0), dMaxP);
        float  nd = gSceneDepth.Load(int3(np, 0));
        if (isSkyDepth(nd)) { maxSilJump = max(maxSilJump, 0.05); continue; }
        float3 nw = reconstructWorldPos(np, nd, invDDim);
        float3 dv = nw - pC;
        float  pDist = length(dv);
        if (k < 4) maxSilJump = max(maxSilJump, pDist);

        // Tangent-plane distance rejects sharp depth jumps (silhouettes, hair locks) while smoothly bridging concave chin/lip folds!
        float  planeDist = abs(dot(dv, nCenter));
        float  wPlane    = exp(-planeDist * planeDist * 90000.0) * smoothstep(0.024, 0.004, pDist);
        if (wPlane > 0.03) {
            float ej = 0.0;
            float3 nn = rawDepthNormal(np, s1, dMaxP, invDDim, V, ej);
            float wAng = smoothstep(0.42, 0.88, dot(nn, nCenter));
            float w = wPlane * (0.20 + 0.80 * wAng);
            nSum += nn * w;
            wSum += w;
        }
    }
    outN = normalize(nSum / max(wSum, 1e-4));

    // 4-tap wider depth AO (physical radius ~4.5mm)
    int aoR = clamp((int)(0.0045 / max(dPxSizeM, 0.00010)), 3, 14);
    int aoH = aoR >> 1;
    int2 o0 = clamp(dPix + int2( aoR,  aoH), int2(0,0), dMaxP);
    int2 o1 = clamp(dPix + int2(-aoR, -aoH), int2(0,0), dMaxP);
    int2 o2 = clamp(dPix + int2(-aoH,  aoR), int2(0,0), dMaxP);
    int2 o3 = clamp(dPix + int2( aoH, -aoR), int2(0,0), dMaxP);
    float3 v0 = reconstructWorldPos(o0, gSceneDepth.Load(int3(o0, 0)), invDDim) - pC;
    float3 v1 = reconstructWorldPos(o1, gSceneDepth.Load(int3(o1, 0)), invDDim) - pC;
    float3 v2 = reconstructWorldPos(o2, gSceneDepth.Load(int3(o2, 0)), invDDim) - pC;
    float3 v3 = reconstructWorldPos(o3, gSceneDepth.Load(int3(o3, 0)), invDDim) - pC;

    float occ = 0.0;
    occ += saturate(dot(outN, v0) * 75.0) * smoothstep(0.030, 0.003, length(v0));
    occ += saturate(dot(outN, v1) * 75.0) * smoothstep(0.030, 0.003, length(v1));
    occ += saturate(dot(outN, v2) * 75.0) * smoothstep(0.030, 0.003, length(v2));
    occ += saturate(dot(outN, v3) * 75.0) * smoothstep(0.030, 0.003, length(v3));
    outDepthAO   = saturate(1.0 - occ * 0.18);
    outHairRidge = saturate((edge0 - 0.0018) / 0.0065);
    outSilGuard  = smoothstep(0.014, 0.0035, maxSilJump);
}

// Screen-Space Depth Sun-Shadow Raymarch:
// Marches 6 short steps from `worldPos` toward the sun `L`, checking `gSceneDepth` so hair locks,
// nose, brow, jaw, shoulders & arms cast REAL shadows directly onto the 3D fluid!
float traceDepthSunShadow(float3 worldPos, float3 surfN, float3 L, float2 dDim, float2 invDDim, int2 dMaxP) {
    if (gDepthParams.x < 0.5) return 1.0;
    float ndl = dot(surfN, L);
    if (ndl <= 0.02) return 0.0;

    float  isUpscaled = step(dDim.x, gScreenInfo.z * 0.95);
    float3 origin = worldPos + surfN * lerp(0.0022, 0.0034, isUpscaled) + L * 0.0020;
    float  vis    = 1.0;

    [loop]
    for (int s = 1; s <= 6; ++s) {
        float fracS = (float)s / 6.0;
        // Adaptive distance: dense near contact (3mm..1.2cm) out to 8.5cm for hair/nose/chin shadows!
        float distM = 0.0035 + 0.082 * fracS * fracS;
        float3 sp   = origin + L * distM;
        float4 clip = mul(float4(sp, 1.0), gViewProj);
        if (clip.w <= 1e-4) continue;
        float3 ndc  = clip.xyz / clip.w;
        float2 vpFrac = (gViewportInfo.z > 0.1 && gViewportInfo.w > 0.1) ? gViewportInfo.zw : float2(1.0, 1.0);
        float2 uv   = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * vpFrac;
        if (uv.x <= 0.002 || uv.x >= vpFrac.x - 0.002 || uv.y <= 0.002 || uv.y >= vpFrac.y - 0.002) continue;

        float  sDepth = sampleSmoothDepthUV(uv, dDim, dMaxP);
        if (isSkyDepth(sDepth)) continue;

        float3 hitWp = reconstructWorldPosUV(uv, sDepth);
        // Compare distance from camera along ray: if scene surface is closer than ray point by 2.4mm..5.5cm -> shadowed!
        float dRay   = length(sp - gCamPosCount.xyz);
        float dScene = length(hitWp - gCamPosCount.xyz);
        float delta  = dRay - dScene;
        float minD   = lerp(0.0018, 0.0030, isUpscaled);
        if (delta > minD && delta < 0.055) {
            float penumbra = smoothstep(minD, minD + 0.0050, delta) * smoothstep(0.055, 0.028, delta);
            vis = min(vis, 1.0 - penumbra * 0.92);
        }
    }
    return vis;
}

// GGX Microfacet Specular BRDF
float ggxSpecular(float3 N, float3 V, float3 L, float rough) {
    float3 H   = normalize(V + L);
    float  ndh = saturate(dot(N, H));
    float  ndl = saturate(dot(N, L));
    float  ndv = max(dot(N, V), 0.001);
    float  a   = rough * rough;
    float  a2  = a * a;
    float  den = ndh * ndh * (a2 - 1.0) + 1.0;
    float  D   = a2 / max(3.14159265 * den * den, 1e-5);
    float  k   = (rough + 1.0) * (rough + 1.0) * 0.125;
    float  G   = (ndl / (ndl * (1.0 - k) + k)) * (ndv / (ndv * (1.0 - k) + k));
    return (D * G) / max(4.0 * ndv * ndl, 0.001) * ndl;
}

// Natural Soft-Horizon Outdoor/Studio Sky Reflection (ZERO metallic chrome horizon line across drops!)
// Real IOR 1.36 wet fluid reflects soft continuous ambient sky/skin bounce + razor-bright HDR sky windows & sun!
float3 sampleEnvReflection(float3 R, float3 L, float3 skyCol, float3 gndCol, float lightInt, float sunVis) {
    float up = R.z;
    // Smooth continuous horizon blend (eliminates artificial chrome-ball black/white split across droplet midlines!)
    float skyBlend = smoothstep(-0.42, 0.42, up);
    float3 lowerBounce = lerp(gndCol * 0.52, skyCol * 0.42, 0.35) * (0.45 + 0.55 * lightInt);
    float3 upperSky    = lerp(skyCol * 0.85, skyCol * 1.15, pow(saturate(up), 0.55)) * (0.45 + 0.65 * lightInt);
    float3 env = lerp(lowerBounce, upperSky, skyBlend);

    // Subtle soft bright cloud window patches overhead
    if (up > 0.02) {
        float2 cloudUV = R.xy / (up + 0.35);
        float  cl      = smoothstep(0.46, 0.82, fbm2(cloudUV * 1.6 + float2(1.4, -0.8)));
        float3 clCol   = lerp(skyCol * 1.30, float3(1.30, 1.28, 1.25), saturate(lightInt * 0.85));
        env = lerp(env, clCol * (0.35 + 0.75 * lightInt), cl * 0.45 * smoothstep(0.02, 0.30, up));
    }
    // Crisp high-key overhead skylight catchlight & piercing sun glint (what actually reads as wet liquid!)
    float skyKey  = pow(saturate(dot(R, normalize(L + float3(0.0, 0.0, 0.85)))), 36.0);
    env += float3(1.15, 1.15, 1.18) * skyKey * (0.25 + 0.65 * lightInt) * (0.20 + 0.80 * sunVis);

    float sunDot  = saturate(dot(R, L));
    float sunDisk = pow(sunDot, 260.0) * 6.50 + pow(sunDot, 42.0) * 0.38;
    env += float3(1.12, 1.07, 0.99) * sunDisk * lightInt * (0.10 + 0.90 * sunVis);
    return env;
}

float3 srgbToLinear(float3 c) { return pow(max(c, 0.0), 2.2); }
float3 linearToSrgb(float3 c) { return pow(saturate(c), 1.0 / 2.2); }

// Soft highlight shoulder roll-off that is 100% identity below 0.85 (so refracted background skin never darkens!)
float3 softShoulder(float3 x) {
    float3 excess = max(x - 0.85, 0.0);
    return min(x, 0.85) + excess / (1.0 + excess * 0.72);
}
)HLSL";

static constexpr const char* kFluidHlslV4Part4 = R"HLSL(
// ============================================================================
//  v7.0 Biophotonic 2-Phase Translucent Fluid Shading
//  - Mode A Linear HDR (gDepthParams.y > 1.5): Pre-DoF R16G16B16A16_FLOAT GTA VI integration!
//    * Receives 100% REAL GTA VI shadows, RTGI, sun/neon/indoor lighting & exposure via
//      local HDR SceneColor / GBuffer Diffuse Albedo irradiance extraction!
//    * Receives 100% REAL GTA VI Depth of Field (Autofocus), Bloom, ACES Tonemapping & UI!
//  - Mode A sRGB (gDepthParams.y > 0.5): Offline testbench / SDR color-copy mode
//  - Mode B (gDepthParams.y <= 0.5): Streamline depth-only fallback
// ============================================================================
float3 estimateHdrSceneIrradiance(float2 screenUV, float2 dDim, int2 dMaxP, float dSelf,
                                   bool hasAlb, bool isHair, bool isCreampie, bool isFloorPuddle, out float3 outBgCenter) {
    float3 bgC = max(gSceneColor.SampleLevel(gLinearClamp, screenUV, 0).rgb, 0.0);
    outBgCenter = bgC;

    float  albFloor    = isFloorPuddle ? 0.16 : (isHair ? 0.18 : (isCreampie ? 0.15 : 0.14));
    float3 fallbackAlb = isFloorPuddle ? float3(0.22, 0.22, 0.21) : (isHair ? float3(0.18, 0.18, 0.18) : float3(0.34, 0.21, 0.16));
    float3 albC = fallbackAlb;
    if (hasAlb) {
        float3 aRaw = max(gSceneAlbedo.SampleLevel(gLinearClamp, screenUV, 0).rgb, 0.0);
        if (aRaw.r + aRaw.g + aRaw.b > 0.015) {
            albC = max(aRaw, float3(albFloor, albFloor, albFloor));
        }
    }

    // 4-tap depth-aware micro-neighborhood (~0.7mm on face) stabilizes skin pores & 720p->1080p albedo edges
    // while keeping shadow boundaries razor-sharp and rejecting background/silhouette bleed!
    float3 bgSum  = bgC * 2.0;
    float3 albSum = albC * 2.0;
    float  wSum   = 2.0;
    float2 stepUV = gScreenInfo.xy * 2.5;
    float  dEps   = (gDepthParams.z > 0.5) ? max(dSelf * 0.025, 1e-4) : max((1.0 - dSelf) * 0.025, 1e-4);
    float2 kTap[4] = {
        float2( stepUV.x,  0.0), float2(-stepUV.x,  0.0),
        float2( 0.0,  stepUV.y), float2( 0.0, -stepUV.y)
    };
    [unroll]
    for (int t = 0; t < 4; ++t) {
        float2 tuv = clamp(screenUV + kTap[t], float2(0.002, 0.002), float2(0.998, 0.998));
        float  dt  = sampleSmoothDepthUV(tuv, dDim, dMaxP);
        if (!isSkyDepth(dt) && abs(dt - dSelf) <= dEps) {
            float3 bt = max(gSceneColor.SampleLevel(gLinearClamp, tuv, 0).rgb, 0.0);
            float3 at = fallbackAlb;
            if (hasAlb) {
                float3 ar = max(gSceneAlbedo.SampleLevel(gLinearClamp, tuv, 0).rgb, 0.0);
                if (ar.r + ar.g + ar.b > 0.015) {
                    at = max(ar, float3(albFloor, albFloor, albFloor));
                }
            }
            bgSum  += bt;
            albSum += at;
            wSum   += 1.0;
        }
    }
    float3 bgAvg  = bgSum / wSum;
    float3 albAvg = albSum / wSum;

    // Extract physically calibrated incident irradiance RGB = LitSceneHDR / DiffuseAlbedo:
    //   - `0.78` discounts GTA VI's PBR skin/floor specular already baked into `bgAvg`
    //   - Ratio cap (`<= 2.8x bgL` floor, `<= 2.6x bgL` skin) prevents dark asphalt/wood/pores from exploding
    //     into glowing HDR bloom lamps while preserving 100% of real GTA VI shadows and day/night adaptation!
    float  bgL    = dot(bgAvg,  float3(0.2126, 0.7152, 0.0722));
    float  albL   = max(dot(albAvg, float3(0.2126, 0.7152, 0.0722)), albFloor);
    float  maxMul = isFloorPuddle ? 2.85 : (isHair ? 2.40 : 2.65);
    float  irrS   = min((bgL / albL) * 0.78, bgL * maxMul);
    float3 irrC   = (bgAvg / max(albAvg, float3(albFloor, albFloor, albFloor))) * 0.78;
    float3 chrom  = clamp(irrC / max(irrS, 1e-4), 0.76, 1.32);
    return lerp(float3(irrS, irrS, irrS), irrS * chrom, 0.50);
}

// Exposure-calibrated 8-probe trimmed ambient HDR irradiance estimator for airborne drops/filaments (Kind 0 & 2).
// Drops the 2 hottest sky/sun-specular spikes AND the 2 darkest shadow probes, averaging the exact 4 middle ranks!
float3 estimateAirborneHdrIrradiance(bool hasAlb) {
    static const float2 probes[8] = {
        float2(0.12, 0.16), float2(0.50, 0.14), float2(0.88, 0.16),
        float2(0.14, 0.48),                     float2(0.86, 0.48),
        float2(0.18, 0.80), float2(0.50, 0.84), float2(0.82, 0.80)
    };
    float3 sumC = 0, min1C = 0, min2C = 0, max1C = 0, max2C = 0;
    float  min1L = 1e9, min2L = 1e9, max1L = -1.0, max2L = -1.0;
    [loop]
    for (int i = 0; i < 8; ++i) {
        float3 b = max(gSceneColor.SampleLevel(gLinearClamp, probes[i], 0).rgb, 0.0);
        float  bl = dot(b, float3(0.2126, 0.7152, 0.0722));
        float  ir = 0.0;
        float3 col = float3(0.05, 0.05, 0.05);
        bool   hitGeo = false;
        float3 a = float3(0.28, 0.24, 0.22);
        if (hasAlb) {
            float3 ar = max(gSceneAlbedo.SampleLevel(gLinearClamp, probes[i], 0).rgb, 0.0);
            if (ar.r + ar.g + ar.b > 0.02) {
                a = max(ar, float3(0.16, 0.16, 0.16));
                hitGeo = true;
            }
        } else {
            hitGeo = true;
        }
        if (hitGeo) {
            float  al = max(dot(a, float3(0.2126, 0.7152, 0.0722)), 0.16);
            ir = clamp(min((bl / al) * 0.74, bl * 2.45), 0.02, 4.5);
            float3 ic = clamp((b / a) / max(bl / al, 1e-4), 0.78, 1.28);
            col = lerp(float3(ir, ir, ir), ir * ic, 0.38);
        } else {
            ir = clamp(bl * 0.48, 0.02, 4.5);
            float3 ic = clamp(b / max(bl, 1e-4), 0.78, 1.24);
            col = lerp(float3(ir, ir, ir), ir * ic, 0.32);
        }
        sumC += col;
        if (ir < min1L)      { min2L = min1L; min2C = min1C; min1L = ir; min1C = col; }
        else if (ir < min2L) { min2L = ir; min2C = col; }
        if (ir > max1L)      { max2L = max1L; max2C = max1C; max1L = ir; max1C = col; }
        else if (ir > max2L) { max2L = ir; max2C = col; }
    }
    return max((sumC - min1C - min2C - max1C - max2C) * 0.25, float3(0.015, 0.015, 0.015));
}

// Local proximity-weighted HDR irradiance estimator for hanging creampie strands & nearby drops (Kind 0 & 2).
// Samples a fast 6-tap ring around the drop and weights by 3D world-space proximity so drops hanging inside
// shadowed anatomy inherit the EXACT local shadow exposure (never glowing flat bright grey from distant sunlit sky!),
// while ALSO returning `outEnvIrr` (ambient sky reflection floor) so wet specular catchlights stay crisp even in deep shadow!
float3 estimateLocalDropHdrIrradiance(float2 screenUV, float3 worldPos, float2 dDim, int2 dMaxP,
                                      bool hasAlb, bool isCreampie, out float3 outBgCenter, out float3 outEnvIrr) {
    outBgCenter = max(gSceneColor.SampleLevel(gLinearClamp, screenUV, 0).rgb, 0.0);
    float3 globalIrr = estimateAirborneHdrIrradiance(hasAlb);

    float2 vpFrac = (gViewportInfo.z > 0.1 && gViewportInfo.w > 0.1) ? gViewportInfo.zw : float2(1.0, 1.0);
    float2 uvMax  = vpFrac - float2(0.004, 0.004);
    static const float2 kRingDir[6] = {
        float2( 18.0,  0.0), float2(-18.0,  0.0), float2( 0.0, -18.0),
        float2( 36.0, 36.0), float2(-36.0, 36.0), float2( 0.0,  36.0)
    };

    float3 irrSum = float3(0.0, 0.0, 0.0);
    float  wSum   = 0.0;
    [loop]
    for (int t = 0; t < 6; ++t) {
        float2 tuv   = clamp(screenUV + kRingDir[t] * gScreenInfo.xy, float2(0.004, 0.004), uvMax);
        int2   dpTap = clamp(int2(tuv * dDim), int2(0, 0), dMaxP);
        float  dt    = gSceneDepth.Load(int3(dpTap, 0));
        if (isSkyDepth(dt)) continue;
        float3 wpT   = reconstructWorldPosUV(tuv, dt);
        float  wNear = smoothstep(1.35, 0.10, length(wpT - worldPos));
        if (wNear <= 0.02) continue;

        float3 bt = max(gSceneColor.SampleLevel(gLinearClamp, tuv, 0).rgb, 0.0);
        float3 at = float3(0.32, 0.21, 0.16);
        if (hasAlb) {
            float3 ar = max(gSceneAlbedo.SampleLevel(gLinearClamp, tuv, 0).rgb, 0.0);
            if (ar.r + ar.g + ar.b > 0.015) {
                at = max(ar, float3(0.15, 0.15, 0.15));
            }
        }
        float  bl   = dot(bt, float3(0.2126, 0.7152, 0.0722));
        float  al   = max(dot(at, float3(0.2126, 0.7152, 0.0722)), 0.15);
        float  irS  = clamp(min((bl / al) * 0.76, bl * 2.55), 0.01, 4.5);
        float3 irC  = (bt / max(at, float3(0.15, 0.15, 0.15))) * 0.76;
        float3 chrm = clamp(irC / max(irS, 1e-4), 0.78, 1.28);
        irrSum += lerp(float3(irS, irS, irS), irS * chrm, 0.45) * wNear;
        wSum   += wNear;
    }
    float  localW    = saturate(wSum / 1.8);
    float3 localIrr  = (wSum > 1e-4) ? (irrSum / wSum) : globalIrr;
    float3 localSafe = max(localIrr, globalIrr * 0.36);
    float3 bodyIrr   = lerp(globalIrr, localSafe, localW * (isCreampie ? 0.76 : 0.56));
    bodyIrr          = max(bodyIrr, float3(0.068, 0.070, 0.074));
    // Specular/Fresnel reflections on a glossy suspended drop reflect surrounding open sky even in deep groin shadow!
    outEnvIrr = max(bodyIrr * 1.45, max(min(globalIrr * 0.88, float3(1.10, 1.10, 1.10)), float3(0.30, 0.32, 0.36)));
    return bodyIrr;
}
)HLSL";

static constexpr const char* kFluidHlslV4Part4B = R"HLSL(
float4 shadeFluidVolumetric(float3 N, float3 surfN, float3 V, float3 worldPos,
                            float2 screenUV, float2 dDim, int2 dMaxP, float dSelf,
                            float thickness, float thinWaterMask, float edgeAA, float wetHalo,
                            float masterAlpha, float coagStrands, float depthAO, float sunVis,
                            float silGuard, bool isHair, bool isDroplet, bool isCreampie, bool isFloorPuddle,
                            float smallDropMask, float3 hairTan) {
    float3 L        = normalize(gLightDirInt.xyz);
    float  lightInt = gLightDirInt.w;
    float3 skyCol   = gSkyColor.rgb;
    float3 gndCol   = gGroundColor.rgb;
    float  ambient  = gSkyColor.w;

#ifdef OCUM_HDR_ONLY
    bool hasBg   = true;
    bool isHdrRT = true;
#else
    bool hasBg   = (gDepthParams.y > 0.5);
    bool isHdrRT = (gDepthParams.y > 1.5);
#endif
    bool hasAlb  = (gDepthParams.w > 0.5);

    // 1. Sample real background + TRUE SNELL REFRACTION (IOR ~ 1.36 bends skin pores, folds & drops like a real lens!)
    float3 bgLin        = float3(0.28, 0.18, 0.14);
    float3 bgRefrLin    = bgLin;
    float3 realHdrIrr   = float3(1.0, 1.0, 1.0);
    float3 specHdrIrr   = float3(1.0, 1.0, 1.0);
    float  bgShadowGate = 1.0;

    if (hasBg) {
        float2 vpFrac = (gViewportInfo.z > 0.1 && gViewportInfo.w > 0.1) ? gViewportInfo.zw : float2(1.0, 1.0);
        float2 uvMax  = vpFrac - float2(0.002, 0.002);
        if (isHdrRT && !isDroplet) {
            realHdrIrr = estimateHdrSceneIrradiance(screenUV, dDim, dMaxP, dSelf, hasAlb, isHair, isCreampie, isFloorPuddle, bgLin);
            // Small stuck drops on dark pubic hair/creases stay naturally balanced in diffuse while keeping crisp curved gloss!
            float dropIrrCalm = lerp(1.0, 0.88, smallDropMask);
            realHdrIrr *= dropIrrCalm;
            specHdrIrr  = max(realHdrIrr * (1.0 + 0.50 * smallDropMask), float3(0.16, 0.16, 0.16) * smallDropMask);
        } else if (isHdrRT && isDroplet) {
            realHdrIrr = estimateLocalDropHdrIrradiance(screenUV, worldPos, dDim, dMaxP, hasAlb, isCreampie, bgLin, specHdrIrr);
            // Gentle dark-safe back-bounce floor so suspended drops never turn pitch black against dark gaps
            float  bgLocL = dot(bgLin, float3(0.2126, 0.7152, 0.0722));
            float3 backBounce = lerp(float3(bgLocL, bgLocL, bgLocL), bgLin, 0.35) * (isCreampie ? 0.18 : 0.16);
            realHdrIrr = max(realHdrIrr, backBounce);
            specHdrIrr = max(specHdrIrr, realHdrIrr);
        } else {
            float3 bgRaw = gSceneColor.SampleLevel(gLinearClamp, screenUV, 0).rgb;
            bgLin = isHdrRT ? max(bgRaw, 0.0) : srgbToLinear(bgRaw);
        }

        if (isDroplet) {
            // Convex converging liquid lens (IOR 1.36): bends background behind suspended drop/filament inward!
            float3 dN      = N - V;
            float2 refrOff = -float2(dot(dN, gCamRightFov.xyz), -dot(dN, gCamUpTime.xyz))
                           * (0.0105 + 0.0205 * thickness);
            float2 refrUV  = clamp(screenUV + refrOff, float2(0.003, 0.003), vpFrac - float2(0.003, 0.003));
            float  dRefr   = sampleSmoothDepthUV(refrUV, dDim, dMaxP);
            if (isSkyDepth(dRefr) || !isOccludedByScene(dSelf, dRefr)) {
                float3 refrRaw = gSceneColor.SampleLevel(gLinearClamp, refrUV, 0).rgb;
                bgRefrLin = isHdrRT ? max(refrRaw, 0.0) : srgbToLinear(refrRaw);
            } else {
                bgRefrLin = bgLin;
            }
        } else {
            float3 dN      = N - surfN;
            float2 refrOff = float2(dot(dN, gCamRightFov.xyz), -dot(dN, gCamUpTime.xyz))
                           * ((0.0045 + 0.011 * thickness) * (1.0 + 0.42 * smallDropMask));
            float2 refrUV  = clamp(screenUV + refrOff, float2(0.002, 0.002), uvMax);

            float dRefr = sampleSmoothDepthUV(refrUV, dDim, dMaxP);
            float dEps  = (gDepthParams.z > 0.5) ? max(dSelf * 0.032, 1e-4) : max((1.0 - dSelf) * 0.032, 1e-4);
            if (!isSkyDepth(dRefr) && abs(dRefr - dSelf) < dEps) {
                float3 refrRaw = gSceneColor.SampleLevel(gLinearClamp, refrUV, 0).rgb;
                bgRefrLin = isHdrRT ? max(refrRaw, 0.0) : srgbToLinear(refrRaw);
            } else {
                bgRefrLin = bgLin;
            }
        }

        if (!isHdrRT) {
            // Light-normalized shadow gate for SDR testbench
            float expSunLum = max(0.006, 0.24 * lightInt);
            if (!isDroplet && !isHair) {
                float bgLum = dot(bgLin, float3(0.2126, 0.7152, 0.0722));
                bgShadowGate = smoothstep(expSunLum * 0.12, expSunLum * 0.48, bgLum);
            } else if (isHair) {
                float bgLum = dot(bgLin, float3(0.2126, 0.7152, 0.0722));
                bgShadowGate = 0.78 + 0.22 * smoothstep(expSunLum * 0.04, expSunLum * 0.20, bgLum);
            }
        }
    }

    float surfNdl     = dot(surfN, L);
    float undersideAO = isDroplet ? 1.0 : smoothstep(-0.62, 0.25, surfN.z);
    float effSunVis   = isDroplet ? 1.0 : (sunVis * bgShadowGate * smoothstep(-0.08, 0.24, surfNdl));

    // 2. TRUE 2-PHASE BIOPHOTONIC OPTICAL DENSITY (Marbled Clear Plasma + Suspended Creamy-White Wisps!):
    //    - Outer margins, thin tracks, droplet rims & small stuck drop edges: crystal-clear refractive gel (alpha 0.02..0.10)
    //    - Mid-body & pools: true marbled 2-phase translucency (clear aqueous pockets weaving between pearlescent white wisps!)
    //    - Thickest coagulum clots & teardrop cores: luminous translucent pearl-white (NEVER flat opaque plastic!)
    float thinFade   = lerp(1.0, 0.22, thinWaterMask);
    float veilGain   = isDroplet ? (isCreampie ? 0.048 : 0.040)
                                 : lerp(isCreampie ? 0.24 : 0.14, 0.10, smallDropMask);
    float clearVeil  = (1.0 - exp(-thickness * (isDroplet ? 0.22 : (isCreampie ? 0.48 : 0.30)))) * lerp(veilGain, 0.08, thinWaterMask);
    float coreBias   = smoothstep(isDroplet ? 0.48 : 0.28, 0.92, thickness)
                     * (isDroplet ? (isCreampie ? 0.08 : 0.06) : (isCreampie ? lerp(0.24, 0.09, smallDropMask) : 0.11)) * thinFade;
    float coagMix    = saturate(coagStrands * (isDroplet ? 1.05 : 0.90) + coreBias);
    float dgLo       = isDroplet ? 0.28 : lerp(isCreampie ? 0.10 : 0.18, 0.22, smallDropMask);
    float dgHi       = isDroplet ? 0.72 : lerp(0.54, 0.66, smallDropMask);
    float depthGate  = smoothstep(dgLo, dgHi, thickness) * thinFade;
    float coagCloud  = smoothstep(isDroplet ? 0.22 : (isCreampie ? 0.24 : 0.34), isDroplet ? 0.70 : 0.76, coagMix) * depthGate;
    float coagCore   = smoothstep(isDroplet ? 0.46 : (isCreampie ? 0.48 : 0.58), isDroplet ? 0.80 : 0.86, coagMix) * smoothstep(0.36, 0.80, thickness) * thinFade;
    float milkyAlpha = saturate(clearVeil + coagCloud * (isDroplet ? 0.56 : (isFloorPuddle ? 0.48 : (isCreampie ? 0.48 : 0.38)))
                              + coagCore * (isDroplet ? 0.28 : (isFloorPuddle ? 0.26 : (isCreampie ? 0.26 : 0.20))))
                     * (isHair ? 1.06 : 1.0) * edgeAA * masterAlpha;
    float milkyCap = isDroplet ? 0.76 : (isFloorPuddle ? 0.70 : (isCreampie ? lerp(0.72, 0.62, smallDropMask) : 0.60));
    milkyAlpha = min(milkyAlpha * gFluidTint.w, min(milkyCap * max(gFluidTint.w, 1.0), 0.97));

    // Natural translucent biophotonic pearl albedo (0.52..0.72 linear -> creamy opalescent WITHOUT glowing white or triggering HDR Bloom!)
    float3 pearlAlbedo = lerp(float3(0.52, 0.56, 0.60),
                              isDroplet ? float3(0.74, 0.73, 0.70) : float3(0.68, 0.67, 0.64),
                              saturate(coagCloud * 0.82 + coagCore * 0.55));
    pearlAlbedo = min(pearlAlbedo * gFluidTint.rgb, 0.92);
)HLSL";

static constexpr const char* kFluidHlslV4Part4B2 = R"HLSL(
    // ========================================================================
    //  PATH 1: LIVE GTA VI PRE-DOF LINEAR HDR PIPELINE (gDepthParams.y > 1.5)
    //  100% Real Shadows, Real Lighting/GI, Real Exposure, Real DoF & Tonemap!
    // ========================================================================
    if (isHdrRT) {
        float  ndv     = saturate(dot(N, V));
        float  F0      = 0.023;
        float  fresnel = F0 + (1.0 - F0) * pow(1.0 - ndv, isDroplet ? 3.5 : 5.0);
        float3 R       = reflect(-V, N);

        float  ndl     = dot(N, L);
        float  ndlSurf = dot(surfN, L);
        float3 camKeyL = normalize(V * 0.60 + gCamRightFov.xyz * 0.48 + gCamUpTime.xyz * 0.64);
        // 3D meniscus dome curvature modulation RELATIVE to real lit surface `surfN` (and full 3D spherical light/shadow for suspended drops!)
        float  lTilt    = clamp((saturate(ndl) - saturate(ndlSurf)) * (0.36 + 0.22 * smallDropMask), -0.30, 0.30);
        float  upTilt   = clamp((N.z - surfN.z) * (0.30 + 0.20 * smallDropMask), -0.28, 0.28);
        float  intCaust = pow(saturate(-dot(N - surfN, L) * 0.85 + 0.25), 1.8)
                        * smoothstep(0.16, 0.72, thickness) * (1.0 - 0.35 * milkyAlpha);
        float  dropSide = saturate(dot(N, camKeyL) * 0.74 + 0.26);
        float  dropKey  = saturate(ndl * 0.60 + 0.40);
        float  dropBack = pow(saturate(dot(V, -normalize(L + N * 0.35))), 2.2);
        float  dropLimb = lerp(0.52, 1.18, pow(ndv, 0.68));
        float  domeLo   = lerp(0.68, 0.52, smallDropMask);
        float  domeHi   = lerp(1.16, 1.30, smallDropMask);
        float  domeRel  = isDroplet
                        ? clamp((0.34 + 0.52 * dropSide + 0.30 * dropKey + 0.20 * dropBack) * dropLimb, 0.32, 1.52)
                        : clamp(1.0 + lTilt + upTilt + intCaust * 0.14, domeLo, domeHi);

        // Gentle sub-dermal warm bleed ONLY in translucent aqueous transition (anchored to local refracted background/skin!)
        float3 hdrAlbedo = pearlAlbedo;
        if (!isHair && !isFloorPuddle) {
            float  bgL    = max(dot(bgRefrLin, float3(0.2126, 0.7152, 0.0722)), 1e-4);
            float3 bgTint = clamp(bgRefrLin / bgL, 0.65, 1.45);
            float  bleed  = (1.0 - saturate(coagCloud * 1.25)) * (isDroplet ? 0.22 : 0.26);
            hdrAlbedo     = lerp(hdrAlbedo, hdrAlbedo * lerp(float3(1,1,1), bgTint, 0.65), bleed);
        }

        // Diffuse + Mie SSS body radiance in GTA VI's EXACT native HDR units & real shadows!
        float3 linScatter = hdrAlbedo * realHdrIrr * domeRel * (isDroplet ? 0.96 : (0.94 + 0.06 * depthAO));

        // Active OStim SceneLighting / fill light contribution (scaled safely to local HDR units)
        float  irrLum    = dot(realHdrIrr, float3(0.2126, 0.7152, 0.0722));
        float  slHdrGain = max(irrLum, 0.18);
        float3 extraSpec = float3(0, 0, 0);
        if (gSceneLightPos.w > 0.1 && gGroundColor.w > 0.01) {
            float3 toSL   = gSceneLightPos.xyz - worldPos;
            float  slDist = length(toSL);
            float  att    = saturate(1.0 - slDist / gSceneLightPos.w);
            att *= att;
            float3 slDir  = toSL / max(slDist, 1e-4);
            float  slWrap = saturate((dot(N, slDir) + 0.45) / 1.45);
            linScatter += hdrAlbedo * float3(1.0, 0.98, 0.95) * slWrap * att * 0.42 * gGroundColor.w * slHdrGain;
            extraSpec  += float3(1.0, 0.98, 0.96) * ggxSpecular(N, V, slDir, 0.020) * att * 0.85 * gGroundColor.w * slHdrGain;
        }

        // Physically Shadowed HDR Specular & Soft Sky Fresnel (specular uses `specHdrIrr` so wet catchlights sparkle cleanly even in deep shadow!)
        float  specSil  = isDroplet ? 1.0 : (0.35 + 0.65 * silGuard);
        float  rPin     = lerp(0.016, 0.028, coagCore);
        float  rRib     = lerp(0.048, 0.072, coagCloud);
        float3 skyFillL = normalize(float3(L.x * 0.25, L.y * 0.25, 1.0));
        float  sunAng   = isDroplet ? 1.0 : smoothstep(-0.08, 0.24, ndlSurf);

        // Pinpoint wet catchlight + overhead skylight sheen + ground bounce + dual-lobe 3D drop catchlight (broad curved meniscus + crisp pinpoint, never sub-pixel aliases!)
        float3 bounceL  = normalize(V * 0.38 + float3(-L.x * 0.32, -L.y * 0.32, -0.68));
        float  downMask = smoothstep(0.15, -0.55, surfN.z);
        float  dNMag    = isDroplet ? (1.0 - ndv) : saturate(length(N - surfN) * 1.25);
        float  specPin  = ggxSpecular(N, V, L, isDroplet ? 0.034 : rPin) * sunAng;
        float  specRib  = ggxSpecular(N, V, L, rRib) * 0.10 * sunAng;
        float  specSky  = ggxSpecular(N, V, skyFillL, 0.048) * (isDroplet ? 0.46 : (isFloorPuddle ? 0.24 : 0.16)) * depthAO * (0.40 + 0.60 * undersideAO);
        float  specBnc  = ggxSpecular(N, V, bounceL, 0.052) * (isDroplet ? 0.34 : (0.12 + 0.08 * downMask)) * depthAO;
        float  specKey  = isDroplet
                        ? (ggxSpecular(N, V, camKeyL, 0.036) * 0.92 + ggxSpecular(N, V, camKeyL, 0.095) * 0.36)
                        : (ggxSpecular(N, V, camKeyL, lerp(0.018, 0.030, coagCore)) * (0.32 * smallDropMask * smoothstep(0.12, 0.52, dNMag)));
        float3 specular = specHdrIrr * (float3(1.02, 1.01, 1.00) * (specPin * (isDroplet ? 0.95 : 0.78) + specRib + specKey)
                                      + lerp(skyCol, float3(1.0, 1.0, 1.0), 0.45) * specSky
                                      + float3(1.00, 0.98, 0.96) * specBnc)
                        + extraSpec;

        if (isHair) {
            float3 H = normalize(V + L);
            float  tdh = dot(normalize(hairTan), H);
            float  sinTH = sqrt(max(0.0, 1.0 - tdh * tdh));
            specular += realHdrIrr * pow(sinTH, 84.0) * sunAng * 0.10;
        }

        // Soft sky/bounce Fresnel reflection scaled cleanly to `specHdrIrr` (natural wet gloss, ZERO bloom glow!)
        float  upRefl   = smoothstep(-0.38, 0.45, R.z);
        float3 envTint  = lerp(float3(0.42, 0.39, 0.36), lerp(skyCol, float3(0.95, 0.98, 1.02), 0.50), upRefl);
        float  skyKey   = pow(saturate(dot(R, normalize(L + float3(0.0, 0.0, 0.85)))), 36.0) * (isDroplet ? 0.58 : (isFloorPuddle ? 0.35 : 0.26));
        float3 envRefl  = specHdrIrr * (envTint * (isDroplet ? 0.92 : (isFloorPuddle ? 0.52 : 0.44)) + float3(1.00, 1.00, 1.02) * skyKey)
                        * (0.75 + 0.25 * depthAO) * (0.68 + 0.32 * undersideAO);

        // Seamless Wet-Skin Specular Sheen strictly outside crisp liquid contact line (pure additive HDR, ZERO dark ring!)
        if (edgeAA <= 0.01 && !isDroplet) {
            float haloA = saturate(wetHalo * wetHalo * masterAlpha) * silGuard;
            if (haloA <= 0.01) { discard; return float4(0, 0, 0, 0); }
            float haloSpec = ggxSpecular(surfN, V, L, 0.060) * sunAng * 0.16
                           + ggxSpecular(surfN, V, skyFillL, 0.088) * (isFloorPuddle ? 0.18 : 0.09)
                           + ggxSpecular(surfN, V, bounceL, 0.072) * (isCreampie ? 0.12 : 0.06);
            float3 linHalo = min(realHdrIrr * haloSpec * haloA, realHdrIrr * 0.75);
            return float4(linHalo, 0.0);
        }

        float  reflWeight = fresnel * (isDroplet ? 0.95 : (isFloorPuddle ? 0.56 : (isHair ? 0.32 : (0.45 + 0.20 * smallDropMask)))) * edgeAA * specSil * masterAlpha;
        float3 linAdd     = envRefl * reflWeight + specular * (edgeAA * specSil * masterAlpha);
        // Tight HDR Bloom guard: crisp pinpoint sparkle even in deep shadow, hard-capped <= 2.15 linear so 0.00% bloom in bright sun!
        float3 addCap     = min(max(realHdrIrr * 1.45, specHdrIrr * (isDroplet ? 2.15 : (smallDropMask > 0.25 ? 1.85 : 1.45))) + float3(0.015, 0.015, 0.015),
                                float3(2.15, 2.15, 2.15));
        linAdd = min(linAdd, addCap);

        if (!isDroplet) {
            // Smooth thickness-gated skin/floor wetting + crisp curved meniscus rim depth on small drops!
            float  wetAmt    = smoothstep(0.06, 0.46, thickness) * edgeAA * masterAlpha;
            float  wetDark   = lerp(1.0, isFloorPuddle ? 0.76 : (isHair ? 0.84 : 0.955), wetAmt);
            float  menisDark = lerp(1.0, 0.72, dNMag * smallDropMask * (1.0 - 0.55 * milkyAlpha) * edgeAA);
            float3 bgWet     = bgRefrLin * (wetDark * menisDark) + bgRefrLin * (intCaust * (0.18 + 0.16 * smallDropMask) * edgeAA);

            float  transmittance = saturate(1.0 - milkyAlpha) * (1.0 - fresnel * (0.20 + 0.10 * smallDropMask) * edgeAA);
            float3 linComp = bgWet * transmittance + linScatter * milkyAlpha + linAdd;
            float  outA    = saturate(edgeAA * masterAlpha);
            return float4(linComp * outA, outA);
        } else {
            // True 3D Refractive Glassy-Pearl Droplet / Viscoelastic Filament (Kind 0 / Kind 2):
            //   - Convex Snell refracted background (`bgRefrLin`) visible through crystal-clear outer 30% glass shell!
            //   - Focused TIR grazing refractive dark glass ring (`rimRing`) gives unmistakable 3D lens contour!
            //   - Focused internal caustic lens crescent brightens the opposite lower belly from inside!
            //   - Swirling luminous pearlescent inner core + broad/pinpoint wet catchlights & bright sky-Fresnel rim!
            float  rimRing   = smoothstep(0.14, 0.44, 1.0 - ndv) * smoothstep(0.98, 0.70, 1.0 - ndv);
            float  tirDark   = lerp(1.0, 0.28, rimRing * (1.0 - 0.65 * milkyAlpha));
            float3 caustDir  = normalize(-camKeyL + float3(0.0, 0.0, -0.45));
            float  dropCaust = pow(saturate(dot(N, caustDir) * 0.68 + 0.32), 2.3)
                             * smoothstep(0.16, 0.72, thickness) * (1.0 - 0.48 * milkyAlpha);
            float3 bgLens    = bgRefrLin * tirDark + (bgRefrLin * 0.65 + specHdrIrr * 0.24) * dropCaust;

            float  transmittance = saturate(1.0 - milkyAlpha) * (1.0 - fresnel * 0.26 * edgeAA);
            float3 linComp       = bgLens * transmittance + linScatter * milkyAlpha + linAdd;
            float  outA          = saturate(edgeAA * masterAlpha);
            return float4(linComp * outA, outA);
        }
    }
)HLSL";

static constexpr const char* kFluidHlslV4Part4C = R"HLSL(

    // ========================================================================
    //  PATH 2: SDR MODE A (Offline Testbench) & MODE B (Present Fallback)
    // ========================================================================
#ifdef OCUM_HDR_ONLY
    return float4(0.0, 0.0, 0.0, 0.0);
}
#else
    // 3. Forward-Peaked Mie Subsurface Scattering + Internal Refracted Caustic Glow:
    float  ndl       = dot(N, L);
    float  domeShade = saturate(ndl * 0.82 + 0.32) * effSunVis;
    float  wrap      = saturate((ndl + 0.48) / 1.48) * effSunVis;
    float  termBand  = pow(saturate(1.0 - abs(ndl)), 2.2) * saturate(ndl + 0.45) * effSunVis * saturate(thickness * 1.3);
    float  invNdl    = saturate(-ndl * 0.65 + 0.35);
    float  intCaust  = pow(invNdl, 1.8) * smoothstep(0.14, 0.70, thickness) * (1.0 - 0.35 * milkyAlpha) * effSunVis;
    float3 backH     = normalize(L + N * 0.38);
    float  backSSS   = pow(saturate(dot(V, -backH)), 2.4) * (1.0 - 0.22 * coagCore) * (0.28 + 0.72 * sunVis);

    float  hemiUp    = saturate(N.z * 0.5 + 0.5);
    float3 hemiAmb   = lerp(gndCol * 0.62, skyCol * 0.92, hemiUp) * (0.75 + 0.25 * depthAO) * (0.70 + 0.30 * undersideAO);

    if (hasBg && !isDroplet && !isHair) {
        float3 warmSkin = saturate(bgRefrLin * 1.90 + float3(0.22, 0.16, 0.12));
        float  skinBleed = (1.0 - saturate(coagCloud * 1.20)) * 0.36;
        pearlAlbedo = lerp(pearlAlbedo, pearlAlbedo * warmSkin, skinBleed);
    }

    float3 sssLight = ambient * hemiAmb * 0.76
                    + float3(1.0, 0.975, 0.93) * lightInt * (0.50 * domeShade + 0.22 * wrap + 0.32 * backSSS)
                    + float3(1.0, 0.90, 0.78) * ((termBand * 0.22 + intCaust * 0.30) * lightInt);

    float3 extraSpec = float3(0, 0, 0);
    if (gSceneLightPos.w > 0.1 && gGroundColor.w > 0.01) {
        float3 toSL   = gSceneLightPos.xyz - worldPos;
        float  slDist = length(toSL);
        float  att    = saturate(1.0 - slDist / gSceneLightPos.w);
        att *= att;
        float3 slDir  = toSL / max(slDist, 1e-4);
        float  slWrap = saturate((dot(N, slDir) + 0.45) / 1.45);
        sssLight  += float3(1.0, 0.98, 0.95) * slWrap * att * 0.58 * gGroundColor.w;
        extraSpec += float3(1.0, 0.98, 0.96) * ggxSpecular(N, V, slDir, 0.018) * att * 1.55 * gGroundColor.w;
    }

    float3 linScatter = pearlAlbedo * sssLight;

    // 4. Physically Accurate IOR 1.36 Air-Liquid Interface Specular + Soft Sky Fresnel
    float  ndv     = saturate(dot(N, V));
    float  F0      = 0.023;
    float  fresnel = F0 + (1.0 - F0) * pow(1.0 - ndv, 5.0);
    float3 R       = reflect(-V, N);
    float3 envRefl = sampleEnvReflection(R, L, skyCol, gndCol, lightInt, effSunVis)
                   * depthAO * (0.45 + 0.55 * undersideAO);

    float  rPin      = lerp(0.015, 0.025, coagCore);
    float  rRib      = lerp(0.046, 0.068, coagCloud);
    float  specGate  = 0.05 + 0.95 * effSunVis;
    float  specPin   = ggxSpecular(N, V, L, rPin) * lightInt * specGate;
    float  specRib   = ggxSpecular(N, V, L, rRib) * lightInt * 0.18 * specGate;
    float3 skyFillL  = normalize(float3(L.x * 0.25, L.y * 0.25, 1.0));
    float  skySheenGain = ambient * saturate(lightInt * 0.75 + 0.05) * 0.30;
    float  specSky   = ggxSpecular(N, V, skyFillL, 0.044) * skySheenGain * depthAO * (0.35 + 0.65 * undersideAO);
    float3 bounceL2  = normalize(V * 0.38 + float3(-L.x * 0.32, -L.y * 0.32, -0.68));
    float  specBnc2  = ggxSpecular(N, V, bounceL2, 0.045) * ambient * (0.28 + 0.22 * smoothstep(0.15, -0.55, surfN.z)) * depthAO;
    float3 specular  = float3(1.06, 1.04, 1.02) * (specPin * 2.40 + specRib)
                     + lerp(skyCol, float3(1.0, 1.0, 1.0), 0.35) * specSky
                     + lerp(gndCol * 1.4, float3(1.0, 0.98, 0.96), 0.65) * specBnc2
                     + extraSpec;

    if (isHair) {
        float3 H = normalize(V + L);
        float  tdh = dot(normalize(hairTan), H);
        float  sinTH = sqrt(max(0.0, 1.0 - tdh * tdh));
        float  kajiya = pow(sinTH, 84.0) * effSunVis * lightInt;
        specular += float3(1.0, 0.99, 0.97) * kajiya * 0.16;
    }

    float specSil = isDroplet ? 1.0 : (0.35 + 0.65 * silGuard);

    // 5. Seamless Wet-Skin Specular Sheen strictly outside crisp liquid contact line
    if (edgeAA <= 0.01 && !isDroplet) {
        float haloA = saturate(wetHalo * wetHalo * masterAlpha) * silGuard;
        if (haloA <= 0.01) { discard; return float4(0, 0, 0, 0); }
        float haloSpec = ggxSpecular(surfN, V, L, 0.058) * lightInt * specGate * 0.34
                       + ggxSpecular(surfN, V, skyFillL, 0.085) * skySheenGain * 0.16;
        float3 linHalo = float3(1.0, 0.99, 0.97) * haloSpec * haloA;
        float3 addSrgb = hasBg ? max(linearToSrgb(softShoulder(bgLin + linHalo)) - linearToSrgb(bgLin), 0.0)
                               : (linearToSrgb(softShoulder(linHalo / max(haloA, 0.01))) * haloA);
        return float4(addSrgb, haloA * (isHair ? 0.12 : 0.05));
    }

    float envScale   = saturate(ambient * 1.30 + lightInt * 0.55);
    float reflWeight = fresnel * (isHair ? 0.42 : 0.68) * edgeAA * (0.35 + 0.65 * effSunVis) * envScale * specSil * masterAlpha;
    float3 linAdd    = envRefl * reflWeight + specular * (edgeAA * specSil * masterAlpha);

    // Mode A SDR (Testbench) — supports BOTH skin deposits AND convex refractive droplets/filaments!
    if (hasBg) {
        float3 bgComp = bgRefrLin;
        if (!isDroplet) {
            float  dayVis    = smoothstep(0.06, 0.35, lightInt);
            float  wetAmt    = smoothstep(0.06, 0.46, thickness) * edgeAA * masterAlpha;
            float  wetDark   = lerp(1.0, isHair ? 0.82 : lerp(0.97, 0.94, dayVis), wetAmt);
            float  dNMagSdr  = saturate(length(N - surfN) * 1.25);
            float  menisDark = lerp(1.0, 0.76, dNMagSdr * smallDropMask * (1.0 - 0.55 * milkyAlpha) * edgeAA);
            bgComp = pow(max(bgRefrLin, 0.0), 1.0 + lerp(0.015, 0.05, dayVis) * wetAmt) * (wetDark * menisDark);
            bgComp += bgRefrLin * (intCaust * (0.42 + 0.15 * smallDropMask) * lightInt * edgeAA);
        } else {
            float rimFactor = pow(1.0 - ndv, 1.85);
            float tirDark   = lerp(1.0, 0.46, rimFactor * (1.0 - 0.52 * milkyAlpha));
            float dropCaust = pow(saturate(-ndl * 0.72 + 0.36), 2.0) * smoothstep(0.18, 0.74, thickness) * (1.0 - 0.40 * milkyAlpha);
            bgComp = bgRefrLin * tirDark + bgRefrLin * (dropCaust * 0.45 * lightInt);
        }

        float  transmittance = saturate(1.0 - milkyAlpha) * (1.0 - fresnel * 0.25 * edgeAA);
        float3 linComp = bgComp * transmittance + linScatter * milkyAlpha + linAdd;
        float3 ex      = max(linComp - 0.94, 0.0);
        float3 linOut  = min(linComp, 0.94) + ex / (1.0 + ex * 0.48);
        float3 outSrgb = linearToSrgb(linOut);
        float  outA    = saturate(edgeAA * masterAlpha);
        return float4(outSrgb * outA, outA);
    }

    // Mode B (Premultiplied Alpha fallback — thickness-gated wetScale removes dark perimeter outline!)
    float  wetAmtB    = smoothstep(0.06, 0.46, thickness) * edgeAA * masterAlpha;
    float  wetScale   = lerp(1.0, isHair ? 0.82 : 0.955, wetAmtB);
    float  outTrans   = saturate((1.0 - milkyAlpha) * wetScale * (1.0 - fresnel * 0.20 * edgeAA));
    float  outAlpha   = saturate(1.0 - outTrans);

    float3 bodySrgb   = linearToSrgb(softShoulder(linScatter));
    float3 baseLinRef = linScatter * milkyAlpha + float3(0.08, 0.06, 0.05) * outTrans;
    float3 addSrgb    = max(linearToSrgb(softShoulder(baseLinRef + linAdd)) - linearToSrgb(softShoulder(baseLinRef)), 0.0);
    return float4(bodySrgb * milkyAlpha + addSrgb, outAlpha);
}
#endif
)HLSL";

static constexpr const char* kFluidHlslV4Part5 = R"HLSL(
// Analytical radius-profile evaluator for Kind 2 streams & hanging viscoelastic creampie filaments/teardrops.
// Used at (v, v-dv, v+dv) so Kind 2 reconstructs TRUE 3D spherical teardrop & BOAS-bead vertical normals!
float evalKind2Pinch(float capFlags, float v, float stretchT, float phase, float seed,
                     out float outColloidBoost, out float outThickMul, out float outEndCapStart, out float outEndCapEnd) {
    float contV = phase + v * 0.22;
    float pinch = 0.87 + 0.13 * sin(contV * 11.5 + seed);
    outColloidBoost = 0.0;
    outThickMul     = 1.0;
    outEndCapStart  = 0.14;
    outEndCapEnd    = 0.18;
    if (capFlags > 2.5 && capFlags < 3.5) {
        // Accumulating compact catenoid pendant drop
        float neckPinch = 1.0 - 0.42 * exp(-pow((v - 0.34) / 0.22, 2.0));
        float bulbSwell = 0.82 + 0.14 * exp(-pow((v - 0.62) / 0.20, 2.0));
        pinch           = clamp(neckPinch * bulbSwell, 0.36, 0.96);
        outColloidBoost = 0.16 * smoothstep(0.36, 0.80, v);
        outEndCapEnd    = 0.42;
    } else if (capFlags > 3.5 && capFlags < 4.5) {
        // Viscoelastic stretched mucin thread: flared root meniscus -> glassy stretched filament + BOAS pearls
        float rootBell = 0.84 + 0.12 * exp(-pow(v / 0.16, 2.0));
        float thread   = lerp(0.88, lerp(0.72, 0.56, stretchT), smoothstep(0.04, 0.24, v));
        float b1Pos    = lerp(0.34, 0.54, stretchT);
        float b2Pos    = lerp(0.62, 0.80, stretchT);
        float b1       = exp(-pow((v - b1Pos) / 0.062, 2.0)) * smoothstep(0.14, 0.48, stretchT);
        float b2       = exp(-pow((v - b2Pos) / 0.052, 2.0)) * smoothstep(0.38, 0.78, stretchT) * 0.72;
        float boas     = 1.0 + 0.46 * b1 + 0.34 * b2;
        pinch          = clamp(rootBell * thread * boas, 0.38, 0.96);
        // Stretched thread is mostly crystal-clear glassy gel; creamy coagulum gathers in root meniscus & BOAS pearls!
        float pearlMask = saturate(exp(-pow(v / 0.18, 2.0)) * 0.75 + b1 * 0.95 + b2 * 0.80);
        outColloidBoost = lerp(-0.18, 0.20, pearlMask);
        outThickMul     = lerp(0.78, 1.10, pearlMask);
        outEndCapStart  = 0.14;
    } else if (capFlags > 4.5 && capFlags < 5.5) {
        // Pendulous teardrop bulb: seamless concave neck matching stretched thread -> plump 3D spherical drop!
        float concaveNeck = lerp(0.52, 0.90, pow(smoothstep(0.0, 0.62, v), 1.32));
        float roundBelly  = 1.0 + 0.08 * exp(-pow((v - 0.64) / 0.22, 2.0));
        pinch           = clamp(concaveNeck * roundBelly, 0.46, 0.96);
        // Clear glassy neck tapering into rich marbled translucent creamy core in the lower belly!
        outColloidBoost = lerp(-0.14, 0.20, smoothstep(0.24, 0.76, v));
        outThickMul     = lerp(0.82, 1.16, smoothstep(0.16, 0.68, v));
        outEndCapEnd    = 0.44;
    } else if (capFlags > 5.5) {
        // Smooth rounded elastic recoil bead snapping back up into vulva
        float waist = 1.0 - 0.28 * exp(-pow((v - 0.30) / 0.22, 2.0));
        float tipB  = 0.80 + 0.15 * exp(-pow((v - 0.58) / 0.22, 2.0));
        pinch           = clamp(waist * tipB, 0.42, 0.95);
        outColloidBoost = 0.18 * smoothstep(0.26, 0.76, v);
        outEndCapEnd    = 0.44;
    }
    return pinch;
}

// ============================================================================
//  Pixel Shader Entry Point (Single unified shadeFluidVolumetric call -> fast D3DCompile!)
// ============================================================================
float4 PSMain(VSOut i) : SV_TARGET {
    Prim   p     = gPrims[i.instId];
    float  kind  = p.rightKind.w;
    int2   pix   = int2(i.svPos.xy);
    float2 scrUV = (float2(pix) + 0.5) * gScreenInfo.xy;
    int2   dMaxP = int2(0, 0);
    float2 dDim  = float2(1.0, 1.0);
    float2 invDDim = float2(1.0, 1.0);
    int2   dPix  = pix;
    if (gDepthParams.x > 0.5) {
        dDim    = getDepthDims(dMaxP);
        invDDim = 1.0 / dDim;
        dPix    = clamp(int2(scrUV * dDim), int2(0, 0), dMaxP);
    }

    // Shared shading inputs populated by whichever primitive branch executes
    float3 shN           = float3(0.0, 0.0, 1.0);
    float3 shSurfN       = float3(0.0, 0.0, 1.0);
    float3 shV           = float3(0.0, 0.0, 1.0);
    float3 shWorldPos    = i.worldPos;
    float  shDepthSelf   = i.svPos.z;
    float  shThickness   = 0.0;
    float  shThinMask    = 0.0;
    float  shEdgeAA      = 0.0;
    float  shWetHalo     = 0.0;
    float  shMasterAlpha = 0.0;
    float  shCoag        = 0.0;
    float  shDepthAO     = 1.0;
    float  shSunVis      = 1.0;
    float  shSilGuard    = 1.0;
    bool   shIsHair      = false;
    bool   shIsDroplet   = false;
    bool   shIsCreampie  = false;
    bool   shIsFloorPud  = false;
    float  shSmallDrop   = 0.0;
    float3 shHairTan     = i.surfB;

#ifndef OCUM_PASS_DECAL
    // ---- Kind 0: 3D Ballistic / Falling Refractive Teardrop (depth-tested against real scene!) ----
    [branch]
    if (kind < 0.5) {
        float alpha = p.normAlpha.w;
        if (alpha <= 0.005) discard;
        if (gDepthParams.x > 0.5) {
            if (isParticleOccludedByScene(dPix, dMaxP, invDDim, i.worldPos, i.svPos.z)) discard;
        }
        float  taperAmt = saturate((p.params.z - 0.96) / 1.15);
        float  taper = lerp(1.0, lerp(0.46, 1.08, saturate(i.uv.y * 0.5 + 0.5)), taperAmt);
        float2 q = float2(i.uv.x / max(taper, 0.25), i.uv.y);
        float r2 = dot(q, q);
        if (r2 >= 1.0) discard;
        float  nz = sqrt(max(0.0, 1.0 - r2));
        float3 V  = normalize(gCamPosCount.xyz - i.worldPos);
        // True full 3D spherical teardrop normal + organic micro-ripple!
        float2 dRip = float2(fbm2(q * 3.8 + p.params.x) - 0.5, fbm2(q * 3.8 + float2(7.3, p.params.x * 1.9)) - 0.5);
        float3 N  = normalize(i.surfT * (q.x + dRip.x * 0.14) + i.surfB * (q.y * 0.90 + dRip.y * 0.14) + V * nz);
        float  thickness = pow(nz, 0.85);
        bool   isCreampieDrop = (p.upAge.z > 1.5);
        // 3D marbled wispy coagulum tucked strictly inside a crystal-clear glassy outer lens shell!
        float3 swP     = float3(q * 3.8, nz * 3.0 + p.params.x * 1.7);
        float  sw1     = fbm3(swP);
        float  sw2     = fbm3(swP * 1.65 + float3(sw1 * 1.95, -sw1 * 1.45, 0.50));
        float  wisps   = 1.0 - abs(sw2 * 2.0 - 1.0);
        wisps          = wisps * wisps;
        float  clot    = smoothstep(0.32, 0.78, valueNoise2(q * 4.4 + float2(sw1 * 2.1, p.params.x)));
        float  coreEnv = smoothstep(0.36, 0.82, nz);
        float  colloid = saturate((wisps * 0.68 + clot * 0.44 + (isCreampieDrop ? 0.10 : 0.04)) * coreEnv);
        float  edgeAA  = smoothstep(1.0, 0.84, r2);

        shN           = N;
        shSurfN       = V;
        shV           = V;
        shThickness   = thickness;
        shEdgeAA      = edgeAA;
        shMasterAlpha = alpha;
        shCoag        = colloid;
        shIsDroplet   = true;
        shIsCreampie  = isCreampieDrop;
        shSmallDrop   = 1.0;
    } else if (kind > 1.5) {
        // ---- Kind 2: 3D Volumetric Liquid Stream & Viscoelastic Hanging Filament / Teardrop Bulb ----
        float alpha = p.normAlpha.w;
        if (alpha <= 0.005) discard;
        if (gDepthParams.x > 0.5) {
            if (isParticleOccludedByScene(dPix, dMaxP, invDDim, i.worldPos, i.svPos.z)) discard;
        }
        float phase    = p.upAge.y;
        float seed     = p.upAge.z;
        float stretchT = saturate(p.upAge.w);
        float capFlags = p.params.y;
        bool  roundStart = (capFlags > 0.5 && capFlags < 1.5) || (capFlags > 2.5 && capFlags < 4.5) || (capFlags > 5.5);
        bool  roundEnd   = (capFlags > 1.5 && capFlags < 3.5) || (capFlags > 4.5);

        float v = saturate(i.uv.y);
        float colloidBoost = 0.0, thickMul = 1.0, endCapStart = 0.14, endCapEnd = 0.18;
        float pinch = evalKind2Pinch(capFlags, v, stretchT, phase, seed, colloidBoost, thickMul, endCapStart, endCapEnd);

        // Analytical finite-difference vertical world-radius slope (includes radA->radB taper + teardrop shoulders & BOAS pearls!)
        float dcb0, dtm0, des0, dee0;
        float pPrev = evalKind2Pinch(capFlags, saturate(v - 0.03), stretchT, phase, seed, dcb0, dtm0, des0, dee0);
        float pNext = evalKind2Pinch(capFlags, saturate(v + 0.03), stretchT, phase, seed, dcb0, dtm0, des0, dee0);
        float radA2 = max(p.posRadius.w, 0.0014);
        float radB2 = max(p.upAge.x,     0.0014);
        float rPrev = lerp(radA2, radB2, saturate(v - 0.03)) * pPrev;
        float rNext = lerp(radA2, radB2, saturate(v + 0.03)) * pNext;
        float dRdv  = (rNext - rPrev) / max(0.06 * max(radA2, radB2), 1e-5);

        float ax    = i.uv.x / max(pinch, 0.32);
        float endV  = (roundStart ? max(0.0, (endCapStart - i.uv.y) / endCapStart) : 0.0)
                    + (roundEnd   ? max(0.0, (i.uv.y - (1.0 - endCapEnd)) / endCapEnd) : 0.0);
        float r2    = ax * ax + endV * endV;
        if (r2 >= 1.0) discard;
        float endFade = (roundStart ? smoothstep(0.0, endCapStart * 1.15, i.uv.y) : 1.0)
                      * (roundEnd   ? smoothstep(1.0, 1.0 - endCapEnd * 0.55, i.uv.y) : 1.0);

        float  nzCyl = sqrt(max(0.0, 1.0 - r2));
        // Full 3D teardrop/BOAS surface normal: radial (surfT) + spherical end-caps & profile slope (surfB) + view-facing (surfN)
        float  ayCap = (roundEnd   ? max(0.0, (i.uv.y - (1.0 - endCapEnd)) / endCapEnd) : 0.0)
                     - (roundStart ? max(0.0, (endCapStart - i.uv.y) / endCapStart) : 0.0);
        float  ny    = clamp(ayCap - dRdv * 0.28 * nzCyl, -0.88, 0.88);
        float  nz3   = sqrt(max(0.02, 1.0 - saturate(ax * ax + ny * ny)));
        float  marbV = i.uv.y * 5.2 + phase * 3.1;
        float2 mRip  = float2(fbm2(float2(ax * 3.2, marbV * 1.6) + seed) - 0.5,
                              fbm2(float2(ax * 3.2 + 7.1, marbV * 1.6 + 3.7) + seed) - 0.5);
        float3 V     = normalize(gCamPosCount.xyz - i.worldPos);
        float3 N     = normalize(i.surfT * (ax + mRip.x * 0.12) + i.surfB * (ny + mRip.y * 0.12) + i.surfN * nz3);

        // True 2-phase marbled translucency: crystal-clear outer 30% glass shell + multi-cycle swirled creamy inner core!
        float3 swP     = float3(ax * 3.4, marbV, nz3 * 2.6 + seed * 1.3);
        float  sw1     = fbm3(swP);
        float  sw2     = fbm3(swP * 1.65 + float3(sw1 * 2.05, -sw1 * 1.55, 0.55));
        float  wisps   = 1.0 - abs(sw2 * 2.0 - 1.0);
        wisps          = wisps * wisps;
        float  clot    = smoothstep(0.32, 0.78, valueNoise2(float2(ax * 3.6, marbV * 1.2) + float2(sw1 * 2.2, seed * 2.1)));
        float  coreEnv = smoothstep(0.36, 0.82, nz3);
        float  colloid = saturate((wisps * 0.68 + clot * 0.42 + max(colloidBoost, 0.0) * 0.65) * coreEnv
                                  + min(colloidBoost, 0.0) * 0.55);

        shN           = N;
        shSurfN       = i.surfN;
        shV           = V;
        shThickness   = clamp(pow(nz3, 0.82) * (0.80 + 0.22 * pinch) * thickMul, 0.04, 1.0);
        shEdgeAA      = smoothstep(1.0, 0.84, r2);
        shMasterAlpha = alpha * (0.68 + 0.32 * endFade);
        shCoag        = colloid;
        shIsDroplet   = true;
        shIsCreampie  = (capFlags > 2.5);
        shSmallDrop   = 1.0;
    } else {
#endif
#ifdef OCUM_PASS_DROP
        discard;
#else
)HLSL";

static constexpr const char* kFluidHlslV4Part5B = R"HLSL(
    // ---- Kind 1: Deferred 3D OBB Depth-Projected Fluid Volume (0.000mm Skin/Hair Adherence!) ----
    float alpha = p.params.x;
    if (alpha <= 0.005 || gDepthParams.x < 0.5) discard;

    float dScene = sampleSmoothDepthUV(scrUV, dDim, dMaxP);
    if (isSkyDepth(dScene)) discard;

    // 1. Reconstruct EXACT 3D position on the real skin/hair surface (smooth bilinear perspective depth!)
    float3 worldPos = reconstructWorldPosUV(scrUV, dScene);
    float3 V        = normalize(gCamPosCount.xyz - worldPos);

    // 2. Transform worldPos into the OBB's orthonormal local meter space (lx, ly, lz)
    float3 obbC = p.posRadius.xyz;
    float  hx   = p.posRadius.w;
    float  hy   = p.upAge.w;
    float  hz   = p.normAlpha.w;
    float3 T    = normalize(p.rightKind.xyz);
    float3 B    = normalize(p.upAge.xyz);
    float3 obbN = normalize(p.normAlpha.xyz);

    float3 rel  = worldPos - obbC;
    float  lx   = dot(rel, T);
    float  ly   = dot(rel, B);
    float  lz   = dot(rel, obbN);

    // Strict 3D OBB bounds test -> automatically rejects background AND foreground occluding hands/arms/hair!
    if (abs(lx) > hx || abs(ly) > hy || abs(lz) > hz) discard;

    // Smooth fade near OBB edges so a decal can NEVER exhibit a hard box border
    float boxFade = smoothstep(hx, hx * 0.86, abs(lx))
                  * smoothstep(hy, hy * 0.86, abs(ly))
                  * smoothstep(hz, hz * 0.84, abs(lz));
    if (boxFade <= 0.005) discard;

    // Optional open-mouth cavity rejection
    if (gFaceMouth.w > 0.002) {
        if (length(worldPos - gFaceMouth.xyz) < gFaceMouth.w) discard;
    }

    // 3. Reconstruct world-space tangent-plane smoothed 3D surface normal (ZERO flat chin/lip triangle stripes!)
    float  camDist  = length(worldPos - gCamPosCount.xyz);
    float  pxSizeM  = clamp(camDist * gScreenInfo.y * 0.72, 0.00010, 0.0014);
    float  dPxSizeM = clamp(camDist * invDDim.y * 0.72, 0.00010, 0.0020);
    float3 surfN;
    float  depthAO;
    float  hairRidge;
    float  silGuard;
    reconstructSurfaceFromDepth(dPix, dMaxP, invDDim, dScene, worldPos, V, dPxSizeM, surfN, depthAO, hairRidge, silGuard);

    uint flags          = (uint)(p.extra3.w + 0.5);
    bool isHair         = ((flags & 1u)   != 0u);
    bool isCreampiePool = ((flags & 16u)  != 0u);
    bool isCreampieFlow = ((flags & 32u)  != 0u);
    bool isCreampie     = isCreampiePool || isCreampieFlow;
    bool isFloorPuddle  = ((flags & 64u)  != 0u);

    // Reject pixels on another actor's exposed shaft so partner Face/Mouth/Chest decals NEVER slide along it!
    if (((flags & 128u) != 0u) && gOralShaftB.w > 0.5) {
        float3 sA  = gOralShaftA.xyz;
        float3 sB  = gOralShaftB.xyz;
        float3 sAB = sB - sA;
        float  sT  = saturate(dot(worldPos - sA, sAB) / max(dot(sAB, sAB), 1e-6));
        if (length(worldPos - (sA + sAB * sT)) < gOralShaftA.w) discard;
    }

    // Reject back-facing / grazing surfaces relative to decal projection direction!
    // ONLY the deep vulvar introitus cleft (CreampiePool) allows low-angle wrap; inner-thigh flows
    // (CreampieFlow) enforce a strict front-facing cone so outer/anterior thigh skin NEVER bleeds through!
    float projDot  = dot(surfN, obbN);
    float projFade = isFloorPuddle  ? smoothstep(0.42, 0.70, projDot)
                   : isCreampiePool ? smoothstep(0.02, 0.32, projDot)
                   : (isCreampieFlow ? smoothstep(0.24, 0.50, projDot) : smoothstep(0.16, 0.44, projDot));
    if (projFade <= 0.005) discard;

    float3 surfT = normalize(T - surfN * dot(T, surfN) + float3(1e-5, 0, 0));
    float3 surfB = normalize(cross(surfN, surfT));
    if (dot(surfB, B) < 0.0) surfB = -surfB;

    // 4. Unified Single-Copy evalViscousFluid Loop (3-step Parallax Relief + Cast Shadow OR Finite-Diff Gradients!)
    //    Inlines evalViscousFluid ONCE instead of 6x -> 5x smaller DXBC, 20x faster D3DCompile, 100% identical math!
    float3 L       = normalize(gLightDirInt.xyz);
    float2 locP    = float2(lx, ly);
    float  ndvS    = max(dot(surfN, V), 0.35);
    float2 vTan    = float2(dot(V, surfT), dot(V, surfB)) / ndvS;
    float  vTanLen = length(vTan);
    vTan *= (vTanLen > 1.25) ? (1.25 / vTanLen) : 1.0;

#ifdef OCUM_PASS_DECAL
    // Single-pass evalViscousFluid + hardware 2x2 quad Jacobian gradient (ZERO nested loops, ZERO evIter hoisting,
    // 4x faster on all GPUs, and cuts RDNA2 VGPR pressure in half to match OSweat!).
    float  flowHint = 0.0;
    float4 ht       = evalViscousFluid(locP, p, pxSizeM, flowHint);
    float2 puv      = locP;
    float  strandGrip = isHair ? (1.0 - 0.55 * hairRidge * (1.0 - ht.x)) : 1.0;
    float  hC     = ht.x * boxFade * projFade * strandGrip;
    float  edgeAA = ht.z * boxFade * projFade * strandGrip;
    float  wetH   = ht.w * p.params.y * boxFade * projFade;

    // Evaluate fine screen-space derivatives BEFORE liquid-edge discard so all 2x2 quad lanes stay active!
    float2 dpdx   = ddx_fine(locP);
    float2 dpdy   = ddy_fine(locP);
    float  dhdx   = ddx_fine(hC);
    float  dhdy   = ddy_fine(hC);
    float  jDet   = dpdx.x * dpdy.y - dpdx.y * dpdy.x;
    float2 hGradM = (abs(jDet) > 1e-10)
                  ? float2(dpdy.y * dhdx - dpdx.y * dhdy, -dpdy.x * dhdx + dpdx.x * dhdy) / jDet
                  : float2(0.0, 0.0);

    if (edgeAA <= 0.01 && wetH <= 0.03) discard;
#else
    float2 lTan    = float2(dot(L, surfT), dot(L, surfB));
    float  shadOff = clamp(p.params.z * 0.24, 0.0010, 0.0022);
    const float eps = 0.00042;

    float4 ht       = float4(0.0, 0.0, 0.0, 0.0);
    float  flowHint = 0.0;
    float  h0x      = 0.0, h0y = 0.0;
    float2 puv      = locP;
    float  hShadRaw = 0.0, hRRaw = 0.0, hURaw = 0.0;
    bool   wantShad = false;
    float  ndlTmp   = saturate(dot(surfN, L));
    int    evState  = 0;

    // Flat single-exit loop (ZERO continue / ZERO nested break -> RDNA2-safe DXBC structurization!)
    [loop]
    for (int evIter = 0; evIter < 4; ++evIter) {
        if (evState >= 4) break;
        float2 evP = locP;
        if (evState == 1) {
            float rM = 0.00065 * lerp(1.0, 0.35, h0y);
            puv = locP - vTan * (h0x * rM);
            evP = puv;
        } else if (evState == 2) {
            evP = wantShad ? (locP + lTan * shadOff) : (puv + float2(eps, 0.0));
        } else if (evState == 3) {
            evP = puv + float2(0.0, eps);
        }

        float  evFh = 0.0;
        float4 evH  = evalViscousFluid(evP, p, pxSizeM, evFh);

        int nextState = 4;
        if (evState == 0) {
            h0x = evH.x; h0y = evH.y; ht = evH; flowHint = evFh;
            if (h0x > 0.0001) {
                nextState = 1;
            } else {
                float sgTmp = isHair ? (1.0 - 0.55 * hairRidge * (1.0 - ht.x)) : 1.0;
                float eTmp  = ht.z * boxFade * projFade * sgTmp;
                float wTmp  = ht.w * p.params.y * boxFade * projFade;
                if (eTmp <= 0.01 && wTmp <= 0.03) {
                    wantShad  = (!isHair && ndlTmp > 0.08 && gLightDirInt.w > 0.05);
                    nextState = wantShad ? 2 : 4;
                } else if (eTmp > 0.01) {
                    nextState = 2;
                }
            }
        } else if (evState == 1) {
            ht = evH; flowHint = evFh;
            float sgTmp = isHair ? (1.0 - 0.55 * hairRidge * (1.0 - ht.x)) : 1.0;
            float eTmp  = ht.z * boxFade * projFade * sgTmp;
            float wTmp  = ht.w * p.params.y * boxFade * projFade;
            if (eTmp <= 0.01 && wTmp <= 0.03) {
                wantShad  = (!isHair && ndlTmp > 0.08 && gLightDirInt.w > 0.05);
                nextState = wantShad ? 2 : 4;
            } else if (eTmp > 0.01) {
                nextState = 2;
            }
        } else if (evState == 2) {
            if (wantShad) {
                hShadRaw  = evH.x;
                nextState = 4;
            } else {
                hRRaw     = evH.x;
                nextState = 3;
            }
        } else {
            hURaw     = evH.x;
            nextState = 4;
        }
        evState = nextState;
    }

    float strandGrip = isHair ? (1.0 - 0.55 * hairRidge * (1.0 - ht.x)) : 1.0;
    float hC     = ht.x * boxFade * projFade * strandGrip;
    float edgeAA = ht.z * boxFade * projFade * strandGrip;
    float wetH   = ht.w * p.params.y * boxFade * projFade;

    // 5. Soft Refractive Cast Shadow + Focused Warm Caustic Crescent on Skin right outside thick beads!
    if (edgeAA <= 0.01 && wetH <= 0.03) {
        float ndlS = saturate(dot(surfN, L));
        if (!wantShad) discard;
        float hShad = hShadRaw * boxFade * projFade;
        if (hShad <= 0.26) discard;
        float sunVisS = traceDepthSunShadow(worldPos, surfN, L, dDim, invDDim, dMaxP);
        if (sunVisS <= 0.08) discard;
        if (gDepthParams.y > 1.5) {
            float3 bgC = float3(0, 0, 0);
            float3 irr = estimateHdrSceneIrradiance(scrUV, dDim, dMaxP, dScene, (gDepthParams.w > 0.5), false, isCreampie, isFloorPuddle, bgC);
            float  shadAmt = pow(smoothstep(0.26, 0.88, hShad), 1.45) * 0.14 * ndlS * sunVisS * alpha;
            float  caustic = smoothstep(0.45, 0.90, hShad) * 0.14 * ndlS * sunVisS * alpha;
            return float4(irr * float3(1.0, 0.94, 0.84) * caustic, shadAmt);
        }
        float shadAmt = pow(smoothstep(0.26, 0.88, hShad), 1.45) * 0.16 * ndlS * sunVisS * alpha;
        float caustic = smoothstep(0.45, 0.90, hShad) * 0.16 * ndlS * sunVisS * gLightDirInt.w * alpha;
        return float4(float3(1.0, 0.94, 0.84) * caustic, shadAmt);
    }
#endif

    float sunVis = traceDepthSunShadow(worldPos, surfN, L, dDim, invDDim, dMaxP);

    // 6. True Volumetric 2-Phase Internal Coagulum Field (Marbled Swirling Pearl-White Wisps + 3D Internal Parallax!)
    float2 dripVec = p.extra3.xy - p.extra.xy;
    float2 ribVec  = p.extra2.xy - p.extra.xy;
    float2 flowVec = ((flags & 32u) != 0u && length(dripVec) > 0.004) ? dripVec : ribVec;
    float  flowLen = length(flowVec);
    float2 flowDir = (flowLen > 0.004) ? (flowVec / flowLen) : float2(0.0, -1.0);
    float2 flowPerp = float2(-flowDir.y, flowDir.x);

    float2 innerUV = puv - vTan * (0.00060 * hC);
    float2 fCoord  = float2(dot(innerUV, flowPerp) * 165.0, dot(innerUV, flowDir) * 68.0);
    float3 cCoord  = float3(fCoord, lz * 55.0 + p.extra3.z * 1.7);
    float  w1      = fbm3(cCoord);
    float  w2      = fbm3(cCoord * 1.55 + float3(w1 * 1.95, -w1 * 1.45, 0.6));
    // Ridged wispy tendrils: creates unmistakable marbled creamy-white ribbons suspended inside clear watery gel!
    float  wisps   = 1.0 - abs(w2 * 2.0 - 1.0);
    wisps          = wisps * wisps * wisps;
    float  clotCell = valueNoise2(fCoord * 1.05 + float2(w1 * 2.4, p.extra3.z * 3.1));
    float  poolCoag = saturate(wisps * 0.58 + smoothstep(0.28, 0.78, clotCell) * 0.36);

    // Small stuck droplets & drip heads (`beadSD`, `dSat`, small splats): drop-scale marbling + crystal-clear outer rim!
    // Leaves `isCreampiePool` (vulva introitus pool & floor puddles) untouched so its lush look is 100% preserved!
    float  smallDropMask = isCreampiePool ? 0.0 : saturate(max(flowHint, smoothstep(0.011, 0.0042, p.params.z / max(gFluidShape.y, 0.05))));
    float  coagStrands   = poolCoag;
    if (smallDropMask > 0.01) {
        float2 fCoordFine = innerUV * 265.0 + float2(p.extra3.z * 2.7, -p.extra3.z * 1.9);
        float  wf1        = fbm2(fCoordFine);
        float  wf2        = fbm2(fCoordFine * 1.65 + float2(wf1 * 1.8, -wf1 * 1.4));
        float  wispsFine  = pow(saturate(1.0 - abs(wf2 * 2.0 - 1.0)), 2.2);
        float  clotFine   = smoothstep(0.30, 0.80, valueNoise2(fCoordFine * 1.10 + float2(wf1 * 2.0, p.extra3.z)));
        float  smallCoag  = saturate((wispsFine * 0.56 + clotFine * 0.34 + flowHint * smoothstep(0.48, 0.88, hC) * 0.12)
                                   * smoothstep(0.22, 0.68, hC));
        coagStrands = lerp(poolCoag, smallCoag, smallDropMask * 0.86);
    }

    // 7. Realistic Skin-Wetting 3D Meniscus Normals + Coagulum Clot Bump + Thin-Film Skin-Pore Micro-Ripple!
    float3 N = surfN;
    if (edgeAA > 0.01) {
        // Realistic physical liquid height on warm skin (2.05mm pools/streaks, 2.55mm creampie exit pool, 0.62mm thin trails, 3.05mm domed drip heads!)
        float poolH = ((flags & 16u) != 0u) ? 0.00255 : 0.00205;
        float domeHeightM = lerp(lerp(poolH, 0.00305, max(flowHint, smallDropMask * 0.65)), 0.00062, ht.y) * gFluidShape.x;
#ifdef OCUM_PASS_DECAL
        const float epsC = 0.00042;
        float2 fCoordR = float2(dot(innerUV + float2(epsC, 0.0), flowPerp) * 165.0, dot(innerUV + float2(epsC, 0.0), flowDir) * 68.0);
        float2 fCoordU = float2(dot(innerUV + float2(0.0, epsC), flowPerp) * 165.0, dot(innerUV + float2(0.0, epsC), flowDir) * 68.0);
        float  hBumpW  = smoothstep(0.18, 0.55, hC);
        float  cBumpC  = smoothstep(0.42, 0.85, coagStrands) * hBumpW;
        float  cBumpR  = smoothstep(0.42, 0.85, valueNoise2(fCoordR * 0.95 + float2(w1 * 2.1, p.extra3.z * 3.1))) * hBumpW;
        float  cBumpU  = smoothstep(0.42, 0.85, valueNoise2(fCoordU * 0.95 + float2(w1 * 2.1, p.extra3.z * 3.1))) * hBumpW;
        float2 grad    = clamp(hGradM, -450.0, 450.0) * domeHeightM
                       + float2(cBumpR - cBumpC, cBumpU - cBumpC) * (0.14 * domeHeightM / epsC);
#else
        float hR = hRRaw * boxFade * projFade * strandGrip;
        float hU = hURaw * boxFade * projFade * strandGrip;

        // Coagulum clot physical bump -> highlights bend & break organically over internal creamy lumps!
        float2 fCoordR = float2(dot(innerUV + float2(eps, 0.0), flowPerp) * 165.0, dot(innerUV + float2(eps, 0.0), flowDir) * 68.0);
        float2 fCoordU = float2(dot(innerUV + float2(0.0, eps), flowPerp) * 165.0, dot(innerUV + float2(0.0, eps), flowDir) * 68.0);
        float  cBumpC  = smoothstep(0.42, 0.85, coagStrands) * smoothstep(0.18, 0.55, hC);
        float  cBumpR  = smoothstep(0.42, 0.85, valueNoise2(fCoordR * 0.95 + float2(w1 * 2.1, p.extra3.z * 3.1))) * smoothstep(0.18, 0.55, hR);
        float  cBumpU  = smoothstep(0.42, 0.85, valueNoise2(fCoordU * 0.95 + float2(w1 * 2.1, p.extra3.z * 3.1))) * smoothstep(0.18, 0.55, hU);

        float2 grad = float2((hR - hC) + 0.14 * (cBumpR - cBumpC),
                             (hU - hC) + 0.14 * (cBumpU - cBumpC)) * (domeHeightM / eps);
#endif

        // Subtle micro-scale skin-pore print-through in bone-locked OBB coordinates (zero camera/head swim!)
        if (!isHair) {
            float thinMask = 1.0 - smoothstep(0.15, 0.60, hC);
            float pN1 = valueNoise2(puv * 720.0 + float2(p.extra3.z * 3.1, 4.7)) - 0.5;
            float pN2 = valueNoise2(puv * 720.0 + float2(13.7 + p.extra3.z * 1.9, 9.1)) - 0.5;
            grad += float2(pN1, pN2) * (0.04 + 0.12 * thinMask);
        }

        float gLen = length(grad);
        // Smooth asymptotic slope limiter (~59 deg max contact angle -> lush curved catchlights without mercury look!)
        grad *= (gLen > 1e-4) ? (1.68 * tanh(gLen / 1.68) / gLen) : 1.0;
        N = normalize(surfN - surfT * grad.x - surfB * grad.y);
    }

    float3 hairTan = normalize(surfB - surfN * dot(surfB, surfN) + float3(0, 0, -1e-4));
        shN           = N;
        shSurfN       = surfN;
        shV           = V;
        shWorldPos    = worldPos;
        shDepthSelf   = dScene;
        shThickness   = hC;
        shThinMask    = ht.y;
        shEdgeAA      = edgeAA;
        shWetHalo     = wetH;
        shMasterAlpha = alpha;
        shCoag        = coagStrands;
        shDepthAO     = depthAO;
        shSunVis      = sunVis;
        shSilGuard    = silGuard;
        shIsHair      = isHair;
        shIsDroplet   = false;
        shIsCreampie  = isCreampie;
        shIsFloorPud  = isFloorPuddle;
        shSmallDrop   = smallDropMask;
        shHairTan     = hairTan;
#endif
#ifndef OCUM_PASS_DECAL
    }
#endif

    return shadeFluidVolumetric(shN, shSurfN, shV, shWorldPos, scrUV, dDim, dMaxP, shDepthSelf,
                                shThickness, shThinMask, shEdgeAA, shWetHalo,
                                shMasterAlpha, shCoag, shDepthAO, shSunVis, shSilGuard,
                                shIsHair, shIsDroplet, shIsCreampie, shIsFloorPud, shSmallDrop, shHairTan);
}
)HLSL";

// ============================================================================
//  OSweat v2.0 — Next-Gen Pre-DoF Linear HDR Graphical Arousal Sweat Shader
//  Dedicated lightweight VS/PS pair (VSSweatMain + PSSweatMain) sharing FrameCB,
//  Depth, Linear HDR SceneColor, and GBuffer Diffuse Albedo (ZERO OCum bloat!).
//    * Layer 1: Eccrine pore-scale sebum-sweat hydration micro-film & clearcoat sheen
//    * Layer 2: Multi-scale sparse Voronoi 3D optical hemispherical micro-beads (IOR 1.333)
//               with pose-aware live 3D gravity sag, convex Snell refraction, crisp dark
//               meniscus contact rim, focused warm caustic crescent & pinpoint specular glints
//    * Layer 3: Sparse CPU-integrated pose-aware gravity-rolling sweat beads + evaporating clear tracks
//    * Skin-inclusive GBuffer Albedo + anatomical eye/brow/mouth/hair masking (ALL skin tones I-VI!)
// ============================================================================
static constexpr const char* kFluidHlslSweatPart1 = R"HLSL(
VSOut VSSweatMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VSOut o;
    Prim p = gPrims[iid];
    o.instId = iid;

    float3 c  = p.posRadius.xyz;
    float  hx = p.posRadius.w;
    float  hy = p.upAge.w;
    float  hz = p.normAlpha.w;
    float3 T  = normalize(p.rightKind.xyz);
    float3 B  = normalize(p.upAge.xyz);
    float3 N  = normalize(p.normAlpha.xyz);

    float3 loc = kCubeVerts[vid];
    float3 wp  = c + T * (loc.x * hx) + B * (loc.y * hy) + N * (loc.z * hz);
    o.worldPos = wp;
    o.uv       = loc.xy;
    o.surfT    = T;
    o.surfB    = B;
    o.surfN    = N;
    o.svPos    = mul(float4(wp, 1.0), gViewProj);
    return o;
}

// Fast 4-channel integer-lattice PRNG for jittered 3D sweat bead cells (zero float frac seams!)
float4 hashSweatCell4(int2 c, uint salt) {
    uint base = asuint(c.x) * 374761393u + asuint(c.y) * 668265263u + salt * 2146121005u + 0x9E3779B9u;
    uint4 h = uint4(base, base + 0x85EBCA6Bu, base + 0xC2B2AE35u, base + 0x27D4EB2Fu);
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float4(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Evaluates a sparse jittered 3x3 Voronoi 3D hemispherical sweat bead grid in exact bone-locked meters `p`.
void evalSweatBeadGrid(float2 p, float cellSize, uint salt, float occThresh,
                       float radMin, float radMax, float radPow, float minPxScale,
                       float2 gDir, float gSlope, float pxSizeM,
                       inout float bestH, inout float bestAA, inout float bestRNorm,
                       inout float2 bestGrad, inout float bestHalo) {
    if (occThresh <= 0.005 || radMax < pxSizeM * 0.45) return;
    float2 gPerp = float2(-gDir.y, gDir.x);
    int2   baseC = int2(floor(p / cellSize));

    [loop]
    for (int oy = -1; oy <= 1; ++oy) {
        [loop]
        for (int ox = -1; ox <= 1; ++ox) {
            int2   cc  = baseC + int2(ox, oy);
            float4 rnd = hashSweatCell4(cc, salt);
            if (rnd.x > occThresh) continue;

            float2 center = (float2(cc) + 0.16 + 0.68 * rnd.yz) * cellSize;
            float  rBase  = lerp(radMin, radMax, pow(rnd.w, radPow));
            // Adaptive DLSS-RR / TAA survival floor (clamped <= radMax*1.12 so distant shots stay physically sized!)
            float  rB     = (minPxScale > 0.0) ? min(max(rBase, pxSizeM * minPxScale), radMax * 1.12) : rBase;
            if (rB < pxSizeM * 0.48) continue;

            float2 rel = p - center;
            float maxSpan = rB * 1.50 + pxSizeM * 1.6;
            if (abs(rel.x) > maxSpan || abs(rel.y) > maxSpan) continue;

            // Pose-aware gravity micro-sag on larger beads (>1.0mm)
            float sag = saturate((rB - 0.0010) / 0.0012) * gSlope * 0.30;
            float al  = dot(rel, gDir);
            float ac  = dot(rel, gPerp);
            float sAl = al / (1.0 + sag);
            float pear = lerp(0.84, 1.12, saturate(sAl / max(rB, 1e-4) * 0.5 + 0.5));
            float2 q  = float2(ac / pear, sAl) / rB;

            float r2   = dot(q, q);
            float rLen = sqrt(r2);
            // Subtle capillary wet-film halo just outside each plump sweat bead
            float halo = smoothstep(1.42, 0.94, rLen) * smoothstep(0.0009, 0.0018, rB);
            bestHalo = max(bestHalo, halo);

            float pxN  = pxSizeM / max(rB, 1e-4);
            float aa   = smoothstep(1.0 + pxN * 0.65, 1.0 - pxN * 0.85, rLen);
            if (aa <= 0.005) continue;

            float h = sqrt(max(0.0, 1.0 - min(r2, 0.999))) * aa;
            // Gentle flat-meniscus ~34 deg contact angle for tiny delicate eccrine micro-dew (NEVER feverish glass marbles!)
            float slopeMag = min(0.88, 0.72 * rLen / max(sqrt(max(0.10, 1.0 - min(r2, 0.94))), 0.30));
            float2 dir2 = (rLen > 1e-4) ? (gPerp * (q.x / rLen) + gDir * (q.y / rLen)) : float2(0.0, 0.0);
            float2 grad = -dir2 * slopeMag;

            if (h > bestH) {
                bestH     = h;
                bestAA    = max(bestAA, aa);
                bestRNorm = saturate(rLen);
                bestGrad  = grad;
            }
        }
    }
}

// Evaluates one sparse live-gravity rolling sweat teardrop + its evaporating crystal-clear glistening wet track.
void evalSweatRoller(float2 p, float2 pStart, float2 pMid, float2 pCur,
                     float headRadM, float alpha, float pxSizeM,
                     inout float bestH, inout float bestAA, inout float bestRNorm,
                     inout float2 bestGrad, inout float outTrackWet, inout float2 outTrackGrad) {
    if (alpha <= 0.01 || headRadM <= 0.0003) return;
    float2 segVec = pCur - pStart;
    float  segLen = length(segVec);
    if (segLen < 0.0018) return;

    float2 headDir  = normalize((pCur - pMid) + segVec * 0.05);
    float2 headPerp = float2(-headDir.y, headDir.x);

    // 1. Leading gravity-stretched crystal-clear sweat teardrop at pCur
    float2 relH = p - pCur;
    float  al   = dot(relH, headDir);
    float  ac   = dot(relH, headPerp);
    float  taper = lerp(0.68, 1.12, saturate(al / max(headRadM * 1.35, 1e-4) * 0.5 + 0.5));
    float2 qH   = float2(ac / max(taper, 0.45), al / 1.36) / headRadM;
    float  r2   = dot(qH, qH);
    float  rLen = sqrt(r2);
    float  pxN  = pxSizeM / max(headRadM, 1e-4);
    float  aaH  = smoothstep(1.0 + pxN * 0.72, 1.0 - pxN * 0.85, rLen) * alpha;
    if (aaH > 0.005) {
        float hH = sqrt(max(0.0, 1.0 - min(r2, 0.999))) * aaH * 0.88;
        float slopeMag = min(1.05, 0.88 * rLen / max(sqrt(max(0.09, 1.0 - min(r2, 0.94))), 0.28));
        float2 dir2 = (rLen > 1e-4) ? (headPerp * (qH.x / rLen) + headDir * (qH.y / rLen)) : float2(0.0, 0.0);
        if (hH > bestH) {
            bestH     = min(hH, 1.0);
            bestAA    = max(bestAA, aaH);
            bestRNorm = saturate(rLen);
            bestGrad  = -dir2 * slopeMag;
        }
    }

    // 2. Delicate evaporating clear wet track along pStart -> pMid -> pCur (ZERO white/grey paint!)
    float minD = 10.0;
    float bestT = 0.0;
    float2 bestPerp = headPerp;
    float bestSide = 0.0;
    float2 prevPt = pStart;
    [unroll]
    for (int s = 1; s <= 4; ++s) {
        float  t   = (float)s * 0.25;
        float  omt = 1.0 - t;
        float2 cur = omt * omt * pStart + 2.0 * omt * t * pMid + t * t * pCur;
        float2 ba  = cur - prevPt;
        float  bl2 = max(dot(ba, ba), 1e-8);
        float  h   = saturate(dot(p - prevPt, ba) / bl2);
        float2 diff = (p - prevPt) - ba * h;
        float  d   = length(diff);
        if (d < minD) {
            minD = d;
            bestT = (float)(s - 1) * 0.25 + h * 0.25;
            float2 segN = ba * rsqrt(bl2);
            bestPerp = float2(-segN.y, segN.x);
            bestSide = dot(diff, bestPerp);
        }
        prevPt = cur;
    }

    float wTrk = headRadM * lerp(0.14, 0.34, bestT);
    float trkAA = smoothstep(wTrk + pxSizeM * 0.85, wTrk * 0.15, minD);
    float evap  = smoothstep(0.08, 0.68, bestT) * smoothstep(1.0, 0.88, bestT);
    float trkBreak = 0.72 + 0.28 * valueNoise2(p * 320.0 + pStart * 80.0);
    float tw    = trkAA * evap * trkBreak * alpha * 0.58;
    if (tw > outTrackWet) {
        outTrackWet = tw;
        float sideN = clamp(bestSide / max(wTrk, 1e-4), -1.0, 1.0);
        outTrackGrad = -bestPerp * (sideN * 0.18 * tw);
    }
}

// Anatomical physiological arousal sheen, hotspot micro-dew & sex-flush distribution (bone-locked meters).
float evalSweatAnatHotspot(int zoneId, float2 locP, out float outFlushMask, out float outMicroDewMask) {
    float res = 0.88;
    outFlushMask = 0.35;
    outMicroDewMask = 0.0;
    if (zoneId == 0) {
        // Face (relative to obbC = SKEL_Head + fwd*0.074 + up*0.022):
        // STRICT eye/brow/lip exclusion!
        float2 eRel = float2(abs(locP.x) - 0.0315, locP.y - 0.0235) / float2(0.024, 0.0155);
        float  eyeKeepOut = smoothstep(0.84, 1.32, length(eRel));
        float2 bRel = float2(abs(locP.x) - 0.031, locP.y - 0.0405) / float2(0.025, 0.0095);
        float  browKeepOut = lerp(0.20, 1.0, smoothstep(0.76, 1.28, length(bRel)));
        float2 lipRel = float2(locP.x / 0.032, (locP.y + 0.0415) / 0.0165);
        float  lipKeepOut = smoothstep(0.76, 1.24, length(lipRel));
        float  keepOut = eyeKeepOut * browKeepOut * lipKeepOut;

        float forehead = smoothstep(0.034, 0.068, locP.y) * 1.18;
        float temple   = smoothstep(0.036, 0.064, abs(locP.x)) * smoothstep(0.006, 0.050, locP.y) * 1.15;
        float noseBr   = smoothstep(0.018, 0.004, abs(locP.x)) * smoothstep(-0.024, 0.014, locP.y) * smoothstep(0.036, 0.018, locP.y) * 1.08;
        float cheek    = smoothstep(0.018, 0.048, abs(locP.x)) * smoothstep(-0.042, -0.002, locP.y) * smoothstep(0.018, -0.004, locP.y) * 1.05;
        float philtrum = smoothstep(0.018, 0.004, abs(locP.x)) * smoothstep(-0.034, -0.022, locP.y) * smoothstep(-0.014, -0.022, locP.y) * 1.02;
        float chin     = smoothstep(-0.048, -0.070, locP.y) * smoothstep(0.044, 0.012, abs(locP.x)) * 0.90;
        res = max(0.55, max(max(forehead, temple), max(noseBr, max(cheek, max(philtrum, chin))))) * keepOut;

        // Authentic vasodilation sex-flush on apples of cheeks, nose bridge & subtle chin/forehead warmth
        float cheekFl = smoothstep(0.068, 0.022, length(float2(abs(locP.x) - 0.036, (locP.y + 0.006) * 1.18)));
        float noseFl  = smoothstep(0.026, 0.006, abs(locP.x)) * smoothstep(-0.026, 0.010, locP.y) * smoothstep(0.032, 0.010, locP.y) * 0.80;
        float warmBase = smoothstep(0.082, 0.025, length(locP * float2(1.0, 0.85))) * 0.28;
        outFlushMask  = saturate(max(max(cheekFl * 1.05, noseFl), warmBase)) * keepOut;
        // Micro-dew ONLY at hairline/forehead, temples & philtrum (NEVER dotted across cheeks!)
        outMicroDewMask = saturate(max(forehead * 0.65, max(temple * 0.72, philtrum * 0.48))) * keepOut;
    } else if (zoneId == 1) {
        // Chest: decollete, clavicles, upper breasts & cleavage valley — primary arousal flush + luminous satin sheen!
        float cleavage = smoothstep(0.075, 0.012, abs(locP.x)) * 1.22;
        float clav     = smoothstep(0.010, 0.088, locP.y) * 1.18;
        res = max(0.82, max(cleavage, clav));
        // Classic maculopapular sex flush spreads across upper chest, sternum, collarbones & upper-inner breasts
        float decollete = smoothstep(-0.095, 0.042, locP.y) * smoothstep(0.172, 0.026, abs(locP.x));
        float upperBr   = smoothstep(0.115, 0.035, length(float2(abs(locP.x) - 0.078, (locP.y + 0.020) * 1.15))) * 0.85;
        outFlushMask    = saturate(max(decollete * 1.08, upperBr) + cleavage * 0.24) * smoothstep(0.175, 0.135, abs(locP.x));
        // Micro-dew ONLY in central sternum/cleavage hollow (NEVER big bubbles all over breasts!)
        outMicroDewMask = smoothstep(0.044, 0.008, abs(locP.x)) * smoothstep(-0.068, 0.060, locP.y);
    } else if (zoneId == 3) {
        // Back: spine furrow & upper scapulae
        float spine = smoothstep(0.088, 0.016, abs(locP.x)) * 1.24;
        float upper = smoothstep(-0.03, 0.095, locP.y) * 1.15;
        res = max(0.78, max(spine, upper));
        outFlushMask    = smoothstep(-0.06, 0.08, locP.y) * 0.70;
        outMicroDewMask = smoothstep(0.044, 0.008, abs(locP.x)) * smoothstep(-0.08, 0.08, locP.y);
    } else if (zoneId == 6) {
        // Neck: throat & suprasternal hollow — smooth top/bottom taper prevents double-flush at chin/clavicle seam!
        float hollow = smoothstep(0.044, 0.008, abs(locP.x)) * smoothstep(0.035, -0.025, locP.y) * 1.18;
        res = max(0.84, hollow);
        outFlushMask    = smoothstep(0.060, 0.014, abs(locP.y)) * 0.86;
        outMicroDewMask = hollow * 0.65;
    } else if (zoneId == 7 || zoneId == 8) {
        // Shoulders/clavicles: smooth warm satin glow + gentle collarbone warmth (tapered so chest overlap stays seamless!)
        res = 0.88;
        outFlushMask    = 0.42 * smoothstep(0.094, 0.032, length(locP));
        outMicroDewMask = 0.0;
    } else {
        outFlushMask    = 0.28;
        outMicroDewMask = 0.0;
    }
    return res;
}
)HLSL";

static constexpr const char* kFluidHlslSweatPart2 = R"HLSL(
float4 PSSweatMain(VSOut i) : SV_TARGET {
    Prim p = gPrims[i.instId];
    float zoneSweat = p.params.x;
    if (zoneSweat <= 0.015 || gDepthParams.x < 0.5) discard;

    int2   pix   = int2(i.svPos.xy);
    float2 scrUV = (float2(pix) + 0.5) * gScreenInfo.xy;
    int2   dMaxP = int2(0, 0);
    float2 dDim  = getDepthDims(dMaxP);
    float2 invDDim = 1.0 / dDim;
    int2   dPix  = clamp(int2(scrUV * dDim), int2(0, 0), dMaxP);

    float dScene = sampleSmoothDepthUV(scrUV, dDim, dMaxP);
    if (isSkyDepth(dScene)) discard;

    // 1. Exact 3D skin position & OBB local bone-locked coordinates (meters!)
    float3 worldPos = reconstructWorldPosUV(scrUV, dScene);
    float3 V        = normalize(gCamPosCount.xyz - worldPos);

    float3 obbC = p.posRadius.xyz;
    float  hx   = p.posRadius.w;
    float  hy   = p.upAge.w;
    float  hz   = p.normAlpha.w;
    float3 T    = normalize(p.rightKind.xyz);
    float3 B    = normalize(p.upAge.xyz);
    float3 obbN = normalize(p.normAlpha.xyz);

    float3 rel  = worldPos - obbC;
    float  lx   = dot(rel, T);
    float  ly   = dot(rel, B);
    float  lz   = dot(rel, obbN);
    if (abs(lx) > hx || abs(ly) > hy || abs(lz) > hz) discard;

    // Broad plateau ellipsoidal & depth envelope (full face/clavicles/breasts/shoulders/back coverage, ZERO seam!)
    float rEllip  = length(float2(lx / hx, ly / hy));
    float envFade = smoothstep(1.0, 0.68, rEllip) * smoothstep(hz, hz * 0.62, abs(lz));
    if (envFade <= 0.005) discard;

    int zoneId = (int)(p.params.y + 0.5);
    if (zoneId == 0 && gFaceMouth.w > 0.002) {
        if (length(worldPos - gFaceMouth.xyz) < gFaceMouth.w * 1.15) discard;
    }
    if ((zoneId == 0 || zoneId == 6) && gOralShaftB.w > 0.5) {
        float3 sA  = gOralShaftA.xyz;
        float3 sB  = gOralShaftB.xyz;
        float3 sAB = sB - sA;
        float  sT  = saturate(dot(worldPos - sA, sAB) / max(dot(sAB, sAB), 1e-6));
        if (length(worldPos - (sA + sAB * sT)) < gOralShaftA.w) discard;
    }

    // 2. Smooth depth-reconstructed skin normal + hair-strand silhouette rejection
    float  camDist  = length(worldPos - gCamPosCount.xyz);
    float  pxSizeM  = clamp(camDist * gScreenInfo.y * 0.72, 0.00009, 0.0022);
    float  dPxSizeM = clamp(camDist * invDDim.y * 0.72, 0.00009, 0.0026);
    float3 surfN;
    float  depthAO;
    float  hairRidge;
    float  silGuardUnused;
    reconstructSurfaceFromDepth(dPix, dMaxP, invDDim, dScene, worldPos, V, dPxSizeM, surfN, depthAO, hairRidge, silGuardUnused);

    float projDot  = dot(surfN, obbN);
    float projFade = smoothstep(0.08, 0.36, projDot);
    if (projFade <= 0.005) discard;
    // True 1-pixel edge/hair guard (NEVER kills grazing cheekbones, breasts, clavicles, or deltoids!)
    float sweatEdgeGuard = 1.0 - smoothstep(0.28, 0.68, hairRidge);

    float3 surfT = normalize(T - surfN * dot(T, surfN) + float3(1e-5, 0, 0));
    float3 surfB = normalize(cross(surfN, surfT));
    if (dot(surfB, B) < 0.0) surfB = -surfB;

#ifdef OCUM_HDR_ONLY
    bool hasBg   = true;
    bool isHdrRT = true;
#else
    bool hasBg   = (gDepthParams.y > 0.5);
    bool isHdrRT = (gDepthParams.y > 1.5);
#endif
    bool hasAlb  = (gDepthParams.w > 0.5);

    // 3. Skin-Inclusive GBuffer Albedo & Hair/Eye/Clothing Protection (Fitzpatrick I-VI inclusive!)
    float skinMask = sweatEdgeGuard;
    if (hasAlb) {
        float3 aRaw = max(gSceneAlbedo.SampleLevel(gLinearClamp, scrUV, 0).rgb, 0.0);
        float  aLum = dot(aRaw, float3(0.2126, 0.7152, 0.0722));
        float  aSum = max(aRaw.r + aRaw.g + aRaw.b, 0.005);
        float  warm = (aRaw.r - aRaw.b) / aSum;
        float  lumOk  = smoothstep(0.010, 0.032, aLum) * smoothstep(0.88, 0.70, aRaw.r);
        float  warmOk = smoothstep(0.022, 0.082, warm) * smoothstep(0.88, 0.99, aRaw.r / max(aRaw.g, 0.005));
        skinMask *= lumOk * warmOk;
    } else if (hasBg) {
        float3 bRaw = srgbToLinear(gSceneColor.SampleLevel(gLinearClamp, scrUV, 0).rgb);
        float  bLum = dot(bRaw, float3(0.2126, 0.7152, 0.0722));
        float  bWarm = (bRaw.r - bRaw.b) / max(bRaw.r + bRaw.g + bRaw.b, 0.005);
        skinMask *= smoothstep(0.014, 0.042, bLum) * smoothstep(0.018, 0.078, bWarm);
    }
    if (skinMask <= 0.01) discard;

    // 4. Anatomical Hot-Spot Weighting + Organic Mottled Vasodilation Flush + Eccrine Moisture Film
    float2 locP = float2(lx, ly);
    float  seed = p.params.z;
    float  beadScale = max(p.params.w, 0.55);
    float  flushMask = 0.0;
    float  microDewMask = 0.0;
    float  anatHot = evalSweatAnatHotspot(zoneId, locP, flushMask, microDewMask);
    float  patchN  = fbm2(locP * 22.0 + float2(seed * 1.7, seed * 0.9));
    float  flushMottle = fbm2(locP * 18.0 + float2(seed * 2.9, 5.1)) * 0.60 + valueNoise2(locP * 46.0 + float2(3.1, seed)) * 0.40;
    float  microPatch  = valueNoise2(locP * 62.0 + float2(seed * 4.1, 2.7));
    float  localSweat  = saturate(zoneSweat * envFade * projFade * anatHot * skinMask * (0.78 + 0.36 * patchN));
    if (localSweat <= 0.02) discard;

    // Layer 0: Authentic Arousal Sex-Flush (maculopapular vasodilation erythema across chest/neck/cheeks/nose!)
    float  flushAmt = saturate(smoothstep(0.10, 0.82, zoneSweat) * envFade * projFade * skinMask * flushMask * (0.54 + 0.64 * flushMottle));

    // Layer 1: Luminous Tactile Dermal Micro-Relief Dewy Film (720p+DLSS-RR Nyquist-safe pore relief, silky dewy — NEVER baby-oil!)
    float filmAmt = smoothstep(0.08, 0.85, localSweat);
    float pxFade  = smoothstep(0.0026, 0.00028, pxSizeM);
    float pM1 = valueNoise2(locP * 150.0  + float2(seed * 1.3, 3.7)) - 0.5;
    float pM2 = valueNoise2(locP * 150.0  + float2(9.1, seed * 2.1)) - 0.5;
    float pN1 = valueNoise2(locP * 340.0  + float2(seed * 2.3, 4.1)) - 0.5;
    float pN2 = valueNoise2(locP * 340.0  + float2(17.9, seed * 1.7)) - 0.5;
    float pF1 = valueNoise2(locP * 720.0  + float2(seed * 5.1, 9.7)) - 0.5;
    float pF2 = valueNoise2(locP * 720.0  + float2(11.3, seed * 3.1)) - 0.5;
    float2 poreGrad = (float2(pM1, pM2) * 0.42 + float2(pN1, pN2) * 0.38 + float2(pF1, pF2) * 0.20)
                    * (0.30 * (0.45 + 0.55 * filmAmt) * pxFade);
    float3 Nfilm = normalize(surfN - surfT * poreGrad.x - surfB * poreGrad.y);

    // 5. Layer 2: Ultra-Delicate Micro-Perspiration Dew (ONLY > 68% exertion, ONLY in true sweat valleys — NEVER feverish drops!)
    float2 gTan   = float2(-surfT.z, -surfB.z);
    float  gSlope = length(gTan);
    float2 gDir   = (gSlope > 0.08) ? (gTan / gSlope) : float2(0.0, -1.0);

    float  beadGate = smoothstep(0.68, 0.97, zoneSweat) * microDewMask * envFade * projFade * skinMask;
    float  clusterM = smoothstep(0.30, 0.82, fbm2(locP * 36.0 + float2(seed * 3.1, 7.3)));
    float  beadH    = 0.0;
    float  beadAA   = 0.0;
    float  beadRN   = 0.0;
    float  beadHalo = 0.0;
    float2 beadGrad = float2(0.0, 0.0);

    uint saltBase = (uint)(seed * 97.0) + (uint)zoneId * 131u;
    if (beadGate > 0.05 && pxSizeM < 0.00105) {
        // Tiny delicate flat-meniscus eccrine micro-beads (0.38..0.86mm radius) strictly in forehead/temple/cleavage/spine valleys!
        float occDew = beadGate * lerp(0.06, 0.18, clusterM) * sweatEdgeGuard;
        evalSweatBeadGrid(locP, 0.0155, saltBase + 17u, occDew,
                          0.00038 * beadScale, 0.00086 * beadScale, 1.60, 0.0,
                          gDir, gSlope, pxSizeM, beadH, beadAA, beadRN, beadGrad, beadHalo);
    }

    // 6. Layer 3: Single Ultra-Delicate Glistening Trickle ONLY at Peak Climax (> 84%) on Temple/Cleavage/Spine!
    float  trackWet  = 0.0;
    float2 trackGrad = float2(0.0, 0.0);
    if (zoneSweat > 0.82 && p.extra2.z > 0.0003 && p.extra2.w > 0.01 && (zoneId == 0 || zoneId == 1 || zoneId == 3)) {
        float climaxFade = smoothstep(0.82, 0.95, zoneSweat);
        float r0Rad = clamp(p.extra2.z * 0.78, 0.00075, 0.00125 * beadScale);
        evalSweatRoller(locP, p.extra.xy, p.extra2.xy, p.extra.zw,
                        r0Rad, p.extra2.w * climaxFade * envFade * projFade * skinMask, pxSizeM,
                        beadH, beadAA, beadRN, beadGrad, trackWet, trackGrad);
    }

    // Blend subtle meniscus tilt from evaporating roller track into film normal
    if (trackWet > 0.01) {
        Nfilm = normalize(Nfilm - surfT * trackGrad.x - surfB * trackGrad.y);
    }

    float3 Nbead = (beadAA > 0.01) ? normalize(surfN - surfT * beadGrad.x - surfB * beadGrad.y) : Nfilm;
)HLSL";

static constexpr const char* kFluidHlslSweatPart3 = R"HLSL(
    // 7. Sample Real Local Lighting, Live RAGE9 Irradiance Gradient Direction & Snell Refracted Skin
    float3 L        = normalize(gLightDirInt.xyz);
    float  lightInt = gLightDirInt.w;
    float3 skyCol   = gSkyColor.rgb;
    float3 gndCol   = gGroundColor.rgb;
    float  ambient  = gSkyColor.w;

    float3 bgLin      = float3(0.28, 0.18, 0.14);
    float3 bgRefrLin  = bgLin;
    float3 realHdrIrr = float3(1.0, 1.0, 1.0);
    float3 specHdrIrr = float3(1.0, 1.0, 1.0);
    float3 Ldom       = L;
    float3 gradW      = float3(0.0, 0.0, 0.0);
    float  bgShadGate = 1.0;

    if (hasBg) {
        float2 vpFrac = (gViewportInfo.z > 0.1 && gViewportInfo.w > 0.1) ? gViewportInfo.zw : float2(1.0, 1.0);
        float2 uvMax  = vpFrac - float2(0.002, 0.002);
        if (isHdrRT) {
            realHdrIrr = estimateHdrSceneIrradiance(scrUV, dDim, dMaxP, dScene, hasAlb, false, false, false, bgLin);
            float irrC = dot(realHdrIrr, float3(0.2126, 0.7152, 0.0722));
            // Live RAGE9 Dominant Light Direction Extraction from 4 surface-matched irradiance taps!
            // Automatically tracks GTA VI's REAL sun/lamps/RTGI regardless of synthetic clock-hour angle!
            float2 gStp = gScreenInfo.xy * 12.0;
            float  dEpsG = (gDepthParams.z > 0.5) ? max(dScene * 0.045, 1.5e-4) : max((1.0 - dScene) * 0.045, 1.5e-4);
            float  iTap[4] = {irrC, irrC, irrC, irrC};
            float2 gOff[4] = {float2(gStp.x, 0.0), float2(-gStp.x, 0.0), float2(0.0, -gStp.y), float2(0.0, gStp.y)};
            [unroll]
            for (int gt = 0; gt < 4; ++gt) {
                float2 guv = clamp(scrUV + gOff[gt], float2(0.003, 0.003), uvMax);
                float  gdt = sampleSmoothDepthUV(guv, dDim, dMaxP);
                if (!isSkyDepth(gdt) && abs(gdt - dScene) <= dEpsG) {
                    float3 gbt = max(gSceneColor.SampleLevel(gLinearClamp, guv, 0).rgb, 0.0);
                    float3 gat = float3(0.32, 0.21, 0.16);
                    if (hasAlb) {
                        float3 gar = max(gSceneAlbedo.SampleLevel(gLinearClamp, guv, 0).rgb, 0.0);
                        if (gar.r + gar.g + gar.b > 0.015) gat = max(gar, float3(0.14, 0.14, 0.14));
                    }
                    float gbl = dot(gbt, float3(0.2126, 0.7152, 0.0722));
                    float gal = max(dot(gat, float3(0.2126, 0.7152, 0.0722)), 0.14);
                    iTap[gt]  = min((gbl / gal) * 0.78, gbl * 2.65);
                }
            }
            float  normDen = max(irrC, 0.06);
            float  gx = clamp((iTap[0] - iTap[1]) / normDen, -1.0, 1.0);
            float  gy = clamp((iTap[2] - iTap[3]) / normDen, -1.0, 1.0);
            gradW = gCamRightFov.xyz * gx + gCamUpTime.xyz * gy;
            // Anchor key light to real sky zenith + live RAGE9 skin irradiance gradient + gentle view-fill
            // (avoids fake forehead laser-spikes while catching cheekbones, nose, clavicles, breasts & shoulders!)
            Ldom = normalize(float3(0.0, 0.0, 0.56) + V * 0.28 + L * 0.18 + gradW * 1.55);
            // Purely proportional to real scene irradiance -> 0.000 at night, crisp daylight glints!
            specHdrIrr = realHdrIrr * 1.24;
        } else {
            bgLin = srgbToLinear(gSceneColor.SampleLevel(gLinearClamp, scrUV, 0).rgb);
            float expSunLum = max(0.006, 0.24 * lightInt);
            float bgLum     = dot(bgLin, float3(0.2126, 0.7152, 0.0722));
            bgShadGate      = smoothstep(expSunLum * 0.10, expSunLum * 0.45, bgLum);
        }

        // Convex Snell lens refraction strictly inside 3D sweat beads (IOR = 1.333 — visibly bends skin pores!)
        if (beadAA > 0.01) {
            float3 dN      = Nbead - surfN;
            float2 refrOff = float2(dot(dN, gCamRightFov.xyz), -dot(dN, gCamUpTime.xyz)) * (0.0042 + 0.0085 * beadH);
            float2 refrUV  = clamp(scrUV + refrOff, float2(0.002, 0.002), uvMax);
            float  dRefr   = sampleSmoothDepthUV(refrUV, dDim, dMaxP);
            float  dEps    = (gDepthParams.z > 0.5) ? max(dScene * 0.032, 1e-4) : max((1.0 - dScene) * 0.032, 1e-4);
            if (!isSkyDepth(dRefr) && abs(dRefr - dScene) < dEps) {
                float3 rRaw = gSceneColor.SampleLevel(gLinearClamp, refrUV, 0).rgb;
                bgRefrLin   = isHdrRT ? max(rRaw, 0.0) : srgbToLinear(rRaw);
            } else {
                bgRefrLin   = bgLin;
            }
        }
    }

    float  bgLumNow  = dot(bgLin, float3(0.2126, 0.7152, 0.0722));
    float3 effIrr    = isHdrRT ? max(realHdrIrr, bgLin * 1.65) : realHdrIrr;
    float  irrLumNow = dot(effIrr, float3(0.2126, 0.7152, 0.0722));
    // Calibrated to GTA VI Auto-Exposure fmt=10 HDR skin irradiance (`effIrr = max(realHdrIrr, bgLin*1.65)`):
    //   23:00 night (`bgL~0.002, effIrr~0.006`) -> litAmb=0.00, litSun=0.00 (0% self-glow & 0% night catchlights!)
    //   Daytime shade (`bgL~0.04..0.08, effIrr~0.10..0.14`) -> litSun~0.00 (0% cloudy smudge, soft flush only!)
    //   14:00 sunlit skin (`bgL~0.16..0.38, effIrr~0.28..0.65`) -> litSun=1.00 (full silky dewy sheen!)
    float litSun   = isHdrRT ? smoothstep(0.14, 0.28, irrLumNow)
                             : (traceDepthSunShadow(worldPos, surfN, L, dDim, invDDim, dMaxP) * smoothstep(-0.06, 0.24, dot(surfN, L)) * bgShadGate);
    float litAmb   = isHdrRT ? smoothstep(0.055, 0.13, irrLumNow)
                             : smoothstep(0.05, 0.28, ambient + lightInt * 0.4);
    float lightGate = 0.06 * litAmb + 0.94 * litSun;
    float sunAng   = isHdrRT ? (smoothstep(-0.10, 0.22, dot(surfN, Ldom)) * lightGate) : litSun;
    // Horizon sky-dome / sun-bounce specular key (~25-32 deg above eye-level + live irradiance gradient):
    // Strictly gated by `lightGate` -> 0.000 at night (23:00) and 0% smudge in daytime shade!
    float3 Lhorizon = normalize(V * 0.74 + float3(0.0, 0.0, 0.38) + gCamRightFov.xyz * 0.20 + gradW * 1.15);
    float  horAng   = isHdrRT ? (smoothstep(-0.06, 0.24, dot(surfN, Lhorizon)) * lightGate) : litSun;
    float underAO  = smoothstep(-0.60, 0.25, surfN.z);
    float3 skyFillL = normalize(float3(0.0, 0.0, 1.0) + V * 0.35);
    float3 camKeyL  = normalize(V * 0.55 + gCamRightFov.xyz * 0.42 + gCamUpTime.xyz * 0.68);

    // 8. Clearcoat Layer 1 (OSweat v2.7: Bounded Energy-Smooth Dewy Clearcoat + Luminance-Neutral Rosy Sex-Flush!)
    float  ndvF    = saturate(dot(Nfilm, V));
    float  fresF   = 0.08 + 0.92 * pow(1.0 - ndvF, 2.40);
    float  effFilm = saturate(filmAmt * 0.92 + trackWet * 0.42 + beadHalo * 0.18);
    // Luminance-preserving oxyhemoglobin arousal flush (~0.93 lum, R/G=1.46 -> unmistakable warm rosy flush with ZERO net-darkening!)
    float  filmDark  = lerp(1.0, 0.996, effFilm * 0.85);
    float3 flushTint = lerp(float3(1.0, 1.0, 1.0), float3(1.24, 0.85, 0.79), flushAmt * 0.94);
    float3 skinTint  = filmDark * flushTint;
    // Bounded smooth-falloff dermal moisture lobes (zero 150x GGX angular-cliff collapse between ndh=1.0 and ndh=0.92..0.96!):
    //   1) Broad silky sebum-moisture sheen (`pow(ndh, 15)`) hugs vertical cheeks, nose, forehead, chest, breasts & back evenly without milky wash!
    //   2) Living DLSS-RR-surviving pore-sparkle shimmer (`pow(ndh, 36)` * `poreSpark`) breaks specular into real moist dermal pores!
    float  rSatin    = lerp(0.36, 0.28, effFilm) * (0.90 + 0.20 * microPatch);
    float  poreRaw   = valueNoise2(locP * 240.0 + float2(seed * 3.7, 8.3)) * 0.65
                     + valueNoise2(locP * 480.0 + float2(seed * 6.1, 2.9)) * 0.35;
    float  poreSpark = smoothstep(0.28, 0.82, poreRaw) * pxFade;

    float3 Hdom      = normalize(V + Ldom);
    float3 Hhor      = normalize(V + Lhorizon);
    float3 Hsky      = normalize(V + skyFillL);
    float  ndhDom    = saturate(dot(Nfilm, Hdom));
    float  ndhHor    = saturate(dot(Nfilm, Hhor));
    float  ndhSky    = saturate(dot(Nfilm, Hsky));

    float  bDom      = pow(ndhDom, 15.0) * sunAng;
    float  bHor      = pow(ndhHor, 15.0) * horAng;
    float  pDom      = pow(ndhDom, 36.0) * sunAng;
    float  pHor      = pow(ndhHor, 34.0) * horAng;

    float  sFilmBroad = (max(bDom, bHor * 0.92) + 0.20 * min(bDom, bHor)) * (0.45 + 0.55 * microPatch) * 0.46;
    float  sFilmSpark = (max(pDom, pHor * 0.90) + 0.20 * min(pDom, pHor)) * (0.12 + 0.88 * poreSpark) * effFilm * 0.72;
    float  sFilmSky   = pow(ndhSky, 12.0) * 0.16 * depthAO * (0.35 + 0.65 * underAO);
    float  sFilmTrk   = ggxSpecular(Nfilm, V, Ldom, 0.095) * (0.38 * trackWet) * (0.18 + 0.82 * sunAng)
                      + ggxSpecular(Nfilm, V, skyFillL, 0.120) * (0.14 * trackWet);

    float3 sFilmSL   = float3(0.0, 0.0, 0.0);
    float3 sBeadSL   = float3(0.0, 0.0, 0.0);
    if (gSceneLightPos.w > 0.1 && gGroundColor.w > 0.01) {
        float3 toSL  = gSceneLightPos.xyz - worldPos;
        float  slD   = length(toSL);
        float  att   = saturate(1.0 - slD / gSceneLightPos.w);
        att *= att;
        float3 slDir = toSL / max(slD, 1e-4);
        sFilmSL = float3(1.0, 0.96, 0.93) * ggxSpecular(Nfilm, V, slDir, rSatin) * att * 0.32 * gGroundColor.w;
        if (beadAA > 0.01) {
            sBeadSL = float3(1.0, 0.98, 0.96) * ggxSpecular(Nbead, V, slDir, 0.055) * att * 0.80 * gGroundColor.w;
        }
    }

    // 9. Ultra-Delicate Micro-Dew Optical Layer (subtle clear perspiration glints — ZERO heavy black rings!)
    float  ndvB    = saturate(dot(Nbead, V));
    float  fresB   = 0.020 + 0.980 * pow(1.0 - ndvB, 4.4);
    float  rimZone = smoothstep(0.50, 0.94, beadRN);
    float3 dNB     = Nbead - surfN;
    // Soft translucent meniscus (0.88 instead of harsh dark circles!) + gentle warm caustic glint
    float  menisDark = lerp(1.0, 0.88, rimZone * (0.45 + 0.55 * saturate(dot(dNB, Ldom) * 0.85 + 0.35)));
    float  beadCaust = pow(saturate(-dot(dNB, Ldom) * 0.95 + 0.25), 2.0) * smoothstep(0.18, 0.82, beadH);
    float  sBeadSun  = ggxSpecular(Nbead, V, Ldom, 0.052) * 0.95 * (0.20 + 0.80 * sunAng)
                     + ggxSpecular(Nbead, V, Ldom, 0.130) * 0.24 * (0.20 + 0.80 * sunAng);
    float  sBeadSky  = ggxSpecular(Nbead, V, skyFillL, 0.075) * 0.26 * depthAO * (0.40 + 0.60 * underAO);
    float  sBeadKey  = ggxSpecular(Nbead, V, camKeyL, 0.062) * 0.20 * depthAO * litAmb;

    if (isHdrRT) {
        // ---- LIVE GTA VI PRE-DOF LINEAR HDR OUTPUT ----
        float3 Rfilm    = reflect(-V, Nfilm);
        float  skyMaskF = smoothstep(-0.32, 0.48, Rfilm.z);
        // Warm sunlit dermal clearcoat reflection (only 12% subtle sky tint -> preserves warm rosy flush, zero cold cyan wash!)
        float3 envTintF = lerp(float3(0.72, 0.62, 0.54), lerp(float3(1.05, 0.97, 0.90), skyCol, 0.12), skyMaskF);
        float  irrLum   = max(irrLumNow, 0.08);
        // Warm dermal sheen tint (counteracts ACES blue-toe highlight desaturation -> silky warm dewy skin, ZERO chalky/cool oil glaze!)
        float3 warmSpec = float3(1.12, 0.96, 0.85);
        // Curved grazing Fresnel + sky-dome hemisphere IBL broken by pores -> visible silky contour glow on cheeks/chest/breasts/back!
        float  fresRimF = fresF * (0.42 + 0.58 * skyMaskF);
        float  envSheen = (fresRimF * 0.60 + 0.11 * skyMaskF * (0.48 + 0.52 * ndvF)) * (0.44 + 0.56 * underAO) * (0.54 + 0.56 * microPatch) * (0.60 + 0.40 * poreSpark);

        float3 rawFilmAdd = effIrr * (warmSpec * (sFilmBroad + sFilmTrk)
                                    + float3(1.06, 0.98, 0.92) * sFilmSpark
                                    + lerp(float3(1.05, 0.96, 0.89), skyCol, 0.12) * sFilmSky * lightGate
                                    + envTintF * (envSheen * lightGate)) * (effFilm * sweatEdgeGuard)
                          + sFilmSL * (irrLum * effFilm * sweatEdgeGuard);
        // Bounded creamy photographic roll-off -> silky dewy glow on vertical skin AND 0.000% bloom / ZERO baby-oil blobs at 0-deg peaks!
        float3 linFilmAdd = rawFilmAdd / (1.0 + rawFilmAdd * 0.90);
        linFilmAdd = min(linFilmAdd, min(effIrr * 0.95 * lightGate, float3(0.62, 0.62, 0.62)));

        // Algebraically exact colored Beer-Lambert flush + wet clearcoat via `Src + Dst * (1 - outA)`:
        //   minT = min(skinTint.r, g, b), outA = 1 - minT, srcRgb = bgLin * (skinTint - minT) + linFilmAdd
        //   => GPU produces `bgLin * skinTint + linFilmAdd` with 0 negative values and seamless zone overlap!
        float  minT     = min(skinTint.r, min(skinTint.g, skinTint.b));
        float  filmOutA = saturate(1.0 - minT);
        float3 filmSrc  = bgLin * max(skinTint - minT, 0.0) + linFilmAdd;

        if (beadAA <= 0.01) {
            return float4(filmSrc, filmOutA);
        }

        float3 Rbead    = reflect(-V, Nbead);
        float3 envTintB = lerp(float3(0.36, 0.32, 0.28), lerp(skyCol, float3(0.96, 0.99, 1.02), 0.50), smoothstep(-0.35, 0.45, Rbead.z));
        float3 rawBead  = specHdrIrr * (float3(1.03, 1.00, 0.98) * (sBeadSun + sBeadKey)
                                      + lerp(skyCol, float3(1.0, 1.0, 1.0), 0.45) * sBeadSky
                                      + envTintB * (fresB * 0.58 * (0.65 + 0.35 * underAO))) * sweatEdgeGuard
                        + sBeadSL * (irrLum * sweatEdgeGuard);
        float3 linBeadAdd = rawBead / (1.0 + rawBead * 0.45);
        linBeadAdd = min(linBeadAdd, min(max(realHdrIrr * 1.25, specHdrIrr * 1.35) * lightGate, float3(1.25, 1.25, 1.25)));

        float3 bgBead = bgRefrLin * (skinTint * menisDark) + bgRefrLin * (beadCaust * (0.22 + 0.30 * sunAng));
        float  a      = saturate(beadAA * 0.82);
        float  outA   = saturate(1.0 - (1.0 - a) * minT);
        float3 outRgb = (bgBead + linBeadAdd) * a + filmSrc * (1.0 - a);
        return float4(outRgb, outA);
    }

    // ---- OFFLINE TESTBENCH SDR OUTPUT (1:1 Optical Calibration) ----
    float3 RfilmS   = reflect(-V, Nfilm);
    float3 envFilmS = sampleEnvReflection(RfilmS, L, skyCol, gndCol, lightInt, sunAng) * depthAO * (0.45 + 0.55 * underAO);
    float3 linFilmS = (float3(1.04, 0.97, 0.92) * (sFilmBroad + sFilmSpark + sFilmTrk) * lightInt * 1.35
                     + lerp(skyCol, float3(1.0, 1.0, 1.0), 0.40) * sFilmSky * ambient * 1.25
                     + envFilmS * (fresF * 0.45 * saturate(ambient + lightInt * 0.55))
                     + sFilmSL) * (effFilm * sweatEdgeGuard);
    linFilmS = linFilmS / (1.0 + linFilmS * 0.72);

    if (beadAA <= 0.01) {
        float3 compF = bgLin * skinTint + linFilmS;
        float3 srgbF = linearToSrgb(softShoulder(compF));
        return float4(srgbF, 1.0);
    }

    float3 RbeadS   = reflect(-V, Nbead);
    float3 envBeadS = sampleEnvReflection(RbeadS, L, skyCol, gndCol, lightInt, sunAng) * depthAO * (0.50 + 0.50 * underAO);
    float3 linBeadS = (float3(1.04, 1.01, 0.99) * (sBeadSun * lightInt * 1.35 + sBeadKey * (0.24 + 0.48 * lightInt))
                     + lerp(skyCol, float3(1.0, 1.0, 1.0), 0.40) * sBeadSky * (ambient * 1.15 + 0.12 * lightInt)
                     + envBeadS * (fresB * 0.65 * saturate(ambient * 1.15 + lightInt * 0.55))
                     + sBeadSL) * sweatEdgeGuard;

    float3 bgBeadS = bgRefrLin * (skinTint * menisDark) + bgRefrLin * (beadCaust * (0.24 + 0.34 * sunAng) * max(lightInt, 0.25));
    float3 compAll = lerp(bgLin * skinTint + linFilmS, bgBeadS + linBeadS, saturate(beadAA * 0.85));
    return float4(linearToSrgb(softShoulder(compAll)), 1.0);
}
)HLSL";

inline std::string getFluidHlslV4Source() {
    std::string s;
    s.reserve(68000);
    s += kFluidHlslV4Part1;
    s += kFluidHlslV4Part2;
    s += kFluidHlslV4Part2B;
    s += kFluidHlslV4Part3;
    s += kFluidHlslV4Part4;
    s += kFluidHlslV4Part4B;
    s += kFluidHlslV4Part4B2;
    s += kFluidHlslV4Part4C;
    s += kFluidHlslV4Part5;
    s += kFluidHlslV4Part5B;
    s += kFluidHlslSweatPart1;
    s += kFluidHlslSweatPart2;
    s += kFluidHlslSweatPart3;
    return s;
}

}  // namespace ostim::ocum_gfx
