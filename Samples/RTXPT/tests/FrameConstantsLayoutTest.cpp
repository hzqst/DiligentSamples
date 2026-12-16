// Copyright 2026 Diligent Graphics LLC. Licensed under Apache-2.0.
// The host writes SampleConstants (RTXPTFrameConstants.hpp) and the path tracer reads them as the constant buffer of
// PathTracer/PathTracerShared.h, so both must have one layout. The host's static_asserts only check the host side, and
// HLSL packs a constant buffer by its own rules (a uint array starts every element on a 16-byte boundary). This test
// compiles the shader header as the path tracer does and compares the reflected offsets and size with the host's.
#include <Windows.h>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include "../../../../DiligentCore/Graphics/GraphicsEngineD3D12/interface/EngineFactoryD3D12.h"
#include "../../../../DiligentCore/Graphics/GraphicsEngineVulkan/interface/EngineFactoryVk.h"
#include "GraphicsAccessories.hpp"
#include "../src/RTXPTFrameConstants.hpp"
using namespace Diligent;

// When the DX compiler is not loaded, Diligent compiles with GLSLang (Vulkan) or FXC (D3D12) instead and only warns
// with this text (ShaderVkImpl.cpp, ShaderD3DBase.cpp). The probe checks DXC's packing, so a fallback fails it.
static constexpr char s_CompilerFallbackWarning[] = "Using default shader compiler";

static unsigned                Errors           = 0;
static bool                    CompilerFellBack = false;
static void DILIGENT_CALL_TYPE Message(DEBUG_MESSAGE_SEVERITY Severity, const Char* Text, const Char*, const Char*, int)
{
    if (Severity >= DEBUG_MESSAGE_SEVERITY_ERROR) ++Errors;
    if (Severity >= DEBUG_MESSAGE_SEVERITY_WARNING) std::cerr << Text << '\n';
    if (std::strstr(Text, s_CompilerFallbackWarning) != nullptr) CompilerFellBack = true;
}
static void Require(bool OK, const std::string& Text)
{
    if (!OK) throw std::runtime_error{Text};
}

// A compute shader that declares the frame constants as PathTracer/PathTracerBridge.hlsli does, and reads them so that
// the compiler keeps the buffer.
static constexpr char s_ProbeSource[] = R"(
#include "PathTracer/PathTracerShared.h"
ConstantBuffer<SampleConstants> g_Const;
RWByteAddressBuffer             u_Output;
[numthreads(1, 1, 1)]
void main()
{
    u_Output.Store(0, g_Const.initialMediumSlots[0] + g_Const.initialMediumSlots[1] + g_Const.initialMediumCount);
}
)";

static constexpr char s_ConstantBufferName[] = "g_Const";

// The path tracer's shader model on devices without hit objects (RTXPTRayTracingPass.cpp). Constant buffer packing
// does not depend on it.
static constexpr ShaderVersion s_ShaderModel{6, 5};

struct ExpectedMember
{
    const char* Name;
    size_t      Offset;
    // Nonzero for a member the shader must declare as a uint (1) or a uintN vector of this many components: a float or
    // a vector of another type in its place would keep every offset and still misread the host's values.
    Uint32 UintComponents = 0;
};

// Every member of SampleConstants, in declaration order, at its host offset.
static constexpr ExpectedMember s_Members[] = {
    {"viewProj", offsetof(SampleConstants, viewProj)},
    {"viewProjInv", offsetof(SampleConstants, viewProjInv)},
    {"cameraPositionAndTime", offsetof(SampleConstants, cameraPositionAndTime)},
    {"viewportSizeAndFrameIndex", offsetof(SampleConstants, viewportSizeAndFrameIndex)},
    {"view", offsetof(SampleConstants, view)},
    {"previousView", offsetof(SampleConstants, previousView)},
    {"camera", offsetof(SampleConstants, camera)},
    {"ptConsts", offsetof(SampleConstants, ptConsts)},
    {"envMap", offsetof(SampleConstants, envMap)},
    {"sun", offsetof(SampleConstants, sun)},
    {"backgroundColor", offsetof(SampleConstants, backgroundColor)},
    {"initialMediumSlots", offsetof(SampleConstants, initialMediumSlots), kRTXPTInitialMediumCapacity},
    {"initialMediumCount", offsetof(SampleConstants, initialMediumCount), 1},
    {"_padding", offsetof(SampleConstants, _padding)},
};

// Whether the shader declares Member as a uint (Components 1) or a uintN vector, not an array.
static bool IsUintOfComponents(const ShaderCodeVariableDesc& Member, Uint32 Components)
{
    if (Member.BasicType != SHADER_CODE_BASIC_TYPE_UINT || Member.ArraySize != 0)
        return false;
    if (Components == 1)
        return Member.Class == SHADER_CODE_VARIABLE_CLASS_SCALAR;
    return Member.Class == SHADER_CODE_VARIABLE_CLASS_VECTOR && Member.NumColumns == Components;
}

// The reflected members of SampleConstants and the offset they are relative to.
struct ReflectedMembers
{
    const ShaderCodeVariableDesc* pMembers   = nullptr;
    Uint32                        Count      = 0;
    Uint32                        BaseOffset = 0;
};

// DXIL reflects a ConstantBuffer<T> as one structure variable that holds the members of T, SPIR-V as those members.
static ReflectedMembers GetSampleConstantsMembers(const ShaderCodeBufferDesc& Buffer)
{
    const bool bWrapped = Buffer.NumVariables == 1 && Buffer.pVariables[0].Class == SHADER_CODE_VARIABLE_CLASS_STRUCT;
    if (bWrapped)
        return {Buffer.pVariables[0].pMembers, Buffer.pVariables[0].NumMembers, Buffer.pVariables[0].Offset};
    return {Buffer.pVariables, Buffer.NumVariables, 0};
}

static const ShaderCodeBufferDesc* FindConstantBufferDesc(IShader* pShader, const char* Name)
{
    for (Uint32 i = 0; i < pShader->GetResourceCount(); ++i)
    {
        ShaderResourceDesc Resource;
        pShader->GetResourceDesc(i, Resource);
        if (Resource.Type == SHADER_RESOURCE_TYPE_CONSTANT_BUFFER && std::strcmp(Resource.Name, Name) == 0)
            return pShader->GetConstantBufferDesc(i);
    }
    return nullptr;
}

// The path tracer compiles with and without 16-bit types (RTXPTRayTracingPass.cpp), so both layouts are checked.
static void TestLayout(IRenderDevice* pDevice, IShaderSourceInputStreamFactory* pSources, bool b16BitTypes)
{
    const std::string Variant = b16BitTypes ? "16-bit types" : "32-bit types";

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.Name                    = "RTXPT frame constants layout probe";
    ShaderCI.Desc.ShaderType              = SHADER_TYPE_COMPUTE;
    ShaderCI.SourceLanguage               = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler               = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags                 = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.HLSLVersion                  = s_ShaderModel;
    ShaderCI.EntryPoint                   = "main";
    ShaderCI.Source                       = s_ProbeSource;
    ShaderCI.pShaderSourceStreamFactory   = pSources;
    ShaderCI.LoadConstantBufferReflection = true;
    if (b16BitTypes)
        ShaderCI.CompileFlags |= SHADER_COMPILE_FLAG_ENABLE_16BIT_TYPES;

    RefCntAutoPtr<IShader> pShader;
    pDevice->CreateShader(ShaderCI, &pShader);
    Require(!CompilerFellBack, Variant + ": the probe compiles with DXC, not a fallback compiler (is the DX compiler DLL loadable?)");
    Require(pShader != nullptr, Variant + ": the probe shader compiles");

    const ShaderCodeBufferDesc* pBuffer = FindConstantBufferDesc(pShader, s_ConstantBufferName);
    Require(pBuffer != nullptr, Variant + ": the probe shader reflects g_Const");
    const std::string Reflected = "\nReflected g_Const:\n" + GetShaderCodeBufferDescString(*pBuffer, 4);

    // The members first, so that a failure names the first member that moved.
    const ReflectedMembers Members = GetSampleConstantsMembers(*pBuffer);
    Require(Members.Count == std::size(s_Members),
            Variant + ": the shader's SampleConstants has " + std::to_string(Members.Count) + " members, the host's " +
                std::to_string(std::size(s_Members)) + Reflected);
    for (Uint32 i = 0; i < Members.Count; ++i)
    {
        const ShaderCodeVariableDesc& Member   = Members.pMembers[i];
        const ExpectedMember&         Expected = s_Members[i];
        const Uint32                  Offset   = Members.BaseOffset + Member.Offset;
        Require(std::strcmp(Member.Name, Expected.Name) == 0,
                Variant + ": member " + std::to_string(i) + " is " + Member.Name + " in the shader and " + Expected.Name +
                    " on the host" + Reflected);
        Require(Offset == Expected.Offset,
                Variant + ": " + Expected.Name + " is at " + std::to_string(Offset) + " in the shader and at " +
                    std::to_string(Expected.Offset) + " on the host" + Reflected);
    }

    Require(pBuffer->Size == sizeof(SampleConstants),
            Variant + ": the shader's SampleConstants is " + std::to_string(pBuffer->Size) + " bytes, the host's " +
                std::to_string(sizeof(SampleConstants)) + Reflected);

    // The types last: only a type change of the same size gets past the offsets and the size.
    for (Uint32 i = 0; i < Members.Count; ++i)
    {
        const ExpectedMember& Expected = s_Members[i];
        if (Expected.UintComponents != 0)
            Require(IsUintOfComponents(Members.pMembers[i], Expected.UintComponents),
                    Variant + ": " + Expected.Name + " is not a uint with " + std::to_string(Expected.UintComponents) +
                        " component(s) in the shader" + Reflected);
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 4 || argc == 5, "FrameConstantsLayoutTest <D3D12|Vk> <engine DLL> <RTXPT shader directory> [DX compiler DLL]");
    const std::string Backend = argv[1];
    Require(Backend == "D3D12" || Backend == "Vk", "the backend is D3D12 or Vk, not " + Backend);
    SetDebugMessageCallback(Message);

    std::string DLL = argv[2];
    SetDllDirectoryA(DLL.substr(0, DLL.find_last_of("/\\")).c_str());
    auto Lib = LoadLibraryA(argv[2]);
    Require(Lib != nullptr, "engine load");
    RefCntAutoPtr<IRenderDevice>  Device;
    RefCntAutoPtr<IDeviceContext> Context;
    IEngineFactory*               Factory = nullptr;
    if (Backend == "Vk")
    {
        auto Get = reinterpret_cast<IEngineFactoryVk* (*)()>(GetProcAddress(Lib, "GetEngineFactoryVk"));
        Require(Get != nullptr, "Vk factory");
        auto* F = Get();
        Factory = F;
        F->SetMessageCallback(Message);
        EngineVkCreateInfo CI;
        CI.pDxCompilerPath  = argc == 5 ? argv[4] : nullptr;
        CI.EnableValidation = true;
        F->CreateDeviceAndContextsVk(CI, &Device, &Context);
    }
    else
    {
        auto Get = reinterpret_cast<IEngineFactoryD3D12* (*)()>(GetProcAddress(Lib, "GetEngineFactoryD3D12"));
        Require(Get != nullptr, "D3D12 factory");
        auto* F = Get();
        Factory = F;
        F->SetMessageCallback(Message);
        Require(F->LoadD3D12(), "load D3D12");
        EngineD3D12CreateInfo CI;
        CI.pDxCompilerPath  = argc == 5 ? argv[4] : nullptr;
        CI.EnableValidation = true;
        F->CreateDeviceAndContextsD3D12(CI, &Device, &Context);
    }
    Require(Device && Context, "device creation");

    RefCntAutoPtr<IShaderSourceInputStreamFactory> Sources;
    Factory->CreateDefaultShaderSourceStreamFactory(argv[3], &Sources);
    Require(Sources != nullptr, "shader source factory");

    TestLayout(Device, Sources, false);
    TestLayout(Device, Sources, true);
    // Vulkan warns when the immediate context is released with commands that were never flushed.
    Context->Flush();
    Context->WaitForIdle();
    Require(Errors == 0, "errors were reported");
    std::cout << "PASS (" << Backend << "): the shader's SampleConstants matches the host's layout, with and without 16-bit types\n";
    return 0;
}
catch (const std::exception& E)
{
    std::cerr << "FAIL: " << E.what() << '\n';
    return 1;
}
