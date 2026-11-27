// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#include "Runtime/Launch/Resources/Version.h"

#define ENGINE_VERSION_5_7_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 7)

#define ENGINE_VERSION_5_8_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 8)

#pragma region das
#define ENGINE_VERSION_5_5_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 5)
#define ENGINE_VERSION_5_4_OR_HIGHER                                           \
  (ENGINE_MAJOR_VERSION > 5 || ENGINE_MINOR_VERSION >= 4)
#pragma endregion
