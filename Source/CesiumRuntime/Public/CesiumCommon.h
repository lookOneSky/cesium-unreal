// Copyright 2020-2024 CesiumGS, Inc. and Contributors

#pragma once

#include "Runtime/Launch/Resources/Version.h"

#pragma region das
#define ENGINE_VERSION_5_8_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 8)
#define ENGINE_VERSION_5_7_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 7)
#pragma endregion
#define ENGINE_VERSION_5_5_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 5)
#define ENGINE_VERSION_5_4_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 4)
