// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include <vector>

namespace Cesium3DTilesSelection
{
  class Tile;
  class ViewState;
}

// 高斯瓦块提交前的 CPU 距离过滤。
class FDasUtilsTilesDistanceCull
{
public:
  // 任一相机在距离范围内即可提交；未启用限制或无视图时放行。
  static bool ShouldSubmitGaussianSplatTile(const Cesium3DTilesSelection::Tile& Tile, const std::vector<Cesium3DTilesSelection::ViewState>& Views);
};
#pragma endregion
