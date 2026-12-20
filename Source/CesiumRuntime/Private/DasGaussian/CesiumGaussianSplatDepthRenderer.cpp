// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "DasGaussian/CesiumGaussianSplatDepthRenderer.h"
#include "CesiumGaussianSplatDepthBatch.h"
#include "FDasGaussianSplatSortAndNumCulling.h"
#include "CommonRenderResources.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "PipelineStateCache.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneProxy.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "ShaderParameterStruct.h"
#include "StereoRendering.h"

class FCesiumGaussianSplatDepthVS : public FGlobalShader
{
  DECLARE_GLOBAL_SHADER(FCesiumGaussianSplatDepthVS);
  SHADER_USE_PARAMETER_STRUCT(FCesiumGaussianSplatDepthVS, FGlobalShader);

  BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
    SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
    SHADER_PARAMETER(FMatrix44f, SystemLocalToWorld)
    SHADER_PARAMETER(FVector2f, InvTargetSize)
    SHADER_PARAMETER(uint32, SplatCount)
    SHADER_PARAMETER_SRV(Buffer<uint>, TileIndices)
    SHADER_PARAMETER_SRV(Buffer<float4>, TileTransforms)
    SHADER_PARAMETER_SRV(Buffer<float4>, Positions)
    SHADER_PARAMETER_SRV(Buffer<float4>, Colors)
    SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SelectedIndices)
    SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, ProjectedSprites)
  END_SHADER_PARAMETER_STRUCT()

  static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
  static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};

class FCesiumGaussianSplatDepthPS : public FGlobalShader
{
  DECLARE_GLOBAL_SHADER(FCesiumGaussianSplatDepthPS);
  SHADER_USE_PARAMETER_STRUCT(FCesiumGaussianSplatDepthPS, FGlobalShader);

  BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
    SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
    SHADER_PARAMETER(float, AlphaThreshold)
  END_SHADER_PARAMETER_STRUCT()

  static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
  static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};

bool FCesiumGaussianSplatDepthVS::ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
{
  // 桌面 SM5 与支持 GPU Niagara 的 Android Vulkan ES3.1 使用同一全精度实现。
  return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) ||
      (IsVulkanPlatform(Parameters.Platform) && IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::ES3_1));
}

void FCesiumGaussianSplatDepthVS::ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
  FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
  OutEnvironment.FullPrecisionInPS = true;
}

bool FCesiumGaussianSplatDepthPS::ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
{
  return FCesiumGaussianSplatDepthVS::ShouldCompilePermutation(Parameters);
}

void FCesiumGaussianSplatDepthPS::ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
  FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
  OutEnvironment.FullPrecisionInPS = true;
}

IMPLEMENT_GLOBAL_SHADER(FCesiumGaussianSplatDepthVS, "/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatDepth.usf", "MainVS", SF_Vertex);
IMPLEMENT_GLOBAL_SHADER(FCesiumGaussianSplatDepthPS, "/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatDepth.usf", "MainPS", SF_Pixel);

BEGIN_SHADER_PARAMETER_STRUCT(FCesiumGaussianSplatDepthPassParameters, )
  SHADER_PARAMETER_STRUCT_INCLUDE(FCesiumGaussianSplatDepthVS::FParameters, VS)
  SHADER_PARAMETER_STRUCT_INCLUDE(FCesiumGaussianSplatDepthPS::FParameters, PS)
  RDG_BUFFER_ACCESS(DrawIndirectArgs, ERHIAccess::IndirectArgs)
  RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

void FCesiumGaussianSplatDepthRenderer::AddPass(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef DepthTarget, float AlphaThreshold)
{
  check(IsInRenderingThread());
  // 单视图与主眼共用拾取深度，副眼不重复提交。
  if (!DepthTarget || !View.Family || !View.ViewUniformBuffer.IsValid() || !View.IsPerspectiveProjection() ||
      !IStereoRendering::IsAPrimaryView(View) || DepthTarget->Desc.NumSamples != 1 ||
      DepthTarget->Desc.Dimension != ETextureDimension::Texture2D ||
      DepthTarget->Desc.ArraySize != 1 || !EnumHasAnyFlags(DepthTarget->Desc.Flags, TexCreate_DepthStencilTargetable) ||
      !View.Family->EngineShowFlags.Particles || !View.Family->EngineShowFlags.Niagara ||
      (View.GetFeatureLevel() < ERHIFeatureLevel::SM5 && !IsVulkanPlatform(View.GetShaderPlatform())))
  {
    return;
  }
  const auto pBatch = FCesiumGaussianSplatDepthBatch::GetPresented_RenderThread(View.Family->Scene);
  if (!pBatch)
  {
    return;
  }
  const auto pSelection = pBatch->mpSelection;
  if (!pSelection->mpSelectedIndices.IsValid() || !pSelection->mpProjectedSprites.IsValid() ||
      !pSelection->mpDrawIndirectArgs.IsValid() || pSelection->mpViewFamily != View.Family)
  {
    return;
  }
  // 使用当前场景代理的可见性，覆盖组件禁绘、Actor 隐藏和 Owner 可见性。
  const FPrimitiveSceneInfo* pPrimitive = View.Family->Scene->GetPrimitiveSceneInfo(pBatch->msPrimitiveId);
  if (!pPrimitive || !pPrimitive->Proxy || !pPrimitive->Proxy->ShouldRenderInMainPass() ||
      !pPrimitive->Proxy->GetViewRelevance(&View).bDrawRelevance)
  {
    return;
  }
  if (View.HiddenPrimitives.Contains(pBatch->msPrimitiveId) ||
      (View.ShowOnlyPrimitives.IsSet() && !View.ShowOnlyPrimitives->Contains(pBatch->msPrimitiveId)) ||
      !View.ViewFrustum.IntersectBox(pBatch->msBounds.GetCenter(), pBatch->msBounds.GetExtent()))
  {
    return;
  }

  const FIntPoint sExtent = DepthTarget->Desc.Extent;
  TShaderMapRef<FCesiumGaussianSplatDepthVS> sVertexShader(GetGlobalShaderMap(View.GetFeatureLevel()));
  TShaderMapRef<FCesiumGaussianSplatDepthPS> sPixelShader(GetGlobalShaderMap(View.GetFeatureLevel()));
  auto* pParameters = GraphBuilder.AllocParameters<FCesiumGaussianSplatDepthPassParameters>();
  pParameters->VS.View = View.ViewUniformBuffer;
  pParameters->VS.SystemLocalToWorld = pSelection->mLocalToWorld;
  pParameters->VS.InvTargetSize = FVector2f(1.0f / sExtent.X, 1.0f / sExtent.Y);
  pParameters->VS.SplatCount = pBatch->mnSplatCount;
  pParameters->VS.TileIndices = pBatch->maViews[0];
  pParameters->VS.TileTransforms = pBatch->maViews[1];
  pParameters->VS.Positions = pBatch->maViews[2];
  pParameters->VS.Colors = pBatch->maViews[5];
  // 注册同一颜色帧的预算输出，RDG 跟踪筛选写入与深度读取依赖。
  FRDGBufferRef pSelectedIndices = GraphBuilder.RegisterExternalBuffer(pSelection->mpSelectedIndices);
  FRDGBufferRef pProjectedSprites = GraphBuilder.RegisterExternalBuffer(pSelection->mpProjectedSprites);
  pParameters->VS.SelectedIndices = GraphBuilder.CreateSRV(pSelectedIndices, PF_R32_UINT);
  pParameters->VS.ProjectedSprites = GraphBuilder.CreateSRV(pProjectedSprites, PF_A32B32G32R32F);
  pParameters->DrawIndirectArgs = GraphBuilder.RegisterExternalBuffer(pSelection->mpDrawIndirectArgs);
  pParameters->PS.View = View.ViewUniformBuffer;
  pParameters->PS.AlphaThreshold = FMath::IsFinite(AlphaThreshold) ? FMath::Clamp(AlphaThreshold, 0.0001f, 1.0f) : 0.1f;
  pParameters->RenderTargets.DepthStencil = FDepthStencilBinding(DepthTarget, ERenderTargetLoadAction::ELoad,
      ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);
  ClearUnusedGraphResources(sVertexShader, &pParameters->VS);
  ClearUnusedGraphResources(sPixelShader, &pParameters->PS);
  GraphBuilder.AddPass(RDG_EVENT_NAME("CesiumGaussianSplatPickingDepth"), pParameters, ERDGPassFlags::Raster,
      [pParameters, pBatch, sVertexShader, sPixelShader, sExtent](FRHICommandList& RHICmdList)
      {
        FGraphicsPipelineStateInitializer sPSO;
        RHICmdList.ApplyCachedRenderTargets(sPSO);
        sPSO.BlendState = TStaticBlendState<CW_NONE>::GetRHI();
        sPSO.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
        sPSO.DepthStencilState = TStaticDepthStencilState<true, CF_DepthNearOrEqual>::GetRHI();
        sPSO.PrimitiveType = PT_TriangleList;
        sPSO.BoundShaderState.VertexDeclarationRHI = GEmptyVertexDeclaration.VertexDeclarationRHI;
        sPSO.BoundShaderState.VertexShaderRHI = sVertexShader.GetVertexShader();
        sPSO.BoundShaderState.PixelShaderRHI = sPixelShader.GetPixelShader();
        SetGraphicsPipelineState(RHICmdList, sPSO, 0);
        SetShaderParameters(RHICmdList, sVertexShader, sVertexShader.GetVertexShader(), pParameters->VS);
        SetShaderParameters(RHICmdList, sPixelShader, sPixelShader.GetPixelShader(), pParameters->PS);
        RHICmdList.SetViewport(0, 0, 0.0f, sExtent.X, sExtent.Y, 1.0f);
        RHICmdList.DrawPrimitiveIndirect(pParameters->DrawIndirectArgs->GetIndirectRHICallBuffer(), 0);
      });
}
#pragma endregion
