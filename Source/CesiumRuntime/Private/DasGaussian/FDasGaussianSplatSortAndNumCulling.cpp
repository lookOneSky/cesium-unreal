// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "FDasGaussianSplatSortAndNumCulling.h"
#include "CesiumGaussianSplatCullingCS.h"
#include "CesiumGaussianSplatDataInterface.h"
#include "CesiumRuntime.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GPUSort.h"
#include "HAL/IConsoleManager.h"
#include "NiagaraGPUSystemTick.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraGpuReadbackManager.h"
#include "NiagaraTypes.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIGlobals.h"

static TAutoConsoleVariable<int32> CVarGaussianSplatMaxDrawSplats(
    TEXT("Cesium.GaussianSplat.MaxDrawSplats"),
    45000, // 默认最多绘制45000个高斯点。
    TEXT("Maximum visible Gaussian splats shared by both eyes, with the closest splats selected first. Slot capacity is set when a batch is uploaded. <= 0 disables the budget for subsequent uploads."),
    ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGaussianSplatDebugSelection(
    TEXT("Cesium.GaussianSplat.DebugSelection"),
    0,
    TEXT("Asynchronously verify and log the selected count at most once per 60 render frames."),
    ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGaussianSplatCompactDistanceSort(
    TEXT("Cesium.GaussianSplat.CompactDistanceSort"),
    0,
    TEXT("Use four radix passes over the high 16 bits of squared distance for Gaussian selection. 0 uses all 32 bits; 1 uses approximate distance ordering."),
    ECVF_RenderThreadSafe);

// 引擎 radix 排序内部切换 SRV/UAV，返回时恢复为此 Pass 声明的状态。
BEGIN_SHADER_PARAMETER_STRUCT(FCesiumGaussianSplatSortPassParameters, )
  RDG_BUFFER_ACCESS(Keys0, ERHIAccess::UAVCompute)
  RDG_BUFFER_ACCESS(Keys1, ERHIAccess::UAVCompute)
  RDG_BUFFER_ACCESS(Values0, ERHIAccess::UAVCompute)
  RDG_BUFFER_ACCESS(Values1, ERHIAccess::UAVCompute)
END_SHADER_PARAMETER_STRUCT()

int32 FDasGaussianSplatSortAndNumCulling::GetSimulationSlotCount(int32 iSplatCount)
{
  const int32 iBudget = CVarGaussianSplatMaxDrawSplats.GetValueOnGameThread();
  return iBudget > 0 ? FMath::Clamp(iSplatCount, 0, iBudget) : FMath::Max(iSplatCount, 0);
}

TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe> FDasGaussianSplatSortAndNumCulling::BuildSelection(const FNiagaraDataInterfaceSetShaderParametersContext& Context, const FNiagaraDataInterfaceProxyCesiumGaussianSplats& Proxy, FRDGBufferSRVRef& OutSelectedMask, FRDGBufferSRVRef& OutProjectedSprites, FRDGBufferSRVRef& OutSelectedIndices, FRDGBufferSRVRef& OutSelectionCount)
{
  OutSelectedMask = nullptr;
  OutProjectedSprites = nullptr;
  OutSelectedIndices = nullptr;
  OutSelectionCount = nullptr;
  const auto& sDispatch = Context.GetComputeDispatchInterface();
  const EShaderPlatform ePlatform = sDispatch.GetShaderPlatform();
  const int32 iSplatCount = Proxy.TileIndicesBuffer.NumBytes / sizeof(uint32);
  const int32 iBudget = CVarGaussianSplatMaxDrawSplats.GetValueOnRenderThread();
  const auto* pOwner = reinterpret_cast<const FNiagaraOwnerParameters*>(Context.GetSystemTick().OwnerParamData);
  const auto* pSystem = reinterpret_cast<const FNiagaraSystemParameters*>(Context.GetSystemTick().SystemParamData);
  // 读取公开开关，避免调用 UE 5.3 未导出的 Niagara 工具函数。
  const IConsoleVariable* pGPUCulling = IConsoleManager::Get().FindConsoleVariable(TEXT("Niagara.GPUCulling"));
  const IConsoleVariable* pGPUSorting = IConsoleManager::Get().FindConsoleVariable(TEXT("FX.AllowGPUSorting"));
  const IConsoleVariable* pComputeShaders = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.NiagaraAllowComputeShaders"));
  const bool bSupportedPlatform = IsFeatureLevelSupported(ePlatform, ERHIFeatureLevel::SM5) ||
      (IsVulkanPlatform(ePlatform) && IsFeatureLevelSupported(ePlatform, ERHIFeatureLevel::ES3_1));
  // 缺少条件时保持隐藏，不能退回全量绘制而突破用户预算。
  if (iSplatCount <= 0 || Proxy.mnSimulationSlotCount <= 0 || !pOwner || !pSystem || !GRHISupportsDrawIndirect ||
      !bSupportedPlatform || !pGPUCulling || pGPUCulling->GetInt() == 0 ||
      !pGPUSorting || pGPUSorting->GetInt() == 0 || !pComputeShaders || pComputeShaders->GetInt() == 0 ||
      Proxy.StableOrderBuffer.NumBytes != uint32(iSplatCount) * sizeof(uint32) || !Proxy.StableOrderBuffer.SRV.IsValid() ||
      !Proxy.TileTransformsBuffer.SRV.IsValid() || !Proxy.PositionsBuffer.SRV.IsValid() ||
      !Proxy.ScalesBuffer.SRV.IsValid() || !Proxy.OrientationsBuffer.SRV.IsValid() || !Proxy.ColorsBuffer.SRV.IsValid())
  {
    return nullptr;
  }
  const uint32 nSplatCount = uint32(iSplatCount);
  // 在已分配的 Niagara 槽位内应用实时预算，增加容量需等到下一次批次上传。
  const int32 iSlotCount = FMath::Min(Proxy.mnSimulationSlotCount, iSplatCount);
  const uint32 nMaxSelectedCount = uint32(iBudget > 0 ? FMath::Min(iBudget, iSlotCount) : iSlotCount);
  // 引擎排序调试开关会故意只运行一轮，不能用于正式预算输出。
  const IConsoleVariable* pSortDebug = IConsoleManager::Get().FindConsoleVariable(TEXT("GPUSort.DebugSort"));
  const IConsoleVariable* pOffsetsDebug = IConsoleManager::Get().FindConsoleVariable(TEXT("GPUSort.DebugOffsets"));
  if (nMaxSelectedCount < nSplatCount &&
      ((pSortDebug && pSortDebug->GetInt() != 0) || (pOffsetsDebug && pOffsetsDebug->GetInt() != 0)))
  {
    return nullptr;
  }

  TArray<const FSceneView*, TInlineAllocator<2>> aViews;
  for (const FSceneView& sView : sDispatch.GetSimulationSceneViews())
  {
    if (!sView.ViewUniformBuffer.IsValid() || !sView.IsPerspectiveProjection() ||
        (!aViews.IsEmpty() && sView.Family != aViews[0]->Family))
    {
      continue;
    }
    aViews.AddUnique(&sView);
    const FSceneView* pOtherEye = sView.GetInstancedSceneView();
    if (pOtherEye && pOtherEye->ViewUniformBuffer.IsValid() && pOtherEye->IsPerspectiveProjection() && pOtherEye->Family == sView.Family)
    {
      aViews.AddUnique(pOtherEye);
    }
    if (aViews.Num() >= 2)
    {
      break;
    }
  }
  if (aViews.IsEmpty())
  {
    return nullptr;
  }

  FRDGBuilder& sGraphBuilder = Context.GetGraphBuilder();
  const auto pSelection = MakeShared<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe>();
  pSelection->mnSystemInstanceId = Context.GetSystemInstanceID();
  pSelection->mnEngineTickCount = pSystem->EngineTickCount;
  pSelection->mnSplatCount = nSplatCount;
  pSelection->mpViewFamily = aViews[0]->Family;
  pSelection->mLocalToWorld = pOwner->EngineLocalToWorld;

  FRDGBufferDesc sUIntDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), nSplatCount);
  sUIntDesc.Usage |= BUF_VertexBuffer;
  AllocatePooledBuffer(sUIntDesc, pSelection->mpSelectedMask, TEXT("CesiumSplatSelectedMask"));
  FRDGBufferDesc sIndexDesc = sUIntDesc;
  sIndexDesc.NumElements = nMaxSelectedCount;
  AllocatePooledBuffer(sIndexDesc, pSelection->mpSelectedIndices, TEXT("CesiumSplatSelectedIndices"));
  FRDGBufferDesc sSpriteDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), nSplatCount);
  sSpriteDesc.Usage |= BUF_VertexBuffer;
  AllocatePooledBuffer(sSpriteDesc, pSelection->mpProjectedSprites, TEXT("CesiumSplatProjectedSprites"));
  FRDGBufferDesc sArgsDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 4);
  sArgsDesc.Usage |= BUF_DrawIndirect | BUF_VertexBuffer | BUF_SourceCopy;
  AllocatePooledBuffer(sArgsDesc, pSelection->mpDrawIndirectArgs, TEXT("CesiumSplatDrawIndirectArgs"));
  FRDGBufferRef pMask = sGraphBuilder.RegisterExternalBuffer(pSelection->mpSelectedMask);
  FRDGBufferRef pSprites = sGraphBuilder.RegisterExternalBuffer(pSelection->mpProjectedSprites);
  FRDGBufferRef pIndices = sGraphBuilder.RegisterExternalBuffer(pSelection->mpSelectedIndices);
  FRDGBufferRef pDrawArgs = sGraphBuilder.RegisterExternalBuffer(pSelection->mpDrawIndirectArgs);
  FRDGBufferRef pCount = sGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), TEXT("CesiumSplatSelectionCount"));
  AddClearUAVPass(sGraphBuilder, sGraphBuilder.CreateUAV(pMask, PF_R32_UINT), 0);
  AddClearUAVPass(sGraphBuilder, sGraphBuilder.CreateUAV(pCount, PF_R32_UINT), 0);
  TRefCountPtr<FRDGPooledBuffer> aKeyBuffers[2];
  TRefCountPtr<FRDGPooledBuffer> aValueBuffers[2];
  AllocatePooledBuffer(sUIntDesc, aKeyBuffers[0], TEXT("CesiumSplatSortKeys0"));
  AllocatePooledBuffer(sUIntDesc, aValueBuffers[0], TEXT("CesiumSplatSortValues0"));
  FRDGBufferRef aKeys[] = {sGraphBuilder.RegisterExternalBuffer(aKeyBuffers[0]), nullptr};
  FRDGBufferRef aValues[] = {sGraphBuilder.RegisterExternalBuffer(aValueBuffers[0]), nullptr};
  if (nMaxSelectedCount < nSplatCount)
  {
    AllocatePooledBuffer(sUIntDesc, aKeyBuffers[1], TEXT("CesiumSplatSortKeys1"));
    AllocatePooledBuffer(sUIntDesc, aValueBuffers[1], TEXT("CesiumSplatSortValues1"));
    aKeys[1] = sGraphBuilder.RegisterExternalBuffer(aKeyBuffers[1]);
    aValues[1] = sGraphBuilder.RegisterExternalBuffer(aValueBuffers[1]);
  }
  const ERHIFeatureLevel::Type eFeatureLevel = aViews[0]->GetFeatureLevel();

  FCesiumGaussianSplatCullingCS::FPermutationDomain sCandidatePermutation;
  sCandidatePermutation.Set<FCesiumGaussianSplatCullingCS::FStage>(0);
  const TShaderMapRef<FCesiumGaussianSplatCullingCS> sCandidateShader(GetGlobalShaderMap(eFeatureLevel), sCandidatePermutation);
  // 每眼读取真实的缩放后 ViewSize，不使用 CPU 的 UnscaledViewRect 近似。
  for (int32 iEye = 0; iEye < aViews.Num(); ++iEye)
  {
    auto* pParameters = sGraphBuilder.AllocParameters<FCesiumGaussianSplatCullingCS::FParameters>();
    pParameters->View = aViews[iEye]->ViewUniformBuffer;
    pParameters->SystemLocalToWorld = pOwner->EngineLocalToWorld;
    pParameters->SplatCount = nSplatCount;
    pParameters->EyeIndex = uint32(iEye);
    pParameters->MaxSelectedCount = nMaxSelectedCount;
    pParameters->StableOrder = Proxy.StableOrderBuffer.SRV;
    pParameters->TileIndices = Proxy.TileIndicesBuffer.SRV;
    pParameters->TileTransforms = Proxy.TileTransformsBuffer.SRV;
    pParameters->Positions = Proxy.PositionsBuffer.SRV;
    pParameters->Scales = Proxy.ScalesBuffer.SRV;
    pParameters->Orientations = Proxy.OrientationsBuffer.SRV;
    pParameters->Colors = Proxy.ColorsBuffer.SRV;
    pParameters->OutKeys = sGraphBuilder.CreateUAV(aKeys[0], PF_R32_UINT);
    pParameters->OutValues = sGraphBuilder.CreateUAV(aValues[0], PF_R32_UINT);
    pParameters->OutProjectedSprites = sGraphBuilder.CreateUAV(pSprites, PF_A32B32G32R32F);
    FComputeShaderUtils::AddPass(sGraphBuilder, RDG_EVENT_NAME("CesiumSplatCandidates Eye=%d", iEye), sCandidateShader, pParameters,
        FIntVector(FMath::DivideAndRoundUp(iSplatCount, 64), 1, 1));
  }

  // 不限量或预算覆盖全部原始点时，只压紧候选列表。
  if (nMaxSelectedCount < nSplatCount)
  {
    const bool bCompactDistanceSort = CVarGaussianSplatCompactDistanceSort.GetValueOnRenderThread() != 0;
    // 高位保留距离顺序和无效键的位置，同一桶沿用输入顺序。
    const uint32 nDistanceSortKeyMask = bCompactDistanceSort ? 0xffff0000u : MAX_uint32;
    auto* pSortParameters = sGraphBuilder.AllocParameters<FCesiumGaussianSplatSortPassParameters>();
    pSortParameters->Keys0 = aKeys[0];
    pSortParameters->Keys1 = aKeys[1];
    pSortParameters->Values0 = aValues[0];
    pSortParameters->Values1 = aValues[1];
    const auto pKeys0 = aKeyBuffers[0];
    const auto pKeys1 = aKeyBuffers[1];
    const auto pValues0 = aValueBuffers[0];
    const auto pValues1 = aValueBuffers[1];
    sGraphBuilder.AddPass(RDG_EVENT_NAME("CesiumSplatDistanceSort Count=%d Bits=%d", iSplatCount, bCompactDistanceSort ? 16 : 32), pSortParameters,
        ERDGPassFlags::Compute | ERDGPassFlags::NeverParallel,
        [pSortParameters, pKeys0, pKeys1, pValues0, pValues1, iSplatCount, eFeatureLevel, nDistanceSortKeyMask](FRHICommandListImmediate& RHICmdList)
        {
          pSortParameters->Keys0->MarkResourceAsUsed();
          pSortParameters->Keys1->MarkResourceAsUsed();
          pSortParameters->Values0->MarkResourceAsUsed();
          pSortParameters->Values1->MarkResourceAsUsed();
          const FRHIBufferSRVCreateInfo sSRVInfo(PF_R32_UINT);
          const FRHIBufferUAVCreateInfo sUAVInfo(PF_R32_UINT);
          FGPUSortBuffers sBuffers;
          sBuffers.RemoteKeySRVs[0] = pKeys0->GetOrCreateSRV(RHICmdList, sSRVInfo);
          sBuffers.RemoteKeySRVs[1] = pKeys1->GetOrCreateSRV(RHICmdList, sSRVInfo);
          sBuffers.RemoteKeyUAVs[0] = pKeys0->GetOrCreateUAV(RHICmdList, sUAVInfo);
          sBuffers.RemoteKeyUAVs[1] = pKeys1->GetOrCreateUAV(RHICmdList, sUAVInfo);
          sBuffers.RemoteValueSRVs[0] = pValues0->GetOrCreateSRV(RHICmdList, sSRVInfo);
          sBuffers.RemoteValueSRVs[1] = pValues1->GetOrCreateSRV(RHICmdList, sSRVInfo);
          sBuffers.RemoteValueUAVs[0] = pValues0->GetOrCreateUAV(RHICmdList, sUAVInfo);
          sBuffers.RemoteValueUAVs[1] = pValues1->GetOrCreateUAV(RHICmdList, sUAVInfo);
          // radix 自行切换 key；首轮 values 也必须先可读。
          RHICmdList.Transition({
              FRHITransitionInfo(pKeys0->GetRHI(), ERHIAccess::UAVCompute, ERHIAccess::SRVCompute),
              FRHITransitionInfo(pValues0->GetRHI(), ERHIAccess::UAVCompute, ERHIAccess::SRVCompute)});
          // 四轮和八轮都在偶数轮结束，结果回到 buffer 0。
          const int32 iResultBuffer = SortGPUBuffers(RHICmdList, sBuffers, 0, nDistanceSortKeyMask, iSplatCount, eFeatureLevel);
          check(iResultBuffer == 0);
          RHICmdList.Transition({
              FRHITransitionInfo(pKeys0->GetRHI(), ERHIAccess::SRVCompute, ERHIAccess::UAVCompute),
              FRHITransitionInfo(pKeys1->GetRHI(), ERHIAccess::SRVCompute, ERHIAccess::UAVCompute),
              FRHITransitionInfo(pValues0->GetRHI(), ERHIAccess::SRVCompute, ERHIAccess::UAVCompute),
              FRHITransitionInfo(pValues1->GetRHI(), ERHIAccess::SRVCompute, ERHIAccess::UAVCompute)});
        });
  }

  FCesiumGaussianSplatCullingCS::FPermutationDomain sSelectPermutation;
  sSelectPermutation.Set<FCesiumGaussianSplatCullingCS::FStage>(1);
  const TShaderMapRef<FCesiumGaussianSplatCullingCS> sSelectShader(GetGlobalShaderMap(eFeatureLevel), sSelectPermutation);
  auto* pSelectParameters = sGraphBuilder.AllocParameters<FCesiumGaussianSplatCullingCS::FParameters>();
  pSelectParameters->SplatCount = nSplatCount;
  pSelectParameters->MaxSelectedCount = nMaxSelectedCount;
  pSelectParameters->SortedKeys = sGraphBuilder.CreateSRV(aKeys[0], PF_R32_UINT);
  pSelectParameters->SortedValues = sGraphBuilder.CreateSRV(aValues[0], PF_R32_UINT);
  pSelectParameters->OutSelectedMask = sGraphBuilder.CreateUAV(pMask, PF_R32_UINT);
  pSelectParameters->OutSelectedIndices = sGraphBuilder.CreateUAV(pIndices, PF_R32_UINT);
  pSelectParameters->OutSelectionCount = sGraphBuilder.CreateUAV(pCount, PF_R32_UINT);
  FComputeShaderUtils::AddPass(sGraphBuilder, RDG_EVENT_NAME("CesiumSplatSelect Budget=%u", nMaxSelectedCount), sSelectShader, pSelectParameters,
      FIntVector(FMath::DivideAndRoundUp(int32(nMaxSelectedCount), 64), 1, 1));

  FCesiumGaussianSplatCullingCS::FPermutationDomain sFinalizePermutation;
  sFinalizePermutation.Set<FCesiumGaussianSplatCullingCS::FStage>(2);
  const TShaderMapRef<FCesiumGaussianSplatCullingCS> sFinalizeShader(GetGlobalShaderMap(eFeatureLevel), sFinalizePermutation);
  auto* pFinalizeParameters = sGraphBuilder.AllocParameters<FCesiumGaussianSplatCullingCS::FParameters>();
  pFinalizeParameters->SelectionCount = sGraphBuilder.CreateSRV(pCount, PF_R32_UINT);
  pFinalizeParameters->OutDrawIndirectArgs = sGraphBuilder.CreateUAV(pDrawArgs, PF_R32_UINT);
  FComputeShaderUtils::AddPass(sGraphBuilder, RDG_EVENT_NAME("CesiumSplatSelectionArgs"), sFinalizeShader, pFinalizeParameters, FIntVector(1, 1, 1));
  QueueDebugReadback(Context, pDrawArgs, nSplatCount, nMaxSelectedCount);

  OutSelectedMask = sGraphBuilder.CreateSRV(pMask, PF_R32_UINT);
  OutProjectedSprites = sGraphBuilder.CreateSRV(pSprites, PF_A32B32G32R32F);
  OutSelectedIndices = sGraphBuilder.CreateSRV(pIndices, PF_R32_UINT);
  OutSelectionCount = pFinalizeParameters->SelectionCount;
  return pSelection;
}

void FDasGaussianSplatSortAndNumCulling::QueueDebugReadback(const FNiagaraDataInterfaceSetShaderParametersContext& Context, FRDGBufferRef pDrawArgs, uint32 nSplatCount, uint32 nMaxSelectedCount)
{
  if (CVarGaussianSplatDebugSelection.GetValueOnRenderThread() == 0)
  {
    return;
  }
  static uint32 snLastReadbackFrame = 0;
  if (uint32(GFrameNumberRenderThread - snLastReadbackFrame) < 60)
  {
    return;
  }
  FNiagaraGpuReadbackManager* pReadbackManager = Context.GetComputeDispatchInterface().GetGpuReadbackManager();
  if (!pReadbackManager)
  {
    return;
  }
  snLastReadbackFrame = GFrameNumberRenderThread;
  const uint64 nInstanceId = Context.GetSystemInstanceID();
  // 两版均公开 RDG 回读重载，由引擎安排 CopySrc 依赖及 GPU fence。
  pReadbackManager->EnqueueReadback(Context.GetGraphBuilder(), pDrawArgs, 0, sizeof(uint32) * 4,
      [nInstanceId, nSplatCount, nMaxSelectedCount](TConstArrayView<TPair<void*, uint32>> aBuffers)
      {
        if (aBuffers.Num() != 1 || !aBuffers[0].Key || aBuffers[0].Value != sizeof(uint32) * 4)
        {
          UE_LOG(LogCesium, Warning, TEXT("Gaussian selection readback has an invalid size. Instance=%llu"), nInstanceId);
          return;
        }
        const uint32* pArgs = static_cast<const uint32*>(aBuffers[0].Key);
        if (pArgs[0] != 6 || pArgs[1] > nMaxSelectedCount || pArgs[2] != 0 || pArgs[3] != 0)
        {
          UE_LOG(LogCesium, Error, TEXT("Gaussian selection exceeded its budget or produced invalid draw arguments. Instance=%llu Raw=%u Limit=%u Selected=%u"),
              nInstanceId, nSplatCount, nMaxSelectedCount, pArgs[1]);
          return;
        }
        UE_LOG(LogCesium, Log, TEXT("Gaussian selection: Instance=%llu Raw=%u Limit=%u Selected=%u"), nInstanceId, nSplatCount, nMaxSelectedCount, pArgs[1]);
      });
}
#pragma endregion
