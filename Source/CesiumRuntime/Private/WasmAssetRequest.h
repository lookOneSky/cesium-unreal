// Copyright 2026 CesiumGS, Inc. and Contributors

#pragma region das

#pragma once

#include "HAL/Platform.h"

#if defined(PLATFORM_WASM) && PLATFORM_WASM

#include "CesiumAsync/AsyncSystem.h"
#include "CesiumAsync/IAssetAccessor.h"
#include "CesiumAsync/IAssetRequest.h"
#include <memory>
#include <optional>
#include <vector>

struct emscripten_fetch_t;

class WasmAssetRequest final : public CesiumAsync::IAssetRequest
{
public:
    WasmAssetRequest(const std::string& sMethod, const std::string& sUrl, const std::vector<CesiumAsync::IAssetAccessor::THeader>& vHeaders, const std::span<const std::byte>& vPayload, const CesiumAsync::Promise<std::shared_ptr<CesiumAsync::IAssetRequest>>& oPromise);
    virtual ~WasmAssetRequest() override;

    static CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> Create(const CesiumAsync::AsyncSystem& oAsyncSystem, const std::string& sMethod, const std::string& sUrl, const std::vector<CesiumAsync::IAssetAccessor::THeader>& vHeaders, const std::span<const std::byte>& vPayload);
    virtual const std::string& method() const override;
    virtual const std::string& url() const override;
    virtual const CesiumAsync::HttpHeaders& headers() const override;
    virtual const CesiumAsync::IAssetResponse* response() const override;

private:
    static void StartOnBrowserThread(void* pContext);
    static void CompleteOnBrowserThread(emscripten_fetch_t* pFetch);

    std::string msMethod;
    std::string msUrl;
    CesiumAsync::HttpHeaders mmapRequestHeaders;
    std::vector<const char*> mvHeaderPointers;
    std::vector<std::byte> mvPayload;
    std::unique_ptr<CesiumAsync::IAssetResponse> mpResponse;
    std::optional<CesiumAsync::Promise<std::shared_ptr<CesiumAsync::IAssetRequest>>> moPromise;
};

#endif

#pragma endregion
