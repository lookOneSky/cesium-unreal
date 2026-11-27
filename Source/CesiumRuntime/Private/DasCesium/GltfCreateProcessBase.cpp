// Copyright DAS Team. All Rights Reserved.

#pragma region das
#include "DasCesium/GltfCreateProcessBase.h"
#include "LoadGltfResult.h"
#include "CreateGltfOptions.h"
#include "CesiumGltf/AccessorView.h"
#include "CesiumGltf/Model.h"
#include "Cesium3DTilesSelection/Tile.h"
#include "CesiumGltfComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#pragma endregion

#pragma region das
GltfCreateProcessBase::GltfCreateProcessBase()
{
}
#pragma endregion

#pragma region das
GltfCreateProcessBase::~GltfCreateProcessBase()
{
}
#pragma endregion
#pragma region das
void GltfCreateProcessBase::CopyPrimitiveVertices(const FStaticMeshLODResources& LODResources, TArray<FStaticMeshBuildVertex>& aVertices, bool bCopyTangents) const
{
	const FStaticMeshVertexBuffers& VertexBuffers = LODResources.VertexBuffers;
	const uint32 nNumVertices = VertexBuffers.PositionVertexBuffer.GetNumVertices();
	aVertices.SetNum(nNumVertices);
	for (uint32 nVertex = 0; nVertex < nNumVertices; ++nVertex)
	{
		FStaticMeshBuildVertex& Vertex = aVertices[nVertex];
		if (!bCopyTangents)
		{
			Vertex = FStaticMeshBuildVertex{};
		}
		Vertex.Position = VertexBuffers.PositionVertexBuffer.VertexPosition(nVertex);
		Vertex.Color = LODResources.bHasColorVertexData ? VertexBuffers.ColorVertexBuffer.VertexColor(nVertex) : FColor::White;
		if (bCopyTangents)
		{
			Vertex.TangentX = VertexBuffers.StaticMeshVertexBuffer.VertexTangentX(nVertex);
			Vertex.TangentY = VertexBuffers.StaticMeshVertexBuffer.VertexTangentY(nVertex);
			Vertex.TangentZ = FVector3f(VertexBuffers.StaticMeshVertexBuffer.VertexTangentZ(nVertex));
			for (uint32 nUV = 0; nUV < FMath::Min<uint32>(VertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords(), MAX_STATIC_TEXCOORDS); ++nUV)
			{
				Vertex.UVs[nUV] = VertexBuffers.StaticMeshVertexBuffer.GetVertexUV(nVertex, nUV);
			}
		}
	}
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::ApplyPrimitiveVertices(FStaticMeshLODResources& LODResources, const TArray<FStaticMeshBuildVertex>& aVertices, uint32 nNumUVs, bool bCPUAccess) const
{
	FStaticMeshVertexBuffers& VertexBuffers = LODResources.VertexBuffers;
	VertexBuffers.PositionVertexBuffer.Init(aVertices, bCPUAccess);
	if (LODResources.bHasColorVertexData)
	{
		VertexBuffers.ColorVertexBuffer.Init(aVertices, bCPUAccess);
	}
	VertexBuffers.StaticMeshVertexBuffer.Init(aVertices.Num(), nNumUVs, bCPUAccess);
	for (uint32 nVertex = 0; nVertex < uint32(aVertices.Num()); ++nVertex)
	{
		const FStaticMeshBuildVertex& Vertex = aVertices[nVertex];
		VertexBuffers.StaticMeshVertexBuffer.SetVertexTangents(nVertex, Vertex.TangentX, Vertex.TangentY, Vertex.TangentZ);
		for (uint32 nUV = 0; nUV < nNumUVs; ++nUV)
		{
			VertexBuffers.StaticMeshVertexBuffer.SetVertexUV(nVertex, nUV, Vertex.UVs[nUV], false);
		}
	}
}
#pragma endregion
#pragma region das
void GltfCreateProcessBase::LoadModelOffGameThread(
	LoadGltfResult::LoadedModelResult& result,
	const glm::dmat4x4& transform,
	const CreateGltfOptions::CreateModelOptions& options)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::loadNode(
	std::vector<LoadGltfResult::LoadedNodeResult>& loadNodeResults,
	const glm::dmat4x4& transform,
	const glm::dmat4x4& nodeTransformForinstance,
	const CreateGltfOptions::CreateNodeOptions& options)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
bool GltfCreateProcessBase::customPrimitiveVertexOffGameThread(
	TArray<FStaticMeshBuildVertex>& StaticMeshBuildVertices,
	std::unordered_map<int32_t, uint32_t>& gltfToUnrealTexCoordMap,
	TArray<uint32>& indices,
	LoadGltfResult::LoadedPrimitiveResult& primitiveResult,
	const CreateGltfOptions::CreatePrimitiveOptions& options,
	bool duplicateVertices)
{
	// 默认不自定义，返回false
	return false;
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::UpdatePrimitiveVertexOffGameThread(
	LoadGltfResult::LoadedPrimitiveResult& primitiveResult,
	std::optional<int>& nNumUVNew,
	const glm::dmat4x4& transform,
	const CreateGltfOptions::CreatePrimitiveOptions& options,
	TArray<FStaticMeshBuildVertex>& StaticMeshBuildVertices,
	TArray<uint32>& indices,
	CesiumGltf::AccessorView<FVector3f> normalAccessor,
	bool duplicateVertices)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::LoadExPrimitiveFromRenderData(
	LoadGltfResult::LoadedPrimitiveResult& primitiveResult,
	const glm::dmat4x4& transform,
	const CreateGltfOptions::CreatePrimitiveOptions& options,
	TArray<FStaticMeshBuildVertex>& StaticMeshBuildVertices,
	TArray<uint32>& indices,
	CesiumGltf::AccessorView<FVector3f> normalAccessor,
	bool duplicateVertices)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
UCesiumGltfComponent* GltfCreateProcessBase::CreateGltfOnGameThread()
{
	// 默认返回nullptr，由派生类重写
	return nullptr;
}
#pragma endregion

#pragma region das
USceneComponent* GltfCreateProcessBase::CreateRenderOnGameThread(
	const CesiumGltf::Model& model,
	UCesiumGltfComponent* pGltf,
	LoadGltfResult::LoadedPrimitiveResult& loadResult,
	const glm::dmat4x4& cesiumToUnrealTransform,
	const Cesium3DTilesSelection::Tile& tile,
	ACesium3DTileset* pTilesetActor,
	const FName& meshName)
{
	// 默认返回nullptr，由派生类重写
	return nullptr;
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::AttachToRenderOnGameThread(
	LoadGltfResult::LoadedPrimitiveResult& result,
	USceneComponent* pComponent,
	const Cesium3DTilesSelection::Tile& tile,
	UStaticMesh* pStaticMesh,
	const glm::dmat4x4& cesiumToUnrealTransform)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
bool GltfCreateProcessBase::IsOnQuickFinish()
{
	// 默认不启用快速完成模式
	return false;
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::SetMaterialParameter(
	UMaterialInstanceDynamic* pMaterial,
	UCesiumMaterialUserData* pCesiumData,
	LoadGltfResult::LoadedPrimitiveResult& loadResult,
	const glm::dmat4x4& cesiumToUnrealTransform)
{
	// 默认实现为空，由派生类重写
}
#pragma endregion

#pragma region das
UMaterialInterface* GltfCreateProcessBase::SetBaseMaterial(
	UMaterialInterface* pBaseMaterial,
	int32_t meshMode)
{
	// 默认直接返回传入的材质
	return pBaseMaterial;
}
#pragma endregion

#pragma region das
void GltfCreateProcessBase::SetBoundingVolume(const std::optional<Cesium3DTilesSelection::BoundingVolume>& boundingVolume)
{
	mBoundingVolume = boundingVolume;
}
#pragma endregion

#pragma region das
const std::optional<Cesium3DTilesSelection::BoundingVolume>& GltfCreateProcessBase::GetBoundingVolume() const
{
	return mBoundingVolume;
}
#pragma endregion
