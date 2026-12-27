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

#include "DeviceContext.h"
#include "EngineFactory.h"
#include "RenderDevice.h"

#include "RTXPTFrameConstants.hpp"
#include "RTXPTNrdConfig.hpp"
#include "RTXPTNrdInstance.hpp"
#include "RTXPTRenderTargets.hpp"

#include <string>

namespace Diligent
{

struct IRenderStateCache;

struct RTXPTNrdFrameAttribs
{
    const RTXPTRenderTargets*    pRenderTargets   = nullptr;
    const SampleConstants*       pFrameConstants  = nullptr;
    const RTXPTRealtimeSettings* pRealtime        = nullptr;
    Uint32                       PlaneIndex       = 0;
    Uint32                       FrameIndex       = 0;
    float                        TimeDeltaSeconds = -1.0f;
    bool                         ResetHistory     = false;
    bool                         EnableValidation = false;
    // Binds the plane's current assessment in previous-frame coordinates to NRD's confidence inputs.
    bool HistoryConfidence = false;
    // Runs SIGMA on the sun shadow of the plane (SunPenumbra to SunShadow) before the radiance denoiser; requires an
    // integration created with SunShadow. SunDirection points from the surfaces to the sun.
    bool   SunShadow    = false;
    float3 SunDirection = float3{0, 0, 0};
};

struct RTXPTNrdIntegrationCreateInfo
{
    IEngineFactory*    pEngineFactory   = nullptr;
    IRenderStateCache* pStateCache      = nullptr;
    RTXPTNrdMethod     Method           = RTXPTNrdMethod::REBLUR;
    Uint32             Width            = 0;
    Uint32             Height           = 0;
    bool               ComputeSupported = false;
    // Adds SIGMA_SHADOW to the instance, sharing its pools and common settings with the radiance denoiser.
    bool SunShadow = false;
};

struct RTXPTNrdIntegrationStats
{
    bool           Ready                 = false;
    bool           LastDispatchExecuted  = false;
    bool           SunShadow             = false;
    bool           LastSunShadowExecuted = false;
    Uint32         DispatchCount         = 0;
    Uint32         SunShadowDenoises     = 0;
    Uint32         LastPlaneIndex        = 0;
    Uint32         LastDispatches        = 0;
    Uint32         Width                 = 0;
    Uint32         Height                = 0;
    Uint64         PoolTextureBytes      = 0;
    RTXPTNrdMethod Method                = RTXPTNrdMethod::REBLUR;
    std::string    LastFailureReason;
};

class RTXPTNrdIntegration
{
public:
    ~RTXPTNrdIntegration();

    void Reset();

    bool Initialize(IRenderDevice* pDevice, const RTXPTNrdIntegrationCreateInfo& CreateInfo);

    bool Dispatch(IDeviceContext* pContext, const RTXPTNrdFrameAttribs& Attribs);

    bool                            IsReady() const { return m_Stats.Ready; }
    RTXPTNrdMethod                  GetMethod() const { return m_Stats.Method; }
    bool                            HasSunShadow() const { return m_Stats.SunShadow; }
    Uint32                          GetWidth() const { return m_Stats.Width; }
    Uint32                          GetHeight() const { return m_Stats.Height; }
    const char*                     GetLastFailureReason() const { return m_Stats.LastFailureReason.c_str(); }
    const RTXPTNrdIntegrationStats& GetStats() const { return m_Stats; }

private:
    bool Fail(const char* Reason);

#if RTXPT_HAS_NRD
    void GetResources(const RTXPTNrdFrameAttribs& Attribs, RTXPTNrdResources& Resources) const;
    void PopulateCommonSettings(nrd::CommonSettings& Settings, const RTXPTNrdFrameAttribs& Attribs) const;

    // The radiance denoiser and the optional SIGMA of the instance.
    static constexpr nrd::Identifier kRadianceIdentifier  = 0;
    static constexpr nrd::Identifier kSunShadowIdentifier = 1;

    RTXPTNrdInstance m_Instance;
#endif

    RTXPTNrdIntegrationStats m_Stats;
};

} // namespace Diligent
