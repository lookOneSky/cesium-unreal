// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "NiagaraComponent.h"

#include "CesiumGaussianSplatNiagaraComponent.generated.h"

/** 初始化每个新代理的渲染开关，避免后台重建代理时短暂显示。 */
UCLASS(Transient)
class UCesiumGaussianSplatNiagaraComponent : public UNiagaraComponent
{
  GENERATED_BODY()

public:
  // 新代理加入场景前同步渲染开关，避免后台批次因代理重建而短暂显示。
  virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
  // 保证帧末代理重建仍在游戏线程执行，以同步渲染开关。
  virtual bool RequiresGameThreadEndOfFrameRecreate() const override;
};
#pragma endregion
