// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "CesiumGaussianSplatDepthBatch.h"
#include "FDasGaussianSplatCompletionExam.h"
#include "FDasGaussianSplatSortAndNumCulling.h"
#include "CesiumGaussianSplatDataInterface.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace
{
// 每个场景只发布当前前台；所有访问均发生在渲染线程。
TMap<const FSceneInterface*, TSharedPtr<FCesiumGaussianSplatDepthSnapshot, ESPMode::ThreadSafe>> GPresentedSplatDepth;
}

void FCesiumGaussianSplatDepthBatch::PublishPresented(const FSceneInterface* pScene, FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy, uint64 nInstanceId, uint64 nVersion, int32 iSplatCount, const FMatrix44f& mLocalToWorld, const FBox& sBounds, FPrimitiveComponentId sPrimitiveId)
{
  check(IsInGameThread());
  ENQUEUE_RENDER_COMMAND(FCesiumPublishPresentedSplatDepth)
  ([pScene, pProxy, nInstanceId, nVersion, iSplatCount, mLocalToWorld, sBounds, sPrimitiveId](FRHICommandListImmediate&)
  {
    // 命令排在上传之后；只接受已呈现实例的完整批次，不能因后台完成而抢先发布。
    if (!pScene || !pProxy || iSplatCount <= 0 || !pProxy->mpCompletion || !pProxy->mpCompletion->IsCompleted())
    {
      return;
    }
    const FReadBuffer* aInputs[] = {&pProxy->TileIndicesBuffer, &pProxy->TileTransformsBuffer, &pProxy->PositionsBuffer,
        &pProxy->ScalesBuffer, &pProxy->OrientationsBuffer, &pProxy->ColorsBuffer};
    auto pSnapshot = MakeShared<FCesiumGaussianSplatDepthSnapshot, ESPMode::ThreadSafe>();
    for (int32 iBuffer = 0; iBuffer < UE_ARRAY_COUNT(aInputs); ++iBuffer)
    {
      if (!aInputs[iBuffer]->Buffer.IsValid() || !aInputs[iBuffer]->SRV.IsValid())
      {
        return;
      }
      pSnapshot->maBuffers[iBuffer] = aInputs[iBuffer]->Buffer;
      pSnapshot->maViews[iBuffer] = aInputs[iBuffer]->SRV;
    }
    if (pProxy->TileIndicesBuffer.NumBytes / sizeof(uint32) != uint32(iSplatCount))
    {
      return;
    }
    pSnapshot->mpOwner = pProxy;
    pSnapshot->mpCompletion = pProxy->mpCompletion;
    pSnapshot->mpSelection = pProxy->mpPresentedSelection;
    pSnapshot->mLocalToWorld = mLocalToWorld;
    pSnapshot->mWorldToLocal = mLocalToWorld.Inverse();
    pSnapshot->msBounds = sBounds;
    pSnapshot->msPrimitiveId = sPrimitiveId;
    pSnapshot->mnInstanceId = nInstanceId;
    pSnapshot->mnVersion = nVersion;
    pSnapshot->mnSplatCount = uint32(iSplatCount);
    GPresentedSplatDepth.Add(pScene, MoveTemp(pSnapshot));
  });
}

void FCesiumGaussianSplatDepthBatch::RemovePresented(const FSceneInterface* pScene, uint64 nInstanceId, uint64 nVersion)
{
  check(IsInGameThread());
  ENQUEUE_RENDER_COMMAND(FCesiumRemovePresentedSplatDepth)
  ([pScene, nInstanceId, nVersion](FRHICommandListImmediate&)
  {
    const auto* ppSnapshot = GPresentedSplatDepth.Find(pScene);
    // 旧前台退役命令不能撤销此后呈现的新批次。
    if (ppSnapshot && (*ppSnapshot)->mnInstanceId == nInstanceId && (*ppSnapshot)->mnVersion == nVersion)
    {
      GPresentedSplatDepth.Remove(pScene);
    }
  });
}

void FCesiumGaussianSplatDepthBatch::RemoveProxy_RenderThread(const FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy)
{
  check(IsInRenderingThread());
  for (auto sIt = GPresentedSplatDepth.CreateIterator(); sIt; ++sIt)
  {
    if (sIt.Value()->mpOwner == pProxy)
    {
      sIt.RemoveCurrent();
    }
  }
}

void FCesiumGaussianSplatDepthBatch::UpdateSelection_RenderThread(const FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy, const TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe>& pSelection)
{
  check(IsInRenderingThread());
  if (!pProxy)
  {
    return;
  }
  for (auto& sEntry : GPresentedSplatDepth)
  {
    const auto& pPrevious = sEntry.Value;
    if (pPrevious->mpOwner != pProxy)
    {
      continue;
    }
    if (pSelection && (pPrevious->mnInstanceId != pSelection->mnSystemInstanceId ||
        pPrevious->mnSplatCount != pSelection->mnSplatCount ||
        (pPrevious->mpSelection && pPrevious->mpSelection->mnEngineTickCount > pSelection->mnEngineTickCount)))
    {
      continue;
    }
    // 已加入 RDG 的拾取 Pass 继续持有旧快照，避免新模拟覆盖其选择。
    auto pSnapshot = MakeShared<FCesiumGaussianSplatDepthSnapshot, ESPMode::ThreadSafe>(*pPrevious);
    pSnapshot->mpSelection = pSelection;
    sEntry.Value = MoveTemp(pSnapshot);
  }
}

TSharedPtr<const FCesiumGaussianSplatDepthSnapshot, ESPMode::ThreadSafe> FCesiumGaussianSplatDepthBatch::GetPresented_RenderThread(const FSceneInterface* pScene)
{
  check(IsInRenderingThread());
  const auto* ppSnapshot = GPresentedSplatDepth.Find(pScene);
  if (!ppSnapshot || !(*ppSnapshot)->mpCompletion->IsCompleted() || !(*ppSnapshot)->mpSelection ||
      (*ppSnapshot)->mpSelection->mnSystemInstanceId != (*ppSnapshot)->mnInstanceId ||
      (*ppSnapshot)->mpSelection->mnSplatCount != (*ppSnapshot)->mnSplatCount)
  {
    return nullptr;
  }
  return *ppSnapshot;
}
#pragma endregion
