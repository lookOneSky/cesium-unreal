// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "CoreMinimal.h"
#include "RenderGraphFwd.h"
#include "RenderGraphResources.h"

class FSceneViewFamily;
struct FNiagaraDataInterfaceSetShaderParametersContext;
struct FNiagaraDataInterfaceProxyCesiumGaussianSplats;

// 每次模拟独立持有选中集合，不能被后台或后续帧覆盖。
struct FCesiumGaussianSplatSelection
{
  TRefCountPtr<FRDGPooledBuffer> mpSelectedMask;
  TRefCountPtr<FRDGPooledBuffer> mpProjectedSprites;
  TRefCountPtr<FRDGPooledBuffer> mpSelectedIndices;
  TRefCountPtr<FRDGPooledBuffer> mpDrawIndirectArgs;
  FMatrix44f mLocalToWorld = FMatrix44f::Identity;
  const FSceneViewFamily* mpViewFamily = nullptr;
  uint64 mnSystemInstanceId = 0;
  int32 mnEngineTickCount = INDEX_NONE;
  uint32 mnSplatCount = 0;
};

// 在 Niagara 写粒子属性之前确定本帧可见点及渲染预算。
class FDasGaussianSplatSortAndNumCulling
{
public:
  static int32 GetSimulationSlotCount(int32 iSplatCount);
  static TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe> BuildSelection(const FNiagaraDataInterfaceSetShaderParametersContext& Context, const FNiagaraDataInterfaceProxyCesiumGaussianSplats& Proxy, FRDGBufferSRVRef& OutSelectedMask, FRDGBufferSRVRef& OutProjectedSprites, FRDGBufferSRVRef& OutSelectedIndices, FRDGBufferSRVRef& OutSelectionCount);

private:
  static void QueueDebugReadback(const FNiagaraDataInterfaceSetShaderParametersContext& Context, FRDGBufferRef pDrawArgs, uint32 nSplatCount, uint32 nMaxSelectedCount);
};
#pragma endregion
