// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include <memory>

class ACesium3DTileset;
class UCesiumRasterOverlay;

#pragma region das
class AGameModeBase;
class FDasSceneDepthViewExtension;
#pragma endregion

namespace CesiumAsync {
class AsyncSystem;
class IAssetAccessor;
class ICacheDatabase;
} // namespace CesiumAsync

DECLARE_LOG_CATEGORY_EXTERN(LogCesium, Log, All);

class FCesiumRuntimeModule : public IModuleInterface {
public:
  /** IModuleInterface implementation */
  virtual void StartupModule() override;
  virtual void ShutdownModule() override;

#pragma region das
private:
  // 从初始化后的 GameMode 取得扩展并接入高斯拾取。
  void HandleGameModeInitialized(AGameModeBase* pGameMode);

  FDelegateHandle moGameModeInitializedHandle; // GameMode 初始化事件句柄。
  TArray<TWeakPtr<FDasSceneDepthViewExtension, ESPMode::ThreadSafe>> maPickingDepthExtensions; // 卸载时清除各世界的回调。
#pragma endregion
};

/**
 * The delegate for the OnCesium3DTilesetIonTroubleshooting, which is triggered
 * when the tileset encounters a load error.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(
    FCesium3DTilesetIonTroubleshooting,
    ACesium3DTileset*);

CESIUMRUNTIME_API extern FCesium3DTilesetIonTroubleshooting
    OnCesium3DTilesetIonTroubleshooting;

/**
 * The delegate for the OnCesiumRasterOverlayIonTroubleshooting, which is
 * triggered when the tileset encounters a load error.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(
    FCesiumRasterOverlayIonTroubleshooting,
    UCesiumRasterOverlay*);

CESIUMRUNTIME_API extern FCesiumRasterOverlayIonTroubleshooting
    OnCesiumRasterOverlayIonTroubleshooting;

/**
 * The delegate for the OnCesiumFeaturesMetadataAddProperties, which is
 * triggered when "Add Properties" is clicked on
 * UCesiumFeaturesMetadataComponent.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(
    FCesiumFeaturesMetadataAddProperties,
    ACesium3DTileset*);

CESIUMRUNTIME_API extern FCesiumFeaturesMetadataAddProperties
    OnCesiumFeaturesMetadataAddProperties;

/**
 * The delegate for the OnCesiumVoxelMetadataBuildShader, which is
 * triggered when "Build Shader" is clicked on
 * UCesiumVoxelMetadataComponent.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(
    FCesiumVoxelMetadataBuildShader,
    ACesium3DTileset*);

CESIUMRUNTIME_API extern FCesiumVoxelMetadataBuildShader
    OnCesiumVoxelMetadataBuildShader;

CESIUMRUNTIME_API CesiumAsync::AsyncSystem& getAsyncSystem() noexcept;
CESIUMRUNTIME_API const std::shared_ptr<CesiumAsync::IAssetAccessor>&
getAssetAccessor();

CESIUMRUNTIME_API std::shared_ptr<CesiumAsync::ICacheDatabase>&
getCacheDatabase();
