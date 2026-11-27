#pragma once

#pragma region das
#include "CesiumCommon.h"

#if WITH_EDITOR && !ENGINE_VERSION_5_5_OR_HIGHER
#include "Materials/MaterialExpression.h"

// UE 5.3 material inputs use GetInputsView; newer engines provide this iterator.
struct FExpressionInputIterator
{
  explicit FExpressionInputIterator(UMaterialExpression* pExpression)
      : Input(nullptr), Index(0), mInputs(pExpression->GetInputsView())
  {
    UpdateInput();
  }

  explicit operator bool() const { return Index < mInputs.Num(); }

  FExpressionInputIterator& operator++()
  {
    ++Index;
    UpdateInput();
    return *this;
  }

private:
  void UpdateInput()
  {
    Input = Index < mInputs.Num() ? mInputs[Index] : nullptr;
  }

public:
  FExpressionInput* Input; // Current material input.
  int32 Index; // Index used to restore user connections.

private:
  TArrayView<FExpressionInput*> mInputs; // View owned by the material expression.
};
#endif
#pragma endregion
