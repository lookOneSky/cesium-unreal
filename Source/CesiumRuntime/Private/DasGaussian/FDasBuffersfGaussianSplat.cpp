// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "FDasBuffersfGaussianSplat.h"

#include "CesiumGaussianSplatDataInterface.h"
#include "CesiumGaussianSplatDepthBatch.h"
#include "CesiumGaussianSplatNiagaraComponent.h"
#include "CesiumGaussianSplatSubsystem.h"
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

FDasBuffersfGaussianSplat::FDasBuffersfGaussianSplat() = default;

FDasBuffersfGaussianSplat::EPrepareResult FDasBuffersfGaussianSplat::PrepareForSubmission(UWorld* pWorld)
{
  // 世界失效时释放运行对象；世界切换或运行对象失效时重新初始化。
  if (!IsValid(pWorld))
  {
    this->Shutdown();
    return EPrepareResult::Unavailable;
  }
  const bool bReinitialize = pWorld != this->mpLastCreatedWorld.Get() || !this->mpNiagaraActor.IsValid() ||
      !this->mpBackgroundNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent.IsValid();
  if (bReinitialize)
  {
    this->initializeForWorld(*pWorld);
  }
  if (!this->mpBackgroundNiagaraComponent.IsValid() || !this->mpPresentedNiagaraComponent.IsValid())
  {
    return EPrepareResult::Unavailable;
  }
  this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
  if (this->moptPresentedSystemInstanceId.IsSet() && !this->HasValidPresentation(pWorld))
  {
    this->clearPresentedBatch();
    return EPrepareResult::PresentationLost;
  }
  return bReinitialize ? EPrepareResult::Reinitialized : EPrepareResult::Ready;
}

bool FDasBuffersfGaussianSplat::IsBatchPreparing() const
{
  return this->meBatchState == EBatchState::Uploading ||
      this->meBatchState == EBatchState::WaitingForGPU;
}

void FDasBuffersfGaussianSplat::Shutdown()
{
  // UObject 在游戏线程显式释放，不放入 C++ 析构函数。
  check(IsInGameThread());
  // 退出时可能跳过 Actor 销毁，仍须先释放渲染线程发布的 RHI 引用。
  if (this->mpLastCreatedWorld.IsValid() && this->moptPresentedSystemInstanceId.IsSet())
  {
    FCesiumGaussianSplatDepthBatch::RemovePresented(this->mpLastCreatedWorld->Scene,
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPublishedRevision);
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

FDasBuffersfGaussianSplat::EUpdateResult FDasBuffersfGaussianSplat::CheckBufferState(EUpdateRequest eRequest, TFunctionRef<bool()> IsBatchCurrent, FDasGaussianSplatBackgroundTarget& OutTarget)
{
  UWorld* pWorld = this->mpLastCreatedWorld.Get();
  check(pWorld && this->mpBackgroundNiagaraComponent.IsValid() && this->mpPresentedNiagaraComponent.IsValid());

  // 先等旧实例释放，再复用后台组件。
  if (this->meBatchState == EBatchState::Retiring)
  {
    if (this->moptRetirementFence && !this->moptRetirementFence->IsFenceComplete())
    {
      return EUpdateResult::NoChange;
    }
    this->moptRetirementFence.reset();
    this->meBatchState = EBatchState::Idle;
  }

  // 已提交的后台批次继续推进，零点请求只在可接受新数据时清除画面。
  const bool bCanSubmit = !this->IsBatchPreparing();
  if (bCanSubmit)
  {
    if (eRequest == EUpdateRequest::None)
    {
      return EUpdateResult::NoChange;
    }
    if (eRequest == EUpdateRequest::Clear)
    {
      this->clearPresentedBatch();
      this->retireBackground();
      return EUpdateResult::Cleared;
    }
    if (this->meBatchState == EBatchState::Idle)
    {
      this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
      this->mpBackgroundNiagaraComponent->SetPaused(false);
      this->mpBackgroundNiagaraComponent->SetVariableInt(FName(TEXT("SplatCount")), 0);
      this->meBatchState = EBatchState::Initializing;
    }
    if (!this->tryActivateBackground())
    {
      return EUpdateResult::NoChange;
    }
  }

  UCesiumGaussianSplatDataInterface* pDataInterface = this->getBackgroundDataInterface();
  const auto pController = this->mpBackgroundNiagaraComponent->GetSystemInstanceController();
  if (!pDataInterface || !pController.IsValid() || !pController->IsValid() || !this->mpBackgroundNiagaraComponent->IsActive())
  {
    if (bCanSubmit)
    {
      return EUpdateResult::NoChange;
    }
    this->retireBackground();
    return EUpdateResult::Discarded;
  }
  const FNiagaraSystemInstance* pInstance = pController->GetSystemInstance_Unsafe();
  if (bCanSubmit)
  {
    OutTarget = {pDataInterface, pInstance->GetId()};
    return EUpdateResult::ReadyToSubmit;
  }
  if (!this->moptSystemInstanceId.IsSet() || this->moptSystemInstanceId.GetValue() != pInstance->GetId() ||
      pDataInterface->AreSplatsDirty())
  {
    // 同 ID 重置也可能重建 DI，后台确认失效后由调用方重试。
    this->retireBackground();
    return EUpdateResult::Discarded;
  }
  // 上传完成并确认后台禁绘后，恢复模拟并绑定本批次的完成检测。
  if (this->meBatchState == EBatchState::Uploading)
  {
    if (!pDataInterface->IsUpdatingForWorld(pWorld) &&
        this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false))
    {
      this->mpBackgroundNiagaraComponent->SetVariableInt(FName(TEXT("SplatCount")), this->mnQueuedSimulationSlotCount);
      this->mpBackgroundNiagaraComponent->SetPaused(false);
      this->moptTickBeforePresentation = pInstance->GetTickCount();
      pDataInterface->RequestCompletionCheck(pWorld, pInstance->GetId(), pInstance->GetTickCount());
      this->meBatchState = EBatchState::WaitingForGPU;
    }
    return EUpdateResult::NoChange;
  }
  if (!this->isBackgroundReadyForPresentation(pWorld))
  {
    return EUpdateResult::NoChange;
  }
  // 只有可交接的后台才需要核对 CPU 提交是否仍有效。
  if (!IsBatchCurrent())
  {
    this->retireBackground();
    return EUpdateResult::Discarded;
  }
  this->presentBackgroundBatch(pWorld, *pDataInterface);
  return EUpdateResult::Presented;
}

bool FDasBuffersfGaussianSplat::tryActivateBackground()
{
  // 初始化期间按需编译并在条件满足时重试激活，后台继续禁绘。
  static const IConsoleVariable* pAllowGPUParticles =
      IConsoleManager::Get().FindConsoleVariable(TEXT("fx.NiagaraAllowGPUParticles"));
  static const IConsoleVariable* pAllowComputeShaders =
      IConsoleManager::Get().FindConsoleVariable(TEXT("fx.NiagaraAllowComputeShaders"));
  if (this->mpBackgroundNiagaraComponent->IsActive())
  {
    return true;
  }

  UNiagaraSystem* pSystem = this->mpBackgroundNiagaraComponent->GetAsset();
  if (!this->mpBackgroundNiagaraComponent->IsRegistered() || !pAllowGPUParticles || pAllowGPUParticles->GetInt() == 0 ||
      !pAllowComputeShaders || pAllowComputeShaders->GetInt() == 0 || !GRHISupportsDrawIndirect ||
      !IsValid(pSystem) || !this->mpBackgroundNiagaraComponent->IsWorldReadyToRun())
  {
    return false;
  }
  this->mpBackgroundNiagaraComponent->Activate();
  return true;
}

void FDasBuffersfGaussianSplat::OnUploadSubmitted(uint64 nSystemInstanceId, int32 iSplatCount, int32 iSimulationSlotCount, const FBox& Bounds)
{
  check(IsInGameThread() && this->meBatchState == EBatchState::Initializing);
  // 固定后台批次参数，暂停模拟直到上传完成。
  this->msQueuedBounds = Bounds;
  this->moptSystemInstanceId = nSystemInstanceId;
  this->mnSplatCount = iSplatCount;
  this->mnQueuedSimulationSlotCount = iSimulationSlotCount;
  this->mpBackgroundNiagaraComponent->SetSystemFixedBounds(this->msQueuedBounds);
  this->mpBackgroundNiagaraComponent->SetPaused(true);
  this->meBatchState = EBatchState::Uploading;
}

void FDasBuffersfGaussianSplat::presentBackgroundBatch(UWorld* pWorld, UCesiumGaussianSplatDataInterface& DataInterface)
{
  // 同帧交接完整画面，前台继续模拟相机相关属性，不再接收上传。
  this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), true);
  this->setComponentRenderingEnabled(this->mpPresentedNiagaraComponent.Get(), false);
  Swap(this->mpBackgroundNiagaraComponent, this->mpPresentedNiagaraComponent);
  this->moptPresentedSystemInstanceId = this->moptSystemInstanceId;
  ++this->mnPublishedRevision;
  // 仅发布已完成并交接到前台的输入；渲染线程自行取得 RHI 强引用。
  if (this->mpPresentedNiagaraComponent.IsValid())
  {
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
    const FPrimitiveComponentId sPrimitiveId = this->mpPresentedNiagaraComponent->GetPrimitiveSceneId();
#else
    const FPrimitiveComponentId sPrimitiveId = this->mpPresentedNiagaraComponent->ComponentId;
#endif
    FCesiumGaussianSplatDepthBatch::PublishPresented(pWorld->Scene,
        static_cast<FNiagaraDataInterfaceProxyCesiumGaussianSplats*>(DataInterface.GetProxy()), this->moptPresentedSystemInstanceId.GetValue(),
        this->mnPublishedRevision, this->mnSplatCount, FMatrix44f(this->mpPresentedNiagaraComponent->GetComponentTransform().ToMatrixWithScale()),
        this->msQueuedBounds, sPrimitiveId);
  }
  this->retireBackground();
}

void FDasBuffersfGaussianSplat::initializeForWorld(UWorld& InWorld) {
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

bool FDasBuffersfGaussianSplat::initializeNiagaraComponents(ACesiumGaussianSplatActor& Actor, USceneComponent& SceneComponent)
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
  UCesiumGaussianSplatDataInterface* pBackgroundInterface = this->getBackgroundDataInterface();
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
  this->meBatchState = EBatchState::Retiring;
  return true;
}

void FDasBuffersfGaussianSplat::resetPresentation()
{
  // 清空前后台实例确认和释放栅栏，回到空闲状态。
  this->resetBackgroundBatch();
  this->moptPresentedSystemInstanceId.Reset();
  this->moptRetirementFence.reset();
  this->meBatchState = EBatchState::Idle;
}

void FDasBuffersfGaussianSplat::resetBackgroundBatch()
{
  // 后台重建不能清除仍在显示的前台确认。
  this->mnSplatCount = 0;
  this->mnQueuedSimulationSlotCount = 0;
  this->msQueuedBounds.Init();
  this->moptSystemInstanceId.Reset();
  this->moptTickBeforePresentation.Reset();
}

void FDasBuffersfGaussianSplat::retireBackground()
{
  // 销毁实例会清理 DI 和 Niagara 粒子缓冲，Component 本身留待下次刷新。
  this->meBatchState = EBatchState::Retiring;
  this->resetBackgroundBatch();
  if (this->mpBackgroundNiagaraComponent.IsValid())
  {
    this->setComponentRenderingEnabled(this->mpBackgroundNiagaraComponent.Get(), false);
    this->mpBackgroundNiagaraComponent->DestroyInstanceNotComponent();
  }
  this->moptRetirementFence.emplace().BeginFence();
}

void FDasBuffersfGaussianSplat::clearPresentedBatch()
{
  // 以旧实例和版本撤销拾取发布，不能清除已经替换的新前台。
  if (this->mpLastCreatedWorld.IsValid() && this->moptPresentedSystemInstanceId.IsSet())
  {
    FCesiumGaussianSplatDepthBatch::RemovePresented(this->mpLastCreatedWorld->Scene,
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPublishedRevision);
  }
  // 先禁绘并销毁前台实例，再清除完成确认。
  if (this->mpPresentedNiagaraComponent.IsValid())
  {
    this->setComponentRenderingEnabled(this->mpPresentedNiagaraComponent.Get(), false);
    this->mpPresentedNiagaraComponent->DestroyInstanceNotComponent();
  }
  this->moptPresentedSystemInstanceId.Reset();
}

bool FDasBuffersfGaussianSplat::setComponentRenderingEnabled(UNiagaraComponent* pComponent, bool bEnabled) const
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
        this->moptPresentedSystemInstanceId.GetValue(), this->mnPublishedRevision);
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

bool FDasBuffersfGaussianSplat::HasValidPresentation(UWorld* pWorld) const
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

bool FDasBuffersfGaussianSplat::isBackgroundReadyForPresentation(UWorld* pWorld) const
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
  UCesiumGaussianSplatDataInterface* pDataInterface = this->getBackgroundDataInterface();
  return pController.IsValid() && pController->IsValid() &&
      pController->GetSystemInstanceID() == this->moptSystemInstanceId.GetValue() &&
      pController->GetSystemInstance_Unsafe()->GetTickCount() != this->moptTickBeforePresentation.GetValue() &&
      pDataInterface && pDataInterface->HasCompletedCurrentBatch(pWorld);
}

UCesiumGaussianSplatDataInterface*
FDasBuffersfGaussianSplat::getBackgroundDataInterface() const {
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
