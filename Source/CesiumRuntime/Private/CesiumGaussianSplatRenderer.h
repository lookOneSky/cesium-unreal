// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "DasTilesQueueGaussianSplat.h"
#include "CoreMinimal.h"
#include "RenderCommandFence.h"
#include "UObject/ObjectKey.h"
#include <optional>

class ACesiumGaussianSplatActor;
class UCesiumGaussianSplatDataInterface;
class UCesiumGltfGaussianSplatComponent;
class UNiagaraComponent;
class USceneComponent;
class UWorld;

// 后台批次仅在准备和退役期间持有运行实例。
enum class ECesiumGaussianSplatBatchState : uint8
{
  Idle, // 空闲，等待新的刷新需求。
  Initializing, // 等待实例激活、编译和运行条件就绪。
  Uploading, // 等待原始点数据上传命令完成。
  WaitingForGPU, // 等待本批 GPU 模拟和输出完整性确认。
  Retiring // 等待旧实例的释放命令完成。
};

// 渲染已注册的高斯点，组件注册表和世界选择由子系统管理。
class FCesiumGaussianSplatRenderer
{
public:
  FCesiumGaussianSplatRenderer();
  ~FCesiumGaussianSplatRenderer();

  // 收集当前世界的驻留及可见组件，推进后台准备和前台显示。
  void Tick(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components);
  // 记录刷新需求，正在提交的后台批次继续保持原版本。
  void RequestRefresh();
  // 在游戏线程显式释放世界对象并重置批次状态。
  void Shutdown();
  // 查询组件是否属于当前有效且已完成 GPU 模拟的显示批次。
  bool HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const;

private:
  // 推进上传和呈现，输入快照由队列统一准备。
  void updateBatch(UWorld* pWorld, FCesiumGaussianSplatFrame& Frame);
  FBox calculateBounds(const TArray<FCesiumGaussianSplatRenderData>& RenderData) const;
  // 世界切换时重建运行状态，前后台组件分开准备和显示。
  void initializeForWorld(UWorld& InWorld);
  bool initializeNiagaraComponents(ACesiumGaussianSplatActor& Actor, USceneComponent& SceneComponent);
  void resetPresentation();
  void resetBackgroundBatch();
  void retireBackground();
  void clearPresentedBatch();
  // 同步代理的绘制开关，并分别核对前后台批次的实例及完成状态。
  bool setComponentRenderingEnabled(UNiagaraComponent* pComponent, bool bEnabled) const;
  bool isPresentedBatchValid(UWorld* pWorld) const;
  bool isBackgroundReadyForPresentation(UWorld* pWorld) const;
  UCesiumGaussianSplatDataInterface* getDataInterface() const;

  // 世界和 Actor 持有这些对象，缓存只保存弱引用。
  TWeakObjectPtr<UNiagaraComponent> mpBackgroundNiagaraComponent;
  TWeakObjectPtr<UNiagaraComponent> mpPresentedNiagaraComponent;
  TWeakObjectPtr<ACesiumGaussianSplatActor> mpNiagaraActor;
  TWeakObjectPtr<UWorld> mpLastCreatedWorld;
  // The depth batch uses the raw input count. Niagara uses the frozen simulation slot count.
  int32 mnSplatCount = 0;
  int32 mnQueuedSimulationSlotCount = 0;

  // 瓦块排序、截断和补排集中在独立队列中。
  FDasTilesQueueGaussianSplat msTilesQueue;

  // 新需求只更新最新快照，不改写已经提交的批次。
  TArray<FObjectKey> maLatestResidentComponents;
  TSet<FObjectKey> msetLatestVisibleComponents;
  int32 mnLatestSplatCount = 0;
  int32 mnLatestSimulationSlotCount = 0;
  // 提交批次和前台显示分别保存组件可见性及边界。
  TArray<FObjectKey> maQueuedResidentComponents;
  TSet<FObjectKey> msetQueuedVisibleComponents;
  TSet<FObjectKey> msetPresentedVisibleComponents;
  FBox msQueuedBounds = FBox(ForceInit);
  FBox msPresentedBounds = FBox(ForceInit);
  // 分别核对前后台实例，并记录请求完成检测时的模拟帧号。
  TOptional<uint64> moptSystemInstanceId;
  TOptional<uint64> moptPresentedSystemInstanceId;
  TOptional<int32> moptTickBeforePresentation;
  // 用独立版本区分最新需求、已提交批次和已呈现批次。
  uint64 mnRefreshVersion = 1;
  uint64 mnQueuedVersion = 0;
  uint64 mnPresentedVersion = 0;
  ECesiumGaussianSplatBatchState meBatchState = ECesiumGaussianSplatBatchState::Idle;
  // 上一批次的释放命令执行完成后，组件才能复用。
  std::optional<FRenderCommandFence> moptRetirementFence;

  // 两个组件使用同一系统资源，各自持有独立的数据接口。
  static constexpr TCHAR NiagaraSystemAssetPath[] = TEXT(
      "/Script/Niagara.NiagaraSystem'/CesiumForUnreal/GaussianSplatting/GaussianSplatSystem.GaussianSplatSystem'");
};
#pragma endregion
