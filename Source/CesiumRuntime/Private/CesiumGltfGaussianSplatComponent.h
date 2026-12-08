// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#include "CesiumGltfPrimitiveComponent.h"

#include "Math/Box.h"

#include <CesiumGltf/MeshPrimitive.h>

#include <glm/mat4x4.hpp>

#include "CesiumGltfGaussianSplatComponent.generated.h"

/**
 * Stores the data (positions, orientations, colors, etc) needed to render a
 * gaussian splat glTF.
 */
#pragma region das
/**
 * 按 SoA 布局存储单个 glTF MeshPrimitive 的高斯椭球数据，不含 UV、法线和索引。
 * 第 i 个高斯椭球（0 <= i < NumSplats）的数据构成及 CPU 占用大小：
 * - Positions[i*4 .. i*4+3]   : 16 B (4 float)，中心位置 XYZW（本地空间，Y 取反并乘 positionScaleFactor，W=0，对应 POSITION）
 * - Scales[i*4 .. i*4+3]      : 16 B (4 float)，三轴缩放 XYZW（乘 positionScaleFactor，W=0，对应 KHR_gaussian_splatting:SCALE）
 * - Orientations[i*4 .. i*4+3]: 16 B (4 float)，旋转四元数 XYZW（Y 取反并归一化，对应 KHR_gaussian_splatting:ROTATION）
 * - Colors[i*4 .. i*4+3]      : 16 B (4 float)，基础颜色与透明度 RGBA（[0,1]，对应 COLOR_0）
 * - SphericalHarmonics[(i*NumCoefficients + k)*4 .. +3]:
 *     NumCoefficients * 16 B（每系数 4 float、W=0，k < NumCoefficients，依次存放 1~3 阶 KHR_gaussian_splatting:SH_DEGREE_{1..3}_COEF_*）
 * 单球总大小（CPU）= 64 + NumCoefficients * 16 字节（GPU Buffer 另加 TileIndices 4 B/球）：
 * - 0 阶 SH（NumCoefficients = 0 ）:  64 B (16 float) | GPU:  68 B
 * - 1 阶 SH（NumCoefficients = 3 ）: 112 B (28 float) | GPU: 116 B
 * - 2 阶 SH（NumCoefficients = 8 ）: 192 B (48 float) | GPU: 196 B
 * - 3 阶 SH（NumCoefficients = 15）: 304 B (76 float) | GPU: 308 B
 */
#pragma endregion
USTRUCT()
struct FCesiumGltfGaussianSplatData {
  GENERATED_BODY()

  /**
   * The position data of this gaussian splat. This will have `NumSplats * 4`
   * values, laid out in sequential XYZW order. The W component will always be
   * zero.
   */
  TArray<float> Positions;

  /**
   * The scale data of this gaussian splat. This will have `NumSplats * 4`
   * values, laid out in sequential XYZW order. The W component will always be
   * zero.
   */
  TArray<float> Scales;

  /**
   * The orientation data of this gaussian splat. This will have `NumSplats * 4`
   * values, laid out in sequential XYZW order.
   */
  TArray<float> Orientations;

  /**
   * The color data of this gaussian splat. This will have `NumSplats * 4`
   * values, laid out in sequential RGBA order.
   */
  TArray<float> Colors;

  /**
   * The spherical harmonic data of this gaussian splat. This will have
   * `NumSplats * NumCoefficients * 4` values, laid out in sequential XYZW
   * order. For example, for a splat with second degree spherical harmonics, the
   * data will be laid out like: [ shd1_0, shd1_1, shd1_2, shd2_0, shd2_1,
   * shd2_2, shd2_3, shd2_4 ] where each `shdX_X` value is a set of four XYZW
   * values. This order then repeats for the next splat, and so on
   */
  TArray<float> SphericalHarmonics;

  /**
   * The bounds of this splat data in local space.
   */
  FBox Bounds;

  /**
   * The number of spherical harmonic coefficients contained in this data. This
   * will be either 0, 3, 8, or 15.
   */
  int32 NumCoefficients = 0;

  /**
   * The number of splats contained in this data.
   */
  int32 NumSplats = 0;

  /**
   * Creates an `FCesiumGltfGaussianSplatData` struct with no data.
   */
  FCesiumGltfGaussianSplatData() {}

  /**
   * Creates an `FCesiumGltfGaussianSplatData` struct with data from the given
   * mesh primitive.
   */
  FCesiumGltfGaussianSplatData(
      const CesiumGltf::Model& model,
      const CesiumGltf::MeshPrimitive& meshPrimitive);
#pragma region das
  // 解码时缓存最大单球轴尺度，供 CPU 瓦块粗裁剪使用。
  float mfMaxSplatScale = 0.0f;
#pragma endregion
};

/**
 * A component that represents and renders a glTF gaussian splat.
 */
UCLASS()
class UCesiumGltfGaussianSplatComponent : public UCesiumGltfPrimitiveComponent {
  GENERATED_BODY()

public:
  virtual void
  UpdateTransformFromCesium(const glm::dmat4& CesiumToUnrealTransform) override;

  virtual void OnVisibilityChanged() override;

  virtual void OnUpdateTransform(
      EUpdateTransformFlags UpdateTransformFlags,
      ETeleportType Teleport) override;

  /**
   * Registers this splat with the `UCesiumGaussianSplatSubsystem` so that it
   * will be considered for rendering.
   *
   * This will be called by `CesiumGltfComponent` when constructing a splat
   * glTF. You should not need to call it yourself.
   */
  void RegisterWithSubsystem();

  /**
   * Returns the transformation matrix of this glTF component as a
   * `glm::mat4x4`.
   */
  glm::mat4x4 GetMatrix() const;

  virtual void BeginDestroy() override;

#pragma region das
  // 当前 Tileset 开启 Keep LOD0 时，保留每条分支首个可绘制瓦块。
  bool ShouldKeepLod0Resident() const;

  void SetSplatData(TUniquePtr<FCesiumGltfGaussianSplatData>&& pSplatData)
  {
    this->mSplatData = MakeShareable(pSplatData.Release());
  }

  const TSharedPtr<const FCesiumGltfGaussianSplatData, ESPMode::ThreadSafe>& GetSplatData() const { return this->mSplatData; }

private:
  // Keep the decoded data alive until any queued upload is finished.
  TSharedPtr<const FCesiumGltfGaussianSplatData, ESPMode::ThreadSafe> mSplatData;
#pragma endregion
};
