// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "CoreMinimal.h"
#include "PrimitiveComponentId.h"
#include "RHIResources.h"

class FDasGaussianSplatCompletionExam;
class FCesiumGaussianSplatDepthRenderer;
class FSceneInterface;
struct FCesiumGaussianSplatSelection;
struct FNiagaraDataInterfaceProxyCesiumGaussianSplats;

// 快照只持有 RHI 强引用，不保留 UObject 或 Niagara 粒子输出的裸指针。
struct FCesiumGaussianSplatDepthSnapshot
{
  const FNiagaraDataInterfaceProxyCesiumGaussianSplats* mpOwner = nullptr;
  TSharedPtr<FDasGaussianSplatCompletionExam, ESPMode::ThreadSafe> mpCompletion;
  // 与颜色输出同一模拟帧的预算选择，独立持有 GPU 缓冲区。
  TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe> mpSelection;
  FBufferRHIRef maBuffers[6];
  FShaderResourceViewRHIRef maViews[6];
  FMatrix44f mLocalToWorld = FMatrix44f::Identity;
  FMatrix44f mWorldToLocal = FMatrix44f::Identity;
  FBox msBounds = FBox(ForceInit);
  FPrimitiveComponentId msPrimitiveId;
  uint64 mnInstanceId = 0;
  uint64 mnVersion = 0;
  uint32 mnSplatCount = 0;
};

// 仅在前台交接时发布输入；后台上传和完成检测不能使批次进入拾取路径。
class FCesiumGaussianSplatDepthBatch
{
public:
  static void PublishPresented(const FSceneInterface* pScene, FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy, uint64 nInstanceId, uint64 nVersion, int32 iSplatCount, const FMatrix44f& mLocalToWorld, const FBox& sBounds, FPrimitiveComponentId sPrimitiveId);
  static void RemovePresented(const FSceneInterface* pScene, uint64 nInstanceId, uint64 nVersion);
  // 在 DI 缓冲区释放时撤销同一代理的发布，避免重置期间继续拾取旧点。
  static void RemoveProxy_RenderThread(const FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy);
  // 仅刷新已呈现代理的选择；空选择清除旧帧拾取，保留前台输入。
  static void UpdateSelection_RenderThread(const FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy, const TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe>& pSelection);

private:
  friend class FCesiumGaussianSplatDepthRenderer;

  // 仅向深度绘制提供已完成的只读快照，保持资源存活至 Pass 执行结束。
  static TSharedPtr<const FCesiumGaussianSplatDepthSnapshot, ESPMode::ThreadSafe> GetPresented_RenderThread(const FSceneInterface* pScene);
};
#pragma endregion
