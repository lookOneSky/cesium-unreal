// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectKey.h"

class ACesium3DTileset;
class UCesiumGltfGaussianSplatComponent;
class UWorld;

// 在 CPU 按瓦块粗裁剪，避免上传明显过远的细节数据。
class FDasGaussianSplatCull
{
public:
  // 全部有效相机均无需该瓦块时裁剪；Keep LOD0 始终保留。
  static bool ShouldCull(const UCesiumGltfGaussianSplatComponent* pComponent);

private:
  void updateFrame();
  bool shouldCull(const UCesiumGltfGaussianSplatComponent* pComponent);
  const TArray<FVector>& getCameraLocations(ACesium3DTileset* pTileset);
  bool hasOrthographicView(UWorld* pWorld) const;

  // 每个 Tileset 每帧仅收集一次相机，不持有世界对象。
  TMap<FObjectKey, TArray<FVector>> mmapCameraLocations;
  // 上一帧的裁剪状态用于避免距离边界附近反复上传。
  TSet<FObjectKey> msetCulledComponents;
  TSet<FObjectKey> msetPreviouslyCulledComponents;
  uint64 mnFrameNumber = MAX_uint64;
  // 角直径阈值一半的平方正弦值，0 表示关闭。
  double mdMinHalfAngleSinSquared = 0.0;
};
#pragma endregion
