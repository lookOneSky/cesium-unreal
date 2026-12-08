// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "DasGaussianSplatCull.h"
#include "Camera/PlayerCameraManager.h"
#include "Cesium3DTileset.h"
#include "CesiumCamera.h"
#include "CesiumGltfGaussianSplatComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "CoreGlobals.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#if WITH_EDITOR
#include "Editor.h"
#include "EditorViewportClient.h"
#endif

// 最小角直径，单位为角分；默认以正常视力分辨率作为工程近似。
static TAutoConsoleVariable<float> CVarGaussianSplatMinAngularDiameter(
    TEXT("Cesium.GaussianSplat.MinAngularDiameterArcMinutes"),
    1.0f,
    TEXT("Minimum estimated splat diameter in arc minutes for CPU tile culling. <= 0 disables distance culling."),
    ECVF_RenderThreadSafe);

bool FDasGaussianSplatCull::ShouldCull(const UCesiumGltfGaussianSplatComponent* pComponent)
{
  check(IsInGameThread());
  static FDasGaussianSplatCull sCull;
  return sCull.shouldCull(pComponent);
}

void FDasGaussianSplatCull::updateFrame()
{
  if (this->mnFrameNumber == GFrameCounter)
  {
    return;
  }
  this->mnFrameNumber = GFrameCounter;
  this->mmapCameraLocations.Reset();
  Swap(this->msetCulledComponents, this->msetPreviouslyCulledComponents);
  this->msetCulledComponents.Reset();

  const float fArcMinutes = CVarGaussianSplatMinAngularDiameter.GetValueOnGameThread();
  this->mdMinHalfAngleSinSquared = 0.0;
  if (!FMath::IsFinite(fArcMinutes) || fArcMinutes <= 0.0f)
  {
    return;
  }

  // 每帧预计算一次阈值，各瓦块只做距离平方比较。
  const double dHalfAngleRadians = FMath::DegreesToRadians(FMath::Min(double(fArcMinutes), 10800.0) / 120.0);
  this->mdMinHalfAngleSinSquared = FMath::Square(FMath::Sin(dHalfAngleRadians));
}

bool FDasGaussianSplatCull::shouldCull(const UCesiumGltfGaussianSplatComponent* pComponent)
{
  this->updateFrame();
  if (!IsValid(pComponent))
  {
    return false;
  }
  const FObjectKey sComponentKey(pComponent);
  // 同帧查询若恢复保留，不能把旧裁剪结果带入下一帧。
  this->msetCulledComponents.Remove(sComponentKey);
  if (this->mdMinHalfAngleSinSquared <= 0.0 || pComponent->ShouldKeepLod0Resident())
  {
    return false;
  }
  const auto& pSplatData = pComponent->GetSplatData();
  ACesium3DTileset* pTileset = Cast<ACesium3DTileset>(pComponent->GetOwner());
  if (!pSplatData || pSplatData->NumSplats <= 0 || !IsValid(pTileset))
  {
    return false;
  }
  const TArray<FVector>& aCameraLocations = this->getCameraLocations(pTileset);
  if (aCameraLocations.IsEmpty())
  {
    return false;
  }

  // 解码时已缓存最大单球尺度，每帧不再遍历高斯点。
  const double dRadius = 3.0 * pSplatData->mfMaxSplatScale * pComponent->GetComponentTransform().GetScale3D().GetAbsMax();
  if (!FMath::IsFinite(dRadius) || dRadius <= 0.0)
  {
    return false;
  }
  const FBox& sLocalBounds = pSplatData->Bounds;
  const FBox sWorldBounds = FBox(sLocalBounds.Min, sLocalBounds.Max).TransformBy(pComponent->GetComponentTransform());
  if (sWorldBounds.Min.ContainsNaN() || sWorldBounds.Max.ContainsNaN())
  {
    return false;
  }
  // 已保留瓦块多留 20% 距离，已裁瓦块靠近基础阈值后恢复。
  const double dKeepFactor = this->msetPreviouslyCulledComponents.Contains(sComponentKey) ? 1.0 : 1.2;
  const double dRadiusSquared = FMath::Square(dRadius * dKeepFactor);
  for (const FVector& vCameraLocation : aCameraLocations)
  {
    const double dDistanceSquared = sWorldBounds.ComputeSquaredDistanceToPoint(vCameraLocation);
    if (!FMath::IsFinite(dDistanceSquared) || dRadiusSquared >= dDistanceSquared * this->mdMinHalfAngleSinSquared)
    {
      return false;
    }
  }
  this->msetCulledComponents.Add(sComponentKey);
  return true;
}

const TArray<FVector>& FDasGaussianSplatCull::getCameraLocations(ACesium3DTileset* pTileset)
{
  const FObjectKey sTilesetKey(pTileset);
  if (const TArray<FVector>* pLocations = this->mmapCameraLocations.Find(sTilesetKey))
  {
    return *pLocations;
  }
  TArray<FVector>& aLocations = this->mmapCameraLocations.Add(sTilesetKey);
  if (this->hasOrthographicView(pTileset->GetWorld()))
  {
    return aLocations;
  }
  // 通过公开接口复用 Tileset 的相机来源及子类重载。
  for (const FCesiumCamera& sCamera : pTileset->CollectCameras())
  {
    FVector vLocation = sCamera.Location;
    if (sCamera.ParameterSource == ECameraParameterSource::CameraComponent)
    {
      const UCameraComponent* pCamera = sCamera.CameraComponent.Get();
      if (!IsValid(pCamera) || pCamera->ProjectionMode != ECameraProjectionMode::Perspective)
      {
        aLocations.Reset();
        return aLocations;
      }
      vLocation = pCamera->GetComponentLocation();
    }
    if (vLocation.ContainsNaN())
    {
      aLocations.Reset();
      return aLocations;
    }
    aLocations.Add(vLocation);
  }
  return aLocations;
}

bool FDasGaussianSplatCull::hasOrthographicView(UWorld* pWorld) const
{
  if (!IsValid(pWorld))
  {
    return true;
  }
  for (auto iPlayer = pWorld->GetPlayerControllerIterator(); iPlayer; ++iPlayer)
  {
    const APlayerController* pPlayer = iPlayer->Get();
    if (IsValid(pPlayer) && IsValid(pPlayer->PlayerCameraManager) &&
        pPlayer->PlayerCameraManager->GetCameraCacheView().ProjectionMode != ECameraProjectionMode::Perspective)
    {
      return true;
    }
  }
  // 正交 Scene Capture 不在 Tileset 的透视相机列表中，需单独保守保留。
  for (ASceneCapture2D* pCaptureActor : TActorRange<ASceneCapture2D>(pWorld))
  {
    const USceneCaptureComponent2D* pCapture = pCaptureActor->GetCaptureComponent2D();
    if (IsValid(pCapture) && pCapture->IsRegistered() && pCapture->TextureTarget != nullptr &&
        pCapture->ProjectionType != ECameraProjectionMode::Perspective)
    {
      return true;
    }
  }
#if WITH_EDITOR
  if (GEditor && !pWorld->IsGameWorld())
  {
    for (const FEditorViewportClient* pViewport : GEditor->GetAllViewportClients())
    {
      if (pViewport && pViewport->GetWorld() == pWorld && pViewport->IsVisible() && !pViewport->IsPerspective())
      {
        return true;
      }
    }
  }
#endif
  return false;
}
#pragma endregion
