/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#include "RTXPTSceneFrame.hpp"
#include "RTXPTGpuProfiler.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <new>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "BottomLevelAS.h"
#include "DebugUtilities.hpp"
#include "GraphicsAccessories.hpp"
#include "RefCntAutoPtr.hpp"
#include "Texture.h"
#include "TextureView.h"
#include "AsyncPrefix.hpp"
#include "RTXPTSubInstanceData.hpp"
#include "RTXPTEffectData.hpp"
#include "RTXPTLightPacking.hpp"
#include "RTXPTEmissiveTrianglePass.hpp"
#include "RTXPTMaterialSamplerSignature.hpp"
#include "RTXPTSkinnedGeometry.hpp"
#include "RTXPTSkinnedVertexHistory.hpp"

namespace Diligent
{

namespace
{

constexpr Uint32 kMaxSubInstanceCount     = 1u << 24; // TLAS CustomId has 24 bits.
constexpr Uint32 kHitGroupStride          = 2;        // Keep in sync with RTXPT_HIT_GROUP_STRIDE in PathTracer/Config.h.
constexpr Uint32 kMinArenaVertices        = 1u << 16;
constexpr Uint32 kMinArenaIndices         = 1u << 18;
constexpr Uint32 kMinArenaSkinnedVertices = 1u << 14;
constexpr Uint32 kMinJointMatrices        = 256;
constexpr Uint32 kMinMaterialRows         = 256;
constexpr Uint32 kMinTLASInstances        = 64;
constexpr Uint32 kMinSubInstances         = 256;
constexpr Uint32 kMinEffects              = 16;
constexpr Uint32 kMinEntityLights         = 16;
constexpr Uint32 kMinCelshadeRecords      = 16;
constexpr Uint32 kEffectHitGroupIndex     = 0;   // The effect TLAS binds no hit groups: only inline rays trace it.
constexpr Uint32 kSkyHitGroupIndex        = 0;   // Nor does the TLAS of the sky occluders.
constexpr Uint32 kBehindSkyHitGroupIndex  = 0;   // The first hit groups of the scene TLAS, which are those of every geometry.
constexpr Uint64 kBLASRetainPrepares      = 120; // Unused BLASes survive this many prepares, so toggled instances reuse them.
constexpr Uint32 kTextureTableSizes[]     = {256, 1024, 4096};
constexpr Uint32 kMinSamplerTableSize     = 8;
constexpr Uint32 kGeometryVertexStride    = sizeof(RTXPTGeometryVertex);

Uint32 NextCapacity(Uint32 Current, Uint32 Required, Uint32 Minimum)
{
    Uint64 Capacity = std::max(Current, Minimum);
    while (Capacity < Required)
        Capacity *= 2;
    return static_cast<Uint32>(std::min<Uint64>(Capacity, std::numeric_limits<Uint32>::max()));
}

InstanceMatrix ToInstanceMatrix(const float4x4& Transform)
{
    InstanceMatrix Matrix;
    Matrix.SetRotation(&Transform._11, 4);
    Matrix.SetTranslation(Transform._41, Transform._42, Transform._43);
    return Matrix;
}

// First-fit allocator of element ranges with coalescing free ranges.
class RangeAllocator
{
public:
    Uint32 GetCapacity() const { return m_Capacity; }

    bool Allocate(Uint32 Count, Uint32& Offset)
    {
        for (auto It = m_Free.begin(); It != m_Free.end(); ++It)
        {
            if (It->second < Count)
                continue;
            Offset                 = It->first;
            const Uint32 Remainder = It->second - Count;
            m_Free.erase(It);
            if (Remainder != 0)
                m_Free.emplace(Offset + Count, Remainder);
            return true;
        }
        return false;
    }

    void Free(Uint32 Offset, Uint32 Count)
    {
        if (Count == 0)
            return;
        auto Next = m_Free.lower_bound(Offset);
        if (Next != m_Free.begin())
        {
            auto Prev = std::prev(Next);
            if (Prev->first + Prev->second == Offset)
            {
                Offset = Prev->first;
                Count += Prev->second;
                m_Free.erase(Prev);
            }
        }
        if (Next != m_Free.end() && Offset + Count == Next->first)
        {
            Count += Next->second;
            m_Free.erase(Next);
        }
        m_Free.emplace(Offset, Count);
    }

    void Grow(Uint32 Capacity)
    {
        if (Capacity > m_Capacity)
            Free(m_Capacity, Capacity - m_Capacity);
        m_Capacity = std::max(m_Capacity, Capacity);
    }

    void Clear()
    {
        m_Free.clear();
        m_Capacity = 0;
    }

private:
    std::map<Uint32, Uint32> m_Free;
    Uint32                   m_Capacity = 0;
};

BufferDesc MakeBufferDesc(const char* Name, Uint64 Size, BIND_FLAGS BindFlags, BUFFER_MODE Mode, Uint32 Stride)
{
    BufferDesc Desc;
    Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
    Desc.Name                 = Name;
    Desc.Usage                = USAGE_DEFAULT;
    Desc.BindFlags            = BindFlags;
    Desc.Mode                 = Mode;
    Desc.ElementByteStride    = Mode != BUFFER_MODE_UNDEFINED ? Stride : 0;
    Desc.Size                 = Size;
    return Desc;
}

// A device buffer of Stride-byte elements whose ranges are suballocated. Growing copies the contents into a larger
// buffer, so the ranges keep their offsets.
struct BufferArena
{
    const char*            Name      = nullptr;
    BIND_FLAGS             BindFlags = BIND_NONE;
    BUFFER_MODE            Mode      = BUFFER_MODE_UNDEFINED;
    Uint32                 Stride    = 0;
    Uint32                 Minimum   = 0;
    RefCntAutoPtr<IBuffer> Buffer;
    RangeAllocator         Ranges;

    void Clear()
    {
        Buffer.Release();
        Ranges.Clear();
    }

    // Creates the buffer at its minimum capacity, so it can be bound before anything is allocated.
    bool Reserve(IRenderDevice* pDevice)
    {
        if (Buffer)
            return true;
        pDevice->CreateBuffer(MakeBufferDesc(Name, Uint64{Minimum} * Stride, BindFlags, Mode, Stride), nullptr, &Buffer);
        if (!Buffer)
            return false;
        Ranges.Grow(Minimum);
        return true;
    }

    // Allocates Count elements. Sets Grown when the buffer object changed.
    bool Allocate(IRenderDevice* pDevice, IDeviceContext* pContext, Uint32 Count, Uint32& Offset, bool& Grown)
    {
        if (Count == 0)
        {
            Offset = 0;
            return true;
        }
        if (Ranges.Allocate(Count, Offset))
            return true;

        const Uint32 OldCapacity = Ranges.GetCapacity();
        const Uint64 Required    = Uint64{OldCapacity} + Count;
        if (Required > std::numeric_limits<Uint32>::max())
            return false;
        const Uint32           Capacity = NextCapacity(OldCapacity, static_cast<Uint32>(Required), Minimum);
        RefCntAutoPtr<IBuffer> NewBuffer;
        pDevice->CreateBuffer(MakeBufferDesc(Name, Uint64{Capacity} * Stride, BindFlags, Mode, Stride), nullptr, &NewBuffer);
        if (!NewBuffer)
            return false;
        if (Buffer && OldCapacity != 0)
        {
            pContext->CopyBuffer(Buffer, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, NewBuffer, 0, Uint64{OldCapacity} * Stride,
                                 RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        Buffer = std::move(NewBuffer);
        Ranges.Grow(Capacity);
        Grown = true;
        return Ranges.Allocate(Count, Offset);
    }
};

// A device buffer rewritten with CPU contents. It is recreated when the contents outgrow it and written only when they
// change.
template <typename T>
struct UploadBuffer
{
    const char*            Name      = nullptr;
    BIND_FLAGS             BindFlags = BIND_SHADER_RESOURCE;
    Uint32                 Minimum   = 0;
    RefCntAutoPtr<IBuffer> Buffer;
    std::vector<T>         Uploaded;

    void Clear()
    {
        Buffer.Release();
        Uploaded.clear();
    }

    // Sets Recreated when the buffer object changed.
    bool Upload(IRenderDevice* pDevice, IDeviceContext* pContext, const std::vector<T>& Data, bool& Recreated)
    {
        const Uint32 Count = std::max<Uint32>(static_cast<Uint32>(Data.size()), 1u);
        if (!Buffer || Buffer->GetDesc().Size < Uint64{Count} * sizeof(T))
        {
            const Uint32 OldCapacity = Buffer ? static_cast<Uint32>(Buffer->GetDesc().Size / sizeof(T)) : 0u;
            const Uint32 Capacity    = NextCapacity(OldCapacity, Count, Minimum);
            Buffer.Release();
            pDevice->CreateBuffer(MakeBufferDesc(Name, Uint64{Capacity} * sizeof(T), BindFlags, BUFFER_MODE_STRUCTURED, sizeof(T)), nullptr, &Buffer);
            if (!Buffer)
                return false;
            Uploaded.clear();
            Recreated = true;
        }
        if (!Data.empty() && (Uploaded.size() != Data.size() || std::memcmp(Uploaded.data(), Data.data(), Data.size() * sizeof(T)) != 0))
        {
            // Forgotten before the buffer changes: when copying Data fails, the next upload finds nothing to match
            // and updates the buffer again.
            Uploaded.clear();
            pContext->UpdateBuffer(Buffer, 0, Data.size() * sizeof(T), Data.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            Uploaded = Data;
        }
        return true;
    }
};

} // namespace

struct RTXPTSceneFrameBuilder::Impl
{
    struct GeometryResidency
    {
        std::weak_ptr<const RTXPTGeometryAsset> Asset;
        Uint32                                  VertexBase  = 0;
        Uint32                                  VertexCount = 0;
        Uint32                                  IndexBase   = 0;
        Uint32                                  IndexCount  = 0;
        // Skin influences of skinned geometry; NormalSkinBase equals SkinBase when normals follow the positions.
        Uint32 SkinBase        = 0;
        Uint32 SkinCount       = 0;
        Uint32 NormalSkinBase  = 0;
        Uint32 NormalSkinCount = 0;
    };

    // The skinned vertices and BLAS of one skinned instance.
    struct SkinnedInstance
    {
        Uint64                        GeometryId = 0;
        RTXPTSkinnedVertexHistory     Vertices;
        Uint32                        DirectionBase     = 0;
        Uint64                        DirectionRevision = 0;
        std::vector<Uint64>           AnyHitMask;
        RefCntAutoPtr<IBottomLevelAS> BLAS;
        // Survives a failed Prepare during collection, before any skin job can invalidate the old BLAS.
        bool   NeedsBLASRebuild = false;
        Uint64 LastUsed         = 0;

        // Whether a direction stream was copied, which allocated the range at DirectionBase. Revisions start at 1.
        bool HasDirections() const { return DirectionRevision != 0; }
    };

    // A skinned instance of the snapshot being prepared, and the work it needs.
    struct SkinJob
    {
        SkinnedInstance*               pInstance       = nullptr;
        const RTXPTSceneInstanceState* pState          = nullptr;
        const GeometryResidency*       pGeometry       = nullptr;
        Uint32                         TLASIndex       = 0;
        bool                           RefreshVertices = false;
    };

    struct SamplerSlot
    {
        RefCntAutoPtr<ISampler> Sampler;
        Uint32                  References = 0;
    };

    struct TextureBinding
    {
        Uint32 Texture = 0;
        Uint32 Sampler = 0;
    };

    struct MaterialResidency
    {
        std::weak_ptr<const RTXPTMaterialAsset> Asset;
        Uint32                                  Row = 0;
        std::vector<TextureBinding>             Bindings;
    };

    // Rigid BLASes are shared by every instance of a mesh whose primitives need the same any-hit filtering.
    struct BLASKey
    {
        Uint64              GeometryId = 0;
        Uint32              MeshIndex  = 0;
        std::vector<Uint64> AnyHitMask;

        bool operator<(const BLASKey& Other) const
        {
            return std::tie(GeometryId, MeshIndex, AnyHitMask) < std::tie(Other.GeometryId, Other.MeshIndex, Other.AnyHitMask);
        }
    };

    struct BLASEntry
    {
        RefCntAutoPtr<IBottomLevelAS> BLAS;
        Uint64                        LastUsed = 0;
    };

    struct TextureSlot
    {
        RefCntAutoPtr<ITextureView> View;
        Uint32                      References = 0;
    };

    // The state of one emissive sub-instance; the emissive triangles are rebuilt when any of it changes.
    struct EmissiveState
    {
        Uint64 Handle            = 0;
        Uint64 TransformRevision = 0;
        Uint64 PoseRevision      = 0;
        Uint64 MaterialRevision  = 0;
        Uint32 SubInstance       = 0;

        bool operator==(const EmissiveState& Other) const
        {
            return Handle == Other.Handle && TransformRevision == Other.TransformRevision && PoseRevision == Other.PoseRevision &&
                MaterialRevision == Other.MaterialRevision && SubInstance == Other.SubInstance;
        }
    };

    RefCntAutoPtr<IRenderDevice>     Device;
    RTXPTSceneFrameBuilderCreateInfo CreateInfo;
    bool                             Initialized = false;

    BufferArena                                 Vertices;
    BufferArena                                 Indices;
    BufferArena                                 SkinData;
    BufferArena                                 SkinnedVertices;
    BufferArena                                 Directions;
    UploadBuffer<float4x4>                      JointMatrices;
    RTXPTSkinningPass                           Skinning;
    std::unordered_map<Uint64, SkinnedInstance> SkinnedInstances;
    RangeAllocator                              MaterialRows;
    RefCntAutoPtr<IBuffer>                      MaterialBuffer;
    std::vector<MaterialPTData>                 MaterialData;
    std::vector<Uint32>                         DirtyMaterialRows;
    UploadBuffer<SubInstanceData>               SubInstances;
    UploadBuffer<RTXPTCelshadeData>             CelshadeRecords;
    RTXPTSceneHistory                           History;
    UploadBuffer<float4x4>                      SubInstanceTransforms;

    std::unordered_map<Uint64, GeometryResidency> Geometries;
    std::unordered_map<Uint64, MaterialResidency> Materials;
    std::map<BLASKey, BLASEntry>                  BLASes;

    std::vector<TextureSlot>                        TextureSlots;
    std::unordered_map<const ITextureView*, Uint32> TextureSlotOfView;
    std::vector<Uint32>                             FreeTextureSlots;
    std::vector<IDeviceObject*>                     TextureTable;
    std::vector<SamplerSlot>                        SamplerSlots;
    std::vector<IDeviceObject*>                     SamplerTable;
    RefCntAutoPtr<IPipelineResourceSignature>       SamplerSignature;
    RefCntAutoPtr<IShaderResourceBinding>           SamplerSRB;
    std::vector<IDeviceObject*>                     SamplerSRBTable; // The table SamplerSRB binds.
    RefCntAutoPtr<ITexture>                         PlaceholderTexture;
    RefCntAutoPtr<IBottomLevelAS>                   PlaceholderBLAS;
    RefCntAutoPtr<IBuffer>                          PlaceholderVertices;

    // A TLAS and the instance and scratch buffers it is built with, grown as the instances need, and how its instances
    // select their hit groups.
    struct TLASStorage
    {
        const char*                Name           = nullptr;
        const char*                InstanceName   = nullptr;
        const char*                ScratchName    = nullptr;
        Uint32                     HitGroupStride = 0;
        HIT_GROUP_BINDING_MODE     BindingMode    = HIT_GROUP_BINDING_MODE_PER_GEOMETRY;
        RefCntAutoPtr<ITopLevelAS> TLAS;
        RefCntAutoPtr<IBuffer>     InstanceBuffer;
        RefCntAutoPtr<IBuffer>     Scratch;

        void Release()
        {
            TLAS.Release();
            InstanceBuffer.Release();
            Scratch.Release();
        }
    };

    TLASStorage            SceneTLAS;
    RefCntAutoPtr<IBuffer> BLASScratch;

    // A sky occluder: its BLAS, which it keeps, its transform, and whether its vertices are mirrored
    // (RTXPTInstanceDesc::MirroredVertices).
    struct SkyOccluder
    {
        RefCntAutoPtr<IBottomLevelAS> BLAS;
        float4x4                      Transform;
        bool                          MirroredVertices = false;

        bool operator==(const SkyOccluder& Other) const
        {
            return BLAS == Other.BLAS && Transform == Other.Transform && MirroredVertices == Other.MirroredVertices;
        }
    };

    // The TLAS of the sky occluders (RTXPTSceneFrame::pSkyTLAS), on devices that support them, and those it was built with.
    bool                     SkyOccludersSupported = false;
    TLASStorage              SkyTLAS;
    std::vector<SkyOccluder> BuiltSkyOccluders;

    // The TLAS of the instances behind them (RTXPTSceneFrame::pBehindSkyTLAS) and the union of the masks it was built with.
    TLASStorage BehindSkyTLAS;
    Uint8       BuiltBehindSkyMask = 0;

    // The effects of the prepared snapshots (RTXPTSceneFrame::pEffectTLAS), on devices with inline ray tracing: the
    // unit quad every effect instance shares, the TLAS and records of the effects last built, their mask and the
    // number of their effects left out (RTXPTSceneFrameStats::DroppedEffectCount). Effect rays trace inline, without
    // hit groups.
    bool                                                 EffectsSupported = false;
    RefCntAutoPtr<IBottomLevelAS>                        EffectQuadBLAS;
    RefCntAutoPtr<IBuffer>                               EffectQuadVertices;
    TLASStorage                                          EffectTLAS;
    UploadBuffer<RTXPTEffectData>                        EffectRecords;
    std::shared_ptr<const std::vector<RTXPTSceneEffect>> BuiltEffects;
    Uint8                                                BuiltEffectMask         = 0;
    Uint32                                               BuiltDroppedEffectCount = 0;
    // The records of the entity lights last uploaded (RTXPTSceneFrame::pEntityLightBuffer), on the same devices, their
    // mask, and whether the materials of all of them were resident.
    UploadBuffer<RTXPTEntityLightData>                        EntityLightRecords;
    std::shared_ptr<const std::vector<RTXPTSceneEntityLight>> BuiltEntityLights;
    Uint8                                                     BuiltEntityLightMask           = 0;
    bool                                                      BuiltEntityLightsAllProjecting = false;

    RTXPTLights                        Lights;
    RTXPTEmissiveTrianglePass          EmissivePass;
    Uint32                             EmissivePassTextureCount = 0;
    Uint32                             EmissivePassSamplerCount = 0;
    std::vector<EmissiveState>         EmissiveStates;
    std::vector<RTXPTLightSourceRange> EmissiveSources;
    Uint64                             LightRevision  = 0;
    bool                               LightsUploaded = false;
    bool                               EmissiveBuilt  = false;
    bool                               HasPrepared    = false;
    // Revisions stay monotonic across Reset, so users notice the new objects.
    Uint64 LastBindingRevision = 0;
    Uint64 LightingRevision    = 0;
    Uint64 EmissiveRevision    = 0;

    RTXPTSceneFrame      Frame;
    RTXPTSceneFrameStats Stats;

    bool CreatePlaceholderTexture()
    {
        TextureDesc Desc;
        Desc.Name                 = "RTXPT placeholder material texture";
        Desc.Type                 = RESOURCE_DIM_TEX_2D_ARRAY;
        Desc.Width                = 1;
        Desc.Height               = 1;
        Desc.ArraySize            = 1;
        Desc.MipLevels            = 1;
        Desc.Format               = TEX_FORMAT_RGBA8_UNORM;
        Desc.Usage                = USAGE_IMMUTABLE;
        Desc.BindFlags            = BIND_SHADER_RESOURCE;
        Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
        const Uint32      White   = 0xFFFFFFFFu;
        TextureSubResData Level{&White, sizeof(White)};
        TextureData       Data{&Level, 1};
        Device->CreateTexture(Desc, &Data, &PlaceholderTexture);
        return PlaceholderTexture != nullptr;
    }

    // Grows the bindless table to the smallest supported size that holds Required textures.
    bool ReserveTextureTable(Uint32 Required, bool& BindingsChanged)
    {
        if (Required <= TextureTable.size())
            return true;
        for (Uint32 Size : kTextureTableSizes)
        {
            if (Size < Required)
                continue;
            TextureTable.resize(Size, PlaceholderTexture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
            ++Stats.TextureTableGrowCount;
            BindingsChanged = true;
            return true;
        }
        return false;
    }

    bool AcquireTextureSlot(ITextureView* pView, Uint32& Slot, bool& BindingsChanged)
    {
        auto It = TextureSlotOfView.find(pView);
        if (It != TextureSlotOfView.end())
        {
            Slot = It->second;
            ++TextureSlots[Slot].References;
            return true;
        }
        if (FreeTextureSlots.empty())
        {
            if (!ReserveTextureTable(static_cast<Uint32>(TextureSlots.size()) + 1u, BindingsChanged))
                return false;
            // A new slot enters through the free list, which can hold every slot, so a release never allocates.
            const size_t SlotCount = TextureSlots.size() + 1u;
            if (FreeTextureSlots.capacity() < SlotCount)
                FreeTextureSlots.reserve(std::max(SlotCount, 2u * FreeTextureSlots.capacity()));
            TextureSlots.emplace_back();
            FreeTextureSlots.push_back(static_cast<Uint32>(SlotCount - 1u)); // Reserved, so it cannot throw.
        }
        // The insertion is the last step that can throw, so a failure takes no slot.
        Slot = FreeTextureSlots.back();
        TextureSlotOfView.emplace(pView, Slot);
        FreeTextureSlots.pop_back();
        TextureSlots[Slot].View       = pView;
        TextureSlots[Slot].References = 1;
        TextureTable[Slot]            = pView;
        BindingsChanged               = true;
        return true;
    }

    void ReleaseTextureSlot(Uint32 Slot, bool& BindingsChanged)
    {
        TextureSlot& Entry = TextureSlots[Slot];
        if (--Entry.References != 0)
            return;
        TextureSlotOfView.erase(Entry.View.RawPtr());
        Entry.View.Release();
        TextureTable[Slot] = PlaceholderTexture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
        FreeTextureSlots.push_back(Slot);
        BindingsChanged = true;
    }

    // The sampler table is small (one byte per index). Reuse vacant entries without moving live indices.
    // Slot zero is pinned by Initialize and fills every unused descriptor, including in untextured scenes.
    RTXPTErrorCode AcquireSamplerSlot(const SamplerDesc& Desc, Uint32& Slot, bool& BindingsChanged)
    {
        Slot = static_cast<Uint32>(SamplerSlots.size());
        for (Uint32 i = 0; i < SamplerSlots.size(); ++i)
        {
            SamplerSlot& Entry = SamplerSlots[i];
            if (!Entry.Sampler)
            {
                Slot = std::min(Slot, i);
            }
            else if (Entry.Sampler->GetDesc() == Desc)
            {
                Slot = i;
                ++Entry.References;
                return RTXPTErrorCode::Ok;
            }
        }
        if (Slot >= kMaterialSamplerCapacity)
            return RTXPTErrorCode::BindlessTableExceeded;

        RefCntAutoPtr<ISampler> Sampler;
        Device->CreateSampler(Desc, &Sampler);
        if (!Sampler)
            return RTXPTErrorCode::MaterialSamplerFailed;
        if (Slot == SamplerSlots.size())
            SamplerSlots.emplace_back();
        if (Slot == SamplerTable.size())
        {
            // The first sampler is the default, which fills the unused entries.
            ISampler*    pFillSampler = Slot == 0 ? Sampler.RawPtr() : SamplerSlots[0].Sampler.RawPtr();
            const Uint32 Capacity     = NextCapacity(Slot, Slot + 1, kMinSamplerTableSize);
            SamplerTable.resize(Capacity, pFillSampler);
        }
        SamplerTable[Slot] = Sampler;
        SamplerSlots[Slot] = {std::move(Sampler), 1};
        BindingsChanged    = true;
        return RTXPTErrorCode::Ok;
    }

    // Pins the default sampler to slot zero. Called once by Initialize.
    RTXPTErrorCode AcquireDefaultSamplerSlot()
    {
        Uint32 Slot            = 0;
        bool   BindingsChanged = false;
        return AcquireSamplerSlot(RTXPTDefaultMaterialSamplerDesc(), Slot, BindingsChanged);
    }

    void ReleaseSamplerSlot(Uint32 Slot, bool& BindingsChanged)
    {
        SamplerSlot& Entry = SamplerSlots[Slot];
        if (--Entry.References != 0)
            return;
        Entry.Sampler.Release();
        SamplerTable[Slot] = SamplerSlots[0].Sampler;
        BindingsChanged    = true;
    }

    Uint32 CountUsedSamplerSlots() const
    {
        const auto IsUsed = [](const SamplerSlot& Slot) {
            return Slot.References != 0;
        };
        return static_cast<Uint32>(std::count_if(SamplerSlots.begin(), SamplerSlots.end(), IsUsed));
    }

    // Whether the normal map of a resident material moves with the frame time.
    bool HasResidentScrollingNormalMap() const
    {
        const auto IsScrolling = [this](const auto& Entry) {
            return HasScrollingNormalMap(MaterialData[Entry.second.Row]);
        };
        return std::any_of(Materials.begin(), Materials.end(), IsScrolling);
    }

    // Whether a resident material shows its emission whatever the display exposure is.
    bool HasResidentDisplayReferredEmission() const
    {
        const auto IsDisplayReferred = [this](const auto& Entry) {
            return (MaterialData[Entry.second.Row].flags & kMaterialFlag_DisplayReferredEmission) != 0u;
        };
        return std::any_of(Materials.begin(), Materials.end(), IsDisplayReferred);
    }

    void ReleaseMaterialResidency(const MaterialResidency& Residency, bool& BindingsChanged)
    {
        for (const TextureBinding& Binding : Residency.Bindings)
        {
            ReleaseTextureSlot(Binding.Texture, BindingsChanged);
            ReleaseSamplerSlot(Binding.Sampler, BindingsChanged);
        }
        MaterialRows.Free(Residency.Row, 1);
    }

    RTXPTErrorCode MakeGeometryResident(IDeviceContext* pContext, const std::shared_ptr<const RTXPTGeometryAsset>& pAsset, const GeometryResidency*& pResidency, bool& BindingsChanged)
    {
        auto It = Geometries.find(pAsset->AssetId);
        if (It != Geometries.end())
        {
            pResidency = &It->second;
            return RTXPTErrorCode::Ok;
        }

        GeometryResidency Residency;
        Residency.Asset       = pAsset;
        Residency.VertexCount = pAsset->ExternalVertices ? 0 : pAsset->VertexCount;
        Residency.IndexCount  = pAsset->IndexCount;
        if (Residency.VertexCount != 0 && !Vertices.Allocate(Device, pContext, Residency.VertexCount, Residency.VertexBase, BindingsChanged))
        {
            LOG_ERROR_MESSAGE("RTXPT vertex arena allocation failed for ", pAsset->Name);
            return RTXPTErrorCode::ArenaAllocationFailed;
        }
        if (!Indices.Allocate(Device, pContext, Residency.IndexCount, Residency.IndexBase, BindingsChanged))
        {
            Vertices.Ranges.Free(Residency.VertexBase, Residency.VertexCount);
            LOG_ERROR_MESSAGE("RTXPT index arena allocation failed for ", pAsset->Name);
            return RTXPTErrorCode::ArenaAllocationFailed;
        }

        const Uint64 VertexBytes = Uint64{Residency.VertexCount} * kGeometryVertexStride;
        const Uint64 IndexBytes  = Uint64{pAsset->IndexCount} * sizeof(Uint32);
        if (!pAsset->Vertices.empty())
        {
            pContext->UpdateBuffer(Vertices.Buffer, Uint64{Residency.VertexBase} * kGeometryVertexStride, VertexBytes, pAsset->Vertices.data(),
                                   RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        else if (VertexBytes != 0)
        {
            pContext->CopyBuffer(pAsset->pSourceVertexBuffer, pAsset->SourceVertexOffset, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                                 Vertices.Buffer, Uint64{Residency.VertexBase} * kGeometryVertexStride, VertexBytes,
                                 RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        if (pAsset->IndexCount != 0)
        {
            if (!pAsset->Indices.empty())
            {
                pContext->UpdateBuffer(Indices.Buffer, Uint64{Residency.IndexBase} * sizeof(Uint32), IndexBytes, pAsset->Indices.data(),
                                       RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            }
            else
            {
                pContext->CopyBuffer(pAsset->pSourceIndexBuffer, pAsset->SourceIndexOffset, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                                     Indices.Buffer, Uint64{Residency.IndexBase} * sizeof(Uint32), IndexBytes,
                                     RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            }
        }
        Stats.AssetUploadBytes += VertexBytes + IndexBytes;
        if (pAsset->HasSkinData())
        {
            const RTXPTErrorCode Code = UploadSkin(pContext, *pAsset, Residency, BindingsChanged);
            if (Code != RTXPTErrorCode::Ok)
            {
                Vertices.Ranges.Free(Residency.VertexBase, Residency.VertexCount);
                Indices.Ranges.Free(Residency.IndexBase, Residency.IndexCount);
                return Code;
            }
        }
        pResidency = &Geometries.emplace(pAsset->AssetId, std::move(Residency)).first->second;
        return RTXPTErrorCode::Ok;
    }

    RTXPTErrorCode UploadSkin(IDeviceContext* pContext, const RTXPTGeometryAsset& Asset, GeometryResidency& Residency, bool& BindingsChanged)
    {
        Residency.SkinCount       = Asset.VertexCount;
        Residency.NormalSkinCount = Asset.HasNormalSkin() ? Asset.VertexCount : 0u;
        if (!SkinData.Allocate(Device, pContext, Residency.SkinCount, Residency.SkinBase, BindingsChanged))
        {
            LOG_ERROR_MESSAGE("RTXPT skin arena allocation failed for ", Asset.Name);
            return RTXPTErrorCode::ArenaAllocationFailed;
        }
        if (!SkinData.Allocate(Device, pContext, Residency.NormalSkinCount, Residency.NormalSkinBase, BindingsChanged))
        {
            SkinData.Ranges.Free(Residency.SkinBase, Residency.SkinCount);
            LOG_ERROR_MESSAGE("RTXPT skin arena allocation failed for ", Asset.Name);
            return RTXPTErrorCode::ArenaAllocationFailed;
        }
        if (Residency.NormalSkinCount == 0)
            Residency.NormalSkinBase = Residency.SkinBase;

        const Uint64 SkinBytes = Uint64{Asset.VertexCount} * sizeof(RTXPTSkinVertex);
        if (!Asset.Skin.empty())
        {
            pContext->UpdateBuffer(SkinData.Buffer, Uint64{Residency.SkinBase} * sizeof(RTXPTSkinVertex), SkinBytes, Asset.Skin.data(),
                                   RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        else
        {
            pContext->CopyBuffer(Asset.pSourceSkinBuffer, Asset.SourceSkinOffset, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                                 SkinData.Buffer, Uint64{Residency.SkinBase} * sizeof(RTXPTSkinVertex), SkinBytes,
                                 RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        if (Residency.NormalSkinCount != 0)
        {
            pContext->UpdateBuffer(SkinData.Buffer, Uint64{Residency.NormalSkinBase} * sizeof(RTXPTSkinVertex), SkinBytes, Asset.NormalSkin.data(),
                                   RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        Stats.AssetUploadBytes += SkinBytes * (Residency.NormalSkinCount != 0 ? 2u : 1u);
        return RTXPTErrorCode::Ok;
    }

    // Grows the material rows to Capacity, and drops the buffer of the smaller table. The rows are backed before the
    // allocator exposes them, so a throwing growth leaves no row without data.
    void GrowMaterialRows(Uint32 Capacity)
    {
        MaterialData.resize(Capacity);
        MaterialRows.Grow(Capacity);
        MaterialBuffer.Release();
    }

    RTXPTErrorCode MakeMaterialResident(const std::shared_ptr<const RTXPTMaterialAsset>& pAsset, const MaterialResidency*& pResidency, bool& BindingsChanged)
    {
        auto It = Materials.find(pAsset->AssetId);
        if (It != Materials.end())
        {
            pResidency = &It->second;
            return RTXPTErrorCode::Ok;
        }

        MaterialResidency Residency;
        Residency.Asset = pAsset;
        if (!MaterialRows.Allocate(1, Residency.Row))
        {
            GrowMaterialRows(NextCapacity(MaterialRows.GetCapacity(), MaterialRows.GetCapacity() + 1u, kMinMaterialRows));
            MaterialRows.Allocate(1, Residency.Row);
        }

        // A failing or throwing step returns the row and the references acquired so far, exactly once. Prepare reports
        // a throw as OutOfMemory and keeps the builder.
        TextureBinding Binding;
        bool           TextureHeld = false;
        const auto     Rollback    = [&]() {
            if (TextureHeld)
                ReleaseTextureSlot(Binding.Texture, BindingsChanged);
            ReleaseMaterialResidency(Residency, BindingsChanged);
        };
        RTXPTErrorCode Code = RTXPTErrorCode::Ok;
        try
        {
            // Each local reference independently selects a view and a sampler, even for repeated views.
            Residency.Bindings.reserve(pAsset->Textures.size());
            for (size_t i = 0; i < pAsset->Textures.size(); ++i)
            {
                if (!AcquireTextureSlot(pAsset->Textures[i], Binding.Texture, BindingsChanged))
                {
                    LOG_ERROR_MESSAGE("RTXPT material textures exceed the bindless table for ", pAsset->Name);
                    Code = RTXPTErrorCode::BindlessTableExceeded;
                    break;
                }
                TextureHeld = true;

                const SamplerDesc Desc = pAsset->TextureSamplers.empty() ? RTXPTDefaultMaterialSamplerDesc() : pAsset->TextureSamplers[i];
                Code                   = AcquireSamplerSlot(Desc, Binding.Sampler, BindingsChanged);
                if (Code != RTXPTErrorCode::Ok)
                    break;
                Residency.Bindings.push_back(Binding); // Reserved, so it cannot throw.
                TextureHeld = false;
            }
            if (Code == RTXPTErrorCode::Ok)
            {
                MaterialData[Residency.Row] = MakeResidentMaterialData(pAsset->Data, Residency);
                DirtyMaterialRows.push_back(Residency.Row);
                // Copy rather than move, so that a throwing insertion leaves the residency to the rollback.
                pResidency = &Materials.emplace(pAsset->AssetId, Residency).first->second;
            }
        }
        catch (const std::bad_alloc&)
        {
            Rollback();
            throw;
        }
        if (Code != RTXPTErrorCode::Ok)
            Rollback();
        return Code;
    }

    // Rebases the local texture index of each usage into the bindless table and records the sampler of that
    // reference. A usage without a texture gets index zero and the default sampler.
    static MaterialPTData MakeResidentMaterialData(const MaterialPTData& AssetData, const MaterialResidency& Residency)
    {
        MaterialPTData Data = AssetData;
        std::fill(std::begin(Data.samplerIndices), std::end(Data.samplerIndices), 0u);

        const auto RebaseUsage = [&](Uint32 Flag, Uint32& Index, RTXPTSamplerSlot Usage) {
            const bool           HasTexture = (Data.flags & Flag) != 0u;
            const TextureBinding Binding    = HasTexture ? Residency.Bindings[Index] : TextureBinding{};
            Index                           = Binding.Texture;
            SetMaterialSamplerIndex(Data, Usage, Binding.Sampler);
        };
        RebaseUsage(kMaterialFlag_HasBaseColorTexture, Data.baseColorTextureIndex, RTXPTSamplerSlot::BaseColor);
        RebaseUsage(kMaterialFlag_HasMetallicRoughnessTexture, Data.metallicRoughnessTextureIndex, RTXPTSamplerSlot::MetallicRoughness);
        RebaseUsage(kMaterialFlag_HasNormalTexture, Data.normalTextureIndex, RTXPTSamplerSlot::Normal);
        RebaseUsage(kMaterialFlag_HasEmissiveTexture, Data.emissiveTextureIndex, RTXPTSamplerSlot::Emissive);
        RebaseUsage(kMaterialFlag_HasTransmissionTexture, Data.transmissionTextureIndex, RTXPTSamplerSlot::Transmission);
        RebaseUsage(kMaterialFlag_HasThicknessTexture, Data.thicknessTextureIndex, RTXPTSamplerSlot::Thickness);
        RebaseUsage(kMaterialFlag_HasCelshadeMaskTexture, Data.celshadeMaskTextureIndex, RTXPTSamplerSlot::CelshadeMask);
        return Data;
    }

    // Recreates the signature of the sampler table when its size changed, and its binding when an entry changed.
    // Work recorded with the previous binding keeps it.
    RTXPTErrorCode UpdateSamplerBinding()
    {
        if (SamplerSRB && SamplerSRBTable == SamplerTable)
            return RTXPTErrorCode::Ok;

        const Uint32 SamplerCount = static_cast<Uint32>(SamplerTable.size());
        if (!SamplerSignature || GetRTXPTMaterialSamplerCount(SamplerSignature) != SamplerCount)
        {
            SamplerSignature.Release();
            CreateRTXPTMaterialSamplerSignature(Device, SamplerCount, &SamplerSignature);
        }
        SamplerSRB.Release();
        if (SamplerSignature)
            SamplerSignature->CreateShaderResourceBinding(&SamplerSRB, true);
        IShaderResourceVariable* pSamplers = SamplerSRB ? SamplerSRB->GetVariableByName(SHADER_TYPE_RAY_CLOSEST_HIT, kRTXPTMaterialSamplersName) : nullptr;
        if (pSamplers == nullptr)
        {
            SamplerSRB.Release();
            return RTXPTErrorCode::MaterialSamplerFailed;
        }
        pSamplers->SetArray(SamplerTable.data(), 0, SamplerCount);
        SamplerSRBTable = SamplerTable;
        return RTXPTErrorCode::Ok;
    }

    // Releases the residency of assets that no snapshot and no repository holds anymore.
    void EvictReleasedAssets(bool& BindingsChanged)
    {
        for (auto It = Geometries.begin(); It != Geometries.end();)
        {
            if (!It->second.Asset.expired())
            {
                ++It;
                continue;
            }
            const Uint64 GeometryId = It->first;
            for (auto BLASIt = BLASes.begin(); BLASIt != BLASes.end();)
                BLASIt = BLASIt->first.GeometryId == GeometryId ? BLASes.erase(BLASIt) : std::next(BLASIt);
            Vertices.Ranges.Free(It->second.VertexBase, It->second.VertexCount);
            Indices.Ranges.Free(It->second.IndexBase, It->second.IndexCount);
            SkinData.Ranges.Free(It->second.SkinBase, It->second.SkinCount);
            if (It->second.NormalSkinCount != 0)
                SkinData.Ranges.Free(It->second.NormalSkinBase, It->second.NormalSkinCount);
            It = Geometries.erase(It);
        }
        for (auto It = Materials.begin(); It != Materials.end();)
        {
            if (!It->second.Asset.expired())
            {
                ++It;
                continue;
            }
            ReleaseMaterialResidency(It->second, BindingsChanged);
            It = Materials.erase(It);
        }
    }

    bool BuildBLAS(IDeviceContext* pContext, IBottomLevelAS* pBLAS, const BLASBuildTriangleData* pTriangles, Uint32 TriangleCount, bool Update = false)
    {
        const Uint64 ScratchSize = Update ? pBLAS->GetScratchBufferSizes().Update : pBLAS->GetScratchBufferSizes().Build;
        if (!BLASScratch || BLASScratch->GetDesc().Size < ScratchSize)
        {
            BLASScratch.Release();
            Device->CreateBuffer(MakeBufferDesc("RTXPT BLAS scratch buffer", std::max<Uint64>(ScratchSize, 1u << 16), BIND_RAY_TRACING, BUFFER_MODE_UNDEFINED, 0),
                                 nullptr, &BLASScratch);
            if (!BLASScratch)
                return false;
        }
        BuildBLASAttribs Attribs;
        Attribs.pBLAS                       = pBLAS;
        Attribs.BLASTransitionMode          = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.GeometryTransitionMode      = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.pTriangleData               = pTriangles;
        Attribs.TriangleDataCount           = TriangleCount;
        Attribs.pScratchBuffer              = BLASScratch;
        Attribs.ScratchBufferTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.Update                      = Update;
        pContext->BuildBLAS(Attribs);
        return true;
    }

    // The BLAS of one mesh of a resident geometry: one geometry per primitive, opaque unless its material needs
    // any-hit filtering. Rigid meshes read the vertex arena; skinned instances read their skinned vertices from
    // VertexBase and update their existing BLAS.
    bool BuildMeshBLAS(IDeviceContext* pContext, const RTXPTGeometryAsset& Geometry, const GeometryResidency& Residency, Uint32 MeshIndex, const std::vector<Uint64>& AnyHitMask, IBuffer* pVertexBuffer, Uint32 VertexBase, RefCntAutoPtr<IBottomLevelAS>& pBLAS)
    {
        const bool                         Skinned = Geometry.IsDeformable();
        const bool                         Update  = Skinned && pBLAS != nullptr;
        const RTXPTGeometryMesh&           Mesh    = Geometry.Meshes[MeshIndex];
        std::vector<std::string>           Names(Mesh.Primitives.size());
        std::vector<BLASTriangleDesc>      Descs(Mesh.Primitives.size());
        std::vector<BLASBuildTriangleData> Triangles(Mesh.Primitives.size());
        for (size_t i = 0; i < Mesh.Primitives.size(); ++i)
        {
            const RTXPTGeometryPrimitiveDesc& Primitive = Mesh.Primitives[i];
            const bool                        Indexed   = Primitive.IndexCount > 0;
            const bool                        AnyHit    = (AnyHitMask[i / 64] >> (i % 64)) & 1u;
            Names[i]                                    = "primitive " + std::to_string(i);

            BLASTriangleDesc& Desc    = Descs[i];
            Desc.GeometryName         = Names[i].c_str();
            Desc.MaxVertexCount       = Indexed ? Geometry.VertexCount : Primitive.VertexCount;
            Desc.VertexValueType      = VT_FLOAT32;
            Desc.VertexComponentCount = 3;
            Desc.MaxPrimitiveCount    = (Indexed ? Primitive.IndexCount : Primitive.VertexCount) / 3u;
            Desc.IndexType            = Indexed ? VT_UINT32 : VT_UNDEFINED;

            BLASBuildTriangleData& Data = Triangles[i];
            Data.GeometryName           = Desc.GeometryName;
            Data.pVertexBuffer          = pVertexBuffer;
            Data.VertexOffset           = Uint64{VertexBase + (Indexed ? 0u : Primitive.FirstVertex)} * kGeometryVertexStride;
            Data.VertexStride           = kGeometryVertexStride;
            Data.VertexCount            = Desc.MaxVertexCount;
            Data.VertexValueType        = VT_FLOAT32;
            Data.VertexComponentCount   = 3;
            Data.PrimitiveCount         = Desc.MaxPrimitiveCount;
            // Alpha-tested and ExcludeFromNEE materials need programmable candidate filtering; everything else stays
            // opaque to skip any-hit entirely.
            Data.Flags = AnyHit ? RAYTRACING_GEOMETRY_FLAG_NONE : RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            if (Indexed)
            {
                Data.pIndexBuffer = Indices.Buffer;
                Data.IndexOffset  = Uint64{Residency.IndexBase + Primitive.FirstIndex} * sizeof(Uint32);
                Data.IndexType    = VT_UINT32;
            }
        }

        RefCntAutoPtr<IBottomLevelAS> NewBLAS;
        if (!Update)
        {
            const std::string Name = "RTXPT BLAS " + Geometry.Name + " mesh " + std::to_string(MeshIndex);
            BottomLevelASDesc Desc;
            Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
            Desc.Name                 = Name.c_str();
            Desc.Flags                = Skinned ? RAYTRACING_BUILD_AS_ALLOW_UPDATE | RAYTRACING_BUILD_AS_PREFER_FAST_BUILD : RAYTRACING_BUILD_AS_PREFER_FAST_TRACE;
            Desc.pTriangles           = Descs.data();
            Desc.TriangleCount        = static_cast<Uint32>(Descs.size());
            Device->CreateBLAS(Desc, &NewBLAS);
            if (!NewBLAS)
                return false;
        }
        if (!BuildBLAS(pContext, Update ? pBLAS.RawPtr() : NewBLAS.RawPtr(), Triangles.data(), static_cast<Uint32>(Triangles.size()), Update))
            return false;
        if (!Update)
            pBLAS = std::move(NewBLAS);
        ++(Update ? Stats.SkinnedBLASUpdateCount : Skinned ? Stats.SkinnedBLASBuildCount : Stats.RigidBLASBuildCount);
        return true;
    }

    void FreeSkinnedRanges(const SkinnedInstance& Instance)
    {
        SkinnedVertices.Ranges.Free(Instance.Vertices.AllocationBase, Instance.Vertices.VertexCount * RTXPTSkinnedVertexHistory::RangeCount);
        if (Instance.HasDirections())
            Directions.Ranges.Free(Instance.DirectionBase, Instance.Vertices.VertexCount);
    }

    // Shading only reads the current frame's directions. A late stream for a stationary pose
    // must not move the position history or cause a BLAS update.
    bool PrepareDirections(IDeviceContext* pContext, SkinnedInstance& Instance, const RTXPTInstanceVertices& Source, bool& BindingsChanged)
    {
        if (!Source.pDirections || Instance.DirectionRevision == Source.Revision)
            return true;

        const Uint32 Count = Instance.Vertices.VertexCount;
        if (!Instance.HasDirections() && !Directions.Allocate(Device, pContext, Count, Instance.DirectionBase, BindingsChanged))
            return false;
        pContext->CopyBuffer(Source.pDirections, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                             Directions.Buffer, Uint64{Instance.DirectionBase} * Directions.Stride,
                             Uint64{Count} * Directions.Stride, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        Instance.DirectionRevision = Source.Revision;
        ++Stats.ExternalDirectionCopyCount;
        return true;
    }

    // Refreshes changed vertices from host buffers or joint palettes and builds or updates their BLASes.
    RTXPTErrorCode PrepareSkinnedInstances(IDeviceContext* pContext, std::vector<SkinJob>& Jobs, std::vector<TLASBuildInstanceData>& TLASInstances, bool& BindingsChanged)
    {
        std::vector<float4x4> Palette;
        std::vector<Uint32>   JointBases(Jobs.size(), 0u);
        for (size_t i = 0; i < Jobs.size(); ++i)
        {
            if (!Jobs[i].RefreshVertices || Jobs[i].pState->Geometry->ExternalVertices)
                continue;
            JointBases[i] = static_cast<Uint32>(Palette.size());
            Palette.insert(Palette.end(), Jobs[i].pState->Pose->begin(), Jobs[i].pState->Pose->end());
        }
        if (!Palette.empty())
        {
            if (!Skinning.IsReady() && !Skinning.Initialize(Device, CreateInfo.pEngineFactory, CreateInfo.pStateCache, CreateInfo.pPSOCache))
                return RTXPTErrorCode::SkinningPassFailed;
            bool PaletteRecreated = false;
            if (!JointMatrices.Upload(Device, pContext, Palette, PaletteRecreated))
                return RTXPTErrorCode::JointPaletteFailed;
            RTXPTSkinningBindings Bindings;
            Bindings.pSourceVertices  = Vertices.Buffer;
            Bindings.pSkinData        = SkinData.Buffer;
            Bindings.pJointMatrices   = JointMatrices.Buffer;
            Bindings.pSkinnedVertices = SkinnedVertices.Buffer;
            if (!Skinning.Bind(Bindings))
                return RTXPTErrorCode::SkinningBindingsFailed;
        }

        for (size_t i = 0; i < Jobs.size(); ++i)
        {
            SkinJob&                  Job      = Jobs[i];
            SkinnedInstance&          Instance = *Job.pInstance;
            const RTXPTGeometryAsset& Geometry = *Job.pState->Geometry;
            if (Job.RefreshVertices)
            {
                if (Geometry.ExternalVertices)
                {
                    // Hit and emissive shaders address one shared arena. Keep its last published range for motion
                    // and refresh only changed contents.
                    pContext->CopyBuffer(Job.pState->Vertices.pBuffer, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
                                         SkinnedVertices.Buffer, Uint64{Instance.Vertices.OutputBase} * kGeometryVertexStride,
                                         Uint64{Geometry.VertexCount} * kGeometryVertexStride, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                    ++Stats.ExternalVertexCopyCount;
                }
                else
                {
                    RTXPTSkinningDispatch Range;
                    Range.SourceVertexBase = Job.pGeometry->VertexBase;
                    Range.DestVertexBase   = Instance.Vertices.OutputBase;
                    Range.JointBase        = JointBases[i];
                    Range.VertexCount      = Instance.Vertices.VertexCount;
                    Range.SkinBase         = Job.pGeometry->SkinBase;
                    Range.NormalSkinBase   = Job.pGeometry->NormalSkinBase;
                    if (!Skinning.Dispatch(pContext, Range))
                    {
                        LOG_ERROR_MESSAGE("RTXPT skinning dispatch failed for ", Geometry.Name);
                        return RTXPTErrorCode::SkinningDispatchFailed;
                    }
                    ++Stats.SkinningDispatchCount;
                }
            }
            if (Instance.NeedsBLASRebuild)
                Instance.BLAS.Release();
            // The BLAS of external vertices reads the host stream directly.
            IBuffer* pVertices  = SkinnedVertices.Buffer.RawPtr();
            Uint32   VertexBase = Instance.Vertices.OutputBase;
            if (Geometry.ExternalVertices)
            {
                pVertices  = Job.pState->Vertices.pBuffer.RawPtr();
                VertexBase = 0;
            }
            if ((Job.RefreshVertices || !Instance.BLAS) &&
                !BuildMeshBLAS(pContext, Geometry, *Job.pGeometry, Job.pState->MeshIndex, Instance.AnyHitMask, pVertices, VertexBase, Instance.BLAS))
            {
                LOG_ERROR_MESSAGE("RTXPT skinned BLAS build failed for ", Geometry.Name);
                return RTXPTErrorCode::BLASBuildFailed;
            }
            Instance.Vertices.PoseRevision     = Job.pState->PoseRevision;
            Instance.NeedsBLASRebuild          = false;
            TLASInstances[Job.TLASIndex].pBLAS = Instance.BLAS;
        }
        return RTXPTErrorCode::Ok;
    }

    // An empty scene still needs a TLAS: it holds one instance of this BLAS that no ray mask selects.
    bool BuildPlaceholderBLAS(IDeviceContext* pContext)
    {
        if (PlaceholderBLAS)
            return true;
        const float3 Positions[3] = {float3{0, 0, 0}, float3{1, 0, 0}, float3{0, 1, 0}};
        BufferData   Data{Positions, sizeof(Positions)};
        BufferDesc   VertexDesc = MakeBufferDesc("RTXPT placeholder BLAS vertices", sizeof(Positions), BIND_RAY_TRACING, BUFFER_MODE_UNDEFINED, 0);
        VertexDesc.Usage        = USAGE_IMMUTABLE;
        RefCntAutoPtr<IBuffer> Vertices;
        Device->CreateBuffer(VertexDesc, &Data, &Vertices);
        if (!Vertices)
            return false;

        BLASTriangleDesc Triangle;
        Triangle.GeometryName         = "placeholder";
        Triangle.MaxVertexCount       = 3;
        Triangle.VertexValueType      = VT_FLOAT32;
        Triangle.VertexComponentCount = 3;
        Triangle.MaxPrimitiveCount    = 1;
        BottomLevelASDesc Desc;
        Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
        Desc.Name                 = "RTXPT placeholder BLAS";
        Desc.pTriangles           = &Triangle;
        Desc.TriangleCount        = 1;
        RefCntAutoPtr<IBottomLevelAS> BLAS;
        Device->CreateBLAS(Desc, &BLAS);
        if (!BLAS)
            return false;

        BLASBuildTriangleData Build;
        Build.GeometryName         = Triangle.GeometryName;
        Build.pVertexBuffer        = Vertices;
        Build.VertexStride         = sizeof(float3);
        Build.VertexCount          = 3;
        Build.VertexValueType      = VT_FLOAT32;
        Build.VertexComponentCount = 3;
        Build.PrimitiveCount       = 1;
        Build.Flags                = RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        if (!BuildBLAS(pContext, BLAS, &Build, 1))
            return false;
        PlaceholderVertices = std::move(Vertices);
        PlaceholderBLAS     = std::move(BLAS);
        return true;
    }

    // Builds the TLAS of Storage from Instances, creating a larger one when they do not fit. Storage is empty after a build
    // that failed, so that no TLAS without content, or with that of an earlier frame, is taken for a built one.
    bool BuildTLAS(IDeviceContext* pContext, TLASStorage& Storage, const std::vector<TLASBuildInstanceData>& Instances, bool& BindingsChanged)
    {
        const Uint32 Count = static_cast<Uint32>(Instances.size());
        if (!Storage.TLAS || Storage.TLAS->GetDesc().MaxInstanceCount < Count)
        {
            const Uint32   Capacity = NextCapacity(Storage.TLAS ? Storage.TLAS->GetDesc().MaxInstanceCount : 0u, Count, kMinTLASInstances);
            TopLevelASDesc Desc;
            Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
            Desc.Name                 = Storage.Name;
            Desc.MaxInstanceCount     = Capacity;
            Desc.Flags                = RAYTRACING_BUILD_AS_PREFER_FAST_TRACE;
            RefCntAutoPtr<ITopLevelAS> NewTLAS;
            RefCntAutoPtr<IBuffer>     InstanceBuffer;
            RefCntAutoPtr<IBuffer>     Scratch;
            Device->CreateTLAS(Desc, &NewTLAS);
            if (!NewTLAS)
                return false;
            Device->CreateBuffer(MakeBufferDesc(Storage.InstanceName, Uint64{Capacity} * TLAS_INSTANCE_DATA_SIZE, BIND_RAY_TRACING, BUFFER_MODE_UNDEFINED, 0),
                                 nullptr, &InstanceBuffer);
            Device->CreateBuffer(MakeBufferDesc(Storage.ScratchName, std::max<Uint64>(NewTLAS->GetScratchBufferSizes().Build, 1u), BIND_RAY_TRACING, BUFFER_MODE_UNDEFINED, 0),
                                 nullptr, &Scratch);
            if (!InstanceBuffer || !Scratch)
                return false;
            Storage.TLAS           = std::move(NewTLAS);
            Storage.InstanceBuffer = std::move(InstanceBuffer);
            Storage.Scratch        = std::move(Scratch);
            ++Stats.TLASCreateCount;
            BindingsChanged = true;
        }

        BuildTLASAttribs Attribs;
        Attribs.pTLAS                        = Storage.TLAS;
        Attribs.TLASTransitionMode           = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.BLASTransitionMode           = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.pInstances                   = Instances.data();
        Attribs.InstanceCount                = Count;
        Attribs.pInstanceBuffer              = Storage.InstanceBuffer;
        Attribs.InstanceBufferTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.HitGroupStride               = Storage.HitGroupStride;
        Attribs.BindingMode                  = Storage.BindingMode;
        Attribs.pScratchBuffer               = Storage.Scratch;
        Attribs.ScratchBufferTransitionMode  = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        Attribs.Update                       = false;
        pContext->BuildTLAS(Attribs);
        // The build does not report a failure: it ends early when the TLAS cannot take the instances, which invalidates its
        // hit group range. The instance count is kept then, and the binding mode it gets is a valid one.
        if (Storage.TLAS->GetBuildInfo().FirstContributionToHitGroupIndex != Attribs.BaseContributionToHitGroupIndex)
        {
            LOG_ERROR_MESSAGE("The build of the ", Storage.Name, " failed");
            Storage.Release();
            return false;
        }
        return true;
    }

    // The unit quad of the effects: two triangles over x and y from 0 to 1, whose object space position is the
    // effect's (u, v). Its geometry is not opaque and reports each triangle once, so an effect ray visits every effect
    // it crosses once.
    bool BuildEffectQuadBLAS(IDeviceContext* pContext)
    {
        if (EffectQuadBLAS)
            return true;
        const float3 Positions[] = {float3{0, 0, 0}, float3{1, 0, 0}, float3{1, 1, 0}, float3{0, 0, 0}, float3{1, 1, 0}, float3{0, 1, 0}};
        const Uint32 VertexCount = static_cast<Uint32>(std::size(Positions));
        BufferData   Data{Positions, sizeof(Positions)};
        BufferDesc   VertexDesc = MakeBufferDesc("RTXPT effect quad vertices", sizeof(Positions), BIND_RAY_TRACING, BUFFER_MODE_UNDEFINED, 0);
        VertexDesc.Usage        = USAGE_IMMUTABLE;
        RefCntAutoPtr<IBuffer> QuadVertices;
        Device->CreateBuffer(VertexDesc, &Data, &QuadVertices);
        if (!QuadVertices)
            return false;

        BLASTriangleDesc Triangle;
        Triangle.GeometryName         = "effect quad";
        Triangle.MaxVertexCount       = VertexCount;
        Triangle.VertexValueType      = VT_FLOAT32;
        Triangle.VertexComponentCount = 3;
        Triangle.MaxPrimitiveCount    = VertexCount / 3u;
        BottomLevelASDesc Desc;
        Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
        Desc.Name                 = "RTXPT effect quad BLAS";
        Desc.pTriangles           = &Triangle;
        Desc.TriangleCount        = 1;
        RefCntAutoPtr<IBottomLevelAS> BLAS;
        Device->CreateBLAS(Desc, &BLAS);
        if (!BLAS)
            return false;

        BLASBuildTriangleData Build;
        Build.GeometryName         = Triangle.GeometryName;
        Build.pVertexBuffer        = QuadVertices;
        Build.VertexStride         = sizeof(float3);
        Build.VertexCount          = VertexCount;
        Build.VertexValueType      = VT_FLOAT32;
        Build.VertexComponentCount = 3;
        Build.PrimitiveCount       = VertexCount / 3u;
        Build.Flags                = RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANY_HIT_INVOCATION;
        if (!BuildBLAS(pContext, BLAS, &Build, 1))
            return false;
        EffectQuadVertices = std::move(QuadVertices);
        EffectQuadBLAS     = std::move(BLAS);
        return true;
    }

    // Makes the materials of Effects resident, and appends to Records the record of each effect whose material is, to
    // Traced its description and to EffectMask its mask. An effect whose material cannot become resident, as the
    // bindless table is full, is left out rather than failing the scene.
    void MakeEffectsResident(const std::vector<RTXPTSceneEffect>&      Effects,
                             std::vector<RTXPTEffectData>&             Records,
                             std::vector<const RTXPTSceneEffectDesc*>& Traced,
                             Uint8&                                    EffectMask,
                             bool&                                     BindingsChanged)
    {
        Records.reserve(Effects.size());
        Traced.reserve(Effects.size());
        for (const RTXPTSceneEffect& Effect : Effects)
        {
            const MaterialResidency* pMaterial = nullptr;
            if (MakeMaterialResident(Effect.Material, pMaterial, BindingsChanged) != RTXPTErrorCode::Ok)
                continue;
            RTXPTEffectData Record;
            Record.Color         = Effect.Desc.Color;
            Record.MaterialID    = pMaterial->Row;
            Record.TextureGamma  = Effect.Desc.TextureGamma;
            Record.BlendShift    = Effect.Desc.BlendShift;
            Record.EmissionScale = Effect.Desc.EmissionScale;
            Records.push_back(Record);
            Traced.push_back(&Effect.Desc);
            EffectMask |= Effect.Desc.Mask;
        }
    }

    // The instances of the effect TLAS: the instance of each effect of Traced, its instance ID the index of the effect's
    // record, or without effects one instance that no ray sees, as the TLAS stays bound. Names holds their names.
    void MakeEffectInstances(const std::vector<const RTXPTSceneEffectDesc*>& Traced,
                             std::vector<TLASBuildInstanceData>&             Instances,
                             std::vector<std::string>&                       Names) const
    {
        static constexpr char PlaceholderName[] = "placeholder";

        Instances.reserve(std::max<size_t>(Traced.size(), 1u));
        Names.reserve(Instances.capacity());
        for (size_t i = 0; i < Traced.size(); ++i)
        {
            const RTXPTSceneEffectDesc& Desc = *Traced[i];
            // The quad spans Right and Up from Origin; its z axis only needs to keep the transform invertible.
            const float3   Normal = normalize(cross(Desc.Right, Desc.Up));
            const float4x4 Transform{float4{Desc.Right, 0}, float4{Desc.Up, 0}, float4{Normal, 0}, float4{Desc.Origin, 1}};
            Names.push_back(std::to_string(i));
            TLASBuildInstanceData Instance;
            Instance.pBLAS                       = EffectQuadBLAS;
            Instance.Transform                   = ToInstanceMatrix(Transform);
            Instance.CustomId                    = static_cast<Uint32>(i);
            Instance.Flags                       = RAYTRACING_INSTANCE_TRIANGLE_FACING_CULL_DISABLE | RAYTRACING_INSTANCE_FORCE_NO_OPAQUE;
            Instance.Mask                        = Desc.Mask;
            Instance.ContributionToHitGroupIndex = kEffectHitGroupIndex;
            Instances.push_back(Instance);
        }
        if (Instances.empty())
        {
            Names.push_back(PlaceholderName);
            TLASBuildInstanceData Instance;
            Instance.pBLAS                       = EffectQuadBLAS;
            Instance.Mask                        = 0;
            Instance.ContributionToHitGroupIndex = kEffectHitGroupIndex;
            Instances.push_back(Instance);
        }
        for (size_t i = 0; i < Instances.size(); ++i)
            Instances[i].InstanceName = Names[i].c_str();
    }

    // Builds the effect TLAS and records of the effects of Snapshot, making their materials resident, unless they are
    // the effects last built and none of them was left out.
    RTXPTErrorCode PrepareEffects(IDeviceContext* pContext, const RTXPTSceneSnapshot& Snapshot, bool& BindingsChanged)
    {
        std::vector<RTXPTEffectData>             Records;
        std::vector<const RTXPTSceneEffectDesc*> Traced;
        Uint8                                    EffectMask = 0;
        MakeEffectsResident(*Snapshot.Effects, Records, Traced, EffectMask, BindingsChanged);
        const Uint32 DroppedEffectCount = static_cast<Uint32>(Snapshot.Effects->size() - Traced.size());
        // Effects left out may fit now, so the TLAS is rebuilt until all of them are traced.
        if (EffectTLAS.TLAS && Snapshot.Effects == BuiltEffects && DroppedEffectCount == 0 && BuiltDroppedEffectCount == 0)
            return RTXPTErrorCode::Ok;

        // The records change before the TLAS: until both are rebuilt they describe no built effects.
        BuiltEffects.reset();
        if (!BuildEffectQuadBLAS(pContext) || !EffectRecords.Upload(Device, pContext, Records, BindingsChanged))
            return RTXPTErrorCode::SceneTablesFailed;
        std::vector<TLASBuildInstanceData> Instances;
        std::vector<std::string>           InstanceNames;
        MakeEffectInstances(Traced, Instances, InstanceNames);
        if (!BuildTLAS(pContext, EffectTLAS, Instances, BindingsChanged))
            return RTXPTErrorCode::SceneTablesFailed;
        ++Stats.EffectTLASBuildCount;
        BuiltEffects            = Snapshot.Effects;
        BuiltEffectMask         = EffectMask;
        BuiltDroppedEffectCount = DroppedEffectCount;
        return RTXPTErrorCode::Ok;
    }

    // The number of words of BLASKey::AnyHitMask, which holds a bit for each primitive.
    static size_t GetAnyHitMaskSize(size_t PrimitiveCount)
    {
        return (PrimitiveCount + 63u) / 64u;
    }

    // Gives the BLAS of the mesh of Key, whose geometry is Geometry, resident as Residency and not deformable, and builds it on
    // first use. Its buffers stay those of Residency.
    RTXPTErrorCode AcquireRigidBLAS(IDeviceContext* pContext, const BLASKey& Key, const RTXPTGeometryAsset& Geometry, const GeometryResidency& Residency, Uint64 PrepareIndex, IBottomLevelAS*& pBLAS)
    {
        BLASEntry& Entry = BLASes[Key];
        if (!Entry.BLAS &&
            !BuildMeshBLAS(pContext, Geometry, Residency, Key.MeshIndex, Key.AnyHitMask, Vertices.Buffer, Residency.VertexBase, Entry.BLAS))
        {
            BLASes.erase(Key);
            LOG_ERROR_MESSAGE("RTXPT BLAS build failed for ", Geometry.Name);
            return RTXPTErrorCode::BLASBuildFailed;
        }
        Entry.LastUsed = PrepareIndex;
        pBLAS          = Entry.BLAS;
        return RTXPTErrorCode::Ok;
    }

    // Appends the sky occluder State to Occluders, making its geometry resident. Every material of it is opaque to the rays
    // that find sky occluders.
    RTXPTErrorCode AddSkyOccluder(IDeviceContext* pContext, const RTXPTSceneInstanceState& State, Uint64 PrepareIndex, std::vector<SkyOccluder>& Occluders, bool& BindingsChanged)
    {
        const GeometryResidency* pGeometry    = nullptr;
        const RTXPTErrorCode     GeometryCode = MakeGeometryResident(pContext, State.Geometry, pGeometry, BindingsChanged);
        if (GeometryCode != RTXPTErrorCode::Ok)
            return GeometryCode;

        const size_t PrimitiveCount = State.Geometry->Meshes[State.MeshIndex].Primitives.size();
        BLASKey      Key;
        Key.GeometryId = State.Geometry->AssetId;
        Key.MeshIndex  = State.MeshIndex;
        Key.AnyHitMask.assign(GetAnyHitMaskSize(PrimitiveCount), 0u);

        IBottomLevelAS*      pBLAS    = nullptr;
        const RTXPTErrorCode BLASCode = AcquireRigidBLAS(pContext, Key, *State.Geometry, *pGeometry, PrepareIndex, pBLAS);
        if (BLASCode != RTXPTErrorCode::Ok)
            return BLASCode;

        SkyOccluder Occluder;
        Occluder.BLAS             = pBLAS;
        Occluder.Transform        = State.Transform;
        Occluder.MirroredVertices = State.MirroredVertices;
        Occluders.push_back(std::move(Occluder));
        return RTXPTErrorCode::Ok;
    }

    // Builds the TLAS of Occluders, unless they are those it was last built with. Without any it holds one instance that no ray
    // sees, as it stays bound.
    RTXPTErrorCode PrepareSkyOccluders(IDeviceContext* pContext, std::vector<SkyOccluder>&& Occluders, bool& BindingsChanged)
    {
        if (SkyTLAS.TLAS && Occluders == BuiltSkyOccluders)
            return RTXPTErrorCode::Ok;

        std::vector<TLASBuildInstanceData> Instances;
        std::vector<std::string>           InstanceNames;
        for (size_t i = 0; i < Occluders.size(); ++i)
        {
            InstanceNames.push_back(std::to_string(i));
            TLASBuildInstanceData Instance;
            Instance.pBLAS     = Occluders[i].BLAS;
            Instance.Transform = ToInstanceMatrix(Occluders[i].Transform);
            // Front faces wind counterclockwise in the right-handed space of the geometry, which is clockwise in the
            // left-handed one that ray tracing tells them in: its default. Those of mirrored vertices wind the other way.
            Instance.Flags                       = Occluders[i].MirroredVertices ? RAYTRACING_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE : RAYTRACING_INSTANCE_NONE;
            Instance.ContributionToHitGroupIndex = kSkyHitGroupIndex;
            Instances.push_back(Instance);
        }
        if (Instances.empty())
        {
            InstanceNames.push_back("placeholder");
            TLASBuildInstanceData Instance;
            Instance.pBLAS                       = PlaceholderBLAS;
            Instance.Mask                        = 0;
            Instance.ContributionToHitGroupIndex = kSkyHitGroupIndex;
            Instances.push_back(Instance);
        }
        for (size_t i = 0; i < Instances.size(); ++i)
            Instances[i].InstanceName = InstanceNames[i].c_str();

        BuiltSkyOccluders.clear();
        if (!BuildTLAS(pContext, SkyTLAS, Instances, BindingsChanged))
        {
            SkyTLAS.Release();
            return RTXPTErrorCode::SceneTablesFailed;
        }
        BuiltSkyOccluders = std::move(Occluders);
        return RTXPTErrorCode::Ok;
    }

    // An instance that views see behind sky occluders: its index among the instances of the scene TLAS, and its mask there.
    struct BehindSkyInstance
    {
        size_t TLASIndex = 0;
        Uint8  Mask      = 0;
    };

    // Builds the TLAS of BehindSky from SceneInstances, those of the scene TLAS with their final BLASes and names. Without any
    // it holds one instance that no ray sees, as it stays bound, and is not built again.
    RTXPTErrorCode PrepareBehindSkyInstances(IDeviceContext* pContext, const std::vector<BehindSkyInstance>& BehindSky, const std::vector<TLASBuildInstanceData>& SceneInstances, bool& BindingsChanged)
    {
        if (BehindSkyTLAS.TLAS && BehindSky.empty() && BuiltBehindSkyMask == 0)
            return RTXPTErrorCode::Ok;

        std::vector<TLASBuildInstanceData> Instances;
        Instances.reserve(std::max<size_t>(BehindSky.size(), 1u));
        Uint8 Mask = 0;
        for (const BehindSkyInstance& Behind : BehindSky)
        {
            TLASBuildInstanceData Instance       = SceneInstances[Behind.TLASIndex];
            Instance.Mask                        = Behind.Mask;
            Instance.ContributionToHitGroupIndex = kBehindSkyHitGroupIndex;
            Instances.push_back(Instance);
            Mask |= Behind.Mask;
        }
        if (Instances.empty())
        {
            TLASBuildInstanceData Instance;
            Instance.InstanceName                = "placeholder";
            Instance.pBLAS                       = PlaceholderBLAS;
            Instance.Mask                        = 0;
            Instance.ContributionToHitGroupIndex = kBehindSkyHitGroupIndex;
            Instances.push_back(Instance);
        }

        if (!BuildTLAS(pContext, BehindSkyTLAS, Instances, BindingsChanged))
        {
            BehindSkyTLAS.Release();
            BuiltBehindSkyMask = 0;
            return RTXPTErrorCode::SceneTablesFailed;
        }
        BuiltBehindSkyMask = Mask;
        return RTXPTErrorCode::Ok;
    }

    // The index in Records of *pCelshade, added unless the last record equals it, as those of the primitives of an instance
    // often do; kRTXPTNoCelshadeIndex for a null pCelshade.
    static Uint32 AddCelshadeRecord(const RTXPTCelshadeData* pCelshade, std::vector<RTXPTCelshadeData>& Records)
    {
        if (pCelshade == nullptr)
            return kRTXPTNoCelshadeIndex;
        if (!(Records.back() == *pCelshade))
            Records.push_back(*pCelshade);
        return static_cast<Uint32>(Records.size() - 1);
    }

    // The record of Light, whose material has a base color texture and the residency pMaterial; without one, a Spot light
    // has its cone alone.
    static RTXPTEntityLightData MakeEntityLightRecord(const RTXPTSceneEntityLightDesc& Light, const MaterialResidency* pMaterial)
    {
        static_assert(kEntityLightFlag_NoShadows >= (1u << kRTXPTEffectMaskBitCount), "The flags of an entity light lie above its view mask");
        static_assert(kEntityLightFlag_WindowedFalloff >= (1u << kRTXPTEffectMaskBitCount), "The flags of an entity light lie above its view mask");
        static_assert(kEntityLightFlag_Spot >= (1u << kRTXPTEffectMaskBitCount), "The flags of an entity light lie above its view mask");
        static_assert(kEntityLightFlag_OwnerCastsNoShadows >= (1u << kRTXPTEffectMaskBitCount), "The flags of an entity light lie above its view mask");
        static_assert(kEntityLightFlag_SpotTexture >= (1u << kRTXPTEffectMaskBitCount), "The flags of an entity light lie above its view mask");

        const bool   bSpot        = Light.Shape == RTXPTEntityLightShape::Spot;
        const bool   bProjects    = bSpot && pMaterial != nullptr;
        const Uint32 ShadowFlags  = (Light.CastShadows ? 0u : kEntityLightFlag_NoShadows) | (Light.OwnerCastsShadows ? 0u : kEntityLightFlag_OwnerCastsNoShadows);
        const Uint32 FalloffFlags = Light.Falloff == RTXPTEntityLightFalloff::Windowed ? kEntityLightFlag_WindowedFalloff : 0u;
        const Uint32 ShapeFlags   = (bSpot ? kEntityLightFlag_Spot : 0u) | (bProjects ? kEntityLightFlag_SpotTexture : 0u);

        RTXPTEntityLightData Record;
        Record.Position     = Light.Position;
        Record.Radius       = Light.Radius;
        Record.Color        = Light.Color;
        Record.MaskAndFlags = Light.Mask | ShadowFlags | FalloffFlags | ShapeFlags;
        if (bSpot)
        {
            Record.SpotAxis            = PackLightDirection(Light.Direction);
            Record.SpotCosOuterCone    = Light.CosOuterCone;
            Record.SpotCosConeSoftness = Light.CosInnerCone - Light.CosOuterCone;
            Record.SpotRange           = Light.Range;
        }
        if (bProjects)
        {
            const float3 Right    = cross(Light.Direction, Light.Up);
            Record.SpotUp         = normalize(cross(Right, Light.Direction));
            Record.SpotMaterialID = pMaterial->Row;
        }
        return Record;
    }

    // Makes the materials of the entity lights of Snapshot resident, and uploads the records of the lights when they
    // changed. A light whose material cannot become resident, as the bindless table is full, keeps the falloff of its
    // cone rather than failing the scene.
    RTXPTErrorCode PrepareEntityLights(IDeviceContext* pContext, const RTXPTSceneSnapshot& Snapshot, bool& BindingsChanged)
    {
        std::vector<RTXPTEntityLightData> Records;
        Records.reserve(Snapshot.EntityLights->size());
        Uint8 EntityLightMask = 0;
        bool  AllProjecting   = true;
        for (const RTXPTSceneEntityLight& Light : *Snapshot.EntityLights)
        {
            const MaterialResidency* pMaterial  = nullptr;
            const bool               HasTexture = Light.Material && (Light.Material->Data.flags & kMaterialFlag_HasBaseColorTexture) != 0u;
            if (HasTexture && MakeMaterialResident(Light.Material, pMaterial, BindingsChanged) != RTXPTErrorCode::Ok)
            {
                pMaterial     = nullptr;
                AllProjecting = false;
            }
            Records.push_back(MakeEntityLightRecord(Light.Desc, pMaterial));
            EntityLightMask |= Light.Desc.Mask;
        }
        // Materials left out may fit now, so the records are uploaded until all of them are resident.
        if (EntityLightRecords.Buffer && Snapshot.EntityLights == BuiltEntityLights && AllProjecting && BuiltEntityLightsAllProjecting)
            return RTXPTErrorCode::Ok;

        BuiltEntityLights.reset();
        if (!EntityLightRecords.Upload(Device, pContext, Records, BindingsChanged))
            return RTXPTErrorCode::SceneTablesFailed;
        BuiltEntityLights              = Snapshot.EntityLights;
        BuiltEntityLightMask           = EntityLightMask;
        BuiltEntityLightsAllProjecting = AllProjecting;
        return RTXPTErrorCode::Ok;
    }

    bool UploadMaterials(IDeviceContext* pContext, bool& BindingsChanged)
    {
        if (MaterialData.empty())
            GrowMaterialRows(kMinMaterialRows);
        if (!MaterialBuffer)
        {
            BufferDesc Desc = MakeBufferDesc("RTXPT scene material buffer", MaterialData.size() * sizeof(MaterialPTData), BIND_SHADER_RESOURCE,
                                             BUFFER_MODE_STRUCTURED, sizeof(MaterialPTData));
            BufferData Data{MaterialData.data(), Desc.Size};
            Device->CreateBuffer(Desc, &Data, &MaterialBuffer);
            if (!MaterialBuffer)
                return false;
            DirtyMaterialRows.clear();
            BindingsChanged = true;
            return true;
        }
        for (Uint32 Row : DirtyMaterialRows)
        {
            pContext->UpdateBuffer(MaterialBuffer, Uint64{Row} * sizeof(MaterialPTData), sizeof(MaterialPTData), &MaterialData[Row],
                                   RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        DirtyMaterialRows.clear();
        return true;
    }

    RTXPTErrorCode Prepare(IDeviceContext* pContext, const RTXPTSceneSnapshotPtr& Snapshot, RTXPTGpuProfiler* Profiler)
    {
        const Uint64 PrepareIndex    = ++Stats.PrepareCount;
        bool         BindingsChanged = !HasPrepared;
        Frame                        = {};
        EvictReleasedAssets(BindingsChanged);
        if (!Vertices.Reserve(Device) || !Indices.Reserve(Device) || !SkinData.Reserve(Device) || !SkinnedVertices.Reserve(Device) || !Directions.Reserve(Device) ||
            !BuildPlaceholderBLAS(pContext))
            return RTXPTErrorCode::SceneBuffersFailed;

        std::vector<SubInstanceData>       SubInstanceRows;
        std::vector<RTXPTCelshadeData>     CelshadeRows(kRTXPTNoCelshadeIndex + 1);
        std::vector<float4x4>              SubInstanceMatrices;
        std::vector<TLASBuildInstanceData> TLASInstances;
        std::vector<std::string>           InstanceNames;
        std::vector<EmissiveState>         Emissive;
        std::vector<RTXPTLightSourceRange> Sources;
        Uint32                             EmissiveTriangles = 0;
        float                              ProxyWeight       = 0.0f;
        std::vector<SkinJob>               SkinJobs;
        std::vector<SkyOccluder>           SkyOccluders;
        std::vector<BehindSkyInstance>     BehindSkyInstances;
        Uint32                             ValidPreviousRigidInstances   = 0;
        Uint32                             ValidPreviousSkinnedInstances = 0;
        TLASInstances.reserve(Snapshot->Instances.size());
        InstanceNames.reserve(Snapshot->Instances.size() + 1u);

        std::vector<const MaterialResidency*> PrimitiveMaterials;
        for (const std::shared_ptr<const RTXPTSceneInstanceState>& pState : Snapshot->Instances)
        {
            if (!pState->Enabled)
                continue;
            if (pState->SkyOccluder)
            {
                const RTXPTErrorCode SkyCode = SkyOccludersSupported ? AddSkyOccluder(pContext, *pState, PrepareIndex, SkyOccluders, BindingsChanged) : RTXPTErrorCode::Ok;
                if (SkyCode != RTXPTErrorCode::Ok)
                    return SkyCode;
                continue;
            }
            const RTXPTGeometryAsset& Geometry = *pState->Geometry;
            const Uint64              Handle   = (Uint64{pState->Handle.Slot} << 32u) | pState->Handle.Generation;

            const GeometryResidency* pGeometry    = nullptr;
            const RTXPTErrorCode     GeometryCode = MakeGeometryResident(pContext, pState->Geometry, pGeometry, BindingsChanged);
            if (GeometryCode != RTXPTErrorCode::Ok)
                return GeometryCode;

            const RTXPTGeometryMesh& Mesh           = Geometry.Meshes[pState->MeshIndex];
            const Uint32             PrimitiveCount = static_cast<Uint32>(Mesh.Primitives.size());
            BLASKey                  Key;
            Key.GeometryId = Geometry.AssetId;
            Key.MeshIndex  = pState->MeshIndex;
            Key.AnyHitMask.assign(GetAnyHitMaskSize(PrimitiveCount), 0u);
            PrimitiveMaterials.resize(PrimitiveCount);
            for (Uint32 i = 0; i < PrimitiveCount; ++i)
            {
                const std::shared_ptr<const RTXPTMaterialAsset>& pMaterial    = pState->Materials[Mesh.Primitives[i].MaterialSlot];
                const RTXPTErrorCode                             MaterialCode = MakeMaterialResident(pMaterial, PrimitiveMaterials[i], BindingsChanged);
                if (MaterialCode != RTXPTErrorCode::Ok)
                    return MaterialCode;
                if (pMaterial->NeedsAnyHit())
                    Key.AnyHitMask[i / 64u] |= Uint64{1} << (i % 64u);
            }

            IBottomLevelAS* pBLAS = nullptr;
            if (Geometry.IsDeformable())
            {
                // Skinned instances own their skinned vertices and BLAS; both are built after the loop.
                SkinnedInstance& Skinned = SkinnedInstances[Handle];
                SkinJob          Job;
                Job.pInstance = &Skinned;
                Job.pState    = pState.get();
                Job.pGeometry = pGeometry;
                Job.TLASIndex = static_cast<Uint32>(TLASInstances.size());
                if (Skinned.GeometryId != Geometry.AssetId)
                {
                    Uint32 AllocationBase = 0;
                    if (Geometry.VertexCount > std::numeric_limits<Uint32>::max() / RTXPTSkinnedVertexHistory::RangeCount ||
                        !SkinnedVertices.Allocate(Device, pContext, Geometry.VertexCount * RTXPTSkinnedVertexHistory::RangeCount, AllocationBase, BindingsChanged))
                    {
                        LOG_ERROR_MESSAGE("RTXPT skinned vertex arena allocation failed for ", Geometry.Name);
                        return RTXPTErrorCode::ArenaAllocationFailed;
                    }
                    if (Skinned.GeometryId != 0)
                        FreeSkinnedRanges(Skinned);
                    Skinned            = {};
                    Skinned.GeometryId = Geometry.AssetId;
                    Skinned.Vertices   = RTXPTSkinnedVertexHistory{AllocationBase, Geometry.VertexCount};
                }
                if (!PrepareDirections(pContext, Skinned, pState->Vertices, BindingsChanged))
                    return RTXPTErrorCode::ArenaAllocationFailed;
                Job.RefreshVertices = Skinned.Vertices.PreparePose(pState->PoseRevision);
                if (Skinned.AnyHitMask != Key.AnyHitMask)
                {
                    Skinned.NeedsBLASRebuild = true;
                    Skinned.AnyHitMask       = Key.AnyHitMask;
                }
                Skinned.LastUsed = PrepareIndex;
                SkinJobs.push_back(Job);
            }
            else
            {
                const RTXPTErrorCode BLASCode = AcquireRigidBLAS(pContext, Key, Geometry, *pGeometry, PrepareIndex, pBLAS);
                if (BLASCode != RTXPTErrorCode::Ok)
                    return BLASCode;
            }

            const auto* Previous = History.FindPreviousSurface(*pState);
            if (Geometry.IsDeformable())
            {
                if (Previous && !SkinnedInstances[Handle].Vertices.HasPreviousPose(Previous->PoseRevision))
                    Previous = nullptr;
                if (Previous)
                    ++ValidPreviousSkinnedInstances;
            }
            else if (Previous)
            {
                ++ValidPreviousRigidInstances;
            }
            const Uint32 SubInstanceBase = static_cast<Uint32>(SubInstanceRows.size());
            if (Uint64{SubInstanceBase} + PrimitiveCount > kMaxSubInstanceCount)
                return RTXPTErrorCode::SubInstanceLimitExceeded;
            for (Uint32 i = 0; i < PrimitiveCount; ++i)
            {
                const RTXPTGeometryPrimitiveDesc& Primitive = Mesh.Primitives[i];
                const RTXPTMaterialAsset&         Material  = *pState->Materials[Primitive.MaterialSlot];
                // Indexed primitives address their vertices through the indices; the others start at their first vertex.
                const Uint32    PrimitiveVertexOffset = Primitive.IndexCount > 0 ? 0u : Primitive.FirstVertex;
                SubInstanceData Row;
                Row.MaterialID = PrimitiveMaterials[i]->Row;
                // Skinned instances read their own skinned vertices.
                const Uint32 VertexBase = Geometry.IsDeformable() ? SkinnedInstances[Handle].Vertices.OutputBase : pGeometry->VertexBase;
                Row.Flags               = Geometry.IsDeformable() ? kSubInstanceFlag_Skinned : 0u;
                if (pState->ViewModel)
                    Row.Flags |= kSubInstanceFlag_ViewModel;
                if (pState->MirroredVertices)
                    Row.Flags |= kSubInstanceFlag_MirroredVertices;
                Row.NearFadeStart = pState->NearFade.Start;
                Row.NearFadeEnd   = pState->NearFade.End;
                Row.Opacity       = pState->GetOpacity(Primitive.MaterialSlot);
                if (pState->IsLayered(Primitive.MaterialSlot))
                    Row.Flags |= kSubInstanceFlag_LayeredSurface;
                const RTXPTInstanceBlend Blend = pState->GetBlend(Primitive.MaterialSlot);
                if (Blend.Additive)
                    Row.Flags |= kSubInstanceFlag_Additive;
                if (Blend.HasColor)
                {
                    Row.Flags |= kSubInstanceFlag_SolidColor;
                    Row.SolidColor = Blend.Color;
                }
                Row.CelshadeIndex = AddCelshadeRecord(pState->GetCelshade(Primitive.MaterialSlot), CelshadeRows);
                if (Previous)
                {
                    Row.Flags |= Geometry.IsDeformable() ? kSubInstanceFlag_PreviousSkinnedSurface : kSubInstanceFlag_PreviousRigidSurface;
                    if (Previous->Materials[Primitive.MaterialSlot] == pState->Materials[Primitive.MaterialSlot] &&
                        (Previous->Vertices.pDirections != nullptr) == (pState->Vertices.pDirections != nullptr))
                        Row.Flags |= kSubInstanceFlag_PreviousMaterial;
                    const bool bSamePose     = !Geometry.IsDeformable() || Previous->PoseRevision == pState->PoseRevision;
                    const bool bSameCelshade = IsSameCelshade(Previous->GetCelshade(Primitive.MaterialSlot), pState->GetCelshade(Primitive.MaterialSlot));
                    if (Previous->Transform == pState->Transform && bSamePose && bSameCelshade)
                        Row.Flags |= kSubInstanceFlag_UnchangedSurface;
                    Row.PreviousTransform = Previous->Transform;
                    if (Geometry.IsDeformable())
                        Row.PreviousVertexOffset = SkinnedInstances[Handle].Vertices.GetPreviousBase() + PrimitiveVertexOffset;
                }
                if (pState->Vertices.pDirections && (Material.Data.flags & kMaterialFlag_HasNormalTexture))
                {
                    Row.Flags |= kSubInstanceFlag_Directions;
                    Row.DirectionOffset = SkinnedInstances[Handle].DirectionBase + PrimitiveVertexOffset;
                }
                Row.VertexOffset = VertexBase + PrimitiveVertexOffset;
                Row.VertexCount  = Primitive.VertexCount;
                if (Primitive.IndexCount > 0)
                {
                    Row.Flags |= kSubInstanceFlag_Indexed;
                    Row.IndexOffset = pGeometry->IndexBase + Primitive.FirstIndex;
                    Row.IndexCount  = Primitive.IndexCount;
                }
                Row.EmissiveTriangleOffset = EmissiveTriangles;
                if (pState->IsEmissiveAreaLight(Primitive.MaterialSlot))
                {
                    const Uint32 SideCount     = Material.HasTwoSidedEmission() ? 2u : 1u;
                    const Uint32 TriangleCount = (Primitive.IndexCount > 0 ? Primitive.IndexCount : Primitive.VertexCount) / 3u * SideCount;
                    if (Uint64{EmissiveTriangles} + TriangleCount > std::numeric_limits<Uint32>::max())
                        return RTXPTErrorCode::EmissiveTriangleLimitExceeded;
                    Sources.push_back({{2u, Handle, Geometry.AssetId, (Uint64{pState->MeshIndex} << 32u) | i}, EmissiveTriangles, TriangleCount});
                    Emissive.push_back({Handle, pState->TransformRevision, pState->PoseRevision, pState->MaterialRevision, SubInstanceBase + i});
                    EmissiveTriangles += TriangleCount;
                    ProxyWeight += static_cast<float>(TriangleCount) * std::max(1e-6f, Material.EmissionMagnitude);
                }
                SubInstanceRows.push_back(Row);
                SubInstanceMatrices.push_back(pState->Transform);
            }

            InstanceNames.push_back(std::to_string(pState->Handle.Slot));
            TLASBuildInstanceData Instance;
            Instance.pBLAS     = pBLAS;
            Instance.Transform = ToInstanceMatrix(pState->Transform);
            Instance.CustomId  = SubInstanceBase;
            // An instance that fades in or is not opaque filters the candidates of its opaque materials too
            // (Bridge::getInstanceCoverage), as does an additive one, which casts no shadow.
            const bool bFiltered = pState->NearFade.IsEnabled() || pState->Opacity < 1 || pState->Blend.Additive;

            Instance.Flags = bFiltered ? RAYTRACING_INSTANCE_FORCE_NO_OPAQUE : RAYTRACING_INSTANCE_NONE;
            Instance.Mask  = pState->Mask;
            if (pState->BehindSkyMask != 0)
                BehindSkyInstances.push_back({TLASInstances.size(), pState->BehindSkyMask});
            TLASInstances.push_back(Instance);
        }

        const Uint32 InstanceCount = static_cast<Uint32>(TLASInstances.size());
        if (TLASInstances.empty())
        {
            InstanceNames.push_back("placeholder");
            TLASBuildInstanceData Instance;
            Instance.pBLAS = PlaceholderBLAS;
            Instance.Mask  = 0;
            TLASInstances.push_back(Instance);
        }
        if (SubInstanceRows.empty())
        {
            // The sub-instance tables are bound unconditionally.
            SubInstanceRows.emplace_back();
            SubInstanceMatrices.push_back(float4x4::Identity());
        }
        for (size_t i = 0; i < TLASInstances.size(); ++i)
            TLASInstances[i].InstanceName = InstanceNames[i].c_str();

        // BLASes and skinned instances that were not used for a while are released.
        for (auto It = BLASes.begin(); It != BLASes.end();)
            It = PrepareIndex - It->second.LastUsed > kBLASRetainPrepares ? BLASes.erase(It) : std::next(It);
        for (auto It = SkinnedInstances.begin(); It != SkinnedInstances.end();)
        {
            // Failed attempts must not evict vertices belonging to the last successfully published scene.
            if (It->second.Vertices.HasPrevious() || PrepareIndex - It->second.LastUsed <= kBLASRetainPrepares)
            {
                ++It;
                continue;
            }
            FreeSkinnedRanges(It->second);
            It = SkinnedInstances.erase(It);
        }
        if (!SkinJobs.empty())
        {
            RTXPTGpuProfiler::Scope Timing{Profiler, pContext, RTXPTGpuProfiler::Stage::SkinAndBLAS};
            const RTXPTErrorCode    Code = PrepareSkinnedInstances(pContext, SkinJobs, TLASInstances, BindingsChanged);
            if (Code != RTXPTErrorCode::Ok)
                return Code;
        }

        if (SkyOccludersSupported)
        {
            // Nothing is behind the sky without occluders.
            if (SkyOccluders.empty())
                BehindSkyInstances.clear();
            const RTXPTErrorCode BehindSkyCode = PrepareBehindSkyInstances(pContext, BehindSkyInstances, TLASInstances, BindingsChanged);
            if (BehindSkyCode != RTXPTErrorCode::Ok)
                return BehindSkyCode;
            const RTXPTErrorCode SkyCode = PrepareSkyOccluders(pContext, std::move(SkyOccluders), BindingsChanged);
            if (SkyCode != RTXPTErrorCode::Ok)
                return SkyCode;
        }

        // The effect materials become resident with the instances', before the material rows are uploaded.
        if (EffectsSupported)
        {
            const RTXPTErrorCode EffectCode = PrepareEffects(pContext, *Snapshot, BindingsChanged);
            if (EffectCode != RTXPTErrorCode::Ok)
                return EffectCode;
            const RTXPTErrorCode EntityLightCode = PrepareEntityLights(pContext, *Snapshot, BindingsChanged);
            if (EntityLightCode != RTXPTErrorCode::Ok)
                return EntityLightCode;
        }

        if (!ReserveTextureTable(1u, BindingsChanged) || !UploadMaterials(pContext, BindingsChanged) ||
            !SubInstances.Upload(Device, pContext, SubInstanceRows, BindingsChanged) ||
            !SubInstanceTransforms.Upload(Device, pContext, SubInstanceMatrices, BindingsChanged) ||
            !CelshadeRecords.Upload(Device, pContext, CelshadeRows, BindingsChanged))
            return RTXPTErrorCode::SceneTablesFailed;
        {
            RTXPTGpuProfiler::Scope Timing{Profiler, pContext, RTXPTGpuProfiler::Stage::TLAS};
            if (!BuildTLAS(pContext, SceneTLAS, TLASInstances, BindingsChanged))
                return RTXPTErrorCode::SceneTablesFailed;
            ++Stats.TLASBuildCount;
        }

        // Before the lighting state below, which a failure here would leave committed without its revision.
        const RTXPTErrorCode SamplerCode = UpdateSamplerBinding();
        if (SamplerCode != RTXPTErrorCode::Ok)
            return SamplerCode;

        bool LightingChanged = false;
        if (!LightsUploaded || Snapshot->LightRevision != LightRevision)
        {
            if (!Lights.UploadAnalyticLights(Device, *Snapshot->Lights))
                return RTXPTErrorCode::LightBufferFailed;
            LightRevision   = Snapshot->LightRevision;
            LightsUploaded  = true;
            LightingChanged = true;
        }

        auto SameSource = [](const RTXPTLightSourceRange& A, const RTXPTLightSourceRange& B) {
            return A.Key == B.Key && A.Base == B.Base && A.Count == B.Count;
        };
        const bool     SourcesChanged    = !std::equal(Sources.begin(), Sources.end(), EmissiveSources.begin(), EmissiveSources.end(), SameSource);
        const IBuffer* pPreviousEmissive = Lights.GetEmissiveTriangleBuffer();
        if (SourcesChanged)
            EmissiveSources = Sources;
        if (!Lights.SetEmissiveTriangles(Device, std::move(Sources), EmissiveTriangles, ProxyWeight))
            return RTXPTErrorCode::EmissiveTriangleBufferFailed;
        LightingChanged = LightingChanged || SourcesChanged || pPreviousEmissive != Lights.GetEmissiveTriangleBuffer();

        bool EmissiveRebuilt = false;
        if (EmissiveTriangles != 0 && (LightingChanged || BindingsChanged || !EmissiveBuilt || !(Emissive == EmissiveStates)))
        {
            const RTXPTErrorCode Code = BuildEmissiveTriangles(pContext, static_cast<Uint32>(SubInstanceRows.size()));
            if (Code != RTXPTErrorCode::Ok)
                return Code;
            EmissiveRebuilt = true;
        }
        EmissiveBuilt  = EmissiveTriangles != 0;
        EmissiveStates = std::move(Emissive);

        if (BindingsChanged)
            ++LastBindingRevision;
        if (LightingChanged)
            ++LightingRevision;
        else if (EmissiveRebuilt)
            ++EmissiveRevision;

        Frame.Snapshot                    = Snapshot;
        Frame.BuildIndex                  = Stats.TLASBuildCount;
        Frame.BindingRevision             = LastBindingRevision;
        Frame.LightingRevision            = LightingRevision;
        Frame.EmissiveRevision            = EmissiveRevision;
        Frame.pTLAS                       = SceneTLAS.TLAS;
        Frame.pEffectTLAS                 = EffectsSupported ? EffectTLAS.TLAS.RawPtr() : nullptr;
        Frame.pEffectBuffer               = EffectsSupported ? EffectRecords.Buffer.RawPtr() : nullptr;
        Frame.EffectMask                  = EffectsSupported ? BuiltEffectMask : Uint8{0};
        Frame.pEntityLightBuffer          = EffectsSupported ? EntityLightRecords.Buffer.RawPtr() : nullptr;
        Frame.EntityLightCount            = EffectsSupported ? static_cast<Uint32>(Snapshot->EntityLights->size()) : 0u;
        Frame.EntityLightMask             = EffectsSupported ? BuiltEntityLightMask : Uint8{0};
        Frame.pSkyTLAS                    = SkyOccludersSupported ? SkyTLAS.TLAS.RawPtr() : nullptr;
        Frame.pBehindSkyTLAS              = SkyOccludersSupported ? BehindSkyTLAS.TLAS.RawPtr() : nullptr;
        Frame.BehindSkyMask               = SkyOccludersSupported ? BuiltBehindSkyMask : Uint8{0};
        Frame.pVertexBuffer               = Vertices.Buffer;
        Frame.pSkinnedVertexBuffer        = SkinnedVertices.Buffer;
        Frame.pDirectionBuffer            = Directions.Buffer;
        Frame.pIndexBuffer                = Indices.Buffer;
        Frame.pSubInstanceBuffer          = SubInstances.Buffer;
        Frame.pSubInstanceTransformBuffer = SubInstanceTransforms.Buffer;
        Frame.pCelshadeBuffer             = CelshadeRecords.Buffer;
        Frame.HasCelshading               = CelshadeRows.size() > kRTXPTNoCelshadeIndex + 1;
        Frame.pMaterialBuffer             = MaterialBuffer;
        Frame.ppMaterialTextures          = TextureTable.data();
        Frame.MaterialTextureCount        = static_cast<Uint32>(TextureTable.size());
        Frame.HasScrollingNormalMaps      = HasResidentScrollingNormalMap();
        Frame.HasDisplayReferredEmission  = HasResidentDisplayReferredEmission();
        Frame.pMaterialSamplerSignature   = SamplerSignature;
        Frame.pMaterialSamplerSRB         = SamplerSRB;
        Frame.ppMaterialSamplers          = SamplerTable.data();
        Frame.MaterialSamplerCount        = static_cast<Uint32>(SamplerTable.size());
        Frame.pLights                     = &Lights;
        Frame.InstanceCount               = InstanceCount;
        Frame.SubInstanceCount            = static_cast<Uint32>(SubInstanceRows.size());
        Frame.InvalidHistoryInstances     = InstanceCount - ValidPreviousRigidInstances - ValidPreviousSkinnedInstances;

        Stats.InstanceCount                 = InstanceCount;
        Stats.SubInstanceCount              = Frame.SubInstanceCount;
        Stats.ResidentGeometryCount         = static_cast<Uint32>(Geometries.size());
        Stats.ResidentMaterialCount         = static_cast<Uint32>(Materials.size());
        Stats.BLASCount                     = static_cast<Uint32>(BLASes.size());
        Stats.SkinnedInstanceCount          = static_cast<Uint32>(SkinJobs.size());
        Stats.TextureCount                  = static_cast<Uint32>(TextureSlotOfView.size());
        Stats.TextureCapacity               = Frame.MaterialTextureCount;
        Stats.SamplerCapacity               = static_cast<Uint32>(SamplerTable.size());
        Stats.SamplerCount                  = CountUsedSamplerSlots();
        Stats.EmissiveTriangleCount         = EmissiveTriangles;
        Stats.EffectCount                   = EffectsSupported ? static_cast<Uint32>(Snapshot->Effects->size()) - BuiltDroppedEffectCount : 0u;
        Stats.DroppedEffectCount            = BuiltDroppedEffectCount;
        Stats.EntityLightCount              = Frame.EntityLightCount;
        Stats.ValidPreviousRigidInstances   = ValidPreviousRigidInstances;
        Stats.ValidPreviousSkinnedInstances = ValidPreviousSkinnedInstances;
        Stats.InvalidHistoryInstances       = Frame.InvalidHistoryInstances;
        Stats.PreviousTransformStorageBytes = SubInstances.Buffer->GetDesc().Size / sizeof(SubInstanceData) * sizeof(float4x4);
        Stats.SkinnedVertexStorageBytes     = SkinnedVertices.Buffer->GetDesc().Size;
        Stats.PreviousSkinnedRangeBytes     = 0;
        // All allocations, skin/BLAS work, scene tables and lighting preparation succeeded. Publish each current
        // range only now, after SubInstanceRows captured the preceding range. No throwing work follows this point.
        for (auto& Entry : SkinnedInstances)
        {
            auto& Instance = Entry.second;
            if (Instance.LastUsed == PrepareIndex)
                Instance.Vertices.Publish();
            else
                Instance.Vertices.InvalidatePrevious();
            Stats.PreviousSkinnedRangeBytes += Uint64{Instance.Vertices.VertexCount} * kGeometryVertexStride;
        }
        HasPrepared = true;
        return RTXPTErrorCode::Ok;
    }

    RTXPTErrorCode BuildEmissiveTriangles(IDeviceContext* pContext, Uint32 SubInstanceCount)
    {
        const Uint32 TextureCount = static_cast<Uint32>(TextureTable.size());
        const Uint32 SamplerCount = static_cast<Uint32>(SamplerTable.size());
        if (EmissivePassTextureCount != TextureCount || EmissivePassSamplerCount != SamplerCount)
        {
            // The bindless table size is compiled into the pass.
            RTXPTEmissiveTrianglePassCreateInfo PassCI;
            PassCI.pEngineFactory       = CreateInfo.pEngineFactory;
            PassCI.pStateCache          = CreateInfo.pStateCache;
            PassCI.pPSOCache            = CreateInfo.pPSOCache;
            PassCI.IndexValueType       = VT_UINT32;
            PassCI.MaterialTextureCount = TextureCount;
            PassCI.MaterialSamplerCount = SamplerCount;
            PassCI.ComputeSupported     = true;
            EmissivePassTextureCount    = 0;
            if (!EmissivePass.Initialize(Device, PassCI))
                return RTXPTErrorCode::EmissivePassFailed;
            EmissivePassTextureCount = TextureCount;
            EmissivePassSamplerCount = SamplerCount;
            ++Stats.PipelineCompileCount;
        }

        RTXPTEmissiveTriangleBindings Bindings;
        Bindings.pMaterialBuffer             = MaterialBuffer;
        Bindings.pSubInstanceBuffer          = SubInstances.Buffer;
        Bindings.pSubInstanceTransformBuffer = SubInstanceTransforms.Buffer;
        Bindings.pVertexBuffer               = Vertices.Buffer;
        Bindings.pSkinnedVertexBuffer        = SkinnedVertices.Buffer;
        Bindings.pIndexBuffer                = Indices.Buffer;
        Bindings.pEmissiveTriangleBuffer     = Lights.GetEmissiveTriangleBuffer();
        Bindings.pMaterialTextures           = TextureTable.data();
        Bindings.MaterialTextureCount        = TextureCount;
        Bindings.pMaterialSamplers           = SamplerTable.data();
        Bindings.MaterialSamplerCount        = SamplerCount;
        if (!EmissivePass.Bind(Bindings) || !EmissivePass.Dispatch(pContext, SubInstanceCount))
            return RTXPTErrorCode::EmissiveBuildFailed;
        ++Stats.EmissiveBuildCount;
        return RTXPTErrorCode::Ok;
    }

    void Reset()
    {
        Vertices.Clear();
        Indices.Clear();
        SkinData.Clear();
        SkinnedVertices.Clear();
        Directions.Clear();
        JointMatrices.Clear();
        Skinning.Reset();
        SkinnedInstances.clear();
        MaterialRows.Clear();
        MaterialBuffer.Release();
        MaterialData.clear();
        DirtyMaterialRows.clear();
        SubInstances.Clear();
        CelshadeRecords.Clear();
        History.Reset();
        SubInstanceTransforms.Clear();
        Geometries.clear();
        Materials.clear();
        BLASes.clear();
        TextureSlots.clear();
        TextureSlotOfView.clear();
        FreeTextureSlots.clear();
        TextureTable.clear();
        SamplerTable.clear();
        SamplerSlots.clear();
        SamplerSignature.Release();
        SamplerSRB.Release();
        SamplerSRBTable.clear();
        PlaceholderTexture.Release();
        PlaceholderBLAS.Release();
        PlaceholderVertices.Release();
        SceneTLAS.Release();
        BLASScratch.Release();
        SkyOccludersSupported = false;
        SkyTLAS.Release();
        BuiltSkyOccluders.clear();
        BehindSkyTLAS.Release();
        BuiltBehindSkyMask = 0;
        EffectsSupported   = false;
        EffectQuadBLAS.Release();
        EffectQuadVertices.Release();
        EffectTLAS.Release();
        EffectRecords.Clear();
        BuiltEffects.reset();
        BuiltEffectMask         = 0;
        BuiltDroppedEffectCount = 0;
        EntityLightRecords.Clear();
        BuiltEntityLights.reset();
        BuiltEntityLightMask           = 0;
        BuiltEntityLightsAllProjecting = false;
        Lights.Reset();
        EmissivePass.Reset();
        EmissivePassTextureCount = 0;
        EmissivePassSamplerCount = 0;
        EmissiveStates.clear();
        EmissiveSources.clear();
        LightRevision  = 0;
        LightsUploaded = false;
        EmissiveBuilt  = false;
        HasPrepared    = false;
        Frame          = {};
        Initialized    = false;
    }
};

RTXPTSceneFrameBuilder::RTXPTSceneFrameBuilder() :
    m_Impl{std::make_unique<Impl>()}
{
}

RTXPTSceneFrameBuilder::~RTXPTSceneFrameBuilder() = default;

RTXPTErrorCode RTXPTSceneFrameBuilder::Initialize(IRenderDevice* pDevice, const RTXPTSceneFrameBuilderCreateInfo& CreateInfo)
{
    Impl& I = *m_Impl;
    I.Reset();
    if (pDevice == nullptr || CreateInfo.pEngineFactory == nullptr || CreateInfo.pStateCache == nullptr)
        return RTXPTErrorCode::InvalidArgument;
    I.Device     = pDevice;
    I.CreateInfo = CreateInfo;

    I.Vertices.Name      = "RTXPT scene vertex arena";
    I.Vertices.BindFlags = BIND_SHADER_RESOURCE | BIND_RAY_TRACING;
    I.Vertices.Mode      = BUFFER_MODE_STRUCTURED;
    I.Vertices.Stride    = kGeometryVertexStride;
    I.Vertices.Minimum   = kMinArenaVertices;
    I.Indices.Name       = "RTXPT scene index arena";
    I.Indices.BindFlags  = BIND_SHADER_RESOURCE | BIND_RAY_TRACING;
    I.Indices.Mode       = BUFFER_MODE_FORMATTED;
    I.Indices.Stride     = sizeof(Uint32);
    I.Indices.Minimum    = kMinArenaIndices;

    I.SkinData.Name             = "RTXPT scene skin arena";
    I.SkinData.BindFlags        = BIND_SHADER_RESOURCE;
    I.SkinData.Mode             = BUFFER_MODE_STRUCTURED;
    I.SkinData.Stride           = sizeof(RTXPTSkinVertex);
    I.SkinData.Minimum          = kMinArenaSkinnedVertices;
    I.SkinnedVertices.Name      = "RTXPT skinned vertex arena";
    I.SkinnedVertices.BindFlags = BIND_SHADER_RESOURCE | BIND_UNORDERED_ACCESS | BIND_RAY_TRACING;
    I.SkinnedVertices.Mode      = BUFFER_MODE_STRUCTURED;
    I.SkinnedVertices.Stride    = kGeometryVertexStride;
    I.SkinnedVertices.Minimum   = kMinArenaSkinnedVertices;
    I.Directions.Name           = "RTXPT deformed vertex directions";
    I.Directions.BindFlags      = BIND_SHADER_RESOURCE;
    I.Directions.Mode           = BUFFER_MODE_STRUCTURED;
    I.Directions.Stride         = sizeof(RTXPTVertexDirections);
    I.Directions.Minimum        = 1; // A bound placeholder until a material needs a tangent frame.
    I.JointMatrices.Name        = "RTXPT joint palette";
    I.JointMatrices.Minimum     = kMinJointMatrices;

    I.SubInstances.Name             = "RTXPT sub-instance buffer";
    I.SubInstances.Minimum          = kMinSubInstances;
    I.CelshadeRecords.Name          = "RTXPT cel shading buffer";
    I.CelshadeRecords.Minimum       = kMinCelshadeRecords;
    I.SubInstanceTransforms.Name    = "RTXPT sub-instance transform buffer";
    I.SubInstanceTransforms.Minimum = kMinSubInstances;
    I.SceneTLAS.Name                = "RTXPT scene TLAS";
    I.SceneTLAS.InstanceName        = "RTXPT TLAS instance buffer";
    I.SceneTLAS.ScratchName         = "RTXPT TLAS scratch buffer";
    I.SceneTLAS.HitGroupStride      = kHitGroupStride;
    I.SceneTLAS.BindingMode         = HIT_GROUP_BINDING_MODE_PER_GEOMETRY;
    I.EffectTLAS.Name               = "RTXPT effect TLAS";
    I.EffectTLAS.InstanceName       = "RTXPT effect TLAS instance buffer";
    I.EffectTLAS.ScratchName        = "RTXPT effect TLAS scratch buffer";
    I.EffectTLAS.HitGroupStride     = 0;
    I.EffectTLAS.BindingMode        = HIT_GROUP_BINDING_MODE_USER_DEFINED;
    I.SkyTLAS.Name                  = "RTXPT sky occluder TLAS";
    I.SkyTLAS.InstanceName          = "RTXPT sky occluder TLAS instance buffer";
    I.SkyTLAS.ScratchName           = "RTXPT sky occluder TLAS scratch buffer";
    I.SkyTLAS.HitGroupStride        = 0;
    I.SkyTLAS.BindingMode           = HIT_GROUP_BINDING_MODE_USER_DEFINED;
    I.BehindSkyTLAS.Name            = "RTXPT behind sky TLAS";
    I.BehindSkyTLAS.InstanceName    = "RTXPT behind sky TLAS instance buffer";
    I.BehindSkyTLAS.ScratchName     = "RTXPT behind sky TLAS scratch buffer";
    I.BehindSkyTLAS.HitGroupStride  = kHitGroupStride;
    I.BehindSkyTLAS.BindingMode     = HIT_GROUP_BINDING_MODE_USER_DEFINED;
    I.SkyOccludersSupported         = IsRTXPTSkyOccludersSupported(pDevice);
    I.EffectRecords.Name            = "RTXPT effect buffer";
    I.EffectRecords.Minimum         = kMinEffects;
    I.EntityLightRecords.Name       = "RTXPT entity light buffer";
    I.EntityLightRecords.Minimum    = kMinEntityLights;
    I.EffectsSupported              = IsRTXPTEffectsSupported(pDevice);

    if (!I.CreatePlaceholderTexture())
        return RTXPTErrorCode::PlaceholderTextureFailed;
    const RTXPTErrorCode SamplerCode = I.AcquireDefaultSamplerSlot();
    if (SamplerCode != RTXPTErrorCode::Ok)
        return SamplerCode;
    I.Initialized = true;
    return RTXPTErrorCode::Ok;
}

void RTXPTSceneFrameBuilder::Reset()
{
    m_Impl->Reset();
}

bool RTXPTSceneFrameBuilder::IsInitialized() const
{
    return m_Impl->Initialized;
}

RTXPTErrorCode RTXPTSceneFrameBuilder::Prepare(IDeviceContext* pContext, const RTXPTSceneSnapshotPtr& Snapshot, RTXPTGpuProfiler* Profiler)
{
    Impl& I = *m_Impl;
    I.History.BeginPrepare();
    I.Frame = {};
    if (!I.Initialized)
        return RTXPTErrorCode::NotInitialized;
    if (pContext == nullptr || !Snapshot)
        return RTXPTErrorCode::InvalidArgument;
    RTXPTErrorCode Code = RTXPTErrorCode::OutOfMemory;
    try
    {
        Code = I.Prepare(pContext, Snapshot, Profiler);
        if (Code == RTXPTErrorCode::Ok)
        {
            I.Frame.Prepared = I.History.Publish(Snapshot);
            return Code;
        }
    }
    catch (const std::bad_alloc&)
    {
    }
    I.Frame = {};
    //Some immutable cache allocations may have succeeded before a later step failed. Rebind their generation on
    //retry even when the retry itself does not replace a buffer.
    I.HasPrepared = false;
    return Code;
}

const RTXPTSceneFrame& RTXPTSceneFrameBuilder::GetFrame() const
{
    return m_Impl->Frame;
}

const RTXPTSceneFrameStats& RTXPTSceneFrameBuilder::GetStats() const
{
    return m_Impl->Stats;
}

bool RTXPTSceneFrameBuilder::FindResidentMaterial(Uint64 AssetId, Uint32& Row, MaterialPTData& Data) const
{
    //A failed Prepare keeps the residency of the materials it added before failing, which no frame uploaded.
    if (!m_Impl->Frame.Prepared.IsValid())
        return false;
    const auto It = m_Impl->Materials.find(AssetId);
    if (It == m_Impl->Materials.end())
        return false;
    Row  = It->second.Row;
    Data = m_Impl->MaterialData[Row];
    return true;
}

} // namespace Diligent
