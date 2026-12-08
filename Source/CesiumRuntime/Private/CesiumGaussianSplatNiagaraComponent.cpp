// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "CesiumGaussianSplatNiagaraComponent.h"

#include "NiagaraSceneProxy.h"
#include "Runtime/Launch/Resources/Version.h"

FPrimitiveSceneProxy* UCesiumGaussianSplatNiagaraComponent::CreateSceneProxy()
{
  check(IsInGameThread());
  FNiagaraSceneProxy* pProxy = static_cast<FNiagaraSceneProxy*>(Super::CreateSceneProxy());
  if (pProxy)
  {
    // 在代理加入场景前同步状态，后台即使重建代理也不会误绘制。
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
    pProxy->SetRenderingEnabled_GT(this->GetRenderingEnabled());
#else
    pProxy->SetRenderingEnabled(this->GetRenderingEnabled());
#endif
  }
  return pProxy;
}

bool UCesiumGaussianSplatNiagaraComponent::RequiresGameThreadEndOfFrameRecreate() const
{
  // UE 5.8 的代理开关必须在游戏线程同步，运行时重建也保持此约束。
  return true;
}
#pragma endregion
