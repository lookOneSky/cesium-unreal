// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#include "CesiumRuntime.h"
#include "CesiumRuntimeSettings.h"
#include "HAL/FileManager.h"
#include "HttpModule.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"
#include "SpdlogUnrealLoggerSink.h"
#include "UnrealAssetAccessor.h"
#include "UnrealTaskProcessor.h"

#pragma region das
#include "DasGaussian/CesiumGaussianSplatDepthRenderer.h"
#include "DasGameStateBase.h"
#include "DasSceneDepthViewExtension.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#pragma endregion

#include <Cesium3DTilesContent/registerAllTileContentTypes.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/CachingAssetAccessor.h>
#include <CesiumAsync/GunzipAssetAccessor.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/SqliteCache.h>
#include <CesiumUtility/Tracing.h>
#include <Modules/ModuleManager.h>
#include <spdlog/spdlog.h>

#if CESIUM_TRACING_ENABLED
#include <chrono>
#endif

#define LOCTEXT_NAMESPACE "FCesiumRuntimeModule"

DEFINE_LOG_CATEGORY(LogCesium);

#pragma region das
namespace
{
  // 忽略高斯透明尾部，拾取最近达到阈值的精灵平面。
  TAutoConsoleVariable<float> CVarDasSceneDepthGaussianAlphaThreshold(
      TEXT("das.SceneDepth.GaussianAlphaThreshold"),
      0.2f,
      TEXT("Minimum Gaussian alpha used for screen-to-world picking."),
      ECVF_RenderThreadSafe);

  void AddCesiumGaussianPickingDepthPass_RenderThread(FRDGBuilder& rGraphBuilder, const FSceneView& rView, FRDGTexture* pDepthTarget)
  {
    const float fAlphaThreshold = FMath::Clamp(CVarDasSceneDepthGaussianAlphaThreshold.GetValueOnRenderThread(), 0.001f, 1.0f);
    FCesiumGaussianSplatDepthRenderer::AddPass(rGraphBuilder, rView, pDepthTarget, fAlphaThreshold);
  }
}
#pragma endregion

void FCesiumRuntimeModule::StartupModule() {
  Cesium3DTilesContent::registerAllTileContentTypes();

  std::shared_ptr<spdlog::logger> pLogger = spdlog::default_logger();
  pLogger->sinks() = {std::make_shared<SpdlogUnrealLoggerSink>()};

  FModuleManager::Get().LoadModuleChecked(TEXT("HTTP"));

  CESIUM_TRACE_INIT(
      "cesium-trace-" +
      std::to_string(std::chrono::time_point_cast<std::chrono::microseconds>(
                         std::chrono::steady_clock::now())
                         .time_since_epoch()
                         .count()) +
      ".json");

  FString PluginShaderDir = FPaths::Combine(
      IPluginManager::Get().FindPlugin(TEXT("CesiumForUnreal"))->GetBaseDir(),
      TEXT("Shaders"));
  AddShaderSourceDirectoryMapping(
      TEXT("/Plugin/CesiumForUnreal"),
      PluginShaderDir);

#pragma region das
  // 监听各游戏世界的 GameState，客户端也能接入本地拾取扩展。
  moPostWorldInitializationHandle = FWorldDelegates::OnPostWorldInitialization.AddRaw(this, &FCesiumRuntimeModule::HandleWorldInitialized);
  if (GEngine)
  {
    // 模块重新加载时补接入已经存在的游戏世界。
    for (const FWorldContext& rWorldContext : GEngine->GetWorldContexts())
    {
      UWorld* pWorld = rWorldContext.World();
      RegisterWorldGameState(pWorld);
    }
  }
#pragma endregion
}

void FCesiumRuntimeModule::ShutdownModule()
{
#pragma region das
  FWorldDelegates::OnPostWorldInitialization.Remove(moPostWorldInitializationHandle);
  moPostWorldInitializationHandle.Reset();
  for (const TPair<TWeakObjectPtr<UWorld>, FDelegateHandle>& rWorldHandle : mmapGameStateSetHandles)
  {
    if (UWorld* pWorld = rWorldHandle.Key.Get())
    {
      pWorld->GameStateSetEvent.Remove(rWorldHandle.Value);
    }
  }
  mmapGameStateSetHandles.Reset();
  // 清除各扩展的函数指针，并等待排队渲染完成后再卸载模块。
  for (const TWeakPtr<FDasSceneDepthViewExtension, ESPMode::ThreadSafe>& pWeakExtension : maPickingDepthExtensions)
  {
    TSharedPtr<FDasSceneDepthViewExtension, ESPMode::ThreadSafe> pExtension = pWeakExtension.Pin();
    if (pExtension.IsValid())
    {
      pExtension->SetPickingDepthPassCallback(nullptr);
    }
  }
  maPickingDepthExtensions.Reset();
#pragma endregion
  CESIUM_TRACE_SHUTDOWN();
}

#pragma region das
void FCesiumRuntimeModule::HandleWorldInitialized(UWorld* pWorld, const UWorld::InitializationValues sInitializationValues)
{
  RegisterWorldGameState(pWorld);
}

void FCesiumRuntimeModule::RegisterWorldGameState(UWorld* pWorld)
{
  if (!IsValid(pWorld) || !pWorld->IsGameWorld())
  {
    return;
  }

  const TWeakObjectPtr<UWorld> pWeakWorld(pWorld);
  if (mmapGameStateSetHandles.Contains(pWeakWorld))
  {
    return;
  }

  // 先订阅再补接已有状态，兼容客户端晚到的复制和模块重新加载。
  mmapGameStateSetHandles.Add(pWeakWorld, pWorld->GameStateSetEvent.AddRaw(this, &FCesiumRuntimeModule::HandleGameStateSet));
  HandleGameStateSet(pWorld->GetGameState());
}

void FCesiumRuntimeModule::HandleGameStateSet(AGameStateBase* pGameState)
{
  ADasGameStateBase* pDasGameState = Cast<ADasGameStateBase>(pGameState);
  if (!IsValid(pDasGameState) || pDasGameState->IsTemplate() || pDasGameState->GetNetMode() == NM_DedicatedServer)
  {
    return;
  }

  TSharedPtr<FDasSceneDepthViewExtension, ESPMode::ThreadSafe> pExtension = pDasGameState->GetSceneDepthViewExtension();
  if (pExtension.IsValid())
  {
    pExtension->SetPickingDepthPassCallback(&AddCesiumGaussianPickingDepthPass_RenderThread);
    maPickingDepthExtensions.AddUnique(TWeakPtr<FDasSceneDepthViewExtension, ESPMode::ThreadSafe>(pExtension));
  }
}
#pragma endregion

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FCesiumRuntimeModule, CesiumRuntime)

FCesium3DTilesetIonTroubleshooting OnCesium3DTilesetIonTroubleshooting{};
FCesiumRasterOverlayIonTroubleshooting
    OnCesiumRasterOverlayIonTroubleshooting{};
FCesiumFeaturesMetadataAddProperties OnCesiumFeaturesMetadataAddProperties{};
FCesiumVoxelMetadataBuildShader OnCesiumVoxelMetadataBuildShader{};

CesiumAsync::AsyncSystem& getAsyncSystem() noexcept {
  static CesiumAsync::AsyncSystem asyncSystem(
      std::make_shared<UnrealTaskProcessor>());
  return asyncSystem;
}

namespace {

std::string getCacheDatabaseName() {
#if PLATFORM_ANDROID
  FString BaseDirectory = FPaths::ProjectPersistentDownloadDir();
#elif PLATFORM_IOS
  FString BaseDirectory =
      FPaths::Combine(*FPaths::ProjectSavedDir(), TEXT("Cesium"));
  if (!IFileManager::Get().DirectoryExists(*BaseDirectory)) {
    IFileManager::Get().MakeDirectory(*BaseDirectory, true);
  }
#else
  FString BaseDirectory = FPaths::ProjectUserDir();
#endif

  FString CesiumDBFile =
      FPaths::Combine(*BaseDirectory, TEXT("cesium-request-cache.sqlite"));
  FString PlatformAbsolutePath =
      IFileManager::Get().ConvertToAbsolutePathForExternalAppForWrite(
          *CesiumDBFile);

  UE_LOG(
      LogCesium,
      Display,
      TEXT("Caching Cesium requests in %s"),
      *PlatformAbsolutePath);

  return TCHAR_TO_UTF8(*PlatformAbsolutePath);
}

} // namespace

std::shared_ptr<CesiumAsync::ICacheDatabase>& getCacheDatabase() {
  static int MaxCacheItems =
      GetDefault<UCesiumRuntimeSettings>()->MaxCacheItems;

  static std::shared_ptr<CesiumAsync::ICacheDatabase> pCacheDatabase =
      std::make_shared<CesiumAsync::SqliteCache>(
          spdlog::default_logger(),
          getCacheDatabaseName(),
          MaxCacheItems);

  return pCacheDatabase;
}

const std::shared_ptr<CesiumAsync::IAssetAccessor>& getAssetAccessor() {
  static int RequestsPerCachePrune =
      GetDefault<UCesiumRuntimeSettings>()->RequestsPerCachePrune;
  static std::shared_ptr<CesiumAsync::IAssetAccessor> pAssetAccessor =
      std::make_shared<CesiumAsync::GunzipAssetAccessor>(
          std::make_shared<CesiumAsync::CachingAssetAccessor>(
              spdlog::default_logger(),
              std::make_shared<UnrealAssetAccessor>(),
              getCacheDatabase(),
              RequestsPerCachePrune));
  return pAssetAccessor;
}
