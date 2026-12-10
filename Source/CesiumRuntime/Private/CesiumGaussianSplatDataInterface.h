// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma once

#include "CoreMinimal.h"
#include "NiagaraDataInterface.h"
#include "NiagaraDataInterfaceBase.h"
#include "RHIUtilities.h"
#include "RenderCommandFence.h"
#pragma region das
#include "RenderGraphFwd.h"
#include "UObject/ObjectKey.h"
#include <glm/mat4x4.hpp>
#pragma endregion
#include <optional>

#include "CesiumGaussianSplatDataInterface.generated.h"

class UCesiumGaussianSplatSubsystem;
#pragma region das
class UCesiumGltfGaussianSplatComponent;
class FCesiumGaussianSplatCompletion;
struct FCesiumGaussianSplatSelection;
struct FCesiumGltfGaussianSplatData;

// 提交时使用独立快照，等待队列和渲染命令不再访问瓦块组件。
struct FCesiumGaussianSplatRenderData
{
  FObjectKey mkeyComponent;
  TSharedPtr<const FCesiumGltfGaussianSplatData, ESPMode::ThreadSafe> mpSplatData;
  glm::mat4 mMatrix = glm::mat4(1.0f);
  FTransform msComponentToWorld;
  bool mbVisible = false;
};

// 每批缓冲区持有独立的确认对象。实例和帧号仅由渲染线程访问，游戏线程只读取原子标志。
struct FCesiumSplatDispatchConfirmation
{
  uint64 SystemInstanceId = 0;
  int32 FirstTick = INDEX_NONE;
  TAtomic<bool> Bound{false};
};
#pragma endregion

struct FNiagaraDataInterfaceProxyCesiumGaussianSplats
    : public FNiagaraDataInterfaceProxy {
  virtual ~FNiagaraDataInterfaceProxyCesiumGaussianSplats();

#pragma region das
  // 使当前批次的确认失效，并释放渲染线程持有的输入缓冲区。
  void ReleaseBuffers();
  // Niagara 在渲染线程构建 GPU 模拟 RDG 时调用，入口位于 NiagaraGpuComputeDispatch.cpp：
  // FNiagaraGpuComputeDispatch::ExecuteTicks -> PostStageInterface -> 本接口。
  // 此时模拟 Pass 已加入 RDG，GPU 不一定已执行完成；本接口转发给当前批次的 Completion，
  // 安排覆盖位图和最终粒子数的异步回读，用于确认本批次计算完成。
  virtual void PostStage(const FNDIGpuComputePostStageContext& Context) override;
#pragma endregion

  virtual int32 PerInstanceDataPassedToRenderThreadSize() const override {
    return 0;
  }

  FReadBuffer TileIndicesBuffer;
  FReadBuffer TileTransformsBuffer;
  FReadBuffer SplatSHDegreesBuffer;
  FReadBuffer PositionsBuffer;
  FReadBuffer ScalesBuffer;
  FReadBuffer OrientationsBuffer;
  FReadBuffer ColorsBuffer;
  FReadBuffer SHNonZeroCoeffsBuffer;
#pragma region das
  TSharedPtr<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe> DispatchConfirmation;
  // 每个批次的完整性检测由独立共享对象管理。
  TSharedPtr<FCesiumGaussianSplatCompletion, ESPMode::ThreadSafe> mpCompletion;
  // 批次的模拟槽位数，原始输入仍保留完整索引。
  int32 mnSimulationSlotCount = 0;
  // 排序使用独立源点排列。
  FReadBuffer StableOrderBuffer;
  // 当前模拟和已选作渲染输出的选择结果分别保活，避免后台覆盖前台拾取。
  TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe> mpSelection;
  TSharedPtr<FCesiumGaussianSplatSelection, ESPMode::ThreadSafe> mpPresentedSelection;
#pragma endregion
};

struct FNDICesiumGaussianSplats_InstanceData {
#pragma region das
  // 上传栅栏只跟踪渲染命令进度，不表示 GPU 粒子模拟已经完成。
  std::optional<FRenderCommandFence> UploadFence;
  // 绑定确认检查当前批次是否已被使用，完整性检测再核验 GPU 的最终输出。
  TSharedPtr<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe> DispatchConfirmation;
  TSharedPtr<FCesiumGaussianSplatCompletion, ESPMode::ThreadSafe> mpCompletion;
#pragma endregion
};

BEGIN_SHADER_PARAMETER_STRUCT(FGaussianSplatShaderParams, )
#pragma region das
// 输入点数限制有效索引范围，覆盖位图用于核验本次模拟处理了全部索引。
SHADER_PARAMETER(int32, SplatBufferCount)
SHADER_PARAMETER(int32, SimulationSlotCount)
SHADER_PARAMETER(int32, CoverageEnabled)
SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, Coverage)
// GPU 选择结果在 Niagara 模拟前生成，作为 RDG 读取依赖绑定。
SHADER_PARAMETER(int32, SelectionReady)
SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SelectedMask)
SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SelectedIndices)
SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SelectionCount)
SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, ProjectedSprites)
#pragma endregion
SHADER_PARAMETER_SRV(Buffer<uint>, TileIndices)
SHADER_PARAMETER_SRV(Buffer<float4>, TileTransforms)
SHADER_PARAMETER_SRV(Buffer<float4>, Positions)
SHADER_PARAMETER_SRV(Buffer<float3>, Scales)
SHADER_PARAMETER_SRV(Buffer<float4>, Orientations)
SHADER_PARAMETER_SRV(Buffer<float4>, Colors)
SHADER_PARAMETER_SRV(Buffer<uint>, SplatSHDegrees)
SHADER_PARAMETER_SRV(Buffer<float3>, SHNonZeroCoeffs)
END_SHADER_PARAMETER_STRUCT()

UCLASS()
class UCesiumGaussianSplatDataInterface : public UNiagaraDataInterface {
  GENERATED_BODY()

  UCesiumGaussianSplatDataInterface(const FObjectInitializer& Initializer);

public:
  /**
   * UNiagaraDataInterface overrides.
   */
  virtual bool InitPerInstanceData(
      void* PerInstanceData,
      FNiagaraSystemInstance* SystemInstance) override;
  virtual void DestroyPerInstanceData(
      void* PerInstanceData,
      FNiagaraSystemInstance* SystemInstance) override;
#pragma region das
  // virtual bool PerInstanceTick(
  //     void* PerInstanceData,
  //     FNiagaraSystemInstance* SystemInstance,
  //     float DeltaSeconds) override;
#pragma endregion
  virtual int32 PerInstanceDataSize() const override;

#pragma region das
  // virtual bool HasPreSimulateTick() const override { return true; }
#pragma endregion
  virtual bool CanExecuteOnTarget(ENiagaraSimTarget target) const override;
#pragma region das
  // 预算筛选需要本帧相机，调度到 PostInitViews 后执行。
  virtual bool RequiresEarlyViewData() const override;
#pragma endregion

  /**
   * Marks all render data dirty so it can be rewritten to the GPU at the next
   * opportunity.
   */
  void MarkDirty();

#pragma region das
  /** 仅标记当前可渲染瓦块的变换数据需要更新。 */
#pragma endregion
  void MarkTilesDirty();

  bool IsDirty() const { return this->_tilesDirty || this->_splatsDirty; }

  /**
   * Whether any render command updates are currently in progress for the given
   * world.
   */
  bool IsUpdatingForWorld(UWorld* pWorld) const;

#pragma region das
  // 查询是否需要完整重传高斯点属性，而非仅更新瓦块变换与可见性。
  bool AreSplatsDirty() const { return this->_splatsDirty; }
  // 按快照顺序提交本批输入，保留仅可见性更新所需的稳定槽位。
  bool QueueUpdateForWorld(UWorld* pWorld, const TArray<FCesiumGaussianSplatRenderData>& aRenderData, int32 iSplatCount, int32 iSimulationSlotCount);
  // 指定允许确认本批输出的 Niagara 实例及最早模拟帧。
  void RequestCompletionCheck(UWorld* pWorld, uint64 nSystemInstanceId, int32 nFirstTick);
  // 查询目标实例是否已在允许的模拟帧中绑定本批输入。
  bool HasBoundCurrentBatch(UWorld* pWorld) const;
  // 当前批的完整索引覆盖和最终输出数量均已通过 GPU 异步回读。
  bool HasCompletedCurrentBatch(UWorld* pWorld) const;
#pragma endregion

protected:
#if WITH_EDITORONLY_DATA
#pragma region das
  // Niagara 编译 GPU 脚本、生成数据接口 HLSL 时调用，声明 ComputeSplat 使用的参数：
  // 高斯点数量、瓦片索引/变换、位置/缩放/朝向/颜色、球谐数据，以及索引覆盖检测的开关与缓冲区。
#pragma endregion
  virtual void GetParameterDefinitionHLSL(
      const FNiagaraDataInterfaceGPUParamInfo& ParamInfo,
      FString& OutHLSL) override;
#pragma region das
  // Niagara 编译 GPU 脚本时，按使用到的函数生成 HLSL；本类用 CesiumGaussianSplatCompute.usf 提供 ComputeSplat。
  // ComputeSplat 接收点索引、系统坐标变换和相机位置，计算高斯点投影、可见性裁剪及视角相关的球谐颜色，
  // 输出 OutPosition、OutColor、OutSpriteSize、OutSpriteRotation，并在启用时记录本批索引覆盖情况。
#pragma endregion
  virtual bool GetFunctionHLSL(
      const FNiagaraDataInterfaceGPUParamInfo& ParamInfo,
      const FNiagaraDataInterfaceGeneratedFunction& FunctionInfo,
      int FunctionInstanceIndex,
      FString& OutHLSL) override;
  virtual bool
  AppendCompileHash(FNiagaraCompileHashVisitor* InVisitor) const override;

  virtual void
  GetFunctions(TArray<FNiagaraFunctionSignature>& OutFunctions) override;
#endif

  virtual void BuildShaderParameters(
      FNiagaraShaderParametersBuilder& Builder) const override;
  virtual void SetShaderParameters(
      const FNiagaraDataInterfaceSetShaderParametersContext& Context)
      const override;

  virtual void PostInitProperties() override;

private:
  bool _splatsDirty = true;
  bool _tilesDirty = true;

  TMap<UWorld*, FNDICesiumGaussianSplats_InstanceData*> _worldToProxyData;
};
