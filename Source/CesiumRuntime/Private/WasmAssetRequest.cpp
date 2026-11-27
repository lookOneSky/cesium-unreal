// Copyright 2026 CesiumGS, Inc. and Contributors

#pragma region das

#include "WasmAssetRequest.h"

#if defined(PLATFORM_WASM) && PLATFORM_WASM

#include "WasmAssetResponse.h"
#include <emscripten/fetch.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <cstring>
#include <exception>
#include <stdexcept>

WasmAssetRequest::WasmAssetRequest(
    const std::string& sMethod,
    const std::string& sUrl,
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& vHeaders,
    const std::span<const std::byte>& vPayload,
    const CesiumAsync::Promise<std::shared_ptr<CesiumAsync::IAssetRequest>>& oPromise)
    : msMethod(sMethod),
      msUrl(sUrl),
      mmapRequestHeaders(vHeaders.begin(), vHeaders.end()),
      mvPayload(vPayload.begin(), vPayload.end()),
      moPromise(oPromise)
{
    mvHeaderPointers.reserve(mmapRequestHeaders.size() * 2 + 1);
    for (const auto& oHeader : mmapRequestHeaders)
    {
        mvHeaderPointers.push_back(oHeader.first.c_str());
        mvHeaderPointers.push_back(oHeader.second.c_str());
    }
    mvHeaderPointers.push_back(nullptr);
}

WasmAssetRequest::~WasmAssetRequest() = default;

CesiumAsync::Future<std::shared_ptr<CesiumAsync::IAssetRequest>> WasmAssetRequest::Create(
    const CesiumAsync::AsyncSystem& oAsyncSystem,
    const std::string& sMethod,
    const std::string& sUrl,
    const std::vector<CesiumAsync::IAssetAccessor::THeader>& vHeaders,
    const std::span<const std::byte>& vPayload)
{
    auto oPromise = oAsyncSystem.createPromise<std::shared_ptr<CesiumAsync::IAssetRequest>>();
    auto oFuture = oPromise.getFuture();
    if (sMethod.empty() || sMethod.size() >= sizeof(emscripten_fetch_attr_t::requestMethod) || sUrl.empty())
    {
        oPromise.reject(std::runtime_error("Invalid Cesium browser request"));
        return oFuture;
    }

    auto pRequest = std::make_shared<WasmAssetRequest>(sMethod, sUrl, vHeaders, vPayload, oPromise);
    auto pContext = std::make_unique<std::shared_ptr<WasmAssetRequest>>(pRequest);
    // Keep this queue for the runtime lifetime; requests may outlive a tileset.
    static em_proxying_queue* pQueue = em_proxying_queue_create();
    if (!pQueue || !emscripten_proxy_async(pQueue, emscripten_main_runtime_thread_id(), &WasmAssetRequest::StartOnBrowserThread, pContext.get()))
    {
        pRequest->moPromise.reset();
        oPromise.reject(std::runtime_error("Could not queue Cesium browser request"));
        return oFuture;
    }
    pContext.release();
    return oFuture;
}

void WasmAssetRequest::StartOnBrowserThread(void* pContext)
{
    const auto& pRequest = *static_cast<std::shared_ptr<WasmAssetRequest>*>(pContext);
    emscripten_fetch_attr_t oAttributes;
    emscripten_fetch_attr_init(&oAttributes);
    std::memcpy(oAttributes.requestMethod, pRequest->msMethod.c_str(), pRequest->msMethod.size() + 1);
    oAttributes.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY | EMSCRIPTEN_FETCH_REPLACE;
    oAttributes.timeoutMSecs = 60000;
    oAttributes.userData = pContext;
    oAttributes.onsuccess = &WasmAssetRequest::CompleteOnBrowserThread;
    oAttributes.onerror = &WasmAssetRequest::CompleteOnBrowserThread;
    oAttributes.requestHeaders = pRequest->mvHeaderPointers.data();
    oAttributes.requestData = pRequest->mvPayload.empty() ? nullptr : reinterpret_cast<const char*>(pRequest->mvPayload.data());
    oAttributes.requestDataSize = pRequest->mvPayload.size();
    if (!emscripten_fetch(&oAttributes, pRequest->msUrl.c_str()))
    {
        auto oPromise = *pRequest->moPromise;
        pRequest->moPromise.reset();
        delete static_cast<std::shared_ptr<WasmAssetRequest>*>(pContext);
        oPromise.reject(std::runtime_error("Could not start Cesium browser request"));
    }
}

void WasmAssetRequest::CompleteOnBrowserThread(emscripten_fetch_t* pFetch)
{
    std::unique_ptr<emscripten_fetch_t, decltype(&emscripten_fetch_close)> pFetchOwner(pFetch, &emscripten_fetch_close);
    std::unique_ptr<std::shared_ptr<WasmAssetRequest>> pContext(static_cast<std::shared_ptr<WasmAssetRequest>*>(pFetch->userData));
    const auto pRequest = *pContext;
    auto oPromise = *pRequest->moPromise;
    pRequest->moPromise.reset();
    if (pFetch->status == 0)
    {
        oPromise.reject(std::runtime_error("Cesium browser request failed: network, CORS or timeout"));
        return;
    }

    try
    {
        // Preserve HTTP error responses so ion can handle authorization refresh.
        pRequest->mpResponse = std::make_unique<WasmAssetResponse>(pFetch);
    }
    catch (...)
    {
        oPromise.reject(std::current_exception());
        return;
    }
    oPromise.resolve(std::static_pointer_cast<CesiumAsync::IAssetRequest>(pRequest));
}

const std::string& WasmAssetRequest::method() const
{
    return msMethod;
}

const std::string& WasmAssetRequest::url() const
{
    return msUrl;
}

const CesiumAsync::HttpHeaders& WasmAssetRequest::headers() const
{
    return mmapRequestHeaders;
}

const CesiumAsync::IAssetResponse* WasmAssetRequest::response() const
{
    return mpResponse.get();
}

#endif

#pragma endregion
