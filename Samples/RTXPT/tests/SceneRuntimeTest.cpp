// Copyright 2026 Diligent Graphics LLC. Licensed under Apache-2.0.
// RTXPTSceneRuntime without a device: asset validation, update transactions, handle generations, revisions and
// snapshot immutability.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include "../src/RTXPTSceneRuntime.hpp"
#include "../src/RTXPTSceneHistory.hpp"
#include "../src/RTXPTSkinnedVertexHistory.hpp"
using namespace Diligent;

static void Require(bool OK, const std::string& Text)
{
    if (!OK) throw std::runtime_error{Text};
}
static void RequireResult(RTXPTSceneResult Expected, RTXPTSceneResult Actual, const std::string& Text)
{
    if (Expected != Actual)
        throw std::runtime_error{Text + ": expected " + GetRTXPTSceneResultString(Expected) + ", got " + GetRTXPTSceneResultString(Actual)};
}

// One triangle, indexed, one material slot.
struct TriangleGeometry
{
    RTXPTGeometryVertex        Vertices[3];
    Uint32                     Indices[3] = {0, 1, 2};
    RTXPTSkinVertex            Skin[3];
    RTXPTGeometryPrimitiveDesc Primitive = {0, 3, 0, 0, 0};
    RTXPTGeometryMeshDesc      Mesh      = {&Primitive, 1};
    RTXPTGeometryDesc          Desc;

    explicit TriangleGeometry(Uint32 JointCount = 0)
    {
        Vertices[1].position = float3{1, 0, 0};
        Vertices[2].position = float3{0, 1, 0};
        for (RTXPTSkinVertex& V : Skin)
            V.weights = float4{1, 0, 0, 0};
        Desc.Name              = "triangle";
        Desc.VertexCount       = 3;
        Desc.IndexCount        = 3;
        Desc.pVertices         = Vertices;
        Desc.pIndices          = Indices;
        Desc.pSkin             = JointCount != 0 ? Skin : nullptr;
        Desc.pMeshes           = &Mesh;
        Desc.MeshCount         = 1;
        Desc.MaterialSlotCount = 1;
        Desc.JointCount        = JointCount;
    }
};

static RTXPTGeometryHandle RegisterTriangle(RTXPTSceneRuntime& Runtime, Uint32 JointCount = 0)
{
    TriangleGeometry    Geometry{JointCount};
    RTXPTGeometryHandle Handle;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterGeometry(Geometry.Desc, Handle), "register triangle");
    return Handle;
}

static RTXPTMaterialHandle RegisterMaterial(RTXPTSceneRuntime& Runtime, float Roughness = 1.0f)
{
    RTXPTMaterialDesc Desc;
    Desc.Name                 = "material";
    Desc.Data.roughnessFactor = Roughness;
    RTXPTMaterialHandle Handle;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterMaterial(Desc, Handle), "register material");
    return Handle;
}

static float4x4 Translation(float X)
{
    return float4x4::Translation(X, 0, 0);
}

static RTXPTInstanceDesc MakeInstance(RTXPTGeometryHandle Geometry, const RTXPTMaterialHandle& Material, float X = 0)
{
    RTXPTInstanceDesc Desc;
    Desc.Geometry      = Geometry;
    Desc.Transform     = Translation(X);
    Desc.pMaterials    = &Material;
    Desc.MaterialCount = 1;
    return Desc;
}

static void TestGeometryValidation()
{
    RTXPTSceneRuntime   Runtime;
    RTXPTGeometryHandle Handle;
    auto                Expect = [&](RTXPTSceneResult Expected, const TriangleGeometry& Geometry, const char* Text) {
        RequireResult(Expected, Runtime.RegisterGeometry(Geometry.Desc, Handle), Text);
    };

    {
        TriangleGeometry G;
        G.Desc.pVertices = nullptr;
        Expect(RTXPTSceneResult::InvalidArgument, G, "geometry without vertices");
    }
    {
        TriangleGeometry G;
        G.Indices[2] = 3;
        Expect(RTXPTSceneResult::InvalidArgument, G, "index past the vertices");
    }
    {
        TriangleGeometry G;
        G.Primitive.IndexCount = 6;
        Expect(RTXPTSceneResult::InvalidArgument, G, "primitive past the indices");
    }
    {
        TriangleGeometry G;
        G.Primitive.MaterialSlot = 1;
        Expect(RTXPTSceneResult::InvalidArgument, G, "primitive past the material slots");
    }
    {
        TriangleGeometry G;
        G.Vertices[0].normal.y = std::numeric_limits<float>::quiet_NaN();
        Expect(RTXPTSceneResult::InvalidArgument, G, "non-finite vertex");
    }
    {
        TriangleGeometry G;
        G.Desc.pSkin = G.Skin;
        Expect(RTXPTSceneResult::InvalidArgument, G, "skin data on rigid geometry");
    }
    {
        TriangleGeometry G{2};
        G.Desc.pSkin = nullptr;
        Expect(RTXPTSceneResult::InvalidArgument, G, "skinned geometry without skin data");
    }
    {
        TriangleGeometry G{2};
        G.Skin[1].joints = float4{2, 0, 0, 0};
        Expect(RTXPTSceneResult::InvalidArgument, G, "joint past the palette");
    }
    {
        TriangleGeometry G{2};
        G.Skin[1].joints  = float4{1, 7, 0, 0};
        G.Skin[1].weights = float4{1, 0, 0, 0};
        Expect(RTXPTSceneResult::Ok, G, "unweighted joints are not checked");
    }
    {
        TriangleGeometry G;
        G.Desc.VertexCount = (1u << 28) + 1;
        Expect(RTXPTSceneResult::LimitExceeded, G, "vertex limit");
    }
    {
        TriangleGeometry G;
        G.Primitive       = {0, 0, 0, 3, 0};
        G.Desc.pIndices   = nullptr;
        G.Desc.IndexCount = 0;
        Expect(RTXPTSceneResult::Ok, G, "non-indexed geometry");
    }

    Uint32 MeshCount = 0, SlotCount = 0, JointCount = 0;
    RequireResult(RTXPTSceneResult::Ok, Runtime.GetGeometryInfo(Handle, MeshCount, SlotCount, JointCount), "geometry info");
    Require(MeshCount == 1 && SlotCount == 1 && JointCount == 0, "geometry info values");
}

static void TestExternalVertices()
{
    RTXPTSceneRuntime   Runtime;
    RTXPTGeometryHandle Geometry;
    TriangleGeometry    Triangle;
    Triangle.Desc.ExternalVertices = true;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterGeometry(Triangle.Desc, Geometry), "external vertices conflict with static vertices");
    Triangle.Desc.pVertices  = nullptr;
    Triangle.Desc.JointCount = 1;
    Triangle.Desc.pSkin      = Triangle.Skin;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterGeometry(Triangle.Desc, Geometry), "external vertices conflict with a skin");
    Triangle.Desc.JointCount = 0;
    Triangle.Desc.pSkin      = nullptr;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterGeometry(Triangle.Desc, Geometry), "register external topology");

    const auto          Material = RegisterMaterial(Runtime);
    const auto          Rigid    = RegisterTriangle(Runtime);
    RTXPTInstanceHandle Instance;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin external update");
    auto Desc = MakeInstance(Geometry, Material);
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.CreateInstance(Desc, Instance), "external instance requires a buffer");
    Desc.Vertices.Revision = 1;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.CreateInstance(Desc, Instance), "revision alone is insufficient");
    Desc.Geometry = Rigid;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.CreateInstance(Desc, Instance), "rigid instance rejects external revisions");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Rigid, Material), Instance), "create rigid instance");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceVertices(Instance, {}), "cannot change a rigid instance to external");
    Runtime.CancelUpdate();
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.SetInstanceVertices(Instance, {}), "external update requires a transaction");
}

static void TestMaterialValidation()
{
    RTXPTSceneRuntime   Runtime;
    RTXPTMaterialHandle Handle;
    RTXPTMaterialDesc   Desc;
    RTXPTMaterialAsset  Material;
    Require(!Material.NeedsAnyHit(), "default material stays opaque");
    Require(Material.Data.normalUV.U.x == 1 && Material.Data.normalUV.V.y == 1, "default UV transform is identity");
    Material.Data.flags = kMaterialFlag_CullBackFaces;
    Require(Material.NeedsAnyHit(), "single sided primitives reject back faces");
    Material.Data.flags = kMaterialFlag_AlphaBlend;
    Require(Material.NeedsAnyHit(), "blended primitives sample coverage");
    Desc.Data.flags = kMaterialFlag_AlphaBlend | kMaterialFlag_AlphaTested;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "ambiguous alpha mode");
    Desc.Data                 = {};
    Desc.Data.baseColorUV.U.z = std::numeric_limits<float>::infinity();
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "invalid UV transform");
    Desc.Data                        = {};
    Desc.Data.normalScrollLayerCount = kMaxNormalScrollLayers + 1;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "normal scroll layers past the maximum");
    Desc.Data.normalScrollLayerCount = kMaxNormalScrollLayers;
    SetNormalScrollVelocity(Desc.Data, kMaxNormalScrollLayers - 1, {0.0f, std::numeric_limits<float>::quiet_NaN()});
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "non-finite normal scroll velocity");
    Desc.Data       = {};
    Desc.Data.flags = kMaterialFlag_HasBaseColorTexture;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "texture flag without a texture");
    Desc.Data.flags        = 0;
    Desc.EmissionMagnitude = -1.0f;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "negative emission");
    Desc.EmissionMagnitude = 2.0f;
    ITextureView* pNull    = nullptr;
    Desc.ppTextures        = &pNull;
    Desc.TextureCount      = 1;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.RegisterMaterial(Desc, Handle), "null texture view");
    Desc.TextureCount                = 0;
    Desc.Data.normalScrollLayerCount = kMaxNormalScrollLayers;
    for (Uint32 Layer = 0; Layer < kMaxNormalScrollLayers; ++Layer)
        SetNormalScrollVelocity(Desc.Data, Layer, {0.25f, -0.5f});
    Require(!HasScrollingNormalMap(Desc.Data), "a normal map scrolls only with a normal texture");
    Desc.Data.flags = kMaterialFlag_HasNormalTexture;
    Require(HasScrollingNormalMap(Desc.Data), "a normal map with velocities scrolls");
    Desc.Data.normalScale = 0.0f;
    Require(!HasScrollingNormalMap(Desc.Data), "a normal map of scale zero does not scroll");
    Desc.Data.normalScale = 1.0f;
    for (Uint32 Layer = 0; Layer < kMaxNormalScrollLayers - 1; ++Layer)
        SetNormalScrollVelocity(Desc.Data, Layer, {0.0f, 0.0f});
    Require(HasScrollingNormalMap(Desc.Data), "the last layer alone scrolls the normal map");
    Desc.Data.normalScrollLayerCount = kMaxNormalScrollLayers - 1;
    Require(!HasScrollingNormalMap(Desc.Data), "a velocity past the layer count does not scroll the normal map");
    Desc.Data.flags = 0;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterMaterial(Desc, Handle), "valid material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseMaterial(Handle), "release material");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.ReleaseMaterial(Handle), "release a released material");

    RTXPTMaterialHandle Reused;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterMaterial(Desc, Reused), "register in a released slot");
    Require(Reused.Slot == Handle.Slot && Reused.Generation != Handle.Generation, "a reused slot gets a new generation");
}

static void TestMaterialAssetIds()
{
    //Geometries take asset ids from the same sequence, so a material's id is not its slot's.
    RTXPTSceneRuntime         Runtime;
    const RTXPTGeometryHandle Geometry = RegisterTriangle(Runtime);
    const RTXPTMaterialHandle First    = RegisterMaterial(Runtime);
    RegisterTriangle(Runtime);
    const RTXPTMaterialHandle Second   = RegisterMaterial(Runtime);
    Uint64                    FirstId  = 0;
    Uint64                    SecondId = 0;
    RequireResult(RTXPTSceneResult::Ok, Runtime.GetMaterialAssetId(First, FirstId), "asset id of a registered material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.GetMaterialAssetId(Second, SecondId), "asset id of a second material");
    Require(FirstId != 0 && SecondId != 0 && FirstId != SecondId, "registered materials have distinct asset ids");

    RTXPTInstanceHandle   FirstInstance, SecondInstance;
    RTXPTSceneSnapshotPtr Snapshot;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, First, 1), FirstInstance), "instance of the first material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Second, 2), SecondInstance), "instance of the second material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), "commit");
    Require(Snapshot->Instances.size() == 2, "both instances committed");
    Require(Snapshot->Instances[0]->Materials[0]->AssetId == FirstId, "the first material's id is the asset id its instance holds");
    Require(Snapshot->Instances[1]->Materials[0]->AssetId == SecondId, "the second material's id is the asset id its instance holds");

    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseMaterial(First), "release the first material");
    Uint64 ReleasedId = FirstId;
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.GetMaterialAssetId(First, ReleasedId), "asset id of a released material");
    Require(ReleasedId == 0, "a released material reports no asset id");
    Uint64 NullId = FirstId;
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.GetMaterialAssetId(RTXPTMaterialHandle{}, NullId), "asset id of a null handle");
    Require(NullId == 0, "a null handle reports no asset id");

    const RTXPTMaterialHandle Reused   = RegisterMaterial(Runtime);
    Uint64                    ReusedId = 0;
    Require(Reused.Slot == First.Slot, "the next material takes the released slot");
    RequireResult(RTXPTSceneResult::Ok, Runtime.GetMaterialAssetId(Reused, ReusedId), "asset id of the material in the released slot");
    Require(ReusedId != FirstId && ReusedId != SecondId, "a material in a released slot gets a new asset id");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.GetMaterialAssetId(First, ReleasedId), "the released handle stays invalid");
}

static void TestTransformValidation()
{
    Require(IsValidRTXPTInstanceTransform(float4x4::Scale(0.0254f) * Translation(3)), "scaled translation is valid");
    float4x4 Projective = float4x4::Identity();
    Projective._14      = 1;
    Require(!IsValidRTXPTInstanceTransform(Projective), "projective transform");
    Require(!IsValidRTXPTInstanceTransform(float4x4::Scale(1, 0, 1)), "singular transform");
    float4x4 NaN = float4x4::Identity();
    NaN._41      = std::numeric_limits<float>::quiet_NaN();
    Require(!IsValidRTXPTInstanceTransform(NaN), "non-finite transform");
}

static void TestUpdateRules()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTGeometryHandle Geometry = RegisterTriangle(Runtime);
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime);

    RTXPTSceneSnapshotPtr Initial = Runtime.GetSnapshot();
    Require(Initial && Initial->SnapshotId == 0 && Initial->Instances.empty() && Initial->Lights, "initial snapshot is empty");

    RTXPTInstanceHandle Instance;
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.CreateInstance(MakeInstance(Geometry, Material), Instance), "create outside an update");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin");
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.BeginUpdate(), "nested begin");
    RTXPTGeometryHandle Late;
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterGeometry(TriangleGeometry{}.Desc, Late), "register during an update");

    RTXPTInstanceDesc Bad = MakeInstance(Geometry, Material);
    Bad.MeshIndex         = 1;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.CreateInstance(Bad, Instance), "mesh index past the meshes");
    Bad               = MakeInstance(Geometry, Material);
    Bad.MaterialCount = 0;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.CreateInstance(Bad, Instance), "incomplete material binding");
    const RTXPTMaterialHandle Stale = {};
    Bad                             = MakeInstance(Geometry, Stale);
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.CreateInstance(Bad, Instance), "invalid material handle");
    float4x4 Pose       = float4x4::Identity();
    Bad                 = MakeInstance(Geometry, Material);
    Bad.pPose           = &Pose;
    Bad.PoseMatrixCount = 1;
    RequireResult(RTXPTSceneResult::InvalidPose, Runtime.CreateInstance(Bad, Instance), "pose on rigid geometry");
    Require(!Instance.IsValid(), "failed creation returns no handle");

    RTXPTSceneSnapshotPtr Snapshot;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), "commit of failed setters");
    Require(Snapshot->SnapshotId == 1 && Snapshot->ContentRevision == Initial->ContentRevision && Snapshot->Instances.empty(),
            "failed setters publish nothing");
    Require(!Runtime.IsUpdating(), "commit closes the update");
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.CommitUpdate(Snapshot), "commit outside an update");
}

// An instance becomes a sky occluder and a surface again, each a content change while it is enabled; a deformable one cannot.
static void TestSkyOccluders()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime);

    RTXPTInstanceHandle   Sky;
    RTXPTSceneSnapshotPtr Created, Occluding, Same, Disabled, Restored;
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.SetInstanceSkyOccluder(Sky, true), "sky occluder outside an update");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin creation");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(RegisterTriangle(Runtime), Material), Sky), "create the sky");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Created), "commit creation");
    Require(!Created->Instances[0]->SkyOccluder, "a new instance is a surface");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin occluding");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceSkyOccluder(Sky, true), "make it occlude");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Occluding), "commit occluding");
    Require(Occluding->Instances[0]->SkyOccluder && !Created->Instances[0]->SkyOccluder, "only the new snapshot has the occluder");
    Require(Occluding->ContentRevision != Created->ContentRevision, "a new sky occluder changes the content");

    RTXPTSceneHistory History;
    History.Publish(Created);
    Require(History.FindPreviousRigid(*Created->Instances[0]), "a surface has history");
    Require(!History.FindPreviousRigid(*Occluding->Instances[0]), "a sky occluder has no surface history");
    History.Publish(Occluding);
    Require(!History.FindPreviousRigid(*Created->Instances[0]), "a surface has no history of the sky occluder it was");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin the same");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceSkyOccluder(Sky, true), "the same sky occluder");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Same), "commit the same");
    Require(Same->Instances[0] == Occluding->Instances[0] && Same->ContentRevision == Occluding->ContentRevision, "an equal value changes nothing");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin disabling");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(Sky, false), "disable the sky");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Disabled), "commit disabling");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin restoring");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceSkyOccluder(Sky, false), "make it a surface again");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Restored), "commit restoring");
    Require(!Restored->Instances[0]->SkyOccluder && Restored->ContentRevision == Disabled->ContentRevision, "a disabled instance changes without a content change");

    RTXPTInstanceHandle Skinned;
    const float4x4      Pose = float4x4::Identity();
    RTXPTInstanceDesc   Desc = MakeInstance(RegisterTriangle(Runtime, 1), Material);
    Desc.pPose               = &Pose;
    Desc.PoseMatrixCount     = 1;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin skinned");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(Desc, Skinned), "create skinned");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceSkyOccluder(Skinned, true), "a skinned sky occluder");
    Runtime.CancelUpdate();
}

// The views that see an instance behind sky occluders: none at first, and a change is not one of the content.
static void TestBehindSkyMask()
{
    constexpr Uint8 FirstMask  = 1;
    constexpr Uint8 SecondMask = 6;

    RTXPTSceneRuntime         Runtime;
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime);
    const RTXPTGeometryHandle Geometry = RegisterTriangle(Runtime);

    RTXPTInstanceHandle   Hidden, Seen;
    RTXPTSceneSnapshotPtr Created, Changed, Same;
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.SetInstanceBehindSkyMask(Hidden, FirstMask), "mask behind the sky outside an update");

    RTXPTInstanceDesc Desc = MakeInstance(Geometry, Material);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin creation");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(Desc, Hidden), "create the hidden instance");
    Desc.BehindSkyMask = FirstMask;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(Desc, Seen), "create the seen instance");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Created), "commit creation");
    Require(Created->Instances[0]->BehindSkyMask == 0, "no view sees a new instance behind the sky");
    Require(Created->Instances[1]->BehindSkyMask == FirstMask, "the mask of the description");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin the change");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBehindSkyMask(Hidden, SecondMask), "change the mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Changed), "commit the change");
    Require(Changed->Instances[0]->BehindSkyMask == SecondMask && Created->Instances[0]->BehindSkyMask == 0, "only the new snapshot has the mask");
    Require(Changed->Instances[0]->Mask == Created->Instances[0]->Mask, "the mask of the scene TLAS stays");
    Require(Changed->ContentRevision == Created->ContentRevision, "the mask is not content");

    RTXPTSceneHistory History;
    History.Publish(Created);
    Require(History.FindPreviousRigid(*Changed->Instances[0]), "the surface keeps its history");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin the same");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBehindSkyMask(Hidden, SecondMask), "the same mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Same), "commit the same");
    Require(Same->Instances[0] == Changed->Instances[0], "an equal mask changes nothing");
}

static void TestInstanceLifecycle()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTGeometryHandle Geometry = RegisterTriangle(Runtime);
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime);

    RTXPTInstanceHandle   A, B;
    RTXPTSceneSnapshotPtr First;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 1");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 1), A), "create A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 2), B), "create B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(First), "commit 1");
    Require(First->Instances.size() == 2 && First->Instances[0]->Handle == A && First->Instances[1]->Handle == B, "instances in slot order");
    Require(First->Instances[0]->Geometry == First->Instances[1]->Geometry, "instances share the geometry asset");

    // Equal values change nothing.
    RTXPTSceneSnapshotPtr Second;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 2");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceTransform(A, Translation(1)), "same transform");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(A, 0, Material), "same material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(A, true), "same enabling");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Second), "commit 2");
    Require(Second->SnapshotId == First->SnapshotId + 1 && Second->ContentRevision == First->ContentRevision, "equal values keep the content revision");
    Require(Second->Instances[0] == First->Instances[0], "equal values keep the instance state");

    // A moved instance changes the content; the published snapshot does not change.
    RTXPTSceneSnapshotPtr Third;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 3");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceTransform(A, float4x4::Scale(0, 1, 1)), "singular transform");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceTransform(A, Translation(5)), "move A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Third), "commit 3");
    Require(Third->ContentRevision != Second->ContentRevision, "a move changes the content revision");
    Require(Third->Instances[0]->ContentRevision != Second->Instances[0]->ContentRevision, "a move changes the content revision of its instance");
    Require(Third->Instances[1]->ContentRevision == Second->Instances[1]->ContentRevision, "a move keeps the content revision of the other instances");
    Require(Third->Instances[0]->TransformRevision != Second->Instances[0]->TransformRevision, "a move changes the transform revision");
    Require(Third->Instances[0]->MaterialRevision == Second->Instances[0]->MaterialRevision, "a move keeps the material revision");
    Require(Second->Instances[0]->Transform._41 == 1.0f && Third->Instances[0]->Transform._41 == 5.0f, "snapshots are immutable");
    Require(Third->Instances[1] == Second->Instances[1], "other instances keep their state");

    // Changes of a disabled instance do not change the content; enabling does.
    RTXPTSceneSnapshotPtr Fourth, Fifth;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 4");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(B, false), "disable B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Fourth), "commit 4");
    Require(Fourth->ContentRevision != Third->ContentRevision && Fourth->Instances.size() == 2, "a disabled instance stays in the snapshot");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 5");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceTransform(B, Translation(7)), "move disabled B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Fifth), "commit 5");
    Require(Fifth->ContentRevision == Fourth->ContentRevision, "moving a disabled instance keeps the content revision");

    // The mask of an instance is kept; a new mask is not a content change, so the views that see the same instances
    // keep their history.
    constexpr Uint8       kFirstViewMask = 1;
    RTXPTSceneSnapshotPtr Masked, MaskedDisabled;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMask(A, kRTXPTDefaultInstanceMask), "same mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMask(A, kFirstViewMask), "mask A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Masked), "commit mask");
    Require(Masked->ContentRevision == Fifth->ContentRevision, "a new mask keeps the content revision");
    Require(Masked->Instances[0]->ContentRevision == Fifth->Instances[0]->ContentRevision, "a new mask keeps the content revision of its instance");
    Require(Fifth->Instances[0]->Mask == kRTXPTDefaultInstanceMask, "an earlier snapshot keeps the earlier mask");
    Require(Masked->Instances[0]->Mask == kFirstViewMask, "the next snapshot has the new mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin disabled mask");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMask(B, kFirstViewMask), "mask disabled B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(MaskedDisabled), "commit disabled mask");
    Require(MaskedDisabled->ContentRevision == Masked->ContentRevision, "masking a disabled instance keeps the content revision");

    // The near fade of an instance is kept, and a new one is a content change unless the instance is disabled.
    constexpr RTXPTInstanceNearFade kNearFade{8, 24};
    RTXPTSceneSnapshotPtr           Faded, SameFade;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin near fade");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceNearFade(A, {24, 8}), "near fade ending before it starts");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceNearFade(A, {-1, 8}), "near fade starting behind the camera");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceNearFade(A, {0, std::numeric_limits<float>::infinity()}), "near fade without end");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceNearFade(A, kNearFade), "fade A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Faded), "commit near fade");
    Require(Faded->ContentRevision != MaskedDisabled->ContentRevision, "a new near fade changes the content revision");
    Require(!MaskedDisabled->Instances[0]->NearFade.IsEnabled(), "an earlier snapshot keeps the earlier near fade");
    Require(kNearFade == Faded->Instances[0]->NearFade && Faded->Instances[0]->NearFade.IsEnabled(), "the next snapshot has the new near fade");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin same near fade");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceNearFade(A, kNearFade), "same near fade");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceNearFade(B, kNearFade), "fade disabled B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(SameFade), "commit same near fade");
    Require(SameFade->ContentRevision == Faded->ContentRevision, "the same near fade, or that of a disabled instance, keeps the content revision");

    // The opacity of an instance is kept, and a new one is a content change unless the instance is disabled.
    constexpr float       kOpacity = 0.4f;
    RTXPTSceneSnapshotPtr Translucent, SameOpacity;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin opacity");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceOpacity(A, -kOpacity), "negative opacity");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceOpacity(A, 1 + kOpacity), "opacity above 1");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceOpacity(A, std::numeric_limits<float>::quiet_NaN()), "opacity that is no number");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(A, kOpacity), "opacity of A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Translucent), "commit opacity");
    Require(Translucent->ContentRevision != SameFade->ContentRevision, "a new opacity changes the content revision");
    Require(SameFade->Instances[0]->Opacity == 1, "an earlier snapshot keeps the earlier opacity");
    Require(Translucent->Instances[0]->Opacity == kOpacity, "the next snapshot has the new opacity");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin same opacity");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(A, kOpacity), "same opacity");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(B, kOpacity), "opacity of disabled B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(SameOpacity), "commit same opacity");
    Require(SameOpacity->ContentRevision == Translucent->ContentRevision, "the same opacity, or that of a disabled instance, keeps the content revision");

    // The opacity leaves out transmissive materials, so it is no content change of an instance that has no others.
    RTXPTMaterialDesc TransmissiveDesc;
    TransmissiveDesc.Name       = "transmissive";
    TransmissiveDesc.Data.flags = kMaterialFlag_HasTransmission;
    RTXPTMaterialHandle   Transmissive;
    RTXPTSceneSnapshotPtr Glass, OtherGlass, SameMaterial;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin transmissive");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterMaterial(TransmissiveDesc, Transmissive), "register transmissive material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(A, 0, Transmissive), "make A transmissive");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Glass), "commit transmissive");
    Require(Glass->Instances[0]->GetOpacity(0) == 1, "a transmissive surface is opaque to the opacity of its instance");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin opacity of transmissive");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(A, 1), "opacity of transmissive A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(OtherGlass), "commit opacity of transmissive");
    Require(OtherGlass->ContentRevision == Glass->ContentRevision, "the opacity of a transmissive instance keeps the content revision");

    // The opacity and blend apply to a surface over a transmissive material, which every ray hits, as an additive one.
    RTXPTInstanceBlend Additive, InvalidColor;
    Additive.Additive     = true;
    InvalidColor.HasColor = true;
    InvalidColor.Color.x  = -1;
    RTXPTMaterialDesc SurfaceDesc;
    SurfaceDesc.Name       = "surface over transmission";
    SurfaceDesc.Data.flags = kMaterialFlag_HasTransmission | kMaterialFlag_SurfaceOverTransmission;
    RTXPTMaterialHandle   Surface;
    RTXPTSceneSnapshotPtr GlassSurface, AdditiveSnapshot;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin blend of transmissive");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceBlend(A, InvalidColor), "negative color");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBlend(A, Additive), "blend of transmissive A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(OtherGlass), "commit blend of transmissive");
    Require(OtherGlass->ContentRevision == Glass->ContentRevision && !OtherGlass->Instances[0]->IsLayered(0), "the blend of a transmissive instance keeps the content revision");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin surface over transmission");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RegisterMaterial(SurfaceDesc, Surface), "register surface over transmission");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(A, 0, Surface), "give A a surface over its transmission");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBlend(A, {}), "end the blend of A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(A, kOpacity), "opacity of the surface");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(GlassSurface), "commit surface over transmission");
    Require(GlassSurface->Instances[0]->GetOpacity(0) == kOpacity && GlassSurface->Instances[0]->IsLayered(0), "a surface over a transmissive material has the opacity of its instance");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin additive");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBlend(A, Additive), "additive A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(AdditiveSnapshot), "commit additive");
    Require(AdditiveSnapshot->ContentRevision != GlassSurface->ContentRevision && AdditiveSnapshot->Instances[0]->GetBlend(0) == Additive, "a new blend changes the content revision");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin the end of the blend");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceBlend(A, {}), "end the additive blend");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceOpacity(A, 1), "restore the opacity");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(A, 0, Transmissive), "restore the transmissive material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(OtherGlass), "commit the restored instance");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin restore material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(A, 0, Material), "restore the material of A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(SameMaterial), "commit restore material");

    // The cel shading of an instance has a record per material slot. It is kept, and another one is a content change.
    const auto                     SlotCount = static_cast<Uint32>(SameMaterial->Instances[0]->Materials.size());
    std::vector<RTXPTCelshadeData> Celshades(SlotCount);
    Celshades[0].Flags                  = kRTXPTCelshadeFlag_Enabled;
    Celshades[0].Params.Midpoint        = 0.25f;
    Celshades[0].LightDirection         = {0, -1, 0};
    auto InvalidCelshades               = Celshades;
    InvalidCelshades[0].Params.Softness = std::numeric_limits<float>::quiet_NaN();
    RTXPTSceneSnapshotPtr Celshaded, SameCelshade, Uncelshaded;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin cel shading");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceCelshades(A, Celshades.data(), SlotCount + 1), "a cel shading record without slot");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceCelshades(A, nullptr, SlotCount), "missing cel shading records");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceCelshades(A, InvalidCelshades.data(), SlotCount), "cel shading that is not finite");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceCelshades(A, Celshades.data(), SlotCount), "cel shade A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Celshaded), "commit cel shading");
    Require(Celshaded->ContentRevision != SameMaterial->ContentRevision, "cel shading changes the content revision");
    Require(SameMaterial->Instances[0]->GetCelshade(0) == nullptr, "an earlier snapshot keeps no cel shading");
    Require(Celshaded->Instances[0]->GetCelshade(0) != nullptr && Celshades[0] == *Celshaded->Instances[0]->GetCelshade(0), "the next snapshot has the cel shading");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin same cel shading");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceCelshades(A, Celshades.data(), SlotCount), "same cel shading");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(SameCelshade), "commit same cel shading");
    Require(Celshaded->ContentRevision == SameCelshade->ContentRevision, "the same cel shading keeps the content revision");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin without cel shading");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceCelshades(A, nullptr, 0), "end the cel shading of A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Uncelshaded), "commit without cel shading");
    Require(SameCelshade->ContentRevision != Uncelshaded->ContentRevision && Uncelshaded->Instances[0]->GetCelshade(0) == nullptr, "ending cel shading changes the content revision");

    // A removed instance leaves the next snapshot; its handle becomes stale and its slot gets a new generation.
    RTXPTSceneSnapshotPtr Sixth;
    RTXPTInstanceHandle   C;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 6");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RemoveInstance(A), "remove A");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.RemoveInstance(A), "remove A twice");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetInstanceMask(A, kRTXPTDefaultInstanceMask), "mask removed A");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetInstanceTransform(A, Translation(1)), "move removed A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 3), C), "create C");
    Require(C.Slot == A.Slot && C.Generation != A.Generation, "C reuses the slot of A with a new generation");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Sixth), "commit 6");
    Require(Sixth->Instances.size() == 2 && Sixth->Instances[0]->Handle == C && MaskedDisabled->Instances[0]->Handle == A, "removal reaches only the next snapshot");

    // A cancelled update publishes nothing, and its handles never match a later occupant.
    RTXPTInstanceHandle D, E;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 7");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 4), D), "create D");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RemoveInstance(C), "remove C");
    Runtime.CancelUpdate();
    Require(Runtime.GetSnapshot() == Sixth, "cancel keeps the snapshot");
    RTXPTSceneSnapshotPtr Seventh;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 8");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetInstanceEnabled(D, false), "handle of a cancelled update");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetInstanceSkyOccluder(D, true), "sky occluder of a cancelled update");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 4), E), "create E");
    Require(E.Slot == D.Slot && E.Generation != D.Generation, "E gets a generation the cancelled D never had");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(C, false), "C survived the cancelled removal");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Seventh), "commit 8");
    Require(Seventh->Instances.size() == 3, "three live instances");
}

static void TestPosesMaterialsAndLights()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTGeometryHandle Skinned  = RegisterTriangle(Runtime, 2);
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime, 1.0f);
    const RTXPTMaterialHandle Rough    = RegisterMaterial(Runtime, 0.5f);

    float4x4            Pose[2] = {float4x4::Identity(), Translation(1)};
    RTXPTInstanceHandle Instance;
    RTXPTInstanceDesc   Desc = MakeInstance(Skinned, Material);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin");
    RequireResult(RTXPTSceneResult::InvalidPose, Runtime.CreateInstance(Desc, Instance), "skinned instance without a pose");
    Desc.pPose           = Pose;
    Desc.PoseMatrixCount = 2;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(Desc, Instance), "skinned instance");
    RTXPTSceneSnapshotPtr First;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(First), "commit 1");

    RTXPTSceneSnapshotPtr Second;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 2");
    RequireResult(RTXPTSceneResult::InvalidPose, Runtime.SetInstancePose(Instance, Pose, 1), "pose of the wrong size");
    float4x4 Broken[2] = {Pose[0], Pose[1]};
    Broken[1]._22      = std::numeric_limits<float>::infinity();
    RequireResult(RTXPTSceneResult::InvalidPose, Runtime.SetInstancePose(Instance, Broken, 2), "non-finite pose");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstancePose(Instance, Pose, 2), "same pose");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceMaterial(Instance, 1, Rough), "material slot past the binding");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(Instance, 0, Material), "same material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Second), "commit 2");
    Require(Second->ContentRevision == First->ContentRevision && Second->Instances[0] == First->Instances[0], "equal pose and material change nothing");

    RTXPTSceneSnapshotPtr Third;
    Pose[1] = Translation(2);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 3");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstancePose(Instance, Pose, 2), "new pose");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceMaterial(Instance, 0, Rough), "new material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Third), "commit 3");
    const RTXPTSceneInstanceState& Old = *First->Instances[0];
    const RTXPTSceneInstanceState& New = *Third->Instances[0];
    Require(Third->ContentRevision != First->ContentRevision, "pose and material change the content");
    Require(New.PoseRevision != Old.PoseRevision && New.MaterialRevision != Old.MaterialRevision && New.TransformRevision == Old.TransformRevision,
            "pose and material revisions");
    Require((*Old.Pose)[1]._41 == 1.0f && (*New.Pose)[1]._41 == 2.0f, "the old pose is unchanged");
    Require(Old.Materials[0]->Data.roughnessFactor == 1.0f && New.Materials[0]->Data.roughnessFactor == 0.5f, "per-instance material binding");

    // Lights: equal lists change nothing.
    RTXPTSceneLight Light;
    Light.Light.Base.Center = float3{1, 2, 3};
    Light.Key               = {1, 2, 3, 4};
    RTXPTSceneSnapshotPtr Fourth, Fifth;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 4");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetLights(nullptr, 1), "null lights");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetLights(&Light, 1), "set a light");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Fourth), "commit 4");
    Require(Fourth->LightRevision != Third->LightRevision && Fourth->ContentRevision != Third->ContentRevision && Fourth->Lights->size() == 1, "a new light");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 5");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetLights(&Light, 1), "same light");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Fifth), "commit 5");
    Require(Fifth->LightRevision == Fourth->LightRevision && Fifth->ContentRevision == Fourth->ContentRevision, "an equal light changes nothing");

    // Released assets stay alive while instances use them, but cannot be bound again.
    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseMaterial(Rough), "release the bound material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseGeometry(Skinned), "release the bound geometry");
    Require(Fifth->Instances[0]->Materials[0]->Data.roughnessFactor == 0.5f && Fifth->Instances[0]->Geometry->JointCount == 2, "instances keep released assets");
    RTXPTInstanceHandle Other;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin 6");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetInstanceMaterial(Instance, 0, Rough), "bind a released material");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.CreateInstance(Desc, Other), "instance of a released geometry");
    Runtime.CancelUpdate();
}

static void TestPreparedRigidHistory()
{
    RTXPTSceneRuntime   Runtime;
    RTXPTSceneHistory   History;
    const auto          Geometry = RegisterTriangle(Runtime);
    const auto          Material = RegisterMaterial(Runtime);
    RTXPTInstanceHandle A, B;
    auto                Commit = [&]() {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), "history commit");
        return Snapshot;
    };
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "history begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 1), A), "history A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 2), B), "history B");
    const auto First = Commit();
    History.BeginPrepare();
    Require(!History.FindPreviousRigid(*First->Instances[0]), "new instance has no previous surface");
    const auto Token1 = History.Publish(First);
    Require(Token1.IsValid() && 1 == Token1.Execution && 0 == Token1.PreviousExecution, "first prepared token");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "move begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceTransform(B, Translation(5)), "move B");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RemoveInstance(A), "remove A before B");
    const auto Moved = Commit();
    History.BeginPrepare();
    Require(!History.GetToken().IsValid(), "preparing/failed frame invalidates published token");
    const auto* Previous = History.FindPreviousRigid(*Moved->Instances[0]);
    Require(Previous && 2.0f == Previous->Transform._41, "compact row zero still corresponds to B, not A");
    // A failed preparation publishes nothing. Retrying still resolves the last successful surface.
    History.BeginPrepare();
    Require(Previous == History.FindPreviousRigid(*Moved->Instances[0]), "failed prepare does not advance previous surface");
    const auto Token2 = History.Publish(Moved);
    Require(Token1.IsPreviousOf(Token2) && Token1.Epoch == Token2.Epoch, "successful prepare advances one execution");
    History.BeginPrepare();
    const auto Repeated = History.Publish(Moved);
    Require(Token2.IsPreviousOf(Repeated) && Repeated.Execution != Moved->SnapshotId, "same snapshot has distinct prepared executions");

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "reset begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceContinuity(B, RTXPTInstanceContinuity::Reset), "explicit reset");
    const auto Reset = Commit();
    History.BeginPrepare();
    Require(!History.FindPreviousRigid(*Reset->Instances[0]), "teleport rejects old surface");
    History.Publish(Reset);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "resume begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceContinuity(B, RTXPTInstanceContinuity::Continuous), "resume continuity");
    const auto Resumed = Commit();
    Require(History.FindPreviousRigid(*Resumed->Instances[0]), "reset frame can become the next continuous baseline");
    History.Publish(Resumed);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "untracked begin");
    constexpr auto InvalidContinuity = static_cast<RTXPTInstanceContinuity>(static_cast<Uint32>(RTXPTInstanceContinuity::Reset) + 1);
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetInstanceContinuity(B, InvalidContinuity), "invalid continuity");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceContinuity(B, RTXPTInstanceContinuity::Untracked), "untracked identity");
    const auto Untracked = Commit();
    Require(!History.FindPreviousRigid(*Untracked->Instances[0]), "untracked surface rejects history");
    History.Publish(Untracked);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "tracked again begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceContinuity(B, RTXPTInstanceContinuity::Continuous), "tracked again");
    const auto TrackedAgain = Commit();
    Require(!History.FindPreviousRigid(*TrackedAgain->Instances[0]), "untracked past cannot become valid retrospectively");
    History.Publish(TrackedAgain);

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "cancel reset begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceContinuity(B, RTXPTInstanceContinuity::Reset), "cancelled reset");
    Runtime.CancelUpdate();
    Require(History.FindPreviousRigid(*Runtime.GetSnapshot()->Instances[0]), "cancelled CPU update cannot invalidate the published correspondence");
    auto Faded     = *Runtime.GetSnapshot()->Instances[0];
    Faded.NearFade = {8, 24};
    Require(!History.FindPreviousRigid(Faded), "another near fade rejects surface history");
    auto Translucent    = *Runtime.GetSnapshot()->Instances[0];
    Translucent.Opacity = 0.4f;
    Require(!History.FindPreviousRigid(Translucent), "another opacity rejects surface history");
    // Rays hit a translucent surface at random, unless it reflects diffusely alone and without cel shading.
    auto DiffuseMaterial = std::make_shared<RTXPTMaterialAsset>(*Translucent.Materials[0]);
    DiffuseMaterial->Data.flags &= ~kMaterialFlag_DiffuseReflectionOnly;
    Translucent.Materials[0] = DiffuseMaterial;
    Require(!Translucent.IsLayered(0), "a translucent surface with specular reflections is not layered");
    DiffuseMaterial->Data.flags |= kMaterialFlag_DiffuseReflectionOnly;
    Require(Translucent.IsLayered(0), "a translucent diffuse surface is layered");
    auto TranslucentCelshaded = Translucent;
    std::vector<RTXPTCelshadeData> TranslucentCelshades(Translucent.Materials.size());
    TranslucentCelshades[0].Flags  = kRTXPTCelshadeFlag_Enabled;
    TranslucentCelshaded.Celshades = std::make_shared<const std::vector<RTXPTCelshadeData>>(TranslucentCelshades);
    Require(!TranslucentCelshaded.IsLayered(0), "a translucent cel shaded surface is not layered");
    auto OpaqueDiffuse    = Translucent;
    OpaqueDiffuse.Opacity = 1;
    Require(!OpaqueDiffuse.IsLayered(0), "an opaque surface is not layered");
    auto AdditiveState   = *Runtime.GetSnapshot()->Instances[0];
    AdditiveState.Blend.Additive = true;
    Require(!History.FindPreviousRigid(AdditiveState), "another blend rejects surface history");

    // The surfaces of an emissive material light the scene, unless a blend hides the emission or keeps it to the viewer.
    // A material that ignores the blend, as one that hides its surfaces does, stays as it is.
    const auto Emissive      = std::make_shared<RTXPTMaterialAsset>(*AdditiveState.Materials[0]);
    Emissive->Data.flags     = kMaterialFlag_EmissiveAreaLight;
    auto Emitter             = AdditiveState;
    Emitter.Materials[0]     = Emissive;
    Emitter.Blend            = {};
    Require(Emitter.IsEmissiveAreaLight(0), "an emissive surface lights the scene");
    Emitter.Blend.Additive = true;
    Require(!Emitter.IsEmissiveAreaLight(0) && Emitter.IsLayered(0), "an additive surface does not light the scene");
    Emitter.Blend          = {};
    Emitter.Blend.HasColor = true;
    Require(!Emitter.IsEmissiveAreaLight(0), "a surface of a solid color does not light the scene");
    Emissive->Data.flags |= kMaterialFlag_IgnoreInstanceBlend;
    Emitter.Opacity = 0.4f;
    Require(Emitter.IsEmissiveAreaLight(0) && !Emitter.IsLayered(0) && !Emitter.GetBlend(0).HasColor && Emitter.GetOpacity(0) == 1, "a material that ignores the blend of its instance keeps its looks");
    auto TranslucentSnapshot = std::make_shared<RTXPTSceneSnapshot>();
    TranslucentSnapshot->Instances.push_back(std::make_shared<RTXPTSceneInstanceState>(Translucent));
    RTXPTSceneHistory TranslucentHistory;
    TranslucentHistory.Publish(TranslucentSnapshot);
    Require(TranslucentHistory.FindPreviousRigid(Translucent), "the same opacity keeps surface history");
    auto TransmissiveMaterial = std::make_shared<RTXPTMaterialAsset>(*Translucent.Materials[0]);
    TransmissiveMaterial->Data.flags |= kMaterialFlag_HasTransmission;
    Translucent.Materials[0] = TransmissiveMaterial;
    Require(!TranslucentHistory.FindPreviousRigid(Translucent), "a translucent surface that turns transmissive rejects surface history");
    auto CelshadeOff          = std::make_shared<std::vector<RTXPTCelshadeData>>(Runtime.GetSnapshot()->Instances[0]->Materials.size());
    auto CelshadeOn           = std::make_shared<std::vector<RTXPTCelshadeData>>(*CelshadeOff);
    CelshadeOn->front().Flags = kRTXPTCelshadeFlag_Enabled;
    auto Celshaded            = *Runtime.GetSnapshot()->Instances[0];
    Celshaded.Celshades       = CelshadeOff;
    Require(History.FindPreviousRigid(Celshaded), "records that do not cel shade keep surface history");
    Celshaded.Celshades = CelshadeOn;
    Require(!History.FindPreviousRigid(Celshaded), "turning cel shading on rejects surface history");

    auto CelshadedSnapshot = std::make_shared<RTXPTSceneSnapshot>();
    CelshadedSnapshot->Instances.push_back(std::make_shared<RTXPTSceneInstanceState>(Celshaded));
    RTXPTSceneHistory CelshadedHistory;
    CelshadedHistory.Publish(CelshadedSnapshot);
    auto Posed                    = std::make_shared<std::vector<RTXPTCelshadeData>>(*CelshadeOn);
    Posed->front().LightDirection = {1, 0, 0};
    Posed->front().HeadForward    = {0, 0, 1};
    Posed->front().HeadOrigin     = {1, 2, 3};
    Celshaded.Celshades           = Posed;
    Require(CelshadedHistory.FindPreviousRigid(Celshaded), "a moving light and head of cel shading keep surface history");
    auto HairPushed                       = std::make_shared<std::vector<RTXPTCelshadeData>>(*CelshadeOn);
    HairPushed->front().ModelID           = 2;
    HairPushed->front().HairShadowPush    = {0, -1, 0};
    HairPushed->front().OwnShadowDistance = 1;
    HairPushed->front().FaceMixDistance   = 1;
    Celshaded.Celshades                   = HairPushed;
    Require(CelshadedHistory.FindPreviousRigid(Celshaded), "a moving shadow of the hair keeps surface history");
    auto HairShadowed = std::make_shared<std::vector<RTXPTCelshadeData>>(*HairPushed);
    HairShadowed->front().Flags |= kRTXPTCelshadeFlag_HairShadow;
    Celshaded.Celshades = HairShadowed;
    Require(!CelshadedHistory.FindPreviousRigid(Celshaded), "turning the shadow of the hair on rejects surface history");
    auto HairMixed = std::make_shared<std::vector<RTXPTCelshadeData>>(*HairPushed);
    HairMixed->front().Flags |= kRTXPTCelshadeFlag_HairFaceMix;
    Celshaded.Celshades = HairMixed;
    Require(!CelshadedHistory.FindPreviousRigid(Celshaded), "showing the face through the hair rejects surface history");
    auto Restyled                     = std::make_shared<std::vector<RTXPTCelshadeData>>(*CelshadeOn);
    Restyled->front().Params.Midpoint = 0.5f;
    Celshaded.Celshades               = Restyled;
    Require(!CelshadedHistory.FindPreviousRigid(Celshaded), "other parameters of cel shading reject surface history");
    auto OpaqueChanged         = *TrackedAgain->Instances[0];
    OpaqueChanged.Materials[0] = std::make_shared<RTXPTMaterialAsset>(*OpaqueChanged.Materials[0]);
    Require(History.FindPreviousRigid(OpaqueChanged), "opaque material identity alone does not change geometric correspondence");
    auto MaskedMaterial = std::make_shared<RTXPTMaterialAsset>(*OpaqueChanged.Materials[0]);
    MaskedMaterial->Data.flags |= kMaterialFlag_AlphaTested;
    OpaqueChanged.Materials[0] = MaskedMaterial;
    Require(!History.FindPreviousRigid(OpaqueChanged), "changed coverage/failed masked binding rejects surface history");
    MaskedMaterial->Data.flags = kMaterialFlag_AlphaBlend;
    Require(!History.FindPreviousRigid(OpaqueChanged), "switching to blended coverage rejects surface history");
    MaskedMaterial->Data.flags = kMaterialFlag_CullBackFaces;
    Require(!History.FindPreviousRigid(OpaqueChanged), "changing sidedness rejects surface history");

    auto SkinnedGeometry        = std::make_shared<RTXPTGeometryAsset>(*TrackedAgain->Instances[0]->Geometry);
    SkinnedGeometry->JointCount = 1;
    auto SkinnedState           = std::make_shared<RTXPTSceneInstanceState>(*TrackedAgain->Instances[0]);
    SkinnedState->Geometry      = SkinnedGeometry;
    auto SkinnedSnapshot        = std::make_shared<RTXPTSceneSnapshot>();
    SkinnedSnapshot->Instances.push_back(SkinnedState);
    RTXPTSceneHistory SkinnedHistory;
    SkinnedHistory.Publish(SkinnedSnapshot);
    Require(!SkinnedHistory.FindPreviousRigid(*SkinnedState), "skinned geometry cannot pretend current deformation is previous data");
    Require(SkinnedHistory.FindPreviousSurface(*SkinnedState), "stable skinned topology can be paired with a published deformed range");

    auto OtherGeometry     = *TrackedAgain->Instances[0];
    OtherGeometry.Geometry = std::make_shared<RTXPTGeometryAsset>(*OtherGeometry.Geometry);
    Require(!History.FindPreviousRigid(OtherGeometry), "different immutable geometry/layout version rejects correspondence");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "disable begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(B, false), "disable");
    History.Publish(Commit());
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "restore begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(B, true), "restore");
    const auto Restored = Commit();
    Require(!History.FindPreviousRigid(*Restored->Instances[0]), "absence then recovery has no previous surface");
    History.Publish(Restored);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "reuse begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RemoveInstance(B), "remove B");
    RTXPTInstanceHandle Reused;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 5), Reused), "reuse slot");
    const auto ReusedSnapshot = Commit();
    Require(B.Slot == Reused.Slot && B.Generation != Reused.Generation, "test exercises slot reuse");
    Require(!History.FindPreviousRigid(*ReusedSnapshot->Instances[0]), "generation prevents inherited history");
    const auto OldEpoch = History.GetToken().Epoch;
    History.Reset();
    const auto NewToken = History.Publish(ReusedSnapshot);
    Require(NewToken.Epoch != OldEpoch && !Repeated.IsPreviousOf(NewToken), "residency reset creates a different epoch");
}

static void TestSkinnedVertexHistory()
{
    constexpr Uint32          VertexCount    = 3;
    constexpr Uint32          AllocationBase = 6;
    RTXPTSkinnedVertexHistory History{AllocationBase, VertexCount};
    std::vector<float>        Storage(AllocationBase + VertexCount * RTXPTSkinnedVertexHistory::RangeCount);
    auto                      WritePose = [&](Uint64 Revision, float Position) {
        Require(History.PreparePose(Revision), "changed pose requests skinning");
        std::fill_n(Storage.begin() + History.OutputBase, VertexCount, Position);
    };
    Require(!History.HasPreviousPose(1), "new skin has no published vertices");
    WritePose(1, 1);
    History.PoseRevision = 1; // Skin and BLAS succeeded, but the containing Prepare has not committed yet.
    Require(!History.HasPreviousPose(1), "successful skin alone cannot publish scene history");
    History.Publish();
    const auto FirstBase = History.GetPreviousBase();
    Require(History.HasPreviousPose(1) && !History.PreparePose(1), "unchanged pose shares published vertices without reskinning");
    WritePose(2, 2);
    const auto ScratchBase = History.OutputBase;
    Require(FirstBase != ScratchBase && 1 == Storage[FirstBase], "new skin cannot overwrite the last successful surface");
    // Simulate failed BLAS: do not accept PoseRevision. Identical-pose retry must reuse the scratch range.
    WritePose(2, 2);
    Require(ScratchBase == History.OutputBase && History.HasPreviousPose(1), "failed BLAS retry preserves published surface");
    History.PoseRevision = 2;
    Require(!History.PreparePose(2), "retry after a later Prepare failure can reuse completed skin/BLAS");
    Require(History.HasPreviousPose(1) && !History.HasPreviousPose(2), "later scene failure cannot publish partial skin results");
    WritePose(3, 3);
    Require(ScratchBase == History.OutputBase && 1 == Storage[FirstBase], "different-pose retry still protects successful baseline");
    History.PoseRevision = 3;
    History.Publish();
    Require(History.HasPreviousPose(3) && ScratchBase == History.GetPreviousBase(), "whole Prepare success advances skin baseline");
    Storage.resize(Storage.size() * 2);
    Require(3 == Storage[History.GetPreviousBase()], "stable offsets survive storage relocation");
    WritePose(4, 4);
    Require(FirstBase == History.OutputBase && 3 == Storage[History.GetPreviousBase()], "next frame reuses only the older range");
    History.PoseRevision = 4;
    History.Publish();
    History.InvalidatePrevious();
    Require(!History.HasPrevious() && !History.HasPreviousPose(4), "successful absence invalidates published skin history");
    Require(!History.PreparePose(4), "absence does not discard reusable current pose cache");
}

static void TestIndependentSurfaceLifetimes()
{
    RTXPTSceneRuntime   Runtime;
    RTXPTSceneHistory   History;
    const auto          Geometry = RegisterTriangle(Runtime);
    const auto          Variant  = RegisterTriangle(Runtime);
    const auto          Material = RegisterMaterial(Runtime);
    RTXPTInstanceHandle A, B;
    const auto          Commit = [&]() {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), "paired history commit");
        return Snapshot;
    };
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "paired history begin");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material), A), "paired A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Geometry, Material, 2), B), "paired B");
    History.Publish(Commit());
    // A new immutable geometry version (including a UV-layout variant) replaces only its own instance.
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "replace paired A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.RemoveInstance(A), "remove paired A");
    RTXPTInstanceHandle Replacement;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CreateInstance(MakeInstance(Variant, Material), Replacement), "create variant");
    const auto Changed = Commit();
    Require(A.Slot == Replacement.Slot && A.Generation != Replacement.Generation, "variant exercises slot reuse");
    History.BeginPrepare();
    for (const auto& Instance : Changed->Instances)
        Require((Instance->Handle.Slot == B.Slot) == (History.FindPreviousRigid(*Instance) != nullptr), "only unchanged B retains its previous surface");
    History.Publish(Changed);
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "disable paired A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(Replacement, false), "disable paired replacement");
    History.Publish(Commit());
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "restore paired A");
    RequireResult(RTXPTSceneResult::Ok, Runtime.SetInstanceEnabled(Replacement, true), "restore paired replacement");
    const auto Restored = Commit();
    for (const auto& Instance : Restored->Instances)
        Require((Instance->Handle.Slot == B.Slot) == (History.FindPreviousRigid(*Instance) != nullptr), "restoration invalidates A without discarding B");
}

static RTXPTSceneEffectDesc MakeEffect(const RTXPTMaterialHandle& Material, Uint8 Mask, float X = 0)
{
    RTXPTSceneEffectDesc Desc;
    Desc.Origin   = float3{X, 0, 0};
    Desc.Material = Material;
    Desc.Mask     = Mask;
    return Desc;
}

// Effects are set within an update, validated, and versioned per mask bit apart from the content; they keep their
// materials resident.
static void TestEffects()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime, 1.0f);
    const RTXPTMaterialHandle Rough    = RegisterMaterial(Runtime, 0.5f);
    constexpr Uint8           MainBit = 0x1, MirrorBit = 0x2;

    const RTXPTSceneEffectDesc Main = MakeEffect(Material, MainBit);
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.SetEffects(&Main, 1), "effects outside an update");

    const auto Commit = [&](const RTXPTSceneEffectDesc* pEffects, Uint32 Count, const char* Text) {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.SetEffects(pEffects, Count), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), Text);
        return Snapshot;
    };

    const RTXPTSceneSnapshotPtr Empty = Commit(nullptr, 0, "no effects");
    Require(Empty->Effects && Empty->Effects->empty() && Empty->GetEffectRevision(0xFF) == 0, "a scene starts without effects");

    // Invalid effects are rejected and leave the effects as they were.
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin invalid effects");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetEffects(nullptr, 1), "null effects");
    RTXPTSceneEffectDesc Flat = Main;
    Flat.Up                   = Flat.Right;
    Require(!IsRTXPTSceneEffectValid(Flat), "a quad without area is invalid");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetEffects(&Flat, 1), "a quad without area");
    RTXPTSceneEffectDesc Shifted = Main;
    Shifted.BlendShift           = 2;
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetEffects(&Shifted, 1), "a blend shift past 1");
    RTXPTSceneEffectDesc Unregistered = Main;
    Unregistered.Material             = {};
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetEffects(&Unregistered, 1), "an effect without material");
    RTXPTSceneSnapshotPtr Rejected;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Rejected), "commit invalid effects");
    Require(Rejected->Effects->empty(), "rejected effects are not set");
    Require(IsRTXPTSceneEffectValid(Main), "a unit quad is valid");

    const RTXPTSceneEffectDesc  Both[] = {Main, MakeEffect(Material, MirrorBit, 1)};
    const RTXPTSceneSnapshotPtr First  = Commit(Both, 2, "two views' effects");
    Require(First->Effects->size() == 2 && First->ContentRevision == Empty->ContentRevision, "effects are not content");
    Require(First->GetEffectRevision(MainBit) != 0 && First->GetEffectRevision(MirrorBit) != 0, "each bit with new effects advances");

    const RTXPTSceneSnapshotPtr Same = Commit(Both, 2, "the same effects");
    Require(Same->EffectRevisions == First->EffectRevisions, "equal effects change no revision");

    // Only the bit whose effects change advances.
    const RTXPTSceneEffectDesc  Moved[] = {Main, MakeEffect(Material, MirrorBit, 2)};
    const RTXPTSceneSnapshotPtr Second  = Commit(Moved, 2, "the mirror's effect moves");
    Require(Second->GetEffectRevision(MainBit) == First->GetEffectRevision(MainBit), "the main view's effects keep their revision");
    Require(Second->GetEffectRevision(MirrorBit) != First->GetEffectRevision(MirrorBit), "the mirror's effects advance");
    Require(Second->GetEffectRevision(MainBit | MirrorBit) == Second->GetEffectRevision(MirrorBit), "a mask follows the latest of its bits");

    const RTXPTSceneEffectDesc  Rougher[] = {MakeEffect(Rough, MainBit), Moved[1]};
    const RTXPTSceneSnapshotPtr Third     = Commit(Rougher, 2, "the main effect shows another material");
    Require(Third->GetEffectRevision(MainBit) != Second->GetEffectRevision(MainBit), "another material advances its bit");

    // A released material stays with the effects that show it, but cannot be shown again.
    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseMaterial(Rough), "release the shown material");
    Require((*Third->Effects)[0].Material->Data.roughnessFactor == 0.5f, "effects keep released materials");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin released material");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetEffects(Rougher, 2), "show a released material");
    Runtime.CancelUpdate();

    const RTXPTSceneSnapshotPtr Cleared = Commit(nullptr, 0, "clear the effects");
    Require(Cleared->Effects->empty() && Cleared->GetEffectRevision(MainBit) != Third->GetEffectRevision(MainBit) &&
                Cleared->GetEffectRevision(MirrorBit) != Third->GetEffectRevision(MirrorBit),
            "clearing the effects advances every bit that had some");
}

static RTXPTSceneEntityLightDesc MakeEntityLight(Uint8 Mask, float X = 0)
{
    RTXPTSceneEntityLightDesc Desc;
    Desc.Position = float3{X, 0, 0};
    Desc.Radius   = 16;
    Desc.Color    = float3{1, 0.5f, 0.25f};
    Desc.Mask     = Mask;
    return Desc;
}

// Light made a spot light shining along +X: full within 18.2 degrees of its axis, none beyond 25.8, out to 100 units.
static RTXPTSceneEntityLightDesc MakeSpotEntityLight(RTXPTSceneEntityLightDesc Light)
{
    Light.Shape        = RTXPTEntityLightShape::Spot;
    Light.Direction    = float3{1, 0, 0};
    Light.CosOuterCone = 0.9f;
    Light.CosInnerCone = 0.95f;
    Light.Range        = 100;
    return Light;
}

// Entity lights are set within an update and validated; rejected lights leave the lights and their revisions as they
// were.
static void TestEntityLightValidation()
{
    RTXPTSceneRuntime               Runtime;
    const RTXPTSceneEntityLightDesc Main = MakeEntityLight(0x1);
    RequireResult(RTXPTSceneResult::InvalidState, Runtime.SetEntityLights(&Main, 1), "entity lights outside an update");

    RTXPTSceneSnapshotPtr Empty;
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin no entity lights");
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Empty), "commit no entity lights");
    Require(Empty->EntityLights && Empty->EntityLights->empty() && Empty->GetEffectRevision(0xFF) == 0,
            "a scene starts without entity lights");

    const float Infinity = std::numeric_limits<float>::infinity();
    const float NaN      = std::numeric_limits<float>::quiet_NaN();
    const auto  Modified = [&Main](auto Modify) {
        RTXPTSceneEntityLightDesc Light = Main;
        Modify(Light);
        return Light;
    };
    const auto RequireInvalid = [&Runtime](const RTXPTSceneEntityLightDesc& Light, const char* Text) {
        Require(!IsRTXPTSceneEntityLightValid(Light), Text);
        RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetEntityLights(&Light, 1), Text);
    };

    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin invalid entity lights");
    RequireResult(RTXPTSceneResult::InvalidArgument, Runtime.SetEntityLights(nullptr, 1), "null entity lights");
    RequireInvalid(Modified([](auto& Light) { Light.Radius = 0; }), "a light without radius");
    RequireInvalid(Modified([NaN](auto& Light) { Light.Radius = NaN; }), "a light with a non-finite radius");
    RequireInvalid(Modified([Infinity](auto& Light) { Light.Position = float3{Infinity, 0, 0}; }), "a light at a non-finite position");
    RequireInvalid(Modified([](auto& Light) { Light.Color = float3{1, -1, 1}; }), "a light with a negative color");
    RequireInvalid(Modified([NaN](auto& Light) { Light.Color = float3{1, NaN, 1}; }), "a light with a non-finite color");
    RequireInvalid(Modified([](auto& Light) { Light.Mask = 0; }), "a light no view sees");
    const auto UnknownFalloff = static_cast<RTXPTEntityLightFalloff>(static_cast<Uint32>(RTXPTEntityLightFalloff::Windowed) + 1);
    RequireInvalid(Modified([UnknownFalloff](auto& Light) { Light.Falloff = UnknownFalloff; }), "a light of an unknown falloff");
    const auto Spot = [&Modified](auto Modify) {
        return Modified([Modify](auto& Light) {
            Light = MakeSpotEntityLight(Light);
            Modify(Light);
        });
    };
    const auto UnknownShape = static_cast<RTXPTEntityLightShape>(static_cast<Uint32>(RTXPTEntityLightShape::Spot) + 1);
    RequireInvalid(Spot([UnknownShape](auto& Light) { Light.Shape = UnknownShape; }), "a light of an unknown shape");
    RequireInvalid(Spot([](auto& Light) { Light.Direction = float3{0, 0, 0}; }), "a spot light without a direction");
    RequireInvalid(Spot([NaN](auto& Light) { Light.Direction = float3{1, NaN, 0}; }), "a spot light with a non-finite direction");
    RequireInvalid(Spot([](auto& Light) { Light.CosOuterCone = 0.96f; }), "a spot light whose outer cone lies inside its inner cone");
    RequireInvalid(Spot([](auto& Light) { Light.CosOuterCone = -1.5f; }), "a spot light whose outer cone cosine is below -1");
    RequireInvalid(Spot([](auto& Light) { Light.CosInnerCone = 1.5f; }), "a spot light whose inner cone cosine is above 1");
    RequireInvalid(Spot([NaN](auto& Light) { Light.CosInnerCone = NaN; }), "a spot light with a non-finite cone");
    RequireInvalid(Spot([](auto& Light) { Light.Range = 0; }), "a spot light without range");
    RequireInvalid(Spot([Infinity](auto& Light) { Light.Range = Infinity; }), "a spot light with a non-finite range");
    const std::vector<RTXPTSceneEntityLightDesc> TooMany(kRTXPTMaxSceneEntityLights + 1, Main);
    RequireResult(RTXPTSceneResult::LimitExceeded, Runtime.SetEntityLights(TooMany.data(), static_cast<Uint32>(TooMany.size())),
                  "more entity lights than a scene holds");

    RTXPTSceneSnapshotPtr Rejected;
    RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Rejected), "commit invalid entity lights");
    Require(Rejected->EntityLights->empty() && Rejected->EffectRevisions == Empty->EffectRevisions,
            "rejected entity lights are not set");
    Require(IsRTXPTSceneEntityLightValid(Modified([](auto& Light) { Light.Color = float3{0, 0, 0}; })), "a black light is valid");
    Require(IsRTXPTSceneEntityLightValid(Modified([](auto& Light) { Light.Falloff = RTXPTEntityLightFalloff::Windowed; })),
            "a windowed light is valid");
    Require(IsRTXPTSceneEntityLightValid(MakeSpotEntityLight(Main)), "a spot light is valid");
    Require(IsRTXPTSceneEntityLightValid(Spot([](auto& Light) { Light.CosOuterCone = Light.CosInnerCone; })), "a hard-edged spot light is valid");
    const RTXPTSceneEntityLightDesc WholeSphere = Spot([](auto& Light) {
        Light.CosOuterCone = -1;
        Light.CosInnerCone = 1;
    });
    Require(IsRTXPTSceneEntityLightValid(WholeSphere), "a spot light over the whole sphere is valid");
    const RTXPTSceneEntityLightDesc PointWithoutCone = Modified([NaN](auto& Light) {
        Light.Direction = float3{NaN, 0, 0};
        Light.Range     = 0;
    });
    Require(IsRTXPTSceneEntityLightValid(PointWithoutCone), "a point light ignores the cone");
}

// A spot light projects the texture of a registered material when its cone and its up direction give the texture a place.
static void TestEntityLightMaterial()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTMaterialHandle Material  = RegisterMaterial(Runtime);
    const float               NaN       = std::numeric_limits<float>::quiet_NaN();
    const auto                Projected = [Material](auto Modify) {
        RTXPTSceneEntityLightDesc Light = MakeSpotEntityLight(MakeEntityLight(0x1));
        Light.Up                        = float3{0, 0, 1};
        Light.Material                  = Material;
        Modify(Light);
        return Light;
    };
    const RTXPTSceneEntityLightDesc Valid = Projected([](auto&) {});

    Require(IsRTXPTSceneEntityLightValid(Valid), "a spot light with a material is valid");
    Require(IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.Up = float3{5, 0, 1}; })), "the up direction may lean along the light");
    Require(IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.CosOuterCone = 0; })), "a texture spans up to half the sphere");
    Require(!IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.CosOuterCone = -0.1f; })), "a texture spans no more than half the sphere");
    Require(!IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.CosOuterCone = Light.CosInnerCone = 1; })), "a cone without width has no texture");
    Require(!IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.Up = float3{0, 0, 0}; })), "a texture needs an up direction");
    Require(!IsRTXPTSceneEntityLightValid(Projected([](auto& Light) { Light.Up = Light.Direction; })), "a texture's up direction is not the light's");
    Require(!IsRTXPTSceneEntityLightValid(Projected([NaN](auto& Light) { Light.Up = float3{0, NaN, 1}; })), "a texture's up direction is finite");

    const auto Commit = [&Runtime](const RTXPTSceneEntityLightDesc& Light, const char* Text) {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.SetEntityLights(&Light, 1), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), Text);
        return Snapshot;
    };

    const RTXPTSceneSnapshotPtr First = Commit(Valid, "a light with a material");
    Require((*First->EntityLights)[0].Material != nullptr, "a snapshot holds the material of its light");
    Require(Commit(Valid, "the same light with a material")->EffectRevisions == First->EffectRevisions, "an unchanged light with a material changes no revision");

    const RTXPTSceneSnapshotPtr Rolled = Commit(Projected([](auto& Light) { Light.Up = float3{0, 1, 0}; }), "the texture turns");
    Require(Rolled->GetEffectRevision(0x1) != First->GetEffectRevision(0x1), "turning the texture advances the revision");

    RTXPTSceneEntityLightDesc   Plain     = Projected([](auto& Light) { Light.Material = {}; });
    const RTXPTSceneSnapshotPtr WithoutIt = Commit(Plain, "the light loses its material");
    Require(WithoutIt->GetEffectRevision(0x1) != Rolled->GetEffectRevision(0x1), "losing the material advances the revision");
    Require((*WithoutIt->EntityLights)[0].Material == nullptr, "a light without material holds none");
    Plain.Up = float3{0, 1, 0};
    Require(Commit(Plain, "a light without material turns")->EffectRevisions == WithoutIt->EffectRevisions, "a light without material ignores its up direction");

    RequireResult(RTXPTSceneResult::Ok, Runtime.ReleaseMaterial(Material), "release the light's material");
    RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), "begin a light with a released material");
    RequireResult(RTXPTSceneResult::InvalidHandle, Runtime.SetEntityLights(&Valid, 1), "a released material");
    Runtime.CancelUpdate();
}

// Entity lights are versioned per mask bit like the effects: a bit advances only when the lights that have it change,
// whatever the other bits of their masks.
static void TestEntityLightRevisions()
{
    RTXPTSceneRuntime         Runtime;
    const RTXPTMaterialHandle Material = RegisterMaterial(Runtime);
    static constexpr Uint8    MainBit = 0x1, MirrorBit = 0x2, PortalBit = 0x4;

    const auto Commit = [&](const RTXPTSceneEntityLightDesc* pLights, Uint32 Count, const char* Text) {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.SetEntityLights(pLights, Count), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), Text);
        return Snapshot;
    };

    const RTXPTSceneSnapshotPtr     Empty = Commit(nullptr, 0, "no entity lights");
    const RTXPTSceneEntityLightDesc Main  = MakeEntityLight(MainBit);

    const RTXPTSceneEntityLightDesc Both[] = {Main, MakeEntityLight(MirrorBit, 1)};
    const RTXPTSceneSnapshotPtr     First  = Commit(Both, 2, "two views' entity lights");
    Require(First->EntityLights->size() == 2 && First->ContentRevision == Empty->ContentRevision, "entity lights are not content");
    Require(First->GetEffectRevision(MainBit) != 0 && First->GetEffectRevision(MirrorBit) != 0, "each bit with new lights advances");
    Require(First->GetEffectRevision(PortalBit) == 0, "a bit without lights keeps its revision");

    const RTXPTSceneSnapshotPtr Same = Commit(Both, 2, "the same entity lights");
    Require(Same->EffectRevisions == First->EffectRevisions, "equal entity lights change no revision");

    // Lights of different bits may change places: each bit still sees the same lights in the same order.
    const RTXPTSceneEntityLightDesc Swapped[] = {Both[1], Both[0]};
    const RTXPTSceneSnapshotPtr     Reordered = Commit(Swapped, 2, "the entity lights change places");
    Require(Reordered->EffectRevisions == First->EffectRevisions, "reordering other bits' lights changes no revision");

    // Only the bit whose lights change advances.
    const RTXPTSceneEntityLightDesc Moved[] = {Main, MakeEntityLight(MirrorBit, 2)};
    const RTXPTSceneSnapshotPtr     Second  = Commit(Moved, 2, "the mirror's light moves");
    Require(Second->GetEffectRevision(MainBit) == First->GetEffectRevision(MainBit), "the main view's lights keep their revision");
    Require(Second->GetEffectRevision(MirrorBit) != First->GetEffectRevision(MirrorBit), "the mirror's lights advance");
    Require((*First->EntityLights)[1].Desc.Position.x == 1, "a snapshot keeps its entity lights");

    const auto RequireChanges = [](const RTXPTSceneSnapshotPtr& Before, const RTXPTSceneSnapshotPtr& After, bool bMain, bool bMirror,
                                   const char* Text) {
        Require((Before->GetEffectRevision(MainBit) != After->GetEffectRevision(MainBit)) == bMain,
                std::string{Text} + ": the main view's revision");
        Require((Before->GetEffectRevision(MirrorBit) != After->GetEffectRevision(MirrorBit)) == bMirror,
                std::string{Text} + ": the mirror's revision");
    };

    // A light both views share. Each view keeps its revision while its own lights stay, whatever happens to the other's.
    const RTXPTSceneEntityLightDesc SharedLight = MakeEntityLight(MainBit | MirrorBit, 3);
    const RTXPTSceneSnapshotPtr     Shared      = Commit(&SharedLight, 1, "a light both views share");
    RequireChanges(Second, Shared, true, true, "sharing one light");

    const RTXPTSceneEntityLightDesc Split[] = {MakeEntityLight(MainBit, 3), MakeEntityLight(MirrorBit, 4)};
    const RTXPTSceneSnapshotPtr     Apart   = Commit(Split, 2, "the mirror's copy of the shared light moves");
    RequireChanges(Shared, Apart, false, true, "moving the mirror's copy");

    const RTXPTSceneSnapshotPtr Rejoined = Commit(&SharedLight, 1, "the views share the light again");
    RequireChanges(Apart, Rejoined, false, true, "rejoining the light");

    RTXPTSceneEntityLightDesc Remasked   = SharedLight;
    Remasked.Mask                        = MainBit;
    const RTXPTSceneSnapshotPtr MainOnly = Commit(&Remasked, 1, "the mirror stops seeing the shared light");
    RequireChanges(Rejoined, MainOnly, false, true, "dropping the mirror's bit");

    Remasked.Mask                      = MainBit | PortalBit;
    const RTXPTSceneSnapshotPtr Portal = Commit(&Remasked, 1, "a third view starts seeing the light");
    RequireChanges(MainOnly, Portal, false, false, "adding another view's bit");
    Require(Portal->GetEffectRevision(PortalBit) != MainOnly->GetEffectRevision(PortalBit), "the third view's revision advances");

    // A light that stops casting shadows lights other surfaces: each view seeing it advances.
    RTXPTSceneEntityLightDesc Shadowless  = Remasked;
    Shadowless.CastShadows                = false;
    const RTXPTSceneSnapshotPtr NoShadows = Commit(&Shadowless, 1, "the light stops casting shadows");
    RequireChanges(Portal, NoShadows, true, false, "turning the shadows off");
    Require(NoShadows->GetEffectRevision(PortalBit) != Portal->GetEffectRevision(PortalBit), "the third view's revision advances with the shadows");
    Require(Commit(&Shadowless, 1, "the same shadowless light")->EffectRevisions == NoShadows->EffectRevisions, "an unchanged shadowless light changes no revision");
    const RTXPTSceneSnapshotPtr ShadowsBack = Commit(&Remasked, 1, "the light casts shadows again");
    RequireChanges(NoShadows, ShadowsBack, true, false, "turning the shadows back on");

    // A light whose owner stops casting shadows lights the owner's surfaces: each view seeing it advances.
    RTXPTSceneEntityLightDesc OwnerShadowless  = Remasked;
    OwnerShadowless.OwnerCastsShadows          = false;
    const RTXPTSceneSnapshotPtr NoOwnerShadows = Commit(&OwnerShadowless, 1, "the light's owner stops casting shadows");
    RequireChanges(ShadowsBack, NoOwnerShadows, true, false, "turning the owner's shadows off");
    Require(NoOwnerShadows->GetEffectRevision(PortalBit) != ShadowsBack->GetEffectRevision(PortalBit),
            "the third view's revision advances with the owner's shadows");
    Require(Commit(&OwnerShadowless, 1, "the same light without its owner's shadows")->EffectRevisions == NoOwnerShadows->EffectRevisions,
            "an unchanged light without its owner's shadows changes no revision");
    const RTXPTSceneSnapshotPtr OwnerShadowsBack = Commit(&Remasked, 1, "the light's owner casts shadows again");
    RequireChanges(NoOwnerShadows, OwnerShadowsBack, true, false, "turning the owner's shadows back on");

    // A light whose falloff changes lights the surfaces differently: each view seeing it advances.
    RTXPTSceneEntityLightDesc WindowedLight     = Remasked;
    WindowedLight.Falloff                       = RTXPTEntityLightFalloff::Windowed;
    const RTXPTSceneSnapshotPtr WindowedFalloff = Commit(&WindowedLight, 1, "the light falls off within its radius");
    RequireChanges(OwnerShadowsBack, WindowedFalloff, true, false, "changing the falloff");
    Require(WindowedFalloff->GetEffectRevision(PortalBit) != OwnerShadowsBack->GetEffectRevision(PortalBit), "the third view's revision advances with the falloff");
    Require(Commit(&WindowedLight, 1, "the same windowed light")->EffectRevisions == WindowedFalloff->EffectRevisions, "an unchanged windowed light changes no revision");
    const RTXPTSceneSnapshotPtr ClampedBack = Commit(&Remasked, 1, "the light is clamped again");
    RequireChanges(WindowedFalloff, ClampedBack, true, false, "changing the falloff back");

    // A light that becomes a spot light, or whose cone changes, lights other directions: each view seeing it advances.
    const RTXPTSceneEntityLightDesc SpotLight = MakeSpotEntityLight(Remasked);
    const RTXPTSceneSnapshotPtr     SpotShape = Commit(&SpotLight, 1, "the light becomes a spot light");
    RequireChanges(ClampedBack, SpotShape, true, false, "changing the shape");
    Require(SpotShape->GetEffectRevision(PortalBit) != ClampedBack->GetEffectRevision(PortalBit), "the third view's revision advances with the shape");
    Require(Commit(&SpotLight, 1, "the same spot light")->EffectRevisions == SpotShape->EffectRevisions, "an unchanged spot light changes no revision");
    using ModifyLight               = void (*)(RTXPTSceneEntityLightDesc&);
    const ModifyLight ConeChanges[] = {
        [](RTXPTSceneEntityLightDesc& Light) { Light.Direction = float3{0, 1, 0}; },
        [](RTXPTSceneEntityLightDesc& Light) { Light.CosOuterCone = 0.8f; },
        [](RTXPTSceneEntityLightDesc& Light) { Light.CosInnerCone = 0.99f; },
        [](RTXPTSceneEntityLightDesc& Light) { Light.Range = 50; },
    };
    RTXPTSceneSnapshotPtr Before = SpotShape;
    for (const ModifyLight Modify : ConeChanges)
    {
        RTXPTSceneEntityLightDesc Changed = SpotLight;
        Modify(Changed);
        const RTXPTSceneSnapshotPtr After = Commit(&Changed, 1, "the spot light's cone changes");
        RequireChanges(Before, After, true, false, "changing the cone");
        Before = Commit(&SpotLight, 1, "the spot light's cone changes back");
    }
    const RTXPTSceneSnapshotPtr PointBack = Commit(&Remasked, 1, "the light is a point light again");
    RequireChanges(Before, PointBack, true, false, "changing the shape back");
    RTXPTSceneEntityLightDesc IgnoredCone = SpotLight;
    IgnoredCone.Shape                     = RTXPTEntityLightShape::Point;
    Require(Commit(&IgnoredCone, 1, "a point light with a cone")->EffectRevisions == PointBack->EffectRevisions,
            "the cone of a point light changes no revision");

    // Effects and entity lights advance the same bits; each advances a bit alone or both together.
    const auto CommitBoth = [&](const RTXPTSceneEffectDesc* pEffects, Uint32 EffectCount, const RTXPTSceneEntityLightDesc* pLights,
                                Uint32 LightCount, const char* Text) {
        RTXPTSceneSnapshotPtr Snapshot;
        RequireResult(RTXPTSceneResult::Ok, Runtime.BeginUpdate(), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.SetEffects(pEffects, EffectCount), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.SetEntityLights(pLights, LightCount), Text);
        RequireResult(RTXPTSceneResult::Ok, Runtime.CommitUpdate(Snapshot), Text);
        return Snapshot;
    };
    const RTXPTSceneEffectDesc  Effect     = MakeEffect(Material, MainBit);
    const RTXPTSceneSnapshotPtr WithEffect = CommitBoth(&Effect, 1, Moved, 2, "an effect joins the main view's light");
    RequireChanges(PointBack, WithEffect, true, true, "adding an effect and changing the lights");

    const RTXPTSceneSnapshotPtr Steady = CommitBoth(&Effect, 1, Moved, 2, "the same effect and lights");
    Require(Steady->EffectRevisions == WithEffect->EffectRevisions, "an unchanged effect and lights change no revision");

    const RTXPTSceneEntityLightDesc MainMoved[] = {MakeEntityLight(MainBit, 5), Moved[1]};
    const RTXPTSceneSnapshotPtr     LightOnly   = CommitBoth(&Effect, 1, MainMoved, 2, "only the main view's light moves");
    RequireChanges(Steady, LightOnly, true, false, "moving a light beside an unchanged effect");

    const RTXPTSceneEffectDesc  EffectMoved = MakeEffect(Material, MainBit, 6);
    const RTXPTSceneSnapshotPtr EffectOnly  = CommitBoth(&EffectMoved, 1, MainMoved, 2, "only the main view's effect moves");
    RequireChanges(LightOnly, EffectOnly, true, false, "moving an effect beside unchanged lights");
    Require(EffectOnly->EntityLights == LightOnly->EntityLights, "unchanged entity lights are shared between snapshots");

    const RTXPTSceneSnapshotPtr Cleared = CommitBoth(&EffectMoved, 1, nullptr, 0, "clear the entity lights");
    Require(Cleared->EntityLights->empty(), "cleared entity lights are empty");
    RequireChanges(EffectOnly, Cleared, true, true, "clearing the lights advances every bit that had some");
    Require(Cleared->GetEffectRevision(PortalBit) == EffectOnly->GetEffectRevision(PortalBit), "a bit without lights keeps its revision");
}

int main()
{
    try
    {
        TestGeometryValidation();
        TestExternalVertices();
        TestMaterialValidation();
        TestMaterialAssetIds();
        TestTransformValidation();
        TestUpdateRules();
        TestInstanceLifecycle();
        TestSkyOccluders();
        TestBehindSkyMask();
        TestPosesMaterialsAndLights();
        TestPreparedRigidHistory();
        TestIndependentSurfaceLifetimes();
        TestSkinnedVertexHistory();
        TestEffects();
        TestEntityLightValidation();
        TestEntityLightRevisions();
        TestEntityLightMaterial();
    }
    catch (const std::exception& Error)
    {
        std::cerr << "FAIL " << Error.what() << '\n';
        return 1;
    }
    std::cout << "PASS RTXPTSceneRuntime\n";
    return 0;
}
