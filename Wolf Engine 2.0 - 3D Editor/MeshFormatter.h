#pragma once

#include <vector>

#include <AABB.h>
#include <BoundingSphere.h>
#include <MaterialsGPUManager.h>

#include "DAEImporter.h"
#include "InstanceMeshRenderer.h"
#include "TextureSetLoader.h"
#include "Vertex3D.h"

class AssetManager;

class MeshFormatter
{
public:
    static constexpr uint32_t MESHLET_MAX_VERTICES = 128;
    static constexpr uint32_t MESHLET_MAX_PRIMITIVES = 256;

    struct ReadSpecificLODInfo
    {
        uint32_t m_lod = -1;
        uint32_t m_lodType = -1;
    };
    MeshFormatter(const std::string& filename, AssetManager* assetManager, bool readLODData, ReadSpecificLODInfo readSpecificLOD, bool readClusterData);

    static std::string computeCacheFolder(const std::string& filename);
    static bool doesValidCacheExist(const std::string& filename);
    bool isMeshLoaded() const { return m_meshLoaded; }

    struct DataInput
    {
        std::string m_fileName;

        std::vector<Vertex3D> m_staticVertices;
        std::vector<SkeletonVertex> m_skeletonVertices;
        std::vector<uint32_t> m_indices;

        uint32_t m_generateDefaultLODCount = 1;
        uint32_t m_generateSloppyLODCount = 1;

        bool m_recomputeNormals = false;

        Wolf::ResourceUniqueOwner<AnimationData> m_animationData;
    };
    void computeData(const DataInput& input);

    uint32_t getIndexCount() const { return m_indexCount; }
    const std::vector<Vertex3D>& getStaticVertices() { return m_staticVertices; }
    const std::vector<SkeletonVertex>& getSkeletonVertices() { return m_skeletonVertices; }
    const std::vector<uint32_t>& getIndices() { return m_indices; }

    bool isMeshCentered() const { return m_isMeshCentered; }
    const Wolf::AABB& getAABB() const { return m_aabb; }
    const Wolf::BoundingSphere& getBoundingSphere() const { return m_boundingSphere; }

    struct LODInfo
    {
        float m_error;
        uint32_t m_indexCount;

        std::vector<Vertex3D> m_staticVertices;
        std::vector<SkeletonVertex> m_skeletonVertices;
        std::vector<uint32_t> m_indices;

        LODInfo(float error, uint32_t indexCount, const std::vector<Vertex3D>& staticVertices, const std::vector<uint32_t>& indices)
            : m_error(error), m_indexCount(indexCount), m_staticVertices(staticVertices), m_indices(indices) {}
        LODInfo(float error, uint32_t indexCount, const std::vector<SkeletonVertex>& skeletonVertices, const std::vector<uint32_t>& indices)
            : m_error(error), m_indexCount(indexCount), m_skeletonVertices(skeletonVertices), m_indices(indices) {}
    };
    const std::vector<LODInfo>& getDefaultLODInfo() { return m_defaultSimplifiedLODs; }
    const std::vector<LODInfo>& getSloppyLODInfo() { return m_sloppySimplifiedLODs; }

    struct Meshlet
    {
        std::vector<Vertex3D> m_staticVertices;
        std::vector<uint8_t> m_indices;

        Wolf::AABB m_aabb;
        Wolf::BoundingSphere m_boundingSphere;
        uint32_t m_groupIdAsParent = -1;
        uint32_t m_groupIdAsChild = -1;
        Wolf::BoundingSphere m_parentGroupBoundingSphere;

        int8_t m_coneAxis[3];
        int8_t m_coneCutoff;

        float m_lodError = 0.0f;
        float m_parentLodError = 1e30f;
    };
    struct MeshletGroup
    {
        Wolf::BoundingSphere m_boundingSphere;
        std::array<uint32_t, 4> m_childrenMeshletIndices;
        uint32_t m_hierarchyLevel;

        struct ParentMeshlet
        {
            uint32_t m_clusterIdx = -1;
            uint32_t m_meshletIdx = -1;
        };
        std::array<ParentMeshlet, 4> m_parentMeshlets{};
    };

    static void readMeshletData(std::vector<Vertex3D>& outStaticVertices, std::vector<uint8_t>& outIndices, uint32_t clusterIdx, uint32_t meshletIdx, const std::string& cacheFolder);

    struct Cluster
    {
        std::vector<Meshlet> m_meshlets;
        std::vector<MeshletGroup> m_meshletGroups;

        Wolf::BoundingSphere m_boundingSphere;

    private:
        std::vector<uint32_t> m_globalMeshletIndices;
        std::vector<uint32_t> m_globalMeshletGroupIndices;

        friend class MeshFormatter;
    };
    const std::vector<Cluster>& getClusters() const { return m_clusters; }

    static void readCluster(Cluster& outCluster, uint32_t clusterIdx, const std::string& cacheFolder, bool readMeshData);

    const std::vector<Wolf::MaterialsGPUManager::TextureSetInfo>& getTextureSetsInfo() const { return m_textureSetsInfo; }
    const Wolf::ResourceUniqueOwner<AnimationData>& getAnimationData() const { return m_animationData; }

private:
    AssetManager* m_assetManager = nullptr;

    void readLODs(bool readLODData, ReadSpecificLODInfo readSpecificLOD, uint32_t defaultLODCount, const std::vector<uint32_t>& indexCountPerDefaultLOD,
        const std::vector<uint32_t>& indexCountPerSloppyLOD);
    void buildMeshletHierarchy();
    void computeMeshlets(const std::vector<Vertex3D>& vertices, const std::vector<uint32_t>& indices, std::vector<uint32_t>& outMeshletIndices, float currentLodError);
    void buildClusters(int32_t lastHierarchyLevel);
    void readClusters(uint32_t clusterCount, bool readClusterData, bool readMeshData);
    void populateClusterData(Cluster& cluster, bool includeWorstLevelMeshlets);
    static void writeMeshlet(std::ofstream& file, const Meshlet& meshlet);
    static void readMeshlet(std::ifstream& file, Meshlet& outMeshlet);
    static void writeMeshletGroup(std::ofstream& file, const MeshletGroup& meshletGroup);
    static void readMeshletGroup(std::ifstream& file, MeshletGroup& outMeshletGroup);

    template <typename T>
    void optimizeMeshData(std::vector<T>& outputVertices, std::vector<uint32_t>& outputIndices, const std::vector<T>& inputVertices, const std::vector<uint32_t>& inputIndices);

    template <typename T>
    void computeMeshInfo(std::vector<T>& vertices, const std::string& filename);

    template <typename T>
    void createLODs(std::vector<T>& vertices, uint32_t generateDefaultLODCount, uint32_t generateSloppyLODCount);

    static void writeBoneToCache(const AnimationData::Bone& bone, std::ofstream& file);
    static void readBoneFromCache(AnimationData::Bone& bone, std::ifstream& file);

    std::string m_cacheFolder;
    bool m_meshLoaded = false;

    std::vector<Vertex3D> m_staticVertices;
    std::vector<SkeletonVertex> m_skeletonVertices;
    uint32_t m_indexCount;
    std::vector<uint32_t> m_indices;

    // Meshlets
    std::vector<Meshlet> m_meshlets;
    std::vector<MeshletGroup> m_meshletGroups;
    std::vector<Cluster> m_clusters;

    struct MeshletGroupInternal
    {
        std::vector<uint32_t> m_meshletIndices;
    };
    void groupMeshletsWithMetis(std::vector<MeshletGroupInternal>& outGroups, const std::vector<uint32_t>& candidateMeshletIndices, uint32_t targetGroupSize, float tolerance = 1.05f) const;
    void computeMeshletGroups(std::vector<MeshletGroupInternal>& outMeshletGroups, std::unordered_map<glm::vec3, uint32_t>& outGroupCountsByVertexPosition, const std::vector<uint32_t>& meshlets, uint32_t targetGroupSize);
    Wolf::BoundingSphere computeMeshletsForGroup(const MeshletGroupInternal& group, const std::unordered_map<glm::vec3, uint32_t>& groupCountsByVertexPosition, std::vector<uint32_t>& outMeshletIndices, bool isRootGroup);
    static uint32_t computeMeshletCount(const std::vector<Vertex3D>& vertices, const std::vector<uint32_t>& indices);

    bool m_isMeshCentered;
    Wolf::AABB m_aabb;
    Wolf::BoundingSphere m_boundingSphere;

    std::vector<LODInfo> m_defaultSimplifiedLODs;
    std::vector<LODInfo> m_sloppySimplifiedLODs;

    std::vector<Wolf::MaterialsGPUManager::TextureSetInfo> m_textureSetsInfo;
    Wolf::ResourceUniqueOwner<AnimationData> m_animationData;
};
