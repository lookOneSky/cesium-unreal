// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "CesiumGaussianSplatRenderer.h"

#include "CesiumGaussianSplatCulling.h"
#include "CesiumGaussianSplatDataInterface.h"
#include "CesiumGaussianSplatDepthBatch.h"
#include "CesiumGaussianSplatNiagaraComponent.h"
#include "CesiumGaussianSplatSubsystem.h"
#include "CesiumGltfGaussianSplatComponent.h"
#include "CesiumRuntime.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSceneProxy.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "RHIGlobals.h"
#include "Runtime/Launch/Resources/Version.h"

FCesiumGaussianSplatRenderer::FCesiumGaussianSplatRenderer() = default;
FCesiumGaussianSplatRenderer::~FCesiumGaussianSplatRenderer() = default;

void FCesiumGaussianSplatRenderer::Tick(UWorld* pWorld, TConstArrayView<const UCesiumGltfGaussianSplatComponent*> Components)
{
  // 世界失效时释放运行对象；世界切换或运行对象失效时重新初始化。
  if (!IsValid(pWorld))
  {
    this->Shutdown();
    return;
  }
  if (pWorld != this->mpLastCreatedWorld.Get() || !this->mpNiagaraActor.IsValid() ||
      !this->mpBackgroundNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent.IsValid())
  {
    this->initializeForWorld(*pWorld);
  }
  if (!this->mpBackgroundNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent.IsValid())
  {
    return;
  }
  this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
  // 前台重建后重新观察需求，避免已消费的任务无法恢复。
  if (this->moptPresentedSystemInstanceId.IsSet() && !this->isPresentedBatchValid(pWorld))
  {
    this->clearPresentedBatch();
    this->msTilesQueue.ResetObservedTiles();
    ++this->mnRefreshVersion;
  }
  FCesiumGaussianSplatFrame sFrame;
  const bool bBatchInFlight = this->meBatchState == ECesiumGaussianSplatBatchState::Uploading ||
      this->meBatchState == ECesiumGaussianSplatBatchState::WaitingForGPU;
  if (this->msTilesQueue.Update(pWorld, Components, bBatchInFlight, sFrame))
  {
    this->RequestRefresh();
  }
  this->updateBatch(pWorld, sFrame);
}

void FCesiumGaussianSplatRenderer::RequestRefresh()
{
  // 内部实例重建不额外产生外部刷新需求。
  ++this->mnRefreshVersion;
}

void FCesiumGaussianSplatRenderer::Shutdown()
{
  // UObject 在游戏线程显式释放，不放入 C++ 析构函数。
  check(IsInGameThread());
  // 退出时可能跳过 Actor 销毁，仍须先释放渲染线程发布的 RHI 引用。
  if (this->mpLastCreatedWorld.IsValid() && this->moptPresentedSystemInstanceId.IsSet())
  {
    FCesiumGaussianSplatDepthBatch::RemovePresented(this->mpLastCreatedWorld->Scene,
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPresentedVersion);
  }
  if (!IsEngineExitRequested() && this->mpNiagaraActor.IsValid())
  {
    this->mpNiagaraActor->Destroy();
  }
  this->resetPresentation();
  this->mpBackgroundNiagaraComponent.Reset();
  this->mpPresentedNiagaraComponent.Reset();
  this->mpNiagaraActor.Reset();
  this->mpLastCreatedWorld.Reset();
}

void FCesiumGaussianSplatRenderer::updateBatch(UWorld* pWorld, FCesiumGaussianSplatFrame& Frame)
{
  // 只记录最新需求，已经提交的后台批次保持不变。
  const int32 iSimulationSlotCount = FCesiumGaussianSplatCulling::GetSimulationSlotCount(Frame.mnResidentSplatCount);
  if (Frame.maResidentKeys != this->maLatestResidentComponents || Frame.mnResidentSplatCount != this->mnLatestSplatCount ||
      iSimulationSlotCount != this->mnLatestSimulationSlotCount ||
      Frame.msetVisibleComponentKeys.Num() != this->msetLatestVisibleComponents.Num() ||
      !Frame.msetVisibleComponentKeys.Includes(this->msetLatestVisibleComponents))
  {
    this->maLatestResidentComponents = Frame.maResidentKeys;
    this->msetLatestVisibleComponents = Frame.msetVisibleComponentKeys;
    this->mnLatestSplatCount = Frame.mnResidentSplatCount;
    this->mnLatestSimulationSlotCount = iSimulationSlotCount;
    ++this->mnRefreshVersion;
  }
  // 先等待旧实例的渲染资源释放，再复用后台组件。
  if (this->meBatchState == ECesiumGaussianSplatBatchState::Retiring)
  {
    if (this->moptRetirementFence && !this->moptRetirementFence->IsFenceComplete())
    {
      return;
    }
    this->moptRetirementFence.reset();
    this->meBatchState = ECesiumGaussianSplatBatchState::Idle;
  }
  // 只在需求版本变化时准备新批次，空需求直接释放显示数据。
  if (this->meBatchState == ECesiumGaussianSplatBatchState::Idle)
  {
    if (this->mnRefreshVersion == this->mnPresentedVersion)
    {
      return;
    }
    if (Frame.mnResidentSplatCount == 0)
    {
      // 空批次不需要创建 GPU 实例，直接释放前后台数据。
      this->clearPresentedBatch();
      this->mnPresentedVersion = this->mnRefreshVersion;
      this->retireBackground();
      return;
    }
    this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
    this->mpBackgroundNiagaraComponent->SetPaused(false);
    this->mpBackgroundNiagaraComponent->SetVariableInt(FName(TEXT("SplatCount")), 0);
    this->meBatchState = ECesiumGaussianSplatBatchState::Initializing;
  }

  // 只有正在准备的后台批次可恢复激活，闲置和退役状态不会重建显存。
  if (this->meBatchState == ECesiumGaussianSplatBatchState::Initializing)
  {
    if (Frame.mnResidentSplatCount == 0)
    {
      this->clearPresentedBatch();
      this->mnPresentedVersion = this->mnRefreshVersion;
      this->retireBackground();
      return;
    }
    static const IConsoleVariable* pAllowGPUParticles =
        IConsoleManager::Get().FindConsoleVariable(TEXT("fx.NiagaraAllowGPUParticles"));
    static const IConsoleVariable* pAllowComputeShaders =
        IConsoleManager::Get().FindConsoleVariable(TEXT("fx.NiagaraAllowComputeShaders"));
    if (!this->mpBackgroundNiagaraComponent->IsActive())
    {
      UNiagaraSystem* pSystem = this->mpBackgroundNiagaraComponent->GetAsset();
      if (!this->mpBackgroundNiagaraComponent->IsRegistered() || !pAllowGPUParticles || pAllowGPUParticles->GetInt() == 0 ||
          !pAllowComputeShaders || pAllowComputeShaders->GetInt() == 0 || !GRHISupportsDrawIndirect ||
          !IsValid(pSystem) || !this->mpBackgroundNiagaraComponent->IsWorldReadyToRun())
      {
        return;
      }
      // 由 Activate 推进按需编译和未就绪重试，后台继续禁绘。
      this->mpBackgroundNiagaraComponent->Activate();
    }
  }

  UCesiumGaussianSplatDataInterface* pDataInterface = this->getDataInterface();
  const auto pController = this->mpBackgroundNiagaraComponent->GetSystemInstanceController();
  if (!pDataInterface || !pController.IsValid() || !pController->IsValid() || !this->mpBackgroundNiagaraComponent->IsActive())
  {
    if (this->meBatchState != ECesiumGaussianSplatBatchState::Initializing)
    {
      this->retireBackground();
    }
    return;
  }
  const FNiagaraSystemInstance* pInstance = pController->GetSystemInstance_Unsafe();
  if (this->meBatchState != ECesiumGaussianSplatBatchState::Initializing &&
      (!this->moptSystemInstanceId.IsSet() || this->moptSystemInstanceId.GetValue() != pInstance->GetId() ||
       pDataInterface->AreSplatsDirty()))
  {
    // 同 ID 重置也可能重建 DI；丢弃已失效的后台确认，再按最新需求重试。
    this->retireBackground();
    return;
  }

  if (this->meBatchState == ECesiumGaussianSplatBatchState::Initializing)
  {
    pDataInterface->MarkDirty();
    // 提交成功后固定组件、边界和版本，暂停模拟直到上传完成。
    if (pDataInterface->QueueUpdateForWorld(pWorld, Frame.maRenderData, Frame.mnResidentSplatCount, iSimulationSlotCount))
    {
      this->msTilesQueue.OnBatchSubmitted(Frame);
      this->maQueuedResidentComponents = MoveTemp(Frame.maResidentKeys);
      this->msetQueuedVisibleComponents = MoveTemp(Frame.msetVisibleComponentKeys);
      this->msQueuedBounds = this->calculateBounds(Frame.maRenderData);
      this->moptSystemInstanceId = pInstance->GetId();
      this->mnQueuedVersion = this->mnRefreshVersion;
      this->mnSplatCount = Frame.mnResidentSplatCount;
      this->mnQueuedSimulationSlotCount = iSimulationSlotCount;
      // 记录 GPU 选择前的完整输入，实例 ID 用于对照选择日志。
      UE_LOG(LogCesium, Log, TEXT("Gaussian splat batch submitted: Instance=%llu Tiles=%d SubmittedSplats=%d NiagaraSlots=%d"),
          this->moptSystemInstanceId.GetValue(), Frame.maTiles.Num(), Frame.mnResidentSplatCount, iSimulationSlotCount);
      this->mpBackgroundNiagaraComponent->SetSystemFixedBounds(this->msQueuedBounds);
      this->mpBackgroundNiagaraComponent->SetPaused(true);
      this->meBatchState = ECesiumGaussianSplatBatchState::Uploading;
    }
    return;
  }
  // 上传完成并确认后台禁绘后，恢复模拟并绑定本批次的完成检测。
  if (this->meBatchState == ECesiumGaussianSplatBatchState::Uploading)
  {
    if (!pDataInterface->IsUpdatingForWorld(pWorld) &&
        this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false))
    {
      this->mpBackgroundNiagaraComponent->SetVariableInt(FName(TEXT("SplatCount")), this->mnQueuedSimulationSlotCount);
      this->mpBackgroundNiagaraComponent->SetPaused(false);
      this->moptTickBeforePresentation = pInstance->GetTickCount();
      pDataInterface->RequestCompletionCheck(pWorld, pInstance->GetId(), pInstance->GetTickCount());
      this->meBatchState = ECesiumGaussianSplatBatchState::WaitingForGPU;
    }
    return;
  }
  if (this->meBatchState == ECesiumGaussianSplatBatchState::WaitingForGPU &&
      this->isBackgroundReadyForPresentation(pWorld))
  {
    if (!this->msTilesQueue.IsQueuedBatchCurrent(pWorld))
    {
      // Tileset 重载后的旧完成回调不得恢复旧画面或确认新组件。
      this->retireBackground();
      ++this->mnRefreshVersion;
      return;
    }
    // 同帧交接完整画面，前台继续模拟相机相关属性，不再接收上传。
    this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), true);
    this->setComponentRenderingEnabled(this->mpPresentedNiagaraComponent.Get(), false);
    Swap(this->mpBackgroundNiagaraComponent, this->mpPresentedNiagaraComponent);
    this->msetPresentedVisibleComponents = this->msetQueuedVisibleComponents;
    this->msPresentedBounds = this->msQueuedBounds;
    this->moptPresentedSystemInstanceId = this->moptSystemInstanceId;
    this->mnPresentedVersion = this->mnQueuedVersion;
    // 仅发布已完成并交接到前台的输入；渲染线程自行取得 RHI 强引用。
    if (this->mpPresentedNiagaraComponent.IsValid())
    {
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
      const FPrimitiveComponentId sPrimitiveId = this->mpPresentedNiagaraComponent->GetPrimitiveSceneId();
#else
      const FPrimitiveComponentId sPrimitiveId = this->mpPresentedNiagaraComponent->ComponentId;
#endif
      FCesiumGaussianSplatDepthBatch::PublishPresented(pWorld->Scene,
          static_cast<FNiagaraDataInterfaceProxyCesiumGaussianSplats*>(pDataInterface->GetProxy()), this->moptPresentedSystemInstanceId.GetValue(),
          this->mnPresentedVersion, this->mnSplatCount, FMatrix44f(this->mpPresentedNiagaraComponent->GetComponentTransform().ToMatrixWithScale()),
          this->msPresentedBounds, sPrimitiveId);
    }
    this->msTilesQueue.OnBatchPresented();
    this->retireBackground();
  }
}

FBox FCesiumGaussianSplatRenderer::calculateBounds(
    const TArray<FCesiumGaussianSplatRenderData>& RenderData) const
{
  FBox Bounds(ForceInit);
  for (const FCesiumGaussianSplatRenderData& sData : RenderData) {
    const FBox& ActorBounds = sData.mpSplatData->Bounds;
    // 解码器直接填写 Min/Max；构造有效盒后再变换，涵盖旋转后的八个角。
    Bounds += FBox(ActorBounds.Min, ActorBounds.Max).TransformBy(sData.msComponentToWorld);
  }
  return Bounds.IsValid ? Bounds.ExpandBy(1.0) : FBox(FVector(-1.0), FVector(1.0));
}

bool FCesiumGaussianSplatRenderer::HasPresentedSplat(const UCesiumGltfGaussianSplatComponent* pComponent) const
{
  // 组件必须属于当前显示集合，且前台实例和本批 GPU 完成状态仍有效。
  if (!pComponent || !this->mpPresentedNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent->IsActive() ||
      !this->msetPresentedVisibleComponents.Contains(FObjectKey(pComponent)))
  {
    return false;
  }

  return this->isPresentedBatchValid(pComponent->GetWorld());
}

void FCesiumGaussianSplatRenderer::initializeForWorld(UWorld& InWorld) {
  // 世界切换时释放两份运行数据，保留各世界注册的瓦块。
  if (this->mpBackgroundNiagaraComponent.IsValid())
  {
    this->mpBackgroundNiagaraComponent->DestroyInstanceNotComponent();
  }
  this->clearPresentedBatch();
  this->resetPresentation();
  this->mpBackgroundNiagaraComponent.Reset();
  this->mpPresentedNiagaraComponent.Reset();
  this->mpNiagaraActor.Reset();
  for (ACesiumGaussianSplatActor* pActor :
       TActorRange<ACesiumGaussianSplatActor>(&InWorld)) {
    // 优先复用世界中已有的单例 Actor，例如退出 PIE 后返回编辑器世界。
    this->mpLastCreatedWorld = &InWorld;
    this->mpNiagaraActor = pActor;
    USceneComponent* pSceneComponent = pActor->GetRootComponent();
    if (pSceneComponent)
    {
      this->initializeNiagaraComponents(*pActor, *pSceneComponent);
    }
    return;
  }

  FActorSpawnParameters ActorParams;
  ActorParams.Name = FName(TEXT("CesiumGaussianSplatSystemActor"));
  ActorParams.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
#if WITH_EDITOR
  // 临时编辑器预览标记仅用于非游戏世界；游戏世界中该标记会抑制 BeginPlay，
  // 导致 Niagara 实例数据接口未初始化，高斯点无法渲染。
  if (!InWorld.IsGameWorld()) {
    ActorParams.bTemporaryEditorActor = true;
    // 调试时可将此值改为 false，使 Actor 出现在场景大纲中。
    ActorParams.bHideFromSceneOutliner = true;
  }
#endif

  ACesiumGaussianSplatActor* pActor =
      InWorld.SpawnActor<ACesiumGaussianSplatActor>(ActorParams);
  check(pActor);
  pActor->SetFlags(
      RF_Transient | RF_DuplicateTransient | RF_TextExportTransient);

  USceneComponent* pSceneComponent =
      CastChecked<USceneComponent>(pActor->AddComponentByClass(
          USceneComponent::StaticClass(),
          false,
          FTransform(),
          false));
  pActor->AddInstanceComponent(pSceneComponent);
  this->mpLastCreatedWorld = &InWorld;
  this->mpNiagaraActor = pActor;
  this->initializeNiagaraComponents(*pActor, *pSceneComponent);
}

bool FCesiumGaussianSplatRenderer::initializeNiagaraComponents(ACesiumGaussianSplatActor& Actor, USceneComponent& SceneComponent)
{
  // 复用世界内已有的两个组件；闲置组件不拥有 Niagara 运行实例。
  UObject* pNiagaraSystem = StaticLoadObject(
      UNiagaraSystem::StaticClass(),
      nullptr,
      NiagaraSystemAssetPath);
  if (!IsValid(pNiagaraSystem)) {
    UE_LOG(
        LogCesium,
        Error,
        TEXT("Unable to initialize Niagara system for Gaussian splats."));
    return false;
  }
  UNiagaraSystem* pSystem = CastChecked<UNiagaraSystem>(pNiagaraSystem);
  // 关闭自动粒子预分配，按批次提供的粒子数准备运行数据。
  for (const FNiagaraEmitterHandle& EmitterHandle : pSystem->GetEmitterHandles())
  {
    FVersionedNiagaraEmitterData* pEmitterData = EmitterHandle.GetEmitterData();
    if (!pEmitterData)
    {
      continue;
    }
    if (pEmitterData->AllocationMode == EParticleAllocationMode::AutomaticEstimate)
    {
      pEmitterData->AllocationMode = EParticleAllocationMode::ManualEstimate;
      pEmitterData->PreAllocationCount = 0;
    }
    // 旧高斯资产通过 GPU 距离裁剪压紧绘制数量。
    for (UNiagaraRendererProperties* pRenderer : pEmitterData->GetRenderers())
    {
      if (UNiagaraSpriteRendererProperties* pSprite = Cast<UNiagaraSpriteRendererProperties>(pRenderer))
      {
        pSprite->bEnableCameraDistanceCulling = true;
        pSprite->MinCameraDistance = 0.0f;
        // 给有效点保留地球尺度的距离。
        pSprite->MaxCameraDistance = 1.0e10f;
      }
    }
  }
  TInlineComponentArray<UNiagaraComponent*> aNiagaraComponents(&Actor);
  for (int32 iComponent = 0; iComponent < 2; ++iComponent)
  {
    UNiagaraComponent* pComponent = aNiagaraComponents.IsValidIndex(iComponent) ? aNiagaraComponents[iComponent] : nullptr;
    if (pComponent && !pComponent->IsA<UCesiumGaussianSplatNiagaraComponent>())
    {
      // 历史普通 Niagara 组件不能保证重建代理时禁绘，替换为专用组件。
      pComponent->SetAutoActivate(false);
      pComponent->SetAutoDestroy(false);
      pComponent->PoolingMethod = ENCPoolMethod::None;
      pComponent->DestroyInstanceNotComponent();
      pComponent->DestroyComponent();
      pComponent = nullptr;
    }
    const bool bNewComponent = !pComponent;
    if (bNewComponent)
    {
      const FName sName = MakeUniqueObjectName(&Actor, UCesiumGaussianSplatNiagaraComponent::StaticClass(),
          iComponent == 0 ? FName(TEXT("CesiumGaussianSplatsA")) : FName(TEXT("CesiumGaussianSplatsB")));
      pComponent = NewObject<UCesiumGaussianSplatNiagaraComponent>(&Actor, sName, RF_Transient | RF_DuplicateTransient | RF_TextExportTransient);
      pComponent->SetupAttachment(&SceneComponent);
      Actor.AddInstanceComponent(pComponent);
    }
    pComponent->SetAutoActivate(false);
    pComponent->SetAutoDestroy(false);
    pComponent->PoolingMethod = ENCPoolMethod::None;
    pComponent->DestroyInstanceNotComponent();
    pComponent->SetAsset(pSystem);
    pComponent->SetAllowScalability(false);
    this->setComponentRenderingEnabled(pComponent, false);
    if (!pComponent->IsRegistered())
    {
      pComponent->RegisterComponent();
    }
    if (iComponent == 0)
    {
      this->mpBackgroundNiagaraComponent = pComponent;
    }
    else
    {
      this->mpPresentedNiagaraComponent = pComponent;
    }
  }

  // 不让历史重复创建的组件继续持有第三份运行数据。
  for (int32 iComponent = 2; iComponent < aNiagaraComponents.Num(); ++iComponent)
  {
    aNiagaraComponents[iComponent]->DestroyComponent();
  }
  UCesiumGaussianSplatDataInterface* pBackgroundInterface = this->getDataInterface();
  // 前后台不能共享同一个数据接口，避免上传改写正在显示的数据。
  UCesiumGaussianSplatDataInterface* pPresentedInterface = UNiagaraFunctionLibrary::GetDataInterface<UCesiumGaussianSplatDataInterface>(
      this->mpPresentedNiagaraComponent.Get(), FName(TEXT("SplatInterface")));
  if (!ensure(pBackgroundInterface && pPresentedInterface && pBackgroundInterface != pPresentedInterface))
  {
    this->mpBackgroundNiagaraComponent.Reset();
    this->mpPresentedNiagaraComponent.Reset();
    return false;
  }

  // 包含复用组件的旧 DI 清理命令，完成前不创建新运行实例。
  this->moptRetirementFence.emplace().BeginFence();
  this->meBatchState = ECesiumGaussianSplatBatchState::Retiring;
  return true;
}

void FCesiumGaussianSplatRenderer::resetPresentation()
{
  // 清空两侧批次快照、版本和释放栅栏，回到初始空闲状态。
  this->resetBackgroundBatch();
  this->msTilesQueue.Reset();
  this->maLatestResidentComponents.Reset();
  this->msetLatestVisibleComponents.Reset();
  this->mnLatestSplatCount = 0;
  this->mnLatestSimulationSlotCount = 0;
  this->msetPresentedVisibleComponents.Reset();
  this->msPresentedBounds.Init();
  this->moptPresentedSystemInstanceId.Reset();
  this->mnRefreshVersion = 1;
  this->mnPresentedVersion = 0;
  this->moptRetirementFence.reset();
  this->meBatchState = ECesiumGaussianSplatBatchState::Idle;
}

void FCesiumGaussianSplatRenderer::resetBackgroundBatch()
{
  // 后台重建不能清除仍在显示的前台确认。
  this->msTilesQueue.ResetBackgroundBatch();
  this->mnSplatCount = 0;
  this->mnQueuedSimulationSlotCount = 0;
  this->maQueuedResidentComponents.Reset();
  this->msetQueuedVisibleComponents.Reset();
  this->msQueuedBounds.Init();
  this->moptSystemInstanceId.Reset();
  this->moptTickBeforePresentation.Reset();
  this->mnQueuedVersion = 0;
}

void FCesiumGaussianSplatRenderer::retireBackground()
{
  // 销毁实例会清理 DI 和 Niagara 粒子缓冲，Component 本身留待下次刷新。
  this->meBatchState = ECesiumGaussianSplatBatchState::Retiring;
  this->resetBackgroundBatch();
  if (this->mpBackgroundNiagaraComponent.IsValid())
  {
    this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
    this->mpBackgroundNiagaraComponent->DestroyInstanceNotComponent();
  }
  this->moptRetirementFence.emplace().BeginFence();
}

void FCesiumGaussianSplatRenderer::clearPresentedBatch()
{
  // 以旧实例和版本撤销拾取发布，不能清除已经替换的新前台。
  if (this->mpLastCreatedWorld.IsValid() && this->moptPresentedSystemInstanceId.IsSet())
  {
    FCesiumGaussianSplatDepthBatch::RemovePresented(this->mpLastCreatedWorld->Scene,
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPresentedVersion);
  }
  // 先禁绘并销毁前台实例，再清除其可见组件与完成确认。
  if (this->mpPresentedNiagaraComponent.IsValid())
  {
    this->setComponentRenderingEnabled(this->mpPresentedNiagaraComponent.Get(), false);
    this->mpPresentedNiagaraComponent->DestroyInstanceNotComponent();
  }
  this->msetPresentedVisibleComponents.Reset();
  this->msTilesQueue.ClearPresentedBatch();
  this->msPresentedBounds.Init();
  this->moptPresentedSystemInstanceId.Reset();
  this->mnPresentedVersion = 0;
}

bool FCesiumGaussianSplatRenderer::setComponentRenderingEnabled(UNiagaraComponent* pComponent, bool bEnabled) const
{
  if (!pComponent)
  {
    return false;
  }
  // 后台禁绘不能影响当前前台；前台禁绘则同步撤销拾取发布。
  if (!bEnabled && pComponent == this->mpPresentedNiagaraComponent.Get() &&
      this->mpLastCreatedWorld.IsValid() && this->moptPresentedSystemInstanceId.IsSet())
  {
    FCesiumGaussianSplatDepthBatch::RemovePresented(this->mpLastCreatedWorld->Scene,
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPresentedVersion);
  }
  // 非 Solo Niagara 不会在组件 tick 中同步此开关，直接同步现有代理。
  pComponent->SetRenderingEnabled(bEnabled);
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
  FNiagaraSceneProxy* pProxy = static_cast<FNiagaraSceneProxy*>(pComponent->GetSceneProxy());
#else
  FNiagaraSceneProxy* pProxy = static_cast<FNiagaraSceneProxy*>(pComponent->SceneProxy);
#endif
  if (!pProxy)
  {
    return false;
  }
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
  pProxy->SetRenderingEnabled_GT(bEnabled);
#else
  pProxy->SetRenderingEnabled(bEnabled);
#endif
  return true;
}

bool FCesiumGaussianSplatRenderer::isPresentedBatchValid(UWorld* pWorld) const
{
  // ResetSystem 可保留实例 ID，但会销毁 DI 的旧 ticket，不能沿用呈现确认。
  if (!this->mpPresentedNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent->IsActive() ||
      !this->moptPresentedSystemInstanceId.IsSet())
  {
    return false;
  }
  const auto pController = this->mpPresentedNiagaraComponent->GetSystemInstanceController();
  const auto* pDataInterface = UNiagaraFunctionLibrary::GetDataInterface<UCesiumGaussianSplatDataInterface>(
      this->mpPresentedNiagaraComponent.Get(), FName(TEXT("SplatInterface")));
  return pController.IsValid() && pController->IsValid() &&
      pController->GetSystemInstanceID() == this->moptPresentedSystemInstanceId.GetValue() &&
      pDataInterface && !pDataInterface->AreSplatsDirty() && pDataInterface->HasCompletedCurrentBatch(pWorld);
}

bool FCesiumGaussianSplatRenderer::isBackgroundReadyForPresentation(UWorld* pWorld) const
{
  // 绑定参数或上传完成都不代表点已生成；等待本批 GPU 完成和可绘制代理。
  if (!this->mpBackgroundNiagaraComponent.IsValid() || !this->mpBackgroundNiagaraComponent->IsActive() ||
      !this->moptSystemInstanceId.IsSet() || !this->moptTickBeforePresentation.IsSet() ||
      this->mpBackgroundNiagaraComponent->IsPSOPrecaching())
  {
    return false;
  }
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
  if (!this->mpBackgroundNiagaraComponent->GetSceneProxy())
#else
  if (!this->mpBackgroundNiagaraComponent->SceneProxy)
#endif
  {
    return false;
  }
  const auto pController = this->mpBackgroundNiagaraComponent->GetSystemInstanceController();
  UCesiumGaussianSplatDataInterface* pDataInterface = this->getDataInterface();
  return pController.IsValid() && pController->IsValid() &&
      pController->GetSystemInstanceID() == this->moptSystemInstanceId.GetValue() &&
      pController->GetSystemInstance_Unsafe()->GetTickCount() != this->moptTickBeforePresentation.GetValue() &&
      pDataInterface && pDataInterface->HasCompletedCurrentBatch(pWorld);
}

UCesiumGaussianSplatDataInterface*
FCesiumGaussianSplatRenderer::getDataInterface() const {
  // 上传和完成检测始终操作后台组件的数据接口。
  if (!this->mpBackgroundNiagaraComponent.IsValid())
  {
    return nullptr;
  }
  return UNiagaraFunctionLibrary::GetDataInterface<
      UCesiumGaussianSplatDataInterface>(
      this->mpBackgroundNiagaraComponent.Get(),
      FName(TEXT("SplatInterface")));
}
#pragma endregion
