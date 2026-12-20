// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "GlobalShader.h"
#include "SceneView.h"
#include "ShaderParameterStruct.h"

// 三个阶段共用参数布局，阶段间的数据依赖由 RDG 跟踪。
class FCesiumGaussianSplatCullingCS : public FGlobalShader
{
  DECLARE_GLOBAL_SHADER(FCesiumGaussianSplatCullingCS);
  SHADER_USE_PARAMETER_STRUCT(FCesiumGaussianSplatCullingCS, FGlobalShader);

public:
  class FStage : SHADER_PERMUTATION_INT("CESIUM_CULL_STAGE", 3);
  using FPermutationDomain = TShaderPermutationDomain<FStage>;

  BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
    SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
    SHADER_PARAMETER(FMatrix44f, SystemLocalToWorld)
    SHADER_PARAMETER(uint32, SplatCount)
    SHADER_PARAMETER(uint32, EyeIndex)
    SHADER_PARAMETER(uint32, MaxSelectedCount)
    SHADER_PARAMETER_SRV(Buffer<uint>, StableOrder)
    SHADER_PARAMETER_SRV(Buffer<uint>, TileIndices)
    SHADER_PARAMETER_SRV(Buffer<float4>, TileTransforms)
    SHADER_PARAMETER_SRV(Buffer<float4>, Positions)
    SHADER_PARAMETER_SRV(Buffer<float4>, Scales)
    SHADER_PARAMETER_SRV(Buffer<float4>, Orientations)
    SHADER_PARAMETER_SRV(Buffer<float4>, Colors)
    SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SortedKeys)
    SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SortedValues)
    SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SelectionCount)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutKeys)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutValues)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutSelectedMask)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutProjectedSprites)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutSelectedIndices)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutSelectionCount)
    SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutDrawIndirectArgs)
  END_SHADER_PARAMETER_STRUCT()

  static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
  static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};
#pragma endregion
