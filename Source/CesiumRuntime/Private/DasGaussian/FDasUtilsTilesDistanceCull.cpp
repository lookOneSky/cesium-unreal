// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "FDasUtilsTilesDistanceCull.h"

#include "HAL/IConsoleManager.h"
#include "Math/UnrealMathUtility.h"
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/ViewState.h>

// 距离单位为米，小于等于零时关闭限制。
static TAutoConsoleVariable<float> CVarGaussianSplatMaxSubmitDistanceMeters(
    TEXT("Cesium.GaussianSplat.MaxSubmitDistanceMeters"),
    0.0f,
    TEXT("Maximum camera distance in meters to submit a Gaussian splat tile to Niagara. <= 0 disables the limit."));

bool FDasUtilsTilesDistanceCull::ShouldSubmitGaussianSplatTile(const Cesium3DTilesSelection::Tile& Tile, const std::vector<Cesium3DTilesSelection::ViewState>& Views)
{
  const double dMaxDistanceMeters = CVarGaussianSplatMaxSubmitDistanceMeters.GetValueOnGameThread();
  if (dMaxDistanceMeters <= 0.0 || Views.empty())
  {
    return true;
  }

  // 使用 Cesium 米坐标，任一相机到内容包围体的距离在范围内即可提交。
  const auto& optContentBounds = Tile.getContentBoundingVolume();
  const auto& sBounds = optContentBounds ? *optContentBounds : Tile.getBoundingVolume();
  const double dMaxDistanceSquared = FMath::Square(dMaxDistanceMeters);
  for (const Cesium3DTilesSelection::ViewState& sView : Views)
  {
    if (sView.computeDistanceSquaredToBoundingVolume(sBounds) <= dMaxDistanceSquared)
    {
      return true;
    }
  }
  return false;
}
#pragma endregion
