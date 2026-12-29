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

#if RTXPT_HAS_NRD

#    include "RTXPTNrdComputePass.hpp"

#    include "GraphicsTypesX.hpp"
#    include "RenderStateCache.h"
#    include "Shader.h"
#    include "ShaderMacroHelper.hpp"

#    include "RTXPTNrdConfig.hpp"
#    include "RTXPTRenderTargets.hpp"
#    include "RTXPTShaderSource.hpp"

#    include <string>

namespace Diligent
{

RTXPTNrdComputePass::~RTXPTNrdComputePass()
{
    // The state cache may be written once the denoiser is gone, which takes finished shaders.
    if (m_PSO && !m_SRB)
        m_PSO->GetStatus(true);
}

bool RTXPTNrdComputePass::Initialize(IRenderDevice* pDevice, IRenderStateCache* pStateCache, const char* Name, const char* FilePath)
{
    std::string SearchDirs = "shaders;shaders/PostProcessing";
    RTXPTAppendNrdShaderSearchDirs(SearchDirs);
    RefCntAutoPtr<IShaderSourceInputStreamFactory> Source;
    CreateRTXPTShaderSourceFactory(pDevice->GetEngineFactory(), SearchDirs.c_str(), &Source);
    if (!Source)
        return false;

    ShaderMacroHelper Macros;
    Macros.Add("NRD_NORMAL_ENCODING", kRTXPTNrdNormalEncoding);
    Macros.Add("NRD_ROUGHNESS_ENCODING", kRTXPTNrdRoughnessEncoding);

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.Name                       = Name;
    ShaderCI.Desc.ShaderType                 = SHADER_TYPE_COMPUTE;
    ShaderCI.Desc.UseCombinedTextureSamplers = false;
    ShaderCI.SourceLanguage                  = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler                  = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags                    = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR | SHADER_COMPILE_FLAG_ASYNCHRONOUS;
    ShaderCI.ShaderOptimizationLevel         = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.FilePath                        = FilePath;
    ShaderCI.EntryPoint                      = "main";
    ShaderCI.pShaderSourceStreamFactory      = Source;
    ShaderCI.Macros                          = Macros;

    RefCntAutoPtr<IShader> CS;
    pStateCache->CreateShader(ShaderCI, &CS);
    if (!CS)
        return false;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC;

    ComputePipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name           = Name;
    PSOCreateInfo.PSODesc.PipelineType   = PIPELINE_TYPE_COMPUTE;
    PSOCreateInfo.PSODesc.ResourceLayout = ResourceLayout;
    PSOCreateInfo.pCS                    = CS;
    PSOCreateInfo.Flags                  = PSO_CREATE_FLAG_ASYNCHRONOUS;
    pStateCache->CreateComputePipelineState(PSOCreateInfo, &m_PSO);

    return m_PSO != nullptr;
}

void RTXPTNrdComputePass::Update()
{
    if (!m_PSO || m_SRB)
        return;

    const PIPELINE_STATE_STATUS Status = m_PSO->GetStatus();
    if (Status == PIPELINE_STATE_STATUS_COMPILING)
        return;

    if (Status == PIPELINE_STATE_STATUS_READY)
        m_PSO->CreateShaderResourceBinding(&m_SRB, true);
    if (!m_SRB)
        m_PSO.Release();
}

bool RTXPTNrdComputePass::IsCompiling() const
{
    return m_PSO && !m_SRB && m_PSO->GetStatus() == PIPELINE_STATE_STATUS_COMPILING;
}

bool RTXPTNrdComputePass::Run(IDeviceContext* pContext, std::initializer_list<Resource> Resources, Uint32 Width, Uint32 Height)
{
    if (!m_SRB)
        return false;

    for (const Resource& Binding : Resources)
    {
        IShaderResourceVariable* pVariable = m_SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Binding.Name);
        if (pVariable == nullptr || Binding.pObject == nullptr)
            return false;
        pVariable->Set(Binding.pObject);
    }

    pContext->SetPipelineState(m_PSO);
    pContext->CommitShaderResources(m_SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    pContext->DispatchCompute(DispatchComputeAttribs{(Width + kGroupSize - 1) / kGroupSize, (Height + kGroupSize - 1) / kGroupSize, 1});
    return true;
}

} // namespace Diligent

#endif
