#pragma once

#include "AssetInterface.h"
#include "BottomLevelAccelerationStructure.h"
#include "MeshAssetEditor.h"
#include "MeshFormatter.h"

class AssetMesh : public AssetInterface
{
public:
	AssetMesh(AssetManager* assetManager, const std::string& loadingPath, bool needThumbnailsGeneration, AssetId assetId, const std::function<void(AssetId)>& onAssetUpdateCallback,
		const Wolf::ResourceNonOwner<Wolf::BufferPoolInterface>& bufferPoolInterface, ExternalSceneLoader::MeshData& meshData, uint32_t defaultMaterialIdx, AssetId parentAssetId,
		const std::function<void(const std::string&)>& isolateMeshCallback, const std::function<void(glm::mat4&)>& removeIsolationAndGetViewMatrixCallback,
		const Wolf::ResourceNonOwner<RenderingPipelineInterface>& renderingPipeline, const Wolf::ResourceNonOwner<EditorGPUDataTransfersManager>& editorPushDataToGPU);
	AssetMesh(const AssetMesh&) = delete;
	~AssetMesh() override;

	void updateBeforeFrame(const Wolf::ResourceNonOwner<Wolf::MaterialsGPUManager>& materialsGPUManager, const Wolf::ResourceNonOwner<ThumbnailsGenerationPass>& thumbnailsGenerationPass) override;
	void forceReload(const Wolf::ResourceNonOwner<ThumbnailsGenerationPass>& thumbnailsGenerationPass);
	void requestThumbnailReload();

	void getEditors(std::vector<Wolf::ResourceNonOwner<ComponentInterface>>& outEditors) const override { outEditors.push_back(m_meshAssetEditor.createNonOwnerResource<ComponentInterface>()); }

	bool isLoaded() const override;

	struct LoadLODResult
	{
		enum class Result { ALREADY_IN_CONSTRUCTION, REQUESTED, FAILED };
		Result m_result;

		// In case of failure
		uint32_t m_requiredSpaceForIndexBuffer = 0;
		uint32_t m_requiredSpaceForVertexBuffer = 0;
	};
	LoadLODResult loadLOD(uint32_t lodIdx, uint32_t lodType);
	void unloadLOD(uint32_t lodIdx, uint32_t lodType);

	void loadMeshlet(uint32_t clusterIdx, uint32_t meshletIdx);
	void loadCluster(uint32_t clusterIdx);

	uint32_t getDefaultSimplifiedLODCount() const { return m_defaultSimplifiedMeshes.size(); }
	uint32_t getSloppySimplifiedLODCount() const { return m_sloppySimplifiedMeshes.size(); }
	struct LOD
	{
		Wolf::NullableResourceNonOwner<Wolf::Mesh> m_mesh;
		uint32_t m_indexCount;
	};
	LOD getLOD(uint32_t lod, uint32_t lodType, bool ignoreDelayForLODInConstruction = false);

	struct Meshlet
	{
		Wolf::ResourceUniqueOwner<Wolf::Mesh> m_mesh;
		Wolf::BoundingSphere m_boundingSphere;
		Wolf::BoundingSphere m_parentGroupBoundingSphere;

		uint32_t m_groupIdAsParent;
		uint32_t m_groupIdAsChild;

		int8_t m_coneAxis[3];
		int8_t m_coneCutoff;

		float m_lodError;
		float m_parentLodError;
	};
	struct MeshletGroup
	{
		Wolf::BoundingSphere m_boundingSphere;
		std::array<uint32_t, 4> m_childrenMeshletIndices;
		uint32_t m_hierarchyLevel;
		std::array<MeshFormatter::MeshletGroup::ParentMeshlet, 4> m_parentMeshlets;
	};
	struct Cluster
	{
		Wolf::DynamicResourceUniqueOwnerArray<Meshlet, 128> m_meshlets;
		Wolf::DynamicResourceUniqueOwnerArray<MeshletGroup, 128> m_meshletGroups;
	};
	const Wolf::DynamicResourceUniqueOwnerArray<Cluster, 128>& getClusters() const { return m_clusters; }

	bool isCentered() const { return m_isCentered; }
	bool isAnimated() const { return static_cast<bool>(m_animationData);}
	Wolf::ResourceNonOwner<AnimationData> getAnimationData() const { return m_animationData.createNonOwnerResource(); }
	std::vector<Wolf::ResourceUniqueOwner<Wolf::Physics::Shape>>& getPhysicsShapes() { return m_physicsShapes; }
	Wolf::NullableResourceNonOwner<Wolf::BottomLevelAccelerationStructure> getBLAS(uint32_t lod, uint32_t lodType);
	AssetId getDefaultMaterialAssetId() const { return m_materialAssetId; }
	Wolf::AABB getBoundingBox() const { return m_boundingBox; }
	Wolf::BoundingSphere getBoundingSphere() const { return m_boundingSphere; }

	[[nodiscard]] MeshFormatter* computeMeshFormatter();

private:
	AssetManager* m_assetManager = nullptr;
	Wolf::ResourceNonOwner<Wolf::BufferPoolInterface> m_bufferPoolInterface;
	Wolf::ResourceNonOwner<Wolf::GPUDataTransfersManagerInterface> m_pushDataToGPUManager;
	std::vector<Vertex3D> m_staticVertices;
	std::vector<SkeletonVertex> m_skeletonVertices;
	std::vector<uint32_t> m_indices;
	std::string m_positionsCacheFilename;
	std::string m_indicesCacheFilename;
	AssetId m_materialAssetId = NO_ASSET;

	void loadMeshFormatter(Wolf::ResourceUniqueOwner<MeshFormatter>& meshFormatter, MeshFormatter::ReadSpecificLODInfo readSpecificLODInfo = MeshFormatter::ReadSpecificLODInfo());
	void loadMesh();
	struct LoadedMeshData
	{
		std::vector<Vertex3D> m_staticVertices;
		std::vector<SkeletonVertex> m_skeletonVertices;
		std::vector<uint32_t> m_indices;

		Wolf::ResourceUniqueOwner<AnimationData> m_animationData;
	};
	void loadModelFromData(LoadedMeshData& outLoadedMeshData);

	void computeThumbnailGenerationViewMatrix(const Wolf::AABB& aabb);
	void generateThumbnail(const Wolf::ResourceNonOwner<ThumbnailsGenerationPass>& thumbnailsGenerationPass);
	void requestThumbnailReload(const glm::mat4& viewMatrix);
	void ensureBLASIsLoaded(uint32_t lod, uint32_t lodType);
	void buildBLAS(uint32_t lod, uint32_t lodType, const std::string& filename);
	void registerCluster(const MeshFormatter::Cluster& inputCluster, Wolf::ResourceUniqueOwner<Cluster>& outputCluster, Wolf::NullableResourceNonOwner<MeshFormatter> meshFormatter);

	VkBufferUsageFlags computeMeshAdditionalFlags();

	Wolf::ResourceUniqueOwner<MeshAssetEditor> m_meshAssetEditor;

	bool m_meshLoadingRequested = false;
	bool m_thumbnailGenerationRequested = false;

	Wolf::AABB m_boundingBox;
	Wolf::BoundingSphere m_boundingSphere;
	bool m_isCentered = false;

	struct InternalLOD
	{
		Wolf::ResourceUniqueOwner<Wolf::Mesh> m_mesh;
		uint32_t m_indexCount;
	};
	InternalLOD m_mesh;
	Wolf::DynamicResourceUniqueOwnerArray<InternalLOD, 16> m_defaultSimplifiedMeshes;
	Wolf::DynamicResourceUniqueOwnerArray<InternalLOD, 16> m_sloppySimplifiedMeshes;

	Wolf::DynamicResourceUniqueOwnerArray<Cluster, 128> m_clusters;

	struct LODInConstruction
	{
		uint32_t m_lod;
		uint32_t m_lodType;
		uint32_t m_buildFrameIdx;
	};
	std::vector<LODInConstruction> m_lodsInConstruction;

	Wolf::ResourceUniqueOwner<AnimationData> m_animationData;

	std::vector<Wolf::ResourceUniqueOwner<Wolf::Physics::Shape>> m_physicsShapes;

	std::vector<std::vector<Wolf::ResourceUniqueOwner<Wolf::BottomLevelAccelerationStructure>>> m_bottomLevelAccelerationStructures;
	struct BlasId
	{
		uint32_t m_lodType;
		uint32_t m_lod;
	};
	BlasId m_loadedBLAS;
	std::vector<std::pair<BlasId, uint32_t /* frame index */>> m_BLASesToDestroy;

	Wolf::ResourceUniqueOwner<Wolf::Mesh> m_meshToKeepInMemory;

	glm::mat4 m_thumbnailGenerationViewMatrix;
};