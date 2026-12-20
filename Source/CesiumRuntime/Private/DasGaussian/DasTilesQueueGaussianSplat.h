// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#pragma once

#include "CoreMinimal.h"
#include "CesiumGaussianSplatDataInterface.h"
#include "UObject/ObjectKey.h"

class ACesium3DTileset;
class UCesiumGltfComponent;
class UCesiumGltfGaussianSplatComponent;
class UWorld;

// 一个瓦块的 primitive 共用入队顺序，点数据由共享快照保活。
struct FCesiumGaussianSplatTileRequest
{
  TWeakObjectPtr<ACesium3DTileset> mpTileset;
  FObjectKey mkeyTile;
  TArray<FCesiumGaussianSplatRenderData> maPrimitives;
  uint64 mnContentGeneration = 0;
  uint64 mnSequence = 0;
  int32 mnLevel = 0;
  bool mbKeepLod0Resident = false;
};

// 每个 Tileset 独立记录回退起点与等待重新采集的细节。
struct FCesiumGaussianSplatQueueState
{
  TWeakObjectPtr<ACesium3DTileset> mpTileset;
  TSet<FObjectKey> msetDiscardedTiles;
  TOptional<int32> moptLastEnteredLevel;
  uint64 mnContentGeneration = 0;
  uint64 mnRestartSequence = 0;
  bool mbEnabled = false;
};

// 帧和等待队列均保存独立快照，不延长组件或 native Tileset 生命周期。
struct FCesiumGaussianSplatFrame
{
  TArray<FCesiumGaussianSplatTileRequest> maTiles;
  TArray<FCesiumGaussianSplatRenderData> maRenderData;
  TArray<FObjectKey> maResidentKeys;
  TSet<FObjectKey> msetVisibleComponentKeys;
  uint64 mnRequestSequence = 0;
  int32 mnResidentSplatCount = 0;
};

// 在 CPU 管理高斯瓦块队列，GPU 批次交接由渲染器推进。
class FDasTilesQueueGaussianSplat
{
public:
  // 采集本帧需求并生成待提交快照，返回是否需要刷新批次。
  bool UpdateTilesToFrame(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components, bool bBatchInFlight, FCesiumGaussianSplatFrame& Frame);
  // 提交和呈现分别固定快照、推进等待项。
  void OnBatchSubmitted(const FCesiumGaussianSplatFrame& Frame);
  void OnBatchPresented();
  // 后台重建时保留仍在显示的覆盖。
  void ResetBackgroundBatch();
  void ClearPresentedBatch();
  // 前台失效后重新观察需求，完整重置用于世界切换。
  void ResetObservedTiles();
  void Reset();
  // 旧内容代次的完成批次不得恢复画面。
  bool IsQueuedBatchNotDeatoryCurrent(UWorld* pWorld) const;

private:
  void collectFrame(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components, FCesiumGaussianSplatFrame& Frame) const;
  int32 getTileLevel(const UCesiumGltfComponent& Gltf, const ACesium3DTileset& Tileset) const;
  bool hasSameTileData(const FCesiumGaussianSplatTileRequest& Left, const FCesiumGaussianSplatTileRequest& Right) const;
  bool hasRetainedTile(const FCesiumGaussianSplatTileRequest& Request) const;
  bool isTileRequestValid(const FCesiumGaussianSplatTileRequest& Request, UWorld* pWorld) const;
  void refreshQueue(FCesiumGaussianSplatFrame& Frame, UWorld* pWorld);
  void enqueueRequest(FCesiumGaussianSplatTileRequest Request, bool bCheckCoarserLevel);
  void buildBatchFrame(FCesiumGaussianSplatFrame& Frame, bool bBatchInFlight) const;
  void appendFrameData(FCesiumGaussianSplatFrame& Frame) const;
  void restoreDiscardedTiles(const FObjectKey& keyTileset);

  // 等待项可截断，正在上传和前台覆盖分别保留独立快照。
  TArray<FCesiumGaussianSplatTileRequest> maLatestTiles;
  TArray<FCesiumGaussianSplatTileRequest> maPendingTiles;
  // 已提交帧同时保留原始瓦块和筛选后的上传快照。
  FCesiumGaussianSplatFrame msQueuedFrame;
  TArray<FCesiumGaussianSplatTileRequest> maPresentedTiles;
  TMap<FObjectKey, FCesiumGaussianSplatQueueState> mmapQueueStates;
  TOptional<FCesiumGaussianSplatTileRequest> moptActiveTile;
  uint64 mnNextSequence = 1;

  // CPU 队列产生的刷新请求由下一次 UpdateTilesToFrame 交给渲染器。
  bool mbRefreshRequested = false;
};
#pragma endregion
