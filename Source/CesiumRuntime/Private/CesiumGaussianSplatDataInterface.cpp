// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#include "CesiumGaussianSplatDataInterface.h"

#pragma region das
#include "DasGaussian/FDasGaussianSplatCompletionExam.h"
#include "DasGaussian/FDasGaussianSplatSortAndNumCulling.h"
#include "DasGaussian/CesiumGaussianSplatDepthBatch.h"
#pragma endregion
#include "CesiumGltfGaussianSplatComponent.h"
#include "CesiumRuntime.h"

#include "Containers/Map.h"
#include "CoreMinimal.h"
#include "Engine/Engine.h"
#pragma region das
#if __has_include("HLSLTypeAliases.h")
#include "HLSLTypeAliases.h"
#endif
#pragma endregion
#include "Misc/FileHelper.h"
#include "NiagaraCommon.h"
#include "NiagaraCompileHashVisitor.h"
#include "NiagaraComponent.h"
#include "NiagaraDataInterface.h"
#pragma region das
#include "NiagaraGPUSystemTick.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraSimStageData.h"
#pragma endregion
#include "NiagaraRenderer.h"
#include "NiagaraShaderParametersBuilder.h"
#include "NiagaraSystemInstance.h"
#include "RHICommandList.h"
#include "ShaderCore.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>

const FString ComputeSplatFunctionName = TEXT("ComputeSplat");
#pragma region das
// 保留旧四输出函数，新增函数供 Niagara 显式绑定渲染可见性标签。
const FString ComputeSplatWithVisibilityFunctionName = TEXT("ComputeSplatWithVisibility");
#pragma endregion

#pragma region das
FNiagaraDataInterfaceProxyCesiumGaussianSplats::~FNiagaraDataInterfaceProxyCesiumGaussianSplats()
{
    this->ReleaseBuffers();
}

void FNiagaraDataInterfaceProxyCesiumGaussianSplats::ReleaseBuffers()
{
    // 撤销拾取发布后再释放原始输入，重置实例不能继续命中旧点。
    FCesiumGaussianSplatDepthBatch::RemoveProxy_RenderThread(this);
    // 先使延迟回读失效，再释放确认对象和本批输入缓冲区。
    if (this->mpCompletion)
    {
        this->mpCompletion->Invalidate();
    }
    this->mpCompletion.Reset();
    this->DispatchConfirmation.Reset();
    this->mnSimulationSlotCount = 0;
    this->StableOrderBuffer.Release();
    this->mpSelection.Reset();
    this->mpPresentedSelection.Reset();
    this->TileIndicesBuffer.Release();
    this->TileTransformsBuffer.Release();
    this->SplatSHDegreesBuffer.Release();
    this->PositionsBuffer.Release();
    this->ScalesBuffer.Release();
    this->OrientationsBuffer.Release();
    this->ColorsBuffer.Release();
    this->SHNonZeroCoeffsBuffer.Release();
#pragma endregion
}

#pragma region das
void FNiagaraDataInterfaceProxyCesiumGaussianSplats::PostStage(const FNDIGpuComputePostStageContext& Context)
{
    // ComputeSplat 的 out 参数由 Niagara 生成代码写入 Particles.Position / Color / SpriteSize / SpriteRotation，
    // 再经 StoreUpdateVariables -> OutputDataFloat 写入 Niagara 粒子 GPU Buffer（UAV）。
    // 本回调返回后，引擎通过 SwapGPU / SetDataToRender 选定渲染数据，
    // Sprite Renderer 以 SRV 读取这些粒子属性并绘制。
    // 计算结果直接留在 GPU；本接口的 PositionsBuffer / ColorsBuffer 等保存原始输入。
    // 此处只安排完成检测，不将粒子属性回读到 CPU 或重新上传。
    if (this->mpCompletion)
    {
        this->mpCompletion->PostStage(Context);
    }
    const FNiagaraSimStageData& sStage = Context.GetSimStageData();
    FNiagaraDataBuffer* pOutput = sStage.Destination ? sStage.Destination : sStage.Source;
    // 引擎紧随本回调把 Destination / Source 设为 DataToRender；此时发布才能供本帧拾取构图。
    if (sStage.bLastStage && sStage.bSetDataToRender && pOutput && this->mpSelection &&
        this->mpSelection->mnSystemInstanceId == Context.GetSystemInstanceID() &&
        this->mpSelection->mnSplatCount == this->TileIndicesBuffer.NumBytes / sizeof(uint32))
    {
        this->mpPresentedSelection = this->mpSelection;
        FCesiumGaussianSplatDepthBatch::UpdateSelection_RenderThread(this, this->mpPresentedSelection);
    }
    else if (sStage.bLastStage && sStage.bSetDataToRender)
    {
        this->mpPresentedSelection.Reset();
        FCesiumGaussianSplatDepthBatch::UpdateSelection_RenderThread(this, nullptr);
    }
}
#pragma endregion

#pragma region das
namespace
{
    // 在游戏线程保存变换与可见性快照，渲染命令不再访问组件对象。
    struct FCesiumGaussianSplatTileTransform
    {
        glm::mat4 Matrix;
        FTransform ComponentToWorld;
        bool Visible;
    };
#pragma endregion

#pragma region das
    void updateTileTransforms(FRHICommandListImmediate& RHICmdList,
        const TArray<FCesiumGaussianSplatTileTransform>& Transforms,
        FReadBuffer& Buffer)
    {
        if (Transforms.IsEmpty())
        {
            Buffer.Release();
            return;
        }
#pragma endregion

#pragma region das
        // Each tile corresponds to ten vectors:
        // 0: Tile transform row 0
        // 1: Tile transform row 1
        // 2: Tile transform row 2
        // 3: Tile transform row 3
        // 4: Inverse tile transform row 0
        // 5: Inverse tile transform row 1
        // 6: Inverse tile transform row 2
        // 7: Inverse tile transform row 3
        // 8: Tile scale (xyz), visibility (w)
        // 9: Tile rotation
        const int32 vectorsPerComponent = 10;
#pragma endregion

#pragma region das
        const int32 totalVectorCount = Transforms.Num() * vectorsPerComponent;
        const uint32 requiredByteLength = totalVectorCount * sizeof(FVector4f);
#pragma endregion

#pragma region das
        if (Buffer.NumBytes != requiredByteLength)
        {
            Buffer.Release();
            Buffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_TileTransformsBuffer"), sizeof(FVector4f),
                totalVectorCount, EPixelFormat::PF_A32B32G32R32F, BUF_Static);
        }
#pragma endregion

#pragma region das
        FVector4f* pBufferData =
            static_cast<FVector4f*>(RHICmdList.LockBuffer(Buffer.Buffer, 0, requiredByteLength, EResourceLockMode::RLM_WriteOnly));
#pragma endregion

#pragma region das
        for (int32 i = 0; i < Transforms.Num(); i++)
        {
            const int32 Offset = i * vectorsPerComponent;
#pragma endregion

#pragma region das
            const glm::mat4& tileMatrix = Transforms[i].Matrix;
            const FTransform& componentToWorld = Transforms[i].ComponentToWorld;
            FVector tileScale = componentToWorld.GetScale3D();
            FQuat tileRotation = componentToWorld.GetRotation();
            tileRotation.Normalize();
#pragma endregion

#pragma region das
            // Write in row-order for easy access in HLSL.
            pBufferData[Offset + 0] = FVector4f(tileMatrix[0][0], tileMatrix[1][0], tileMatrix[2][0], tileMatrix[3][0]);
            pBufferData[Offset + 1] = FVector4f(tileMatrix[0][1], tileMatrix[1][1], tileMatrix[2][1], tileMatrix[3][1]);
            pBufferData[Offset + 2] = FVector4f(tileMatrix[0][2], tileMatrix[1][2], tileMatrix[2][2], tileMatrix[3][2]);
            pBufferData[Offset + 3] = FVector4f(tileMatrix[0][3], tileMatrix[1][3], tileMatrix[2][3], tileMatrix[3][3]);
#pragma endregion

#pragma region das
            glm::dmat4 inverseTileMatrix(glm::inverse(tileMatrix));
            pBufferData[Offset + 4] =
                FVector4f(inverseTileMatrix[0][0], inverseTileMatrix[1][0], inverseTileMatrix[2][0], inverseTileMatrix[3][0]);
            pBufferData[Offset + 5] =
                FVector4f(inverseTileMatrix[0][1], inverseTileMatrix[1][1], inverseTileMatrix[2][1], inverseTileMatrix[3][1]);
            pBufferData[Offset + 6] =
                FVector4f(inverseTileMatrix[0][2], inverseTileMatrix[1][2], inverseTileMatrix[2][2], inverseTileMatrix[3][2]);
            pBufferData[Offset + 7] =
                FVector4f(inverseTileMatrix[0][3], inverseTileMatrix[1][3], inverseTileMatrix[2][3], inverseTileMatrix[3][3]);
#pragma endregion

#pragma region das
            pBufferData[Offset + 8] =
                FVector4f(static_cast<float>(tileScale.X), static_cast<float>(tileScale.Y), static_cast<float>(tileScale.Z),
                    Transforms[i].Visible ? 1.0f : 0.0f);
#pragma endregion

#pragma region das
            pBufferData[Offset + 9] = FVector4f(static_cast<float>(tileRotation.X), static_cast<float>(tileRotation.Y),
                static_cast<float>(tileRotation.Z), static_cast<float>(tileRotation.W));
        }
#pragma endregion

#pragma region das
        RHICmdList.UnlockBuffer(Buffer.Buffer);
    }
#pragma endregion

#pragma region das
    void updatePerSplatData(FRHICommandListImmediate& RHICmdList,
        const TArray<TSharedPtr<const FCesiumGltfGaussianSplatData, ESPMode::ThreadSafe>>& Components,
        const TArray<uint32>& StableOrderIndices,
        int32 ShCoefficientCount, int32 SplatCount, FNiagaraDataInterfaceProxyCesiumGaussianSplats& Proxy)
    {
        if (Components.IsEmpty() || SplatCount <= 0)
        {
            Proxy.StableOrderBuffer.Release();
            Proxy.PositionsBuffer.Release();
            Proxy.ScalesBuffer.Release();
            Proxy.OrientationsBuffer.Release();
            Proxy.ColorsBuffer.Release();
            Proxy.TileIndicesBuffer.Release();
            Proxy.SHNonZeroCoeffsBuffer.Release();
            Proxy.SplatSHDegreesBuffer.Release();
            return;
        }
#pragma endregion

#pragma region das
        const int32 requiredPositionBytes = SplatCount * sizeof(FVector4f);
        const int32 requiredDegreesBytes = Components.Num() * 3 * sizeof(uint32);
        const int32 requiredShCoeffBytes = ShCoefficientCount * sizeof(FVector4f);
        // 稳定排列仅在完整上传时重建；每帧 GPU 直接读取，不回读选中点。
        const uint32 nStableOrderBytes = uint32(SplatCount) * sizeof(uint32);
        check(StableOrderIndices.Num() == SplatCount);
        if (Proxy.StableOrderBuffer.NumBytes != nStableOrderBytes)
        {
            Proxy.StableOrderBuffer.Release();
            Proxy.StableOrderBuffer.Initialize(
                RHICmdList, TEXT("CesiumGaussianSplatStableOrder"), sizeof(uint32), SplatCount, PF_R32_UINT, BUF_Static);
        }
        void* pStableOrder = RHICmdList.LockBuffer(Proxy.StableOrderBuffer.Buffer, 0, nStableOrderBytes, RLM_WriteOnly);
        FMemory::Memcpy(pStableOrder, StableOrderIndices.GetData(), nStableOrderBytes);
        RHICmdList.UnlockBuffer(Proxy.StableOrderBuffer.Buffer);
#pragma endregion

#pragma region das
        if (Proxy.PositionsBuffer.NumBytes != requiredPositionBytes)
        {
            Proxy.PositionsBuffer.Release();
            Proxy.ScalesBuffer.Release();
            Proxy.OrientationsBuffer.Release();
            Proxy.ColorsBuffer.Release();
            Proxy.TileIndicesBuffer.Release();
#pragma endregion

#pragma region das
            Proxy.PositionsBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_Positions"), sizeof(FVector4f),
                SplatCount, EPixelFormat::PF_A32B32G32R32F, BUF_Static);
            Proxy.ScalesBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_Scales"), sizeof(FVector4f),
                SplatCount, EPixelFormat::PF_A32B32G32R32F, BUF_Static);
            Proxy.OrientationsBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_Orientations"),
                sizeof(FVector4f), SplatCount, EPixelFormat::PF_A32B32G32R32F, BUF_Static);
            Proxy.ColorsBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_Colors"), sizeof(FVector4f),
                SplatCount, EPixelFormat::PF_A32B32G32R32F, BUF_Static);
#pragma endregion

#pragma region das
            Proxy.TileIndicesBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_SplatIndicesBuffer"),
                sizeof(uint32), SplatCount, EPixelFormat::PF_R32_UINT, BUF_Static);
        }
#pragma endregion

#pragma region das
        if (Proxy.SplatSHDegreesBuffer.NumBytes != requiredDegreesBytes)
        {
            Proxy.SplatSHDegreesBuffer.Release();
            Proxy.SplatSHDegreesBuffer.Initialize(RHICmdList, TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_SplatSHDegrees"),
                sizeof(uint32), Components.Num() * 3, EPixelFormat::PF_R32_UINT, BUF_Static);
        }
#pragma endregion

#pragma region das
        if (Proxy.SHNonZeroCoeffsBuffer.NumBytes != requiredShCoeffBytes)
        {
            Proxy.SHNonZeroCoeffsBuffer.Release();
            if (ShCoefficientCount > 0)
            {
                Proxy.SHNonZeroCoeffsBuffer.Initialize(RHICmdList,
                    TEXT("FNiagaraDataInterfaceProxyCesiumGaussianSplat_SHNonZeroCoeffsBuffer"), sizeof(FVector4f), ShCoefficientCount,
                    EPixelFormat::PF_A32B32G32R32F, BUF_Static);
            }
        }
#pragma endregion

#pragma region das
        float* pPositionsBuffer = static_cast<float*>(
            RHICmdList.LockBuffer(Proxy.PositionsBuffer.Buffer, 0, requiredPositionBytes, EResourceLockMode::RLM_WriteOnly));
        float* pScalesBuffer = static_cast<float*>(
            RHICmdList.LockBuffer(Proxy.ScalesBuffer.Buffer, 0, requiredPositionBytes, EResourceLockMode::RLM_WriteOnly));
        float* pOrientationsBuffer = static_cast<float*>(
            RHICmdList.LockBuffer(Proxy.OrientationsBuffer.Buffer, 0, requiredPositionBytes, EResourceLockMode::RLM_WriteOnly));
        float* pColorsBuffer = static_cast<float*>(
            RHICmdList.LockBuffer(Proxy.ColorsBuffer.Buffer, 0, requiredPositionBytes, EResourceLockMode::RLM_WriteOnly));
        float* pSHNonZeroCoeffsBuffer = ShCoefficientCount > 0
            ? static_cast<float*>(RHICmdList.LockBuffer(Proxy.SHNonZeroCoeffsBuffer.Buffer, 0,
                ShCoefficientCount * 4 * sizeof(float), EResourceLockMode::RLM_WriteOnly))
            : nullptr;
        uint32* pIndexBuffer = static_cast<uint32*>(
            RHICmdList.LockBuffer(Proxy.TileIndicesBuffer.Buffer, 0, SplatCount * sizeof(uint32), EResourceLockMode::RLM_WriteOnly));
        uint32* pSHDegreesBuffer = static_cast<uint32*>(RHICmdList.LockBuffer(
            Proxy.SplatSHDegreesBuffer.Buffer, 0, Components.Num() * sizeof(uint32) * 3, EResourceLockMode::RLM_WriteOnly));
#pragma endregion

#pragma region das
        int32 coeffCountWritten = 0;
        int32 splatCountWritten = 0;
        for (int32 i = 0; i < Components.Num(); i++)
        {
            const FCesiumGltfGaussianSplatData& SplatData = *Components[i];
#pragma endregion

#pragma region das
            FPlatformMemory::Memcpy(reinterpret_cast<void*>(pPositionsBuffer + splatCountWritten * 4),
                SplatData.Positions.GetData(), SplatData.Positions.Num() * sizeof(float));
            FPlatformMemory::Memcpy(reinterpret_cast<void*>(pScalesBuffer + splatCountWritten * 4),
                SplatData.Scales.GetData(), SplatData.Scales.Num() * sizeof(float));
            FPlatformMemory::Memcpy(reinterpret_cast<void*>(pOrientationsBuffer + splatCountWritten * 4),
                SplatData.Orientations.GetData(), SplatData.Orientations.Num() * sizeof(float));
            FPlatformMemory::Memcpy(reinterpret_cast<void*>(pColorsBuffer + splatCountWritten * 4),
                SplatData.Colors.GetData(), SplatData.Colors.Num() * sizeof(float));
            if (SplatData.NumCoefficients > 0)
            {
                FPlatformMemory::Memcpy(reinterpret_cast<void*>(pSHNonZeroCoeffsBuffer + coeffCountWritten * 4),
                    SplatData.SphericalHarmonics.GetData(), SplatData.SphericalHarmonics.Num() * sizeof(float));
            }
            for (int32 j = 0; j < SplatData.NumSplats; j++)
            {
                pIndexBuffer[splatCountWritten + j] = static_cast<uint32>(i);
            }
#pragma endregion

#pragma region das
            pSHDegreesBuffer[i * 3] =
                static_cast<uint32>(SplatData.NumCoefficients);
            pSHDegreesBuffer[i * 3 + 1] = static_cast<uint32>(coeffCountWritten);
            pSHDegreesBuffer[i * 3 + 2] = static_cast<uint32>(splatCountWritten);
#pragma endregion

#pragma region das
            splatCountWritten += SplatData.NumSplats;
            coeffCountWritten +=
                SplatData.NumSplats * SplatData.NumCoefficients;
        }
#pragma endregion

#pragma region das
        RHICmdList.UnlockBuffer(Proxy.PositionsBuffer.Buffer);
        RHICmdList.UnlockBuffer(Proxy.ScalesBuffer.Buffer);
        RHICmdList.UnlockBuffer(Proxy.OrientationsBuffer.Buffer);
        RHICmdList.UnlockBuffer(Proxy.ColorsBuffer.Buffer);
        if (ShCoefficientCount > 0)
        {
            RHICmdList.UnlockBuffer(Proxy.SHNonZeroCoeffsBuffer.Buffer);
        }
        RHICmdList.UnlockBuffer(Proxy.TileIndicesBuffer.Buffer);
        RHICmdList.UnlockBuffer(Proxy.SplatSHDegreesBuffer.Buffer);
    }
#pragma endregion
} // namespace

#pragma region das
UCesiumGaussianSplatDataInterface::UCesiumGaussianSplatDataInterface(const FObjectInitializer& Initializer)
    : UNiagaraDataInterface(Initializer)
{
    this->Proxy = MakeUnique<FNiagaraDataInterfaceProxyCesiumGaussianSplats>();
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::RequiresEarlyViewData() const
{
    return true;
}
#pragma endregion

#if WITH_EDITORONLY_DATA

#pragma region das
void UCesiumGaussianSplatDataInterface::GetParameterDefinitionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, FString& OutHLSL)
{
    UNiagaraDataInterface::GetParameterDefinitionHLSL(ParamInfo, OutHLSL);
    /*
     * 以下以 GS 为示例前缀，实际前缀为 Niagara 传入的 ParamInfo.DataInterfaceHLSLSymbol。
     *
     * int GS_SplatBufferCount;         // 高斯点数量，用于检查索引是否越界
     * int GS_CoverageEnabled;          // 是否记录高斯点已被处理
     * RWBuffer<uint> GS_Coverage;      // 记录处理情况的位图
     *
     * Buffer<uint> GS_TileIndices;      // 每个高斯点属于哪个瓦片
     * Buffer<float4> GS_TileTransforms; // 每个瓦片的变换、缩放、旋转等数据
     *
     * Buffer<float4> GS_Positions;    // 每个高斯点的位置
     * Buffer<float4> GS_Scales;       // 每个高斯点的缩放
     * Buffer<float4> GS_Orientations; // 每个高斯点的旋转四元数
     * Buffer<float4> GS_Colors;       // 每个高斯点的基础颜色
     *
     * Buffer<uint> GS_SplatSHDegrees;    // 球谐系数的数量、偏移等索引信息
     * Buffer<float4> GS_SHNonZeroCoeffs; // 根据观察方向调整颜色所用的球谐系数
     */
    OutHLSL.Appendf(TEXT("int %s_SplatBufferCount;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("int %s_SimulationSlotCount;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("int %s_CoverageEnabled;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("RWBuffer<uint> %s_Coverage;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("int %s_SelectionReady;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("Buffer<uint> %s_SelectedMask;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("Buffer<uint> %s_SelectedIndices;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("Buffer<uint> %s_SelectionCount;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("Buffer<float4> %s_ProjectedSprites;\n"), *ParamInfo.DataInterfaceHLSLSymbol);
    OutHLSL.Appendf(TEXT("Buffer<uint> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_TileIndices"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_TileTransforms"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_Positions"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_Scales"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_Orientations"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_Colors"));
    OutHLSL.Appendf(TEXT("Buffer<uint> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_SplatSHDegrees"));
    OutHLSL.Appendf(TEXT("Buffer<float4> %s%s;\n"), *ParamInfo.DataInterfaceHLSLSymbol, TEXT("_SHNonZeroCoeffs"));
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::GetFunctionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo,
    const FNiagaraDataInterfaceGeneratedFunction& FunctionInfo, int FunctionInstanceIndex, FString& OutHLSL)
{
    if (UNiagaraDataInterface::GetFunctionHLSL(ParamInfo, FunctionInfo, FunctionInstanceIndex, OutHLSL))
    {
        return true;
    }
#pragma endregion

#pragma region das
    const bool bWithVisibility = FunctionInfo.DefinitionName == *ComputeSplatWithVisibilityFunctionName;
    if (FunctionInfo.DefinitionName == *ComputeSplatFunctionName || bWithVisibility)
    {
        const FString Path = GetShaderSourceFilePath("/Plugin/CesiumForUnreal/Private/CesiumGaussianSplatCompute.usf");
        if (Path.IsEmpty())
        {
            UE_LOG(LogCesium, Error, TEXT("Can't find source file path for gaussian splat compute shader"));
            return false;
        }
#pragma endregion

#pragma region das
        FString ShaderTemplate;
        FFileHelper::LoadFileToString(ShaderTemplate, *Path);
#pragma endregion

#pragma region das
        const TMap<FString, FStringFormatArg> ArgsBounds = {
            {TEXT("SplatBufferCount"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SplatBufferCount"))},
            {TEXT("SimulationSlotCount"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SimulationSlotCount"))},
            {TEXT("CoverageEnabled"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_CoverageEnabled"))},
            {TEXT("Coverage"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_Coverage"))},
            {TEXT("SelectionReady"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SelectionReady"))},
            {TEXT("SelectedMask"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SelectedMask"))},
            {TEXT("SelectedIndices"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SelectedIndices"))},
            {TEXT("SelectionCount"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SelectionCount"))},
            {TEXT("ProjectedSprites"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_ProjectedSprites"))},
#pragma endregion
#pragma region das
            {TEXT("FunctionName"), FStringFormatArg(FunctionInfo.InstanceName + (bWithVisibility ? TEXT("") : TEXT("_WithVisibility")))},
            {TEXT("IndicesBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_TileIndices"))},
            {TEXT("TileTransformsBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_TileTransforms"))},
            {TEXT("SHCoeffs"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SHNonZeroCoeffs"))},
            {TEXT("SHDegrees"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_SplatSHDegrees"))},
            {TEXT("ScalesBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_Scales"))},
            {TEXT("OrientationsBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_Orientations"))},
            {TEXT("ColorsBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_Colors"))},
            {TEXT("PositionsBuffer"), FStringFormatArg(ParamInfo.DataInterfaceHLSLSymbol + TEXT("_Positions"))}};
#pragma endregion

#pragma region das
        // GetFunctionHLSL 在编译期生成 HLSL 源码字符串；返回 bool 表示函数代码是否生成成功。
        // 运行时 ComputeSplat 的计算结果通过 out 参数输出，与此处的 OutHLSL 字符串不同。
        OutHLSL += FString::Format(*ShaderTemplate, ArgsBounds);
        if (!bWithVisibility)
        {
            // 旧资产仍可编译；切换到新函数并绑定标签后才启用真正的绘制实例剔除。
            OutHLSL.Appendf(
                TEXT(
                    "\nvoid %s(float4x4 A, float4x4 B, int I, float3 C, out float4 P, out float4 V, out float2 S, out float R)\n{\n int T;\n %s_WithVisibility(A, B, I, C, P, V, S, R, T);\n}\n"),
                *FunctionInfo.InstanceName, *FunctionInfo.InstanceName);
        }
    }
    else
    {
        return false;
#pragma endregion
    }

#pragma region das
    return true;
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::AppendCompileHash(FNiagaraCompileHashVisitor* InVisitor) const
{
    bool bSuccess = UNiagaraDataInterface::AppendCompileHash(InVisitor);
    bSuccess &= InVisitor->UpdateShaderParameters<FGaussianSplatShaderParams>();
    // 检测模板变更时同步失效 Niagara GPU 编译缓存。
    bSuccess &= FDasGaussianSplatCompletionExam::AppendCompileHash(InVisitor);
    return bSuccess;
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::GetFunctions(TArray<FNiagaraFunctionSignature>& OutFunctions)
{
    FNiagaraFunctionSignature Sig;
    Sig.Name = *ComputeSplatFunctionName;
    Sig.Inputs.Add(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("GaussianSplatNDI")));
    Sig.Inputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetMatrix4Def(), TEXT("M_SystemLocalToWorld")));
    Sig.Inputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetMatrix4Def(), TEXT("M_SystemWorldToLocal")));
    Sig.Inputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Index")));
    Sig.Inputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("CameraPosition")));
    // ComputeSplat 输出每个高斯点的渲染属性：
    // OutPosition.xyz -> Particles.Position：三维位置。
    // OutColor -> Particles.Color：RGBA 颜色和透明度。
    // OutSpriteSize -> Particles.SpriteSize：精灵宽高。
    // OutSpriteRotation -> Particles.SpriteRotation：旋转角度，单位为度。
    // Niagara 脚本将这些属性写入自身管理的粒子数据 GPU Buffer，供 Sprite Renderer 读取，不输出纹理。
    // 本数据接口的 PositionsBuffer、ColorsBuffer 等保存原始输入，与上述粒子输出缓冲区不同。
    Sig.Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetVec4Def(), TEXT("OutPosition")));
    Sig.Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetColorDef(), TEXT("OutColor")));
    Sig.Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetVec2Def(), TEXT("OutSpriteSize")));
    Sig.Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("OutSpriteRotation")));
    Sig.bMemberFunction = true;
    Sig.bRequiresContext = false;
    OutFunctions.Add(Sig);
    Sig.Name = *ComputeSplatWithVisibilityFunctionName;
    Sig.Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("OutRendererVisibilityTag")));
    OutFunctions.Add(Sig);
#pragma endregion
}
#endif

#pragma region das
void UCesiumGaussianSplatDataInterface::BuildShaderParameters(FNiagaraShaderParametersBuilder& Builder) const
{
    Builder.AddNestedStruct<FGaussianSplatShaderParams>();
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::SetShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context) const
{
    FGaussianSplatShaderParams* Params = Context.GetParameterNestedStruct<FGaussianSplatShaderParams>();
    if (!Params)
    {
        return;
    }
#pragma endregion

#pragma region das
    auto& DIProxy = Context.GetProxy<FNiagaraDataInterfaceProxyCesiumGaussianSplats>();
    // Niagara 为模拟 Pass 设置参数时，将已上传的原始点 Buffer 以 SRV 绑定给 Compute Shader。
    // 此处绑定的是输入数据；粒子输出 Buffer 的 UAV 由 Niagara 调度器负责绑定。
    Params->SplatBufferCount = DIProxy.TileIndicesBuffer.NumBytes / sizeof(uint32);
    Params->SimulationSlotCount = DIProxy.mnSimulationSlotCount;
    // 显式 RDG SRV 将预算写入与 Niagara 读取关联，未准备好时保持隐藏。
    DIProxy.mpSelection = FDasGaussianSplatSortAndNumCulling::BuildSelection(
        Context, DIProxy, Params->SelectedMask, Params->ProjectedSprites, Params->SelectedIndices, Params->SelectionCount);
    Params->SelectionReady = DIProxy.mpSelection ? 1 : 0;
    if (Params->SelectionReady == 0)
    {
        const auto& sDispatch = Context.GetComputeDispatchInterface();
        FRDGBuilder& sGraphBuilder = Context.GetGraphBuilder();
        Params->SelectedMask = sDispatch.GetEmptyBufferSRV(sGraphBuilder, PF_R32_UINT);
        Params->SelectedIndices = Params->SelectedMask;
        Params->SelectionCount = Params->SelectedMask;
        Params->ProjectedSprites = sDispatch.GetEmptyBufferSRV(sGraphBuilder, PF_A32B32G32R32F);
    }
    Params->TileIndices = FNiagaraRenderer::GetSrvOrDefaultUInt(DIProxy.TileIndicesBuffer.SRV);
    Params->TileTransforms = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.TileTransformsBuffer.SRV);
    Params->Positions = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.PositionsBuffer.SRV);
    Params->Scales = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.ScalesBuffer.SRV);
    Params->Orientations = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.OrientationsBuffer.SRV);
    Params->Colors = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.ColorsBuffer.SRV);
    Params->SHNonZeroCoeffs = FNiagaraRenderer::GetSrvOrDefaultFloat4(DIProxy.SHNonZeroCoeffsBuffer.SRV);
    Params->SplatSHDegrees = FNiagaraRenderer::GetSrvOrDefaultUInt(DIProxy.SplatSHDegreesBuffer.SRV);
    // 旧的 GPU tick 可能在恢复模拟后才调度；核对批次、实例和模拟帧再确认。
    auto& pConfirmation = DIProxy.DispatchConfirmation;
    if (pConfirmation && pConfirmation->FirstTick != INDEX_NONE && Context.GetSystemInstanceID() == pConfirmation->SystemInstanceId &&
        DIProxy.PositionsBuffer.SRV.IsValid() && Context.IsResourceBound(&Params->Positions))
    {
        const uint8* pSystemParameters = Context.GetSystemTick().SystemParamData;
        if (pSystemParameters &&
            reinterpret_cast<const FNiagaraSystemParameters*>(pSystemParameters)->EngineTickCount >= pConfirmation->FirstTick)
        {
            pConfirmation->Bound.Store(true);
            pConfirmation.Reset();
        }
    }
    // 为符合实例、Tick 和阶段条件的本次模拟准备 Coverage UAV，记录各合法点索引是否被处理。
    if (Params->SelectionReady != 0)
    {
        FDasGaussianSplatCompletionExam::BindShaderParameters(Context, *Params, DIProxy.mpCompletion);
    }
    else
    {
        // 缺少本帧选择时不能把全隐藏的后台批次标记为已准备好。
        Params->CoverageEnabled = 0;
        Params->Coverage = Context.IsResourceBound(&Params->Coverage)
            ? Context.GetComputeDispatchInterface().GetEmptyBufferUAV(Context.GetGraphBuilder(), PF_R32_UINT)
            : nullptr;
    }
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::PostInitProperties()
{
    UNiagaraDataInterface::PostInitProperties();
#pragma endregion

#pragma region das
    if (HasAnyFlags(RF_ClassDefaultObject))
    {
        ENiagaraTypeRegistryFlags DIFlags = ENiagaraTypeRegistryFlags::AllowAnyVariable | ENiagaraTypeRegistryFlags::AllowParameter;
        FNiagaraTypeRegistry::Register(FNiagaraTypeDefinition(GetClass()), DIFlags);
    }
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::InitPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
    check(SystemInstance);
    FNDICesiumGaussianSplats_InstanceData* pInstData = new (PerInstanceData) FNDICesiumGaussianSplats_InstanceData();
#pragma endregion

#pragma region das
    // 每个 Component 使用独立 DI；同一个 DI 在一个世界中只能拥有一个实例。
    check(!this->_worldToProxyData.Contains(SystemInstance->GetWorld()));
    this->_worldToProxyData.Emplace(SystemInstance->GetWorld(), pInstData);
    this->MarkDirty();
    return true;
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::DestroyPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
    check(SystemInstance);
    this->_worldToProxyData.Remove(SystemInstance->GetWorld());
#pragma endregion

#pragma region das
    FNDICesiumGaussianSplats_InstanceData* pInstData = static_cast<FNDICesiumGaussianSplats_InstanceData*>(PerInstanceData);
    if (pInstData->mpCompletion)
    {
        pInstData->mpCompletion->Invalidate();
    }
    pInstData->~FNDICesiumGaussianSplats_InstanceData();
    // 最后一个世界实例销毁后，在渲染线程释放代理持有的输入与确认对象。
    if (this->_worldToProxyData.IsEmpty())
    {
        FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy = this->GetProxyAs<FNiagaraDataInterfaceProxyCesiumGaussianSplats>();
        ENQUEUE_RENDER_COMMAND(FClearCesiumGaussianSplatBuffers)
        (
            [pProxy](FRHICommandListImmediate&)
            {
                pProxy->ReleaseBuffers();
            });
    }
}
#pragma endregion

#pragma region das
bool UCesiumGaussianSplatDataInterface::UploadDataToGPU(
    UWorld* pWorld, const TArray<FCesiumGaussianSplatRenderData>& aRenderData, int32 iSplatCount, int32 iSimulationSlotCount)
{
    FNDICesiumGaussianSplats_InstanceData** ppData = this->_worldToProxyData.Find(pWorld);
    // 可见性命令可以紧跟正在上传的同一组槽，新 fence 覆盖此前排队的渲染命令。
    if (!ppData || !this->IsDirty() || (this->_splatsDirty && this->IsUpdatingForWorld(pWorld)))
    {
        return false;
    }

    FNDICesiumGaussianSplats_InstanceData* pData = *ppData;
    FNiagaraDataInterfaceProxyCesiumGaussianSplats* pProxy = this->GetProxyAs<FNiagaraDataInterfaceProxyCesiumGaussianSplats>();

    const bool bUpdateSplats = this->_splatsDirty;
    // 共享点数据随渲染命令保活，变换与可见性则按提交时的值独立保存。
    TArray<TSharedPtr<const FCesiumGltfGaussianSplatData, ESPMode::ThreadSafe>> aSplatData;
    aSplatData.Reserve(bUpdateSplats ? aRenderData.Num() : 0);
    TArray<FCesiumGaussianSplatTileTransform> aTileTransforms;
    aTileTransforms.Reserve(aRenderData.Num());
    // 源点排序只影响预算同距时的选择，不调整真实输入和常驻 LOD0 的槽位。
    TArray<TPair<uint32, FIntPoint>> aStableRanges;
    TArray<uint32> aStableOrderIndices;
    int32 iSourceOffset = 0;
    int32 iSHCoefficientCount = 0;
    for (const FCesiumGaussianSplatRenderData& sRenderData : aRenderData)
    {
        if (!sRenderData.mpSplatData)
        {
            // 局部可见性更新须保留已卸载瓦块的索引，直到下次完整上传压缩空槽。
            check(!bUpdateSplats);
            aTileTransforms.Add({glm::mat4(1.0f), FTransform::Identity, false});
            continue;
        }
        aTileTransforms.Add({sRenderData.mMatrix, sRenderData.msComponentToWorld, sRenderData.mbVisible});
        // 仅更新瓦块时，跳过原始点数据收集。
        if (!bUpdateSplats)
        {
            continue;
        }
        const auto& pSplatData = sRenderData.mpSplatData;
        iSHCoefficientCount += pSplatData->NumCoefficients * pSplatData->NumSplats;
        aSplatData.Add(pSplatData);
        const UObject* pComponent = sRenderData.mkeyComponent.ResolveObjectPtr();
        const uint32 nStableId = pComponent ? pComponent->GetUniqueID() : GetTypeHash(sRenderData.mkeyComponent);
        aStableRanges.Emplace(nStableId, FIntPoint(iSourceOffset, pSplatData->NumSplats));
        iSourceOffset += pSplatData->NumSplats;
    }
    if (bUpdateSplats)
    {
        aStableRanges.StableSort(
            [](const TPair<uint32, FIntPoint>& A, const TPair<uint32, FIntPoint>& B)
            {
                return A.Key < B.Key;
            });
        aStableOrderIndices.Reserve(iSplatCount);
        for (const auto& sRange : aStableRanges)
        {
            for (int32 iLocalIndex = 0; iLocalIndex < sRange.Value.Y; ++iLocalIndex)
            {
                aStableOrderIndices.Add(uint32(sRange.Value.X + iLocalIndex));
            }
        }
    }
    this->_tilesDirty = false;
    this->_splatsDirty = false;
    // 每次提交创建独立确认对象，旧批次的延迟回读不能确认新输入。
    if (pData->mpCompletion)
    {
        pData->mpCompletion->Invalidate();
    }
    pData->DispatchConfirmation = MakeShared<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe>();
    pData->mpCompletion =
        MakeShared<FDasGaussianSplatCompletionExam, ESPMode::ThreadSafe>(iSimulationSlotCount, pData->DispatchConfirmation);
    // 同一渲染命令切换瓦块索引与变换，未暂停的 Niagara 不会读到两代数据的组合。
    ENQUEUE_RENDER_COMMAND(FUpdateCesiumGaussianSplatBatch)
    (
        [pProxy, pConfirmation = pData->DispatchConfirmation, pCompletion = pData->mpCompletion,
            aTileTransforms = MoveTemp(aTileTransforms), aSplatData = MoveTemp(aSplatData),
            aStableOrderIndices = MoveTemp(aStableOrderIndices), iSHCoefficientCount, iSplatCount, iSimulationSlotCount,
            bUpdateSplats](FRHICommandListImmediate& RHICmdList)
        {
            if (bUpdateSplats)
            {
                // 渲染线程通过 LockBuffer、Memcpy、UnlockBuffer 上传 CPU 原始点属性，供 ComputeSplat 读取。
                updatePerSplatData(RHICmdList, aSplatData, aStableOrderIndices, iSHCoefficientCount, iSplatCount, *pProxy);
            }
            // 批次更新后禁止把旧选择继续发布给新输入。
            pProxy->mpSelection.Reset();
            pProxy->mpPresentedSelection.Reset();
            pProxy->mnSimulationSlotCount = iSimulationSlotCount;
            // 上传瓦块变换及可见性；仅更新瓦块信息时复用已有的原始点属性 Buffer。
            updateTileTransforms(RHICmdList, aTileTransforms, pProxy->TileTransformsBuffer);
            pProxy->DispatchConfirmation = pConfirmation;
            pProxy->mpCompletion = pCompletion;
        });
    // 此 fence 跟踪排队渲染命令的进度；本批 GPU 计算完成仍由 Completion 的异步回读确认。
    pData->UploadFence.emplace().BeginFence();

    return true;
}

void UCesiumGaussianSplatDataInterface::RequestCompletionCheck(UWorld* pWorld, uint64 nSystemInstanceId, int32 nFirstTick)
{
    auto* pData = this->_worldToProxyData.FindRef(pWorld);
    if (pData && pData->mpCompletion)
    {
        // 排在粒子数提交后，只有这个实例从该帧起的 GPU 模拟可确认本批数据。
        ENQUEUE_RENDER_COMMAND(FRequestCesiumSplatCompletionCheck)
        (
            [pCompletion = pData->mpCompletion, nSystemInstanceId, nFirstTick](FRHICommandListImmediate&)
            {
                pCompletion->PrepareCompletionCheck(nSystemInstanceId, nFirstTick);
            });
    }
}

bool UCesiumGaussianSplatDataInterface::HasBoundCurrentBatch(UWorld* pWorld) const
{
    const auto* pData = this->_worldToProxyData.FindRef(pWorld);
    return pData && pData->DispatchConfirmation && pData->DispatchConfirmation->Bound.Load();
}

bool UCesiumGaussianSplatDataInterface::HasCompletedCurrentBatch(UWorld* pWorld) const
{
    const auto* pData = this->_worldToProxyData.FindRef(pWorld);
    return pData && pData->mpCompletion && pData->mpCompletion->IsCompleted();
}
#pragma endregion

#pragma region das
int32 UCesiumGaussianSplatDataInterface::PerInstanceDataSize() const
{
    return sizeof(FNDICesiumGaussianSplats_InstanceData);
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::CanExecuteOnTarget(ENiagaraSimTarget target) const
{
    return target == ENiagaraSimTarget::GPUComputeSim;
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::MarkDirty()
{
    this->_splatsDirty = true;
    this->_tilesDirty = true;
#pragma endregion
}

#pragma region das
void UCesiumGaussianSplatDataInterface::MarkTilesDirty()
{
    this->_tilesDirty = true;
#pragma endregion
}

#pragma region das
bool UCesiumGaussianSplatDataInterface::IsUpdatingForWorld(UWorld* pWorld) const
{
    if (!this->_worldToProxyData.Contains(pWorld))
    {
        return false;
    }
#pragma endregion

#pragma region das
    const auto& sFence = this->_worldToProxyData[pWorld]->UploadFence;
    return sFence && !sFence->IsFenceComplete();
#pragma endregion
}
