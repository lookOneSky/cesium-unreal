// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#include "CesiumGaussianSplatSubsystem.h"

#include "CesiumRuntime.h"

#include "Engine/Engine.h"
#pragma region das
#include "Misc/App.h"
#if WITH_EDITOR
#include "Editor.h"
#endif
#pragma endregion

namespace {
#pragma region das
// 包围盒计算已交由渲染器处理，此处保留主世界选择逻辑。
#pragma endregion
// Running in a build, there is only one world context at a time. However, in
// play-in-editor, there can be both the editor world context and the
// play-in-editor world context.
//
// We need to choose the "primary world." Technically, it would be best to
// support *all* available world contexts, but considering that we are talking
// about uploading potentially multiple gigabytes of data to the GPU per
// instance, it seems like it might not be wise to be doing it more than once at
// a time unless necessary.
UWorld* GetPrimaryWorld() {
  // Pick the right context provider:
  // - In the editor process (PIE included), GEditor exposes both the editor
  //   world and any active PIE worlds.
  // - In a Standalone-Game child process GEditor is null at runtime
  //   as it's a -game session , so we fall through to GEngine.
  // - In a packaged build the GEditor branch is compiled out entirely and we
  //   reach GEngine the same way.
  const TIndirectArray<FWorldContext>* Contexts = nullptr;
#if WITH_EDITOR
  if (IsValid(GEditor)) {
    Contexts = &GEditor->GetWorldContexts();
  }
#endif
  if (Contexts == nullptr && IsValid(GEngine)) {
    Contexts = &GEngine->GetWorldContexts();
  }

  if (!Contexts || Contexts->IsEmpty()) {
    return nullptr;
  }

  // Prefer the primary PIE instance, then any Game mode world (Standalone or
  // packaged) fall back to the first context (typically the editor world when
  // nothing else is running, so splats still render in the editor viewport).
  UWorld* GameWorld = nullptr;
  for (const FWorldContext& Context : *Contexts) {
    if (Context.bIsPrimaryPIEInstance) {
      return Context.World();
    }
    if (Context.WorldType == EWorldType::Game && !GameWorld) {
      GameWorld = Context.World();
    }
  }
  return GameWorld ? GameWorld : (*Contexts)[0].World();
}
} // namespace

/*static*/ UCesiumGaussianSplatSubsystem* UCesiumGaussianSplatSubsystem::Get() {
  return IsValid(GEngine)
             ? GEngine->GetEngineSubsystem<UCesiumGaussianSplatSubsystem>()
             : nullptr;
}

void UCesiumGaussianSplatSubsystem::Initialize(
    FSubsystemCollectionBase& Collection) {
  // Unreal will call `Tick` on the Class Default Object for this subsystem.
  // Since this is supposed to be a singleton, we prevent this from happening;
  // otherwise, multiple actors will be spawned.
  //
  // Because `Initialize` is never called on the CDO, we can use this as a
  // marker of whether we're in the *true* singleton instance of this subsystem.
  this->_isTickEnabled = true;
#pragma region das
  // 子系统维护组件注册表，由独立渲染器管理高斯点的前后台批次。
  this->mpRenderer = MakeUnique<FCesiumGaussianSplatRenderer>();
#pragma endregion
}

void UCesiumGaussianSplatSubsystem::Deinitialize() {
  this->_isTickEnabled = false;
#pragma region das
  // 在游戏线程显式释放渲染实例，再清空注册表。
  if (this->mpRenderer)
  {
    this->mpRenderer->Shutdown();
    this->mpRenderer.Reset();
  }
  this->SplatComponents.Empty();
#pragma endregion
}

void UCesiumGaussianSplatSubsystem::RegisterSplat(
    UCesiumGltfGaussianSplatComponent* Component) {
  check(Component);
#pragma region das
  // 登记组件，后续 Tick 统一收集数据并提交渲染需求。
  this->SplatComponents.AddUnique(Component);
#pragma endregion
}

void UCesiumGaussianSplatSubsystem::UnregisterSplat(
    UCesiumGltfGaussianSplatComponent* Component) {
  check(Component);
#pragma region das
  // 移除注册信息，后续 Tick 更新渲染批次。
  this->SplatComponents.Remove(Component);
#pragma endregion
}

void UCesiumGaussianSplatSubsystem::RecomputeBounds() {
#pragma region das
  // 请求下一次批次刷新，由渲染器统一重算包围盒并更新数据。
  if (this->mpRenderer)
  {
    this->mpRenderer->RequestRefresh();
  }
}
#pragma endregion

#pragma region das
// 查询渲染器当前画面是否已包含该组件的有效数据。
bool UCesiumGaussianSplatSubsystem::HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const
{
  return this->mpRenderer && this->mpRenderer->HasPresentedSplat(pComponent);
}
#pragma endregion

void UCesiumGaussianSplatSubsystem::Tick(float DeltaTime) {
  if (!this->_isTickEnabled) {
    return;
  }

  UWorld* pWorld = GetPrimaryWorld();

  if (!IsValid(pWorld)) {
#pragma region das
    // 主世界失效时通知渲染器释放显示状态，并移除失效的注册信息。
    if (this->mpRenderer)
    {
      this->mpRenderer->Tick(nullptr, this->SplatComponents);
    }
    this->SplatComponents.Empty();
#pragma endregion
    return;
  }

  // Gaussian splats are purely visual, so we don't need to initialize them if
  // we can't render anything. Besides, the Niagara component will fail to
  // spawn if either of these conditions are false (they are checked in
  // UNiagaraFunctionLibrary::CreateNiagaraSystem).
  if (!FApp::CanEverRender() || pWorld->IsNetMode(NM_DedicatedServer)) {
    return;
  }

#pragma region das
  // 将主世界和已登记组件交给渲染器推进上传、完成检测及前后台切换。
  if (this->mpRenderer)
  {
    this->mpRenderer->Tick(pWorld, this->SplatComponents);
  }
#pragma endregion
}

ETickableTickType UCesiumGaussianSplatSubsystem::GetTickableTickType() const {
  return ETickableTickType::Always;
}

TStatId UCesiumGaussianSplatSubsystem::GetStatId() const {
  RETURN_QUICK_DECLARE_CYCLE_STAT(
      UCesiumGaussianSplatSubsystem,
      STATGROUP_Tickables);
}

bool UCesiumGaussianSplatSubsystem::IsTickableWhenPaused() const {
  return true;
}

bool UCesiumGaussianSplatSubsystem::IsTickableInEditor() const { return true; }

bool UCesiumGaussianSplatSubsystem::IsTickable() const {
  return this->_isTickEnabled;
}

#pragma region das
// 渲染状态重置、刷新和数据接口访问已交由渲染器管理。
#pragma endregion
