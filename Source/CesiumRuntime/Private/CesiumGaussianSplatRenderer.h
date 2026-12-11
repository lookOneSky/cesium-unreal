// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "Containers/ArrayView.h"
#include "DasTilesQueueGaussianSplat.h"
#include "FDasBuffersfGaussianSplat.h"
#include "UObject/ObjectKey.h"

class UCesiumGltfGaussianSplatComponent;
class UWorld;

// 准备并提交已注册的高斯点数据，组件注册表和世界选择由子系统管理。
class FCesiumGaussianSplatRenderer
{
public:
  FCesiumGaussianSplatRenderer();
  ~FCesiumGaussianSplatRenderer();
  FCesiumGaussianSplatRenderer(const FCesiumGaussianSplatRenderer&) = delete;
  FCesiumGaussianSplatRenderer& operator=(const FCesiumGaussianSplatRenderer&) = delete;

  // 从瓦块队列准备当前帧，向就绪的后台提交上传。
  void Tick(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components);
  // 记录刷新需求，正在提交的后台批次继续保持原版本。
  void RequestRefresh();
  // 在游戏线程显式释放世界对象并重置批次状态。
  void Shutdown();
  // 查询组件是否属于当前有效且已完成 GPU 模拟的显示批次。
  bool HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const;

private:
  // 按需初始化，并恢复世界或显示状态失效后的提交状态。
  bool prepareForSubmission(UWorld* pWorld);
  void updateSubmissionRequest(const FCesiumGaussianSplatFrame& Frame, int32 iSimulationSlotCount);
  bool submitToGPUBuffer(UWorld* pWorld, const FCesiumGaussianSplatFrame& Frame, int32 iSimulationSlotCount, const FDasGaussianSplatBackgroundTarget& Target);
  // 分别处理批次呈现、丢弃和清空后的状态收尾。
  void onBatchPresented(FCesiumGaussianSplatFrame& Frame);
  void onBatchDiscarded();
  void onBatchCleared(uint64 nRequestVersion);
  void resetSubmissionState();

  FDasTilesQueueGaussianSplat msTilesQueue;
  FDasBuffersfGaussianSplat msBuffers;

  // 最新需求与提交版本单独跟踪，等后台时继续接收刷新。
  TArray<FObjectKey> maLatestResidentComponents;
  TSet<FObjectKey> msetLatestVisibleComponents;
  int32 mnLatestSplatCount = 0;
  int32 mnLatestSimulationSlotCount = 0;
  uint64 mnRefreshVersion = 1;
  uint64 mnSubmittedVersion = 0;
  uint64 mnPresentedVersion = 0;
  TSet<FObjectKey> msetPresentedVisibleComponents;
};
#pragma endregion
