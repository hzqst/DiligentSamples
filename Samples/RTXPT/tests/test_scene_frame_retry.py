"""Compile the production allocation/build methods against deterministic device failures.

No GPU is needed. Method bodies are taken from RTXPTSceneFrame.cpp, so a regression
in the actual control flow fails these tests rather than a duplicate implementation.
Run with Python and clang++ on PATH. GPU correctness is covered separately.
"""
from pathlib import Path
import subprocess
import tempfile


def method(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


MOCKS = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>
#include <cstdio>
#include "RTXPTSkinnedVertexHistory.hpp"
using Uint32 = uint32_t;
using Uint64 = uint64_t;
constexpr int BIND_RAY_TRACING=1, BUFFER_MODE_UNDEFINED=0, USAGE_IMMUTABLE=1;
constexpr int VT_FLOAT32=1, RAYTRACING_GEOMETRY_FLAG_OPAQUE=1;
constexpr int RESOURCE_STATE_TRANSITION_MODE_TRANSITION=1, RAYTRACING_BUILD_AS_PREFER_FAST_TRACE=1;
constexpr int TLAS_INSTANCE_DATA_SIZE=64;
enum HIT_GROUP_BINDING_MODE { HIT_GROUP_BINDING_MODE_PER_GEOMETRY, HIT_GROUP_BINDING_MODE_USER_DEFINED, HIT_GROUP_BINDING_MODE_LAST=HIT_GROUP_BINDING_MODE_USER_DEFINED };
constexpr Uint32 INVALID_INDEX=~0u;
constexpr int kRTXPTImmediateContextMask=1, kMinTLASInstances=16, kHitGroupStride=1;
constexpr Uint32 kGeometryVertexStride=32;
struct float3 { float x,y,z; };
struct float4x4 {};
template<class T> struct RefCntAutoPtr {
    std::shared_ptr<T> ptr;
    struct Proxy {
        RefCntAutoPtr& owner; T* raw=nullptr;
        operator T**() { return &raw; }
        ~Proxy() { owner.ptr.reset(raw); }
    };
    Proxy operator&() { return {*this}; }
    operator bool() const { return !!ptr; }
    operator T*() const { return ptr.get(); }
    T* operator->() const { return ptr.get(); }
    T* RawPtr() const { return ptr.get(); }
    void Release() { ptr.reset(); }
};
struct BufferDesc { Uint64 Size=0; int Usage=0; };
BufferDesc MakeBufferDesc(const char*, Uint64 size, int, int, int) { return {size}; }
struct BufferData { const void* Data; Uint64 Size; };
struct IBuffer { BufferDesc desc; const auto& GetDesc() const { return desc; } };
struct ScratchSizes { Uint64 Build=256, Update=128; };
struct BLASTriangleDesc { const char* GeometryName; Uint32 MaxVertexCount,VertexValueType,VertexComponentCount,MaxPrimitiveCount; };
struct BottomLevelASDesc { int ImmediateContextMask; const char* Name; BLASTriangleDesc* pTriangles; Uint32 TriangleCount; };
struct IBottomLevelAS { bool built=false; ScratchSizes GetScratchBufferSizes() { return {}; } };
struct TopLevelASDesc { int ImmediateContextMask; const char* Name; Uint32 MaxInstanceCount; int Flags; };
struct TLASBuildInfo { Uint32 InstanceCount=0; HIT_GROUP_BINDING_MODE BindingMode=HIT_GROUP_BINDING_MODE_PER_GEOMETRY; Uint32 FirstContributionToHitGroupIndex=0; };
struct ITopLevelAS {
    TopLevelASDesc desc; TLASBuildInfo info;
    const auto& GetDesc() { return desc; }
    const auto& GetBuildInfo() { return info; }
    ScratchSizes GetScratchBufferSizes() { return {}; }
};
struct BLASBuildTriangleData { const char* GeometryName; IBuffer* pVertexBuffer; Uint32 VertexStride,VertexCount,VertexValueType,VertexComponentCount,PrimitiveCount; int Flags; };
struct BuildBLASAttribs {
    IBottomLevelAS* pBLAS; int BLASTransitionMode, GeometryTransitionMode;
    const BLASBuildTriangleData* pTriangleData; Uint32 TriangleDataCount;
    IBuffer* pScratchBuffer; int ScratchBufferTransitionMode; bool Update;
};
struct TLASBuildInstanceData { IBottomLevelAS* pBLAS=nullptr; };
struct BuildTLASAttribs {
    ITopLevelAS* pTLAS; int TLASTransitionMode, BLASTransitionMode;
    const TLASBuildInstanceData* pInstances; Uint32 InstanceCount; IBuffer* pInstanceBuffer;
    int InstanceBufferTransitionMode; Uint32 BaseContributionToHitGroupIndex=0, HitGroupStride; HIT_GROUP_BINDING_MODE BindingMode;
    IBuffer* pScratchBuffer; int ScratchBufferTransitionMode; bool Update;
};
struct MockDevice {
    int calls=0, fail=0;
    bool Fails() { return ++calls==fail; }
    void CreateBuffer(BufferDesc desc, const BufferData*, IBuffer** out) { *out=Fails()?nullptr:new IBuffer{desc}; }
    void CreateBLAS(BottomLevelASDesc, IBottomLevelAS** out) { *out=Fails()?nullptr:new IBottomLevelAS; }
    void CreateTLAS(TopLevelASDesc desc, ITopLevelAS** out) { *out=Fails()?nullptr:new ITopLevelAS{desc}; }
};
struct IDeviceContext {
    int blasBuilds=0, tlasBuilds=0;
    bool failTLASBuild=false;
    Uint64 lastCopyOffset=0;
    void CopyBuffer(IBuffer* src, Uint64 start, int, IBuffer* dst, Uint64 offset, Uint64 bytes, int) {
        assert(src && dst && start==0 && bytes==3*kGeometryVertexStride);
        lastCopyOffset=offset;
    }
    void BuildBLAS(const BuildBLASAttribs& a) { assert(a.pBLAS && a.pScratchBuffer); a.pBLAS->built=true; ++blasBuilds; }
    void BuildTLAS(const BuildTLASAttribs& a) {
        assert(a.pTLAS && a.pInstanceBuffer && a.pScratchBuffer);
        // As TopLevelASBase::SetInstanceData leaves the build info when it fails: with the previous instance count.
        if (failTLASBuild) {
            a.pTLAS->info.BindingMode=HIT_GROUP_BINDING_MODE_LAST;
            a.pTLAS->info.FirstContributionToHitGroupIndex=INVALID_INDEX;
            return;
        }
        a.pTLAS->info={a.InstanceCount,a.BindingMode,a.BaseContributionToHitGroupIndex};
        ++tlasBuilds;
    }
};
Uint32 NextCapacity(Uint32 old, Uint32 count, Uint32 minimum) { return std::max({old*2,count,minimum}); }
enum class RTXPTErrorCode { Ok, SkinningPassFailed, JointPaletteFailed, SkinningBindingsFailed, SkinningDispatchFailed, BLASBuildFailed };
#define LOG_ERROR_MESSAGE(...) ((void)0)
struct RTXPTGeometryAsset { const char* Name="skin"; bool ExternalVertices=false; Uint32 VertexCount=3; };
struct GeometryResidency { Uint32 VertexBase=0,SkinBase=0,NormalSkinBase=0; };
struct SkinnedInstance { Diligent::RTXPTSkinnedVertexHistory Vertices{0,3}; RefCntAutoPtr<IBottomLevelAS> BLAS; std::vector<Uint64> AnyHitMask; bool NeedsBLASRebuild=false; };
struct State {
    std::shared_ptr<RTXPTGeometryAsset> Geometry=std::make_shared<RTXPTGeometryAsset>();
    std::shared_ptr<std::vector<float4x4>> Pose=std::make_shared<std::vector<float4x4>>(1);
    Uint64 PoseRevision=1;
    Uint32 MeshIndex=0;
    struct { RefCntAutoPtr<IBuffer> pBuffer; } Vertices;
};
struct SkinJob { bool RefreshVertices=true; State* pState; SkinnedInstance* pInstance; GeometryResidency* pGeometry; Uint32 TLASIndex=0; };
struct RTXPTSkinningBindings { IBuffer *pSourceVertices,*pSkinData,*pJointMatrices,*pSkinnedVertices; };
struct RTXPTSkinningDispatch { Uint32 SourceVertexBase,DestVertexBase,JointBase,VertexCount,SkinBase,NormalSkinBase; };
struct BufferHolder { RefCntAutoPtr<IBuffer> Buffer; bool Upload(MockDevice*, IDeviceContext*, const std::vector<float4x4>&, bool&) { return true; } };
struct MockSkinning {
    float value=1;
    std::vector<float> positions=std::vector<float>(6);
    bool IsReady() { return true; }
    bool Initialize(MockDevice*, void*, void*, void*) { return true; }
    bool Bind(RTXPTSkinningBindings) { return true; }
    bool Dispatch(IDeviceContext*, RTXPTSkinningDispatch range) {
        std::fill_n(positions.begin()+range.DestVertexBase,range.VertexCount,value); return true;
    }
};
struct Fixture {
    MockDevice* Device;
    RefCntAutoPtr<IBuffer> BLASScratch, PlaceholderVertices;
    RefCntAutoPtr<IBottomLevelAS> PlaceholderBLAS;
    struct { int TLASCreateCount=0,TLASBuildCount=0,SkinningDispatchCount=0,ExternalVertexCopyCount=0; } Stats;
    MockSkinning Skinning;
    BufferHolder JointMatrices,Vertices,SkinData,SkinnedVertices;
    struct { void *pEngineFactory=nullptr,*pStateCache=nullptr,*pPSOCache=nullptr; } CreateInfo;
    bool failSkinBuild=true;
    int skinBuilds=0;
    IBuffer* expectedSource=nullptr;
    bool BuildMeshBLAS(IDeviceContext*, const RTXPTGeometryAsset& asset, const GeometryResidency&, Uint32, const std::vector<Uint64>&, IBuffer* source, Uint32 base, RefCntAutoPtr<IBottomLevelAS>& blas) {
        if (asset.ExternalVertices) assert(source==expectedSource && base==0);
        ++skinBuilds;
        if (!blas) blas.ptr=std::make_shared<IBottomLevelAS>();
        if (failSkinBuild) return false;
        blas->built=true; return true;
    }
'''

MAIN = r'''
};
int main() {
    for (int fail=1; fail<=3; ++fail) {
        MockDevice device; device.fail=fail; IDeviceContext context; Fixture f{&device}; Fixture::TLASStorage storage; bool changed=false;
        std::vector<TLASBuildInstanceData> instances(1);
        assert(!f.BuildTLAS(&context,storage,instances,changed));
        assert(!storage.TLAS && !changed && context.tlasBuilds==0);
        device.fail=0;
        assert(f.BuildTLAS(&context,storage,instances,changed));
        assert(changed && context.tlasBuilds==1);
        auto old=storage.TLAS.RawPtr(); instances.resize(100); device.fail=device.calls+2;
        assert(!f.BuildTLAS(&context,storage,instances,changed));
        assert(storage.TLAS.RawPtr()==old);
        device.fail=0; assert(f.BuildTLAS(&context,storage,instances,changed));
    }
    // A build the backend abandons is a failure in every binding mode, for a new TLAS and for one with content.
    for (const auto mode : {HIT_GROUP_BINDING_MODE_PER_GEOMETRY,HIT_GROUP_BINDING_MODE_USER_DEFINED}) {
        MockDevice device; IDeviceContext context; Fixture f{&device}; Fixture::TLASStorage storage; storage.BindingMode=mode;
        std::vector<TLASBuildInstanceData> instances(1);
        for (int builds=0; builds<2; ++builds) {
            bool changed=false;
            context.failTLASBuild=true;
            assert(!f.BuildTLAS(&context,storage,instances,changed));
            assert(!storage.TLAS && !storage.InstanceBuffer && !storage.Scratch && context.tlasBuilds==builds);
            context.failTLASBuild=false; changed=false;
            assert(f.BuildTLAS(&context,storage,instances,changed));
            assert(storage.TLAS && changed && context.tlasBuilds==builds+1);
        }
    }
    for (int fail=1; fail<=3; ++fail) {
        MockDevice device; device.fail=fail; IDeviceContext context; Fixture f{&device};
        assert(!f.BuildPlaceholderBLAS(&context));
        assert(!f.PlaceholderBLAS && context.blasBuilds==0);
        device.fail=0; assert(f.BuildPlaceholderBLAS(&context));
        assert(f.PlaceholderBLAS->built && context.blasBuilds==1);
        assert(f.BuildPlaceholderBLAS(&context) && context.blasBuilds==1);
    }
    MockDevice device; IDeviceContext context; Fixture f{&device}; State state; SkinnedInstance instance; GeometryResidency geometry;
    std::vector<SkinJob> jobs{{true,&state,&instance,&geometry,0}};
    std::vector<TLASBuildInstanceData> instances(1); bool changed=false;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::BLASBuildFailed);
    assert(instance.Vertices.PoseRevision==0);
    jobs[0].RefreshVertices=instance.Vertices.PoseRevision!=state.PoseRevision; f.failSkinBuild=false;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(instance.Vertices.PoseRevision==state.PoseRevision && instance.BLAS->built);
    instance.Vertices.Publish();
    const auto published=instance.Vertices.GetPreviousBase();
    state.PoseRevision=2; f.Skinning.value=2; f.failSkinBuild=true;
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision);
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::BLASBuildFailed);
    assert(instance.Vertices.HasPreviousPose(1) && f.Skinning.positions[published]==1);
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision); f.failSkinBuild=false;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(instance.Vertices.HasPreviousPose(1) && f.Skinning.positions[published]==1);
    // A later scene-table/TLAS failure cannot publish this completed skin. Retry with another pose.
    state.PoseRevision=3; f.Skinning.value=3;
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision);
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(instance.Vertices.HasPreviousPose(1) && f.Skinning.positions[published]==1);
    instance.Vertices.Publish();
    assert(instance.Vertices.HasPreviousPose(3) && f.Skinning.positions[instance.Vertices.GetPreviousBase()]==3);
    // Collection observed a changed coverage mask, then a later instance failed before skin jobs ran.
    // The transient job is gone on retry; unchanged pose must still rebuild the old opaque BLAS.
    instance.AnyHitMask={1}; instance.NeedsBLASRebuild=true;
    jobs[0].RefreshVertices=false;
    const int beforeRebuild=f.skinBuilds;
    f.failSkinBuild=true;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::BLASBuildFailed);
    assert(instance.NeedsBLASRebuild);
    f.failSkinBuild=false;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(f.skinBuilds==beforeRebuild+2 && !instance.NeedsBLASRebuild);
    // A failed external update leaves the published range intact. Retry copies into the same scratch range.
    state.Geometry->ExternalVertices=true;
    state.Pose.reset();
    state.Vertices.pBuffer.ptr=std::make_shared<IBuffer>();
    f.expectedSource=state.Vertices.pBuffer.RawPtr();
    f.SkinnedVertices.Buffer.ptr=std::make_shared<IBuffer>();
    const int beforeExternal=f.Stats.SkinningDispatchCount;
    const auto lastBase=instance.Vertices.GetPreviousBase();
    state.PoseRevision=4;
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision);
    f.failSkinBuild=true;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::BLASBuildFailed);
    assert(instance.Vertices.HasPreviousPose(3) && context.lastCopyOffset!=lastBase*kGeometryVertexStride);
    const auto scratch=context.lastCopyOffset;
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision);
    f.failSkinBuild=false;
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(context.lastCopyOffset==scratch && f.Stats.ExternalVertexCopyCount==2);
    instance.Vertices.Publish();
    jobs[0].RefreshVertices=instance.Vertices.PreparePose(state.PoseRevision);
    assert(f.PrepareSkinnedInstances(&context,jobs,instances,changed)==RTXPTErrorCode::Ok);
    assert(instance.Vertices.HasPreviousPose(4) && f.Stats.ExternalVertexCopyCount==2 && f.Stats.SkinningDispatchCount==beforeExternal);
    std::puts("TLAS/placeholder failures, published skin history and pose/coverage/external retries passed");
}
'''


def main():
    source = (Path(__file__).resolve().parent.parent / "src/RTXPTSceneFrame.cpp").read_text(encoding="utf-8")
    signatures = ["bool BuildBLAS(", "bool BuildPlaceholderBLAS(", "bool BuildTLAS(", "RTXPTErrorCode PrepareSkinnedInstances("]
    program = MOCKS + method(source, "struct TLASStorage") + ";\n" + "\n".join(method(source, signature) for signature in signatures) + MAIN
    with tempfile.TemporaryDirectory(prefix="rtxpt-retry-") as directory:
        path = Path(directory)
        (path / "test.cpp").write_text(program, encoding="utf-8")
        executable = path / "test.exe"
        src = Path(__file__).resolve().parent.parent / "src"
        primitives = Path(__file__).resolve().parents[4] / "DiligentCore/Primitives/interface"
        subprocess.run(["clang++", "-std=c++17", "-I", str(src), "-I", str(primitives), str(path / "test.cpp"), "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
