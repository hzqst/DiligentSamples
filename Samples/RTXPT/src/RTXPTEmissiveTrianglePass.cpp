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

#include "RTXPTEmissiveTrianglePass.hpp"
#include "RTXPTShaderSource.hpp"
#include "RTXPTPipelineStateCache.hpp"

#include "DebugUtilities.hpp"
#include "GraphicsTypesX.hpp"
#include "MapHelper.hpp"
#include "RenderStateCache.h"
#include "ShaderMacroHelper.hpp"
#include "AsyncPrefix.hpp"

#include <algorithm>
#include <utility>

namespace Diligent
{

namespace
{

struct EmissiveTriangleBuildConstants
{
    Uint32 SubInstanceCount = 0;
    Uint32 Padding[3]       = {};
};
static_assert(sizeof(EmissiveTriangleBuildConstants) == 16, "EmissiveTriangleBuildConstants must match EmissiveTriangleBuild.hlsl");

} // namespace

void RTXPTEmissiveTrianglePass::Reset()
{
    m_PSO.Release();
    m_SRB.Release();
    m_IndexBufferView.Release();
    m_IndexBuffer.Release();
    m_Constants.Release();
    m_Bound = {};
    m_BoundTextures.clear();
    m_BoundSamplers.clear();
    m_IndexValueType       = VT_UNDEFINED;
    m_MaterialTextureCount = 0;
    m_MaterialSamplerCount = 0;
    m_Stats                = {};
}

bool RTXPTEmissiveTrianglePass::Initialize(IRenderDevice* pDevice, const RTXPTEmissiveTrianglePassCreateInfo& CreateInfo)
{
    Reset();

    if (!CreateInfo.ComputeSupported)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires compute shader support");
        return false;
    }

    if (CreateInfo.MaterialTextureCount == 0 || CreateInfo.MaterialSamplerCount == 0)
    {
        LOG_ERROR_MESSAGE("RTXPT emissive triangle pass requires non-empty material texture and sampler tables");
        return false;
    }

    if (pDevice == nullptr || CreateInfo.pEngineFactory == nullptr)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires a device and an engine factory");
        return false;
    }

    if (CreateInfo.IndexValueType != VT_UINT16 && CreateInfo.IndexValueType != VT_UINT32)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires VT_UINT16 or VT_UINT32 indices");
        return false;
    }
    m_IndexValueType       = CreateInfo.IndexValueType;
    m_MaterialTextureCount = CreateInfo.MaterialTextureCount;
    m_MaterialSamplerCount = CreateInfo.MaterialSamplerCount;

    RefCntAutoPtr<IShaderSourceInputStreamFactory> pShaderSourceFactory;
    CreateRTXPTShaderSourceFactory(CreateInfo.pEngineFactory, "shaders;shaders\\PathTracer", &pShaderSourceFactory);

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.ShaderType            = SHADER_TYPE_COMPUTE;
    ShaderCI.Desc.Name                  = "RTXPT emissive triangle build";
    ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags               = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.ShaderOptimizationLevel    = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.FilePath                   = "PathTracer/EmissiveTriangleBuild.hlsl";
    ShaderCI.EntryPoint                 = "main";
    ShaderCI.pShaderSourceStreamFactory = pShaderSourceFactory;

    ShaderMacroHelper Macros;
    Macros.Add("MATERIAL_TEXTURE_COUNT", static_cast<int>(CreateInfo.MaterialTextureCount));
    Macros.Add("MATERIAL_SAMPLER_COUNT", static_cast<int>(CreateInfo.MaterialSamplerCount));
    ShaderCI.Macros = Macros;

    RefCntAutoPtr<IShader> pCS;
    CreateInfo.pStateCache->CreateShader(ShaderCI, &pCS);
    VERIFY(pCS, "Failed to create RTXPT emissive triangle build shader");
    if (!pCS)
        return false;

    ComputePipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name                 = "RTXPT emissive triangle build PSO";
    PSOCreateInfo.PSODesc.PipelineType         = PIPELINE_TYPE_COMPUTE;
    PSOCreateInfo.PSODesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    PSOCreateInfo.pCS                          = pCS;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    // Scene resources are mutable: Bind creates a new resource binding when they change. None of their buffers is
    // USAGE_DYNAMIC, so they need no dynamic offsets.
    // Cached PSOs are shared; each SRB binds the constants of its pass instance.
    ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, "g_EmissiveTriangleBuildConstants", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE);
    for (const char* Name : {"t_PTMaterialData", "t_SubInstanceData", "t_SubInstanceTransforms", "t_VertexBuffer", "t_SkinnedVertexBuffer", "u_EmissiveTriangles"})
        ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, Name, SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE, SHADER_VARIABLE_FLAG_NO_DYNAMIC_BUFFERS);
    // Bind the same per-use samplers as closest hit, including the base color sampler for coverage.
    ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, "t_BindlessTextures", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE);
    ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, "s_MaterialSamplers", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE);
    PSOCreateInfo.PSODesc.ResourceLayout = ResourceLayout;

    PSOCreateInfo.pPSOCache = SelectRTXPTPipelineStateCache(pDevice, PSOCreateInfo, CreateInfo.pPSOCache);
    CreateInfo.pStateCache->CreateComputePipelineState(PSOCreateInfo, &m_PSO);
    VERIFY(m_PSO, "Failed to create RTXPT emissive triangle build PSO");
    if (!m_PSO)
        return false;

    BufferDesc ConstantsDesc;
    ConstantsDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    ConstantsDesc.Name                 = "RTXPT emissive triangle build constants";
    ConstantsDesc.Size                 = sizeof(EmissiveTriangleBuildConstants);
    ConstantsDesc.BindFlags            = BIND_UNIFORM_BUFFER;
    ConstantsDesc.Usage                = USAGE_DYNAMIC;
    ConstantsDesc.CPUAccessFlags       = CPU_ACCESS_WRITE;
    pDevice->CreateBuffer(ConstantsDesc, nullptr, &m_Constants);
    VERIFY(m_Constants, "Failed to create RTXPT emissive triangle build constants");
    if (!m_Constants)
        return false;

    m_Stats.Ready = true;
    return true;
}

bool RTXPTEmissiveTrianglePass::Bind(const RTXPTEmissiveTriangleBindings& Bindings)
{
    if (!IsReady())
        return false;
    if (Bindings.pMaterialBuffer == nullptr || Bindings.pSubInstanceBuffer == nullptr || Bindings.pSubInstanceTransformBuffer == nullptr ||
        Bindings.pVertexBuffer == nullptr || Bindings.pSkinnedVertexBuffer == nullptr || Bindings.pIndexBuffer == nullptr ||
        Bindings.pEmissiveTriangleBuffer == nullptr)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires all scene buffers");
        return false;
    }
    const Uint32 TextureCount = Bindings.MaterialTextureCount;
    if (Bindings.pMaterialTextures == nullptr || TextureCount != m_MaterialTextureCount)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires the material textures it was compiled for");
        return false;
    }

    const Uint32 SamplerCount = Bindings.MaterialSamplerCount;
    if (Bindings.pMaterialSamplers == nullptr || SamplerCount != m_MaterialSamplerCount)
    {
        DEV_ERROR("RTXPT emissive triangle pass requires the material samplers it was compiled for");
        return false;
    }
    // Compare resource identities without structure padding. The table sizes equal the compiled ones.
    const bool BuffersEqual = Bindings.pMaterialBuffer == m_Bound.pMaterialBuffer &&
        Bindings.pSubInstanceBuffer == m_Bound.pSubInstanceBuffer &&
        Bindings.pSubInstanceTransformBuffer == m_Bound.pSubInstanceTransformBuffer &&
        Bindings.pVertexBuffer == m_Bound.pVertexBuffer &&
        Bindings.pSkinnedVertexBuffer == m_Bound.pSkinnedVertexBuffer &&
        Bindings.pIndexBuffer == m_Bound.pIndexBuffer &&
        Bindings.pEmissiveTriangleBuffer == m_Bound.pEmissiveTriangleBuffer;
    const bool TexturesEqual = std::equal(m_BoundTextures.begin(), m_BoundTextures.end(),
                                          Bindings.pMaterialTextures, Bindings.pMaterialTextures + TextureCount);
    const bool SamplersEqual = std::equal(m_BoundSamplers.begin(), m_BoundSamplers.end(),
                                          Bindings.pMaterialSamplers, Bindings.pMaterialSamplers + SamplerCount);
    if (m_SRB && BuffersEqual && TexturesEqual && SamplersEqual)
        return true;

    if (m_IndexBuffer != Bindings.pIndexBuffer)
    {
        m_IndexBufferView.Release();
        m_IndexBuffer = Bindings.pIndexBuffer;
        BufferViewDesc IndexViewDesc;
        IndexViewDesc.Name                 = "RTXPT emissive triangle index buffer SRV";
        IndexViewDesc.ViewType             = BUFFER_VIEW_SHADER_RESOURCE;
        IndexViewDesc.Format.ValueType     = m_IndexValueType;
        IndexViewDesc.Format.NumComponents = 1;
        IndexViewDesc.Format.IsNormalized  = false;
        Bindings.pIndexBuffer->CreateView(IndexViewDesc, &m_IndexBufferView);
        if (!m_IndexBufferView)
        {
            m_IndexBuffer.Release();
            DEV_ERROR("Failed to create RTXPT emissive triangle index buffer view");
            return false;
        }
    }

    m_SRB.Release();
    RefCntAutoPtr<IShaderResourceBinding> pSRB;
    m_PSO->CreateShaderResourceBinding(&pSRB, true);
    if (!pSRB)
    {
        DEV_ERROR("Failed to create RTXPT emissive triangle build SRB");
        return false;
    }

    const std::pair<const char*, IDeviceObject*> Resources[] = {
        {"g_EmissiveTriangleBuildConstants", m_Constants},
        {"t_PTMaterialData", Bindings.pMaterialBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE)},
        {"t_SubInstanceData", Bindings.pSubInstanceBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE)},
        {"t_SubInstanceTransforms", Bindings.pSubInstanceTransformBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE)},
        {"t_VertexBuffer", Bindings.pVertexBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE)},
        {"t_SkinnedVertexBuffer", Bindings.pSkinnedVertexBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE)},
        {"t_IndexBuffer", m_IndexBufferView},
        {"u_EmissiveTriangles", Bindings.pEmissiveTriangleBuffer->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS)},
    };
    for (const auto& Resource : Resources)
    {
        IShaderResourceVariable* pVar = pSRB->GetVariableByName(SHADER_TYPE_COMPUTE, Resource.first);
        if (pVar == nullptr || Resource.second == nullptr)
        {
            UNEXPECTED("RTXPT emissive triangle pass resource is missing: ", Resource.first);
            return false;
        }
        pVar->Set(Resource.second);
    }

    IShaderResourceVariable* pTexVar     = pSRB->GetVariableByName(SHADER_TYPE_COMPUTE, "t_BindlessTextures");
    IShaderResourceVariable* pSamplerVar = pSRB->GetVariableByName(SHADER_TYPE_COMPUTE, "s_MaterialSamplers");
    if (pTexVar == nullptr || pSamplerVar == nullptr)
    {
        UNEXPECTED("RTXPT emissive triangle pass material texture or sampler array binding is missing");
        return false;
    }
    pTexVar->SetArray(Bindings.pMaterialTextures, 0, Bindings.MaterialTextureCount);
    pSamplerVar->SetArray(Bindings.pMaterialSamplers, 0, SamplerCount);

    m_SRB                     = std::move(pSRB);
    m_Bound                   = Bindings;
    m_Bound.pMaterialTextures = nullptr;
    m_Bound.pMaterialSamplers = nullptr;
    m_BoundTextures.assign(Bindings.pMaterialTextures, Bindings.pMaterialTextures + TextureCount);
    m_BoundSamplers.assign(Bindings.pMaterialSamplers, Bindings.pMaterialSamplers + SamplerCount);
    return true;
}

bool RTXPTEmissiveTrianglePass::Dispatch(IDeviceContext* pContext, Uint32 SubInstanceCount)
{
    m_Stats.LastDispatchExecuted = false;

    if (!IsReady() || !m_SRB || pContext == nullptr || SubInstanceCount == 0)
        return false;

    MapHelper<EmissiveTriangleBuildConstants> MappedConstants{pContext, m_Constants, MAP_WRITE, MAP_FLAG_DISCARD};
    if (MappedConstants == nullptr)
    {
        DEV_ERROR("Failed to map RTXPT emissive triangle build constants");
        return false;
    }
    MappedConstants->SubInstanceCount = SubInstanceCount;

    pContext->SetPipelineState(m_PSO);
    pContext->CommitShaderResources(m_SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    DispatchComputeAttribs DispatchAttribs;
    DispatchAttribs.ThreadGroupCountX = (SubInstanceCount + 63u) / 64u;
    DispatchAttribs.ThreadGroupCountY = 1;
    DispatchAttribs.ThreadGroupCountZ = 1;
    pContext->DispatchCompute(DispatchAttribs);

    m_Stats.LastDispatchExecuted = true;
    ++m_Stats.DispatchCount;
    return true;
}

} // namespace Diligent
