// Copyright 2020-2026 CesiumGS, Inc. and Contributors

#pragma region das
#pragma once
#include "CoreMinimal.h"
#include "NiagaraDataInterface.h"
#include "RenderGraphFwd.h"

struct FCesiumSplatDispatchConfirmation;
class FGaussianSplatShaderParams;
struct FNiagaraCompileHashVisitor;

// 每批独立持有 GPU 完整性检测，原 DI 只负责转发生命周期和回调。
class FDasGaussianSplatCompletionExam : public TSharedFromThis<FDasGaussianSplatCompletionExam, ESPMode::ThreadSafe>
{
public:
  // 保存本批次的预期高斯点数和调度确认对象。
  FDasGaussianSplatCompletionExam(int32 iExpectedCount, const TSharedPtr<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe>& pConfirmation);

  // 满足实例、起始 Tick 和模拟阶段条件时，创建、清零并绑定本次模拟的索引覆盖位图。
  static void BindShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context, FGaussianSplatShaderParams& Params, const TSharedPtr<FDasGaussianSplatCompletionExam, ESPMode::ThreadSafe>& pCompletion);

  // 在最终模拟阶段后提交覆盖位图和 GPU 粒子数的异步回读，由回调核验是否完成。
  void PostStage(const FNDIGpuComputePostStageContext& Context);

  // 在渲染线程设置目标实例和起始 Tick，更新输出版本并重置完成状态；空批次直接完成。
  void PrepareCompletionCheck(uint64 nSystemInstanceId, int32 nFirstTick);

  // 使本批次失效，后续回读结果不再生效，完成查询返回 false；可由游戏线程调用。
  void Invalidate();

  // 线程安全地查询本批次是否仍有效且已完成。
  bool IsCompleted() const;
#if WITH_EDITORONLY_DATA
  // 将计算和完整性检测着色器文件纳入 Niagara 编译哈希，返回是否全部更新成功。
  static bool AppendCompileHash(FNiagaraCompileHashVisitor* pVisitor);
#endif

private:
  // 核对回读版本、缓冲区大小、实际粒子数及全部有效索引覆盖位，通过后标记本批次完成。
  void CheckReadback(TConstArrayView<TPair<void*, uint32>> aBuffers, uint64 nOutputVersion);

  // 兼容原绑定确认；实例和帧号仍仅由渲染线程访问。
  TSharedPtr<FCesiumSplatDispatchConfirmation, ESPMode::ThreadSafe> mpDispatchConfirmation;
  // 预期点数用于核对最终输出；版本号用于拒绝旧模拟的延迟回读。
  int32 mnExpectedSplatCount = 0;
  uint64 mnOutputVersion = 0;
  // 同一批次只保留一个待完成的异步回读请求。
  bool mbReadbackPending = false;
  // 游戏线程只能使旧批次失效或查询完成，不能触碰 RDG 临时资源。
  TAtomic<bool> mbValid{true};
  TAtomic<bool> mbCompleted{false};
  // 本次模拟的临时覆盖位图及其输出版本，仅在渲染线程使用。
  FRDGBufferRef mpCoverageBuffer = nullptr;
  uint64 mnCoverageOutputVersion = 0;
};
#pragma endregion
