// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#pragma region das
#include "RenderGraphFwd.h"

class FSceneView;

// 将当前已呈现高斯的拾取深度追加到调用者拥有的深度目标，不改写主 SceneDepth。
class CESIUMRUNTIME_API FCesiumGaussianSplatDepthRenderer
{
public:
  // 目标必须为已包含不透明场景深度的单采样深度纹理；无前台批次时不添加 Pass。
  static void AddPass(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef DepthTarget, float AlphaThreshold = 0.1f);
};
#pragma endregion
