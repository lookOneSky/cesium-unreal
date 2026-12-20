// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#pragma region das
#include "DasGaussian/CesiumGaussianSplatRenderer.h"
#pragma endregion

#include "NiagaraComponent.h"
#include "NiagaraSystem.h"

#include "Subsystems/EngineSubsystem.h"

#include "CesiumGaussianSplatDataInterface.h"
#include "CesiumGltfGaussianSplatComponent.h"

#include "CesiumGaussianSplatSubsystem.generated.h"

#pragma region das
/** 持有同一世界的前后台 Niagara 组件。 */
#pragma endregion
UCLASS(Transient)
class ACesiumGaussianSplatActor : public AActor {
  GENERATED_BODY()
};

UCLASS()
class UCesiumGaussianSplatSubsystem : public UEngineSubsystem,
                                      public FTickableGameObject {
  GENERATED_BODY()

public:
  /**
   * Gets the active UCesiumGaussianSplatSubsystem instance.
   */
  static UCesiumGaussianSplatSubsystem* Get();

  virtual void Initialize(FSubsystemCollectionBase& Collection) override;
  virtual void Deinitialize() override;

  /**
   * Registers a splat component with the splat subsystem, adding it to the list
   * of splat components to render.
   */
  void RegisterSplat(UCesiumGltfGaussianSplatComponent* Component);

  /**
   * Unregisters a splat component so that it is no longer rendered.
   */
  void UnregisterSplat(UCesiumGltfGaussianSplatComponent* Component);

#pragma region das
  // 查询当前 Niagara 实例是否已使用该组件的数据完成模拟。
  bool HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const;
#pragma endregion

  /**
   * Recomputes the bounds of the Niagara system that renders the splats. This
   * should be called when the transforms of any of the registered components
   * changes.
   */
  void RecomputeBounds();

  virtual void Tick(float DeltaTime) override;
  virtual ETickableTickType GetTickableTickType() const override;
  virtual TStatId GetStatId() const override;
  virtual bool IsTickableWhenPaused() const override;
  virtual bool IsTickableInEditor() const override;
  virtual bool IsTickable() const override;

  /**
   * The currently registered splat components.
   */
  TArray<const UCesiumGltfGaussianSplatComponent*> SplatComponents;

private:
#pragma region das
  // 渲染器管理渲染状态，子系统保留组件注册表。
  TUniquePtr<FCesiumGaussianSplatRenderer> mpRenderer;
#pragma endregion
  bool _isTickEnabled = false;
};
