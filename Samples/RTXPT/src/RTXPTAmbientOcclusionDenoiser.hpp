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

#include "BasicMath.hpp"
#include "DeviceContext.h"
#include "PipelineState.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "ShaderResourceBinding.h"
#include "Texture.h"

#include "RTXPTNrdInstance.hpp"

#include <string>

namespace Diligent
{

struct IRenderStateCache;

// A frame of a view whose ambient occlusion RTXPTLocalShadowPass::TraceOcclusion traced, all textures of the size of the
// denoiser.
struct RTXPTOcclusionDenoiserAttribs
{
    // The surfaces of the frame: the view depth, 0 for a pixel without surface, and the normal, both as the rays took them.
    ITextureView* pDepthSRV  = nullptr;
    ITextureView* pNormalSRV = nullptr;
    // How far each surface moved since the last frame, without jitter (xy, in pixels, the last position minus this one), and
    // its view depth then (z), 0 for one without history.
    ITextureView* pMotionSRV = nullptr;
    // What the rays found (RTXPTAmbientOcclusionAttribs::pDistanceUAV).
    ITextureView* pDistanceSRV = nullptr;
    // Receives the same without noise, for the pixels with a surface alone.
    ITextureView* pOcclusionSRV = nullptr;
    ITextureView* pOcclusionUAV = nullptr;

    // The camera of the frame and of the last one, of row vectors and without jitter, with the jitter of both in pixels.
    float4x4 WorldToView;
    float4x4 ViewToClip;
    float4x4 PreviousWorldToView;
    float4x4 PreviousViewToClip;
    float2   Jitter;
    float2   PreviousJitter;

    // The length of the rays (m).
    float Radius = 0;
    // The view has no last frame, or another one than was denoised last.
    bool ResetHistory = false;
};

// Takes the noise out of the ambient occlusion of one ray for each surface of a view, with REBLUR_DIFFUSE_OCCLUSION of NRD.
// It belongs to one view, whose last frames it keeps. Its shaders compile in the background.
class RTXPTAmbientOcclusionDenoiser
{
public:
    ~RTXPTAmbientOcclusionDenoiser();

    // False with a failure reason without NRD (RTXPTIsNrdAvailable), or when a resource cannot be created. The shaders come
    // from the shader source in scope (RTXPTShaderSourceScope).
    bool Initialize(IRenderDevice* pDevice, IRenderStateCache* pStateCache, Uint32 Width, Uint32 Height);

    // Whether Denoise may be called. Called before every frame, it takes the shaders that have finished.
    bool UpdateReady();
    // Whether Denoise can never be called, because Initialize or a shader failed.
    bool HasFailed() const;
    // Whether shaders still compile, for which the destructor would wait.
    bool IsCompiling() const;

    // False with a failure reason when the frame could not be denoised: the next one has to reset the history.
    bool Denoise(IDeviceContext* pContext, const RTXPTOcclusionDenoiserAttribs& Attribs);

    const std::string& GetFailureReason() const { return m_FailureReason; }

private:
    bool Fail(const char* Reason);

#if RTXPT_HAS_NRD
    bool CreateInputPipeline(IRenderDevice* pDevice, IRenderStateCache* pStateCache);
    bool CreateInputTextures(IRenderDevice* pDevice);
    bool PrepareInputs(IDeviceContext* pContext, const RTXPTOcclusionDenoiserAttribs& Attribs);
    void PopulateCommonSettings(const RTXPTOcclusionDenoiserAttribs& Attribs, nrd::CommonSettings& Settings) const;

    static constexpr nrd::Identifier kIdentifier = 0;

    RTXPTNrdInstance m_Instance;

    // Writes the surfaces of a frame as NRD takes them.
    RefCntAutoPtr<IPipelineState>         m_InputPSO;
    RefCntAutoPtr<IShaderResourceBinding> m_InputSRB;
    RefCntAutoPtr<ITexture>               m_ViewZ;
    RefCntAutoPtr<ITexture>               m_NormalRoughness;
    RefCntAutoPtr<ITexture>               m_MotionVectors;

    Uint32 m_Width      = 0;
    Uint32 m_Height     = 0;
    Uint32 m_FrameIndex = 0;
#endif

    std::string m_FailureReason;
};

} // namespace Diligent
