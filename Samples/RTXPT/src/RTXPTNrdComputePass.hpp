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

#    include "DeviceContext.h"
#    include "PipelineState.h"
#    include "RefCntAutoPtr.hpp"
#    include "RenderDevice.h"
#    include "ShaderResourceBinding.h"

#    include <initializer_list>

namespace Diligent
{

struct IRenderStateCache;

// A compute pass that writes the surfaces of a view a host rasterized as NRD takes them, or what NRD returns as the host does,
// compiled in the background.
class RTXPTNrdComputePass
{
public:
    // The threads of a group of its shaders, in each direction.
    static constexpr Uint32 kGroupSize = 8;

    struct Resource
    {
        const char*    Name;
        IDeviceObject* pObject;
    };

    RTXPTNrdComputePass() = default;
    ~RTXPTNrdComputePass();
    RTXPTNrdComputePass(const RTXPTNrdComputePass&) = delete;
    RTXPTNrdComputePass& operator=(const RTXPTNrdComputePass&) = delete;

    // False when the pass cannot be created. The shader comes from the shader source in scope (RTXPTShaderSourceScope).
    bool Initialize(IRenderDevice* pDevice, IRenderStateCache* pStateCache, const char* Name, const char* FilePath);

    // Takes the shader if it has finished.
    void Update();
    bool IsReady() const { return m_SRB != nullptr; }
    bool HasFailed() const { return !m_PSO; }
    // Whether the shader still compiles, for which the destructor would wait.
    bool IsCompiling() const;

    // Runs the pass over Width x Height pixels. False when one of Resources is missing.
    bool Run(IDeviceContext* pContext, std::initializer_list<Resource> Resources, Uint32 Width, Uint32 Height);

private:
    RefCntAutoPtr<IPipelineState>         m_PSO;
    RefCntAutoPtr<IShaderResourceBinding> m_SRB;
};

} // namespace Diligent

#endif
