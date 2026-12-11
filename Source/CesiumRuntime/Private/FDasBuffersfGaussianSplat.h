// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "CoreMinimal.h"
#include "RenderCommandFence.h"
#include "Templates/Function.h"
#include <optional>

class ACesiumGaussianSplatActor;
class UCesiumGaussianSplatDataInterface;
class UNiagaraComponent;
class USceneComponent;
class UWorld;

// 后台就绪时借出本次游戏线程 Tick 可用的数据接口和实例 ID。
struct FDasGaussianSplatBackgroundTarget
{
  UCesiumGaussianSplatDataInterface* mpDataInterface = nullptr;
  uint64 mnSystemInstanceId = 0;
};

// 管理前后台 Niagara 批次，后台完整就绪后才交接显示。
class FDasBuffersfGaussianSplat
{
public:
  enum class EPrepareResult : uint8
  {
    Ready,
    Reinitialized,
    PresentationLost,
    Unavailable
  };

  enum class EUpdateRequest : uint8
  {
    None,
    Submit,
    Clear
  };

  enum class EUpdateResult : uint8
  {
    NoChange,
    ReadyToSubmit,
    Presented,
    Discarded,
    Cleared
  };

  FDasBuffersfGaussianSplat();
  FDasBuffersfGaussianSplat(const FDasBuffersfGaussianSplat&) = delete;
  FDasBuffersfGaussianSplat& operator=(const FDasBuffersfGaussianSplat&) = delete;

  EPrepareResult PrepareForSubmission(UWorld* pWorld);
  bool IsBatchPreparing() const;
  // 推进后台状态，仅在 ReadyToSubmit 时提供可写目标。
  EUpdateResult CheckBufferState(EUpdateRequest eRequest, TFunctionRef<bool()> IsBatchCurrent, FDasGaussianSplatBackgroundTarget& OutTarget);
  // 数据接口接单后，在同一次 Tick 确认后台批次。
  void OnUploadSubmitted(uint64 nSystemInstanceId, int32 iSplatCount, int32 iSimulationSlotCount, const FBox& Bounds);
  bool HasValidPresentation(UWorld* pWorld) const;
  void Shutdown();

private:
  enum class EBatchState : uint8
  {
    Idle,
    Initializing,
    Uploading,
    WaitingForGPU,
    Retiring
  };

  bool tryActivateBackground();
  void presentBackgroundBatch(UWorld* pWorld, UCesiumGaussianSplatDataInterface& DataInterface);
  void initializeForWorld(UWorld& InWorld);
  bool initializeNiagaraComponents(ACesiumGaussianSplatActor& Actor, USceneComponent& SceneComponent);
  void resetPresentation();
  void resetBackgroundBatch();
  void retireBackground();
  void clearPresentedBatch();
  bool setComponentRenderingEnabled(UNiagaraComponent* pComponent, bool bEnabled) const;
  bool isBackgroundReadyForPresentation(UWorld* pWorld) const;
  UCesiumGaussianSplatDataInterface* getBackgroundDataInterface() const;

  // 世界和 Actor 持有这些对象，缓存只保存弱引用。
  TWeakObjectPtr<UNiagaraComponent> mpBackgroundNiagaraComponent;
  TWeakObjectPtr<UNiagaraComponent> mpPresentedNiagaraComponent;
  TWeakObjectPtr<ACesiumGaussianSplatActor> mpNiagaraActor;
  TWeakObjectPtr<UWorld> mpLastCreatedWorld;
  // The depth batch uses the raw input count. Niagara uses the frozen simulation slot count.
  int32 mnSplatCount = 0;
  int32 mnQueuedSimulationSlotCount = 0;

  // 固定后台实例和深度发布的边界。
  FBox msQueuedBounds = FBox(ForceInit);
  // 分别核对前后台实例，并记录请求完成检测时的模拟帧号。
  TOptional<uint64> moptSystemInstanceId;
  TOptional<uint64> moptPresentedSystemInstanceId;
  TOptional<int32> moptTickBeforePresentation;
  // 用递增编号匹配深度发布与撤销，重建缓冲时继续递增。
  uint64 mnPublishedRevision = 0;
  EBatchState meBatchState = EBatchState::Idle;
  // 上一批次的释放命令执行完成后，组件才能复用。
  std::optional<FRenderCommandFence> moptRetirementFence;

  // 两个组件使用同一系统资源，各自持有独立的数据接口。
  static constexpr TCHAR NiagaraSystemAssetPath[] = TEXT(
      "/Script/Niagara.NiagaraSystem'/CesiumForUnreal/GaussianSplatting/GaussianSplatSystem.GaussianSplatSystem'");
};
#pragma endregion
