/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 *  In no event and under no legal theory, whether in tort (including negligence),
 *  contract, or otherwise, unless required by applicable law (such as deliberate
 *  and grossly negligent acts) or agreed to in writing, shall any Contributor be
 *  liable for any damages, including any direct, indirect, special, incidental,
 *  or consequential damages of any character arising as a result of this License or
 *  out of the use or inability to use the software (including but not limited to damages
 *  for loss of goodwill, work stoppage, computer failure or malfunction, or any and
 *  all other commercial damages or losses), even if such Contributor has been advised
 *  of the possibility of such damages.
 */

#include "RTXPTNrdInstance.hpp"

#if RTXPT_HAS_NRD

#    include "DebugUtilities.hpp"
#    include "GraphicsAccessories.hpp"
#    include "GraphicsTypesX.hpp"
#    include "MapHelper.hpp"
#    include "RenderStateCache.h"
#    include "Shader.h"
#    include "ShaderMacroHelper.hpp"

#    include "RTXPTNrdConfig.hpp"
#    include "RTXPTRenderTargets.hpp"
#    include "RTXPTShaderSource.hpp"
#    if RTXPT_HAS_D3D_SHADER_REFLECTION
#        include "ShaderD3D.h"
#    endif

#    include <algorithm>
#    include <array>
#    include <cstddef>
#    include <cstring>
#    include <sstream>

namespace Diligent
{

namespace
{

struct ParsedShaderIdentifier
{
    std::string                                      FilePath;
    std::vector<std::pair<std::string, std::string>> Macros;
};

ParsedShaderIdentifier ParseShaderIdentifier(const char* ShaderIdentifier)
{
    ParsedShaderIdentifier Parsed;
    if (ShaderIdentifier == nullptr)
        return Parsed;

    std::istringstream Stream{ShaderIdentifier};
    std::string        Token;
    if (!std::getline(Stream, Parsed.FilePath, '|'))
        return Parsed;

    while (std::getline(Stream, Token, '|'))
    {
        const std::string::size_type EqualPos = Token.find('=');
        if (EqualPos == std::string::npos || EqualPos == 0)
            continue;

        Parsed.Macros.emplace_back(Token.substr(0, EqualPos), Token.substr(EqualPos + 1));
    }

    return Parsed;
}

void AddNrdRequiredMacros(ShaderMacroHelper& Macros, const nrd::InstanceDesc& InstanceDesc)
{
    Macros.Add("NRD_INTERNAL", 1);
    Macros.Add("NRD_COMPILER_DXC", 1);
    Macros.Add("NRD_NORMAL_ENCODING", kRTXPTNrdNormalEncoding);
    Macros.Add("NRD_ROUGHNESS_ENCODING", kRTXPTNrdRoughnessEncoding);
    Macros.Add("NRD_CONSTANT_BUFFER_REGISTER_INDEX", static_cast<int>(InstanceDesc.constantBufferRegisterIndex));
    Macros.Add("NRD_SAMPLERS_BASE_REGISTER_INDEX", static_cast<int>(InstanceDesc.samplersBaseRegisterIndex));
    Macros.Add("NRD_RESOURCES_BASE_REGISTER_INDEX", static_cast<int>(InstanceDesc.resourcesBaseRegisterIndex));
    Macros.Add("NRD_CONSTANT_BUFFER_AND_SAMPLERS_SPACE_INDEX", static_cast<int>(InstanceDesc.constantBufferAndSamplersSpaceIndex));
    Macros.Add("NRD_RESOURCES_SPACE_INDEX", static_cast<int>(InstanceDesc.resourcesSpaceIndex));
}

void SortReflectedResources(std::vector<std::pair<Uint32, std::string>>& Resources)
{
    std::sort(Resources.begin(), Resources.end(),
              [](const auto& Lhs, const auto& Rhs) {
                  if (Lhs.first != Rhs.first)
                      return Lhs.first < Rhs.first;
                  return Lhs.second < Rhs.second;
              });
}

TEXTURE_FORMAT ToDiligentFormat(nrd::Format Format)
{
    static constexpr std::array<TEXTURE_FORMAT, static_cast<std::size_t>(nrd::Format::MAX_NUM)> FormatMap =
        {
            TEX_FORMAT_R8_UNORM,
            TEX_FORMAT_R8_SNORM,
            TEX_FORMAT_R8_UINT,
            TEX_FORMAT_R8_SINT,
            TEX_FORMAT_RG8_UNORM,
            TEX_FORMAT_RG8_SNORM,
            TEX_FORMAT_RG8_UINT,
            TEX_FORMAT_RG8_SINT,
            TEX_FORMAT_RGBA8_UNORM,
            TEX_FORMAT_RGBA8_SNORM,
            TEX_FORMAT_RGBA8_UINT,
            TEX_FORMAT_RGBA8_SINT,
            TEX_FORMAT_RGBA8_UNORM_SRGB,
            TEX_FORMAT_R16_UNORM,
            TEX_FORMAT_R16_SNORM,
            TEX_FORMAT_R16_UINT,
            TEX_FORMAT_R16_SINT,
            TEX_FORMAT_R16_FLOAT,
            TEX_FORMAT_RG16_UNORM,
            TEX_FORMAT_RG16_SNORM,
            TEX_FORMAT_RG16_UINT,
            TEX_FORMAT_RG16_SINT,
            TEX_FORMAT_RG16_FLOAT,
            TEX_FORMAT_RGBA16_UNORM,
            TEX_FORMAT_RGBA16_SNORM,
            TEX_FORMAT_RGBA16_UINT,
            TEX_FORMAT_RGBA16_SINT,
            TEX_FORMAT_RGBA16_FLOAT,
            TEX_FORMAT_R32_UINT,
            TEX_FORMAT_R32_SINT,
            TEX_FORMAT_R32_FLOAT,
            TEX_FORMAT_RG32_UINT,
            TEX_FORMAT_RG32_SINT,
            TEX_FORMAT_RG32_FLOAT,
            TEX_FORMAT_RGB32_UINT,
            TEX_FORMAT_RGB32_SINT,
            TEX_FORMAT_RGB32_FLOAT,
            TEX_FORMAT_RGBA32_UINT,
            TEX_FORMAT_RGBA32_SINT,
            TEX_FORMAT_RGBA32_FLOAT,
            TEX_FORMAT_RGB10A2_UNORM,
            TEX_FORMAT_RGB10A2_UINT,
            TEX_FORMAT_R11G11B10_FLOAT,
            TEX_FORMAT_RGB9E5_SHAREDEXP,
        };

    const auto Index = static_cast<std::size_t>(Format);
    return Index < FormatMap.size() ? FormatMap[Index] : TEX_FORMAT_UNKNOWN;
}

Uint32 DivideUp(Uint32 Value, Uint32 Divisor)
{
    return Value / Divisor + (Value % Divisor != 0 ? 1u : 0u);
}

const char* GetNrdResourceTypeName(nrd::ResourceType Type)
{
    switch (Type)
    {
        case nrd::ResourceType::IN_MV:
            return "IN_MV";
        case nrd::ResourceType::IN_NORMAL_ROUGHNESS:
            return "IN_NORMAL_ROUGHNESS";
        case nrd::ResourceType::IN_VIEWZ:
            return "IN_VIEWZ";
        case nrd::ResourceType::IN_DISOCCLUSION_THRESHOLD_MIX:
            return "IN_DISOCCLUSION_THRESHOLD_MIX";
        case nrd::ResourceType::IN_DIFF_CONFIDENCE:
            return "IN_DIFF_CONFIDENCE";
        case nrd::ResourceType::IN_SPEC_CONFIDENCE:
            return "IN_SPEC_CONFIDENCE";
        case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
            return "IN_DIFF_RADIANCE_HITDIST";
        case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST:
            return "IN_SPEC_RADIANCE_HITDIST";
        case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
            return "OUT_DIFF_RADIANCE_HITDIST";
        case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST:
            return "OUT_SPEC_RADIANCE_HITDIST";
        case nrd::ResourceType::OUT_VALIDATION:
            return "OUT_VALIDATION";
        case nrd::ResourceType::IN_DIFF_HITDIST:
            return "IN_DIFF_HITDIST";
        case nrd::ResourceType::OUT_DIFF_HITDIST:
            return "OUT_DIFF_HITDIST";
        case nrd::ResourceType::IN_PENUMBRA:
            return "IN_PENUMBRA";
        case nrd::ResourceType::OUT_SHADOW_TRANSLUCENCY:
            return "OUT_SHADOW_TRANSLUCENCY";
        case nrd::ResourceType::TRANSIENT_POOL:
            return "TRANSIENT_POOL";
        case nrd::ResourceType::PERMANENT_POOL:
            return "PERMANENT_POOL";
        default:
            return "unsupported";
    }
}

TEXTURE_VIEW_TYPE GetDiligentViewType(nrd::DescriptorType DescriptorType)
{
    return DescriptorType == nrd::DescriptorType::TEXTURE ?
        TEXTURE_VIEW_SHADER_RESOURCE :
        TEXTURE_VIEW_UNORDERED_ACCESS;
}

} // namespace

void RTXPTNrdResources::Set(nrd::ResourceType Type, ITextureView* pSRV, ITextureView* pUAV)
{
    m_Views[static_cast<std::size_t>(Type)] = {pSRV, pUAV};
}

ITextureView* RTXPTNrdResources::Get(nrd::ResourceType Type, nrd::DescriptorType DescriptorType) const
{
    const Views& Resource = m_Views[static_cast<std::size_t>(Type)];
    return DescriptorType == nrd::DescriptorType::TEXTURE ? Resource.pSRV : Resource.pUAV;
}

RTXPTNrdInstance::~RTXPTNrdInstance()
{
    Reset();
}

bool RTXPTNrdInstance::Fail(const char* Reason)
{
    m_FailureReason = Reason != nullptr ? Reason : "NRD failed";
    return false;
}

void RTXPTNrdInstance::Reset()
{
    // The state cache may be written once the instance is gone, which takes finished shaders.
    for (const PipelineState& Pipeline : m_Pipelines)
    {
        if (Pipeline.PSO && !Pipeline.SRB)
            Pipeline.PSO->GetStatus(true);
    }

    if (m_Instance != nullptr)
    {
        nrd::DestroyInstance(*m_Instance);
        m_Instance = nullptr;
    }

    m_ConstantBuffer.Release();
    m_Pipelines.clear();
    m_Samplers.clear();
    m_PermanentTextures.clear();
    m_TransientTextures.clear();
    m_PoolTextureBytes = 0;
    m_State            = State::Empty;
    m_FailureReason.clear();
}

bool RTXPTNrdInstance::IsCompiling() const
{
    return std::any_of(m_Pipelines.begin(), m_Pipelines.end(), [](const PipelineState& Pipeline) {
        return Pipeline.PSO && !Pipeline.SRB && Pipeline.PSO->GetStatus() == PIPELINE_STATE_STATUS_COMPILING;
    });
}

bool RTXPTNrdInstance::Initialize(IRenderDevice* pDevice, const RTXPTNrdInstanceCreateInfo& CreateInfo)
{
    Reset();

    if (pDevice == nullptr || CreateInfo.pEngineFactory == nullptr || CreateInfo.pStateCache == nullptr)
        return Fail("NRD requires a device, an engine factory and a state cache");

    nrd::InstanceCreationDesc Desc = {};
    Desc.denoisers                 = CreateInfo.pDenoisers;
    Desc.denoisersNum              = CreateInfo.DenoiserCount;

    const nrd::Result Result = nrd::CreateInstance(Desc, m_Instance);
    if (Result != nrd::Result::SUCCESS || m_Instance == nullptr)
        return Fail("Failed to create NRD instance");

    const bool Created =
        CreateConstantBuffer(pDevice) &&
        CreateSamplers(pDevice) &&
        CreatePipelines(CreateInfo) &&
        CreatePoolTextures(pDevice, CreateInfo.Width, CreateInfo.Height);
    if (!Created)
    {
        std::string Reason = std::move(m_FailureReason);
        Reset();
        m_FailureReason = std::move(Reason);
        return false;
    }

    m_State = State::Compiling;
    Update(!CreateInfo.Asynchronous);
    return m_State != State::Failed;
}

bool RTXPTNrdInstance::CreateConstantBuffer(IRenderDevice* pDevice)
{
    const nrd::InstanceDesc* pInstanceDesc = nrd::GetInstanceDesc(*m_Instance);
    if (pInstanceDesc == nullptr)
        return Fail("Failed to query NRD instance description");

    BufferDesc Desc;
    Desc.Name           = "RTXPT NRD constants";
    Desc.Size           = pInstanceDesc->constantBufferMaxDataSize;
    Desc.BindFlags      = BIND_UNIFORM_BUFFER;
    Desc.Usage          = USAGE_DYNAMIC;
    Desc.CPUAccessFlags = CPU_ACCESS_WRITE;

    pDevice->CreateBuffer(Desc, nullptr, &m_ConstantBuffer);
    return m_ConstantBuffer ? true : Fail("Failed to create NRD constant buffer");
}

bool RTXPTNrdInstance::CreateSamplers(IRenderDevice* pDevice)
{
    const nrd::InstanceDesc* pInstanceDesc = nrd::GetInstanceDesc(*m_Instance);
    if (pInstanceDesc == nullptr)
        return Fail("Failed to query NRD instance description");

    m_Samplers.resize(pInstanceDesc->samplersNum);
    for (Uint32 SamplerIndex = 0; SamplerIndex < pInstanceDesc->samplersNum; ++SamplerIndex)
    {
        const nrd::Sampler NrdSampler = pInstanceDesc->samplers[SamplerIndex];
        if (NrdSampler != nrd::Sampler::NEAREST_CLAMP && NrdSampler != nrd::Sampler::LINEAR_CLAMP)
            return Fail("Unsupported NRD sampler");

        const bool  Linear = NrdSampler == nrd::Sampler::LINEAR_CLAMP;
        SamplerDesc Desc;
        Desc.Name      = Linear ? "RTXPT NRD linear clamp sampler" : "RTXPT NRD nearest clamp sampler";
        Desc.MinFilter = Linear ? FILTER_TYPE_LINEAR : FILTER_TYPE_POINT;
        Desc.MagFilter = Desc.MinFilter;
        Desc.MipFilter = Desc.MinFilter;
        Desc.AddressU  = TEXTURE_ADDRESS_CLAMP;
        Desc.AddressV  = TEXTURE_ADDRESS_CLAMP;
        Desc.AddressW  = TEXTURE_ADDRESS_CLAMP;

        pDevice->CreateSampler(Desc, &m_Samplers[SamplerIndex]);
        if (!m_Samplers[SamplerIndex])
            return Fail("Failed to create NRD sampler");
    }

    return true;
}

bool RTXPTNrdInstance::FindUsedPipelines(const RTXPTNrdInstanceCreateInfo& CreateInfo, std::vector<bool>& Used)
{
    Used.assign(nrd::GetInstanceDesc(*m_Instance)->pipelinesNum, CreateInfo.pUsedSettings == nullptr);
    if (CreateInfo.pUsedSettings == nullptr)
        return true;

    std::vector<nrd::Identifier> Identifiers;
    for (Uint32 Index = 0; Index < CreateInfo.DenoiserCount; ++Index)
        Identifiers.push_back(CreateInfo.pDenoisers[Index].identifier);

    // NRD clears its textures in the first frame it is asked for, so the pipelines of a restart are among them.
    const nrd::DispatchDesc* pDispatches = nullptr;
    Uint32                   Count       = 0;
    if (nrd::SetCommonSettings(*m_Instance, *CreateInfo.pUsedSettings) != nrd::Result::SUCCESS ||
        nrd::GetComputeDispatches(*m_Instance, Identifiers.data(), CreateInfo.DenoiserCount, pDispatches, Count) != nrd::Result::SUCCESS)
    {
        return Fail("Failed to get the NRD dispatches of a frame");
    }

    for (Uint32 Index = 0; Index < Count; ++Index)
        Used[pDispatches[Index].pipelineIndex] = true;

    return true;
}

bool RTXPTNrdInstance::CreatePipelines(const RTXPTNrdInstanceCreateInfo& CreateInfo)
{
    const nrd::InstanceDesc* pInstanceDesc = nrd::GetInstanceDesc(*m_Instance);

    std::vector<bool> Used;
    if (!FindUsedPipelines(CreateInfo, Used))
        return false;

    std::string SearchDirs;
    RTXPTAppendNrdShaderSearchDirs(SearchDirs);
    RefCntAutoPtr<IShaderSourceInputStreamFactory> pShaderSourceFactory;
    CreateRTXPTShaderSourceFactory(CreateInfo.pEngineFactory, SearchDirs.c_str(), &pShaderSourceFactory);
    if (!pShaderSourceFactory)
        return Fail("Failed to create NRD shader source factory");

    m_Pipelines.resize(pInstanceDesc->pipelinesNum);
    for (Uint32 PipelineIndex = 0; PipelineIndex < pInstanceDesc->pipelinesNum; ++PipelineIndex)
    {
        if (!Used[PipelineIndex])
            continue;

        const nrd::PipelineDesc& NrdPipeline = pInstanceDesc->pipelines[PipelineIndex];
        ParsedShaderIdentifier   ShaderInfo  = ParseShaderIdentifier(NrdPipeline.shaderIdentifier);
        if (ShaderInfo.FilePath.empty())
            return Fail("NRD pipeline shader identifier is empty");

        ShaderMacroHelper Macros;
        AddNrdRequiredMacros(Macros, *pInstanceDesc);
        for (const auto& Macro : ShaderInfo.Macros)
            Macros.Update(Macro.first.c_str(), Macro.second.c_str());

        ShaderCreateInfo ShaderCI;
        ShaderCI.Desc.ShaderType            = SHADER_TYPE_COMPUTE;
        ShaderCI.Desc.Name                  = ShaderInfo.FilePath.c_str();
        ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
        ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
        ShaderCI.CompileFlags               = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
        ShaderCI.ShaderOptimizationLevel    = SHADER_OPTIMIZATION_LEVEL_3;
        ShaderCI.FilePath                   = ShaderInfo.FilePath.c_str();
        ShaderCI.EntryPoint                 = pInstanceDesc->shaderEntryPoint != nullptr && pInstanceDesc->shaderEntryPoint[0] != '\0' ? pInstanceDesc->shaderEntryPoint : "NRD_CS_MAIN";
        ShaderCI.Macros                     = Macros;
        ShaderCI.pShaderSourceStreamFactory = pShaderSourceFactory;
        if (CreateInfo.Asynchronous)
            ShaderCI.CompileFlags |= SHADER_COMPILE_FLAG_ASYNCHRONOUS;

        PipelineState& Pipeline = m_Pipelines[PipelineIndex];
        CreateInfo.pStateCache->CreateShader(ShaderCI, &Pipeline.Shader);
        if (!Pipeline.Shader)
            return Fail("Failed to create NRD compute shader");

        ComputePipelineStateCreateInfo PSOCreateInfo;
        PSOCreateInfo.PSODesc.Name         = ShaderInfo.FilePath.c_str();
        PSOCreateInfo.PSODesc.PipelineType = PIPELINE_TYPE_COMPUTE;
        PSOCreateInfo.pCS                  = Pipeline.Shader;
        if (CreateInfo.Asynchronous)
            PSOCreateInfo.Flags |= PSO_CREATE_FLAG_ASYNCHRONOUS;

        PipelineResourceLayoutDescX ResourceLayout;
        ResourceLayout.DefaultVariableType   = SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC;
        PSOCreateInfo.PSODesc.ResourceLayout = ResourceLayout;

        CreateInfo.pStateCache->CreateComputePipelineState(PSOCreateInfo, &Pipeline.PSO);
        if (!Pipeline.PSO)
            return Fail("Failed to create NRD compute PSO");
    }

    return true;
}

bool RTXPTNrdInstance::ReflectPipeline(PipelineState& Pipeline)
{
    IShader* const pCS = Pipeline.Shader;
#    if RTXPT_HAS_D3D_SHADER_REFLECTION
    RefCntAutoPtr<IShaderD3D> pShaderD3D{pCS, IID_ShaderD3D};
#    endif
    for (Uint32 ResourceIndex = 0; ResourceIndex < pCS->GetResourceCount(); ++ResourceIndex)
    {
        ShaderResourceDesc ResourceDesc;
        pCS->GetResourceDesc(ResourceIndex, ResourceDesc);
        if (ResourceDesc.Name == nullptr || ResourceDesc.Name[0] == '\0')
            return Fail("NRD shader reflected an unnamed resource");

        Uint32 SortKey = ResourceIndex;
#    if RTXPT_HAS_D3D_SHADER_REFLECTION
        if (pShaderD3D)
        {
            HLSLShaderResourceDesc HLSLDesc;
            pShaderD3D->GetHLSLResource(ResourceIndex, HLSLDesc);
            SortKey = HLSLDesc.ShaderRegister;
        }
#    endif

        switch (ResourceDesc.Type)
        {
            case SHADER_RESOURCE_TYPE_CONSTANT_BUFFER:
                Pipeline.ConstantBufferNames.emplace_back(ResourceDesc.Name);
                break;
            case SHADER_RESOURCE_TYPE_SAMPLER:
                Pipeline.SamplerNames.emplace_back(SortKey, ResourceDesc.Name);
                break;
            case SHADER_RESOURCE_TYPE_TEXTURE_SRV:
                Pipeline.TextureSRVNames.emplace_back(SortKey, ResourceDesc.Name);
                break;
            case SHADER_RESOURCE_TYPE_TEXTURE_UAV:
                Pipeline.TextureUAVNames.emplace_back(SortKey, ResourceDesc.Name);
                break;
            default:
                break;
        }
    }
    SortReflectedResources(Pipeline.SamplerNames);
    SortReflectedResources(Pipeline.TextureSRVNames);
    SortReflectedResources(Pipeline.TextureUAVNames);

    Pipeline.Shader.Release();
    Pipeline.PSO->CreateShaderResourceBinding(&Pipeline.SRB, true);
    return Pipeline.SRB ? true : Fail("Failed to create NRD shader resource binding");
}

void RTXPTNrdInstance::Update(bool WaitForCompletion)
{
    if (m_State != State::Compiling)
        return;

    bool Finished = true;
    for (PipelineState& Pipeline : m_Pipelines)
    {
        if (!Pipeline.PSO || Pipeline.SRB)
            continue;

        const PIPELINE_STATE_STATUS Status = Pipeline.PSO->GetStatus(WaitForCompletion);
        if (Status == PIPELINE_STATE_STATUS_COMPILING)
        {
            Finished = false;
            continue;
        }

        const bool Created = Status == PIPELINE_STATE_STATUS_READY ? ReflectPipeline(Pipeline) : Fail("Failed to compile an NRD pipeline");
        if (!Created)
        {
            m_State = State::Failed;
            return;
        }
    }

    if (Finished)
        m_State = State::Ready;
}

bool RTXPTNrdInstance::CreatePoolTextures(IRenderDevice* pDevice, Uint32 Width, Uint32 Height)
{
    const nrd::InstanceDesc* pInstanceDesc = nrd::GetInstanceDesc(*m_Instance);
    if (pInstanceDesc == nullptr)
        return Fail("Failed to query NRD instance description");

    // NRD reads pool texels it has not written yet, even in a CLEAR_AND_RESTART frame: see RTXPTCreateZeroedTexture2D.
    std::vector<Uint8> Zeros;

    auto CreatePoolTexture = [&](const nrd::TextureDesc& NrdDesc, const char* PoolName, Uint32 Index, RefCntAutoPtr<ITexture>& Texture) {
        const TEXTURE_FORMAT Format = ToDiligentFormat(NrdDesc.format);
        if (Format == TEX_FORMAT_UNKNOWN)
            return Fail("Unsupported NRD pool texture format");

        std::ostringstream Name;
        Name << "RTXPT NRD " << PoolName << " texture " << Index;
        const std::string TextureName = Name.str();

        const Uint32 DownsampleFactor = std::max(static_cast<Uint32>(NrdDesc.downsampleFactor), 1u);
        TextureDesc  Desc;
        Desc.Name      = TextureName.c_str();
        Desc.Type      = RESOURCE_DIM_TEX_2D;
        Desc.Width     = std::max(DivideUp(Width, DownsampleFactor), 1u);
        Desc.Height    = std::max(DivideUp(Height, DownsampleFactor), 1u);
        Desc.Format    = Format;
        Desc.BindFlags = BIND_SHADER_RESOURCE | BIND_UNORDERED_ACCESS;

        RTXPTCreateZeroedTexture2D(pDevice, Desc, Zeros, &Texture);
        if (!Texture)
            return Fail("Failed to create NRD pool texture");
        m_PoolTextureBytes += Uint64{Desc.Width} * Desc.Height * GetTextureFormatAttribs(Format).GetElementSize();

        if (Texture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE) == nullptr ||
            Texture->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS) == nullptr)
        {
            Texture.Release();
            return Fail("Failed to create NRD pool texture views");
        }

        return true;
    };

    m_PermanentTextures.resize(pInstanceDesc->permanentPoolSize);
    for (Uint32 Index = 0; Index < pInstanceDesc->permanentPoolSize; ++Index)
    {
        if (!CreatePoolTexture(pInstanceDesc->permanentPool[Index], "permanent", Index, m_PermanentTextures[Index]))
            return false;
    }

    m_TransientTextures.resize(pInstanceDesc->transientPoolSize);
    for (Uint32 Index = 0; Index < pInstanceDesc->transientPoolSize; ++Index)
    {
        if (!CreatePoolTexture(pInstanceDesc->transientPool[Index], "transient", Index, m_TransientTextures[Index]))
            return false;
    }

    return true;
}

bool RTXPTNrdInstance::BindDispatchResources(const nrd::DispatchDesc& DispatchDesc, const nrd::PipelineDesc& PipelineDesc, PipelineState& Pipeline, const RTXPTNrdResources& Resources)
{
    if (!Pipeline.SRB)
        return Fail("NRD dispatch pipeline SRB is not initialized");
    if (DispatchDesc.resourcesNum != 0 && DispatchDesc.resources == nullptr)
        return Fail("NRD dispatch resource list is null");
    if (PipelineDesc.resourceRangesNum != 0 && PipelineDesc.resourceRanges == nullptr)
        return Fail("NRD dispatch resource range list is null");

    auto ResolveExternalView = [&](nrd::ResourceType Type, nrd::DescriptorType DescriptorType, ITextureView*& pView) {
        pView = Resources.Get(Type, DescriptorType);
        if (pView != nullptr)
            return true;

        std::ostringstream Message;
        Message << "Unavailable NRD " << GetNrdResourceTypeName(Type) << ' '
                << (DescriptorType == nrd::DescriptorType::TEXTURE ? "SRV" : "UAV");
        return Fail(Message.str().c_str());
    };

    auto ResolvePoolView = [&](const std::vector<RefCntAutoPtr<ITexture>>& Pool,
                               Uint32                                      Index,
                               nrd::DescriptorType                         DescriptorType,
                               const char*                                 PoolName,
                               ITextureView*&                              pView) {
        if (Index >= Pool.size())
        {
            std::ostringstream Message;
            Message << "NRD " << PoolName << " pool resource index is out of range";
            return Fail(Message.str().c_str());
        }

        ITexture* pTexture = Pool[Index];
        if (pTexture == nullptr)
        {
            std::ostringstream Message;
            Message << "NRD " << PoolName << " pool texture is not initialized";
            return Fail(Message.str().c_str());
        }

        pView = pTexture->GetDefaultView(GetDiligentViewType(DescriptorType));
        if (pView != nullptr)
            return true;

        std::ostringstream Message;
        Message << "Unavailable NRD " << PoolName << " pool "
                << (DescriptorType == nrd::DescriptorType::TEXTURE ? "SRV" : "UAV");
        return Fail(Message.str().c_str());
    };

    auto ResolveResourceView = [&](const nrd::ResourceDesc& Resource,
                                   nrd::DescriptorType      DescriptorType,
                                   ITextureView*&           pView) {
        switch (Resource.type)
        {
            case nrd::ResourceType::TRANSIENT_POOL:
                return ResolvePoolView(m_TransientTextures, Resource.indexInPool, DescriptorType, "transient", pView);
            case nrd::ResourceType::PERMANENT_POOL:
                return ResolvePoolView(m_PermanentTextures, Resource.indexInPool, DescriptorType, "permanent", pView);
            default:
                return ResolveExternalView(Resource.type, DescriptorType, pView);
        }
    };

    auto BindTexture = [&](const std::string& Name, ITextureView* pView) {
        IShaderResourceVariable* pVar = Pipeline.SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Name.c_str());
        if (pVar == nullptr)
        {
            std::ostringstream Message;
            Message << "Missing reflected NRD texture variable: " << Name;
            return Fail(Message.str().c_str());
        }
        if (pView == nullptr)
        {
            std::ostringstream Message;
            Message << "Unavailable view for reflected NRD texture variable: " << Name;
            return Fail(Message.str().c_str());
        }

        pVar->Set(pView);
        return true;
    };

    Uint32 ResourceIndex = 0;
    Uint32 SRVNameIndex  = 0;
    Uint32 UAVNameIndex  = 0;

    for (Uint32 RangeIndex = 0; RangeIndex < PipelineDesc.resourceRangesNum; ++RangeIndex)
    {
        const nrd::ResourceRangeDesc& Range = PipelineDesc.resourceRanges[RangeIndex];
        if (Range.descriptorType != nrd::DescriptorType::TEXTURE &&
            Range.descriptorType != nrd::DescriptorType::STORAGE_TEXTURE)
        {
            return Fail("Unsupported NRD dispatch descriptor type");
        }

        std::vector<std::pair<Uint32, std::string>>& Names =
            Range.descriptorType == nrd::DescriptorType::TEXTURE ? Pipeline.TextureSRVNames : Pipeline.TextureUAVNames;
        Uint32& NameIndex = Range.descriptorType == nrd::DescriptorType::TEXTURE ? SRVNameIndex : UAVNameIndex;

        for (Uint32 DescriptorIndex = 0; DescriptorIndex < Range.descriptorsNum; ++DescriptorIndex)
        {
            if (ResourceIndex >= DispatchDesc.resourcesNum)
                return Fail("NRD dispatch resource range exceeds resource list");
            if (NameIndex >= Names.size())
                return Fail("NRD reflected texture resource count does not match dispatch resources");

            const nrd::ResourceDesc& Resource = DispatchDesc.resources[ResourceIndex];
            ITextureView*            pView    = nullptr;
            if (!ResolveResourceView(Resource, Range.descriptorType, pView) ||
                !BindTexture(Names[NameIndex].second, pView))
            {
                return false;
            }

            ++ResourceIndex;
            ++NameIndex;
        }
    }

    if (ResourceIndex != DispatchDesc.resourcesNum)
        return Fail("NRD dispatch resource list has unbound entries");
    if (SRVNameIndex != Pipeline.TextureSRVNames.size() ||
        UAVNameIndex != Pipeline.TextureUAVNames.size())
    {
        return Fail("NRD reflected texture resources have no dispatch mapping");
    }

    return true;
}

bool RTXPTNrdInstance::Execute(IDeviceContext* pContext, const nrd::Identifier* pIdentifiers, Uint32 IdentifierCount, const RTXPTNrdResources& Resources, Uint32& DispatchNum)
{
    DispatchNum = 0;
    if (!IsReady())
        return Fail("NRD is not ready");

    const nrd::InstanceDesc* pInstanceDesc  = nrd::GetInstanceDesc(*m_Instance);
    const nrd::DispatchDesc* pDispatchDescs = nullptr;
    Uint32                   RequestedNum   = 0;
    const nrd::Result        Result         = nrd::GetComputeDispatches(*m_Instance, pIdentifiers, IdentifierCount, pDispatchDescs, RequestedNum);
    if (Result != nrd::Result::SUCCESS)
        return Fail("Failed to get NRD compute dispatches");
    if (RequestedNum != 0 && pDispatchDescs == nullptr)
        return Fail("NRD returned an empty dispatch list");

    auto BindDeviceObject = [&](PipelineState& Pipeline, const std::string& Name, IDeviceObject* pObject, const char* Kind) {
        IShaderResourceVariable* pVar = Pipeline.SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Name.c_str());
        if (pVar == nullptr)
        {
            std::ostringstream Message;
            Message << "Missing reflected NRD " << Kind << " variable: " << Name;
            return Fail(Message.str().c_str());
        }
        if (pObject == nullptr)
        {
            std::ostringstream Message;
            Message << "Unavailable NRD " << Kind << " resource: " << Name;
            return Fail(Message.str().c_str());
        }

        pVar->Set(pObject);
        return true;
    };

    for (Uint32 DispatchIndex = 0; DispatchIndex < RequestedNum; ++DispatchIndex)
    {
        const nrd::DispatchDesc& DispatchDesc = pDispatchDescs[DispatchIndex];
        if (DispatchDesc.pipelineIndex >= m_Pipelines.size() ||
            DispatchDesc.pipelineIndex >= pInstanceDesc->pipelinesNum)
        {
            return Fail("NRD dispatch pipeline index is out of range");
        }

        PipelineState&           Pipeline     = m_Pipelines[DispatchDesc.pipelineIndex];
        const nrd::PipelineDesc& PipelineDesc = pInstanceDesc->pipelines[DispatchDesc.pipelineIndex];
        if (!Pipeline.SRB)
            return Fail("NRD dispatch pipeline is not initialized");

        if (DispatchDesc.constantBufferDataSize != 0)
        {
            if (DispatchDesc.constantBufferData == nullptr)
                return Fail("NRD dispatch constant data is null");
            if (!m_ConstantBuffer)
                return Fail("NRD constant buffer is not initialized");
            if (DispatchDesc.constantBufferDataSize > pInstanceDesc->constantBufferMaxDataSize)
                return Fail("NRD dispatch constant data exceeds the constant buffer size");

            MapHelper<Uint8> MappedConstants{pContext, m_ConstantBuffer, MAP_WRITE, MAP_FLAG_DISCARD};
            if (static_cast<Uint8*>(MappedConstants) == nullptr)
                return Fail("Failed to map NRD constant buffer");
            std::memcpy(static_cast<Uint8*>(MappedConstants), DispatchDesc.constantBufferData, DispatchDesc.constantBufferDataSize);
        }

        for (const std::string& ConstantBufferName : Pipeline.ConstantBufferNames)
        {
            if (!BindDeviceObject(Pipeline, ConstantBufferName, m_ConstantBuffer, "constant buffer"))
                return false;
        }

        auto GetSamplerForReflectedName = [&](const std::string& Name, Uint32 FallbackIndex) -> ISampler* {
            nrd::Sampler DesiredSampler = nrd::Sampler::MAX_NUM;
            if (Name == "gNearestClamp")
                DesiredSampler = nrd::Sampler::NEAREST_CLAMP;
            else if (Name == "gLinearClamp")
                DesiredSampler = nrd::Sampler::LINEAR_CLAMP;

            if (DesiredSampler != nrd::Sampler::MAX_NUM)
            {
                for (Uint32 SamplerIndex = 0; SamplerIndex < pInstanceDesc->samplersNum && SamplerIndex < m_Samplers.size(); ++SamplerIndex)
                {
                    if (pInstanceDesc->samplers[SamplerIndex] == DesiredSampler)
                        return m_Samplers[SamplerIndex];
                }
            }

            return FallbackIndex < m_Samplers.size() ? m_Samplers[FallbackIndex].RawPtr() : nullptr;
        };

        for (Uint32 SamplerIndex = 0; SamplerIndex < Pipeline.SamplerNames.size(); ++SamplerIndex)
        {
            const std::string& SamplerName = Pipeline.SamplerNames[SamplerIndex].second;
            ISampler*          pSampler    = GetSamplerForReflectedName(SamplerName, SamplerIndex);
            if (pSampler == nullptr)
                return Fail("NRD reflected sampler count exceeds created sampler count");
            if (!BindDeviceObject(Pipeline, SamplerName, pSampler, "sampler"))
                return false;
        }

        if (!BindDispatchResources(DispatchDesc, PipelineDesc, Pipeline, Resources))
            return false;

        pContext->SetPipelineState(Pipeline.PSO);
        pContext->CommitShaderResources(Pipeline.SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        pContext->DispatchCompute(DispatchComputeAttribs{DispatchDesc.gridWidth, DispatchDesc.gridHeight, 1});
        ++DispatchNum;
    }

    return true;
}

} // namespace Diligent

#endif
