// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#include "Cesium3DTileset.h"

#include "Async/Async.h"
#include "Camera/CameraTypes.h"
#include "Camera/PlayerCameraManager.h"
#include "Cesium3DTilesetLifecycleEventReceiver.h"
#include "Cesium3DTilesetLoadFailureDetails.h"
#include "Cesium3DTilesetRoot.h"
#include "CesiumActors.h"
#include "CesiumBoundingVolumeComponent.h"
#include "CesiumCamera.h"
#include "CesiumCameraManager.h"
#include "CesiumCommon.h"
#include "CesiumCustomVersion.h"
#include "CesiumFeaturesMetadataComponent.h"
#include "CesiumGltfComponent.h"
#pragma region das
#include "CesiumGaussianSplatSubsystem.h"
#include "CesiumGltfVoxelComponent.h"
#include "DasGaussian/FDasUtilsTilesDistanceCull.h"
#include <algorithm>
#pragma endregion
#include "CesiumGltfPointsSceneProxyUpdater.h"
#include "CesiumGltfPrimitiveComponent.h"
#include "CesiumLifetime.h"
#include "CesiumRasterOverlay.h"
#include "CesiumRuntime.h"
#include "CesiumRuntimeSettings.h"
#include "CesiumTileExcluder.h"
#include "CesiumViewExtension.h"
#include "CesiumVoxelRendererComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "Math/UnrealMathUtility.h"
#include "PixelFormat.h"
#include "StereoRendering.h"
#include "UnrealPrepareRendererResources.h"
#include "VecMath.h"

THIRD_PARTY_INCLUDES_START
#include <Cesium3DTiles/ExtensionContent3dTilesContentVoxels.h>
#include <Cesium3DTilesSelection/EllipsoidTilesetLoader.h>
#include <Cesium3DTilesSelection/GltfModifier.h>
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TilesetLoadFailureDetails.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/TilesetSharedAssetSystem.h>
#include <CesiumAsync/SharedAssetDepot.h>
#include <CesiumGeospatial/GlobeTransforms.h>
#include <CesiumImage/Ktx2TranscodeTargets.h>
#include <CesiumIonClient/Connection.h>

#include <glm/gtc/matrix_inverse.hpp>
#include <memory>
#include <spdlog/spdlog.h>

#pragma region Das
#include "Misc/FileHelper.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonReader.h"
#include "DasCesium/GltfCreateProcessBase.h"
#include "CesiumUtility/Uri.h"
#pragma endregion

#ifdef CESIUM_DEBUG_TILE_STATES
#include "HAL/PlatformFileManager.h"

#include <Cesium3DTilesSelection/DebugTileStateDatabase.h>
#endif
THIRD_PARTY_INCLUDES_END

FCesium3DTilesetLoadFailure OnCesium3DTilesetLoadFailure{};

#pragma region das
#pragma endregion

#if WITH_EDITOR
#include "Editor.h"
#include "EditorViewportClient.h"
#include "FileHelpers.h"
#include "LevelEditorViewport.h"
#endif

// Avoid complaining about the deprecated metadata struct
PRAGMA_DISABLE_DEPRECATION_WARNINGS

// Sets default values
ACesium3DTileset::ACesium3DTileset()
    : AActor(),
      Georeference(nullptr),
      ResolvedGeoreference(nullptr),
      CreditSystem(nullptr),

      _pTileset(nullptr),
      _destroyOnNextTick(false),

#ifdef CESIUM_DEBUG_TILE_STATES
      _pStateDebug(nullptr),
#endif

      _metadataDescription_DEPRECATED(),

      _lastTilesRendered(0),
      _lastWorkerThreadTileLoadQueueLength(0),
      _lastMainThreadTileLoadQueueLength(0),

      _lastTilesVisited(0),
      _lastCulledTilesVisited(0),
      _lastTilesCulled(0),
      _lastTilesOccluded(0),
      _lastTilesWaitingForOcclusionResults(0),
      _lastMaxDepthVisited(0),

      _captureMovieMode(false),
      _beforeMoviePreloadAncestors(PreloadAncestors),
      _beforeMoviePreloadSiblings(PreloadSiblings),
      _beforeMovieLoadingDescendantLimit(LoadingDescendantLimit),
#pragma region das
      _beforeMovieUseLodTransitions(UseLodTransitions),
#pragma endregion

      _scaleUsingDPI(false),
      _tilesToHideNextFrame(),

      _tilesetsBeingDestroyed(0),
      _pGltfModifier(nullptr),
      _pLifecycleEventReceiver(nullptr) {
  PrimaryActorTick.bCanEverTick = true;
  PrimaryActorTick.TickGroup = ETickingGroup::TG_PostUpdateWork;

#if WITH_EDITOR
  this->SetIsSpatiallyLoaded(false);
#endif

  this->SetActorEnableCollision(true);

  this->RootComponent =
      CreateDefaultSubobject<UCesium3DTilesetRoot>(TEXT("Tileset"));
  this->Root = this->RootComponent;

  PlatformName = UGameplayStatics::GetPlatformName();

#pragma region Das
  mnMillSecondSlow = 100;
#pragma endregion
}

ACesium3DTileset::~ACesium3DTileset() {
  this->DestroyTileset();
#if WITH_EDITOR
  FEditorDelegates::PreBeginPIE.RemoveAll(this);
#endif
}

PRAGMA_ENABLE_DEPRECATION_WARNINGS

TSoftObjectPtr<ACesiumGeoreference> ACesium3DTileset::GetGeoreference() const {
  return this->Georeference;
}

void ACesium3DTileset::SetMobility(EComponentMobility::Type NewMobility) {
  if (NewMobility != this->RootComponent->Mobility) {
    this->RootComponent->SetMobility(NewMobility);
    DestroyTileset();
  }
}

void ACesium3DTileset::SampleHeightMostDetailed(
    const TArray<FVector>& LongitudeLatitudeHeightArray,
    FCesiumSampleHeightMostDetailedCallback OnHeightsSampled) {
  // It's possible to call this function before a Tick happens, so make sure
  // that the necessary variables are resolved.
  this->ResolveGeoreference();
  this->ResolveCameraManager();
  this->ResolveCreditSystem();

  if (this->_pTileset == nullptr) {
    this->LoadTileset();
  }

  std::vector<CesiumGeospatial::Cartographic> positions;
  positions.reserve(LongitudeLatitudeHeightArray.Num());

  for (const FVector& position : LongitudeLatitudeHeightArray) {
    positions.emplace_back(CesiumGeospatial::Cartographic::fromDegrees(
        position.X,
        position.Y,
        position.Z));
  }

  auto sampleHeights = [this, &positions]() mutable {
    if (this->_pTileset) {
      return this->_pTileset->sampleHeightMostDetailed(positions)
          .catchImmediately([positions = std::move(positions)](
                                std::exception&& exception) mutable {
            std::vector<bool> sampleSuccess(positions.size(), false);
            return Cesium3DTilesSelection::SampleHeightResult{
                std::move(positions),
                std::move(sampleSuccess),
                {exception.what()}};
          });
    } else {
      std::vector<bool> sampleSuccess(positions.size(), false);
      return getAsyncSystem().createResolvedFuture(
          Cesium3DTilesSelection::SampleHeightResult{
              std::move(positions),
              std::move(sampleSuccess),
              {"Could not sample heights from tileset because it has not "
               "been created."}});
    }
  };

  sampleHeights().thenImmediately(
      [this, OnHeightsSampled = std::move(OnHeightsSampled)](
          Cesium3DTilesSelection::SampleHeightResult&& result) {
        if (!IsValid(this))
          return;

        check(result.positions.size() == result.sampleSuccess.size());

        // This should do nothing, but will prevent undefined behavior if
        // the array sizes are unexpectedly different.
        result.sampleSuccess.resize(result.positions.size(), false);

        TArray<FCesiumSampleHeightResult> sampleHeightResults;
        sampleHeightResults.Reserve(result.positions.size());

        for (size_t i = 0; i < result.positions.size(); ++i) {
          const CesiumGeospatial::Cartographic& position = result.positions[i];

          FCesiumSampleHeightResult unrealResult;
          unrealResult.LongitudeLatitudeHeight = FVector(
              CesiumUtility::Math::radiansToDegrees(position.longitude),
              CesiumUtility::Math::radiansToDegrees(position.latitude),
              position.height);
          unrealResult.SampleSuccess = result.sampleSuccess[i];

          sampleHeightResults.Emplace(std::move(unrealResult));
        }

        TArray<FString> warnings;
        warnings.Reserve(result.warnings.size());

        for (const std::string& warning : result.warnings) {
          warnings.Emplace(UTF8_TO_TCHAR(warning.c_str()));
        }

        OnHeightsSampled.ExecuteIfBound(this, sampleHeightResults, warnings);
      });
}

void ACesium3DTileset::SetGeoreference(
    TSoftObjectPtr<ACesiumGeoreference> NewGeoreference) {
  this->Georeference = NewGeoreference;
  this->InvalidateResolvedGeoreference();
  this->ResolveGeoreference();
}

ACesiumGeoreference* ACesium3DTileset::ResolveGeoreference() {
  if (IsValid(this->ResolvedGeoreference)) {
    return this->ResolvedGeoreference;
  }

  if (IsValid(this->Georeference.Get())) {
    this->ResolvedGeoreference = this->Georeference.Get();
  } else {
    this->ResolvedGeoreference =
        ACesiumGeoreference::GetDefaultGeoreferenceForActor(this);
  }

  if (this->ResolvedGeoreference) {
    UCesium3DTilesetRoot* pRoot =
        Cast<UCesium3DTilesetRoot>(this->RootComponent);
    if (pRoot) {
      this->ResolvedGeoreference->OnGeoreferenceUpdated.AddUniqueDynamic(
          pRoot,
          &UCesium3DTilesetRoot::HandleGeoreferenceUpdated);
      this->ResolvedGeoreference->OnEllipsoidChanged.AddUniqueDynamic(
          this,
          &ACesium3DTileset::HandleOnGeoreferenceEllipsoidChanged);

      // Update existing tile positions, if any.
      pRoot->HandleGeoreferenceUpdated();
    }
  }

  return this->ResolvedGeoreference;
}

void ACesium3DTileset::InvalidateResolvedGeoreference() {
  if (IsValid(this->ResolvedGeoreference)) {
    this->ResolvedGeoreference->OnGeoreferenceUpdated.RemoveAll(
        this->RootComponent);
  }
  this->ResolvedGeoreference = nullptr;
}

TSoftObjectPtr<ACesiumCreditSystem> ACesium3DTileset::GetCreditSystem() const {
  return this->CreditSystem;
}

void ACesium3DTileset::SetCreditSystem(
    TSoftObjectPtr<ACesiumCreditSystem> NewCreditSystem) {
  this->CreditSystem = NewCreditSystem;
  this->InvalidateResolvedCreditSystem();
  this->ResolveCreditSystem();
}

ACesiumCreditSystem* ACesium3DTileset::ResolveCreditSystem() {
  if (IsValid(this->ResolvedCreditSystem)) {
    return this->ResolvedCreditSystem;
  }

  if (IsValid(this->CreditSystem.Get())) {
    this->ResolvedCreditSystem = this->CreditSystem.Get();
  } else {
    this->ResolvedCreditSystem =
        ACesiumCreditSystem::GetDefaultCreditSystem(this);
  }

  // Destroy the tileset so it reconstructs with the new credit system.
  this->DestroyTileset();

  return this->ResolvedCreditSystem;
}

void ACesium3DTileset::InvalidateResolvedCreditSystem() {
  this->ResolvedCreditSystem = nullptr;
  this->DestroyTileset();
}

TSoftObjectPtr<ACesiumCameraManager>
ACesium3DTileset::GetCameraManager() const {
  return this->CameraManager;
}

void ACesium3DTileset::SetCameraManager(
    TSoftObjectPtr<ACesiumCameraManager> NewCameraManager) {
  this->CameraManager = NewCameraManager;
  this->InvalidateResolvedCameraManager();
  this->ResolveCameraManager();
}

ACesiumCameraManager* ACesium3DTileset::ResolveCameraManager() {
  if (IsValid(this->ResolvedCameraManager)) {
    return this->ResolvedCameraManager;
  }

  if (IsValid(this->CameraManager.Get())) {
    this->ResolvedCameraManager = this->CameraManager.Get();
  } else {
    this->ResolvedCameraManager =
        ACesiumCameraManager::GetDefaultCameraManager(this);
  }

  return this->ResolvedCameraManager;
}

void ACesium3DTileset::InvalidateResolvedCameraManager() {
  this->ResolvedCameraManager = nullptr;
  this->DestroyTileset();
}

void ACesium3DTileset::RefreshTileset() { this->_destroyOnNextTick = true; }

void ACesium3DTileset::TroubleshootToken() {
  OnCesium3DTilesetIonTroubleshooting.Broadcast(this);
}

void ACesium3DTileset::AddFocusViewportDelegate() {
#if WITH_EDITOR
#pragma region das
  // Das: 使用弱引用lambda，Actor销毁后自动失效，避免野指针
  FEditorDelegates::OnFocusViewportOnActors.AddWeakLambda(
      this,
#pragma endregion
      [this](const TArray<AActor*>& actors) {
        if (actors.Num() == 1 && actors[0] == this) {
          this->OnFocusEditorViewportOnThis();
        }
      });
#endif // WITH_EDITOR
}

void ACesium3DTileset::PostInitProperties() {
  UE_LOG(
      LogCesium,
      Verbose,
      TEXT("Called PostInitProperties on actor %s"),
      *this->GetName());

  Super::PostInitProperties();

  AddFocusViewportDelegate();

  UCesiumRuntimeSettings* pSettings =
      GetMutableDefault<UCesiumRuntimeSettings>();
  if (pSettings) {
    CanEnableOcclusionCulling =
        pSettings->EnableExperimentalOcclusionCullingFeature;
#if WITH_EDITOR
    pSettings->OnSettingChanged().AddUObject(
        this,
        &ACesium3DTileset::RuntimeSettingsChanged);
#endif
  }
}

#pragma region Getters / Setters

void ACesium3DTileset::SetUseLodTransitions(bool InUseLodTransitions) {
  if (InUseLodTransitions != this->UseLodTransitions) {
    this->UseLodTransitions = InUseLodTransitions;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetTilesetSource(ETilesetSource InSource) {
  if (InSource != this->TilesetSource) {
    this->DestroyTileset();
    this->TilesetSource = InSource;
  }
}

namespace {

bool MapsAreEqual(
    const TMap<FString, FString>& Lhs,
    const TMap<FString, FString>& Rhs) {
  if (Lhs.Num() != Rhs.Num()) {
    return false;
  }

  for (const auto& [Key, Value] : Lhs) {
    const FString* RhsVal = Rhs.Find(Key);
    if (!RhsVal || *RhsVal != Value) {
      return false;
    }
  }

  return true;
}

} // namespace

void ACesium3DTileset::SetRequestHeaders(
    const TMap<FString, FString>& InRequestHeaders) {
  if (!MapsAreEqual(InRequestHeaders, this->RequestHeaders)) {
    this->DestroyTileset();
    this->RequestHeaders = InRequestHeaders;
  }
}

#pragma region das
void ACesium3DTileset::SetUrl(const FString& InUrl) {
  this->SetUrlCesium(InUrl);
}

void ACesium3DTileset::SetUrlCesium(const FString& InUrl) {
#pragma endregion
  if (InUrl != this->Url) {
    if (this->TilesetSource == ETilesetSource::FromUrl) {
      this->DestroyTileset();
    }
    this->Url = InUrl;
  }
}

void ACesium3DTileset::SetIonAssetID(int64 InAssetID) {
  if (InAssetID >= 0 && InAssetID != this->IonAssetID) {
    if (this->TilesetSource == ETilesetSource::FromCesiumIon) {
      this->DestroyTileset();
    }
    this->IonAssetID = InAssetID;
  }
}

void ACesium3DTileset::SetIonAccessToken(const FString& InAccessToken) {
  if (this->IonAccessToken != InAccessToken) {
    if (this->TilesetSource == ETilesetSource::FromCesiumIon) {
      this->DestroyTileset();
    }
    this->IonAccessToken = InAccessToken;
  }
}

void ACesium3DTileset::SetCesiumIonServer(UCesiumIonServer* Server) {
  if (this->CesiumIonServer != Server) {
    if (this->TilesetSource == ETilesetSource::FromCesiumIon) {
      this->DestroyTileset();
    }
    this->CesiumIonServer = Server;
  }
}

void ACesium3DTileset::SetMaximumScreenSpaceError(
    double InMaximumScreenSpaceError) {
  if (MaximumScreenSpaceError != InMaximumScreenSpaceError) {
    MaximumScreenSpaceError = InMaximumScreenSpaceError;
    FCesiumGltfPointsSceneProxyUpdater::UpdateSettingsInProxies(this);
  }
}

bool ACesium3DTileset::GetEnableOcclusionCulling() const {
  return GetDefault<UCesiumRuntimeSettings>()
             ->EnableExperimentalOcclusionCullingFeature &&
         EnableOcclusionCulling;
}

void ACesium3DTileset::SetEnableOcclusionCulling(bool bEnableOcclusionCulling) {
  if (this->EnableOcclusionCulling != bEnableOcclusionCulling) {
    this->EnableOcclusionCulling = bEnableOcclusionCulling;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetOcclusionPoolSize(int32 newOcclusionPoolSize) {
  if (this->OcclusionPoolSize != newOcclusionPoolSize) {
    this->OcclusionPoolSize = newOcclusionPoolSize;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetDelayRefinementForOcclusion(
    bool bDelayRefinementForOcclusion) {
  if (this->DelayRefinementForOcclusion != bDelayRefinementForOcclusion) {
    this->DelayRefinementForOcclusion = bDelayRefinementForOcclusion;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetCreatePhysicsMeshes(bool bCreatePhysicsMeshes) {
  if (this->CreatePhysicsMeshes != bCreatePhysicsMeshes) {
    this->CreatePhysicsMeshes = bCreatePhysicsMeshes;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetEnableDoubleSidedCollisions(
    bool bEnableDoubleSidedCollisions) {
  if (this->EnableDoubleSidedCollisions != bEnableDoubleSidedCollisions) {
    this->EnableDoubleSidedCollisions = bEnableDoubleSidedCollisions;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetCreateNavCollision(bool bCreateNavCollision) {
  if (this->CreateNavCollision != bCreateNavCollision) {
    this->CreateNavCollision = bCreateNavCollision;
    this->DestroyTileset();
  }
}

#pragma region das
// 获取是否保留瓦块 Mesh 的 CPU 可访问数据。
bool ACesium3DTileset::GetAllowMeshCPUAccess() const
{
  return this->AllowMeshCPUAccess;
}

// 设置是否允许瓦块Mesh保留CPU可访问数据，变化时销毁并重新加载瓦块集使其对已加载瓦块生效
void ACesium3DTileset::SetAllowMeshCPUAccess(bool bInAllowMeshCPUAccess) {
  if (this->AllowMeshCPUAccess != bInAllowMeshCPUAccess) {
    this->AllowMeshCPUAccess = bInAllowMeshCPUAccess;
    this->DestroyTileset();
  }
}

// 获取是否强制禁止瓦块投射阴影。
bool ACesium3DTileset::GetForbidCastShadow() const
{
  return this->ForbidCastShadow;
}

// 设置是否强制禁止瓦块投射阴影，变化时销毁并重新加载瓦块集使其对已加载瓦块生效
void ACesium3DTileset::SetForbidCastShadow(bool bInForbidCastShadow) {
  if (this->ForbidCastShadow != bInForbidCastShadow) {
    this->ForbidCastShadow = bInForbidCastShadow;
    this->DestroyTileset();
  }
}
#pragma endregion

void ACesium3DTileset::SetAlwaysIncludeTangents(bool bAlwaysIncludeTangents) {
  if (this->AlwaysIncludeTangents != bAlwaysIncludeTangents) {
    this->AlwaysIncludeTangents = bAlwaysIncludeTangents;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetGenerateSmoothNormals(bool bGenerateSmoothNormals) {
  if (this->GenerateSmoothNormals != bGenerateSmoothNormals) {
    this->GenerateSmoothNormals = bGenerateSmoothNormals;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetEnableWaterMask(bool bEnableMask) {
  if (this->EnableWaterMask != bEnableMask) {
    this->EnableWaterMask = bEnableMask;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetIgnoreKhrMaterialsUnlit(
    bool bIgnoreKhrMaterialsUnlit) {
  if (this->IgnoreKhrMaterialsUnlit != bIgnoreKhrMaterialsUnlit) {
    this->IgnoreKhrMaterialsUnlit = bIgnoreKhrMaterialsUnlit;
    this->DestroyTileset();
  }
}

#pragma region das
// 获取是否忽略瓦块集声明的 glTF 向上轴。
bool ACesium3DTileset::GetIgnoreTilesetGltfUpAxis() const
{
  return this->IgnoreTilesetGltfUpAxis;
}

void ACesium3DTileset::SetIgnoreTilesetGltfUpAxis(bool bIgnoreTilesetGltfUpAxis)
{
  if (this->IgnoreTilesetGltfUpAxis != bIgnoreTilesetGltfUpAxis)
  {
    this->IgnoreTilesetGltfUpAxis = bIgnoreTilesetGltfUpAxis;
    this->DestroyTileset();
  }
}
#pragma endregion

#pragma region das
// 获取瓦块集材质，保留派生类重载入口。
UMaterialInterface* ACesium3DTileset::GetMaterial() const
{
  return this->Material;
}
#pragma endregion

void ACesium3DTileset::SetMaterial(UMaterialInterface* InMaterial) {
  if (this->Material != InMaterial) {
    this->Material = InMaterial;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetTranslucentMaterial(UMaterialInterface* InMaterial) {
  if (this->TranslucentMaterial != InMaterial) {
    this->TranslucentMaterial = InMaterial;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetWaterMaterial(UMaterialInterface* InMaterial) {
  if (this->WaterMaterial != InMaterial) {
    this->WaterMaterial = InMaterial;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetCustomDepthParameters(
    FCustomDepthParameters InCustomDepthParameters) {
  if (this->CustomDepthParameters != InCustomDepthParameters) {
    this->CustomDepthParameters = InCustomDepthParameters;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetReceiveDecals(bool bReceiveDecals) {
  if (this->ReceiveDecals != bReceiveDecals) {
    this->ReceiveDecals = bReceiveDecals;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetPointCloudShading(
    FCesiumPointCloudShading InPointCloudShading) {
  if (PointCloudShading != InPointCloudShading) {
    PointCloudShading = InPointCloudShading;
    FCesiumGltfPointsSceneProxyUpdater::UpdateSettingsInProxies(this);
  }
}

void ACesium3DTileset::SetRuntimeVirtualTextures(
    TArray<URuntimeVirtualTexture*> InRuntimeVirtualTextures) {
  if (this->RuntimeVirtualTextures != InRuntimeVirtualTextures) {
    this->RuntimeVirtualTextures = InRuntimeVirtualTextures;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::SetTranslucencySortPriority(
    int32 InTranslucencySortPriority) {
  if (this->TranslucencySortPriority != InTranslucencySortPriority) {
    this->TranslucencySortPriority = InTranslucencySortPriority;
    this->DestroyTileset();
  }
}

#pragma endregion

void ACesium3DTileset::PlayMovieSequencer() {
  this->_beforeMoviePreloadAncestors = this->PreloadAncestors;
  this->_beforeMoviePreloadSiblings = this->PreloadSiblings;
  this->_beforeMovieLoadingDescendantLimit = this->LoadingDescendantLimit;
  this->_beforeMovieUseLodTransitions = this->UseLodTransitions;

  this->_captureMovieMode = true;
  this->PreloadAncestors = false;
  this->PreloadSiblings = false;
  this->LoadingDescendantLimit = 10000;
  this->UseLodTransitions = false;
}

void ACesium3DTileset::StopMovieSequencer() {
  this->_captureMovieMode = false;
  this->PreloadAncestors = this->_beforeMoviePreloadAncestors;
  this->PreloadSiblings = this->_beforeMoviePreloadSiblings;
  this->LoadingDescendantLimit = this->_beforeMovieLoadingDescendantLimit;
  this->UseLodTransitions = this->_beforeMovieUseLodTransitions;
}

void ACesium3DTileset::PauseMovieSequencer() { this->StopMovieSequencer(); }

#if WITH_EDITOR
void ACesium3DTileset::OnFocusEditorViewportOnThis() {
  UE_LOG(
      LogCesium,
      Verbose,
      TEXT("Called OnFocusEditorViewportOnThis on actor %s"),
      *this->GetName());

  struct CalculateECEFCameraPosition {
    const CesiumGeospatial::Ellipsoid& ellipsoid;

    glm::dvec3 operator()(const CesiumGeometry::BoundingSphere& sphere) {
      const glm::dvec3& center = sphere.getCenter();
      glm::dmat4 ENU =
          CesiumGeospatial::GlobeTransforms::eastNorthUpToFixedFrame(
              center,
              ellipsoid);
      glm::dvec3 offset =
          sphere.getRadius() *
          glm::normalize(
              glm::dvec3(ENU[0]) + glm::dvec3(ENU[1]) + glm::dvec3(ENU[2]));
      glm::dvec3 position = center + offset;
      return position;
    }

    glm::dvec3
    operator()(const CesiumGeometry::OrientedBoundingBox& orientedBoundingBox) {
      const glm::dvec3& center = orientedBoundingBox.getCenter();
      glm::dmat4 ENU =
          CesiumGeospatial::GlobeTransforms::eastNorthUpToFixedFrame(
              center,
              ellipsoid);
      const glm::dmat3& halfAxes = orientedBoundingBox.getHalfAxes();
      glm::dvec3 offset =
          glm::length(halfAxes[0] + halfAxes[1] + halfAxes[2]) *
          glm::normalize(
              glm::dvec3(ENU[0]) + glm::dvec3(ENU[1]) + glm::dvec3(ENU[2]));
      glm::dvec3 position = center + offset;
      return position;
    }

    glm::dvec3
    operator()(const CesiumGeospatial::BoundingRegion& boundingRegion) {
      return (*this)(boundingRegion.getBoundingBox());
    }

    glm::dvec3
    operator()(const CesiumGeospatial::BoundingRegionWithLooseFittingHeights&
                   boundingRegionWithLooseFittingHeights) {
      return (*this)(boundingRegionWithLooseFittingHeights.getBoundingRegion()
                         .getBoundingBox());
    }

    glm::dvec3 operator()(const CesiumGeospatial::S2CellBoundingVolume& s2) {
      return (*this)(s2.computeBoundingRegion());
    }

    glm::dvec3
    operator()(const CesiumGeometry::BoundingCylinderRegion& cylinder) {
      return (*this)(cylinder.toOrientedBoundingBox());
    }
  };

  const Cesium3DTilesSelection::Tile* pRootTile =
      this->_pTileset ? this->_pTileset->getRootTile() : nullptr;
  if (!pRootTile) {
    return;
  }

  const Cesium3DTilesSelection::BoundingVolume& boundingVolume =
      pRootTile->getBoundingVolume();

  ACesiumGeoreference* pGeoreference = this->ResolveGeoreference();

  const CesiumGeospatial::Ellipsoid& ellipsoid =
      pGeoreference->GetEllipsoid()->GetNativeEllipsoid();

  // calculate unreal camera position
  glm::dvec3 ecefCameraPosition =
      std::visit(CalculateECEFCameraPosition{ellipsoid}, boundingVolume);
  FVector unrealCameraPosition =
      pGeoreference->TransformEarthCenteredEarthFixedPositionToUnreal(
          VecMath::createVector(ecefCameraPosition));

  // calculate unreal camera orientation
  glm::dvec3 ecefCenter =
      Cesium3DTilesSelection::getBoundingVolumeCenter(boundingVolume);
  FVector unrealCenter =
      pGeoreference->TransformEarthCenteredEarthFixedPositionToUnreal(
          VecMath::createVector(ecefCenter));

#pragma region Das
  // Das: 包围盒为Tileset原始坐标，需要叠加Actor变换（用户位置、缩放、ENU偏移）才是实际显示位置
  const FTransform& transActor = this->GetActorTransform();
  unrealCameraPosition = transActor.TransformPosition(unrealCameraPosition);
  unrealCenter = transActor.TransformPosition(unrealCenter);
#pragma endregion

  FVector unrealCameraFront =
      (unrealCenter - unrealCameraPosition).GetSafeNormal();
  FVector unrealCameraRight =
      FVector::CrossProduct(FVector::ZAxisVector, unrealCameraFront)
          .GetSafeNormal();
  FVector unrealCameraUp =
      FVector::CrossProduct(unrealCameraFront, unrealCameraRight)
          .GetSafeNormal();
  FRotator cameraRotator = FMatrix(
                               unrealCameraFront,
                               unrealCameraRight,
                               unrealCameraUp,
                               FVector::ZeroVector)
                               .Rotator();

  // Update all viewports.
  for (FLevelEditorViewportClient* LinkedViewportClient :
       GEditor->GetLevelViewportClients()) {
    // Dont move camera attach to an actor
    if (!LinkedViewportClient->IsAnyActorLocked()) {
      FViewportCameraTransform& ViewTransform =
          LinkedViewportClient->GetViewTransform();
      LinkedViewportClient->SetViewRotation(cameraRotator);
      LinkedViewportClient->SetViewLocation(unrealCameraPosition);
      LinkedViewportClient->Invalidate();
    }
  }
}
#endif

const glm::dmat4&
ACesium3DTileset::GetCesiumTilesetToUnrealRelativeWorldTransform() const {
  return Cast<UCesium3DTilesetRoot>(this->RootComponent)
      ->GetCesiumTilesetToUnrealRelativeWorldTransform();
}

void ACesium3DTileset::UpdateTransformFromCesium() {
  const glm::dmat4& CesiumToUnreal =
      this->GetCesiumTilesetToUnrealRelativeWorldTransform();
  TArray<UCesiumGltfComponent*> gltfComponents;
  this->GetComponents<UCesiumGltfComponent>(gltfComponents);

  for (UCesiumGltfComponent* pGltf : gltfComponents) {
    pGltf->UpdateTransformFromCesium(CesiumToUnreal);
  }

  if (this->BoundingVolumePoolComponent) {
    this->BoundingVolumePoolComponent->UpdateTransformFromCesium(
        CesiumToUnreal);
  }

  if (this->_pVoxelRendererComponent) {
    this->_pVoxelRendererComponent->UpdateTransformFromCesium(CesiumToUnreal);
  }
}

void ACesium3DTileset::HandleOnGeoreferenceEllipsoidChanged(
    UCesiumEllipsoid* OldEllipsoid,
    UCesiumEllipsoid* NewEllpisoid) {
  UE_LOG(LogCesium, Warning, TEXT("Ellipsoid changed"));
  this->DestroyTileset();
}

// Called when the game starts or when spawned
void ACesium3DTileset::BeginPlay() {
  Super::BeginPlay();

#pragma region Das
  mbBeginPlay = true;
	ReadSlowTilesFromJson();
#pragma endregion


  this->ResolveGeoreference();
  this->ResolveCameraManager();
  this->ResolveCreditSystem();

  this->LoadTileset();

  // Search for level sequence.
  for (auto sequenceActorIt = TActorIterator<ALevelSequenceActor>(GetWorld());
       sequenceActorIt;
       ++sequenceActorIt) {
    ALevelSequenceActor* sequenceActor = *sequenceActorIt;

    if (!IsValid(sequenceActor->GetSequencePlayer())) {
      continue;
    }

    FScriptDelegate playMovieSequencerDelegate;
    playMovieSequencerDelegate.BindUFunction(this, FName("PlayMovieSequencer"));
    sequenceActor->GetSequencePlayer()->OnPlay.Add(playMovieSequencerDelegate);

    FScriptDelegate stopMovieSequencerDelegate;
    stopMovieSequencerDelegate.BindUFunction(this, FName("StopMovieSequencer"));
    sequenceActor->GetSequencePlayer()->OnStop.Add(stopMovieSequencerDelegate);

    FScriptDelegate pauseMovieSequencerDelegate;
    pauseMovieSequencerDelegate.BindUFunction(
        this,
        FName("PauseMovieSequencer"));
    sequenceActor->GetSequencePlayer()->OnPause.Add(
        pauseMovieSequencerDelegate);
  }
}

void ACesium3DTileset::OnConstruction(const FTransform& Transform) {
  this->ResolveGeoreference();
  this->ResolveCameraManager();
  this->ResolveCreditSystem();

#if WITH_EDITOR
  FEditorDelegates::PreBeginPIE.AddUObject(
      this,
      &ACesium3DTileset::OnPreBeginPIE);
#endif

  this->LoadTileset();

  // Hide all existing tiles. The still-visible ones will be shown next time we
  // tick. But if update is suspended, leave the components in their current
  // state.
  if (!this->SuspendUpdate) {
    TArray<UCesiumGltfComponent*> gltfComponents;
    this->GetComponents<UCesiumGltfComponent>(gltfComponents);

    for (UCesiumGltfComponent* pGltf : gltfComponents) {
      if (pGltf && IsValid(pGltf) && pGltf->IsVisible()) {
        pGltf->SetVisibility(false, true);
        pGltf->SetCollisionEnabled(ECollisionEnabled::NoCollision);
      }
    }
  }
}

void ACesium3DTileset::NotifyHit(
    UPrimitiveComponent* MyComp,
    AActor* Other,
    UPrimitiveComponent* OtherComp,
    bool bSelfMoved,
    FVector HitLocation,
    FVector HitNormal,
    FVector NormalImpulse,
    const FHitResult& Hit) {
  // std::cout << "Hit face index: " << Hit.FaceIndex << std::endl;

  // FHitResult detailedHit;
  // FCollisionQueryParams params;
  // params.bReturnFaceIndex = true;
  // params.bTraceComplex = true;
  // MyComp->LineTraceComponent(detailedHit, Hit.TraceStart, Hit.TraceEnd,
  // params);

  // std::cout << "Hit face index 2: " << detailedHit.FaceIndex << std::endl;
}

void ACesium3DTileset::UpdateLoadStatus() {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::UpdateLoadStatus)

  float nativeLoadProgress = this->_pTileset->computeLoadProgress();

  // If native tileset still loading, just copy its progress
  if (nativeLoadProgress < 100) {
    this->LoadProgress = nativeLoadProgress;
    return;
  }

  // Native tileset is 100% loaded, but there might be a few frames where
  // nothing needs to be loaded as we are waiting for occlusion results to come
  // back, which means we are not done with loading all the tiles in the tileset
  // yet. Interpret this as 99% (almost) done
  if (this->_lastTilesWaitingForOcclusionResults > 0) {
    this->LoadProgress = 99;
    return;
  }

  // If we have tiles to hide next frame, we haven't completely finished loading
  // yet. We need to tick once more. We're really close to done.
  if (!this->_tilesToHideNextFrame.empty()) {
    this->LoadProgress = glm::min(this->LoadProgress, 99.9999f);
    return;
  }

  // We can now report 100 percent loaded
  float lastLoadProgress = this->LoadProgress;
  this->LoadProgress = 100;

#pragma region das
  this->LogLod0GaussianLoadTime();
#pragma endregion

  // Only broadcast the update when we first hit 100%, not everytime
  if (lastLoadProgress != LoadProgress) {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::BroadcastOnTilesetLoaded)

    // Tileset just finished loading, we broadcast the update
    UE_LOG(LogCesium, Verbose, TEXT("Broadcasting OnTileLoaded"));
    OnTilesetLoaded.Broadcast();
  }
}

namespace {
const TSharedRef<CesiumViewExtension, ESPMode::ThreadSafe>&
getCesiumViewExtension() {
  static TSharedRef<CesiumViewExtension, ESPMode::ThreadSafe>
      cesiumViewExtension =
          GEngine->ViewExtensions->NewExtension<CesiumViewExtension>();
  return cesiumViewExtension;
}

CesiumImage::SupportedGpuCompressedPixelFormats
getSupportedGpuCompressedPixelFormats() {
  CesiumImage::SupportedGpuCompressedPixelFormats supportedFormats;
  supportedFormats.ETC1_RGB = GPixelFormats[EPixelFormat::PF_ETC1].Supported;
  supportedFormats.ETC2_RGBA =
      GPixelFormats[EPixelFormat::PF_ETC2_RGBA].Supported;
  supportedFormats.BC1_RGB = GPixelFormats[EPixelFormat::PF_DXT1].Supported;
  supportedFormats.BC3_RGBA = GPixelFormats[EPixelFormat::PF_DXT5].Supported;
  supportedFormats.BC4_R = GPixelFormats[EPixelFormat::PF_BC4].Supported;
  supportedFormats.BC5_RG = GPixelFormats[EPixelFormat::PF_BC5].Supported;
  supportedFormats.BC7_RGBA = GPixelFormats[EPixelFormat::PF_BC7].Supported;
  supportedFormats.ASTC_4x4_RGBA =
      GPixelFormats[EPixelFormat::PF_ASTC_4x4].Supported;
  supportedFormats.PVRTC2_4_RGBA =
      GPixelFormats[EPixelFormat::PF_PVRTC2].Supported;
  supportedFormats.ETC2_EAC_R11 =
      GPixelFormats[EPixelFormat::PF_ETC2_R11_EAC].Supported;
  supportedFormats.ETC2_EAC_RG11 =
      GPixelFormats[EPixelFormat::PF_ETC2_RG11_EAC].Supported;
  return supportedFormats;
}
} // namespace

#pragma region Das
GltfCreateProcessBase* ACesium3DTileset::CreateGltfCreateProcess(
    Cesium3DTilesSelection::TileLoadResult& tileLoadResult) {
  return nullptr;
}
#pragma endregion

#pragma region das
bool ACesium3DTileset::ShouldLoadTileset() const
{
  // Existing tilesets load immediately unless a derived class defers them.
  return true;
}
#pragma endregion

void ACesium3DTileset::LoadTileset() {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::LoadTileset)

  if (this->_pTileset) {
    // Tileset already loaded, do nothing.
    return;
  }

#pragma region das
  // Construction and BeginPlay must respect asynchronous configuration waits.
  if (!this->ShouldLoadTileset()) {
    return;
  }
#pragma endregion

  UWorld* pWorld = this->GetWorld();
  if (!pWorld) {
    return;
  }

  AWorldSettings* pWorldSettings = pWorld->GetWorldSettings();
  if (pWorldSettings && pWorldSettings->bEnableWorldBoundsChecks) {
#pragma region das
    UE_LOG(
        LogCesium,
        Warning,
        TEXT(
            "\"Enable World Bounds Checks\" in the world settings is currently enabled. Please consider disabling it to avoid potential issues."));
#pragma endregion
  }

  // Make sure we have a valid Cesium ion server if we need one.
  if (this->TilesetSource == ETilesetSource::FromCesiumIon &&
      !IsValid(this->CesiumIonServer)) {
    this->Modify();
    this->CesiumIonServer = UCesiumIonServer::GetServerForNewObjects();
  }

  const TSharedRef<CesiumViewExtension, ESPMode::ThreadSafe>&
      cesiumViewExtension = getCesiumViewExtension();
  const std::shared_ptr<CesiumAsync::IAssetAccessor>& pAssetAccessor =
      getAssetAccessor();
  const CesiumAsync::AsyncSystem& asyncSystem = getAsyncSystem();

  // Both the feature flag and the CesiumViewExtension are global, not owned by
  // the Tileset. We're just applying one to the other here out of convenience.
  cesiumViewExtension->SetEnabled(
      GetDefault<UCesiumRuntimeSettings>()
          ->EnableExperimentalOcclusionCullingFeature);

  TArray<UCesiumRasterOverlay*> rasterOverlays;
  this->GetComponents<UCesiumRasterOverlay>(rasterOverlays);

  TArray<UCesiumTileExcluder*> tileExcluders;
  this->GetComponents<UCesiumTileExcluder>(tileExcluders);

  // Check if this component exists for backwards compatibility.
  PRAGMA_DISABLE_DEPRECATION_WARNINGS
  const UDEPRECATED_CesiumEncodedMetadataComponent* pEncodedMetadataComponent =
      this->FindComponentByClass<UDEPRECATED_CesiumEncodedMetadataComponent>();

  this->_metadataDescription_DEPRECATED = std::nullopt;
  if (pEncodedMetadataComponent) {
    UE_LOG(
        LogCesium,
        Warning,
        TEXT(
            "CesiumEncodedMetadataComponent is deprecated. Use CesiumFeaturesMetadataComponent instead."));
    this->_metadataDescription_DEPRECATED = {
        pEncodedMetadataComponent->FeatureTables,
        pEncodedMetadataComponent->FeatureTextures};
  }
  PRAGMA_ENABLE_DEPRECATION_WARNINGS

  this->_cesiumViewExtension = cesiumViewExtension;

  if (GetDefault<UCesiumRuntimeSettings>()
          ->EnableExperimentalOcclusionCullingFeature &&
      this->EnableOcclusionCulling && !this->BoundingVolumePoolComponent) {
    const glm::dmat4& cesiumToUnreal =
        GetCesiumTilesetToUnrealRelativeWorldTransform();
    this->BoundingVolumePoolComponent =
        NewObject<UCesiumBoundingVolumePoolComponent>(this);
    this->BoundingVolumePoolComponent->SetFlags(
        RF_Transient | RF_DuplicateTransient | RF_TextExportTransient);
    this->BoundingVolumePoolComponent->RegisterComponent();
    this->BoundingVolumePoolComponent->UpdateTransformFromCesium(
        cesiumToUnreal);
  }

  if (this->BoundingVolumePoolComponent) {
    this->BoundingVolumePoolComponent->initPool(this->OcclusionPoolSize);
  }

  CesiumGeospatial::Ellipsoid pNativeEllipsoid =
      this->ResolveGeoreference()->GetEllipsoid()->GetNativeEllipsoid();

  ACesiumCreditSystem* pCreditSystem = this->ResolvedCreditSystem;

  Cesium3DTilesSelection::TilesetExternals externals{
      pAssetAccessor,
      std::make_shared<UnrealPrepareRendererResources>(this),
      asyncSystem,
      pCreditSystem ? pCreditSystem->GetExternalCreditSystem() : nullptr,
      spdlog::default_logger(),
      (GetDefault<UCesiumRuntimeSettings>()
           ->EnableExperimentalOcclusionCullingFeature &&
       this->EnableOcclusionCulling && this->BoundingVolumePoolComponent)
          ? this->BoundingVolumePoolComponent->getPool()
          : nullptr,
      Cesium3DTilesSelection::TilesetSharedAssetSystem::getDefault(),
      this->_pGltfModifier};

  this->_startTime = std::chrono::high_resolution_clock::now();

  this->LoadProgress = 0;

  Cesium3DTilesSelection::TilesetOptions options;
#pragma region das
  options.loadOnlyLod0 = this->ShouldLoadOnlyLod0();
  this->mbLoggedLod0GaussianLoadTime = false;
#pragma endregion

  options.ellipsoid = pNativeEllipsoid;

  options.enableOcclusionCulling =
      GetDefault<UCesiumRuntimeSettings>()
          ->EnableExperimentalOcclusionCullingFeature &&
      this->EnableOcclusionCulling;
  options.delayRefinementForOcclusion = this->DelayRefinementForOcclusion;

  options.showCreditsOnScreen = ShowCreditsOnScreen;

  options.loadErrorCallback =
      [this](const Cesium3DTilesSelection::TilesetLoadFailureDetails& details) {
        static_assert(
            uint8_t(ECesium3DTilesetLoadType::CesiumIon) ==
            uint8_t(Cesium3DTilesSelection::TilesetLoadType::CesiumIon));
        static_assert(
            uint8_t(ECesium3DTilesetLoadType::TilesetJson) ==
            uint8_t(Cesium3DTilesSelection::TilesetLoadType::TilesetJson));
        static_assert(
            uint8_t(ECesium3DTilesetLoadType::Unknown) ==
            uint8_t(Cesium3DTilesSelection::TilesetLoadType::Unknown));

        uint8_t typeValue = uint8_t(details.type);
        assert(
            uint8_t(details.type) <=
            uint8_t(Cesium3DTilesSelection::TilesetLoadType::TilesetJson));
        assert(this->_pTileset == details.pTileset);

        FCesium3DTilesetLoadFailureDetails ueDetails{};
        ueDetails.Tileset = this;
        ueDetails.Type = ECesium3DTilesetLoadType(typeValue);
        ueDetails.HttpStatusCode = details.statusCode;
        ueDetails.Message = UTF8_TO_TCHAR(details.message.c_str());

        // Broadcast the event from the game thread.
        // Even if we're already in the game thread, let the stack unwind.
        // Otherwise actions that destroy the Tileset will cause a deadlock.
        AsyncTask(
            ENamedThreads::GameThread,
            [ueDetails = std::move(ueDetails)]() {
              OnCesium3DTilesetLoadFailure.Broadcast(ueDetails);
            });
      };

  // Generous per-frame time limits for loading / unloading on main thread.
  options.mainThreadLoadingTimeLimit = 5.0;
  options.tileCacheUnloadTimeLimit = 5.0;

  options.contentOptions.generateMissingNormalsSmooth =
      this->GenerateSmoothNormals;
  options.contentOptions.enableWaterMask = this->EnableWaterMask;
  options.contentOptions.ktx2TranscodeTargets =
      CesiumImage::Ktx2TranscodeTargets(
          getSupportedGpuCompressedPixelFormats(),
          false);
  options.contentOptions.applyTextureTransform = false;

  // Most of these primitive modes are not supported in Unreal. The exception is
  // TRIANGLE_STRIP, but it would require creating a custom render proxy to
  // switch to the desired mode.
  options.contentOptions.primitiveModeOptions.convertLineLoop = true;
  options.contentOptions.primitiveModeOptions.convertLineStrip = true;
  options.contentOptions.primitiveModeOptions.convertTriangleStrip = true;
  options.contentOptions.primitiveModeOptions.convertTriangleFan = true;

  options.requestHeaders.reserve(this->RequestHeaders.Num());

  for (const auto& [Key, Value] : this->RequestHeaders) {
    options.requestHeaders.emplace_back(CesiumAsync::IAssetAccessor::THeader{
        TCHAR_TO_UTF8(*Key),
        TCHAR_TO_UTF8(*Value)});
  }

#pragma region Das
  CreateTileset(externals, options);
#pragma endregion

  this->_pFeaturesMetadataComponent =
      this->FindComponentByClass<UCesiumFeaturesMetadataComponent>();

  if (this->_pFeaturesMetadataComponent.IsValid()) {
    this->_pFeaturesMetadataComponent->SyncStatistics();
  }

  this->_pVoxelMetadataComponent =
      this->FindComponentByClass<UCesiumVoxelMetadataComponent>();

#ifdef CESIUM_DEBUG_TILE_STATES
  FString dbDirectory = FPaths::Combine(
      FPaths::ProjectSavedDir(),
      TEXT("CesiumDebugTileStateDatabase"));

  IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
  if (!PlatformFile.DirectoryExists(*dbDirectory)) {
    PlatformFile.CreateDirectory(*dbDirectory);
  }

  FString dbFile =
      FPaths::Combine(dbDirectory, this->GetName() + TEXT(".sqlite"));
  this->_pStateDebug =
      MakeUnique<Cesium3DTilesSelection::DebugTileStateDatabase>(
          TCHAR_TO_UTF8(*dbFile));
#endif

  this->_pTileset->getRootTileAvailableEvent().thenInMainThread([this]() {
    if (!IsValid(this)) {
      return;
    }

    const Cesium3DTilesSelection::Tile* pRootTile =
        this->_pTileset ? this->_pTileset->getRootTile() : nullptr;

    const Cesium3DTilesSelection::TileExternalContent* pExternalContent =
        pRootTile ? pRootTile->getContent().getExternalContent() : nullptr;
    if (!pExternalContent) {
      return;
    }

    const auto* pVoxelExtension = pExternalContent->getExtension<
        Cesium3DTiles::ExtensionContent3dTilesContentVoxels>();
    if (pVoxelExtension) {
      this->createVoxelRenderer(*pVoxelExtension);
    }

    if (this->_pVoxelMetadataComponent.IsValid()) {
      this->_pVoxelMetadataComponent->SyncStatistics();
    }
  });

  for (UCesiumRasterOverlay* pOverlay : rasterOverlays) {
    if (pOverlay->IsActive()) {
      pOverlay->AddToTileset();
    }
  }

  for (UCesiumTileExcluder* pTileExcluder : tileExcluders) {
    if (pTileExcluder->IsActive()) {
      pTileExcluder->AddToTileset();
    }
  }

  switch (this->TilesetSource) {
  case ETilesetSource::FromEllipsoid:
    UE_LOG(LogCesium, Log, TEXT("Loading tileset from ellipsoid done"));
    break;
  case ETilesetSource::FromUrl:
    UE_LOG(
        LogCesium,
        Log,
        TEXT("Loading tileset from URL %s done"),
        *this->Url);
    break;
  case ETilesetSource::FromCesiumIon:
#pragma region das
    UE_LOG(
        LogCesium,
        Log,
        TEXT("Loading tileset for asset ID %lld done"),
        this->IonAssetID);
#pragma endregion
    break;
  }

  switch (ApplyDpiScaling) {
  case (EApplyDpiScaling::UseProjectDefault):
    _scaleUsingDPI =
        GetDefault<UCesiumRuntimeSettings>()->ScaleLevelOfDetailByDPI;
    break;
  case (EApplyDpiScaling::Yes):
    _scaleUsingDPI = true;
    break;
  case (EApplyDpiScaling::No):
    _scaleUsingDPI = false;
    break;
  default:
    _scaleUsingDPI = true;
  }
}

void ACesium3DTileset::DestroyTileset() {
#pragma region das
  // 内容释放前推进代次，避免高斯队列复用旧瓦块。
  ++this->mnGaussianSplatContentGeneration;
  this->maTilesetViews.clear();
#pragma endregion
  if (this->_cesiumViewExtension) {
    this->_cesiumViewExtension = nullptr;
  }

  switch (this->TilesetSource) {
  case ETilesetSource::FromEllipsoid:
    UE_LOG(LogCesium, Verbose, TEXT("Destroying tileset from ellipsoid"));
    break;
  case ETilesetSource::FromUrl:
    UE_LOG(
        LogCesium,
        Verbose,
        TEXT("Destroying tileset from URL %s"),
        *this->Url);
    break;
  case ETilesetSource::FromCesiumIon:
#pragma region das
    UE_LOG(
        LogCesium,
        Verbose,
        TEXT("Destroying tileset for asset ID %lld"),
        this->IonAssetID);
#pragma endregion
    break;
  }

  // The way CesiumRasterOverlay::add is currently implemented, destroying the
  // tileset without removing overlays will make it impossible to add it again
  // once a new tileset is created (e.g. when switching between terrain
  // assets)
  TArray<UCesiumRasterOverlay*> rasterOverlays;
  this->GetComponents<UCesiumRasterOverlay>(rasterOverlays);
  for (UCesiumRasterOverlay* pOverlay : rasterOverlays) {
    if (pOverlay->IsActive()) {
      pOverlay->RemoveFromTileset();
    }
  }

  TArray<UCesiumTileExcluder*> tileExcluders;
  this->GetComponents<UCesiumTileExcluder>(tileExcluders);
  for (UCesiumTileExcluder* pTileExcluder : tileExcluders) {
    if (pTileExcluder->IsActive()) {
      pTileExcluder->RemoveFromTileset();
    }
  }

  if (this->_pFeaturesMetadataComponent.IsValid()) {
    this->_pFeaturesMetadataComponent->InterruptSync();
  }

  if (this->_pVoxelMetadataComponent.IsValid()) {
    this->_pVoxelMetadataComponent->InterruptSync();
  }

  if (this->_pVoxelRendererComponent) {
    CesiumLifetime::destroyComponentRecursively(this->_pVoxelRendererComponent);
    this->_pVoxelRendererComponent = nullptr;
  }

  // Tiles are about to be deleted, so we should not keep raw pointers on them.
  // This would crash in Tick() when if refresh events were triggered
  // frequently.
  this->_tilesToHideNextFrame.clear();
#pragma region das
#pragma endregion

  if (!this->_pTileset) {
    return;
  }

  // Don't allow this Cesium3DTileset to be fully destroyed until
  // any cesium-native Tilesets it created have wrapped up any async
  // operations in progress and have been fully destroyed.
  // See IsReadyForFinishDestroy.
  ++this->_tilesetsBeingDestroyed;
  this->_pTileset->getAsyncDestructionCompleteEvent().thenInMainThread(
      [this]() { --this->_tilesetsBeingDestroyed; });
  this->_pTileset.Reset();

  switch (this->TilesetSource) {
  case ETilesetSource::FromEllipsoid:
    UE_LOG(LogCesium, Verbose, TEXT("Destroying tileset from ellipsoid done"));
    break;
  case ETilesetSource::FromUrl:
    UE_LOG(
        LogCesium,
        Verbose,
        TEXT("Destroying tileset from URL %s done"),
        *this->Url);
    break;
  case ETilesetSource::FromCesiumIon:
#pragma region das
    UE_LOG(
        LogCesium,
        Verbose,
        TEXT("Destroying tileset for asset ID %lld done"),
        this->IonAssetID);
#pragma endregion
    break;
  }
}

#pragma region das
// 保留 GetCameras 的虚函数派发。
std::vector<FCesiumCamera> ACesium3DTileset::CollectCameras()
{
  return this->GetCameras();
}

// 保持弱引用语义。
TWeakObjectPtr<UCesiumFeaturesMetadataComponent> ACesium3DTileset::GetFeaturesMetadataComponent() const
{
  return this->_pFeaturesMetadataComponent;
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
// 未配置旧版元数据时返回空指针。
const FMetadataDescription* ACesium3DTileset::GetEncodedMetadataDescription_DEPRECATED() const
{
  return this->_metadataDescription_DEPRECATED
      ? &*this->_metadataDescription_DEPRECATED
      : nullptr;
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

// 查询现有体素渲染组件，不创建新对象。
UCesiumVoxelRendererComponent* ACesium3DTileset::GetVoxelRendererComponent() const
{
  return this->_pVoxelRendererComponent;
}
#pragma endregion

#pragma region Das
std::vector<FCesiumCamera> ACesium3DTileset::GetCameras(){
#pragma endregion
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::CollectCameras)
  ACesiumCameraManager* pCameraManager = this->ResolvedCameraManager;
  std::vector<FCesiumCamera> cameras;
  if (pCameraManager && pCameraManager->UsePlayerCameras) {
    std::vector<FCesiumCamera> playerCameras = this->GetPlayerCameras();
    cameras.insert(
        cameras.end(),
        std::make_move_iterator(playerCameras.begin()),
        std::make_move_iterator(playerCameras.end()));
  }
  std::vector<FCesiumCamera> sceneCaptures = this->GetSceneCaptures();
  cameras.insert(
      cameras.end(),
      std::make_move_iterator(sceneCaptures.begin()),
      std::make_move_iterator(sceneCaptures.end()));

#if WITH_EDITOR
  if (pCameraManager && pCameraManager->UseEditorCameras) {
    std::vector<FCesiumCamera> editorCameras = this->GetEditorCameras();
    cameras.insert(
        cameras.end(),
        std::make_move_iterator(editorCameras.begin()),
        std::make_move_iterator(editorCameras.end()));
  }
#endif

  if (pCameraManager) {
    std::vector<FCesiumCamera> extraCameras = pCameraManager->GetAllCameras();
    cameras.insert(cameras.end(), extraCameras.begin(), extraCameras.end());
  }

  return cameras;
}

#pragma region Camera Collections

std::vector<FCesiumCamera> ACesium3DTileset::GetPlayerCameras() const {
  UWorld* pWorld = this->GetWorld();
  if (!pWorld) {
    return {};
  }

  double worldToMeters = 100.0;
  AWorldSettings* pWorldSettings = pWorld->GetWorldSettings();
  if (pWorldSettings) {
    worldToMeters = pWorldSettings->WorldToMeters;
  }

  TSharedPtr<IStereoRendering, ESPMode::ThreadSafe> pStereoRendering = nullptr;
  if (GEngine) {
    pStereoRendering = GEngine->StereoRenderingDevice;
  }

  bool useStereoRendering = false;
  if (pStereoRendering && pStereoRendering->IsStereoEnabled()) {
    useStereoRendering = true;
  }

  std::vector<FCesiumCamera> cameras;
  cameras.reserve(pWorld->GetNumPlayerControllers());

  for (auto playerControllerIt = pWorld->GetPlayerControllerIterator();
       playerControllerIt;
       playerControllerIt++) {
    const TWeakObjectPtr<APlayerController> pPlayerController =
        *playerControllerIt;
    if (pPlayerController == nullptr) {
      continue;
    }

    const APlayerCameraManager* pPlayerCameraManager =
        pPlayerController->PlayerCameraManager;

    if (!pPlayerCameraManager) {
      continue;
    }

    double fov = pPlayerCameraManager->GetFOVAngle();

    FVector location;
    FRotator rotation;
    pPlayerController->GetPlayerViewPoint(location, rotation);

    int32 sizeX, sizeY;
    pPlayerController->GetViewportSize(sizeX, sizeY);
    if (sizeX < 1 || sizeY < 1) {
      continue;
    }

    float dpiScalingFactor = 1.0f;
    if (this->_scaleUsingDPI) {
      ULocalPlayer* LocPlayer = Cast<ULocalPlayer>(pPlayerController->Player);
      if (LocPlayer && LocPlayer->ViewportClient) {
        dpiScalingFactor = LocPlayer->ViewportClient->GetDPIScale();
      }
    }

    if (useStereoRendering) {
      const auto leftEye = EStereoscopicEye::eSSE_LEFT_EYE;
      const auto rightEye = EStereoscopicEye::eSSE_RIGHT_EYE;

      uint32 stereoLeftSizeX = static_cast<uint32>(sizeX);
      uint32 stereoLeftSizeY = static_cast<uint32>(sizeY);
      uint32 stereoRightSizeX = static_cast<uint32>(sizeX);
      uint32 stereoRightSizeY = static_cast<uint32>(sizeY);
      if (useStereoRendering) {
        int32 _x;
        int32 _y;

        pStereoRendering
            ->AdjustViewRect(leftEye, _x, _y, stereoLeftSizeX, stereoLeftSizeY);

        pStereoRendering->AdjustViewRect(
            rightEye,
            _x,
            _y,
            stereoRightSizeX,
            stereoRightSizeY);
      }

      FVector2D stereoLeftSize(stereoLeftSizeX, stereoLeftSizeY);
      FVector2D stereoRightSize(stereoRightSizeX, stereoRightSizeY);

      if (stereoLeftSize.X >= 1.0 && stereoLeftSize.Y >= 1.0) {
        FVector leftEyeLocation = location;
        FRotator leftEyeRotation = rotation;
        pStereoRendering->CalculateStereoViewOffset(
            leftEye,
            leftEyeRotation,
            worldToMeters,
            leftEyeLocation);

        FMatrix projection =
            pStereoRendering->GetStereoProjectionMatrix(leftEye);

        // TODO: consider assymetric frustums using 4 fovs
        double one_over_tan_half_hfov = projection.M[0][0];

        double hfov =
            glm::degrees(2.0 * glm::atan(1.0 / one_over_tan_half_hfov));

        cameras.emplace_back(
            stereoLeftSize,
            leftEyeLocation,
            leftEyeRotation,
            hfov);
      }

      if (stereoRightSize.X >= 1.0 && stereoRightSize.Y >= 1.0) {
        FVector rightEyeLocation = location;
        FRotator rightEyeRotation = rotation;
        pStereoRendering->CalculateStereoViewOffset(
            rightEye,
            rightEyeRotation,
            worldToMeters,
            rightEyeLocation);

        FMatrix projection =
            pStereoRendering->GetStereoProjectionMatrix(rightEye);

        double one_over_tan_half_hfov = projection.M[0][0];

        double hfov =
            glm::degrees(2.0f * glm::atan(1.0f / one_over_tan_half_hfov));

        cameras.emplace_back(
            stereoRightSize,
            rightEyeLocation,
            rightEyeRotation,
            hfov);
      }
    } else {
      cameras.emplace_back(
          FVector2D(sizeX / dpiScalingFactor, sizeY / dpiScalingFactor),
          location,
          rotation,
          fov);
    }
  }

  return cameras;
}

std::vector<FCesiumCamera> ACesium3DTileset::GetSceneCaptures() const {
  TArray<AActor*> sceneCaptures;
  ACesiumCameraManager* pCameraManager = this->ResolvedCameraManager;
  if (pCameraManager) {
    if (pCameraManager->UseSceneCapturesInLevel) {
      static TSubclassOf<ASceneCapture2D> SceneCapture2D =
          ASceneCapture2D::StaticClass();
      UGameplayStatics::GetAllActorsOfClass(
          this,
          SceneCapture2D,
          sceneCaptures);
    } else {
      for (auto sceneCaptureActor : pCameraManager->SceneCaptures) {
        sceneCaptures.Push(sceneCaptureActor.Get());
      }
    }
  }

  std::vector<FCesiumCamera> cameras;
  cameras.reserve(sceneCaptures.Num());

  for (AActor* pActor : sceneCaptures) {
    ASceneCapture2D* pSceneCapture = static_cast<ASceneCapture2D*>(pActor);
    if (!pSceneCapture) {
      continue;
    }

    USceneCaptureComponent2D* pSceneCaptureComponent =
        pSceneCapture->GetCaptureComponent2D();
    if (!pSceneCaptureComponent) {
      continue;
    }

    if (pSceneCaptureComponent->ProjectionType !=
        ECameraProjectionMode::Type::Perspective) {
      continue;
    }

    UTextureRenderTarget2D* pRenderTarget =
        pSceneCaptureComponent->TextureTarget;
    if (!pRenderTarget) {
      continue;
    }

    FVector2D renderTargetSize(pRenderTarget->SizeX, pRenderTarget->SizeY);
    if (renderTargetSize.X < 1.0 || renderTargetSize.Y < 1.0) {
      continue;
    }

    FVector captureLocation = pSceneCaptureComponent->GetComponentLocation();
    FRotator captureRotation = pSceneCaptureComponent->GetComponentRotation();
    double captureFov = pSceneCaptureComponent->FOVAngle;

    cameras.emplace_back(
        renderTargetSize,
        captureLocation,
        captureRotation,
        captureFov);
  }

  return cameras;
}

/*static*/ Cesium3DTilesSelection::ViewState
ACesium3DTileset::CreateViewStateFromViewParameters(
    const FCesiumCamera& camera,
    const glm::dmat4& unrealWorldToTileset,
    UCesiumEllipsoid* ellipsoid) {
  double horizontalFieldOfView = 0.0;
  FRotator cameraRotation;
  FVector cameraLocation;
  if (camera.ParameterSource == ECameraParameterSource::Manual) {
    horizontalFieldOfView = FMath::DegreesToRadians(camera.FieldOfViewDegrees);
    cameraRotation = camera.Rotation;
    cameraLocation = camera.Location;
  } else {
    horizontalFieldOfView =
        FMath::DegreesToRadians(camera.CameraComponent->FieldOfView);
    cameraRotation = camera.CameraComponent->GetComponentRotation();
    cameraLocation = camera.CameraComponent->GetComponentLocation();
  }

  double actualAspectRatio;
  glm::dvec2 size(camera.ViewportSize.X, camera.ViewportSize.Y);

  if (camera.OverrideAspectRatio != 0.0f) {
    // Use aspect ratio and recompute effective viewport size after black bars
    // are added.
    actualAspectRatio = camera.OverrideAspectRatio;
    double computedX = actualAspectRatio * camera.ViewportSize.Y;
    double computedY = camera.ViewportSize.Y / actualAspectRatio;

    double barWidth = camera.ViewportSize.X - computedX;
    double barHeight = camera.ViewportSize.Y - computedY;

    if (barWidth > 0.0 && barWidth > barHeight) {
      // Black bars on the sides
      size.x = computedX;
    } else if (barHeight > 0.0 && barHeight > barWidth) {
      // Black bars on the top and bottom
      size.y = computedY;
    }
  } else {
    actualAspectRatio = camera.ViewportSize.X / camera.ViewportSize.Y;
  }

  double verticalFieldOfView =
      atan(tan(horizontalFieldOfView * 0.5) / actualAspectRatio) * 2.0;

  FVector direction = cameraRotation.RotateVector(FVector(1.0f, 0.0f, 0.0f));
  FVector up = cameraRotation.RotateVector(FVector(0.0f, 0.0f, 1.0f));

  glm::dvec3 tilesetCameraLocation = glm::dvec3(
      unrealWorldToTileset *
      glm::dvec4(cameraLocation.X, cameraLocation.Y, cameraLocation.Z, 1.0));
  glm::dvec3 tilesetCameraFront = glm::normalize(glm::dvec3(
      unrealWorldToTileset *
      glm::dvec4(direction.X, direction.Y, direction.Z, 0.0)));
  glm::dvec3 tilesetCameraUp = glm::normalize(
      glm::dvec3(unrealWorldToTileset * glm::dvec4(up.X, up.Y, up.Z, 0.0)));

  return Cesium3DTilesSelection::ViewState(
      tilesetCameraLocation,
      tilesetCameraFront,
      tilesetCameraUp,
      size,
      horizontalFieldOfView,
      verticalFieldOfView,
      ellipsoid->GetNativeEllipsoid());
}

#if WITH_EDITOR
std::vector<FCesiumCamera> ACesium3DTileset::GetEditorCameras() const {
  if (!GEditor) {
    return {};
  }

  UWorld* pWorld = this->GetWorld();
  if (!IsValid(pWorld)) {
    return {};
  }

  // Do not include editor cameras when running in a game world (which includes
  // Play-in-Editor)
  if (pWorld->IsGameWorld()) {
    return {};
  }

  const TArray<FEditorViewportClient*>& viewportClients =
      GEditor->GetAllViewportClients();

  std::vector<FCesiumCamera> cameras;
  cameras.reserve(viewportClients.Num());

  for (FEditorViewportClient* pEditorViewportClient : viewportClients) {
    if (!pEditorViewportClient) {
      continue;
    }

    if (!pEditorViewportClient->IsVisible() ||
        !pEditorViewportClient->IsRealtime() ||
        !pEditorViewportClient->IsPerspective()) {
      continue;
    }

    FRotator rotation;
    if (pEditorViewportClient->bUsingOrbitCamera) {
      rotation = (pEditorViewportClient->GetLookAtLocation() -
                  pEditorViewportClient->GetViewLocation())
                     .Rotation();
    } else {
      rotation = pEditorViewportClient->GetViewRotation();
    }

    const FVector& location = pEditorViewportClient->GetViewLocation();
    double fov = pEditorViewportClient->ViewFOV;
    FIntPoint offset;
    FIntPoint size;
    pEditorViewportClient->GetViewportDimensions(offset, size);

    if (size.X < 1 || size.Y < 1) {
      continue;
    }

    if (this->_scaleUsingDPI) {
      float dpiScalingFactor = pEditorViewportClient->GetDPIScale();
      size.X = static_cast<float>(size.X) / dpiScalingFactor;
      size.Y = static_cast<float>(size.Y) / dpiScalingFactor;
    }

    if (pEditorViewportClient->IsAspectRatioConstrained()) {
      cameras.emplace_back(
          size,
          location,
          rotation,
          fov,
          pEditorViewportClient->AspectRatio);
    } else {
      cameras.emplace_back(size, location, rotation, fov);
    }
  }

  return cameras;
}
#endif

#pragma endregion

bool ACesium3DTileset::ShouldTickIfViewportsOnly() const {
  return this->UpdateInEditor;
}

namespace {
template <typename Func>
void forEachRenderableTile(const auto& tiles, Func&& f) {
  for (const auto& pTile : tiles) {
    if (!pTile ||
        pTile->getState() != Cesium3DTilesSelection::TileLoadState::Done) {
      continue;
    }

    const Cesium3DTilesSelection::TileContent& content = pTile->getContent();
    const Cesium3DTilesSelection::TileRenderContent* pRenderContent =
        content.getRenderContent();
    if (!pRenderContent) {
      continue;
    }

    UCesiumGltfComponent* Gltf = static_cast<UCesiumGltfComponent*>(
        pRenderContent->getRenderResources());
    if (!Gltf) {
      // When a tile does not have render resources (i.e. a glTF), then
      // the resources either have not yet been loaded or prepared,
      // or the tile is from an external tileset and does not directly
      // own renderable content. In both cases, the tile is ignored here.
      continue;
    }

    f(pTile, Gltf);
  }
}

void removeVisibleTilesFromList(
    std::vector<Cesium3DTilesSelection::Tile::ConstPointer>& list,
    const std::vector<Cesium3DTilesSelection::Tile::ConstPointer>&
        visibleTiles) {
  if (list.empty()) {
    return;
  }

  for (const Cesium3DTilesSelection::Tile::ConstPointer& pTile : visibleTiles) {
    auto it = std::find(list.begin(), list.end(), pTile);
    if (it != list.end()) {
      list.erase(it);
    }
  }
}

#pragma region das
using FSelectionTile = Cesium3DTilesSelection::Tile;

// 结构节点无需绘制；允许提交的高斯瓦块需在共享 Niagara 实例中呈现。
bool isReplacementReady(const FSelectionTile& tile, const ACesium3DTileset& Tileset, const UCesiumGaussianSplatSubsystem* pSplats)
{
  // 主动裁剪的瓦块不需要等待替代资源呈现。
  if (!Tileset.ShouldRenderTile(tile))
  {
    return true;
  }
  if (tile.getState() != Cesium3DTilesSelection::TileLoadState::Done)
  {
    return false;
  }
  const auto* pContent = tile.getContent().getRenderContent();
  if (!pContent)
  {
    return true;
  }
  const auto* pGltf = static_cast<const UCesiumGltfComponent*>(pContent->getRenderResources());
  if (!IsValid(pGltf) || !pGltf->IsVisible() || pContent->getLodTransitionFadePercentage() < 1.0f)
  {
    return false;
  }
  bool bHasReplacementContent = false;
  for (const USceneComponent* pChild : pGltf->GetAttachChildren())
  {
    if (const auto* pSplat = Cast<UCesiumGltfGaussianSplatComponent>(pChild))
    {
      // 跳过提交的高斯无需等待 GPU 呈现，仍需检查同瓦块的其他渲染资源。
      if ((!pSplats || !pSplats->HasPresentedSplat(pSplat)) && Tileset.ShouldSubmitGaussianSplatTile(tile))
      {
        return false;
      }
      bHasReplacementContent = true;
    }
    else if (const auto* pMesh = Cast<UStaticMeshComponent>(pChild))
    {
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8
      if (!pMesh->GetSceneProxy())
#else
      if (!pMesh->SceneProxy)
#endif
      {
        return false;
      }
      bHasReplacementContent = true;
    }
    else if (Cast<UCesiumGltfVoxelComponent>(pChild))
    {
      // 体素瓦块由瓦块集共用的渲染器绘制。
      bHasReplacementContent = true;
    }
  }
  return bHasReplacementContent;
}

// 仅在替代资源尚未就绪的 REPLACE 分支上保留旧瓦块，维持当前画面覆盖。
TSet<const FSelectionTile*> findTilesWaitingForReplacement(const ACesium3DTileset& Tileset, const Cesium3DTilesSelection::ViewUpdateResult& result, const std::vector<FSelectionTile::ConstPointer>& tilesToHide)
{
  TSet<const FSelectionTile*> unreadyTiles;
  TSet<const FSelectionTile*> keepVisible;
  const auto* pSplats = UCesiumGaussianSplatSubsystem::Get();
  for (const auto& pTile : result.tilesToRenderThisFrame)
  {
    if (isReplacementReady(*pTile, Tileset, pSplats))
    {
      continue;
    }
    unreadyTiles.Add(pTile.get());
    for (const FSelectionTile* pParent = pTile->getParent(); pParent; pParent = pParent->getParent())
    {
      if (pParent->getRefine() == Cesium3DTilesSelection::TileRefine::Replace)
      {
        keepVisible.Add(pParent);
      }
    }
  }
  if (!unreadyTiles.IsEmpty())
  {
    // 拉远时，保留即将隐藏的后代，直到新选中的父瓦块可以提供覆盖。
    const auto retainUntilParentReady = [&](const FSelectionTile::ConstPointer& pOutgoing)
    {
      for (const FSelectionTile* pParent = pOutgoing->getParent(); pParent; pParent = pParent->getParent())
      {
        if (unreadyTiles.Contains(pParent) && pParent->getRefine() == Cesium3DTilesSelection::TileRefine::Replace)
        {
          keepVisible.Add(pOutgoing.get());
          break;
        }
      }
    };
    for (const auto& pTile : tilesToHide)
    {
      retainUntilParentReady(pTile);
    }
    for (const auto& pTile : result.tilesFadingOut)
    {
      retainUntilParentReady(pTile);
    }
  }
  return keepVisible;
}
#pragma endregion

/**
 * @brief Hides the visual representations of the given tiles.
 *
 * The visual representations (i.e. the `getRendererResources` of the
 * tiles) are assumed to be `UCesiumGltfComponent` instances that
 * are made invisible by this call.
 *
 * @param tiles The tiles to hide
 */
#pragma region das
// 隐藏已退出选择的瓦块，同时保留仍需提供临时覆盖的瓦块。
void hideTiles(std::vector<FSelectionTile::ConstPointer>& tiles, const TSet<const FSelectionTile*>& keepVisible) {
#pragma endregion
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::HideTiles)
  forEachRenderableTile(
      tiles,
#pragma region das
      [&keepVisible](const FSelectionTile::ConstPointer& pTile,
         UCesiumGltfComponent* pGltf) {
        if (keepVisible.Contains(pTile.get()))
        {
          return;
        }
#pragma endregion
        if (pGltf->IsVisible()) {
          TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::SetVisibilityFalse)
          pGltf->SetVisibility(false, true);
        } else {
          // TODO: why is this happening?
          UE_LOG(
              LogCesium,
              Verbose,
              TEXT("Tile to no longer render does not have a visible Gltf"));
        }
      });
#pragma region das
  // 等待替代资源期间持有 native 内容引用，即使缓存预算为零也保留旧覆盖。
  std::erase_if(tiles, [&](const auto& pTile) { return !keepVisible.Contains(pTile.get()); });
#pragma endregion
}

/**
 * @brief Removes collision for tiles that have been removed from the render
 * list. This includes tiles that are fading out.
 */
void removeCollisionForTiles(
    const std::unordered_set<Cesium3DTilesSelection::Tile::ConstPointer>&
        tiles) {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::RemoveCollisionForTiles)
  forEachRenderableTile(
      tiles,
      [](const Cesium3DTilesSelection::Tile::ConstPointer& /*pTile*/,
         UCesiumGltfComponent* pGltf) {
        TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::SetCollisionDisabled)
        pGltf->SetCollisionEnabled(ECollisionEnabled::NoCollision);
      });
}

/**
 * @brief Applies the specified collision profile to the glTF component
 * and its children.
 *
 * @param BodyInstance The collision profile.
 * @param Gltf The target glTF component.
 */
void applyActorCollisionSettings(
    const FBodyInstance& BodyInstance,
    UCesiumGltfComponent* Gltf) {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::ApplyActorCollisionSettings)

  const TArray<USceneComponent*>& ChildrenComponents =
      Gltf->GetAttachChildren();

  for (USceneComponent* ChildComponent : ChildrenComponents) {
    UCesiumGltfPrimitiveComponent* PrimitiveComponent =
        Cast<UCesiumGltfPrimitiveComponent>(ChildComponent);
    if (PrimitiveComponent != nullptr) {
      if (PrimitiveComponent->GetCollisionObjectType() !=
          BodyInstance.GetObjectType()) {
        PrimitiveComponent->SetCollisionObjectType(
            BodyInstance.GetObjectType());
      }
      const UEnum* ChannelEnum = StaticEnum<ECollisionChannel>();
      if (ChannelEnum) {
        FCollisionResponseContainer responseContainer =
            BodyInstance.GetResponseToChannels();
        PrimitiveComponent->SetCollisionResponseToChannels(responseContainer);
      }
    }
  }
}
} // namespace

#pragma region das
void ACesium3DTileset::LogLod0GaussianLoadTime()
{
  if (this->mbLoggedLod0GaussianLoadTime || !this->_pTileset->getOptions().loadOnlyLod0)
  {
    return;
  }

  // 进度为 100% 时选择结果也可能为空，仅在当前视图有高斯数据时记录。
  const auto& tiles = this->_pTileset->getDefaultViewGroup().getViewUpdateResult().tilesToRenderThisFrame;
  int32 nGaussianTiles = 0;
  int64 nSplats = 0;
  forEachRenderableTile(tiles, [&nGaussianTiles, &nSplats](const auto&, const UCesiumGltfComponent* pGltf)
  {
    const int64 nPreviousSplats = nSplats;
    for (const USceneComponent* pChild : pGltf->GetAttachChildren())
    {
      if (const auto* pSplat = Cast<UCesiumGltfGaussianSplatComponent>(pChild))
      {
        const auto& pData = pSplat->GetSplatData();
        if (pData)
        {
          nSplats += pData->NumSplats;
        }
      }
    }
    if (nSplats > nPreviousSplats)
    {
      ++nGaussianTiles;
    }
  });

  if (nSplats > 0)
  {
    this->mbLoggedLod0GaussianLoadTime = true;
    const double fElapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::high_resolution_clock::now() - this->_startTime).count();
    UE_LOG(LogCesium, Log, TEXT("%s: LOD0 Gaussian load complete in %.2f ms (tiles=%d, splats=%lld)"),
        *this->GetName(), fElapsedMs, nGaussianTiles, nSplats);
  }
}
#pragma endregion

void ACesium3DTileset::updateTilesetOptionsFromProperties() {
  Cesium3DTilesSelection::TilesetOptions& options =
      this->_pTileset->getOptions();
  options.maximumScreenSpaceError =
      static_cast<double>(this->MaximumScreenSpaceError);
  options.maximumCachedBytes = this->MaximumCachedBytes;
  options.preloadAncestors = this->PreloadAncestors;
  options.preloadSiblings = this->PreloadSiblings;
  options.forbidHoles = this->ForbidHoles;
  options.maximumSimultaneousTileLoads = this->MaximumSimultaneousTileLoads;
  options.loadingDescendantLimit = this->LoadingDescendantLimit;
  options.enableFrustumCulling = this->EnableFrustumCulling;
  options.enableOcclusionCulling =
      GetDefault<UCesiumRuntimeSettings>()
          ->EnableExperimentalOcclusionCullingFeature &&
      this->EnableOcclusionCulling;
  options.showCreditsOnScreen = this->ShowCreditsOnScreen;

  options.delayRefinementForOcclusion = this->DelayRefinementForOcclusion;
  options.enableFogCulling = this->EnableFogCulling;
  options.enforceCulledScreenSpaceError = this->EnforceCulledScreenSpaceError;
  options.culledScreenSpaceError =
      static_cast<double>(this->CulledScreenSpaceError);
  options.enableLodTransitionPeriod = this->UseLodTransitions;
  options.lodTransitionLength = this->LodTransitionLength;
  // options.kickDescendantsWhileFadingIn = false;
}

void ACesium3DTileset::updateLastViewUpdateResultState(
    const Cesium3DTilesSelection::ViewUpdateResult& result) {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::updateLastViewUpdateResultState)

  if (this->DrawTileInfo) {
    const UWorld* World = GetWorld();
    check(World);

    const TSoftObjectPtr<ACesiumGeoreference> Georeference =
        ResolveGeoreference();
    check(Georeference);
#pragma region das
    const CesiumGeospatial::Ellipsoid& nativeEllipsoid = Georeference->GetEllipsoid()->GetNativeEllipsoid();
    const glm::dmat4& cesiumToUnrealTransform = this->GetCesiumTilesetToUnrealRelativeWorldTransform();
#pragma endregion

    for (const Cesium3DTilesSelection::Tile::ConstPointer& pTile :
         result.tilesToRenderThisFrame) {
      CesiumGeometry::OrientedBoundingBox obb =
          Cesium3DTilesSelection::getOrientedBoundingBoxFromBoundingVolume(
              pTile->getBoundingVolume(),
              Georeference->GetEllipsoid()->GetNativeEllipsoid());

      FVector unrealCenter =
          Georeference->TransformEarthCenteredEarthFixedPositionToUnreal(
              VecMath::createVector(obb.getCenter()));

      FString text = FString::Printf(
          TEXT("ID %s (%p)"),
          UTF8_TO_TCHAR(
              Cesium3DTilesSelection::TileIdUtilities::createTileIdString(
                  pTile->getTileID())
                  .c_str()),
          pTile.get());

      DrawDebugString(World, unrealCenter, text, nullptr, FColor::Red, 0, true);
    }
#pragma region das
    forEachRenderableTile(result.tilesToRenderThisFrame, [&cesiumToUnrealTransform, &nativeEllipsoid](const auto& pTile, UCesiumGltfComponent* pGltf)
    {
      pGltf->UpdateTileBoundingBox(*pTile, cesiumToUnrealTransform, nativeEllipsoid, true);
    });
    forEachRenderableTile(result.tilesFadingOut, [](const auto& pTile, UCesiumGltfComponent* pGltf)
    {
      pGltf->SetTileBoundingBoxVisible(false);
    });
    this->_tileBoundingBoxesWereVisible = true;
  }
  else if (this->_tileBoundingBoxesWereVisible && this->_pTileset)
  {
    this->_pTileset->forEachLoadedTile([](const Cesium3DTilesSelection::Tile& tile)
    {
      const auto* pRenderContent = tile.getContent().getRenderContent();
      if (pRenderContent)
      {
        auto* pGltf = static_cast<UCesiumGltfComponent*>(pRenderContent->getRenderResources());
        if (pGltf)
        {
          pGltf->SetTileBoundingBoxVisible(false);
        }
      }
    });
    this->_tileBoundingBoxesWereVisible = false;
#pragma endregion
  }

#ifdef CESIUM_DEBUG_TILE_STATES
  if (this->_pStateDebug && GetWorld()->IsPlayInEditor()) {
    this->_pStateDebug->recordAllTileStates(
        result.frameNumber,
        *this->_pTileset);
  }
#endif

#pragma region das
  // 按真实数据根统计本帧渲染深度分布，仅在分布变化时输出日志。
  if (this->LogSelectionStats)
  {
    TMap<int32, int32> mapDepthTileCounts;
    const Cesium3DTilesSelection::Tile* pNativeRoot =
        this->_pTileset ? this->_pTileset->getRootTile() : nullptr;
    const std::string* pRootId = pNativeRoot
        ? std::get_if<std::string>(&pNativeRoot->getTileID())
        : nullptr;
    // 排除 Cesium 自动创建的合成根，保留外部 JSON 引用节点的层级。
    const bool bHasSyntheticRoot = pNativeRoot &&
        pNativeRoot->isExternalContent() && pRootId && pRootId->empty() &&
        pNativeRoot->getChildren().size() == 1;

    forEachRenderableTile(
        result.tilesToRenderThisFrame,
        [&mapDepthTileCounts, bHasSyntheticRoot](
            const Cesium3DTilesSelection::Tile::ConstPointer& pTile,
            UCesiumGltfComponent* /*pGltf*/)
        {
          int32 nDepth = 0;
          for (const Cesium3DTilesSelection::Tile* pParent = pTile->getParent();
               pParent;
               pParent = pParent->getParent())
          {
            ++nDepth;
          }
          if (bHasSyntheticRoot && nDepth > 0)
          {
            --nDepth;
          }
          ++mapDepthTileCounts.FindOrAdd(nDepth);
        });

    mapDepthTileCounts.KeySort(TLess<int32>());
    FString strRenderedTileLevels;
    for (const TPair<int32, int32>& pairDepthCount : mapDepthTileCounts)
    {
      if (!strRenderedTileLevels.IsEmpty())
      {
        strRenderedTileLevels += TEXT(", ");
      }
      strRenderedTileLevels += FString::Printf(
          TEXT("%d:%d"), pairDepthCount.Key, pairDepthCount.Value);
    }
    if (strRenderedTileLevels.IsEmpty())
    {
      strRenderedTileLevels = TEXT("none");
    }
    if (strRenderedTileLevels != this->mstrLastRenderedTileLevels)
    {
      this->mstrLastRenderedTileLevels = strRenderedTileLevels;
      UE_LOG(
          LogCesium,
          Display,
          TEXT("%s: Selected render depths (data root=0, depth:tile count): [%s]"),
          *this->GetName(),
          *strRenderedTileLevels);
    }
  }
  else
  {
    this->mstrLastRenderedTileLevels.Empty();
  }
#pragma endregion

  if (!this->LogSelectionStats && !this->LogSharedAssetStats) {
    return;
  }

  if (result.tilesToRenderThisFrame.size() != this->_lastTilesRendered ||
      result.workerThreadTileLoadQueueLength !=
          this->_lastWorkerThreadTileLoadQueueLength ||
      result.mainThreadTileLoadQueueLength !=
          this->_lastMainThreadTileLoadQueueLength ||
      result.tilesVisited != this->_lastTilesVisited ||
      result.culledTilesVisited != this->_lastCulledTilesVisited ||
      result.tilesCulled != this->_lastTilesCulled ||
      result.tilesOccluded != this->_lastTilesOccluded ||
      result.tilesWaitingForOcclusionResults !=
          this->_lastTilesWaitingForOcclusionResults ||
      result.maxDepthVisited != this->_lastMaxDepthVisited) {
    this->_lastTilesRendered = result.tilesToRenderThisFrame.size();
    this->_lastWorkerThreadTileLoadQueueLength =
        result.workerThreadTileLoadQueueLength;
    this->_lastMainThreadTileLoadQueueLength =
        result.mainThreadTileLoadQueueLength;

    this->_lastTilesVisited = result.tilesVisited;
    this->_lastCulledTilesVisited = result.culledTilesVisited;
    this->_lastTilesCulled = result.tilesCulled;
    this->_lastTilesOccluded = result.tilesOccluded;
    this->_lastTilesWaitingForOcclusionResults =
        result.tilesWaitingForOcclusionResults;
    this->_lastMaxDepthVisited = result.maxDepthVisited;

    if (this->LogSelectionStats) {
#pragma region das
      UE_LOG(
          LogCesium,
          Display,
          TEXT(
              "%s: %lld ms, Unreal Frame #%llu, Tileset Frame: #%d, Visited %u, Culled Visited %u, Rendered %zu, Culled %u, Occluded %u, Waiting For Occlusion Results %u, Max Depth Visited: %u, Loading-Worker %d, Loading-Main %d, Loaded tiles %g%%"),
          *this->GetName(),
          static_cast<int64>(
              (std::chrono::high_resolution_clock::now() - this->_startTime)
                  .count() /
              1000000),
          GFrameCounter,
          result.frameNumber,
          result.tilesVisited,
          result.culledTilesVisited,
          result.tilesToRenderThisFrame.size(),
          result.tilesCulled,
          result.tilesOccluded,
          result.tilesWaitingForOcclusionResults,
          result.maxDepthVisited,
          result.workerThreadTileLoadQueueLength,
          result.mainThreadTileLoadQueueLength,
          this->LoadProgress);
#pragma endregion
    }

    if (this->LogSharedAssetStats && this->_pTileset) {
      const Cesium3DTilesSelection::TilesetSharedAssetSystem::ImageDepot&
          imageDepot = *this->_pTileset->getSharedAssetSystem().pImage;
#pragma region das
      // 将共享图像资源统计降为普通日志，减少默认显示级别的输出。
      UE_LOG(
          LogCesium,
          Log,
          TEXT(
              "Images shared asset depot: %zu distinct assets, %zu inactive assets pending deletion (%lld bytes)"),
          imageDepot.getAssetCount(),
          imageDepot.getInactiveAssetCount(),
          static_cast<int64>(imageDepot.getInactiveAssetTotalSizeBytes()));
#pragma endregion
    }
  }
}

void ACesium3DTileset::showTilesToRender(
    const std::vector<Cesium3DTilesSelection::Tile::ConstPointer>& tiles) {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::ShowTilesToRender)
  forEachRenderableTile(
      tiles,
      [&RootComponent = this->RootComponent,
#pragma region das
       &BodyInstance = this->BodyInstance,
       CreatePhysicsMeshes = CreatePhysicsMeshes,
       LimitCollisionUpdate = LimitCollisionUpdate,
       this,
       DrawTileInfo = DrawTileInfo
       ](
#pragma endregion
          const Cesium3DTilesSelection::Tile::ConstPointer& pTile,
          UCesiumGltfComponent* pGltf) {
#pragma region das
        // 显示过滤只影响当前瓦块，避免按父块中心剪掉整支子树。
        if (!this->ShouldRenderTile(*pTile))
        {
          pGltf->SetVisibility(false, true);
          pGltf->SetCollisionEnabled(ECollisionEnabled::NoCollision);
          return;
        }
#pragma endregion
        applyActorCollisionSettings(BodyInstance, pGltf);

        if (pGltf->GetAttachParent() == nullptr) {
          // The AttachToComponent method is ridiculously complex,
          // so print a warning if attaching fails for some reason
          bool attached = pGltf->AttachToComponent(
              RootComponent,
              FAttachmentTransformRules::KeepRelativeTransform);
#pragma region Das
          if (LimitCollisionUpdate)
          {
            pGltf->SetLimitCollisionUpdate(true);
          }
#pragma endregion
          if (!attached) {
            FString tileIdString(
                Cesium3DTilesSelection::TileIdUtilities::createTileIdString(
                    pTile->getTileID())
                    .c_str());
            UE_LOG(
                LogCesium,
                Warning,
                TEXT("Tile %s could not be attached to root"),
                *tileIdString);
          }
        }

        if (!pGltf->IsVisible()) {
          TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::SetVisibilityTrue)
          pGltf->SetVisibility(true, true);
#pragma region das
          // 组件由隐藏转为可见时，记录对应瓦块标识。
          const std::string strTileId =
              Cesium3DTilesSelection::TileIdUtilities::createTileIdString(
                  pTile->getTileID());
          UE_LOG(
              LogCesium,
              Log,
              TEXT("Showing tile %s"),
              UTF8_TO_TCHAR(strTileId.c_str()));
#pragma endregion
        }

#pragma region das
        if (!DrawTileInfo)
        {
          pGltf->SetTileBoundingBoxVisible(false);
        }
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::SetCollisionEnabled)
          if (CreatePhysicsMeshes)
          {
						pGltf->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
          }
				}
#pragma endregion
      });
}

#pragma region das
// 仍承担临时覆盖的旧瓦块保持完全可见，其余瓦块按原过渡进度淡入淡出。
static void updateTileFades(const auto& tiles, bool fadingIn, const TSet<const FSelectionTile*>& keepVisible, const ACesium3DTileset& Tileset) {
#pragma endregion
  forEachRenderableTile(
      tiles,
#pragma region das
      [fadingIn, &keepVisible, &Tileset](
#pragma endregion
          const Cesium3DTilesSelection::Tile::ConstPointer& pTile,
          UCesiumGltfComponent* pGltf) {
#pragma region das
        // 淡出中的瓦块也立即应用距离裁剪。
        if (!Tileset.ShouldRenderTile(*pTile))
        {
          pGltf->SetVisibility(false, true);
          pGltf->SetCollisionEnabled(ECollisionEnabled::NoCollision);
          return;
        }
        if (!fadingIn && keepVisible.Contains(pTile.get()))
        {
          pGltf->UpdateFade(1.0f, true);
          return;
        }
#pragma endregion
        float percentage = pTile->getContent()
                               .getRenderContent()
                               ->getLodTransitionFadePercentage();
        pGltf->UpdateFade(percentage, fadingIn);
      });
}

#pragma region das
bool ACesium3DTileset::ShouldLoadOnlyLod0() const
{
#if PLATFORM_ANDROID
  if (!this->LoadOnlyLod0 && this->TilesetSource == ETilesetSource::FromUrl)
  {
    // 只对项目明确列出的高斯数据启用最粗层，避免影响普通瓦块集。
    static const TArray<FString> saCoarseOnlyTilesetUrls = []()
    {
      TArray<FString> aUrls;
      GConfig->GetArray(
          TEXT("Cesium.GaussianSplat"),
          TEXT("CoarseOnlyTilesetUrls"),
          aUrls,
          GEngineIni);
      return aUrls;
    }();
    for (const FString& sUrl : saCoarseOnlyTilesetUrls)
    {
      if (this->Url.Equals(sUrl, ESearchCase::CaseSensitive))
      {
        return true;
      }
    }
  }
#endif
  return this->LoadOnlyLod0;
}

// 仅在开启 LOD0 保留、允许正常细化且未进入电影捕获时启用预加载。
bool ACesium3DTileset::ShouldPreloadLod0() const
{
  return !this->ShouldLoadOnlyLod0() &&
         !this->_captureMovieMode && this->_pTileset && this->_pTileset->mbRemainlevel0;
}

uint64 ACesium3DTileset::GetGaussianSplatContentGeneration() const
{
  return this->mnGaussianSplatContentGeneration;
}

bool ACesium3DTileset::ShouldSubmitGaussianSplatTile(const Cesium3DTilesSelection::Tile& Tile) const
{
  // 提交队列与替代资源检查共用同一套瓦块距离过滤。
  return this->ShouldRenderTile(Tile) && FDasUtilsTilesDistanceCull::ShouldSubmitGaussianSplatTile(Tile, this->maTilesetViews);
}

bool ACesium3DTileset::ShouldRenderTile(const Cesium3DTilesSelection::Tile& Tile) const
{
  return true;
}
#pragma endregion

// Called every frame
void ACesium3DTileset::Tick(float DeltaTime) {
  TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::TilesetTick)

#pragma region das
  // Clear the previous mode's tile selection and load queues when switching.
  if (this->_pTileset &&
      this->_pTileset->getOptions().loadOnlyLod0 != this->ShouldLoadOnlyLod0())
  {
    this->_destroyOnNextTick = true;
  }
#pragma endregion

  if (this->_destroyOnNextTick) {
    this->DestroyTileset();
    this->_destroyOnNextTick = false;
  }

  Super::Tick(DeltaTime);

  this->ResolveGeoreference();
  this->ResolveCameraManager();
  this->ResolveCreditSystem();

  if (this->SuspendUpdate) {
    return;
  }

  UCesium3DTilesetRoot* pRoot = Cast<UCesium3DTilesetRoot>(this->RootComponent);
  if (!pRoot) {
    return;
  }

  if (!this->_pTileset) {
#pragma region das
    // A deferred first load is expected; keep the assertion for real failures.
    if (!this->ShouldLoadTileset()) {
      return;
    }
#pragma endregion
    LoadTileset();

    // In the unlikely event that we _still_ don't have a tileset, stop here so
    // we don't crash below. This shouldn't happen.
    if (!this->_pTileset) {
      assert(false);
      return;
    }
  }

  if (this->BoundingVolumePoolComponent && this->_cesiumViewExtension) {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::UpdateOcclusion)
    const TArray<USceneComponent*>& children =
        this->BoundingVolumePoolComponent->GetAttachChildren();
    for (USceneComponent* pChild : children) {
      UCesiumBoundingVolumeComponent* pBoundingVolume =
          Cast<UCesiumBoundingVolumeComponent>(pChild);

      if (!pBoundingVolume) {
        continue;
      }

      pBoundingVolume->UpdateOcclusion(*this->_cesiumViewExtension.Get());
    }
  }

  updateTilesetOptionsFromProperties();

  std::vector<FCesiumCamera> cameras = this->GetCameras();

  glm::dmat4 ueTilesetToUeWorld =
      VecMath::createMatrix4D(this->GetActorTransform().ToMatrixWithScale());

  const glm::dmat4& cesiumTilesetToUeTileset =
      this->GetCesiumTilesetToUnrealRelativeWorldTransform();
  glm::dmat4 unrealWorldToCesiumTileset =
      glm::affineInverse(ueTilesetToUeWorld * cesiumTilesetToUeTileset);

  if (glm::isnan(unrealWorldToCesiumTileset[3].x) ||
      glm::isnan(unrealWorldToCesiumTileset[3].y) ||
      glm::isnan(unrealWorldToCesiumTileset[3].z)) {
    // Probably caused by a zero scale.
    return;
  }

  getAsyncSystem().dispatchMainThreadTasks();

  bool awaitingMainThreadTasks = this->_pFeaturesMetadataComponent.IsValid() &&
                                 this->_pFeaturesMetadataComponent->IsSyncing();
  awaitingMainThreadTasks |= this->_pVoxelMetadataComponent.IsValid() &&
                             this->_pVoxelMetadataComponent->IsSyncing();

  if (awaitingMainThreadTasks) {
    // Styling may require the tileset's metadata to be loaded first (for schema
    // and/or statistics) before streaming tiles.
    return;
  }

  UCesiumEllipsoid* ellipsoid = this->ResolveGeoreference()->GetEllipsoid();

#pragma region das
  // 缓存遍历使用的相机，供外部提交筛选复用。
  auto& frustums = this->maTilesetViews;
  frustums.clear();
  frustums.reserve(cameras.size());
#pragma endregion
  for (const FCesiumCamera& camera : cameras) {
    frustums.push_back(CreateViewStateFromViewParameters(
        camera,
        unrealWorldToCesiumTileset,
        ellipsoid));
  }

#pragma region das
#pragma endregion
  const Cesium3DTilesSelection::ViewUpdateResult* pResult;
  if (this->_captureMovieMode) {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::updateViewOffline)
    pResult = &this->_pTileset->updateViewGroupOffline(
        this->_pTileset->getDefaultViewGroup(),
        frustums);
  } else {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::updateView)
    pResult = &this->_pTileset->updateViewGroup(
        this->_pTileset->getDefaultViewGroup(),
        frustums,
        DeltaTime);
  }

  {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::loadTiles)
    this->_pTileset->loadTiles();
  }

#pragma region Das
	TagSlowTile();


#ifdef SHOW_3DTILES_LOAD_TIME
  std::vector<std::string> vecTiles;
  this->_pTileset->getLoadedTiles(vecTiles);

  FDateTime time = FDateTime::Now();
  for (const std::string& tile : vecTiles) {
    std::string tileID = CesiumUtility::Uri::uriPathToNativePath(tile);
    FString strTileID = UTF8_TO_TCHAR(tileID.c_str());
    FString strFileName = FPaths::GetCleanFilename(strTileID);
    UE_LOG(
        LogCesium,
        Log, TEXT("Loaded Tile: %s"), *strFileName);

    {
      std::lock_guard<std::mutex> lock(mmutex);
      mmapTile2TimeBeignLoad.Add(strFileName, time);
    }
  }
  this->_pTileset->clearLoadedTiles();
#endif

#pragma endregion

  updateLastViewUpdateResultState(*pResult);

#pragma region Das
  if (CreatePhysicsMeshes)
  {
		removeCollisionForTiles(pResult->tilesFadingOut);
  }
#pragma endregion

  removeVisibleTilesFromList(
      this->_tilesToHideNextFrame,
      pResult->tilesToRenderThisFrame);
#pragma region das
  // 严格防空洞时，延迟隐藏尚未被可绘制资源替代的旧瓦块。
  TSet<const FSelectionTile*> keepVisible;
  const auto& options = this->_pTileset->getOptions();
  if (options.forbidHoles && options.mbForbidHolesStrict &&
      (!this->_tilesToHideNextFrame.empty() || (this->UseLodTransitions && !pResult->tilesFadingOut.empty())))
  {
    keepVisible = findTilesWaitingForReplacement(*this, *pResult, this->_tilesToHideNextFrame);
  }
  hideTiles(this->_tilesToHideNextFrame, keepVisible);
#pragma endregion

  if (this->_pVoxelRendererComponent) {
    this->_pVoxelRendererComponent->UpdateTiles(
        pResult->tilesToRenderThisFrame,
        pResult->tileScreenSpaceErrorThisFrame);
  }

#pragma region das
  // 仍在淡出的瓦块由下方逻辑在过渡完成后重新加入待隐藏队列。
  std::erase_if(_tilesToHideNextFrame, [&](const auto& pTile) { return pResult->tilesFadingOut.contains(pTile); });
#pragma endregion
  for (const Cesium3DTilesSelection::Tile::ConstPointer& pTile :
       pResult->tilesFadingOut) {
    const Cesium3DTilesSelection::TileRenderContent* pRenderContent =
        pTile->getContent().getRenderContent();
    if (!this->UseLodTransitions ||
        (pRenderContent &&
         pRenderContent->getLodTransitionFadePercentage() >= 1.0f)) {
      _tilesToHideNextFrame.push_back(pTile);
    }
  }

  showTilesToRender(pResult->tilesToRenderThisFrame);

  if (this->UseLodTransitions) {
    TRACE_CPUPROFILER_EVENT_SCOPE(Cesium::UpdateTileFades)
#pragma region das
    // 淡出时同样保留临时覆盖，避免替代资源就绪前出现空洞。
    updateTileFades(pResult->tilesToRenderThisFrame, true, keepVisible, *this);
    updateTileFades(pResult->tilesFadingOut, false, keepVisible, *this);
#pragma endregion
  }

  this->UpdateLoadStatus();
}

void ACesium3DTileset::EndPlay(const EEndPlayReason::Type EndPlayReason) {
  this->DestroyTileset();
  AActor::EndPlay(EndPlayReason);
}

void ACesium3DTileset::PostLoad() {
  BodyInstance.FixupData(this); // We need to call this one after Loading the
                                // actor to have correct BodyInstance values.

  Super::PostLoad();

  if (CesiumActors::shouldValidateFlags(this))
    CesiumActors::validateActorFlags(this);

#if WITH_EDITOR
  const int32 CesiumVersion =
      this->GetLinkerCustomVersion(FCesiumCustomVersion::GUID);

  PRAGMA_DISABLE_DEPRECATION_WARNINGS
  if (CesiumVersion < FCesiumCustomVersion::CesiumIonServer) {
    this->CesiumIonServer = UCesiumIonServer::GetBackwardCompatibleServer(
        this->IonAssetEndpointUrl_DEPRECATED);
  }
  PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif
}

void ACesium3DTileset::Serialize(FArchive& Ar) {
  Super::Serialize(Ar);

  Ar.UsingCustomVersion(FCesiumCustomVersion::GUID);

  const int32 CesiumVersion = Ar.CustomVer(FCesiumCustomVersion::GUID);

  if (CesiumVersion < FCesiumCustomVersion::TilesetExplicitSource) {
    // In previous versions, the tileset source was inferred from the presence
    // of a non-empty URL property, rather than being explicitly specified.
    if (this->Url.Len() > 0) {
      this->TilesetSource = ETilesetSource::FromUrl;
    } else {
      this->TilesetSource = ETilesetSource::FromCesiumIon;
    }
  }

  if (CesiumVersion < FCesiumCustomVersion::TilesetMobilityRemoved) {
    this->RootComponent->SetMobility(this->Mobility_DEPRECATED);
  }
}

#if WITH_EDITOR
void ACesium3DTileset::PostEditChangeProperty(
    FPropertyChangedEvent& PropertyChangedEvent) {
  Super::PostEditChangeProperty(PropertyChangedEvent);

  if (!PropertyChangedEvent.Property) {
    return;
  }

  FName PropName = PropertyChangedEvent.Property->GetFName();
  FString PropNameAsString = PropertyChangedEvent.Property->GetName();

  if (PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, TilesetSource) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, Url) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, IonAssetID) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, IonAccessToken) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, CreatePhysicsMeshes) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, CreateNavCollision) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, AlwaysIncludeTangents) ||
#pragma region das
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, AllowMeshCPUAccess) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, ForbidCastShadow) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, IgnoreTilesetGltfUpAxis) ||
#pragma endregion
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, GenerateSmoothNormals) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, EnableWaterMask) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, IgnoreKhrMaterialsUnlit) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, Material) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, TranslucentMaterial) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, WaterMaterial) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, ApplyDpiScaling) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, EnableOcclusionCulling) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, UseLodTransitions) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, ShowCreditsOnScreen) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, Root) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, CesiumIonServer) ||
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, RequestHeaders) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, RuntimeVirtualTextures) ||
      PropName == GET_MEMBER_NAME_CHECKED(
                      ACesium3DTileset,
                      VirtualTextureRenderPassType) ||
      PropName ==
          GET_MEMBER_NAME_CHECKED(ACesium3DTileset, TranslucencySortPriority) ||
      // For properties nested in structs, GET_MEMBER_NAME_CHECKED will prefix
      // with the struct name, so just do a manual string comparison.
      PropNameAsString == TEXT("RenderCustomDepth") ||
      PropNameAsString == TEXT("CustomDepthStencilValue") ||
      PropNameAsString == TEXT("CustomDepthStencilWriteMask") ||
      PropNameAsString == TEXT("ReceiveDecals")) {
    this->DestroyTileset();
  } else if (
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, Georeference)) {
    this->InvalidateResolvedGeoreference();
  } else if (
      PropName == GET_MEMBER_NAME_CHECKED(ACesium3DTileset, CreditSystem)) {
    this->InvalidateResolvedCreditSystem();
  } else if (
      PropName ==
      GET_MEMBER_NAME_CHECKED(ACesium3DTileset, MaximumScreenSpaceError)) {
    TArray<UCesiumRasterOverlay*> rasterOverlays;
    this->GetComponents<UCesiumRasterOverlay>(rasterOverlays);

    for (UCesiumRasterOverlay* pOverlay : rasterOverlays) {
      pOverlay->Refresh();
    }
    TArray<UCesiumTileExcluder*> tileExcluders;
    this->GetComponents<UCesiumTileExcluder>(tileExcluders);

    for (UCesiumTileExcluder* pTileExcluder : tileExcluders) {
      pTileExcluder->Refresh();
    }

    // Maximum Screen Space Error can affect how attenuated points are
    // rendered, so propagate the new value to the render proxies for this
    // tileset.
    FCesiumGltfPointsSceneProxyUpdater::UpdateSettingsInProxies(this);
  }
}

void ACesium3DTileset::PostEditChangeChainProperty(
    FPropertyChangedChainEvent& PropertyChangedChainEvent) {
  Super::PostEditChangeChainProperty(PropertyChangedChainEvent);

  if (!PropertyChangedChainEvent.Property ||
      PropertyChangedChainEvent.PropertyChain.IsEmpty()) {
    return;
  }

  FName PropName =
      PropertyChangedChainEvent.PropertyChain.GetHead()->GetValue()->GetFName();
  if (PropName ==
      GET_MEMBER_NAME_CHECKED(ACesium3DTileset, PointCloudShading)) {
    FCesiumGltfPointsSceneProxyUpdater::UpdateSettingsInProxies(this);
  }
}

void ACesium3DTileset::PostEditUndo() {
  Super::PostEditUndo();

  // It doesn't appear to be possible to get detailed information about what
  // changed in the undo/redo operation, so we have to assume the worst and
  // recreate the tileset.
  this->DestroyTileset();
}

void ACesium3DTileset::PostEditImport() {
  Super::PostEditImport();

  // Recreate the tileset on Paste.
  this->DestroyTileset();
}

#endif

void ACesium3DTileset::BeginDestroy() {
  this->InvalidateResolvedGeoreference();
  this->DestroyTileset();

  AActor::BeginDestroy();
}

bool ACesium3DTileset::IsReadyForFinishDestroy() {
  bool ready = AActor::IsReadyForFinishDestroy();
  ready &= this->_tilesetsBeingDestroyed == 0;

  if (!ready) {
    getAssetAccessor()->tick();
    getAsyncSystem().dispatchMainThreadTasks();
  }

  return ready;
}

void ACesium3DTileset::Destroyed() {
  this->DestroyTileset();

  AActor::Destroyed();
}

#if WITH_EDITOR
void ACesium3DTileset::RuntimeSettingsChanged(
    UObject* pObject,
    struct FPropertyChangedEvent& changed) {
  bool occlusionCullingAvailable =
      GetDefault<UCesiumRuntimeSettings>()
          ->EnableExperimentalOcclusionCullingFeature;
  if (occlusionCullingAvailable != this->CanEnableOcclusionCulling) {
    this->CanEnableOcclusionCulling = occlusionCullingAvailable;
    this->DestroyTileset();
  }
}

void ACesium3DTileset::OnPreBeginPIE(bool bIsSimulating) {
  if (this->UnloadEditorTilesInPlayMode) {
    this->DestroyTileset();
  }
}
#endif

void ACesium3DTileset::createVoxelRenderer(
    const Cesium3DTiles::ExtensionContent3dTilesContentVoxels& VoxelExtension) {
  const Cesium3DTilesSelection::Tile* pRootTile =
      this->_pTileset->getRootTile();
  if (!pRootTile) {
    // Not sure how this would happen, but just in case...
    return;
  }

  // Validate that voxel metadata is present.
  const Cesium3DTilesSelection::TilesetMetadata* pMetadata =
      this->_pTileset->getMetadata();
  if (!pMetadata || !pMetadata->schema) {
    UE_LOG(
        LogCesium,
        Error,
        TEXT(
            "Tileset %s contains voxels but is missing a metadata schema to describe its contents."),
        *this->GetName())
    return;
  }

  const FCesiumVoxelClassDescription* pVoxelClassDescription =
      this->_pVoxelMetadataComponent.IsValid()
          ? &(this->_pVoxelMetadataComponent->Description)
          : nullptr;

  this->_pVoxelRendererComponent = UCesiumVoxelRendererComponent::Create(
      this,
      *pMetadata,
      *pRootTile,
      VoxelExtension,
      pVoxelClassDescription);

  if (this->_pVoxelRendererComponent) {
    // The AttachToComponent method is ridiculously complex,
    // so print a warning if attaching fails for some reason
    bool attached = this->_pVoxelRendererComponent->AttachToComponent(
        this->RootComponent,
        FAttachmentTransformRules::KeepRelativeTransform);
    if (!attached) {
      UE_LOG(
          LogCesium,
          Warning,
          TEXT("Voxel renderer could not be attached to root"));
    }
  }
}

const std::shared_ptr<Cesium3DTilesSelection::GltfModifier>&
ACesium3DTileset::GetGltfModifier() const {
  return this->_pGltfModifier;
}

void ACesium3DTileset::SetGltfModifier(
    const std::shared_ptr<Cesium3DTilesSelection::GltfModifier>& Modifier) {
  if (Modifier != this->_pGltfModifier) {
    this->_pGltfModifier = Modifier;
    this->DestroyTileset();
  }
}

ICesium3DTilesetLifecycleEventReceiver*
ACesium3DTileset::GetLifecycleEventReceiver() {
  return Cast<ICesium3DTilesetLifecycleEventReceiver>(
      this->_pLifecycleEventReceiver);
}

void ACesium3DTileset::SetLifecycleEventReceiver(UObject* EventReceiver) {
  if (UKismetSystemLibrary::DoesImplementInterface(
          EventReceiver,
          UCesium3DTilesetLifecycleEventReceiver::StaticClass()))
    this->_pLifecycleEventReceiver = EventReceiver;
}
#pragma region Das
void ACesium3DTileset::WriteSlowTilesToJson() {
	if (!IsHoldSlowTileAndBeginPlay())
	{
		return;
	}

	// 获取项目目录
	FString ProjectDir = FPaths::ProjectDir();
	FString JsonFileName = ProjectDir / (Url + TEXT("_slowTiles.json"));

	// 将 msetSetSlows 转换为 JSON 数组
	TArray<TSharedPtr<FJsonValue>> JsonArray;
	for (const FString& Tile : msetSetSlows) {
		JsonArray.Add(MakeShared<FJsonValueString>(Tile));
	}

	// 创建 JSON 对象
	TSharedPtr<FJsonObject> JsonObject = MakeShared<FJsonObject>();
	JsonObject->SetArrayField(TEXT("SlowTiles"), JsonArray);

	// 将 JSON 对象序列化为字符串
	FString JsonString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JsonString);
	if (FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer)) {
		// 将 JSON 字符串写入文件
		if (FFileHelper::SaveStringToFile(JsonString, *JsonFileName)) {
			UE_LOG(LogTemp, Log, TEXT("Successfully wrote slow tiles to %s"), *JsonFileName);
		}
		else {
			UE_LOG(LogTemp, Error, TEXT("Failed to write slow tiles to %s"), *JsonFileName);
		}
	}
	else {
		UE_LOG(LogTemp, Error, TEXT("Failed to serialize slow tiles to JSON"));
	}
}

void ACesium3DTileset::ReadSlowTilesFromJson() {
	if (!IsHoldSlowTileAndBeginPlay())
	{
		return;
	}

  msetNeedSetSlow.Empty();

	// 获取项目目录
	FString ProjectDir = FPaths::ProjectDir();
	FString JsonFileName = ProjectDir / (Url + TEXT("_slowTiles.json"));

	// 读取 JSON 文件内容
	FString JsonString;
	if (FFileHelper::LoadFileToString(JsonString, *JsonFileName)) {
		// 解析 JSON 字符串
		TSharedPtr<FJsonObject> JsonObject;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
		if (FJsonSerializer::Deserialize(Reader, JsonObject) && JsonObject.IsValid()) {
			// 清空 msetSetSlows 并填充新数据
			const TArray<TSharedPtr<FJsonValue>>* JsonArray;
			if (JsonObject->TryGetArrayField(TEXT("SlowTiles"), JsonArray)) {
				for (const TSharedPtr<FJsonValue>& Value : *JsonArray) {
          AddSlowTileThread(Value->AsString());
				}
				UE_LOG(LogTemp, Log, TEXT("Successfully read slow tiles from %s"), *JsonFileName);
			}
			else {
				UE_LOG(LogTemp, Warning, TEXT("No 'SlowTiles' field found in %s"), *JsonFileName);
			}
		}
		else {
			UE_LOG(LogTemp, Error, TEXT("Failed to parse JSON from %s"), *JsonFileName);
		}
	}
	else {
		UE_LOG(LogTemp, Warning, TEXT("Failed to read JSON file: %s"), *JsonFileName);
	}
}

bool ACesium3DTileset::IsHoldSlowTileAndBeginPlay()
{
  if (mbBeginPlay && HoldSlowTile)
  {
    return true;
  }

  return false;
}


void ACesium3DTileset::AddSlowTileThread(const FString& tile)
{
  FString strPath = tile;
	FPaths::MakePathRelativeTo(strPath, *Url);
  strPath = strPath.Replace(TEXT("\\"), TEXT("/"));

	// 添加到 msetNeedSetSlow
	std::lock_guard<std::mutex> lock(mmutexSlowTile);
	msetNeedSetSlow.Add(strPath);
}


void ACesium3DTileset::GetSlowTileGame(TSet<FString>& setTiles)
{
	if (!IsHoldSlowTileAndBeginPlay())
	{
		return;
	}

	std::lock_guard<std::mutex> lock(mmutexSlowTile);
  setTiles = msetNeedSetSlow;
}

void ACesium3DTileset::TagSlowTile()
{
  if (!IsHoldSlowTileAndBeginPlay())
  {
    return;
  }

  if (!_pTileset)
  {
    return;
  }

  TSet<FString> setNeedSlows;
  GetSlowTileGame(setNeedSlows);

  TSet<FString> setNewNeed;
  for (auto item : setNeedSlows)
  {
    if (!msetSetSlows.Contains(item))
    {
      setNewNeed.Add(item);
		}
  }

	_pTileset->forEachLoadedTile([setNewNeed, this](const Cesium3DTilesSelection::Tile& tile) {
    const std::string* pTileId = std::get_if<std::string>(&tile.getTileID());
    if (pTileId)
    {
      FString strTileID = UTF8_TO_TCHAR(pTileId->c_str());
      if (setNewNeed.Contains(strTileID))
      {
				int64_t size = tile.computeByteSize();
        if (size > 0)
        {
					tile.setSlowLoad(true);
          mnMinNeedCacheSize += size;
          if (MaximumCachedBytes < mnMinNeedCacheSize)
          {
						MaximumCachedBytes = mnMinNeedCacheSize + size;
          }

					msetSetSlows.Add(strTileID);
        }
      }
    }
	});
}

void ACesium3DTileset::CreateTileset(Cesium3DTilesSelection::TilesetExternals& externals, const Cesium3DTilesSelection::TilesetOptions& options)
{
 switch (this->TilesetSource) {
  case ETilesetSource::FromEllipsoid:
    UE_LOG(LogCesium, Log, TEXT("Loading tileset from ellipsoid"));
    this->_pTileset = TUniquePtr<Cesium3DTilesSelection::Tileset>(
        Cesium3DTilesSelection::EllipsoidTilesetLoader::createTileset(
            externals,
            options)
            .release());
    break;
  case ETilesetSource::FromUrl:
    UE_LOG(LogCesium, Log, TEXT("Loading tileset from URL %s"), *this->Url);
    this->_pTileset = MakeUnique<Cesium3DTilesSelection::Tileset>(
        externals,
        TCHAR_TO_UTF8(*this->Url),
        options);
    break;
  case ETilesetSource::FromCesiumIon:
    UE_LOG(
        LogCesium,
        Log,
        TEXT("Loading tileset for asset ID %lld"),
        this->IonAssetID);
    FString token = this->IonAccessToken.IsEmpty()
                        ? this->CesiumIonServer->DefaultIonAccessToken
                        : this->IonAccessToken;

#if WITH_EDITOR
		this->CesiumIonServer->ResolveApiUrl();
#endif

		std::string ionAssetEndpointUrl =
			TCHAR_TO_UTF8(*this->CesiumIonServer->ApiUrl);

		if (!ionAssetEndpointUrl.empty()) {
			// Make sure the URL ends with a slash
			if (!ionAssetEndpointUrl.empty() && *ionAssetEndpointUrl.rbegin() != '/')
				ionAssetEndpointUrl += '/';

			this->_pTileset = MakeUnique<Cesium3DTilesSelection::Tileset>(
				externals,
				static_cast<int64_t>(this->IonAssetID),
				TCHAR_TO_UTF8(*token),
				options,
				ionAssetEndpointUrl);
		}
		break;
 }
}

void ACesium3DTileset::CreateTilesetDas(Cesium3DTilesSelection::TilesetExternals& externals, const Cesium3DTilesSelection::TilesetOptions& options, const Cesium3DTilesSelection::DasTilesetExtra& dasExtra)
{
	UE_LOG(LogCesium, Log, TEXT("Loading tileset from URL %s with DasExtra"), *this->Url);
	this->_pTileset = MakeUnique<Cesium3DTilesSelection::Tileset>(
		externals,
		TCHAR_TO_UTF8(*this->Url),
		options,
		dasExtra);
}

#pragma endregion
