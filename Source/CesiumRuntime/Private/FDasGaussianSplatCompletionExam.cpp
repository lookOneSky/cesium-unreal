// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "FDasGaussianSplatCompletionExam.h"
#include "CesiumGaussianSplatDataInterface.h"
#if __has_include("HLSLTypeAliases.h")
#include "HLSLTypeAliases.h"
#endif
#include "NiagaraCompileHashVisitor.h"
#include "NiagaraComputeExecutionContext.h"
#include "NiagaraDataSet.h"
#include "NiagaraGPUInstanceCountManager.h"
#include "NiagaraGPUSystemTick.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraGpuReadbackManager.h"
#include "NiagaraSimStageData.h"
#include "RenderGraphUtils.h"
#include "RHICommandList.h"
#include "Runtime/Launch/Resources/Version.h"

// 计数缓冲区在中间调度组仍是 UAV；必须在 RHI 执行位置记录并恢复真实状态。
struct FCesiumSplatReadbackAccess
{
  void SetCopyAccess(FRHICommandList& RHICmdList, bool bBeginCopy);

  // 保留待复制的计数缓冲区及复制前的访问状态。
  FBufferRHIRef mpCountBuffer;
  ERHIAccess mOriginalAccess = ERHIAccess::Unknown;
};

void FCesiumSplatReadbackAccess::SetCopyAccess(FRHICommandList& RHICmdList, bool bBeginCopy)
{
  // 复制前切换计数 Buffer 到 CopySrc，复制后恢复其原访问状态，供后续 Niagara 调度继续使用。
  IRHIComputeContext& sContext = RHICmdList.GetComputeContext();
  if (bBeginCopy)
  {
    this->mOriginalAccess = sContext.GetTrackedAccess(this->mpCountBuffer);
  }
  if (this->mOriginalAccess == ERHIAccess::CopySrc)
  {
    return;
  }

  const FRHITransitionInfo sInfo(this->mpCountBuffer,
      bBeginCopy ? this->mOriginalAccess : ERHIAccess::CopySrc,
      bBeginCopy ? ERHIAccess::CopySrc : this->mOriginalAccess);
  const ERHIPipeline ePipeline = RHICmdList.GetPipeline();
  // 工厂拥有 transition 分配；公开命令负责标记和释放，不在 RHI 执行期重新记录命令。
  const FRHITransition* pTransition = RHICreateTransition(
      FRHITransitionCreateInfo(ePipeline, ePipeline, ERHITransitionCreateFlags::NoSplit, MakeArrayView(&sInfo, 1)));
  FRHICommandBeginTransitions sBeginTransition(MakeArrayView(&pTransition, 1));
  sBeginTransition.Execute(RHICmdList);
  FRHICommandEndTransitions sEndTransition(MakeArrayView(&pTransition, 1));
  sEndTransition.Execute(RHICmdList);
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8)
  sContext.SetTrackedAccess(FRHITrackedAccessInfo(this->mpCountBuffer, sInfo.AccessAfter, ePipeline));
#else
  sContext.SetTrackedAccess(FRHITrackedAccessInfo(this->mpCountBuffer, sInfo.AccessAfter));
#endif
}

FDasGaussianSplatCompletionExam::FDasGaussianSplatCompletionExam(int32 iExpectedCount, const TSharedPtr<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe>& pConfirmation)
    : mpDispatchConfirmation(pConfirmation), mnExpectedSplatCount(iExpectedCount)
{
}

void FDasGaussianSplatCompletionExam::PrepareCompletionCheck(uint64 nSystemInstanceId, int32 nFirstTick)
{
  // 切换检测目标时更新版本，拒绝旧回读；空批次无需等待 GPU 模拟。
  this->mpDispatchConfirmation->SystemInstanceId = nSystemInstanceId;
  this->mpDispatchConfirmation->FirstTick = nFirstTick;
  this->mpDispatchConfirmation->Bound.Store(false);
  ++this->mnOutputVersion;
  this->mbCompleted.Store(this->mnExpectedSplatCount == 0);
}

void FDasGaussianSplatCompletionExam::Invalidate()
{
  this->mbValid.Store(false);
}

bool FDasGaussianSplatCompletionExam::IsCompleted() const
{
  return this->mbValid.Load() && this->mbCompleted.Load();
}

#if WITH_EDITORONLY_DATA
bool FDasGaussianSplatCompletionExam::AppendCompileHash(FNiagaraCompileHashVisitor* pVisitor)
{
  bool bSuccess = pVisitor->UpdateShaderFile(TEXT("/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatCompute.usf"));
  bSuccess &= pVisitor->UpdateShaderFile(TEXT("/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatProjection.ush"));
  bSuccess &= pVisitor->UpdateShaderFile(TEXT("/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatCompletion.ush"));
  return bSuccess;
}
#endif

void FDasGaussianSplatCompletionExam::BindShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context, FGaussianSplatShaderParams& Params, const TSharedPtr<FDasGaussianSplatCompletionExam, ESPMode::ThreadSafe>& pCompletion)
{
  // 由 UCesiumGaussianSplatDataInterface::SetShaderParameters 调用；匹配实例、起始 Tick 和数量后，
  // 只为同时标记为首/末及渲染输出的阶段启用检测。
  Params.CoverageEnabled = 0;
  Params.Coverage = Context.IsResourceBound(&Params.Coverage)
                        ? Context.GetComputeDispatchInterface().GetEmptyBufferUAV(Context.GetGraphBuilder(), PF_R32_UINT)
                        : nullptr;
  if (!pCompletion || !pCompletion->mbValid.Load() || pCompletion->mbCompleted.Load() || pCompletion->mbReadbackPending)
  {
    return;
  }

  const auto& pConfirmation = pCompletion->mpDispatchConfirmation;
  const auto& sProxy = Context.GetProxy<FNiagaraDataInterfaceProxyCesiumGaussianSplats>();
  const uint8* pSystemParameters = Context.GetSystemTick().SystemParamData;
  const FNiagaraSimStageData& sStage = Context.GetSimStageData();
  if (!pConfirmation || pConfirmation->FirstTick == INDEX_NONE ||
      Context.GetSystemInstanceID() != pConfirmation->SystemInstanceId || !pSystemParameters ||
      reinterpret_cast<const FNiagaraSystemParameters*>(pSystemParameters)->EngineTickCount < pConfirmation->FirstTick ||
      !sProxy.PositionsBuffer.SRV.IsValid() || !Context.IsResourceBound(&Params.Positions) ||
      pCompletion->mnExpectedSplatCount <= 0 || pCompletion->mnExpectedSplatCount != Params.SimulationSlotCount ||
      !sStage.bFirstStage || !sStage.bLastStage || !sStage.bSetDataToRender || !Context.IsResourceBound(&Params.Coverage))
  {
    return;
  }

  // 位图只属于本次最终模拟；新生点要等下一次完整 Update 才能覆盖全部索引。
  // 创建并清零 Coverage UAV；Shader 为合法索引置位，隐藏或裁剪后提前返回的点也算已处理。
  FRDGBuilder& sGraphBuilder = Context.GetGraphBuilder();
  const int32 iWordCount = FMath::DivideAndRoundUp(pCompletion->mnExpectedSplatCount, 32);
  FRDGBufferDesc sDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), iWordCount);
  sDesc.Usage |= BUF_SourceCopy;
  pCompletion->mpCoverageBuffer = sGraphBuilder.CreateBuffer(sDesc, TEXT("CesiumGaussianSplatCoverage"));
  Params.Coverage = sGraphBuilder.CreateUAV(pCompletion->mpCoverageBuffer, PF_R32_UINT);
  AddClearUAVPass(sGraphBuilder, Params.Coverage, 0);
  pCompletion->mnCoverageOutputVersion = ++pCompletion->mnOutputVersion;
  Params.CoverageEnabled = 1;
}

void FDasGaussianSplatCompletionExam::CheckReadback(TConstArrayView<TPair<void*, uint32>> aBuffers, uint64 nOutputVersion)
{
  // GPU fence 就绪后由 Niagara 回读管理器回调；先核对批次有效性、版本、回读大小和最终粒子数。
  this->mbReadbackPending = false;
  const int32 iWordCount = FMath::DivideAndRoundUp(this->mnExpectedSplatCount, 32);
  if (!this->mbValid.Load() || this->mnOutputVersion != nOutputVersion || iWordCount <= 0 ||
      aBuffers.Num() != 2 || !aBuffers[0].Key || !aBuffers[1].Key ||
      aBuffers[0].Value != uint32(iWordCount * sizeof(uint32)) || aBuffers[1].Value != sizeof(uint32) ||
      *static_cast<const uint32*>(aBuffers[1].Key) != uint32(this->mnExpectedSplatCount))
  {
    return;
  }

  // 独立索引位图避免重复调用或跨帧累计凑齐；尾字只检查有效位。
  const uint32* pCoverage = static_cast<const uint32*>(aBuffers[0].Key);
  const int32 iTailBits = this->mnExpectedSplatCount % 32;
  for (int32 iWord = 0; iWord < iWordCount; ++iWord)
  {
    const uint32 nRequiredBits = iWord == iWordCount - 1 && iTailBits != 0 ? (1u << iTailBits) - 1u : MAX_uint32;
    if ((pCoverage[iWord] & nRequiredBits) != nRequiredBits)
    {
      return;
    }
  }
  // 全部有效索引均已覆盖，才发布完成状态；游戏线程经 HasCompletedCurrentBatch 查询。
  // FDasBuffersfGaussianSplat::isBackgroundReadyForPresentation 再结合实例、Tick、场景代理和 PSO 状态，
  // 决定前后台 Niagara Component 的显示交接。
  this->mbCompleted.Store(true);
}

void FDasGaussianSplatCompletionExam::PostStage(const FNDIGpuComputePostStageContext& Context)
{
  // 由 FNiagaraDataInterfaceProxyCesiumGaussianSplats::PostStage 转发。
  // 这里只向 RDG 排入回读，实际完成由 CheckReadback 确认。
  FRDGBufferRef pCoverageBuffer = this->mpCoverageBuffer;
  this->mpCoverageBuffer = nullptr;
  const auto& pConfirmation = this->mpDispatchConfirmation;
  const auto pCompletion = this->AsShared();
  const FNiagaraSimStageData& sStage = Context.GetSimStageData();
  if (!pCoverageBuffer || !pConfirmation || !pCompletion->mbValid.Load() ||
      !sStage.bLastStage || !sStage.bSetDataToRender || Context.GetSystemInstanceID() != pConfirmation->SystemInstanceId)
  {
    return;
  }

  // 优先取本阶段写入的 Destination；没有独立写入目标时取 Source，并定位其共享计数 Buffer 中的粒子数。
  FNiagaraDataBuffer* pOutput = sStage.Destination ? sStage.Destination : sStage.Source;
  const uint32 nCountOffset = sStage.Destination ? sStage.DestinationCountOffset : sStage.SourceCountOffset;
  const FBufferRHIRef pCountBuffer = Context.GetComputeDispatchInterface().GetGPUInstanceCounterManager().GetInstanceCountBuffer().Buffer;
  FNiagaraGpuReadbackManager* pReadbackManager = Context.GetComputeDispatchInterface().GetGpuReadbackManager();
  if (!pOutput || nCountOffset == INDEX_NONE || !pCountBuffer.IsValid() || !pReadbackManager)
  {
    return;
  }

  const uint64 nOutputVersion = this->mnCoverageOutputVersion;
  const FBufferRHIRef pOutputFloat = pOutput->GetGPUBufferFloat().Buffer;
  const FBufferRHIRef pOutputInt = pOutput->GetGPUBufferInt().Buffer;
  const FBufferRHIRef pOutputHalf = pOutput->GetGPUBufferHalf().Buffer;
  FNiagaraComputeExecutionContext* pComputeContext = Context.GetComputeInstanceData().Context;
  FRDGBuilder& sGraphBuilder = Context.GetGraphBuilder();
  auto* pPassParameters = sGraphBuilder.AllocParameters<FReadbackBufferParameters>();
  pPassParameters->Buffer = pCoverageBuffer;
  pCompletion->mbReadbackPending = true;

  // RDG 跟踪位图写入依赖；Immediate 命令列表保证在渲染线程调用回读管理器。
  sGraphBuilder.AddPass(
      RDG_EVENT_NAME("CesiumGaussianSplatCoverageReadback"),
      pPassParameters,
      ERDGPassFlags::Readback | ERDGPassFlags::NeverParallel,
      [pCoverageBuffer, pCompletion, pReadbackManager, pCountBuffer, nCountOffset, nOutputVersion,
       pComputeContext, pOutputFloat, pOutputInt, pOutputHalf](FRHICommandListImmediate& RHICmdList)
      {
        // 引擎在 PostStage 后通过 SwapGPU / SetDataToRender 交换并选定渲染资源。
        // 此延迟 Pass 按实际 GPU Buffer 和计数偏移核对本次输出，不能保留原输出裸指针。
        const auto pRenderOutput = pComputeContext->DataToRender;
        if (!pCompletion->mbValid.Load() || pCompletion->mnOutputVersion != nOutputVersion || !pRenderOutput ||
            pRenderOutput->GetGPUInstanceCountBufferOffset() != nCountOffset ||
            pRenderOutput->GetGPUBufferFloat().Buffer != pOutputFloat ||
            pRenderOutput->GetGPUBufferInt().Buffer != pOutputInt || pRenderOutput->GetGPUBufferHalf().Buffer != pOutputHalf)
        {
          pCompletion->mbReadbackPending = false;
          return;
        }

        const auto pCountAccess = MakeShared<FCesiumSplatReadbackAccess, ESPMode::ThreadSafe>();
        pCountAccess->mpCountBuffer = pCountBuffer;
        RHICmdList.EnqueueLambda([pCountAccess](FRHICommandList& sRHICommandList)
        {
          pCountAccess->SetCopyAccess(sRHICommandList, true);
        });
        // 仅回读索引覆盖位图和一个 uint32 粒子数；位置、颜色等属性继续留在 Niagara 粒子 GPU Buffer 中渲染。
        TArray<FNiagaraGpuReadbackManager::FBufferRequest, TInlineAllocator<2>> aRequests;
        aRequests.Emplace(pCoverageBuffer->GetRHI(), 0, pCoverageBuffer->Desc.GetSize());
        aRequests.Emplace(pCountBuffer, nCountOffset * sizeof(uint32), sizeof(uint32));
        pReadbackManager->EnqueueReadbacks(
            RHICmdList,
            MakeArrayView(aRequests),
            [pCompletion, nOutputVersion](TConstArrayView<TPair<void*, uint32>> aBuffers)
            {
              // staging 指针仅在回调内有效，完成 CPU 核对后只保留原子状态。
              pCompletion->CheckReadback(aBuffers, nOutputVersion);
            });
        RHICmdList.EnqueueLambda([pCountAccess](FRHICommandList& sRHICommandList)
        {
          pCountAccess->SetCopyAccess(sRHICommandList, false);
        });
      });
}
#pragma endregion
