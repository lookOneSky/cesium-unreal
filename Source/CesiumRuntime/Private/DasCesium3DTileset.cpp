// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#include "DasCesium3DTileset.h"

// 构造函数,设置项目定制的默认参数 add Jiangs
ADasCesium3DTileset::ADasCesium3DTileset() : Super()
{
  MaximumScreenSpaceError = 64.0;
  SetIgnoreTilesetGltfUpAxis(true);
  SetTilesetSource(ETilesetSource::FromUrl);
}

#pragma endregion
