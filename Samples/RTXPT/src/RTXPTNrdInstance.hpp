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

#pragma once

#if RTXPT_HAS_NRD

#    include "Buffer.h"
#    include "DeviceContext.h"
#    include "EngineFactory.h"
#    include "PipelineState.h"
#    include "RefCntAutoPtr.hpp"
#    include "RenderDevice.h"
#    include "Sampler.h"
#    include "Shader.h"
#    include "ShaderResourceBinding.h"
#    include "Texture.h"

#    include "NRD.h"

#    include <array>
#    include <string>
#    include <utility>
#    include <vector>

namespace Diligent
{

struct IRenderStateCache;

// The textures NRD reads and writes that its caller owns, by their type. A view NRD does not ask for may be missing.
class RTXPTNrdResources
{
public:
    void          Set(nrd::ResourceType Type, ITextureView* pSRV, ITextureView* pUAV);
    ITextureView* Get(nrd::ResourceType Type, nrd::DescriptorType DescriptorType) const;

private:
    struct Views
    {
        ITextureView* pSRV = nullptr;
        ITextureView* pUAV = nullptr;
    };
    std::array<Views, static_cast<std::size_t>(nrd::ResourceType::MAX_NUM)> m_Views;
};

struct RTXPTNrdInstanceCreateInfo
{
    IEngineFactory*          pEngineFactory = nullptr;
    IRenderStateCache*       pStateCache    = nullptr;
    const nrd::DenoiserDesc* pDenoisers     = nullptr;
    Uint32                   DenoiserCount  = 0;
    Uint32                   Width          = 0;
    Uint32                   Height         = 0;
    // Compiles only the pipelines of a frame with these settings, all of them by default. The denoisers then keep the
    // settings that choose their passes at NRD's defaults, and the first frame restarts the history with
    // CLEAR_AND_RESTART.
    const nrd::CommonSettings* pUsedSettings = nullptr;
    // Compiles in the background: Update tells when the instance is ready.
    bool Asynchronous = false;
};

// An nrd::Instance with the pipelines, samplers, constants and pool textures it asks for, which runs its dispatches.
// The settings are its caller's to set.
class RTXPTNrdInstance
{
public:
    RTXPTNrdInstance() = default;
    ~RTXPTNrdInstance();
    RTXPTNrdInstance(const RTXPTNrdInstance&) = delete;
    RTXPTNrdInstance& operator=(const RTXPTNrdInstance&) = delete;

    void Reset();

    // False with a failure reason when the instance or one of its resources cannot be created.
    bool Initialize(IRenderDevice* pDevice, const RTXPTNrdInstanceCreateInfo& CreateInfo);

    // Takes the pipelines whose compilation has finished.
    void Update(bool WaitForCompletion = false);

    // Runs the dispatches of a frame of the denoisers of pIdentifiers, whose settings were set. DispatchNum receives how
    // many ran, also when one fails.
    bool Execute(IDeviceContext* pContext, const nrd::Identifier* pIdentifiers, Uint32 IdentifierCount, const RTXPTNrdResources& Resources, Uint32& DispatchNum);

    nrd::Instance& Get() const { return *m_Instance; }
    bool           IsReady() const { return m_State == State::Ready; }
    bool           HasFailed() const { return m_State == State::Failed; }
    // Whether pipelines still compile, for which Reset and the destructor would wait. A failed instance may have some too.
    bool               IsCompiling() const;
    Uint64             GetPoolTextureBytes() const { return m_PoolTextureBytes; }
    const std::string& GetFailureReason() const { return m_FailureReason; }

private:
    enum class State
    {
        Empty,
        Compiling,
        Ready,
        Failed,
    };

    // A pipeline without PSO is not used, one without SRB is not finished.
    struct PipelineState
    {
        RefCntAutoPtr<IShader>                      Shader;
        RefCntAutoPtr<IPipelineState>               PSO;
        RefCntAutoPtr<IShaderResourceBinding>       SRB;
        std::vector<std::string>                    ConstantBufferNames;
        std::vector<std::pair<Uint32, std::string>> SamplerNames;
        std::vector<std::pair<Uint32, std::string>> TextureSRVNames;
        std::vector<std::pair<Uint32, std::string>> TextureUAVNames;
    };

    bool Fail(const char* Reason);
    bool CreateConstantBuffer(IRenderDevice* pDevice);
    bool CreateSamplers(IRenderDevice* pDevice);
    bool FindUsedPipelines(const RTXPTNrdInstanceCreateInfo& CreateInfo, std::vector<bool>& Used);
    bool CreatePipelines(const RTXPTNrdInstanceCreateInfo& CreateInfo);
    bool ReflectPipeline(PipelineState& Pipeline);
    bool CreatePoolTextures(IRenderDevice* pDevice, Uint32 Width, Uint32 Height);
    bool BindDispatchResources(const nrd::DispatchDesc& DispatchDesc, const nrd::PipelineDesc& PipelineDesc, PipelineState& Pipeline, const RTXPTNrdResources& Resources);

    nrd::Instance*                       m_Instance = nullptr;
    RefCntAutoPtr<IBuffer>               m_ConstantBuffer;
    std::vector<PipelineState>           m_Pipelines;
    std::vector<RefCntAutoPtr<ISampler>> m_Samplers;
    std::vector<RefCntAutoPtr<ITexture>> m_PermanentTextures;
    std::vector<RefCntAutoPtr<ITexture>> m_TransientTextures;
    Uint64                               m_PoolTextureBytes = 0;
    State                                m_State            = State::Empty;
    std::string                          m_FailureReason;
};

} // namespace Diligent

#endif
