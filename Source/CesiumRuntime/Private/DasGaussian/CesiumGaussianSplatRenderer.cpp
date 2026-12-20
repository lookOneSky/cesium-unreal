// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "CesiumGaussianSplatRenderer.h"

#include "FDasGaussianSplatSortAndNumCulling.h"
#include "CesiumGaussianSplatDataInterface.h"
#include "CesiumGltfGaussianSplatComponent.h"
#include "CesiumRuntime.h"
#include <functional>

FCesiumGaussianSplatRenderer::FCesiumGaussianSplatRenderer() = default;
FCesiumGaussianSplatRenderer::~FCesiumGaussianSplatRenderer() = default;

void FCesiumGaussianSplatRenderer::Tick(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components)
{
  using EUpdateRequest = FDasBuffersfGaussianSplat::EUpdateRequest;
  using EUpdateResult = FDasBuffersfGaussianSplat::EUpdateResult;

  if (!this->prepareForSubmission(pWorld))
  {
    return;
  }

  const bool bBatchPreparing = this->msBuffers.IsBatchPreparing();
  FCesiumGaussianSplatFrame sFrame;
  if (this->msTilesQueue.UpdateTilesToFrame(pWorld, Components, bBatchPreparing, sFrame))
  {
    this->RequestRefresh();
  }
  const int32 iSimulationSlotCount = FDasGaussianSplatSortAndNumCulling::GetSimulationSlotCount(sFrame.mnResidentSplatCount);
  this->updateSubmissionRequest(sFrame, iSimulationSlotCount);
  const uint64 nRequestVersion = this->mnRefreshVersion;
  EUpdateRequest eRequest = EUpdateRequest::None;
  if (!bBatchPreparing && nRequestVersion != this->mnPresentedVersion)
  {
    eRequest = sFrame.mnResidentSplatCount == 0 ? EUpdateRequest::Clear : EUpdateRequest::Submit;
  }
  FDasGaussianSplatBackgroundTarget sTarget;
  // 绑定队列成员函数，后台就绪后再校验批次。
  const EUpdateResult eResult = this->msBuffers.CheckBufferState(eRequest,
      std::bind(&FDasTilesQueueGaussianSplat::IsQueuedBatchNotDeatoryCurrent, &this->msTilesQueue, pWorld), sTarget);

  switch (eResult)
  {
  case EUpdateResult::ReadyToSubmit:
    if (this->submitToGPUBuffer(pWorld, sFrame, iSimulationSlotCount, sTarget))
    {
      this->msTilesQueue.OnBatchSubmitted(sFrame);
      this->mnSubmittedVersion = nRequestVersion;
    }
    break;
  case EUpdateResult::Presented:
    this->onBatchPresented(sFrame);
    break;
  case EUpdateResult::Discarded:
    this->onBatchDiscarded();
    break;
  case EUpdateResult::Cleared:
    this->onBatchCleared(nRequestVersion);
    break;
  case EUpdateResult::NoChange:
    break;
  }
}

void FCesiumGaussianSplatRenderer::RequestRefresh()
{
  ++this->mnRefreshVersion;
}

void FCesiumGaussianSplatRenderer::Shutdown()
{
  this->msBuffers.Shutdown();
  this->resetSubmissionState();
}

bool FCesiumGaussianSplatRenderer::HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const
{
  return pComponent && this->msetPresentedVisibleComponents.Contains(FObjectKey(pComponent)) &&
      this->msBuffers.HasValidPresentation(pComponent->GetWorld());
}

bool FCesiumGaussianSplatRenderer::prepareForSubmission(UWorld* pWorld)
{
  using EPrepareResult = FDasBuffersfGaussianSplat::EPrepareResult;

  const EPrepareResult ePreparation = this->msBuffers.PrepareForSubmission(pWorld);
  if (ePreparation == EPrepareResult::Unavailable || ePreparation == EPrepareResult::Reinitialized)
  {
    this->resetSubmissionState();
  }
  if (ePreparation == EPrepareResult::Unavailable)
  {
    return false;
  }
  if (ePreparation == EPrepareResult::PresentationLost)
  {
    // 已消费的瓦块需要重新观察，后台提交仍由队列保留。
    this->msTilesQueue.ClearPresentedBatch();
    this->msTilesQueue.ResetObservedTiles();
    this->msetPresentedVisibleComponents.Reset();
    this->mnPresentedVersion = 0;
    this->RequestRefresh();
  }
  return true;
}

void FCesiumGaussianSplatRenderer::updateSubmissionRequest(const FCesiumGaussianSplatFrame& Frame, int32 iSimulationSlotCount)
{
  if (Frame.maResidentKeys != this->maLatestResidentComponents || Frame.mnResidentSplatCount != this->mnLatestSplatCount ||
      iSimulationSlotCount != this->mnLatestSimulationSlotCount ||
      Frame.msetVisibleComponentKeys.Num() != this->msetLatestVisibleComponents.Num() ||
      !Frame.msetVisibleComponentKeys.Includes(this->msetLatestVisibleComponents))
  {
    this->maLatestResidentComponents = Frame.maResidentKeys;
    this->msetLatestVisibleComponents = Frame.msetVisibleComponentKeys;
    this->mnLatestSplatCount = Frame.mnResidentSplatCount;
    this->mnLatestSimulationSlotCount = iSimulationSlotCount;
    this->RequestRefresh();
  }
}

bool FCesiumGaussianSplatRenderer::submitToGPUBuffer(UWorld* pWorld, const FCesiumGaussianSplatFrame& Frame, int32 iSimulationSlotCount, const FDasGaussianSplatBackgroundTarget& Target)
{
  Target.mpDataInterface->MarkDirty();
  if (!Target.mpDataInterface->UploadDataToGPU(pWorld, Frame.maRenderData, Frame.mnResidentSplatCount, iSimulationSlotCount))
  {
    return false;
  }

  FBox sBounds(ForceInit);
  for (const FCesiumGaussianSplatRenderData& sData : Frame.maRenderData)
  {
    const FBox& sActorBounds = sData.mpSplatData->Bounds;
    // 解码器直接填写 Min/Max，先构造有效盒再变换，覆盖旋转后的八个角。
    sBounds += FBox(sActorBounds.Min, sActorBounds.Max).TransformBy(sData.msComponentToWorld);
  }
  sBounds = sBounds.IsValid ? sBounds.ExpandBy(1.0) : FBox(FVector(-1.0), FVector(1.0));
  this->msBuffers.OnUploadSubmitted(Target.mnSystemInstanceId, Frame.mnResidentSplatCount, iSimulationSlotCount, sBounds);
  UE_LOG(LogCesium, Log, TEXT("Gaussian splat batch submitted: Instance=%llu SubmittedSplats=%d NiagaraSlots=%d"),
      Target.mnSystemInstanceId, Frame.mnResidentSplatCount, iSimulationSlotCount);
  return true;
}

void FCesiumGaussianSplatRenderer::onBatchPresented(FCesiumGaussianSplatFrame& Frame)
{
  // 等待期间队列返回冻结帧，呈现后才清除该快照。
  this->msetPresentedVisibleComponents = MoveTemp(Frame.msetVisibleComponentKeys);
  this->mnPresentedVersion = this->mnSubmittedVersion;
  this->msTilesQueue.OnBatchPresented();
  this->msTilesQueue.ResetBackgroundBatch();
}

void FCesiumGaussianSplatRenderer::onBatchDiscarded()
{
  // 丢弃后台快照后重新请求刷新。
  this->msTilesQueue.ResetBackgroundBatch();
  this->RequestRefresh();
}

void FCesiumGaussianSplatRenderer::onBatchCleared(uint64 nRequestVersion)
{
  // 清空后只确认本次请求版本，保留后续刷新需求。
  this->msTilesQueue.ClearPresentedBatch();
  this->msTilesQueue.ResetBackgroundBatch();
  this->msetPresentedVisibleComponents.Reset();
  this->mnPresentedVersion = nRequestVersion;
}

void FCesiumGaussianSplatRenderer::resetSubmissionState()
{
  this->msTilesQueue.Reset();
  this->maLatestResidentComponents.Reset();
  this->msetLatestVisibleComponents.Reset();
  this->msetPresentedVisibleComponents.Reset();
  this->mnLatestSplatCount = 0;
  this->mnLatestSimulationSlotCount = 0;
  this->mnRefreshVersion = 1;
  this->mnSubmittedVersion = 0;
  this->mnPresentedVersion = 0;
}
#pragma endregion
