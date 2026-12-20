// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "DasTilesQueueGaussianSplat.h"

#include "Cesium3DTileset.h"
#include "CesiumGltfGaussianSplatComponent.h"
#include "CesiumGltfComponent.h"
#include "Engine/World.h"
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/Tileset.h>

bool FDasTilesQueueGaussianSplat::UpdateTilesToFrame(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components, bool bBatchInFlight, FCesiumGaussianSplatFrame& Frame)
{
  // 刷新标记也包含上次批次呈现后补排产生的新需求。
  this->collectFrame(pWorld, Components, Frame);
  this->refreshQueue(Frame, pWorld);
  this->buildBatchFrame(Frame, bBatchInFlight);
  const bool bRefreshRequested = this->mbRefreshRequested;
  this->mbRefreshRequested = false;
  return bRefreshRequested;
}

void FDasTilesQueueGaussianSplat::OnBatchSubmitted(const FCesiumGaussianSplatFrame& Frame)
{
  // 提交后才移出等待队列，初始化期间的新粗层仍可截断旧任务。
  // 上传成功后冻结完整快照，供等待 GPU 和确认呈现时使用。
  this->msQueuedFrame = Frame;
  const int32 nRequestIndex = this->maPendingTiles.IndexOfByPredicate(
      [&Frame](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mnSequence == Frame.mnRequestSequence; });
  if (nRequestIndex != INDEX_NONE)
  {
    this->moptActiveTile = MoveTemp(this->maPendingTiles[nRequestIndex]);
    this->maPendingTiles.RemoveAt(nRequestIndex);
  }
}

void FDasTilesQueueGaussianSplat::collectFrame(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components, FCesiumGaussianSplatFrame& Frame) const
{
  // 保留注册先后顺序，同一 glTF 瓦块的多个 primitive 合为一个任务。
  TMap<FObjectKey, int32> mapTileIndices;
  for (const UCesiumGltfGaussianSplatComponent* pComponent : Components)
  {
    if (!IsValid(pComponent) || pComponent->GetWorld() != pWorld || !pComponent->IsRegistered() ||
        !pComponent->GetSplatData() || pComponent->GetSplatData()->NumSplats == 0)
    {
      continue;
    }
    const bool bKeepLod0 = pComponent->ShouldKeepLod0Resident();
    const bool bVisible = pComponent->IsVisible();
    // 收集已显示的瓦块和可随时接替的常驻粗层。
    if (!bKeepLod0 && !bVisible)
    {
      continue;
    }
    ACesium3DTileset* pTileset = Cast<ACesium3DTileset>(pComponent->GetOwner());
    const UCesiumGltfComponent* pGltf = Cast<UCesiumGltfComponent>(pComponent->GetAttachParent());
    if (!IsValid(pTileset) || !IsValid(pGltf) || !pGltf->pTile)
    {
      continue;
    }
    const FObjectKey keyTile(pGltf);
    int32* pnTileIndex = mapTileIndices.Find(keyTile);
    if (!pnTileIndex)
    {
      const int32 nLevel = this->getTileLevel(*pGltf, *pTileset);
      // 整个瓦块跳过 Niagara 队列，同瓦块的其他 primitive 复用这个结果。
      if (nLevel == INDEX_NONE || !pTileset->ShouldSubmitGaussianSplatTile(*pGltf->pTile))
      {
        mapTileIndices.Add(keyTile, INDEX_NONE);
        continue;
      }
      const int32 nTileIndex = Frame.maTiles.AddDefaulted();
      mapTileIndices.Add(keyTile, nTileIndex);
      pnTileIndex = mapTileIndices.Find(keyTile);
      FCesiumGaussianSplatTileRequest& sTile = Frame.maTiles[nTileIndex];
      sTile.mpTileset = pTileset;
      sTile.mkeyTile = keyTile;
      sTile.mnContentGeneration = pTileset->GetGaussianSplatContentGeneration();
      sTile.mnLevel = nLevel;
      sTile.mbKeepLod0Resident = bKeepLod0;
    }
    if (*pnTileIndex == INDEX_NONE)
    {
      continue;
    }
    FCesiumGaussianSplatRenderData sData;
    sData.mkeyComponent = FObjectKey(pComponent);
    sData.mpSplatData = pComponent->GetSplatData();
    sData.mMatrix = pComponent->GetMatrix();
    sData.msComponentToWorld = pComponent->GetComponentToWorld();
    sData.mbVisible = bVisible;
    Frame.maTiles[*pnTileIndex].maPrimitives.Add(MoveTemp(sData));
  }
}

int32 FDasTilesQueueGaussianSplat::getTileLevel(const UCesiumGltfComponent& Gltf, const ACesium3DTileset& Tileset) const
{
  // 与 Tileset 层级统计保持一致，仅排除自动合成根。
  int32 nLevel = 0;
  const auto* pTileRoot = Gltf.pTile;
  while (pTileRoot->getParent())
  {
    pTileRoot = pTileRoot->getParent();
    ++nLevel;
  }
  const auto* pNativeTileset = Tileset.GetTileset();
  const auto* pRoot = pNativeTileset ? pNativeTileset->getRootTile() : nullptr;
  // 异步销毁期间旧组件可能仍登记，不能将旧树数据标成新代次。
  if (!pRoot || pTileRoot != pRoot)
  {
    return INDEX_NONE;
  }
  const auto* pRootId = pRoot ? std::get_if<std::string>(&pRoot->getTileID()) : nullptr;
  if (nLevel > 0 && pRoot && pRoot->isExternalContent() && pRootId && pRootId->empty() && pRoot->getChildren().size() == 1)
  {
    --nLevel;
  }
  return nLevel;
}

bool FDasTilesQueueGaussianSplat::hasSameTileData(const FCesiumGaussianSplatTileRequest& Left, const FCesiumGaussianSplatTileRequest& Right) const
{
  if (Left.mkeyTile != Right.mkeyTile || Left.mnContentGeneration != Right.mnContentGeneration ||
      Left.maPrimitives.Num() != Right.maPrimitives.Num())
  {
    return false;
  }
  for (int32 i = 0; i < Left.maPrimitives.Num(); ++i)
  {
    if (Left.maPrimitives[i].mkeyComponent != Right.maPrimitives[i].mkeyComponent ||
        Left.maPrimitives[i].mpSplatData != Right.maPrimitives[i].mpSplatData)
    {
      return false;
    }
  }
  return true;
}

bool FDasTilesQueueGaussianSplat::hasRetainedTile(const FCesiumGaussianSplatTileRequest& Request) const
{
  // 活动任务由后台重试处理，其余瓦块需在前台和已提交的下一批中都能保留。
  if (this->moptActiveTile.IsSet() && this->hasSameTileData(this->moptActiveTile.GetValue(), Request))
  {
    return true;
  }
  const auto hasSameData = [this, &Request](const FCesiumGaussianSplatTileRequest& sTile)
  {
    return this->hasSameTileData(sTile, Request);
  };
  return this->maPresentedTiles.ContainsByPredicate(hasSameData) &&
      (this->msQueuedFrame.maTiles.IsEmpty() || this->msQueuedFrame.maTiles.ContainsByPredicate(hasSameData));
}

bool FDasTilesQueueGaussianSplat::isTileRequestValid(const FCesiumGaussianSplatTileRequest& Request, UWorld* pWorld) const
{
  const ACesium3DTileset* pTileset = Request.mpTileset.Get();
  return IsValid(pTileset) && pTileset->GetWorld() == pWorld &&
      pTileset->GetGaussianSplatContentGeneration() == Request.mnContentGeneration;
}

void FDasTilesQueueGaussianSplat::refreshQueue(FCesiumGaussianSplatFrame& Frame, UWorld* pWorld)
{
  // 切换开关或重载内容时，只清理对应 Tileset 的等待状态。
  TSet<FObjectKey> setResetTilesets;
  TSet<FObjectKey> setLostRestartTilesets;
  for (const FCesiumGaussianSplatTileRequest& sTile : Frame.maTiles)
  {
    ACesium3DTileset* pTileset = sTile.mpTileset.Get();
    const FObjectKey keyTileset(pTileset);
    FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
    if (!pState || pState->mnContentGeneration != sTile.mnContentGeneration ||
        pState->mbEnabled != pTileset->UseGaussianSplatRenderQueue)
    {
      FCesiumGaussianSplatQueueState& sState = this->mmapQueueStates.FindOrAdd(keyTileset);
      sState = FCesiumGaussianSplatQueueState();
      sState.mpTileset = pTileset;
      sState.mnContentGeneration = sTile.mnContentGeneration;
      sState.mbEnabled = pTileset->UseGaussianSplatRenderQueue;
      setResetTilesets.Add(keyTileset);
      this->mbRefreshRequested = true;
    }
  }
  for (auto it = this->mmapQueueStates.CreateIterator(); it; ++it)
  {
    const ACesium3DTileset* pTileset = it.Value().mpTileset.Get();
    if (!IsValid(pTileset) || pTileset->GetWorld() != pWorld ||
        pTileset->GetGaussianSplatContentGeneration() != it.Value().mnContentGeneration ||
        pTileset->UseGaussianSplatRenderQueue != it.Value().mbEnabled)
    {
      setResetTilesets.Add(it.Key());
      it.RemoveCurrent();
      this->mbRefreshRequested = true;
    }
  }
  for (int32 i = this->maPendingTiles.Num() - 1; i >= 0; --i)
  {
    FCesiumGaussianSplatTileRequest& sPending = this->maPendingTiles[i];
    const FCesiumGaussianSplatTileRequest* pLatest = Frame.maTiles.FindByPredicate(
        [&sPending](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mkeyTile == sPending.mkeyTile; });
    if (!this->isTileRequestValid(sPending, pWorld) || setResetTilesets.Contains(FObjectKey(sPending.mpTileset.Get())) || !pLatest)
    {
      const FObjectKey keyTileset(sPending.mpTileset.Get());
      FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
      if (pState && pState->mnRestartSequence == sPending.mnSequence)
      {
        pState->mnRestartSequence = 0;
        setLostRestartTilesets.Add(keyTileset);
      }
      this->maPendingTiles.RemoveAt(i);
      continue;
    }
    // 原位更新变换及可见性，不改变 FIFO 顺序。
    if (this->hasSameTileData(sPending, *pLatest))
    {
      const uint64 nSequence = sPending.mnSequence;
      sPending = *pLatest;
      sPending.mnSequence = nSequence;
    }
  }
  for (const FCesiumGaussianSplatTileRequest& sTile : Frame.maTiles)
  {
    if (!sTile.mpTileset->UseGaussianSplatRenderQueue)
    {
      continue;
    }
    const FCesiumGaussianSplatTileRequest* pPrevious = this->maLatestTiles.FindByPredicate(
        [&sTile](const FCesiumGaussianSplatTileRequest& sPrevious) { return sPrevious.mkeyTile == sTile.mkeyTile; });
    const bool bNewDemand = !pPrevious || !this->hasSameTileData(*pPrevious, sTile) ||
        setResetTilesets.Contains(FObjectKey(sTile.mpTileset.Get()));
    if (!bNewDemand)
    {
      continue;
    }
    if (!this->hasRetainedTile(sTile))
    {
      this->enqueueRequest(sTile, true);
    }
  }
  // 被 Pass 的任务仍留在观察集合中，不会下一帧自动重新入队。
  this->maLatestTiles = MoveTemp(Frame.maTiles);
  for (const FObjectKey& keyTileset : setLostRestartTilesets)
  {
    const FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
    if (pState && pState->mnRestartSequence == 0)
    {
      // 粗层退出需求后不能留下永远等不到确认的细节任务。
      this->restoreDiscardedTiles(keyTileset);
    }
  }
}

void FDasTilesQueueGaussianSplat::enqueueRequest(FCesiumGaussianSplatTileRequest Request, bool bCheckCoarserLevel)
{
  FCesiumGaussianSplatQueueState& sState = this->mmapQueueStates.FindChecked(FObjectKey(Request.mpTileset.Get()));
  Request.mnSequence = this->mnNextSequence++;
  if (this->moptActiveTile.IsSet() && this->moptActiveTile->mkeyTile == Request.mkeyTile &&
      sState.mnRestartSequence == this->moptActiveTile->mnSequence)
  {
    // 已提交粗层的数据又变化时，旧批完成不能放行新一轮细节。
    sState.mnRestartSequence = Request.mnSequence;
  }
  // 同瓦块的新数据覆盖旧等待项；不同瓦块按新进入顺序排队。
  for (int32 i = this->maPendingTiles.Num() - 1; i >= 0; --i)
  {
    if (this->maPendingTiles[i].mkeyTile == Request.mkeyTile)
    {
      if (sState.mnRestartSequence == this->maPendingTiles[i].mnSequence)
      {
        // 同一粗瓦块更新数据时，将重启确认绑定到新任务。
        sState.mnRestartSequence = Request.mnSequence;
      }
      this->maPendingTiles.RemoveAt(i);
    }
  }
  if (bCheckCoarserLevel && sState.moptLastEnteredLevel.IsSet() && Request.mnLevel < sState.moptLastEnteredLevel.GetValue())
  {
    for (int32 i = this->maPendingTiles.Num() - 1; i >= 0; --i)
    {
      if (this->maPendingTiles[i].mpTileset == Request.mpTileset)
      {
        sState.msetDiscardedTiles.Add(this->maPendingTiles[i].mkeyTile);
        this->maPendingTiles.RemoveAt(i);
      }
    }
    sState.mnRestartSequence = Request.mnSequence;
  }
  sState.moptLastEnteredLevel = Request.mnLevel;
  this->maPendingTiles.Add(MoveTemp(Request));
  this->mbRefreshRequested = true;
}

void FDasTilesQueueGaussianSplat::buildBatchFrame(FCesiumGaussianSplatFrame& Frame, bool bBatchInFlight) const
{
  // 上传期间保持不可变快照；新需求仅进入等待队列。
  if (bBatchInFlight)
  {
    Frame = this->msQueuedFrame;
    return;
  }
  for (const FCesiumGaussianSplatTileRequest& sLatest : this->maLatestTiles)
  {
    if (!sLatest.mpTileset->UseGaussianSplatRenderQueue)
    {
      Frame.maTiles.Add(sLatest);
      continue;
    }
    const FCesiumGaussianSplatTileRequest* pPresented = this->maPresentedTiles.FindByPredicate(
        [&sLatest](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mkeyTile == sLatest.mkeyTile; });
    if (!pPresented || pPresented->mnContentGeneration != sLatest.mnContentGeneration)
    {
      continue;
    }
    FCesiumGaussianSplatTileRequest sRetained = *pPresented;
    // 使用最新可见需求保留严格防洞的旧覆盖，点数据只在任务完成时替换。
    for (FCesiumGaussianSplatRenderData& sData : sRetained.maPrimitives)
    {
      const FCesiumGaussianSplatRenderData* pLatestData = sLatest.maPrimitives.FindByPredicate(
          [&sData](const FCesiumGaussianSplatRenderData& sLatestData) { return sLatestData.mkeyComponent == sData.mkeyComponent; });
      sData.mbVisible = pLatestData && pLatestData->mbVisible;
      if (pLatestData)
      {
        sData.mMatrix = pLatestData->mMatrix;
        sData.msComponentToWorld = pLatestData->msComponentToWorld;
      }
    }
    Frame.maTiles.Add(MoveTemp(sRetained));
  }
  if (!this->maPendingTiles.IsEmpty())
  {
    const FCesiumGaussianSplatTileRequest& sNext = this->maPendingTiles[0];
    const int32 nExisting = Frame.maTiles.IndexOfByPredicate(
        [&sNext](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mkeyTile == sNext.mkeyTile; });
    if (nExisting == INDEX_NONE)
    {
      Frame.maTiles.Add(sNext);
    }
    else
    {
      Frame.maTiles[nExisting] = sNext;
    }
    Frame.mnRequestSequence = sNext.mnSequence;
  }
  this->appendFrameData(Frame);
}

void FDasTilesQueueGaussianSplat::appendFrameData(FCesiumGaussianSplatFrame& Frame) const
{
  // 沿用稳定的 LOD0 GPU 前缀；此顺序不参与队列的粗层截断判断。
  for (int32 nPass = 0; nPass < 2; ++nPass)
  {
    for (const FCesiumGaussianSplatTileRequest& sTile : Frame.maTiles)
    {
      if (sTile.mbKeepLod0Resident != (nPass == 0))
      {
        continue;
      }
      for (const FCesiumGaussianSplatRenderData& sData : sTile.maPrimitives)
      {
        Frame.maRenderData.Add(sData);
        Frame.maResidentKeys.Add(sData.mkeyComponent);
        Frame.mnResidentSplatCount += sData.mpSplatData->NumSplats;
        if (sData.mbVisible)
        {
          Frame.msetVisibleComponentKeys.Add(sData.mkeyComponent);
        }
      }
    }
  }
}

void FDasTilesQueueGaussianSplat::restoreDiscardedTiles(const FObjectKey& keyTileset)
{
  FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
  if (!pState || !pState->mbEnabled)
  {
    return;
  }
  // 只取一次最新需求；补排不会再次触发粗层截断。
  TSet<FObjectKey> setDiscarded = MoveTemp(pState->msetDiscardedTiles);
  pState->mnRestartSequence = 0;
  for (const FCesiumGaussianSplatTileRequest& sLatest : this->maLatestTiles)
  {
    if (!setDiscarded.Contains(sLatest.mkeyTile))
    {
      continue;
    }
    const bool bPending = this->maPendingTiles.ContainsByPredicate(
        [&sLatest](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mkeyTile == sLatest.mkeyTile; });
    if (!bPending && !this->hasRetainedTile(sLatest))
    {
      this->enqueueRequest(sLatest, false);
    }
  }
}

void FDasTilesQueueGaussianSplat::OnBatchPresented()
{
  this->maPresentedTiles = this->msQueuedFrame.maTiles;
  if (!this->moptActiveTile.IsSet())
  {
    return;
  }
  const FCesiumGaussianSplatTileRequest& sActive = this->moptActiveTile.GetValue();
  const FObjectKey keyTileset(sActive.mpTileset.Get());
  const FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
  if (pState && pState->mnRestartSequence == sActive.mnSequence)
  {
    this->restoreDiscardedTiles(keyTileset);
  }
  this->moptActiveTile.Reset();
}

bool FDasTilesQueueGaussianSplat::IsQueuedBatchNotDeatoryCurrent(UWorld* pWorld) const
{
  for (const FCesiumGaussianSplatTileRequest& sTile : this->msQueuedFrame.maTiles)
  {
    if (!this->isTileRequestValid(sTile, pWorld))
    {
      return false;
    }
  }
  return true;
}

void FDasTilesQueueGaussianSplat::ResetBackgroundBatch()
{
  // 后台重建不能清除仍在显示的前台确认。
  this->msQueuedFrame = FCesiumGaussianSplatFrame();
  if (this->moptActiveTile.IsSet())
  {
    const FCesiumGaussianSplatTileRequest& sActive = this->moptActiveTile.GetValue();
    const FObjectKey keyTileset(sActive.mpTileset.Get());
    FCesiumGaussianSplatQueueState* pState = this->mmapQueueStates.Find(keyTileset);
    const bool bStillNeeded = this->maLatestTiles.ContainsByPredicate(
        [this, &sActive](const FCesiumGaussianSplatTileRequest& sTile) { return this->hasSameTileData(sTile, sActive); });
    if (pState && pState->mbEnabled && bStillNeeded &&
        sActive.mnContentGeneration == pState->mnContentGeneration)
    {
      // 上传或模拟被重置时重试当前项，不重新触发粗层截断。
      this->maPendingTiles.Insert(sActive, 0);
    }
    else if (pState && pState->mnRestartSequence == sActive.mnSequence)
    {
      const FCesiumGaussianSplatTileRequest* pReplacement = this->maPendingTiles.FindByPredicate(
          [&sActive](const FCesiumGaussianSplatTileRequest& sTile) { return sTile.mkeyTile == sActive.mkeyTile; });
      pState->mnRestartSequence = pReplacement ? pReplacement->mnSequence : 0;
      if (!pReplacement)
      {
        this->restoreDiscardedTiles(keyTileset);
      }
    }
    this->moptActiveTile.Reset();
  }
}

void FDasTilesQueueGaussianSplat::ClearPresentedBatch()
{
  // 仅撤销 CPU 呈现快照，不影响等待队列。
  this->maPresentedTiles.Reset();
}

void FDasTilesQueueGaussianSplat::ResetObservedTiles()
{
  // 已消费的任务在前台失效后需要重新观察。
  this->maLatestTiles.Reset();
  this->maPendingTiles.Reset();
  this->mmapQueueStates.Reset();
  this->mbRefreshRequested = true;
}

void FDasTilesQueueGaussianSplat::Reset()
{
  // 世界切换时清空所有 CPU 快照和重启状态。
  this->ResetBackgroundBatch();
  this->maLatestTiles.Reset();
  this->maPendingTiles.Reset();
  this->maPresentedTiles.Reset();
  this->mmapQueueStates.Reset();
  this->moptActiveTile.Reset();
  this->mnNextSequence = 1;
  this->mbRefreshRequested = false;
}
#pragma endregion
