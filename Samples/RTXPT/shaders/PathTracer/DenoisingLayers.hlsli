#ifndef __DENOISING_LAYERS_HLSLI__
#define __DENOISING_LAYERS_HLSLI__

#include "Config.h"
#include "PathTracerShared.h"
#include "DenoisingHitDistance.hlsli"

#ifndef RTXPT_HYBRID_DENOISING_LAYERS
#    define RTXPT_HYBRID_DENOISING_LAYERS 0
#endif

#if !defined(__cplusplus)
#    include "PathState.hlsli"
#endif

static const uint cDenoisingLayerMaxVertexIndex   = 15;
static const uint cDenoisingLayerInvalidBranchID  = 0xFFFFFFFF;
static const uint cDenoisingLayerEnqueuedBranchID = 0xFFFFFFFE;
static const uint cDenoisingLayerJustStartedID    = 0;
// DenoisingLayersHeader slices 4 and 5: the interior list slots of Build's path where it reached the surface of layer
// 0 (slices 0 to 2 hold the branch IDs, 3 the first hit length and dominant layer; kDenoisingLayersHeaderPlaneCount in
// RTXPTRenderTargets.cpp counts them).
static const uint cDenoisingLayersHeaderBaseInteriorListSlice = 4;

// DenoisingLayer::PreviousVirtualPosition.w: the path of the layer has a valid correspondence to the previous frame; or
// its motion is not supported, while its surfaces may still look alike; or a surface along it has no correspondence.
static const float kLayerHistoryValid       = 1.0;
static const float kLayerHistoryUnsupported = 0.0;
static const float kLayerHistoryLostSurface = -1.0;

uint DenoisingLayersAdvanceBranchID(const uint prevStableBranchID, const uint deltaLobeID);
uint DenoisingLayersGetParentLobeID(const uint stableBranchID);
uint DenoisingLayersVertexIndexFromBranchID(const uint stableBranchID);
bool DenoisingLayerIsOnPlane(const uint planeBranchID, const uint vertexBranchID);
bool DenoisingLayerIsOnStablePath(const uint planeBranchID, const uint planeVertexIndex, const uint vertexBranchID, const uint vertexIndex);
bool DenoisingLayerIsOnStablePath(const uint planeBranchID, const uint vertexBranchID);
float3 DenoisingLayerDebugVizColor(const uint planeIndex);

#if !defined(__cplusplus)
static const float kSpecHeuristicBoost = 1.0f;
#endif

struct DenoisingLayer
{
    float3 RayOrigin;
    float  LastRayTCurrent;
    float3 RayDir;
    float  SceneLength;
    uint3  PackedThpAndMVs; // fp16 throughput and virtual world-space motion
    uint   VertexIndexAndRoughness;
    uint3  DenoiserPackedBSDFEstimate;
    uint   PackedNormal;
    uint2  PackedNoisyRadianceAndSpecAvg;
    uint   FlagsAndVertexIndex;
    uint   PackedCounters;
    // Final layer: xyz is the previous virtual surface, w is the correspondence of the path (kLayerHistory*).
    // Enqueued exploration: stores the extra Build payload containing the previous reflection plane.
    float4 PreviousVirtualPosition;
    DenoisingHitDistance HitDistance;

#if !defined(__cplusplus)
    bool IsEmpty() { return (VertexIndexAndRoughness >> 16) == 0; }
    bool HasValidHistory() { return PreviousVirtualPosition.w > 0.0; }
    bool HasLostSurface() { return PreviousVirtualPosition.w == kLayerHistoryLostSurface; }
    float3 GetNormal() { return OctToNDirUnorm32(PackedNormal); }
    float GetRoughness() { return f16tof32(VertexIndexAndRoughness & 0xffff); }
    float3 GetNoisyRadiance() { return Fp16ToFp32(PackedNoisyRadianceAndSpecAvg).xyz; }
    float4 GetNoisyRadianceAndSpecRA() { return Fp16ToFp32(PackedNoisyRadianceAndSpecAvg); }
    void GetThpAndWorldMotionVector(out float3 thp, out float3 toPrevPosW) { UnpackTwoFp32ToFp16(PackedThpAndMVs, thp, toPrevPosW); }
    float3 GetWorldMotionVector() { float3 thp, motion; GetThpAndWorldMotionVector(thp, motion); return motion; }

    float3 GetNoisyDiffRadiance()
    {
        float4 l        = Fp16ToFp32(PackedNoisyRadianceAndSpecAvg);
        float  totalAvg = Average(l.rgb);
        return l.rgb * saturate(1.0 - (l.a * kSpecHeuristicBoost) / (totalAvg + 1e-12)).xxx;
    }

    float3 GetNoisySpecRadiance()
    {
        float4 l        = Fp16ToFp32(PackedNoisyRadianceAndSpecAvg);
        float  totalAvg = Average(l.rgb);
        return l.rgb * saturate((l.a * kSpecHeuristicBoost) / (totalAvg + 1e-12)).xxx;
    }
#endif

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    void PackCustomPayload(const uint4 packed[6]);
    void UnpackCustomPayload(inout uint4 packed[6]);
#endif
};

#if !defined(__cplusplus)
#    if RTXPT_HYBRID_DENOISING_LAYERS
// PixelToAddress stays in logical, Morton-ordered pixels. Only the storage boundary uses
// uint4 indices. See ComputeRTXPTLayerBufferLayout for the allocation in the render targets.
typedef uint4 DenoisingLayerElement;
static const uint kLayerTilePixels      = RTXPT_GENERIC_TS_TILE_SIZE * RTXPT_GENERIC_TS_TILE_SIZE;
static const uint kBaseLayerBlockCount  = 8u;
static const uint kUpperLayerBlockCount = 6u;

// Block indices within a record. Upper layers have no replay ray and keep their hit distances in its place.
static const uint kLayerBlockRayOrigin        = 0u; // layer 0 only
static const uint kLayerBlockRayDir           = 1u; // layer 0 only
static const uint kLayerBlockSurface          = 2u;
static const uint kLayerBlockMaterial         = 3u;
static const uint kLayerBlockRadiance         = 4u;
static const uint kLayerBlockVirtualPosition  = 5u;
static const uint kBaseLayerBlockHitDistance  = 6u; // two blocks
static const uint kUpperLayerBlockHitDistance = 0u; // two blocks

uint DenoisingLayerBlockIndex(uint address, uint planeStride, uint block)
{
    // Plane zero groups each field across an 8x8 tile. Upper planes keep each record contiguous.
    if (address < planeStride)
        return (address / kLayerTilePixels * kBaseLayerBlockCount + block) * kLayerTilePixels + address % kLayerTilePixels;
    return planeStride * kBaseLayerBlockCount + (address - planeStride) * kUpperLayerBlockCount + block;
}
#    else
typedef DenoisingLayer DenoisingLayerElement;
#    endif

uint3 LoadDenoisingLayerBSDF(RWStructuredBuffer<DenoisingLayerElement> layers, uint address, uint planeStride)
{
#    if RTXPT_HYBRID_DENOISING_LAYERS
    return layers[DenoisingLayerBlockIndex(address, planeStride, kLayerBlockMaterial)].xyz;
#    else
    return layers[address].DenoiserPackedBSDFEstimate;
#    endif
}
#endif

struct DenoisingLayersContext
{
#if !defined(__cplusplus)
    RWTexture2D<float4>             StableRadianceUAV;
    RWTexture2DArray<uint>          DenoisingLayersHeaderUAV;
    RWStructuredBuffer<DenoisingLayerElement> DenoisingLayersUAV;
    PathTracerConstants             PTConstants;

    static DenoisingLayersContext make(RWTexture2DArray<uint> denoisingLayersHeaderUAV,
                                    RWStructuredBuffer<DenoisingLayerElement> denoisingLayersUAV,
                                    RWTexture2D<float4> stableRadianceUAV,
                                    PathTracerConstants ptConstants)
    {
        DenoisingLayersContext ret;
        ret.DenoisingLayersHeaderUAV = denoisingLayersHeaderUAV;
        ret.DenoisingLayersUAV       = denoisingLayersUAV;
        ret.StableRadianceUAV     = stableRadianceUAV;
        ret.PTConstants           = ptConstants;
        return ret;
    }

    static uint ComputeDominantAddress(uint2 pixelPos,
                                       RWTexture2DArray<uint> denoisingLayersHeaderUAV,
                                       RWStructuredBuffer<DenoisingLayerElement> denoisingLayersUAV,
                                       RWTexture2D<float4> stableRadianceUAV,
                                       PathTracerConstants ptConstants)
    {
        DenoisingLayersContext denoisingLayers = DenoisingLayersContext::make(
            denoisingLayersHeaderUAV, denoisingLayersUAV, stableRadianceUAV, ptConstants);
        uint dominantDenoisingLayerIndex = denoisingLayers.LoadDominantIndex(pixelPos);
        return denoisingLayers.PixelToAddress(pixelPos, dominantDenoisingLayerIndex);
    }

    uint PixelToAddress(uint2 pixelPos, uint planeIndex)
    {
        return GenericTSPixelToAddress(pixelPos,
                                       planeIndex,
                                       PTConstants.genericTSLineStride,
                                       PTConstants.genericTSPlaneStride);
    }

    uint PixelToAddress(uint2 pixelPos) { return PixelToAddress(pixelPos, 0); }

#if RTXPT_HYBRID_DENOISING_LAYERS
    uint GetBlockIndex(uint address, uint block)
    {
        return DenoisingLayerBlockIndex(address, PTConstants.genericTSPlaneStride, block);
    }

    // FILL replays only plane zero. After BUILD consumes an upper plane's exploration payload,
    // its first two blocks can hold the full FP32 hit distances and 32-bit counters instead.
    uint GetHitDistanceBlock(uint address)
    {
        return address < PTConstants.genericTSPlaneStride ? kBaseLayerBlockHitDistance : kUpperLayerBlockHitDistance;
    }
#endif

    DenoisingHitDistance LoadHitDistance(uint address)
    {
#if RTXPT_HYBRID_DENOISING_LAYERS
        const uint first = GetHitDistanceBlock(address);
        uint4 a = DenoisingLayersUAV[GetBlockIndex(address, first)];
        uint4 b = DenoisingLayersUAV[GetBlockIndex(address, first + 1u)];
        DenoisingHitDistance d;
        d.DiffuseDistance  = asfloat(a.x);
        d.SpecularDistance = asfloat(a.y);
        d.DiffuseSamples   = a.z;
        d.SpecularSamples  = a.w;
        d.PendingDistance  = asfloat(b.x);
        d.PendingLobe      = b.y;
        d.Flags            = b.z;
        d.Padding          = b.w;
        return d;
#else
        return DenoisingLayersUAV[address].HitDistance;
#endif
    }

    void StoreHitDistance(uint address, DenoisingHitDistance d)
    {
#if RTXPT_HYBRID_DENOISING_LAYERS
        const uint first = GetHitDistanceBlock(address);
        DenoisingLayersUAV[GetBlockIndex(address, first)]      = uint4(asuint(d.DiffuseDistance), asuint(d.SpecularDistance), d.DiffuseSamples, d.SpecularSamples);
        DenoisingLayersUAV[GetBlockIndex(address, first + 1u)] = uint4(asuint(d.PendingDistance), d.PendingLobe, d.Flags, d.Padding);
#else
        DenoisingLayersUAV[address].HitDistance = d;
#endif
    }

    uint2 LoadPackedRadiance(uint address)
    {
#if RTXPT_HYBRID_DENOISING_LAYERS
        return DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRadiance)].xy;
#else
        return DenoisingLayersUAV[address].PackedNoisyRadianceAndSpecAvg;
#endif
    }

    void StorePackedRadiance(uint address, uint2 packedRadiance)
    {
#if RTXPT_HYBRID_DENOISING_LAYERS
        DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRadiance)].xy = packedRadiance;
#else
        DenoisingLayersUAV[address].PackedNoisyRadianceAndSpecAvg = packedRadiance;
#endif
    }

    DenoisingLayer LoadDenoisingLayer(const uint2 pixelPos, const uint planeIndex)
    {
        uint address = PixelToAddress(pixelPos, planeIndex);
#if RTXPT_HYBRID_DENOISING_LAYERS
        DenoisingLayer sp = (DenoisingLayer)0;
        uint4 surface  = DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockSurface)];
        uint4 material = DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockMaterial)];
        uint4 radiance = DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRadiance)];
        if (planeIndex == 0u)
        {
            float4 origin = asfloat(DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRayOrigin)]);
            float4 ray    = asfloat(DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRayDir)]);
            sp.RayOrigin           = origin.xyz;
            sp.LastRayTCurrent     = origin.w;
            sp.RayDir              = ray.xyz;
            sp.SceneLength         = ray.w;
            sp.FlagsAndVertexIndex = radiance.z;
            sp.PackedCounters      = radiance.w;
        }
        else
        {
            sp.SceneLength = asfloat(radiance.z);
        }
        sp.PackedThpAndMVs               = surface.xyz;
        sp.VertexIndexAndRoughness       = surface.w;
        sp.DenoiserPackedBSDFEstimate    = material.xyz;
        sp.PackedNormal                  = material.w;
        sp.PackedNoisyRadianceAndSpecAvg = radiance.xy;
        sp.PreviousVirtualPosition       = asfloat(DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockVirtualPosition)]);
        sp.HitDistance                   = LoadHitDistance(address);
        return sp;
#else
        return DenoisingLayersUAV[address];
#endif
    }

    uint GetBranchID(const uint2 pixelPos, const uint planeIndex)
    {
        return DenoisingLayersHeaderUAV[uint3(pixelPos, planeIndex)];
    }

    void SetBranchID(const uint2 pixelPos, const uint planeIndex, uint stableBranchID)
    {
        DenoisingLayersHeaderUAV[uint3(pixelPos, planeIndex)] = stableBranchID;
    }

    static void UnpackDenoisingLayer(const DenoisingLayer sp,
                                  out uint vertexIndex,
                                  out float3 rayOrigin,
                                  out float3 rayDir,
                                  out float sceneLength,
                                  out float3 thp,
                                  out float3 motionVectors)
    {
        vertexIndex = sp.VertexIndexAndRoughness >> 16;
        rayOrigin   = sp.RayOrigin;
        sceneLength = sp.SceneLength;
        rayDir      = sp.RayDir;
        UnpackTwoFp32ToFp16(sp.PackedThpAndMVs, thp, motionVectors);
    }

    void LoadDenoisingLayer(const uint2 pixelPos,
                         const uint planeIndex,
                         out uint vertexIndex,
                         out float3 rayOrigin,
                         out float3 rayDir,
                         out uint stableBranchID,
                         out float sceneLength,
                         out float3 thp,
                         out float3 motionVectors)
    {
        stableBranchID = GetBranchID(pixelPos, planeIndex);
        UnpackDenoisingLayer(LoadDenoisingLayer(pixelPos, planeIndex),
                          vertexIndex,
                          rayOrigin,
                          rayDir,
                          sceneLength,
                          thp,
                          motionVectors);
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    void StoreStableRadiance(uint2 pixelPos, float3 radiance)
    {
        StableRadianceUAV[pixelPos] = float4(clamp(radiance, 0.xxx, HLF_MAX.xxx), 0.0);
    }

    void AccumulateStableRadiance(uint2 pixelPos, float3 radiance)
    {
        StableRadianceUAV[pixelPos].xyz += radiance;
    }
#endif

    float3 LoadStableRadiance(uint2 pixelPos) { return StableRadianceUAV[pixelPos].xyz; }

    void StoreFirstHitRayLengthAndClearDominantToZero(uint2 pixelPos, float length)
    {
        DenoisingLayersHeaderUAV[uint3(pixelPos, 3)] = asuint(min(kMaxRayTravel, length)) & 0xFFFFFFFC;
    }

    float LoadFirstHitRayLength(uint2 pixelPos)
    {
        return asfloat(DenoisingLayersHeaderUAV[uint3(pixelPos, 3)] & 0xFFFFFFFC);
    }

    void StoreDominantIndex(uint2 pixelPos, uint index)
    {
        DenoisingLayersHeaderUAV[uint3(pixelPos, 3)] =
            (DenoisingLayersHeaderUAV[uint3(pixelPos, 3)] & 0xFFFFFFFC) | (0x3 & index);
    }

    uint LoadDominantIndex(uint2 pixelPos)
    {
        return DenoisingLayersHeaderUAV[uint3(pixelPos, 3)] & 0x3;
    }

    // The interior list of Build's ray to the surface of layer 0: the camera's media as the dielectric boundaries Build
    // rejected on the way changed them. Fill replays that ray inside them (FirstHitFromVBuffer).
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    void StoreBaseInteriorList(uint2 pixelPos, uint2 slots)
    {
        DenoisingLayersHeaderUAV[uint3(pixelPos, cDenoisingLayersHeaderBaseInteriorListSlice)]      = slots.x;
        DenoisingLayersHeaderUAV[uint3(pixelPos, cDenoisingLayersHeaderBaseInteriorListSlice + 1u)] = slots.y;
    }
#endif

    uint2 LoadBaseInteriorList(uint2 pixelPos)
    {
        return uint2(DenoisingLayersHeaderUAV[uint3(pixelPos, cDenoisingLayersHeaderBaseInteriorListSlice)],
                     DenoisingLayersHeaderUAV[uint3(pixelPos, cDenoisingLayersHeaderBaseInteriorListSlice + 1u)]);
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    void StoreDenoisingLayer(const uint2 pixelPos,
                          const uint planeIndex,
                          const uint vertexIndex,
                          const float3 rayOrigin,
                          const float3 rayDir,
                          const uint stableBranchID,
                          const float sceneLength,
                          const float rayTCurrent,
                          const float3 thp,
                          const float3 motionVectors,
                          const float roughness,
                          const float3 worldNormal,
                          const float3 diffBSDFEstimate,
                          const float3 specBSDFEstimate,
                          bool dominantSP,
                          uint flagsAndVertexIndex,
                          uint packedCounters,
                          float4 previousVirtualPosition)
    {
        uint address = PixelToAddress(pixelPos, planeIndex);
        DenoisingLayer sp;
        sp.RayOrigin               = rayOrigin;
        sp.RayDir                  = rayDir;
        sp.SceneLength             = sceneLength;
        sp.VertexIndexAndRoughness = (vertexIndex << 16) | f32tof16(roughness);
        sp.PackedThpAndMVs         = PackTwoFp32ToFp16(thp, motionVectors);

        const float kNRDMaxReflectance = 6.5504e+4F;
        // Each denoiser applies its own reflectance floor when preparing guides.
        const float3 fullDiffBSDFEstimate = clamp(diffBSDFEstimate, 0.0.xxx, kNRDMaxReflectance.xxx);
        const float3 fullSpecBSDFEstimate = clamp(specBSDFEstimate, 0.0.xxx, kNRDMaxReflectance.xxx);

        // Shared NRD/RR material guides: directional BSDF estimates, without path
        // throughput or exposure. RR mixes planes later in DLSSRRDenoiserPrepareInputs.
        sp.DenoiserPackedBSDFEstimate    = PackTwoFp32ToFp16(fullDiffBSDFEstimate, fullSpecBSDFEstimate);
        sp.PackedNormal                  = NDirToOctUnorm32(worldNormal);
        sp.PackedNoisyRadianceAndSpecAvg = Fp32ToFp16(float4(0, 0, 0, 0));
        sp.LastRayTCurrent               = rayTCurrent;
        sp.FlagsAndVertexIndex           = flagsAndVertexIndex;
        sp.PackedCounters                = packedCounters;
        sp.PreviousVirtualPosition        = previousVirtualPosition;
        sp.HitDistance                    = (DenoisingHitDistance)0;
#if RTXPT_HYBRID_DENOISING_LAYERS
        // The zw components of the radiance block. Committing a new sample must only write xy.
        uint2 radianceExtra;
        if (planeIndex == 0u)
        {
            DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRayOrigin)] = asuint(float4(sp.RayOrigin, sp.LastRayTCurrent));
            DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRayDir)]    = asuint(float4(sp.RayDir, sp.SceneLength));
            radianceExtra = uint2(sp.FlagsAndVertexIndex, sp.PackedCounters);
        }
        else
        {
            // Upper planes still need scene length for virtual motion, NRD and RR.
            radianceExtra = uint2(asuint(sp.SceneLength), 0u);
        }
        DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockSurface)]         = uint4(sp.PackedThpAndMVs, sp.VertexIndexAndRoughness);
        DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockMaterial)]        = uint4(sp.DenoiserPackedBSDFEstimate, sp.PackedNormal);
        DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockRadiance)]        = uint4(sp.PackedNoisyRadianceAndSpecAvg, radianceExtra);
        DenoisingLayersUAV[GetBlockIndex(address, kLayerBlockVirtualPosition)] = asuint(sp.PreviousVirtualPosition);
        StoreHitDistance(address, sp.HitDistance);
#else
        DenoisingLayersUAV[address] = sp;
#endif
        SetBranchID(pixelPos, planeIndex, stableBranchID);

        if (dominantSP && planeIndex != 0)
            StoreDominantIndex(pixelPos, planeIndex);
    }

    void StoreExplorationStart(uint2 pixelPos, uint planeIndex, const uint4 pathPayload[6])
    {
        uint address = PixelToAddress(pixelPos, planeIndex);
#if RTXPT_HYBRID_DENOISING_LAYERS
        [unroll] for (uint i = 0; i < kUpperLayerBlockCount; ++i)
            DenoisingLayersUAV[GetBlockIndex(address, i)] = pathPayload[i];
#else
        DenoisingLayer sp;
        sp.PackCustomPayload(pathPayload);
        sp.HitDistance = (DenoisingHitDistance)0;
        DenoisingLayersUAV[address] = sp;
#endif
        SetBranchID(pixelPos, planeIndex, cDenoisingLayerEnqueuedBranchID);
    }

    void ExplorationStart(uint2 pixelPos, uint planeIndex, inout uint4 pathPayload[6])
    {
        uint address = PixelToAddress(pixelPos, planeIndex);
#if RTXPT_HYBRID_DENOISING_LAYERS
        [unroll] for (uint i = 0; i < kUpperLayerBlockCount; ++i)
            pathPayload[i] = DenoisingLayersUAV[GetBlockIndex(address, i)];
#else
        DenoisingLayer sp = DenoisingLayersUAV[address];
        sp.UnpackCustomPayload(pathPayload);
#endif
        SetBranchID(pixelPos, planeIndex, cDenoisingLayerJustStartedID);
    }

    int FindNextToExplore(uint2 pixelPos, uint fromPlane)
    {
        for (int i = fromPlane; i < cDenoisingLayerCount; i++)
            if (GetBranchID(pixelPos, i) == cDenoisingLayerEnqueuedBranchID)
                return i;
        return -1;
    }

    // availablePlanes is a list of packed indices (AppendPackedIndex).
    void GetAvailableEmptyPlanes(const uint2 pixelPos, out int availableCount, out uint availablePlanes)
    {
        availableCount  = 0;
        availablePlanes = 0u;
        for (int i = 1; i < min(PTConstants.GetActiveDenoisingLayerCount(), cDenoisingLayerCount); i++)
            if (GetBranchID(pixelPos, i) == cDenoisingLayerInvalidBranchID)
                AppendPackedIndex(availablePlanes, availableCount, uint(i));
    }
#endif

    void StartPixel(uint2 pixelPos)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        StoreStableRadiance(pixelPos, 0.xxx);
        DenoisingLayersHeaderUAV[uint3(pixelPos, 0)] = cDenoisingLayerInvalidBranchID;
        DenoisingLayersHeaderUAV[uint3(pixelPos, 1)] = cDenoisingLayerInvalidBranchID;
        DenoisingLayersHeaderUAV[uint3(pixelPos, 2)] = cDenoisingLayerInvalidBranchID;
#elif PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        // Samples are dispatched serially. Keep aggregates, but discard any continuation
        // cancelled by roulette/termination in the preceding sample.
        for (uint planeIndex = 0; planeIndex < min(PTConstants.GetActiveDenoisingLayerCount(), cDenoisingLayerCount); ++planeIndex)
        {
            if (GetBranchID(pixelPos, planeIndex) == cDenoisingLayerInvalidBranchID)
                continue;
            const uint address = PixelToAddress(pixelPos, planeIndex);
            DenoisingHitDistance distance = LoadHitDistance(address);
            distance.Begin(0u);
            StoreHitDistance(address, distance);
        }
#endif
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
    void BeginHitDistance(const PathState path, uint lobe)
    {
        const uint address = PixelToAddress(path.GetPixelPos(), path.getDenoisingLayerIndex());
        DenoisingHitDistance distance = LoadHitDistance(address);
        distance.Begin(lobe);
        StoreHitDistance(address, distance);
    }

    void AddHitDistanceSegment(const PathState path, float rayTCurrent)
    {
        const uint address = PixelToAddress(path.GetPixelPos(), path.getDenoisingLayerIndex());
        DenoisingHitDistance distance = LoadHitDistance(address);
        if (distance.PendingLobe == 0u)
            return;
        distance.AddSegment(rayTCurrent);
        StoreHitDistance(address, distance);
    }

    void CompleteHitDistance(const PathState path, bool environmentMiss)
    {
        const uint address = PixelToAddress(path.GetPixelPos(), path.getDenoisingLayerIndex());
        DenoisingHitDistance distance = LoadHitDistance(address);
        if (distance.PendingLobe == 0u)
            return;
        distance.Complete(environmentMiss);
        StoreHitDistance(address, distance);
    }

    void CommitDenoiserRadiance(inout PathState path)
    {
        const uint2 pixelPos       = path.GetPixelPos();
        const uint  planeIndex     = path.getDenoisingLayerIndex();
        uint        address        = PixelToAddress(pixelPos, planeIndex);
        float4      accumRadiance  = path.GetL();
        const uint2 existingPacked = LoadPackedRadiance(address);
        if (existingPacked.x != 0 && existingPacked.y != 0)
            accumRadiance += Fp16ToFp32(existingPacked);
        StorePackedRadiance(address, Fp32ToFp16(accumRadiance));
        path.SetL(float4(0, 0, 0, 0));
    }
#endif

    float3 GetAllRadiance(uint2 pixelPos, bool includeNoisy = true)
    {
        float3 pathL = LoadStableRadiance(pixelPos);
        if (includeNoisy)
        {
            for (int i = 0; i < cDenoisingLayerCount; i++)
            {
                if (GetBranchID(pixelPos, i) == cDenoisingLayerInvalidBranchID)
                    continue;
                pathL += Fp16ToFp32(LoadPackedRadiance(PixelToAddress(pixelPos, i))).xyz;
            }
        }
        return pathL;
    }
#endif
};

inline uint DenoisingLayersAdvanceBranchID(const uint prevStableBranchID, const uint deltaLobeID)
{
    return (prevStableBranchID << 2) | deltaLobeID;
}

inline uint DenoisingLayersGetParentLobeID(const uint stableBranchID)
{
    return stableBranchID & 0x3;
}

inline uint DenoisingLayersVertexIndexFromBranchID(const uint stableBranchID)
{
#if defined(__cplusplus)
    uint v = stableBranchID;
    uint r = 0;
    while (v >>= 1)
        r++;
    return r / 2 + 1;
#else
    return firstbithigh(stableBranchID) / 2 + 1;
#endif
}

inline bool DenoisingLayerIsOnPlane(const uint planeBranchID, const uint vertexBranchID)
{
    return planeBranchID == vertexBranchID;
}

inline bool DenoisingLayerIsOnStablePath(const uint planeBranchID, const uint planeVertexIndex, const uint vertexBranchID, const uint vertexIndex)
{
    if (vertexIndex > planeVertexIndex)
        return false;
    return (planeBranchID >> ((planeVertexIndex - vertexIndex) * 2)) == vertexBranchID;
}

inline bool DenoisingLayerIsOnStablePath(const uint planeBranchID, const uint vertexBranchID)
{
    return DenoisingLayerIsOnStablePath(planeBranchID,
                                     DenoisingLayersVertexIndexFromBranchID(planeBranchID),
                                     vertexBranchID,
                                     DenoisingLayersVertexIndexFromBranchID(vertexBranchID));
}

inline float3 DenoisingLayerDebugVizColor(const uint planeIndex)
{
    return float3(planeIndex == 0 || planeIndex == 3, planeIndex == 1, planeIndex == 2 || planeIndex == 3);
}

#if !defined(__cplusplus)
inline uint3 DenoisingLayerDebugVizFourWaySplitCoord(const int dbgPlaneIndex, const uint2 pixelPos, const uint2 screenSize)
{
    if (dbgPlaneIndex >= 0)
        return uint3(pixelPos.xy, dbgPlaneIndex);

    const uint2 halfSize = screenSize / 2;
    const uint2 quadrant = pixelPos >= halfSize;
    uint3 ret;
    ret.xy = (pixelPos - quadrant * halfSize) * 2.0;
    ret.z  = quadrant.x + quadrant.y * 2;
    return ret;
}
#endif

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
void DenoisingLayer::PackCustomPayload(const uint4 packed[6])
{
    RayOrigin                     = asfloat(packed[0].xyz);
    LastRayTCurrent               = asfloat(packed[0].w);
    RayDir                        = asfloat(packed[1].xyz);
    SceneLength                   = asfloat(packed[1].w);
    PackedThpAndMVs               = packed[2].xyz;
    VertexIndexAndRoughness       = packed[2].w;
    DenoiserPackedBSDFEstimate    = packed[3].xyz;
    PackedNormal                  = packed[3].w;
    PackedNoisyRadianceAndSpecAvg = packed[4].xy;
    FlagsAndVertexIndex           = packed[4].z;
    PackedCounters                = packed[4].w;
    PreviousVirtualPosition       = asfloat(packed[5]);
}

void DenoisingLayer::UnpackCustomPayload(inout uint4 packed[6])
{
    packed[0].xyz = asuint(RayOrigin);
    packed[0].w   = asuint(LastRayTCurrent);
    packed[1].xyz = asuint(RayDir);
    packed[1].w   = asuint(SceneLength);
    packed[2].xyz = PackedThpAndMVs;
    packed[2].w   = VertexIndexAndRoughness;
    packed[3].xyz = DenoiserPackedBSDFEstimate;
    packed[3].w   = PackedNormal;
    packed[4].xy  = PackedNoisyRadianceAndSpecAvg;
    packed[4].z   = FlagsAndVertexIndex;
    packed[4].w   = PackedCounters;
    packed[5]     = asuint(PreviousVirtualPosition);
}
#endif

#endif // __DENOISING_LAYERS_HLSLI__
