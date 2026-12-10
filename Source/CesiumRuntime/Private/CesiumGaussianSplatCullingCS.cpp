// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "CesiumGaussianSplatCullingCS.h"
#include "DataDrivenShaderPlatformInfo.h"

bool FCesiumGaussianSplatCullingCS::ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
{
  // Pico Vulkan ES3.1 与桌面使用相同的全精度计算，不依赖 WaveOps。
  return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) ||
      (IsVulkanPlatform(Parameters.Platform) && IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::ES3_1));
}

void FCesiumGaussianSplatCullingCS::ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
  FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
  OutEnvironment.FullPrecisionInPS = true;
}

IMPLEMENT_GLOBAL_SHADER(FCesiumGaussianSplatCullingCS, "/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatCulling.usf", "MainCS", SF_Compute);
#pragma endregion
