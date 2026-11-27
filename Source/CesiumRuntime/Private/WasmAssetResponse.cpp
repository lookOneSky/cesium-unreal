// Copyright 2026 CesiumGS, Inc. and Contributors

#pragma region das

#include "WasmAssetResponse.h"

#if defined(PLATFORM_WASM) && PLATFORM_WASM

#include <emscripten/fetch.h>
#include <sstream>
#include <stdexcept>

WasmAssetResponse::WasmAssetResponse(emscripten_fetch_t* pFetch)
    : muStatusCode(pFetch->status)
{
    const size_t uHeaderLength = emscripten_fetch_get_response_headers_length(pFetch);
    std::vector<char> vHeaderBuffer(uHeaderLength + 1, '\0');
    emscripten_fetch_get_response_headers(pFetch, vHeaderBuffer.data(), vHeaderBuffer.size());
    std::istringstream oHeaderStream(vHeaderBuffer.data());
    std::string sLine;
    while (std::getline(oHeaderStream, sLine))
    {
        const size_t uSeparator = sLine.find(':');
        if (uSeparator == std::string::npos)
        {
            continue;
        }

        const std::string sName = sLine.substr(0, uSeparator);
        std::string sValue = sLine.substr(uSeparator + 1);
        const size_t uValueStart = sValue.find_first_not_of(" \t");
        sValue = uValueStart == std::string::npos ? "" : sValue.substr(uValueStart);
        const size_t uValueEnd = sValue.find_last_not_of(" \t\r");
        if (uValueEnd != std::string::npos)
        {
            sValue.resize(uValueEnd + 1);
        }
        mmapHeaders.insert_or_assign(sName, std::move(sValue));
    }

    const auto itContentType = mmapHeaders.find("Content-Type");
    if (itContentType != mmapHeaders.end())
    {
        msContentType = itContentType->second;
    }
    if (pFetch->numBytes > 0)
    {
        if (!pFetch->data)
        {
            throw std::runtime_error("Cesium browser response has no body buffer");
        }
        const std::byte* pData = reinterpret_cast<const std::byte*>(pFetch->data);
        mvData.assign(pData, pData + static_cast<size_t>(pFetch->numBytes));
    }

    // XHR has already decoded HTTP content encodings before exposing its body.
    mmapHeaders.erase("Content-Encoding");
    mmapHeaders.insert_or_assign("Content-Length", std::to_string(mvData.size()));
}

uint16_t WasmAssetResponse::statusCode() const
{
    return muStatusCode;
}

std::string WasmAssetResponse::contentType() const
{
    return msContentType;
}

const CesiumAsync::HttpHeaders& WasmAssetResponse::headers() const
{
    return mmapHeaders;
}

std::span<const std::byte> WasmAssetResponse::data() const
{
    return std::span<const std::byte>(mvData.data(), mvData.size());
}

#endif

#pragma endregion
