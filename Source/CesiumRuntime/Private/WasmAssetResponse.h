// Copyright 2026 CesiumGS, Inc. and Contributors

#pragma region das

#pragma once

#include "HAL/Platform.h"

#if defined(PLATFORM_WASM) && PLATFORM_WASM

#include "CesiumAsync/IAssetResponse.h"
#include <vector>

struct emscripten_fetch_t;

class WasmAssetResponse final : public CesiumAsync::IAssetResponse
{
public:
    explicit WasmAssetResponse(emscripten_fetch_t* pFetch);

    virtual uint16_t statusCode() const override;
    virtual std::string contentType() const override;
    virtual const CesiumAsync::HttpHeaders& headers() const override;
    virtual std::span<const std::byte> data() const override;

private:
    uint16_t muStatusCode;
    std::string msContentType;
    CesiumAsync::HttpHeaders mmapHeaders;
    std::vector<std::byte> mvData;
};

#endif

#pragma endregion
