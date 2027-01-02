/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

// The GPU form of RTXPTSceneRuntime snapshots. A frame builder keeps the geometry, BLASes, materials and textures of
// the snapshots it prepares resident across frames, and rebuilds the TLAS, the sub-instance tables and the emissive
// triangles of each prepared snapshot. Every skinned instance has its own skinned vertices and BLAS; they are skinned
// again and the BLAS updated only when its pose changes.

#include <memory>
#include <string>

#include "Buffer.h"
#include "DeviceContext.h"
#include "DeviceObject.h"
#include "EngineFactory.h"
#include "PipelineResourceSignature.h"
#include "RenderDevice.h"
#include "ShaderResourceBinding.h"
#include "TopLevelAS.h"
#include "RTXPTLights.hpp"
#include "RTXPTSceneRuntime.hpp"
#include "RTXPTSceneHistory.hpp"

namespace Diligent
{

struct IRenderStateCache;
struct IPipelineStateCache;
class RTXPTGpuProfiler;

struct RTXPTSceneFrameBuilderCreateInfo
{
    IEngineFactory*      pEngineFactory = nullptr;
    IRenderStateCache*   pStateCache    = nullptr;
    IPipelineStateCache* pPSOCache      = nullptr;
};

// Work counters since Initialize, and the size of the last prepared frame.
struct RTXPTSceneFrameStats
{
    Uint64 PrepareCount               = 0;
    Uint64 TLASBuildCount             = 0;
    Uint64 TLASCreateCount            = 0;
    Uint64 RigidBLASBuildCount        = 0;
    Uint64 SkinnedBLASBuildCount      = 0;
    Uint64 SkinnedBLASUpdateCount     = 0;
    Uint64 SkinningDispatchCount      = 0;
    Uint64 ExternalVertexCopyCount    = 0;
    Uint64 ExternalDirectionCopyCount = 0;
    Uint64 ArenaGrowCount             = 0;
    Uint64 TextureTableGrowCount      = 0;
    Uint64 AssetUploadBytes           = 0;
    Uint64 EmissiveBuildCount         = 0;
    Uint64 PipelineCompileCount       = 0;
    // Builds of the effect TLAS, which a Prepare skips when the effects did not change.
    Uint64 EffectTLASBuildCount = 0;

    Uint32 InstanceCount         = 0;
    Uint32 SubInstanceCount      = 0;
    Uint32 ResidentGeometryCount = 0;
    Uint32 ResidentMaterialCount = 0;
    Uint32 BLASCount             = 0;
    Uint32 SkinnedInstanceCount  = 0;
    Uint32 TextureCount          = 0;
    Uint32 TextureCapacity       = 0;
    Uint32 SamplerCount          = 0; // Includes the permanent default sampler.
    Uint32 SamplerCapacity       = 0;
    Uint32 EmissiveTriangleCount = 0;
    // The effects traced, and those left out because their materials did not fit in the bindless table. Views that
    // see an effect left out do not reset their history when it shows again.
    Uint32 EffectCount                   = 0;
    Uint32 DroppedEffectCount            = 0;
    Uint32 EntityLightCount              = 0;
    Uint32 ValidPreviousRigidInstances   = 0;
    Uint32 ValidPreviousSkinnedInstances = 0;
    Uint32 InvalidHistoryInstances       = 0;
    Uint64 PreviousTransformStorageBytes = 0;
    Uint64 SkinnedVertexStorageBytes     = 0;
    // Allocated second ranges of resident instances, excluding unused arena capacity (not total GPU memory).
    Uint64 PreviousSkinnedRangeBytes = 0;
};

// The GPU scene of one prepared snapshot. The objects belong to the builder and stay valid until its next Prepare or
// Reset: record every use of them before that. Revisions tell users what to refresh.
struct RTXPTSceneFrame
{
    RTXPTSceneSnapshotPtr   Snapshot;
    RTXPTPreparedSceneToken Prepared;
    Uint32                  InvalidHistoryInstances = 0;
    // Identifies this build of pTLAS. Shader binding tables follow its instances.
    Uint64 BuildIndex = 0;
    // Changes when any object below changes, so resource bindings must be recreated.
    Uint64 BindingRevision = 0;
    // Changes when the analytic lights or the emissive light sources change, so light sampling must be rebuilt
    // from pLights.
    Uint64 LightingRevision = 0;
    // Changes when the emissive triangles were rebuilt with unchanged sources.
    Uint64 EmissiveRevision = 0;

    ITopLevelAS* pTLAS                       = nullptr;
    IBuffer*     pVertexBuffer               = nullptr;
    IBuffer*     pSkinnedVertexBuffer        = nullptr;
    IBuffer*     pDirectionBuffer            = nullptr;
    IBuffer*     pIndexBuffer                = nullptr;
    IBuffer*     pSubInstanceBuffer          = nullptr;
    IBuffer*     pSubInstanceTransformBuffer = nullptr;
    // The cel shading records (RTXPTCelshadeData) that SubInstanceData::CelshadeIndex selects. The first one is that of the
    // surfaces without cel shading, so the buffer is bound even without cel shaded instances.
    IBuffer*              pCelshadeBuffer    = nullptr;
    IBuffer*              pMaterialBuffer    = nullptr;
    IDeviceObject* const* ppMaterialTextures = nullptr;
    // The size of the bindless table; unused entries hold a placeholder texture.
    Uint32 MaterialTextureCount = 0;
    // The binding of the material sampler table that every ray tracing pass of the frame shares. The signature is
    // replaced when the table grows, and the binding when an entry changes.
    IPipelineResourceSignature* pMaterialSamplerSignature = nullptr;
    IShaderResourceBinding*     pMaterialSamplerSRB       = nullptr;
    const RTXPTLights*          pLights                   = nullptr;
    // The entries of the material sampler table, for a pass whose stages cannot share the signature of the ray tracing passes.
    IDeviceObject* const* ppMaterialSamplers   = nullptr;
    Uint32                MaterialSamplerCount = 0;
    // The effects of the snapshot (RTXPTSceneSnapshot::Effects) on a device that supports them
    // (IsRTXPTEffectsSupported), null on another one: the TLAS of one instance per effect, its mask the effect's and its
    // instance ID the index of its record (RTXPTEffectData) in pEffectBuffer, and EffectMask, the union of the masks.
    // Effects whose materials do not fit in the bindless table are left out (RTXPTSceneFrameStats::DroppedEffectCount).
    // Both objects are bound even without effects. The TLAS binds no hit groups: only inline rays trace it.
    ITopLevelAS* pEffectTLAS   = nullptr;
    IBuffer*     pEffectBuffer = nullptr;
    Uint8        EffectMask    = 0;
    // The entity lights of the snapshot (RTXPTSceneSnapshot::EntityLights) on the same devices, null on another one:
    // their records (RTXPTEntityLightData), in their order, their count and the union of their masks. The buffer is
    // bound even without lights.
    IBuffer* pEntityLightBuffer = nullptr;
    Uint32   EntityLightCount   = 0;
    Uint8    EntityLightMask    = 0;
    // The sky occluders of the snapshot (RTXPTSceneRuntime::SetInstanceSkyOccluder) on a device that supports them
    // (IsRTXPTSkyOccludersSupported), null on another one. It is bound even without any, and binds no hit groups: only inline
    // rays trace it.
    ITopLevelAS* pSkyTLAS = nullptr;
    // The instances that views see behind those occluders (RTXPTInstanceDesc::BehindSkyMask), on the same devices, null on
    // another one, and the union of their masks. Without occluders it holds none. It is bound even then. Each instance has the
    // instance ID it has in pTLAS and starts at its first hit group, as every geometry there binds the same ones.
    ITopLevelAS* pBehindSkyTLAS = nullptr;
    Uint8        BehindSkyMask  = 0;

    Uint32 InstanceCount    = 0;
    Uint32 SubInstanceCount = 0;
    // Whether a resident material has a scrolling normal map (HasScrollingNormalMap), so that its surfaces change
    // with the frame time.
    bool HasScrollingNormalMaps = false;
    // Whether a surface of the frame is cel shaded: its look then depends on the display exposure
    // (PathTracerConstants::displayExposure).
    bool HasCelshading = false;
    // Whether a resident material has kMaterialFlag_DisplayReferredEmission, whose look depends on the display exposure too.
    bool HasDisplayReferredEmission = false;
};

// Whether the effects of a scene (RTXPTSceneEffectDesc) show on Device: their rays trace inline, from the ray
// generation shader. On a device without inline ray tracing no view sees them.
inline bool IsRTXPTEffectsSupported(IRenderDevice* Device)
{
    return (Device->GetAdapterInfo().RayTracing.CapFlags & RAY_TRACING_CAP_FLAG_INLINE_RAY_TRACING) != 0;
}

// Whether the sky occluders of a scene (RTXPTSceneRuntime::SetInstanceSkyOccluder) hide what is behind them on Device: as the
// effects, the ray generation shader traces them inline.
inline bool IsRTXPTSkyOccludersSupported(IRenderDevice* Device)
{
    return IsRTXPTEffectsSupported(Device);
}

// Prepares the GPU frames of the snapshots of one RTXPTSceneRuntime on one device. All GPU work of a builder must be
// recorded on contexts of one queue in the order of the calls.
class RTXPTSceneFrameBuilder
{
public:
    RTXPTSceneFrameBuilder();
    ~RTXPTSceneFrameBuilder();
    RTXPTSceneFrameBuilder(const RTXPTSceneFrameBuilder&) = delete;
    RTXPTSceneFrameBuilder& operator=(const RTXPTSceneFrameBuilder&) = delete;

    RTXPTErrorCode Initialize(IRenderDevice* pDevice, const RTXPTSceneFrameBuilderCreateInfo& CreateInfo);
    // Releases every GPU object. Initialize makes the builder usable again.
    void Reset();
    bool IsInitialized() const;

    // Makes Snapshot resident and records its frame on pContext: uploads new assets, builds missing BLASes, rebuilds
    // the TLAS and the sub-instance tables, and the emissive triangles when they changed. On failure the previous
    // frame is no longer valid.
    RTXPTErrorCode Prepare(IDeviceContext* pContext, const RTXPTSceneSnapshotPtr& Snapshot, RTXPTGpuProfiler* Profiler = nullptr);

    const RTXPTSceneFrame&      GetFrame() const;
    const RTXPTSceneFrameStats& GetStats() const;
    // The material asset AssetId (RTXPTMaterialAsset::AssetId) in the material buffer of the prepared frame: its row,
    // the material ID the shaders read it by, and the data the shaders read at that row. False when no frame is
    // prepared, or no prepared snapshot has made the material resident: no enabled primitive and no shown effect has
    // used it since its asset was registered.
    bool FindResidentMaterial(Uint64 AssetId, Uint32& Row, MaterialPTData& Data) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace Diligent
