#include "MeshFormatter.h"

#include <filesystem>
#include <fstream>
#include <limits>
#include <meshoptimizer.h>
#include <metis.h>
#include <ranges>
#include <unordered_map>
#include <unordered_set>

#include <ConfigurationHelper.h>
#include <ProfilerCommon.h>

#include "AssetManager.h"
#include "CacheHelper.h"
#include "CodeFileHashes.h"
#include "EditorConfiguration.h"
#include "MathsUtilsEditor.h"
#include "MeshletStreamingTelemetry.h"

template <typename T>
void MeshFormatter::optimizeMeshData(std::vector<T>& outputVertices, std::vector<uint32_t>& outputIndices, const std::vector<T>& inputVertices, const std::vector<uint32_t>& inputIndices)
{
	Wolf::Debug::sendInfo("Optimizing mesh...");
	Wolf::Debug::sendInfo("Input contains " + std::to_string(inputIndices.size()) + " indices and " + std::to_string(inputVertices.size()) + " vertices");

	outputIndices = inputIndices;

	std::vector<unsigned int> remap(inputVertices.size()); // temporary remap table
	size_t meshOptVertexCount = meshopt_generateVertexRemap(&remap[0], outputIndices.data(), outputIndices.size(),
		inputVertices.data(), inputVertices.size(), sizeof(T));
	std::vector<uint32_t> newIndices(outputIndices.size());
	meshopt_remapIndexBuffer(newIndices.data(), outputIndices.data(), outputIndices.size(), &remap[0]);
	std::vector<T> newVertices(meshOptVertexCount);
	meshopt_remapVertexBuffer(newVertices.data(), inputVertices.data(), inputVertices.size(), sizeof(T), &remap[0]);

	outputVertices = std::move(newVertices);
	outputIndices = std::move(newIndices);

	meshopt_optimizeVertexCache(outputIndices.data(), outputIndices.data(), outputIndices.size(), outputVertices.size());

	Wolf::Debug::sendInfo("Output contains " + std::to_string(outputIndices.size()) + " indices and " + std::to_string(outputVertices.size()) + " vertices");
}

template <typename T>
void MeshFormatter::computeMeshInfo(std::vector<T>& vertices, const std::string& filename)
{
	Wolf::Timer timer("Compute info");
	Wolf::Debug::sendInfo("Compute info...");

	glm::vec3 minPos(1'000'000.f);
	glm::vec3 maxPos(-1'000'000.f);

	for (T vertex : vertices)
	{
		if (vertex.pos.x < minPos.x)
			minPos.x = vertex.pos.x;
		if (vertex.pos.y < minPos.y)
			minPos.y = vertex.pos.y;
		if (vertex.pos.z < minPos.z)
			minPos.z = vertex.pos.z;

		if (vertex.pos.x > maxPos.x)
			maxPos.x = vertex.pos.x;
		if (vertex.pos.y > maxPos.y)
			maxPos.y = vertex.pos.y;
		if (vertex.pos.z > maxPos.z)
			maxPos.z = vertex.pos.z;
	}

	glm::vec3 center = (maxPos + minPos) * 0.5f;
	if (glm::length(center) > glm::length(maxPos) * 0.1f)
	{
		if (Wolf::ConfigurationHelper::readInfoFromFile(g_editorConfiguration->computeFullPathFromLocalPath(filename + ".config"), "forceCenter") == "true")
		{
			Wolf::Debug::sendInfo("Mesh is forced to be centered");

			for (T& vertex : vertices)
			{
				vertex.pos -= center;
			}

			maxPos -= center;
			minPos -= center;

			m_isMeshCentered = true;
		}
		else
		{
			Wolf::Debug::sendWarning("Model " + filename + " is not centered");
			m_isMeshCentered = false;
		}
	}
	else
	{
		m_isMeshCentered = true;
	}

	m_aabb = Wolf::AABB(minPos, maxPos);
	m_boundingSphere = Wolf::BoundingSphere(m_aabb);
}

template <typename T>
void MeshFormatter::createLODs(std::vector<T>& vertices, uint32_t generateDefaultLODCount, uint32_t generateSloppyLODCount)
{
	Wolf::Timer timer("Create LODs");
    Wolf::Debug::sendInfo("Creating LODs...");

    auto processLOD = [&](uint32_t maxCount, bool isSloppy, auto& outStorage)
    {
        size_t targetIndexCount = m_indices.size();

        for (uint32_t i = 0; i < maxCount; ++i)
        {
	        constexpr float targetError = 1.0f;
	        if (targetIndexCount <= 16) break;
            targetIndexCount *= 0.5f;

            std::vector<uint32_t> lodIndices(m_indices.size());
            float lodError = 0.0f;

            size_t resultCount = 0;
        	static_assert(offsetof(T, pos) == 0);
            if (isSloppy)
            {
            	for (uint32_t idx : m_indices)
            	{
            		if (idx >= vertices.size())
            		{
            			Wolf::Debug::sendCriticalError("");
            		}
            	}

                resultCount = meshopt_simplifySloppy(lodIndices.data(), m_indices.data(), m_indices.size(),
                    reinterpret_cast<const float*>(vertices.data()), vertices.size(), sizeof(T), targetIndexCount, targetError, &lodError);
            }
        	else
        	{
                resultCount = meshopt_simplify(lodIndices.data(), m_indices.data(), m_indices.size(),
                    reinterpret_cast<const float*>(vertices.data()), vertices.size(), sizeof(T), targetIndexCount, targetError, 0, &lodError);
            }

            lodIndices.resize(resultCount);

            if (lodIndices.empty() || (!isSloppy && lodIndices.size() > targetIndexCount * 1.5f)) break;
            if (isSloppy && lodIndices.size() <= 16) break;

            std::vector<T> lodVertices;
            std::vector<uint32_t> newIndices;
            std::vector<int32_t> indexMap(vertices.size(), -1);

            lodVertices.reserve(lodIndices.size());
            newIndices.reserve(lodIndices.size());

            for (uint32_t oldIdx : lodIndices)
            {
                if (indexMap[oldIdx] == -1)
                {
                    indexMap[oldIdx] = static_cast<int32_t>(lodVertices.size());
                    lodVertices.push_back(vertices[oldIdx]);
                }
                newIndices.push_back(static_cast<uint32_t>(indexMap[oldIdx]));
            }

            outStorage.emplace_back(lodError, static_cast<uint32_t>(newIndices.size()), std::move(lodVertices), std::move(newIndices));
        }
    };

    processLOD(generateDefaultLODCount, false, m_defaultSimplifiedLODs);
    processLOD(generateSloppyLODCount, true, m_sloppySimplifiedLODs);
}

MeshFormatter::MeshFormatter(const std::string& filename, AssetManager* assetManager, bool readLODData, ReadSpecificLODInfo readSpecificLOD, bool readClusterData) : m_assetManager(assetManager)
{
	m_cacheFolder = computeCacheFolder(filename);
	std::string meshInfoFilepath = m_cacheFolder + "meshInfo.bin";

	if (std::filesystem::exists(meshInfoFilepath))
	{
		std::ifstream meshInfoInputFile(meshInfoFilepath, std::ios::in | std::ios::binary);

		uint64_t hash;
		meshInfoInputFile.read(reinterpret_cast<char*>(&hash), sizeof(hash));
		if (hash != Wolf::HASH_MESH_FORMATTER_CPP)	
		{
			Wolf::Debug::sendInfo("Cache found but hash is incorrect");
			return;
		}

		meshInfoInputFile.read(reinterpret_cast<char*>(&m_isMeshCentered), sizeof(m_isMeshCentered));
		meshInfoInputFile.read(reinterpret_cast<char*>(&m_aabb), sizeof(m_aabb));
		meshInfoInputFile.read(reinterpret_cast<char*>(&m_boundingSphere), sizeof(m_boundingSphere));

		meshInfoInputFile.read(reinterpret_cast<char*>(&m_indexCount), sizeof(uint32_t));

		uint32_t defaultLODCount;
		meshInfoInputFile.read(reinterpret_cast<char*>(&defaultLODCount), sizeof(uint32_t));

		std::vector<uint32_t> indexCountPerDefaultLOD;
		CacheHelper::readVector(meshInfoInputFile, indexCountPerDefaultLOD);

		uint32_t sloppyLODCount;
		meshInfoInputFile.read(reinterpret_cast<char*>(&sloppyLODCount), sizeof(uint32_t));

		std::vector<uint32_t> indexCountPerSloppyLOD;
		CacheHelper::readVector(meshInfoInputFile, indexCountPerSloppyLOD);

		uint32_t clusterCount;
		meshInfoInputFile.read(reinterpret_cast<char*>(&clusterCount), sizeof(uint32_t));

		meshInfoInputFile.close();

		if (!Wolf::g_configuration->getUseMeshlets())
		{
			readLODs(readLODData, readSpecificLOD, defaultLODCount, indexCountPerDefaultLOD, indexCountPerSloppyLOD);
		}
		else
		{
			readClusters(clusterCount, readClusterData, readLODData);
		}

		size_t textureSetCount = 0;
		meshInfoInputFile.read(reinterpret_cast<char*>(&textureSetCount), sizeof(textureSetCount));
		std::vector<TextureSetLoader::TextureSetFileInfoGGX> textureSetsFileInfo(textureSetCount);

		for (TextureSetLoader::TextureSetFileInfoGGX& textureSetInfo : textureSetsFileInfo)
		{
			auto& [name, albedo, normal, roughness, metalness, ao, anisoStrength] = textureSetInfo;
			CacheHelper::readString(meshInfoInputFile, name);
			CacheHelper::readString(meshInfoInputFile, albedo);
			CacheHelper::readString(meshInfoInputFile, normal);
			CacheHelper::readString(meshInfoInputFile, roughness);
			CacheHelper::readString(meshInfoInputFile, metalness);
			CacheHelper::readString(meshInfoInputFile, ao);
			CacheHelper::readString(meshInfoInputFile, anisoStrength);
		}

		bool hasAnimationData = false;
		meshInfoInputFile.read(reinterpret_cast<char*>(&hasAnimationData), sizeof(hasAnimationData));

		if (hasAnimationData)
		{
			m_animationData.reset(new AnimationData());

			meshInfoInputFile.read(reinterpret_cast<char*>(&m_animationData->m_boneCount), sizeof(uint32_t));

			uint32_t rootCount = 0;
			meshInfoInputFile.read(reinterpret_cast<char*>(&rootCount), sizeof(uint32_t));

			m_animationData->m_rootBones.resize(rootCount);
			for (uint32_t i = 0; i < rootCount; ++i)
			{
				readBoneFromCache(m_animationData->m_rootBones[i], meshInfoInputFile);
			}
		}

		m_meshLoaded = true;
	}
}

bool MeshFormatter::doesValidCacheExist(const std::string& filename)
{
	std::string cacheFilename = computeCacheFolder(filename);
	if (std::filesystem::exists(cacheFilename))
	{
		std::ifstream input(cacheFilename, std::ios::in | std::ios::binary);

		uint64_t hash;
		input.read(reinterpret_cast<char*>(&hash), sizeof(hash));
		if (hash != Wolf::HASH_MESH_FORMATTER_CPP)
		{
			return false;
		}
		return true;
	}
	return false;
}

void MeshFormatter::computeData(const DataInput& input)
{
	if (!input.m_staticVertices.empty())
	{
		optimizeMeshData(m_staticVertices, m_indices, input.m_staticVertices, input.m_indices);
		if (input.m_recomputeNormals)
		{
			computeNormals(m_staticVertices, m_indices);
		}
		computeMeshInfo(m_staticVertices, input.m_fileName);
		createLODs(m_staticVertices, input.m_generateDefaultLODCount, input.m_generateSloppyLODCount);
	}
	else if (!input.m_skeletonVertices.empty())
	{
		optimizeMeshData(m_skeletonVertices, m_indices, input.m_skeletonVertices, input.m_indices);
		computeMeshInfo(m_skeletonVertices, input.m_fileName);
		createLODs(m_skeletonVertices, input.m_generateDefaultLODCount, input.m_generateSloppyLODCount);
	}
	else
	{
		Wolf::Debug::sendCriticalError("No vertex provided");
	}

	m_indexCount = m_indices.size();

	if (input.m_animationData)
	{
		m_animationData.reset(new AnimationData());
		*m_animationData = *input.m_animationData;
	}

	if (!std::filesystem::is_directory(m_cacheFolder) || !std::filesystem::exists(m_cacheFolder))
	{
		std::filesystem::create_directory(m_cacheFolder);
	}

	std::string meshInfoFilepath = m_cacheFolder + "meshInfo.bin";
	std::ofstream outMeshInfoFile(meshInfoFilepath, std::ios::binary);
	if (!outMeshInfoFile.is_open())
	{
		Wolf::Debug::sendCriticalError("Can't open cache file for writing");
	}

	uint64_t hash = Wolf::HASH_MESH_FORMATTER_CPP;
	outMeshInfoFile.write(reinterpret_cast<char*>(&hash), sizeof(hash));

	outMeshInfoFile.write(reinterpret_cast<const char*>(&m_isMeshCentered), sizeof(m_isMeshCentered));
	outMeshInfoFile.write(reinterpret_cast<const char*>(&m_aabb), sizeof(m_aabb));
	outMeshInfoFile.write(reinterpret_cast<const char*>(&m_boundingSphere), sizeof(m_boundingSphere));

	outMeshInfoFile.write(reinterpret_cast<const char*>(&m_indexCount), sizeof(uint32_t));

	uint32_t defaultLODCount = m_defaultSimplifiedLODs.size();
	outMeshInfoFile.write(reinterpret_cast<const char*>(&defaultLODCount), sizeof(uint32_t));

	std::vector<uint32_t> indexCountPerDefaultLOD(defaultLODCount);
	for (uint32_t i = 0; i < defaultLODCount; ++i)
	{
		indexCountPerDefaultLOD[i] = m_defaultSimplifiedLODs[i].m_indexCount;
	}
	CacheHelper::writeVector(outMeshInfoFile, indexCountPerDefaultLOD);

	uint32_t sloppyLODCount = m_sloppySimplifiedLODs.size();
	outMeshInfoFile.write(reinterpret_cast<const char*>(&sloppyLODCount), sizeof(uint32_t));

	std::vector<uint32_t> indexCountPerSloppyLOD(sloppyLODCount);
	for (uint32_t i = 0; i < sloppyLODCount; ++i)
	{
		indexCountPerSloppyLOD[i] = m_sloppySimplifiedLODs[i].m_indexCount;
	}
	CacheHelper::writeVector(outMeshInfoFile, indexCountPerSloppyLOD);

	auto writeBuffers = [this](std::ofstream& outFile, const std::vector<Vertex3D>& staticVertices, const std::vector<SkeletonVertex>& skeletonVertices, const std::vector<uint32_t>& indices)
	{
		{
			size_t vertexCount = staticVertices.size();
			outFile.write(reinterpret_cast<const char*>(&vertexCount), sizeof(vertexCount));

			size_t maxCompressedSize = meshopt_encodeVertexBufferBound(staticVertices.size(), sizeof(Vertex3D));
			std::vector<unsigned char> compressedVertices(maxCompressedSize);

			size_t compressedVerticesSize = meshopt_encodeVertexBuffer(compressedVertices.data(), compressedVertices.size(), staticVertices.data(), staticVertices.size(),
				sizeof(Vertex3D));
			compressedVertices.resize(compressedVerticesSize);
			CacheHelper::writeVector(outFile, compressedVertices);
		}

		{
			size_t vertexCount = skeletonVertices.size();
			outFile.write(reinterpret_cast<const char*>(&vertexCount), sizeof(vertexCount));

			size_t maxCompressedSize = meshopt_encodeVertexBufferBound(skeletonVertices.size(), sizeof(SkeletonVertex));
			std::vector<unsigned char> compressedVertices(maxCompressedSize);

			size_t compressedVerticesSize = meshopt_encodeVertexBuffer(compressedVertices.data(), compressedVertices.size(), skeletonVertices.data(), skeletonVertices.size(),
				sizeof(SkeletonVertex));
			compressedVertices.resize(compressedVerticesSize);
			CacheHelper::writeVector(outFile, compressedVertices);
		}

		{
			size_t indexCount = indices.size();
			outFile.write(reinterpret_cast<const char*>(&indexCount), sizeof(indexCount));

			size_t maxCompressedSize = meshopt_encodeIndexBufferBound(indices.size(), std::max(staticVertices.size(), skeletonVertices.size()));
			std::vector<unsigned char> compressedIndices(maxCompressedSize);

			size_t compressedIndicesSize = meshopt_encodeIndexBuffer(compressedIndices.data(), compressedIndices.size(), indices.data(), indices.size());
			compressedIndices.resize(compressedIndicesSize);
			CacheHelper::writeVector(outFile, compressedIndices);
		}
	};

	std::string bestLODFilepath = m_cacheFolder + "lod0.bin";
	std::ofstream bestLODCacheFile(bestLODFilepath, std::ios::binary);
	if (!bestLODCacheFile.is_open())
	{
		Wolf::Debug::sendCriticalError("Can't open cache file for writing");
	}

	writeBuffers(bestLODCacheFile, m_staticVertices, m_skeletonVertices, m_indices);

	bestLODCacheFile.close();

	auto writeLODStorage = [&](const std::vector<LODInfo>& lods, const std::string& prefix)
	{
		for (uint32_t lodIndex = 0; lodIndex < lods.size(); ++lodIndex)
		{
			const LODInfo& lod = lods[lodIndex];

			std::string lodFilepath = m_cacheFolder + prefix + "_lod" + std::to_string(lodIndex) + ".bin";
			std::ofstream lodCacheFile(lodFilepath, std::ios::binary);
			if (!lodCacheFile.is_open())
			{
				Wolf::Debug::sendCriticalError("Can't open cache file for writing");
			}

			lodCacheFile.write(reinterpret_cast<const char*>(&lod.m_error), sizeof(lod.m_error));
			writeBuffers(lodCacheFile, lod.m_staticVertices, lod.m_skeletonVertices, lod.m_indices);

			lodCacheFile.close();
		}
	};

	writeLODStorage(m_defaultSimplifiedLODs, "default");
	writeLODStorage(m_sloppySimplifiedLODs, "sloppy");

	// Meshlets
	if (input.m_skeletonVertices.empty())
	{
		buildMeshletHierarchy();
	}

	std::filesystem::path clustersFolder = std::filesystem::path(m_cacheFolder) / "clusters";
	std::filesystem::create_directories(clustersFolder);

	uint32_t clusterCount = static_cast<uint32_t>(m_clusters.size());
	for (uint32_t clusterIdx = 0; clusterIdx < clusterCount; ++clusterIdx)
	{
		const Cluster& cluster = m_clusters[clusterIdx];
		std::filesystem::path clusterFolder = clustersFolder / ("cluster" + std::to_string(clusterIdx));
		std::filesystem::create_directories(clusterFolder);
		std::filesystem::path clusterFilepath = clusterFolder / "cluster.bin";
		std::ofstream clusterCacheFile(clusterFilepath, std::ios::binary);
		if (!clusterCacheFile.is_open())
		{
			Wolf::Debug::sendCriticalError("Can't open cluster cache file for writing");
		}

		uint32_t meshletCount = static_cast<uint32_t>(cluster.m_meshlets.size());
		clusterCacheFile.write(reinterpret_cast<const char*>(&meshletCount), sizeof(meshletCount));
		clusterCacheFile.write(reinterpret_cast<const char*>(&cluster.m_boundingSphere), sizeof(Wolf::BoundingSphere));
		for (uint32_t meshletIdx = 0; meshletIdx < meshletCount; ++meshletIdx)
		{
			writeMeshlet(clusterCacheFile, cluster.m_meshlets[meshletIdx]);

			std::filesystem::path meshletFilepath = clusterFolder / ("meshlet" + std::to_string(meshletIdx) + ".bin");
			std::ofstream meshletCacheFile(meshletFilepath, std::ios::binary);
			if (!meshletCacheFile.is_open())
			{
				Wolf::Debug::sendCriticalError("Can't open meshlet cache file for writing");
			}
			CacheHelper::writeVector(meshletCacheFile, cluster.m_meshlets[meshletIdx].m_staticVertices);
			CacheHelper::writeVector(meshletCacheFile, cluster.m_meshlets[meshletIdx].m_indices);
			meshletCacheFile.close();
			if (!meshletCacheFile)
			{
				Wolf::Debug::sendCriticalError("Failed to write meshlet cache file");
			}
		}

		uint32_t meshletGroupCount = static_cast<uint32_t>(cluster.m_meshletGroups.size());
		clusterCacheFile.write(reinterpret_cast<const char*>(&meshletGroupCount), sizeof(meshletGroupCount));
		for (const MeshletGroup& meshletGroup : cluster.m_meshletGroups)
		{
			writeMeshletGroup(clusterCacheFile, meshletGroup);
		}
		clusterCacheFile.close();
		if (!clusterCacheFile)
		{
			Wolf::Debug::sendCriticalError("Failed to write cluster cache file");
		}
	}

	outMeshInfoFile.write(reinterpret_cast<const char*>(&clusterCount), sizeof(uint32_t));

	outMeshInfoFile.close();

	m_meshlets.clear();
	m_meshletGroups.clear();

	// Animation data
	{
		std::string animationCacheFilepath = m_cacheFolder + "animationData.bin";
		std::ofstream animationCacheFile(animationCacheFilepath, std::ios::binary);
		if (!animationCacheFile.is_open())
		{
			Wolf::Debug::sendCriticalError("Can't open cache file for writing");
		}

		bool hasAnimationData = static_cast<bool>(m_animationData);
		animationCacheFile.write(reinterpret_cast<const char*>(&hasAnimationData), sizeof(hasAnimationData));

		if (hasAnimationData)
		{
			animationCacheFile.write(reinterpret_cast<const char*>(&m_animationData->m_boneCount), sizeof(m_animationData->m_boneCount));
			uint32_t rootBoneCount = static_cast<uint32_t>(m_animationData->m_rootBones.size());
			animationCacheFile.write(reinterpret_cast<const char*>(&rootBoneCount), sizeof(rootBoneCount));

			for (const AnimationData::Bone& root : m_animationData->m_rootBones)
			{
				writeBoneToCache(root, animationCacheFile);
			}
		}

		animationCacheFile.close();
	}
}

std::string MeshFormatter::computeCacheFolder(const std::string& filename)
{
	std::string escapedFilename = filename;
	for (size_t i = 0; i < escapedFilename.length(); ++i)
	{
		if (escapedFilename[i] == '/' || escapedFilename[i] == '\\')
		{
			escapedFilename[i] = '_';
		}
	}
	return  g_editorConfiguration->getCacheFolderPath() + "/" + escapedFilename + "/";
}

void MeshFormatter::readCluster(Cluster& outCluster, uint32_t clusterIdx, const std::string& cacheFolder, bool readMeshData)
{
	std::filesystem::path clustersFolder = std::filesystem::path(cacheFolder) / "clusters";
	std::filesystem::path clusterFolder = clustersFolder / ("cluster" + std::to_string(clusterIdx));
	std::filesystem::path clusterFilepath = clusterFolder / "cluster.bin";
	std::ifstream clusterCacheFile(clusterFilepath, std::ios::in | std::ios::binary);
	if (!clusterCacheFile.is_open())
	{
		Wolf::Debug::sendCriticalError("Can't open cluster cache file for reading");
	}

	uint32_t meshletCount = 0;
	clusterCacheFile.read(reinterpret_cast<char*>(&meshletCount), sizeof(meshletCount));
	clusterCacheFile.read(reinterpret_cast<char*>(&outCluster.m_boundingSphere), sizeof(Wolf::BoundingSphere));
	outCluster.m_meshlets.resize(meshletCount);
	for (uint32_t meshletIdx = 0; meshletIdx < meshletCount; ++meshletIdx)
	{
		readMeshlet(clusterCacheFile, outCluster.m_meshlets[meshletIdx]);

		if (readMeshData || clusterIdx == 0)
		{
			std::filesystem::path meshletFilepath = clusterFolder / ("meshlet" + std::to_string(meshletIdx) + ".bin");
			std::ifstream meshletCacheFile(meshletFilepath, std::ios::in | std::ios::binary);
			if (!meshletCacheFile.is_open())
			{
				Wolf::Debug::sendCriticalError("Can't open meshlet cache file for reading");
			}
			CacheHelper::readVector(meshletCacheFile, outCluster.m_meshlets[meshletIdx].m_staticVertices);
			CacheHelper::readVector(meshletCacheFile, outCluster.m_meshlets[meshletIdx].m_indices);
			if (!meshletCacheFile)
			{
				Wolf::Debug::sendCriticalError("Failed to read meshlet cache file");
			}
		}
	}

	uint32_t meshletGroupCount = 0;
	clusterCacheFile.read(reinterpret_cast<char*>(&meshletGroupCount), sizeof(meshletGroupCount));
	outCluster.m_meshletGroups.resize(meshletGroupCount);
	for (MeshletGroup& meshletGroup : outCluster.m_meshletGroups)
	{
		readMeshletGroup(clusterCacheFile, meshletGroup);
	}

	if (!clusterCacheFile)
	{
		Wolf::Debug::sendCriticalError("Failed to read cluster cache");
	}
}

void MeshFormatter::readLODs(bool readLODData, ReadSpecificLODInfo readSpecificLOD, uint32_t defaultLODCount, const std::vector<uint32_t>& indexCountPerDefaultLOD, const std::vector<uint32_t>& indexCountPerSloppyLOD)
{
	auto decompressAndReadBuffers = [&](std::ifstream& inputFile, std::vector<Vertex3D>& staticVertices, std::vector<SkeletonVertex>& skeletonVertices, std::vector<uint32_t>& indices)
		{
		    {
		    	size_t vertexCount = 0;
		    	inputFile.read(reinterpret_cast<char*>(&vertexCount), sizeof(vertexCount));

		        std::vector<unsigned char> compressedVertices;
		        CacheHelper::readVector(inputFile, compressedVertices);

		        staticVertices.resize(vertexCount);
		        int result = meshopt_decodeVertexBuffer(
		            staticVertices.data(),
		            vertexCount,
		            sizeof(Vertex3D),
		            compressedVertices.data(),
		            compressedVertices.size()
		        );

		        if (result != 0)
		        {
		            Wolf::Debug::sendCriticalError("Failed to decompress vertex buffer");
		        }
		    }

		    {
		    	size_t vertexCount = 0;
		    	inputFile.read(reinterpret_cast<char*>(&vertexCount), sizeof(vertexCount));

		        std::vector<unsigned char> compressedVertices;
		        CacheHelper::readVector(inputFile, compressedVertices);

		        skeletonVertices.resize(vertexCount);
		        int result = meshopt_decodeVertexBuffer(
		            skeletonVertices.data(),
		            vertexCount,
		            sizeof(SkeletonVertex),
		            compressedVertices.data(),
		            compressedVertices.size()
		        );

		        if (result != 0)
		        {
		        	Wolf::Debug::sendCriticalError("Failed to decompress vertex buffer");
		        }
		    }

		    {
		    	size_t indexCount = 0;
		    	inputFile.read(reinterpret_cast<char*>(&indexCount), sizeof(indexCount));

		        std::vector<unsigned char> compressedIndices;
		        CacheHelper::readVector(inputFile, compressedIndices);

		        indices.resize(indexCount);
		        int result = meshopt_decodeIndexBuffer(
		            indices.data(),
		            indexCount,
		            sizeof(uint32_t),
		            compressedIndices.data(),
		            compressedIndices.size()
		        );

		        if (result != 0)
		        {
		        	Wolf::Debug::sendCriticalError("Failed to decompress index buffer");
		        }
		    }
		};

	if (readLODData || defaultLODCount == 0 || readSpecificLOD.m_lod == 0)
	{
		std::string bestLODCacheFilepath = m_cacheFolder + "lod0.bin";
		std::ifstream bestLODCacheFile(bestLODCacheFilepath, std::ios::in | std::ios::binary);

		if (!bestLODCacheFile.good())
		{
			Wolf::Debug::sendCriticalError("Failed to open lod cache");
		}

		decompressAndReadBuffers(bestLODCacheFile, m_staticVertices, m_skeletonVertices, m_indices);

		bestLODCacheFile.close();

		if (m_indexCount != m_indices.size())
		{
			Wolf::Debug::sendCriticalError("Index count mismatch");
		}
	}

	bool worstLODToUseIsLastDefault = false;
	auto readLODStorage = [&](std::vector<LODInfo>& lods, uint32_t lodType, const std::string& prefix)
	{
		uint32_t count = 0;
		if (lodType == 0)
			count = indexCountPerDefaultLOD.size();
		else if (lodType == 1)
			count = indexCountPerSloppyLOD.size();
		else
			Wolf::Debug::sendCriticalError("Unsupported LOD type");

		for (size_t i = 0; i < count; ++i)
		{
			uint32_t indexCount = 0;
			if (lodType == 0)
				indexCount = indexCountPerDefaultLOD[i];
			else if (lodType == 1)
				indexCount = indexCountPerSloppyLOD[i];
			else
				Wolf::Debug::sendCriticalError("Unsupported LOD type");

			bool readThisLOD = readLODData;
			if (readSpecificLOD.m_lod - 1 == i && readSpecificLOD.m_lodType == lodType)
				readThisLOD = true;
			if (readSpecificLOD.m_lod == -1 && i == count - 1)
			{
				if (lodType == 0 && indexCount < 1024)
				{
					worstLODToUseIsLastDefault = true;
					readThisLOD = true;
				}
				else if (lodType == 1 && !worstLODToUseIsLastDefault)
				{
					readThisLOD = true;
				}
			}

			lods.emplace_back(-1, indexCount, std::vector<Vertex3D>{}, std::vector<uint32_t>{});

			if (readThisLOD)
			{
				std::string lodCacheFilepath = m_cacheFolder + prefix + "_lod" + std::to_string(i) + ".bin";
				std::ifstream lodCacheFile(lodCacheFilepath, std::ios::in | std::ios::binary);

				if (!lodCacheFile.good())
				{
					Wolf::Debug::sendCriticalError("Failed to open lod cache");
				}

				float error;
				lodCacheFile.read(reinterpret_cast<char*>(&error), sizeof(error));
				decompressAndReadBuffers(lodCacheFile, lods.back().m_staticVertices, lods.back().m_skeletonVertices, lods.back().m_indices);

				lodCacheFile.close();
			}
		}
	};

	readLODStorage(m_defaultSimplifiedLODs, 0, "default");
	readLODStorage(m_sloppySimplifiedLODs, 1, "sloppy");
}

void MeshFormatter::buildMeshletHierarchy()
{
	int32_t hierarchyLevel = 0;

	{
		Wolf::Debug::sendInfo("Building meshlet hierarchy");
		Wolf::Timer buildMeshletHierarchyTimer("Building meshlet hierarchy");

	    m_meshlets.clear();
		m_meshletGroups.clear();

	    std::vector<uint32_t> currentLevelMeshletIndices;
	    computeMeshlets(m_staticVertices, m_indices, currentLevelMeshletIndices, 0.0f);

	    Wolf::Debug::sendInfo("Computed " + std::to_string(currentLevelMeshletIndices.size()) + " base meshlets");

		if (currentLevelMeshletIndices.empty())
		{
			Wolf::Debug::sendCriticalError("No meshlet created");
		}
		else if (currentLevelMeshletIndices.size() == 1)
		{
			MeshletGroup& meshletGroup = m_meshletGroups.emplace_back();
			meshletGroup.m_boundingSphere = m_boundingSphere;
			meshletGroup.m_childrenMeshletIndices.fill(-1);
			meshletGroup.m_childrenMeshletIndices[0] = 0;

			m_meshlets[0].m_groupIdAsChild = 0;
		}

	    while (currentLevelMeshletIndices.size() > 1)
	    {
		    constexpr uint32_t TARGET_GROUP_SIZE = 4;

		    Wolf::Debug::sendInfo("Merging to new level (" + std::to_string(currentLevelMeshletIndices.size()) + " meshlets remaining, hierarchy level is " + std::to_string(hierarchyLevel) + ")");

	        std::vector<MeshletGroupInternal> meshletGroups;
	        bool isRootPass = (currentLevelMeshletIndices.size() <= TARGET_GROUP_SIZE);

	    	std::unordered_map<glm::vec3, uint32_t> groupCountsByVertexPosition;
	        if (isRootPass)
	        {
	            MeshletGroupInternal rootGroup;
	            rootGroup.m_meshletIndices = currentLevelMeshletIndices;
	            meshletGroups.push_back(rootGroup);
	        }
	        else
	        {
	            computeMeshletGroups(meshletGroups, groupCountsByVertexPosition, currentLevelMeshletIndices, TARGET_GROUP_SIZE);
	        }

    		Wolf::Debug::sendInfo("Computed " + std::to_string(meshletGroups.size()) + " groups");

		    {
		    	Wolf::Timer timer("Compute meshlets for groups (" + std::to_string(meshletGroups.size()) + " groups)");

				std::vector<uint32_t> nextLevelMeshletIndices;
		        for (const MeshletGroupInternal& group : meshletGroups)
		        {
		            uint32_t previousSize = static_cast<uint32_t>(m_meshlets.size());

		            std::vector<uint32_t> createdMeshletIndices;
		            Wolf::BoundingSphere groupSphere = computeMeshletsForGroup(group, groupCountsByVertexPosition, createdMeshletIndices, isRootPass);

        			MeshletGroup& meshletGroup = m_meshletGroups.emplace_back();
        			meshletGroup.m_boundingSphere = groupSphere;
        			meshletGroup.m_childrenMeshletIndices.fill(-1);
        			meshletGroup.m_hierarchyLevel = hierarchyLevel;

        			if (group.m_meshletIndices.size() > meshletGroup.m_childrenMeshletIndices.size())
        			{
        				Wolf::Debug::sendCriticalError("Too much children meshlets");
        			}
        			for (size_t j = 0; j < group.m_meshletIndices.size(); ++j)
        			{
        				meshletGroup.m_childrenMeshletIndices[j] = group.m_meshletIndices[j];
        			}

        			for (uint32_t childMeshletIdx : group.m_meshletIndices)
        			{
        				Meshlet& childMeshlet = m_meshlets[childMeshletIdx];
						childMeshlet.m_groupIdAsChild = static_cast<uint32_t>(m_meshletGroups.size()) - 1;
        			}
        			for (uint32_t createdMeshletIdx : createdMeshletIndices)
        			{
        				Meshlet& parentMeshlet = m_meshlets[createdMeshletIdx];
						parentMeshlet.m_groupIdAsParent = static_cast<uint32_t>(m_meshletGroups.size()) - 1;
        			}

		            uint32_t currentSize = static_cast<uint32_t>(m_meshlets.size());

		            for (uint32_t idx = previousSize; idx < currentSize; ++idx)
		            {
		                nextLevelMeshletIndices.push_back(idx);
		            }
		        }

		        if (isRootPass)
		        {
		            break;
		        }

    			if (nextLevelMeshletIndices.size() == currentLevelMeshletIndices.size())
    			{
    				// TODO: ideally we should re-do simplification for this level as root pass (to also simplify edges)
    				Wolf::Debug::sendInfo("Computed can't reduce more");
    				break;
    			}

		        currentLevelMeshletIndices = std::move(nextLevelMeshletIndices);
		        Wolf::Debug::sendInfo("Computed " + std::to_string(currentLevelMeshletIndices.size()) + " meshlets");
		    }

    		hierarchyLevel++;
	    }

		Wolf::Debug::sendInfo("Meshlet hierarchy complete. Total nodes: " + std::to_string(m_meshlets.size()));
	}

	buildClusters(hierarchyLevel);
}

void MeshFormatter::computeMeshlets(const std::vector<Vertex3D>& vertices, const std::vector<uint32_t>& indices, std::vector<uint32_t>& outMeshletIndices, float currentLodError)
{
	size_t maxVertices = 64;
	size_t maxTriangles = 124;
	float coneWeight = 0.0f;

	uint32_t maxMeshlets = meshopt_buildMeshletsBound(indices.size(), maxVertices, maxTriangles);
	std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
	std::vector<uint32_t> meshletVertices(maxMeshlets * maxVertices);
	std::vector<unsigned char> meshletTriangles(maxMeshlets * maxTriangles * 3);

	size_t meshletCount = meshopt_buildMeshlets(
		meshlets.data(),
		meshletVertices.data(),
		meshletTriangles.data(),
		indices.data(),
		indices.size(),
		&vertices[0].pos[0],
		vertices.size(),
		sizeof(Vertex3D),
		maxVertices,
		maxTriangles,
		coneWeight
	);

	m_meshlets.reserve(m_meshlets.size() + meshletCount);
	for (uint32_t meshletIndex = 0; meshletIndex < meshletCount; ++meshletIndex)
	{
	    Meshlet& meshlet = m_meshlets.emplace_back();

		outMeshletIndices.push_back(m_meshlets.size() - 1);
	    const meshopt_Meshlet& meshoptMeshlet = meshlets[meshletIndex];

	    meshlet.m_staticVertices.resize(meshoptMeshlet.vertex_count);

	    glm::vec3 minBounds(std::numeric_limits<float>::max());
	    glm::vec3 maxBounds(-std::numeric_limits<float>::max());

	    for (uint32_t i = 0; i < meshoptMeshlet.vertex_count; ++i)
	    {
	        uint32_t globalVertexIndex = meshletVertices[meshoptMeshlet.vertex_offset + i];
	        const Vertex3D& vertex = vertices[globalVertexIndex];

	        meshlet.m_staticVertices[i] = vertex;

	        glm::vec3 pos(vertex.pos[0], vertex.pos[1], vertex.pos[2]);
	        minBounds = glm::min(minBounds, pos);
	        maxBounds = glm::max(maxBounds, pos);
	    }
	    meshlet.m_aabb = Wolf::AABB(minBounds, maxBounds);

	    meshopt_Bounds bounds = meshopt_computeMeshletBounds(
	        &meshletVertices[meshoptMeshlet.vertex_offset],
	        &meshletTriangles[meshoptMeshlet.triangle_offset],
	        meshoptMeshlet.triangle_count,
	        &vertices[0].pos[0],
	        vertices.size(),
	        sizeof(Vertex3D)
	    );

	    meshlet.m_boundingSphere = Wolf::BoundingSphere(glm::vec3(bounds.center[0], bounds.center[1], bounds.center[2]), bounds.radius);
		if (bounds.radius <= 0.0f || std::isnan(bounds.radius))
		{
			Wolf::Debug::sendWarning("Bounding sphere radius is incorrect");
		}

		meshlet.m_coneAxis[0] = bounds.cone_axis_s8[0];
		meshlet.m_coneAxis[1] = bounds.cone_axis_s8[1];
		meshlet.m_coneAxis[2] = bounds.cone_axis_s8[2];
		meshlet.m_coneCutoff = bounds.cone_cutoff_s8;

	    uint32_t indexCount = meshoptMeshlet.triangle_count * 3;
	    meshlet.m_indices.resize(indexCount);
	    const unsigned char* triangleIndices = &meshletTriangles[meshoptMeshlet.triangle_offset];
	    for (uint32_t i = 0; i < indexCount; ++i)
	    {
	        meshlet.m_indices[i] = static_cast<uint8_t>(triangleIndices[i]);
	    }

		meshlet.m_lodError = currentLodError;
		meshlet.m_parentLodError = 1e30f;
	}
}

void MeshFormatter::buildClusters(int32_t hierarchyLevel)
{
	Wolf::Timer buildClustersTimer("Building clusters");

	m_clusters.clear();

	std::vector<bool> visitedGroups(m_meshletGroups.size(), false);

	bool hasWorstLevelMeshlets = false;
	for (const Meshlet& meshlet : m_meshlets)
	{
		if (meshlet.m_groupIdAsParent != -1 && meshlet.m_groupIdAsChild == -1)
		{
			hasWorstLevelMeshlets = true;
			break;
		}
	}
	if (hasWorstLevelMeshlets)
	{
		m_clusters.emplace_back();
	}

	std::vector<uint32_t> currentLevelGroups;
	auto findGroupForHierarchyLevel = [this](uint32_t hierarchyLevel, std::vector<uint32_t>& outGroups)
	{
		outGroups.clear();
		for (uint32_t i = 0; i < m_meshletGroups.size(); ++i)
		{
			if (m_meshletGroups[i].m_hierarchyLevel == hierarchyLevel)
			{
				outGroups.emplace_back(i);
			}
		}
	};
	findGroupForHierarchyLevel(hierarchyLevel, currentLevelGroups);

	static constexpr uint32_t GROUP_COUNT_PER_CLUSTER = 256;

	auto findNearestGroup = [this, &currentLevelGroups, &visitedGroups](const glm::vec3& centroid)
	{
		uint32_t nearestGroupIdx = -1;
		float nearestGroupAverageDistance = 10'000'000.0f;
		for (uint32_t groupIdx : currentLevelGroups)
		{
			if (visitedGroups[groupIdx]) continue;

			float distance = glm::distance(centroid, m_meshletGroups[groupIdx].m_boundingSphere.getCenter());
			if (distance < nearestGroupAverageDistance)
			{
				nearestGroupIdx = groupIdx;
				nearestGroupAverageDistance = distance;
			}
		}

		return nearestGroupIdx;
	};

	while (hierarchyLevel >= 0)
	{
		for (uint32_t groupIdx : currentLevelGroups)
		{
			if (visitedGroups[groupIdx]) continue;
			visitedGroups[groupIdx] = true;

			Cluster& cluster = m_clusters.emplace_back();
			cluster.m_globalMeshletGroupIndices.emplace_back(groupIdx);

			glm::vec3 centroid = m_meshletGroups[groupIdx].m_boundingSphere.getCenter();

			while (cluster.m_globalMeshletGroupIndices.size() < GROUP_COUNT_PER_CLUSTER)
			{
				uint32_t nearestGroupIdx = findNearestGroup(centroid);
				if (nearestGroupIdx == -1)
					break;

				cluster.m_globalMeshletGroupIndices.emplace_back(nearestGroupIdx);
				visitedGroups[nearestGroupIdx] = true;

				// Incremental centroid update: C_new = (C_old * (n - 1) + p_new) / n
				const float count = static_cast<float>(cluster.m_globalMeshletGroupIndices.size());
				const glm::vec3& newCenter = m_meshletGroups[nearestGroupIdx].m_boundingSphere.getCenter();
				centroid = (centroid * (count - 1.0f) + newCenter) / count;
			}
		}

		hierarchyLevel--;
		if (hierarchyLevel >= 0)
		{
			findGroupForHierarchyLevel(hierarchyLevel, currentLevelGroups);
		}
	}

	std::vector<uint32_t> packedGroupIds(m_meshletGroups.size(), -1);
	for (uint32_t clusterIdx = 0; clusterIdx < m_clusters.size(); ++clusterIdx)
	{
		const Cluster& cluster = m_clusters[clusterIdx];
		if (clusterIdx > std::numeric_limits<uint16_t>::max())
		{
			Wolf::Debug::sendCriticalError("Cluster index exceeds the packed meshlet group ID range");
		}
		for (uint32_t localGroupIdx = 0; localGroupIdx < cluster.m_globalMeshletGroupIndices.size(); ++localGroupIdx)
		{
			if (localGroupIdx > std::numeric_limits<uint16_t>::max())
			{
				Wolf::Debug::sendCriticalError("Local meshlet group index exceeds the packed meshlet group ID range");
			}
			if (clusterIdx == std::numeric_limits<uint16_t>::max() && localGroupIdx == std::numeric_limits<uint16_t>::max())
			{
				Wolf::Debug::sendCriticalError("Packed meshlet group ID collides with the invalid ID");
			}
			uint32_t groupIdx = cluster.m_globalMeshletGroupIndices[localGroupIdx];
			if (groupIdx >= packedGroupIds.size() || packedGroupIds[groupIdx] != -1)
			{
				Wolf::Debug::sendCriticalError("Meshlet group is missing or assigned to multiple clusters");
			}
			packedGroupIds[groupIdx] = (clusterIdx << 16) | localGroupIdx;
		}
	}

	for (uint32_t clusterIdx = 0; clusterIdx < m_clusters.size(); ++clusterIdx)
	{
		Cluster& cluster = m_clusters[clusterIdx];
		populateClusterData(cluster, hasWorstLevelMeshlets && clusterIdx == 0);
	}

	std::vector<MeshletGroup::ParentMeshlet> parentMeshletIndices(m_meshlets.size());
	for (uint32_t clusterIdx = 0; clusterIdx < m_clusters.size(); ++clusterIdx)
	{
		const Cluster& cluster = m_clusters[clusterIdx];
		for (uint32_t localMeshletIdx = 0; localMeshletIdx < cluster.m_globalMeshletIndices.size(); ++localMeshletIdx)
		{
			const uint32_t globalMeshletIdx = cluster.m_globalMeshletIndices[localMeshletIdx];
			if (globalMeshletIdx >= parentMeshletIndices.size() || parentMeshletIndices[globalMeshletIdx].m_clusterIdx != -1)
			{
				Wolf::Debug::sendCriticalError("Meshlet is missing or assigned to multiple clusters");
			}
			parentMeshletIndices[globalMeshletIdx] = { .m_clusterIdx = clusterIdx, .m_meshletIdx = localMeshletIdx };
		}
	}

	std::vector<std::array<MeshletGroup::ParentMeshlet, 4>> parentMeshletIndicesByGroup(m_meshletGroups.size());
	std::vector<uint32_t> parentMeshletCountByGroup(m_meshletGroups.size(), 0);
	for (uint32_t globalMeshletIdx = 0; globalMeshletIdx < m_meshlets.size(); ++globalMeshletIdx)
	{
		const uint32_t globalGroupIdx = m_meshlets[globalMeshletIdx].m_groupIdAsParent;
		if (globalGroupIdx == -1)
		{
			continue;
		}
		if (globalGroupIdx >= parentMeshletIndicesByGroup.size())
		{
			Wolf::Debug::sendCriticalError("Meshlet parent references an invalid meshlet group");
		}
		uint32_t& parentCount = parentMeshletCountByGroup[globalGroupIdx];
		if (parentCount >= parentMeshletIndicesByGroup[globalGroupIdx].size())
		{
			Wolf::Debug::sendCriticalError("Meshlet group has too many parent meshlets");
		}
		if (parentMeshletIndices[globalMeshletIdx].m_clusterIdx == -1)
		{
			Wolf::Debug::sendCriticalError("Meshlet group parent is not present in any cluster");
		}
		parentMeshletIndicesByGroup[globalGroupIdx][parentCount++] = parentMeshletIndices[globalMeshletIdx];
	}

	for (Cluster& cluster : m_clusters)
	{
		for (uint32_t localGroupIdx = 0; localGroupIdx < cluster.m_globalMeshletGroupIndices.size(); ++localGroupIdx)
		{
			const uint32_t globalGroupIdx = cluster.m_globalMeshletGroupIndices[localGroupIdx];
			cluster.m_meshletGroups[localGroupIdx].m_parentMeshlets = parentMeshletIndicesByGroup[globalGroupIdx];
		}
	}

	for (uint32_t clusterIdx = 0; clusterIdx < m_clusters.size(); ++clusterIdx)
	{
		Cluster& cluster = m_clusters[clusterIdx];
		for (Meshlet& meshlet : cluster.m_meshlets)
		{
			auto packGroupId = [&packedGroupIds](uint32_t groupIdx)
			{
				if (groupIdx == -1)
					return groupIdx;
				if (groupIdx >= packedGroupIds.size() || packedGroupIds[groupIdx] == -1)
				{
					Wolf::Debug::sendCriticalError("Meshlet references a group that is not assigned to a cluster");
				}
				return packedGroupIds[groupIdx];
			};
			meshlet.m_groupIdAsParent = packGroupId(meshlet.m_groupIdAsParent);
			meshlet.m_groupIdAsChild = packGroupId(meshlet.m_groupIdAsChild);
		}
	}

	for (Cluster& cluster : m_clusters)
	{
		Wolf::BoundingSphere clusterBoundingSphere(glm::vec3(0.0f), 0.0f);
		for (MeshletGroup& group : cluster.m_meshletGroups)
		{
			clusterBoundingSphere = mergeBoundingSpheres(clusterBoundingSphere, group.m_boundingSphere);
		}
		cluster.m_boundingSphere = clusterBoundingSphere;
	}
}

void MeshFormatter::readClusters(uint32_t clusterCount, bool readClusterData, bool readMeshData)
{
	m_clusters.clear();

	m_clusters.resize(clusterCount);
	for (uint32_t clusterIdx = 0; clusterIdx < m_clusters.size(); ++clusterIdx)
	{
		if (readClusterData || clusterIdx == 0)
		{
			Cluster& cluster = m_clusters[clusterIdx];
			readCluster(cluster, clusterIdx, m_cacheFolder, readMeshData);
		}
	}
}

void MeshFormatter::populateClusterData(Cluster& cluster, bool includeWorstLevelMeshlets)
{
	cluster.m_meshlets.clear();
	cluster.m_meshletGroups.clear();
	cluster.m_globalMeshletIndices.clear();

	std::vector<bool> includedMeshlets(m_meshlets.size(), false);
	if (includeWorstLevelMeshlets)
	{
		for (uint32_t meshletIdx = 0; meshletIdx < m_meshlets.size(); ++meshletIdx)
		{
			const Meshlet& meshlet = m_meshlets[meshletIdx];
			if (meshlet.m_groupIdAsParent != -1 && meshlet.m_groupIdAsChild == -1)
			{
				includedMeshlets[meshletIdx] = true;
				cluster.m_meshlets.emplace_back(meshlet);
				cluster.m_globalMeshletIndices.emplace_back(meshletIdx);
			}
		}
	}

	for (uint32_t meshletGroupIdx : cluster.m_globalMeshletGroupIndices)
	{
		if (meshletGroupIdx >= m_meshletGroups.size())
		{
			Wolf::Debug::sendCriticalError("Cluster references an invalid meshlet group");
		}

		const MeshletGroup& sourceGroup = m_meshletGroups[meshletGroupIdx];
		cluster.m_meshletGroups.emplace_back(sourceGroup);

		auto includeMeshlets = [this, &cluster, &includedMeshlets](const auto& meshletIndices)
		{
			for (uint32_t meshletIdx : meshletIndices)
			{
				if (meshletIdx == -1)
					continue;
				if (meshletIdx >= m_meshlets.size())
				{
					Wolf::Debug::sendCriticalError("Meshlet group references an invalid meshlet");
				}
				if (!includedMeshlets[meshletIdx])
				{
					includedMeshlets[meshletIdx] = true;
					cluster.m_meshlets.emplace_back(m_meshlets[meshletIdx]);
					cluster.m_globalMeshletIndices.emplace_back(meshletIdx);
				}
			}
		};
		includeMeshlets(sourceGroup.m_childrenMeshletIndices);
	}

	if (cluster.m_globalMeshletIndices.size() != cluster.m_meshlets.size())
	{
		Wolf::Debug::sendCriticalError("Cluster meshlet indices and data count mismatch");
	}

	std::vector<uint32_t> localMeshletIndices(m_meshlets.size(), -1);
	for (uint32_t localMeshletIdx = 0; localMeshletIdx < cluster.m_globalMeshletIndices.size(); ++localMeshletIdx)
	{
		uint32_t meshletIdx = cluster.m_globalMeshletIndices[localMeshletIdx];
		if (meshletIdx >= localMeshletIndices.size() || localMeshletIndices[meshletIdx] != -1)
		{
			Wolf::Debug::sendCriticalError("Cluster contains an invalid or duplicate meshlet index");
		}
		localMeshletIndices[meshletIdx] = localMeshletIdx;
	}

	for (MeshletGroup& meshletGroup : cluster.m_meshletGroups)
	{
		for (uint32_t& meshletIdx : meshletGroup.m_childrenMeshletIndices)
		{
			if (meshletIdx == -1)
				continue;
			if (meshletIdx >= localMeshletIndices.size() || localMeshletIndices[meshletIdx] == -1)
			{
				Wolf::Debug::sendCriticalError("Cluster meshlet group child is not present in its cluster");
			}
			meshletIdx = localMeshletIndices[meshletIdx];
		}
	}
}

void MeshFormatter::readMeshletData(std::vector<Vertex3D>& outStaticVertices, std::vector<uint8_t>& outIndices, uint32_t clusterIdx, uint32_t meshletIdx, const std::string& cacheFolder)
{
	std::filesystem::path clusterFolder = std::filesystem::path(cacheFolder) / "clusters" / ("cluster" + std::to_string(clusterIdx));

	std::filesystem::path meshletFilepath = clusterFolder / ("meshlet" + std::to_string(meshletIdx) + ".bin");
	std::ifstream meshletCacheFile(meshletFilepath, std::ios::in | std::ios::binary);
	if (!meshletCacheFile.is_open())
	{
		Wolf::Debug::sendCriticalError("Can't open meshlet cache file for reading");
	}
	CacheHelper::readVector(meshletCacheFile, outStaticVertices);
	CacheHelper::readVector(meshletCacheFile, outIndices);

	const uint64_t meshletBytes = outStaticVertices.size() * sizeof(Vertex3D) + outIndices.size() * sizeof(uint8_t);
	g_meshletStreamingTelemetry->recordStreamedMeshlet(meshletBytes);
}

void MeshFormatter::writeMeshlet(std::ofstream& file, const Meshlet& meshlet)
{
	file.write(reinterpret_cast<const char*>(&meshlet.m_aabb), sizeof(Wolf::AABB));
	file.write(reinterpret_cast<const char*>(&meshlet.m_boundingSphere), sizeof(Wolf::BoundingSphere));
	file.write(reinterpret_cast<const char*>(&meshlet.m_groupIdAsChild), sizeof(uint32_t));
	file.write(reinterpret_cast<const char*>(&meshlet.m_groupIdAsParent), sizeof(uint32_t));
	file.write(reinterpret_cast<const char*>(&meshlet.m_parentGroupBoundingSphere), sizeof(Wolf::BoundingSphere));
	file.write(reinterpret_cast<const char*>(&meshlet.m_coneAxis), sizeof(uint8_t) * 3);
	file.write(reinterpret_cast<const char*>(&meshlet.m_coneCutoff), sizeof(uint8_t));

	file.write(reinterpret_cast<const char*>(&meshlet.m_lodError), sizeof(float));
	file.write(reinterpret_cast<const char*>(&meshlet.m_parentLodError), sizeof(float));
}

void MeshFormatter::readMeshlet(std::ifstream& file, Meshlet& outMeshlet)
{
	file.read(reinterpret_cast<char*>(&outMeshlet.m_aabb), sizeof(Wolf::AABB));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_boundingSphere), sizeof(Wolf::BoundingSphere));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_groupIdAsChild), sizeof(uint32_t));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_groupIdAsParent), sizeof(uint32_t));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_parentGroupBoundingSphere), sizeof(Wolf::BoundingSphere));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_coneAxis), sizeof(uint8_t) * 3);
	file.read(reinterpret_cast<char*>(&outMeshlet.m_coneCutoff), sizeof(uint8_t));

	file.read(reinterpret_cast<char*>(&outMeshlet.m_lodError), sizeof(float));
	file.read(reinterpret_cast<char*>(&outMeshlet.m_parentLodError), sizeof(float));
}

void MeshFormatter::writeMeshletGroup(std::ofstream& file, const MeshletGroup& meshletGroup)
{
	file.write(reinterpret_cast<const char*>(&meshletGroup.m_boundingSphere), sizeof(Wolf::BoundingSphere));
	file.write(reinterpret_cast<const char*>(meshletGroup.m_childrenMeshletIndices.data()), sizeof(uint32_t) * meshletGroup.m_childrenMeshletIndices.size());
	file.write(reinterpret_cast<const char*>(&meshletGroup.m_hierarchyLevel), sizeof(uint32_t));
	file.write(reinterpret_cast<const char*>(meshletGroup.m_parentMeshlets.data()), sizeof(MeshletGroup::ParentMeshlet) * meshletGroup.m_parentMeshlets.size());
}

void MeshFormatter::readMeshletGroup(std::ifstream& file, MeshletGroup& outMeshletGroup)
{
	file.read(reinterpret_cast<char*>(&outMeshletGroup.m_boundingSphere), sizeof(Wolf::BoundingSphere));
	file.read(reinterpret_cast<char*>(outMeshletGroup.m_childrenMeshletIndices.data()), sizeof(uint32_t) * outMeshletGroup.m_childrenMeshletIndices.size());
	file.read(reinterpret_cast<char*>(&outMeshletGroup.m_hierarchyLevel), sizeof(uint32_t));
	file.read(reinterpret_cast<char*>(outMeshletGroup.m_parentMeshlets.data()), sizeof(MeshletGroup::ParentMeshlet) * outMeshletGroup.m_parentMeshlets.size());
}

void MeshFormatter::writeBoneToCache(const AnimationData::Bone& bone, std::ofstream& file)
{
	file.write(reinterpret_cast<const char*>(&bone.m_idx), sizeof(bone.m_idx));
	CacheHelper::writeString(file, bone.m_name);
	file.write(reinterpret_cast<const char*>(&bone.m_offsetMatrix), sizeof(bone.m_offsetMatrix));

	CacheHelper::writeVector(file, bone.m_poses);

	uint32_t childrenCount = bone.m_children.size();
	file.write(reinterpret_cast<const char*>(&childrenCount), sizeof(childrenCount));
	for (const AnimationData::Bone& child : bone.m_children)
	{
		writeBoneToCache(child, file);
	}
}

void MeshFormatter::readBoneFromCache(AnimationData::Bone& bone, std::ifstream& file)
{
	file.read(reinterpret_cast<char*>(&bone.m_idx), sizeof(uint32_t));
	CacheHelper::readString(file, bone.m_name);
	file.read(reinterpret_cast<char*>(&bone.m_offsetMatrix), sizeof(glm::mat4));

	// Poses (Keyframes)
	CacheHelper::readVector(file, bone.m_poses);

	// Children (Recursion)
	uint32_t childCount = 0;
	file.read(reinterpret_cast<char*>(&childCount), sizeof(uint32_t));

	bone.m_children.resize(childCount);
	for (uint32_t i = 0; i < childCount; ++i)
	{
		readBoneFromCache(bone.m_children[i], file);
	}
}

void MeshFormatter::groupMeshletsWithMetis(std::vector<MeshletGroupInternal>& outGroups, const std::vector<uint32_t>& candidateMeshletIndices, uint32_t targetGroupSize, float tolerance) const
{
    if (candidateMeshletIndices.empty())
    {
    	Wolf::Debug::sendCriticalError("No meshlet input");
        return;
    }
	if (targetGroupSize == 0)
	{
		Wolf::Debug::sendCriticalError("Invalid target group size");
		return;
	}

    idx_t meshletCount = static_cast<idx_t>(candidateMeshletIndices.size());

    if (meshletCount <= static_cast<idx_t>(targetGroupSize))
    {
        MeshletGroupInternal singleGroup;
        singleGroup.m_meshletIndices = candidateMeshletIndices;
        outGroups.push_back(std::move(singleGroup));
        return;
    }

	constexpr uint32_t MACRO_CLUSTER_SIZE = 128;
	if (meshletCount > MACRO_CLUSTER_SIZE * 2 && targetGroupSize < MACRO_CLUSTER_SIZE)
	{
		std::vector<MeshletGroupInternal> macroClusters;
		groupMeshletsWithMetis(macroClusters, candidateMeshletIndices, MACRO_CLUSTER_SIZE);

		for (const MeshletGroupInternal& macro : macroClusters)
		{
			std::vector<MeshletGroupInternal> subGroups;
			groupMeshletsWithMetis(subGroups, macro.m_meshletIndices, targetGroupSize);
			outGroups.insert(outGroups.end(), std::make_move_iterator(subGroups.begin()), std::make_move_iterator(subGroups.end()));
		}
		return;
	}

    std::unordered_map<glm::vec3, std::vector<idx_t>> posToLocalMeshlets;
    posToLocalMeshlets.reserve(static_cast<size_t>(meshletCount) * 32);

    for (idx_t localId = 0; localId < meshletCount; ++localId)
    {
        const Meshlet& meshlet = m_meshlets[candidateMeshletIndices[localId]];

        // Deduplicate positions within the same meshlet first
        std::vector<glm::vec3> meshletPositions;
        meshletPositions.reserve(meshlet.m_staticVertices.size());

        for (uint8_t idx : meshlet.m_indices)
        {
            const glm::vec3& p = meshlet.m_staticVertices[idx].pos;
            meshletPositions.emplace_back(p.x, p.y, p.z);
        }

        std::ranges::sort(meshletPositions,
        	[](const glm::vec3& a, const glm::vec3& b)
        	{
				if (a.x != b.x) return a.x < b.x;
				if (a.y != b.y) return a.y < b.y;
				return a.z < b.z;
			});
        meshletPositions.erase(std::ranges::unique(meshletPositions).begin(), meshletPositions.end());

        for (const glm::vec3& key : meshletPositions)
        {
            posToLocalMeshlets[key].push_back(localId);
        }
    }

    // adjacency map: neighborLocalId -> shared vertex count
    std::vector<std::unordered_map<idx_t, idx_t>> adjMap(static_cast<size_t>(meshletCount));
    for (const auto& owners : posToLocalMeshlets | std::views::values)
    {
    	if (owners.empty())
    	{
    		Wolf::Debug::sendCriticalError("Owners list shouldn't be empty");
    	}
        if (owners.size() == 1)
        {
            continue;
        }

        for (size_t i = 0; i < owners.size(); ++i)
        {
            for (size_t j = i + 1; j < owners.size(); ++j)
            {
                const idx_t u = owners[i];
                const idx_t v = owners[j];
                adjMap[u][v]++;
                adjMap[v][u]++;
            }
        }
    }

    // Convert adjacency map to METIS CSR arrays (xadj, adjncy, adjwgt)
    std::vector<idx_t> xadj(meshletCount + 1, 0); // offsets of meshlets in adjncy and adjwgt
    std::vector<idx_t> adjncy; // meshlet local idx
    std::vector<idx_t> adjwgt; // weight

    for (idx_t u = 0; u < meshletCount; ++u)
    {
        const std::unordered_map<idx_t, idx_t>& neighbors = adjMap[static_cast<size_t>(u)];
        xadj[u + 1] = xadj[u] + static_cast<idx_t>(neighbors.size());

        for (const auto& [v, weight] : neighbors)
        {
            adjncy.push_back(v);
            adjwgt.push_back(weight);
        }
    }

    // Configure METIS partitioning
    idx_t ncon = 1; // 1 balancing constraint
    idx_t nparts = static_cast<idx_t>((meshletCount + targetGroupSize - 1) / targetGroupSize);
	nparts += nparts * 0.15f; // adding 15% storage to avoid having exceeding groups

    idx_t objval = 0;
    std::vector<idx_t> part(static_cast<size_t>(meshletCount), 0);

    idx_t options[METIS_NOPTIONS];
    METIS_SetDefaultOptions(options);
    options[METIS_OPTION_NUMBERING] = 0; // 0-based C/C++ indexing
    options[METIS_OPTION_CONTIG] = 0; // Allow non-contiguous partitions

    // Small imbalance tolerance (1%) to keep group sizes close to targetGroupSize
    real_t ubvec[1] = { tolerance };

    int status = METIS_OK;
    if (adjncy.empty()) // Disconnected/isolated meshlets
    {
        for (idx_t i = 0; i < meshletCount; ++i)
        {
            part[static_cast<size_t>(i)] = i % nparts;
        }
    }
    else if (nparts <= 8)
    {
        status = METIS_PartGraphRecursive(
            &meshletCount,
            &ncon,
            xadj.data(),
            adjncy.data(),
            nullptr,       // vwgt (uniform node weights)
            nullptr,       // vsize
            adjwgt.data(), // edge weights = shared vertex count
            &nparts,
            nullptr,       // tpwgts (equal partition sizes)
            ubvec,
            options,
            &objval,
            part.data());
    }
    else
    {
        status = METIS_PartGraphKway(
            &meshletCount,
            &ncon,
            xadj.data(),
            adjncy.data(),
            nullptr,
            nullptr,
            adjwgt.data(),
            &nparts,
            nullptr,
            ubvec,
            options,
            &objval,
            part.data());
    }

    if (status != METIS_OK)
    {
        Wolf::Debug::sendCriticalError("METIS failed to partition meshlets");
    }

    // Collect partitioned meshlet indices into MeshletGroupInternal entries
	std::vector<MeshletGroupInternal> rawGroups(static_cast<size_t>(nparts));
	for (uint32_t localId = 0; localId < meshletCount; ++localId)
	{
		const idx_t p = part[localId];
		rawGroups[static_cast<size_t>(p)].m_meshletIndices.push_back(candidateMeshletIndices[localId]);
	}

	for (MeshletGroupInternal& group : rawGroups)
	{
		if (!group.m_meshletIndices.empty())
		{
			outGroups.push_back(std::move(group));
		}
	}
}

void MeshFormatter::computeMeshletGroups(std::vector<MeshletGroupInternal>& outMeshletGroups, std::unordered_map<glm::vec3, uint32_t>& outGroupCountsByVertexPosition, const std::vector<uint32_t>& meshlets, uint32_t targetGroupSize)
{
	Wolf::Timer timer("Compute meshlet groups (" + std::to_string(meshlets.size()) + " meshlets)");

	outGroupCountsByVertexPosition.clear();
	groupMeshletsWithMetis(outMeshletGroups, meshlets, targetGroupSize);

	uint32_t groupCount = outMeshletGroups.size();
	uint32_t groupCountExceeding = 0;
	for (uint32_t i = 0; i < groupCount; ++i)
	{
		MeshletGroupInternal& group = outMeshletGroups[i];

		const std::vector<uint32_t>& meshletIndices = group.m_meshletIndices;
		if (meshletIndices.size() > targetGroupSize)
		{
			groupCountExceeding++;

			if (meshletIndices.size() > 2 * targetGroupSize)
			{
				Wolf::Debug::sendCriticalError("Unhandled");
			}

			MeshletGroupInternal splitGroup;
			for (uint32_t meshletIndicesIdx = targetGroupSize; meshletIndicesIdx < meshletIndices.size(); ++meshletIndicesIdx)
			{
				splitGroup.m_meshletIndices.push_back(meshletIndices[meshletIndicesIdx]);
			}
			outMeshletGroups.push_back(std::move(splitGroup));

			outMeshletGroups[i].m_meshletIndices.resize(targetGroupSize);
		}
	}

	if (groupCountExceeding > 0)
	{
		Wolf::Debug::sendInfo(std::to_string(groupCountExceeding) + " group exceeds target size");
	}

	for (const MeshletGroupInternal& group : outMeshletGroups)
	{
		std::unordered_set<glm::vec3> groupVerticesPosition;
		for (uint32_t meshletIdx : group.m_meshletIndices)
		{
			const Meshlet& meshlet = m_meshlets[meshletIdx];
			for (uint8_t index : meshlet.m_indices)
			{
				groupVerticesPosition.insert(meshlet.m_staticVertices[index].pos);
			}
		}

		for (const glm::vec3& pos : groupVerticesPosition)
		{
			outGroupCountsByVertexPosition[pos]++;
		}
	}
}

Wolf::BoundingSphere MeshFormatter::computeMeshletsForGroup(const MeshletGroupInternal& group, const std::unordered_map<glm::vec3, uint32_t>& groupCountsByVertexPosition, std::vector<uint32_t>& outMeshletIndices, bool isRootGroup)
{
	if (group.m_meshletIndices.empty())
    {
        Wolf::Debug::sendCriticalError("Can't compute meshlets for a empty group");
    }

	float maxChildError = 0.0f;
	for (uint32_t childIdx : group.m_meshletIndices)
	{
		maxChildError = std::max(maxChildError, m_meshlets[childIdx].m_lodError);
	}

    std::vector<Vertex3D> mergedVertices;
    std::vector<uint32_t> mergedIndices;
	std::vector<unsigned char> vertexLocks;

	std::unordered_map<Vertex3D, uint32_t> vertexRemap;
	for (uint32_t meshletIdx : group.m_meshletIndices)
	{
		const Meshlet& childMeshlet = m_meshlets[meshletIdx];

		for (uint8_t index : childMeshlet.m_indices)
		{
			const Vertex3D& v = childMeshlet.m_staticVertices[index];

			// Deduplicate using Vertex3D hash, same position vertices will be merged by meshoptimizer simplification
			if (auto it = vertexRemap.find(v); it != vertexRemap.end())
			{
				mergedIndices.push_back(it->second);
			}
			else
			{
				uint32_t newIdx = static_cast<uint32_t>(mergedVertices.size());
				mergedVertices.push_back(v);
				vertexRemap[v] = newIdx;
				mergedIndices.push_back(newIdx);

				if (!groupCountsByVertexPosition.empty())
					vertexLocks.push_back(groupCountsByVertexPosition.at(v.pos) > 1 ? meshopt_SimplifyVertex_Lock : 0);
			}
		}
	}

    if (mergedIndices.empty())
    {
    	Wolf::Debug::sendCriticalError("No index");
    }
	if (!vertexLocks.empty() && vertexLocks.size() != mergedVertices.size())
	{
		Wolf::Debug::sendCriticalError("Vertex lock size mismatch");
	}

	glm::vec3 minPos(1'000'000.f);
	glm::vec3 maxPos(-1'000'000.f);

	for (uint32_t idx : mergedIndices)
	{
		const Vertex3D& vertex = mergedVertices[idx];

		if (vertex.pos.x < minPos.x)
			minPos.x = vertex.pos.x;
		if (vertex.pos.y < minPos.y)
			minPos.y = vertex.pos.y;
		if (vertex.pos.z < minPos.z)
			minPos.z = vertex.pos.z;

		if (vertex.pos.x > maxPos.x)
			maxPos.x = vertex.pos.x;
		if (vertex.pos.y > maxPos.y)
			maxPos.y = vertex.pos.y;
		if (vertex.pos.z > maxPos.z)
			maxPos.z = vertex.pos.z;
	}

	Wolf::AABB groupAABB = Wolf::AABB(minPos, maxPos);
	Wolf::BoundingSphere groupSphere(groupAABB);

	size_t targetTriangles = std::max<size_t>(1, mergedIndices.size() / (3 * 3));
	size_t targetIndexCount = targetTriangles * 3;

    std::vector<uint32_t> simplifiedIndices(mergedIndices.size());
    float targetError = 1.0f;
	unsigned int options = meshopt_SimplifyErrorAbsolute;
	float simplificationError = 0.0f;

	constexpr float attributeWeights[] = { 0.1f, 0.1f };
	const float* vertexAttributes = reinterpret_cast<const float*>(reinterpret_cast<const char*>(mergedVertices.data()) + offsetof(Vertex3D, texCoord));

    size_t newIndexCount = meshopt_simplifyWithAttributes(
        simplifiedIndices.data(),
        mergedIndices.data(),
        mergedIndices.size(),
        reinterpret_cast<const float*>(mergedVertices.data()),
        mergedVertices.size(),
        sizeof(Vertex3D),
        vertexAttributes,
        sizeof(Vertex3D),
        attributeWeights,
        2,
        vertexLocks.empty() ? nullptr : vertexLocks.data(),
        targetIndexCount,
        targetError,
        options,
        &simplificationError);

    simplifiedIndices.resize(newIndexCount);

	//Wolf::Debug::sendInfo("Simplified " + std::to_string(mergedIndices.size()) + " into " + std::to_string(simplifiedIndices.size()) + " indices. Target index count: " +
	//	std::to_string(targetIndexCount) + ". Simplification error: " + std::to_string(simplificationError) + ". Max child error: " + std::to_string(maxChildError));

	if (newIndexCount < 3)
	{
		simplifiedIndices = mergedIndices;
	}

	uint32_t newMeshletCountForGroup = computeMeshletCount(mergedVertices, simplifiedIndices);
	if (newMeshletCountForGroup > 4)
	{
		Wolf::Debug::sendInfo("Performing sloppy simplication");

		newIndexCount = meshopt_simplifySloppy(
			simplifiedIndices.data(),
			mergedIndices.data(),
			mergedIndices.size(),
			reinterpret_cast<const float*>(mergedVertices.data()),
			mergedVertices.size(),
			sizeof(Vertex3D),
			targetIndexCount,
			targetError,
			&simplificationError);

		// Converting simplification error into absolute (meshopt_simplifySloppy returns relative error)
		float scale = meshopt_simplifyScale(reinterpret_cast<const float*>(mergedVertices.data()), mergedVertices.size(), sizeof(Vertex3D));
		simplificationError = simplificationError * scale;

		simplifiedIndices.resize(newIndexCount);

		//Wolf::Debug::sendInfo("Simplified " + std::to_string(mergedIndices.size()) + " into " + std::to_string(simplifiedIndices.size()) + " indices. Target index count: " +
		//	std::to_string(targetIndexCount) + ". Simplification error: " + std::to_string(simplificationError) + ". Max child error: " + std::to_string(maxChildError));
	}

	float parentNodeLodError = maxChildError + simplificationError;

	for (uint32_t childIdx : group.m_meshletIndices)
	{
		m_meshlets[childIdx].m_parentLodError = parentNodeLodError;
		m_meshlets[childIdx].m_parentGroupBoundingSphere = groupSphere;
	}

	computeMeshlets(mergedVertices, simplifiedIndices, outMeshletIndices, parentNodeLodError);

	return groupSphere;
}

uint32_t MeshFormatter::computeMeshletCount(const std::vector<Vertex3D>& vertices, const std::vector<uint32_t>& indices)
{
	size_t maxVertices = 64;
	size_t maxTriangles = 124;
	float coneWeight = 0.0f;

	uint32_t maxMeshlets = meshopt_buildMeshletsBound(indices.size(), maxVertices, maxTriangles);

	std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
	std::vector<uint32_t> meshletVertices(maxMeshlets * maxVertices);
	std::vector<unsigned char> meshletTriangles(maxMeshlets * maxTriangles * 3);

	return meshopt_buildMeshlets(
		meshlets.data(),
		meshletVertices.data(),
		meshletTriangles.data(),
		indices.data(),
		indices.size(),
		&vertices[0].pos[0],
		vertices.size(),
		sizeof(Vertex3D),
		maxVertices,
		maxTriangles,
		coneWeight
	);
}