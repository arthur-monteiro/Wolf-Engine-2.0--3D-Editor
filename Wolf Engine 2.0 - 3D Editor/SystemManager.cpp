#include "SystemManager.h"

#include <chrono>
#include <fstream>
#include <iostream>

#include <sol/sol.hpp>

#include <CPUMemoryDebug.h>
#include <GPUMemoryDebug.h>
#include <JSONReader.h>
#include <ProfilerCommon.h>

#include "BinaryWriter.h"
#include "AIChatFakeEntity.h"
#include "GraphicSettingsFakeEntity.h"
#include "RuntimeContext.h"
#include "Vertex2DTextured.h"

SystemManager::SystemManager()
{
	m_configuration.reset(new EditorConfiguration("config/editor.ini"));
	m_editorParams.reset(new EditorParams(1920, 1080));
	m_editorPushDataToGPU.reset(new EditorGPUDataTransfersManager);

	createWolfInstance();
	m_bufferPoolInterface = m_wolfInstance->getDefaultMeshBufferPool().duplicateAs<Wolf::BufferPoolInterface>();

	if (m_configuration->getEnableRayTracing() && !m_wolfInstance->isRayTracingAvailable())
	{
		std::string warningMessage = "Ray tracing has been enabled in editor options but it's not supported on this hardware. ";
		warningMessage += "It will be disabled";
		Wolf::Debug::sendWarning(warningMessage);

		m_configuration->disableRayTracing();
	}

	m_editorParams->setWindowWidth(Wolf::g_configuration->getWindowWidth());
	m_editorParams->setWindowHeight(Wolf::g_configuration->getWindowHeight());

	m_camera.reset(new Wolf::FirstPersonCamera(glm::vec3(1.4f, 1.2f, 0.3f), glm::vec3(2.0f, 0.9f, -0.3f), glm::vec3(0.0f, 1.0f, 0.0f), 0.01f, 20.0f,
		16.0f / 9.0f));
	m_camera->setFar(10000.0f);

	if (g_editorConfiguration->getEnableRayTracing())
	{
		m_rayTracedWorldManager.reset(new RayTracedWorldManager(m_editorPushDataToGPU.createNonOwnerResource()));

		if (Wolf::g_configuration->getUseVirtualTexture())
		{
			Wolf::Debug::sendWarning("Ray tracing doesn't request slices for virtual texture. Texture sampling may not work");
		}
	}

	createRenderer();

	m_editorPushDataToGPU->setUpdateGPUBuffersPass(m_renderer->getUpdateGPUBuffersPass());
	m_editorPushDataToGPU->setGPUBufferToGPUBufferCopyPass(m_renderer->getGPUBufferToGPUBufferCopyPass());

	m_renderer->initializeResources(m_bufferPoolInterface, m_editorPushDataToGPU.createNonOwnerResource<Wolf::GPUDataTransfersManagerInterface>());
	m_wolfInstance->getInstanceMeshRenderer()->registerCameraInfo(CommonCameraIndices::CAMERA_IDX_MAIN, m_renderer->getHierarchicalZBufferBuildingPass()->getOutputImage());

	m_assetManager.reset(new AssetManager([this](const std::string& scriptStr)
		{
			m_wolfInstance->evaluateUserInterfaceScript(scriptStr);
		},
		m_wolfInstance->getMaterialsManager(), m_renderer.createNonOwnerResource<RenderingPipelineInterface>(), m_configuration.createNonOwnerResource(),
		[this](const std::string& loadingPath) { forceCustomViewForMesh(loadingPath); },
		[this](glm::mat4& outViewMatrix)
		{
			outViewMatrix = m_camera->getViewMatrix();
			removeCustomView();
		},
		m_editorPushDataToGPU.createNonOwnerResource(), m_bufferPoolInterface));
	{
		ultralight::JSObject jsObject;
		m_wolfInstance->getUserInterfaceJSObject(jsObject);
		m_assetManager->bindUltralightCallbacks(jsObject);
	}

	m_getEntityFromLoadingPathCallback = [this](const std::string& entityLoadingPath)
	{
		std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
		for (Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
		{
			if (!entity->isTransient() && EditorConfiguration::sanitizeFilePath(entity->getLoadingPath()) == EditorConfiguration::sanitizeFilePath(entityLoadingPath))
				return Wolf::NullableResourceNonOwner<Entity>(entity.createNonOwnerResource());
		}
		return Wolf::NullableResourceNonOwner<Entity>();
	};
	
	m_entityContainer.reset(new EntityContainer);
	m_componentInstancier.reset(new ComponentInstancier(m_wolfInstance->getMaterialsManager(), m_renderer.createNonOwnerResource<RenderingPipelineInterface>(),
		m_getEntityFromLoadingPathCallback,
		m_configuration.createNonOwnerResource(),
		m_assetManager.createNonOwnerResource(),
		m_wolfInstance->getPhysicsManager(),
		m_entityContainer.createNonOwnerResource(),
		m_bufferPoolInterface,
		m_editorPushDataToGPU.createNonOwnerResource<Wolf::GPUDataTransfersManagerInterface>(),
		[this](ComponentInterface* componentInterface, const std::string& filepath) { return addEntity(filepath, componentInterface->getEntity()->getLoadingPath()); }));
	
	if (!m_configuration->getDefaultScene().empty())
	{
		m_loadSceneRequest = m_configuration->getDefaultScene();
	}

	m_debugRenderingManager.reset(new DebugRenderingManager(m_bufferPoolInterface, m_editorPushDataToGPU.createNonOwnerResource<Wolf::GPUDataTransfersManagerInterface>(),
		m_assetManager.createNonOwnerResource()));
	m_drawManager.reset(new DrawManager(m_wolfInstance->getInstanceMeshRenderer(), m_renderer.createNonOwnerResource<RenderingPipelineInterface>(), m_bufferPoolInterface,
		m_assetManager.createNonOwnerResource()));
	m_editorPhysicsManager.reset(new EditorPhysicsManager(m_wolfInstance->getPhysicsManager()));

	m_renderer->setAssetManager(m_assetManager.createNonOwnerResource());
	m_renderer->initDebug(m_debugRenderingManager.createNonOwnerResource());

	addFakeEntities();

	// Ensure main camera is ready for the first frame
	m_wolfInstance->getCameraList().addCameraForThisFrame(m_camera.get(), CommonCameraIndices::CAMERA_IDX_MAIN);
	m_wolfInstance->getCameraList().moveToNextFrame();

	if (Wolf::g_configuration->getUseMeshlets())
	{
		m_meshletStreamingTelemetry.reset(new MeshletStreamingTelemetry());
	}
}

void SystemManager::run()
{
	while (!m_wolfInstance->windowShouldClose() /* check if the window should close (for example if the user pressed alt+f4)*/)
	{
		bool doScreenShot = false;
		bool shutdownRequested = false;
		if (g_editorConfiguration->getTakeScreenshotAfterFrameCount() != 0 && Wolf::g_runtimeContext->getCurrentCPUFrameNumber() == g_editorConfiguration->getTakeScreenshotAfterFrameCount())
		{
			doScreenShot = true;
			shutdownRequested = true;
		}
		if (m_screenshotRequested)
		{
			doScreenShot = true;
			m_screenshotRequested = false;
		}

		updateBeforeFrame();

		const uint32_t contextId = Wolf::g_runtimeContext->getCurrentCPUFrameNumber() % Wolf::g_configuration->getMaxCachedFrames();
		m_renderer->frame(&*m_wolfInstance, doScreenShot, m_gameContexts[contextId]);

		/* Update FPS counter */
		const auto currentTime = std::chrono::steady_clock::now();
		m_currentFramesAccumulated++;
		const long long durationInMs = std::chrono::duration_cast<std::chrono::milliseconds>(currentTime - m_startTimeFPSCounter).count();
		if (durationInMs > 1000)
		{
			m_stableFPS = static_cast<uint32_t>(std::round((1000.0f * static_cast<float>(m_currentFramesAccumulated)) / static_cast<float>(durationInMs)));

			m_currentFramesAccumulated = 0;
			m_startTimeFPSCounter = currentTime;
		}

		FrameMark;

		if (shutdownRequested)
			break;
	}

	m_wolfInstance->waitIdle();

	m_editorPushDataToGPU->clear();
	m_wolfInstance->getInstanceMeshRenderer()->releaseCameraInfo(CommonCameraIndices::CAMERA_IDX_MAIN);
	m_renderer->clear();
	m_wolfInstance->getDefaultMeshRenderer()->clear();
	m_wolfInstance->getInstanceMeshRenderer()->clear();
	m_wolfInstance->getLightManager()->resetSkyCubeMap();
	m_drawManager->clear();
	m_debugRenderingManager->clearAll();
	m_selectedEntity.reset(nullptr);
	m_entityContainer->clear();
	m_assetManager->clear();
	m_assetManager->releaseRenderingPipeline();
}

void SystemManager::createWolfInstance()
{
	Wolf::WolfInstanceCreateInfo wolfInstanceCreateInfo;
	wolfInstanceCreateInfo.m_configFilename = "config/config.ini";
	wolfInstanceCreateInfo.m_debugCallback = std::bind(&SystemManager::debugCallback, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3);
	wolfInstanceCreateInfo.m_resizeCallback = [this](uint32_t width, uint32_t height)
	{
		resizeCallback(width, height);
	};
	wolfInstanceCreateInfo.m_htmlURL = "UI/UI.html";
	wolfInstanceCreateInfo.m_uiFinalLayout = Wolf::ImageLayout::GENERAL;
	wolfInstanceCreateInfo.m_bindUltralightCallbacks = [this](ultralight::JSObject& jsObject) { bindUltralightCallbacks(jsObject); };
	wolfInstanceCreateInfo.m_borderless = true;
	wolfInstanceCreateInfo.m_useMaterialGPUManager = true;
	wolfInstanceCreateInfo.m_threadCountBeforeFrameAndRecord = THREAD_COUNT_BEFORE_FRAME;
	wolfInstanceCreateInfo.m_pushDataToGPU = m_editorPushDataToGPU.createNonOwnerResource<Wolf::GPUDataTransfersManagerInterface>();

	bool hasAdditionalMeshFlags = true;

	wolfInstanceCreateInfo.m_meshBufferPoolSizes.resize(hasAdditionalMeshFlags ? 7 : 6);

	wolfInstanceCreateInfo.m_meshBufferPoolSizes[0].m_itemSize = sizeof(SkyBoxManager::VertexOnlyPosition); // Skybox only
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[0].m_minimumPoolSize = 512;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[0].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

	constexpr uint32_t INDEX_BUFFER_SIZE = 1'073'741'824;
	constexpr uint32_t VERTEX_BUFFER_SIZE = 2'147'483'648;

	wolfInstanceCreateInfo.m_meshBufferPoolSizes[1].m_itemSize = sizeof(uint32_t); // Skybox + full screen quads + debug + mesh indices if no ray tracing
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[1].m_minimumPoolSize = hasAdditionalMeshFlags ? 1024 : INDEX_BUFFER_SIZE;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[1].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;

	wolfInstanceCreateInfo.m_meshBufferPoolSizes[2].m_itemSize = sizeof(Vertex2DTextured); // Full screen quad
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[2].m_minimumPoolSize = 512;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[2].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

	wolfInstanceCreateInfo.m_meshBufferPoolSizes[3].m_itemSize = sizeof(DebugRenderingManager::DebugVertex); // Debug only
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[3].m_minimumPoolSize = 4096;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[3].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

	VkBufferUsageFlags additionalMeshFlags = 0;
	if (g_editorConfiguration->getEnableRayTracing())
	{
		additionalMeshFlags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	}
	else
	{
		additionalMeshFlags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	}
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[4].m_itemSize = sizeof(Vertex3D); // Mesh vertices
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[4].m_minimumPoolSize = VERTEX_BUFFER_SIZE;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[4].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | additionalMeshFlags;

	wolfInstanceCreateInfo.m_meshBufferPoolSizes[5].m_itemSize = sizeof(SkeletonVertex); // Animated mesh vertices
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[5].m_minimumPoolSize = 268'435'456;
	wolfInstanceCreateInfo.m_meshBufferPoolSizes[5].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | additionalMeshFlags;

	if (hasAdditionalMeshFlags)
	{
		wolfInstanceCreateInfo.m_meshBufferPoolSizes[6].m_itemSize = sizeof(uint32_t); // Mesh indices
		wolfInstanceCreateInfo.m_meshBufferPoolSizes[6].m_minimumPoolSize = INDEX_BUFFER_SIZE;
		wolfInstanceCreateInfo.m_meshBufferPoolSizes[6].m_bufferUsageFlags = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | additionalMeshFlags;
	}

	m_wolfInstance.reset(new Wolf::WolfEngine(wolfInstanceCreateInfo));

	m_gameContexts.reserve(Wolf::g_configuration->getMaxCachedFrames());
	std::vector<void*> contextPtrs(Wolf::g_configuration->getMaxCachedFrames());
	for (uint32_t i = 0; i < Wolf::g_configuration->getMaxCachedFrames(); ++i)
	{
		m_gameContexts.emplace_back();
		contextPtrs[i] = &m_gameContexts.back();
	}
	m_wolfInstance->setGameContexts(contextPtrs);

	EditorParamInterface::setGlobalWolfInstance(&*m_wolfInstance);
}

void SystemManager::createRenderer()
{
	Wolf::NullableResourceNonOwner<RayTracedWorldManager> rayTracedWorldManager;
	if (m_rayTracedWorldManager)
	{
		rayTracedWorldManager = m_rayTracedWorldManager.createNonOwnerResource();
	}
	m_renderer.reset(new RenderingPipeline(&*m_wolfInstance, m_editorParams.get(), rayTracedWorldManager));

	m_renderer->getSkyBoxManager()->setOnCubeMapChangedCallback([this](Wolf::ResourceUniqueOwner<Wolf::Image>& image) { m_wolfInstance->getLightManager()->setSkyCubeMap(image.createNonOwnerResource()); });
	m_wolfInstance->getLightManager()->setSkyCubeMap(m_renderer->getSkyBoxManager()->getCubeMapImage().createNonOwnerResource());
}

void SystemManager::debugCallback(Wolf::Debug::Severity severity, Wolf::Debug::Type type, const std::string& message) const
{
	switch (severity)
	{
	case Wolf::Debug::Severity::ERROR:
		std::cout << "Error : ";
		break;
	case Wolf::Debug::Severity::WARNING:
		std::cout << "Warning : ";
		break;
	case Wolf::Debug::Severity::INFO:
		std::cout << "Info : ";
		break;
	case Wolf::Debug::Severity::VERBOSE:
		return;
	}

	std::cout << message << '\n';

	if (!m_isLoading && m_configuration && m_configuration->getDisplayLogsToUI())
	{
		std::string escapedMessage;
		for (const char character : message)
		{
			if (character == '\\')
				escapedMessage += "\\\\";
			else if (character == '\"')
				escapedMessage += "\\\"";
			else if (character == '\n')
				escapedMessage += "  ";
			else
				escapedMessage += character;
		}

		if (m_wolfInstance)
		{
			switch (severity)
			{
			case Wolf::Debug::Severity::ERROR:
				m_wolfInstance->evaluateUserInterfaceScript("addLog(\"" + escapedMessage + R"(", "logError"))");
				break;
			case Wolf::Debug::Severity::WARNING:
				m_wolfInstance->evaluateUserInterfaceScript("addLog(\"" + escapedMessage + R"(", "logWarning"))");
				break;
			case Wolf::Debug::Severity::INFO:
				//m_wolfInstance->evaluateUserInterfaceScript("addLog(\"" + escapedMessage + R"(", "logInfo"))");
				break;
			case Wolf::Debug::Severity::VERBOSE:
				break;
			}
		}
	}
}

void SystemManager::bindUltralightCallbacks(ultralight::JSObject& jsObject)
{
	jsObject["closeWindow"] = std::bind(&SystemManager::closeWindowJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["minWindow"] = std::bind(&SystemManager::minifyWindowJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["getFrameRate"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getFrameRateJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getVRAMAllocated"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getVRAMAllocatedJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getVRAMRequested"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getVRAMRequestedJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getUniqueTriangleRegisteredCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getUniqueTriangleRegisteredCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalTriangleRegisteredCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalTriangleRegisteredCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalInstanceRenderedCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalInstanceRenderedCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalTriangleRenderedCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalTriangleRenderedCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalTriangleOutOfScreenCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalTriangleOutOfScreenCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalTriangleTooSmallCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalTriangleTooSmallCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getMeshletRegisteredCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getMeshletRegisteredCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getTotalMeshletRenderedCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getTotalMeshletRenderedCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getMeshletTooDetailedCount"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getMeshletTooDetailedCountJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getCurrentMaxDeviationInPixel"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getCurrentMaxDeviationInPixelJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getAllowedMaxDeviationInPixel"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getAllowedMaxDeviationInPixelJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["openVRAMTrackingPage"] = std::bind(&SystemManager::openVRAMTrackingPageJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["openSystemRAMTrackingPage"] = std::bind(&SystemManager::openSystemRAMTrackingPageJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["addEntity"] = std::bind(&SystemManager::addEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["addComponent"] = std::bind(&SystemManager::addComponentJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["pickFile"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::pickFileJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getRenderHeight"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getRenderHeightJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getRenderWidth"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getRenderWidthJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["getRenderOffsetLeft"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getRenderOffsetLeftJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["setRenderOffsetLeft"] = std::bind(&SystemManager::setRenderOffsetLeftJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["getRenderOffsetRight"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getRenderOffsetRightJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["setRenderOffsetRight"] = std::bind(&SystemManager::setRenderOffsetRightJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["setRenderOffsetBot"] = std::bind(&SystemManager::setRenderOffsetBotJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["selectEntityByName"] = std::bind(&SystemManager::selectEntityByNameJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["saveScene"] = std::bind(&SystemManager::saveSceneJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["loadScene"] = std::bind(&SystemManager::loadSceneJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["exportScene"] = std::bind(&SystemManager::exportSceneJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["createAsset"] = std::bind(&SystemManager::createAssetJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["displayTypeSelectChanged"] = std::bind(&SystemManager::displayTypeSelectChangedJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["openUIInBrowser"] = std::bind(&SystemManager::openUIInBrowserJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["takeScreenshot"] = std::bind(&SystemManager::takeScreenshotJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["getAllComponentTypes"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::getAllComponentTypesJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["requestEntitySelection"] = std::bind(&SystemManager::requestEntitySelectionJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["duplicateEntity"] = std::bind(&SystemManager::duplicateEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["editAsset"] = std::bind(&SystemManager::editAssetJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["debugPhysicsCheckboxChanged"] = std::bind(&SystemManager::debugPhysicsCheckboxChangedJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["goToEntity"] = std::bind(&SystemManager::onGoToEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["removeEntity"] = std::bind(&SystemManager::onRemoveEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["toggleAABBDisplayForSelectedEntity"] = std::bind(&SystemManager::toggleAABBDisplayForSelectedEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["isAABBShowedForSelectedEntity"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::isAABBShowedForSelectedEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["toggleBoundingSphereDisplayForSelectedEntity"] = std::bind(&SystemManager::toggleBoundingSphereDisplayForSelectedEntity, this, std::placeholders::_1, std::placeholders::_2);
	jsObject["isBoundingSphereShowedForSelectedEntity"] = static_cast<ultralight::JSCallbackWithRetval>(std::bind(&SystemManager::isBoundingSphereShowedForSelectedEntityJSCallback, this, std::placeholders::_1, std::placeholders::_2));
	jsObject["reloadParameters"] = std::bind(&SystemManager::reloadEntityUIJSCallback, this, std::placeholders::_1, std::placeholders::_2);
}

void SystemManager::resizeCallback(uint32_t width, uint32_t height) const
{
	m_editorParams->setWindowWidth(width);
	m_editorParams->setWindowHeight(height);

	m_wolfInstance->evaluateUserInterfaceScript("refreshWindowSize()");
}

void SystemManager::forceCustomViewForMesh(const std::string& loadingPath)
{
	m_temporaryEntityForThumbnailSetup.reset(new Entity("", [this](Entity*){}, [](Entity*){}, [](const std::string&) { return Wolf::NullableResourceNonOwner<Entity>(); }));
	m_temporaryEntityForThumbnailSetup->setName("Temporary entity for thumbnail setup");

	StaticMesh* staticModel = new StaticMesh(m_assetManager.createNonOwnerResource());
	staticModel->setLoadingPath(loadingPath);
	m_temporaryEntityForThumbnailSetup->addComponent(staticModel);

	Wolf::ResourceNonOwner<DrawManager> drawManager = m_drawManager.createNonOwnerResource();
	Wolf::ResourceNonOwner<EditorPhysicsManager> editorPhysicsManager= m_editorPhysicsManager.createNonOwnerResource();
	Wolf::ResourceNonOwner<Wolf::InputHandler> inputHandler = m_wolfInstance->getInputHandler();
	const Wolf::Timer& globalTimer = m_wolfInstance->getGlobalTimer();

	m_temporaryEntityForThumbnailSetup->updateBeforeFrame(inputHandler, globalTimer, drawManager, editorPhysicsManager);
	m_temporaryEntityForThumbnailSetup->updateBeforeFrame(inputHandler, globalTimer, drawManager, editorPhysicsManager);

	m_positionBeforeCustomView = m_camera->getPosition();
	m_phiBeforeCustomView = m_camera->getPhi();
	m_thetaBeforeCustomView = m_camera->getTheta();

	goToEntity(&*m_temporaryEntityForThumbnailSetup);
	m_drawManager->isolateEntity(&*m_temporaryEntityForThumbnailSetup);
}

void SystemManager::removeCustomView()
{
	m_drawManager->removeIsolation();
	m_temporaryEntityForThumbnailSetup.reset(nullptr);

	m_camera->setPosition(m_positionBeforeCustomView);
	m_camera->setPhi(m_phiBeforeCustomView);
	m_camera->setTheta(m_thetaBeforeCustomView);
}

ultralight::JSValue SystemManager::getFrameRateJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string fpsStr = std::to_string(m_stableFPS);
	return { fpsStr.c_str() };
}

ultralight::JSValue SystemManager::getVRAMAllocatedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string vramRequestedStr = std::to_string(Wolf::GPUMemoryDebug::getTotalMemoryAllocated() / (static_cast<uint64_t>(1024u) * 1024u)) + " MB";
	return { vramRequestedStr.c_str() };
}

ultralight::JSValue SystemManager::getVRAMRequestedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string vramUsedStr = std::to_string(Wolf::GPUMemoryDebug::getTotalMemoryRequested() / (static_cast<uint64_t>(1024u) * 1024u)) + " MB";
	return { vramUsedStr.c_str() };
}

ultralight::JSValue SystemManager::getUniqueTriangleRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getUniqueTriangleRegisteredCount());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalTriangleRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getTotalTriangleRegisteredCount());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalInstanceRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string instanceCountStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getInstanceRenderedCount());
	return { instanceCountStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalTriangleRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getTriangleRenderedCount());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalTriangleOutOfScreenCountJSCallback(const ultralight::JSObject &thisObject, const ultralight::JSArgs &args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_renderer->getTriangleCountOffScreen());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalTriangleTooSmallCountJSCallback(const ultralight::JSObject &thisObject, const ultralight::JSArgs &args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_renderer->getTriangleCountTooSmall());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getMeshletRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string countStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getCurrentMeshletCount());
	return { countStr.c_str() };
}

ultralight::JSValue SystemManager::getTotalMeshletRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if (!m_wolfInstance) return "";

	const std::string drawCountStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getMeshletRenderedCount());
	return { drawCountStr.c_str() };
}

ultralight::JSValue SystemManager::getMeshletTooDetailedCountJSCallback(const ultralight::JSObject &thisObject, const ultralight::JSArgs &args)
{
	if (!m_wolfInstance) return "";

	const std::string triangleCountStr = std::to_string(m_renderer->getMeshletTooDetailedCount());
	return { triangleCountStr.c_str() };
}

ultralight::JSValue SystemManager::getCurrentMaxDeviationInPixelJSCallback(const ultralight::JSObject &thisObject, const ultralight::JSArgs &args)
{
	if (!m_wolfInstance) return "";

	const std::string maxDeviationInPixelStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getMaxDrawnDeviationInPixel());
	return { maxDeviationInPixelStr.c_str() };
}

ultralight::JSValue SystemManager::getAllowedMaxDeviationInPixelJSCallback(const ultralight::JSObject &thisObject, const ultralight::JSArgs &args)
{
	if (!m_wolfInstance) return "";

	const std::string maxDeviationInPixelStr = std::to_string(m_wolfInstance->getInstanceMeshRenderer()->getMaxAllowedDeviationInPixel());
	return { maxDeviationInPixelStr.c_str() };
}

void SystemManager::openVRAMTrackingPageJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	auto now = std::chrono::system_clock::now();
	std::time_t now_time = std::chrono::system_clock::to_time_t(now);

	std::tm bt {};
#if defined(_MSC_VER)
	localtime_s(&bt, &now_time); // Windows safe version
#else
	localtime_r(&now_time, &bt); // POSIX safe version
#endif

	std::ostringstream oss;
	oss << std::put_time(&bt, "%Y-%m-%d_%H-%M-%S");

	std::string outFileName = "reports/GPU_" + m_currentSceneName + "_" + oss.str() + ".json";
	Wolf::GPUMemoryDebug::dumpJSON(outFileName);

#if defined(_WIN32) || defined(_WIN64)
	system("start reports/viewer/vramTrackingViewer.html");
#elif defined(__linux__)
	system("xdg-open reports/viewer/vramTrackingViewer.html");
#else
	Wolf::Debug::sendCriticalError("Unhandled platform");
#endif
}

void SystemManager::openSystemRAMTrackingPageJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	auto now = std::chrono::system_clock::now();
	std::time_t now_time = std::chrono::system_clock::to_time_t(now);

	std::tm bt {};
#if defined(_MSC_VER)
	localtime_s(&bt, &now_time); // Windows safe version
#else
	localtime_r(&now_time, &bt); // POSIX safe version
#endif

	std::ostringstream oss;
	oss << std::put_time(&bt, "%Y-%m-%d_%H-%M-%S");

	std::string outFileName = "reports/CPU_" + m_currentSceneName + "_" + oss.str() + ".json";
	Wolf::CPUMemoryDebug::dumpJSON(outFileName);

#if defined(_WIN32) || defined(_WIN64)
	system("start reports/viewer/vramTrackingViewer.html");
#elif defined(__linux__)
	system("xdg-open reports/viewer/vramTrackingViewer.html");
#else
	Wolf::Debug::sendCriticalError("Unhandled platform");
#endif
}

#ifdef _WIN32
#define POPEN _popen
#define PCLOSE _pclose
#else
#include <stdio.h>
#define POPEN popen
#define PCLOSE pclose
#endif

std::string exec(const char* cmd)
{
	std::array<char, 128> buffer{};
	std::string result;
	FILE* pipe = POPEN(cmd, "r");
	if (!pipe)
		Wolf::Debug::sendError("Can't open " + std::string(cmd));
	
	while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) 
	{
		result += buffer.data();
	}

	if(PCLOSE(pipe) < 0)
	{
		Wolf::Debug::sendError("Error with command " + std::string(cmd) + ": " + result);
		return "";
	}

	return result.substr(0, result.size() -1); // remove \n
}

ultralight::JSValue SystemManager::pickFileJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string inputOption = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	const std::string inputFilter = static_cast<ultralight::String>(args[1].ToString()).utf8().data();

	std::string fullFilePath;
#ifdef _WIN32
	const std::string cmd = "BrowseToFile.exe " + inputOption + " " + inputFilter + ' ' + m_configuration->getDataFolderPath();
	fullFilePath = exec(cmd.c_str());
#elif __linux__
	const std::string cmd = "./BrowseToFile " + inputOption + " " + inputFilter + ' ' + m_configuration->getDataFolderPath();
	fullFilePath = exec(cmd.c_str());
#else
	Wolf::Debug::sendCriticalError("Pick file not implemented for this platform");
#endif

	if (inputFilter != "script")
	{
		fullFilePath = m_configuration->computeLocalPathFromFullPath(fullFilePath);
	}

	fullFilePath = EditorConfiguration::sanitizeFilePath(fullFilePath);

	return fullFilePath.c_str();
}

ultralight::JSValue SystemManager::pickFolderJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	Wolf::Debug::sendCriticalError("Not implemented");

	return "";
}

ultralight::JSValue SystemManager::getRenderHeightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	const std::string r = std::to_string(m_editorParams->getRenderHeight());
	return r.c_str();
}

ultralight::JSValue SystemManager::getRenderWidthJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	const std::string r = std::to_string(m_editorParams->getRenderWidth());
	return r.c_str();
}

ultralight::JSValue SystemManager::getRenderOffsetRightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	const std::string r = std::to_string(m_editorParams->getRenderOffsetRight());
	return r.c_str();
}

ultralight::JSValue SystemManager::getRenderOffsetLeftJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	const std::string r = std::to_string(m_editorParams->getRenderOffsetLeft());
	return r.c_str();
}

void SystemManager::setRenderOffsetLeftJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const uint32_t value = static_cast<uint32_t>(args[0].ToNumber());
	m_editorParams->setRenderOffsetLeft(value);
}

void SystemManager::setRenderOffsetRightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const uint32_t value = static_cast<uint32_t>(args[0].ToNumber());
	m_editorParams->setRenderOffsetRight(value);
}

void SystemManager::setRenderOffsetBotJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const uint32_t value = static_cast<uint32_t>(args[0].ToNumber());
	m_editorParams->setRenderOffsetBot(value);

	m_wolfInstance->evaluateUserInterfaceScript("refreshWindowSize()");
}

void SystemManager::addEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string filepath = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	addEntity(filepath);
}

void SystemManager::addComponentJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string componentId = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	addComponent(componentId);
}

void SystemManager::selectEntityByNameJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string name = static_cast<ultralight::String>(args[0].ToString()).utf8().data();

	std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
	for (Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
	{
		if(entity->getName() == name)
		{
			m_selectedEntity.reset(new Wolf::ResourceNonOwner<Entity>(entity.createNonOwnerResource()));
			selectEntity();
			break;
		}
	}
}

#if !defined(_WIN32)
inline struct tm* localtime_s(struct tm* _Tm, const time_t* _Time) {
	return localtime_r(_Time, _Tm);
}
#endif

void SystemManager::saveSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string& outputFilePath = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	const std::string& sceneName = static_cast<ultralight::String>(args[1].ToString()).utf8().data();
	m_currentSceneName = sceneName;
	m_wolfInstance->evaluateUserInterfaceScript("setSceneName(\"" + m_currentSceneName + "\")");

	std::ofstream outputFile(m_configuration->computeFullPathFromLocalPath(outputFilePath));

	// Header comments
	const time_t now = time(nullptr);
	tm newTime;
	localtime_s(&newTime, &now);
	outputFile << "// Save scene: " << newTime.tm_mday << "/" << 1 + newTime.tm_mon << "/" << 1900 + newTime.tm_year << " " << newTime.tm_hour << ":" << newTime.tm_min << "\n\n";

	outputFile << "{\n";

	// Scene data
	outputFile << "\t\"sceneName\":\"" << m_currentSceneName << "\",\n";

	// Camera
	outputFile << "\t\"defaultCamera\": {\n";
	outputFile << "\t\t\"posX\": " << m_camera->getPosition().x << ",\n";
	outputFile << "\t\t\"posY\": " << m_camera->getPosition().y << ",\n";
	outputFile << "\t\t\"posZ\": " << m_camera->getPosition().z << ",\n";
	outputFile << "\t\t\"phi\": " << m_camera->getPhi() << ",\n";
	outputFile << "\t\t\"theta\": " << m_camera->getTheta() << "\n";
	outputFile << "\t},\n";

	// Assets
	m_assetManager->save(outputFile);

	// Entities
	const std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
	uint32_t entityCountToSave = 0;
	for (const Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
	{
		if (!entity->isTransient())
		{
			entityCountToSave++;
		}
	}
	outputFile << "\t\"entityCount\":" << entityCountToSave << ",\n";

	// Model infos
	outputFile << "\t\"entities\": [\n";
	for (uint32_t i = 0; i < allEntities.size(); ++i)
	{
		const Wolf::ResourceUniqueOwner<Entity>& entity = allEntities[i];
		if (entity->isTransient())
			continue;

		entity->save();

		outputFile << "\t\t{\n";

		outputFile << "\t\t\t\"loadingPath\":\"" << entity->computeEscapedLoadingPath() << "\"\n";

		outputFile << "\t\t}";
		if (i != allEntities.size() - 1)
		{
			outputFile << ",";
		}
		outputFile << "\n";
	}
	outputFile << "\t]\n";

	outputFile << "}\n";

	outputFile.close();

	Wolf::Debug::sendInfo("Save successful!");
}

void SystemManager::loadSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string filePath = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	m_loadSceneRequest = filePath;
}

void SystemManager::exportSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string& exportScriptPath = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	m_exportSceneRequest = exportScriptPath;
}

void SystemManager::createAssetJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string& assetPath = EditorConfiguration::sanitizeFilePath(static_cast<ultralight::String>(args[0].ToString()).utf8().data());
	const std::string& assetType = static_cast<ultralight::String>(args[1].ToString()).utf8().data();

	if (assetType == "textureSet")
	{
		m_assetManager->addTextureSet(assetPath);
	}
	else if (assetType == "externalScene")
	{
		m_assetManager->addExternalScene(assetPath);
	}
	else if (assetType == "image")
	{
		m_assetManager->addImage(assetPath);
	}
	else if (assetType == "material")
	{
		m_assetManager->addMaterial(assetPath);
	}
	else if (assetType == "particle")
	{
		m_assetManager->addParticle(assetPath);
	}
	else if (assetType == "contaminationMaterial")
	{
		Wolf::Debug::sendCriticalError("TODO");
	}
	else
	{
		Wolf::Debug::sendError("Unhandled asset type");
	}
}

void SystemManager::displayTypeSelectChangedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_contextMutex.lock();

	const std::string displayType = static_cast<ultralight::String>(args[0].ToString()).utf8().data();

	if (displayType == "albedo")
		m_inModificationGameContext.displayType = GameContext::DisplayType::ALBEDO;
	else if (displayType == "vertexColor")
		m_inModificationGameContext.displayType = GameContext::DisplayType::VERTEX_COLOR;
	else if (displayType == "materialColor")
		m_inModificationGameContext.displayType = GameContext::DisplayType::MATERIAL_COLOR;
	else if (displayType == "normal")
		m_inModificationGameContext.displayType = GameContext::DisplayType::NORMAL;
	else if (displayType == "vertexNormal")
		m_inModificationGameContext.displayType = GameContext::DisplayType::VERTEX_NORMAL;
	else if (displayType == "roughness")
		m_inModificationGameContext.displayType = GameContext::DisplayType::ROUGHNESS;
	else if (displayType == "metalness")
		m_inModificationGameContext.displayType = GameContext::DisplayType::METALNESS;
	else if (displayType == "matAO")
		m_inModificationGameContext.displayType = GameContext::DisplayType::MAT_AO;
	else if (displayType == "anisoStrength")
		m_inModificationGameContext.displayType = GameContext::DisplayType::ANISO_STRENGTH;
	else if (displayType == "drawId")
		m_inModificationGameContext.displayType = GameContext::DisplayType::DRAW_ID;
	else if (displayType == "trianglesId")
		m_inModificationGameContext.displayType = GameContext::DisplayType::TRIANGLES_ID;
	else if (displayType == "meshletGroup")
		m_inModificationGameContext.displayType = GameContext::DisplayType::MESHLET_GROUP;
	else if (displayType == "meshletCluster")
		m_inModificationGameContext.displayType = GameContext::DisplayType::MESHLET_CLUSTER;
	else if (displayType == "deviationInPixel")
		m_inModificationGameContext.displayType = GameContext::DisplayType::DEVIATION_IN_PIXEL;
	else if (displayType == "lighting")
		m_inModificationGameContext.displayType = GameContext::DisplayType::LIGHTING;
	else if (displayType == "entityIdx")
		m_inModificationGameContext.displayType = GameContext::DisplayType::ENTITY_IDX;
	else if (displayType == "rayTracedWorldDebugAlbedo")
	{
		if (!g_editorConfiguration->getEnableRayTracing())
		{
			Wolf::Debug::sendError("Can't display ray traced debug because ray tracing is not enabled");
		}
		else
		{
			m_inModificationGameContext.displayType = GameContext::DisplayType::RAY_TRACED_WORLD_DEBUG_ALBEDO;
		}
	}
	else if (displayType == "rayTracedWorldDebugInstanceId")
	{
		if (!g_editorConfiguration->getEnableRayTracing())
		{
			Wolf::Debug::sendError("Can't display ray traced debug because ray tracing is not enabled");
		}
		else
		{
			m_inModificationGameContext.displayType = GameContext::DisplayType::RAY_TRACED_WORLD_DEBUG_INSTANCE_ID;
		}
	}
	else if (displayType == "rayTracedWorldDebugPrimitiveId")
	{
		if (!g_editorConfiguration->getEnableRayTracing())
		{
			Wolf::Debug::sendError("Can't display ray traced debug because ray tracing is not enabled");
		}
		else
		{
			m_inModificationGameContext.displayType = GameContext::DisplayType::RAY_TRACED_WORLD_DEBUG_PRIMITIVE_ID;
		}
	}
	else if (displayType == "pathTracing")
	{
		if (!g_editorConfiguration->getEnableRayTracing())
		{
			Wolf::Debug::sendError("Can't display path tracing because ray tracing is not enabled");
		}
		else
		{
			m_inModificationGameContext.displayType = GameContext::DisplayType::PATH_TRACING;
		}
	}
	else if (displayType == "globalIrradiance")
		m_inModificationGameContext.displayType = GameContext::DisplayType::GLOBAL_IRRADIANCE;
	else if (displayType == "lodLevel")
		m_inModificationGameContext.displayType = GameContext::DisplayType::LOD_LEVEL;
	else
		Wolf::Debug::sendError("Unsupported display type: " + displayType);

	m_contextMutex.unlock();
}

void SystemManager::openUIInBrowserJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	if(!Wolf::g_configuration->getUICommands())
		Wolf::Debug::sendWarning("UI Commands are not saved");

	std::ifstream inHTML("UI/UI.html");

	std::filesystem::remove_all("tmp/UI/");
	std::filesystem::create_directories("tmp/UI/");
	std::ofstream outHTML("tmp/UI/UI_dmp.html");

	std::string inLine;
	while (getline(inHTML, inLine))
	{
		outHTML << inLine << "\n";

		if (inLine.find("<body>") != std::string::npos)
		{
			std::erase_if(inLine, isspace);
			if (inLine != "<body>")
				Wolf::Debug::sendError("Body begin declaration is not written on a dedicated line, this behaviour is not supported");

			outHTML << "<script type=\"text/javascript\">\n";
			outHTML << "\twindow.addEventListener('DOMContentLoaded', (event) => {\n";

			outHTML << "if (navigator.userAgent.indexOf('Ultralight') != -1) {\n";
			outHTML << "}\n";
			outHTML << "else {\n";
			outHTML << "document.getElementsByTagName(\"body\")[0].style.backgroundColor = \"#191919\"; \n";

			outHTML << "let script = document.createElement(\"script\");\n";
			outHTML << "script.src = \"./fakeEngine.js\"; \n";
			outHTML << "document.head.appendChild(script); \n";

			for (const std::string& command : m_wolfInstance->getSavedUICommands())
			{
				if (command.find("setCameraPosition") != std::string::npos || command.find("refreshWindowSize") != std::string::npos)
					continue;

				outHTML << "\n// STEP\n";
				outHTML << command << "\n";
			}

			outHTML << "}\n";

			outHTML << "\t});\n";
			outHTML << "</script>";
		}
	}
	outHTML.close();
	inHTML.close();

	std::filesystem::copy("UI/", "tmp/UI/", std::filesystem::copy_options::recursive);

#if defined(_WIN32) || defined(_WIN64)
	system("start tmp/UI/UI_dmp.html");
#elif defined(__linux__)
	system("xdg-open tmp/UI/UI_dmp.html");
#else
	Wolf::Debug::sendCriticalError("Unhandled platform");
#endif
}

void SystemManager::takeScreenshotJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_screenshotRequested = true;
}

ultralight::JSValue SystemManager::getAllComponentTypesJSCallback(const ultralight::JSObject& thisObject,
                                                                  const ultralight::JSArgs& args)
{
	if (m_selectedEntity)
		return { m_componentInstancier->getAllComponentTypes(*m_selectedEntity).c_str() };
	else
		return R"({ "components": [ ] })";
}

void SystemManager::requestEntitySelectionJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_entitySelectionRequested = true;
}

void SystemManager::duplicateEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string previousEntityName = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	const std::string filepath = static_cast<ultralight::String>(args[1].ToString()).utf8().data();

	std::unique_ptr<Wolf::ResourceNonOwner<Entity>> entityToDuplicate;

	std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
	for (Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
	{
		if (entity->getName() == previousEntityName)
		{
			entityToDuplicate.reset(new Wolf::ResourceNonOwner<Entity>(entity.createNonOwnerResource()));
			break;
		}
	}

	if (entityToDuplicate)
	{
		duplicateEntity(*entityToDuplicate, filepath);
	}
	else
	{
		Wolf::Debug::sendError("Entity to duplicate not found");
	}
}

void SystemManager::editAssetJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const std::string resourceIdStr = static_cast<ultralight::String>(args[0].ToString()).utf8().data();
	AssetId resourceId = static_cast<AssetId>(std::stoi(resourceIdStr));

	m_selectedEntity.reset(nullptr);
	Wolf::ResourceNonOwner<Entity> entity = m_assetManager->computeAssetEditor(resourceId);
	m_selectedEntity.reset(new Wolf::ResourceNonOwner<Entity>(entity));

	updateUISelectedEntity();
}

void SystemManager::debugPhysicsCheckboxChangedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	const bool checked = args[0].ToBoolean();
	m_debugPhysics = checked;
}

void SystemManager::onGoToEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	selectEntityByNameJSCallback(thisObject, args);
	goToSelectedEntity();
}

void SystemManager::onRemoveEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	selectEntityByNameJSCallback(thisObject, args);
	m_requestRemoveSelectedEntity = true;
}

void SystemManager::toggleAABBDisplayForSelectedEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_showAABBForSelectedEntity = !m_showAABBForSelectedEntity;
}

ultralight::JSValue SystemManager::isAABBShowedForSelectedEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	return m_showAABBForSelectedEntity ? "true" : "false";
}

void SystemManager::toggleBoundingSphereDisplayForSelectedEntity(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_showBoundingSphereForSelectedEntity = !m_showBoundingSphereForSelectedEntity;
}

ultralight::JSValue SystemManager::isBoundingSphereShowedForSelectedEntityJSCallback(
	const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const
{
	return m_showBoundingSphereForSelectedEntity ? "true" : "false";
}

void SystemManager::reloadEntityUIJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_entityReloadRequested = true;
}

void SystemManager::selectEntity() const
{
	updateUISelectedEntity();
}

void SystemManager::goToEntity(Entity* entity) const
{
	if (entity->hasMeshComponent())
	{
		Wolf::AABB entityAABB = entity->getAABB();
		float entityHeight = entityAABB.getMax().y - entityAABB.getMin().y;

		m_camera->setPosition(entityAABB.getCenter() + glm::vec3(-entityHeight, entityHeight, -entityHeight));
		m_camera->setPhi(-0.645398319f);
		m_camera->setTheta(glm::quarter_pi<float>());
	}
}

void SystemManager::goToSelectedEntity() const
{
	goToEntity(&*(*m_selectedEntity));
}

void SystemManager::removeSelectedEntity()
{
	Wolf::ResourceNonOwner<Entity>* selectedEntity = m_selectedEntity.release();
	m_entityContainer->removeEntity(selectedEntity->operator->());
	delete selectedEntity;

	m_entityChanged = true; // this is a way to reload entity list
}

void SystemManager::updateBeforeFrame()
{
	PROFILE_FUNCTION

	if(!m_loadSceneRequest.empty())
	{
		loadScene();
	}

	if (!m_exportSceneRequest.empty())
	{
		exportScene();
	}

	// Context update
	{
		const uint32_t contextId = Wolf::g_runtimeContext->getCurrentCPUFrameNumber() % Wolf::g_configuration->getMaxCachedFrames();
		if (m_contextMutex.try_lock())
		{
			m_gameContexts[contextId] = m_inModificationGameContext;
			m_contextMutex.unlock();
		}
		else
		{
			m_gameContexts[contextId] = m_gameContexts[(contextId + (Wolf::g_configuration->getMaxCachedFrames() - 1)) % Wolf::g_configuration->getMaxCachedFrames()];
		}
	}

	m_debugRenderingManager->clearBeforeFrame();
	if (m_meshletStreamingTelemetry)
	{
		m_meshletStreamingTelemetry->flushToTracy();
	}

	if (m_requestRemoveSelectedEntity)
	{
		removeSelectedEntity();
		m_requestRemoveSelectedEntity = false;
	}

	m_entityContainer->moveToNextFrame([this](const std::string& componentId)
		{
			return m_componentInstancier->instanciateComponent(componentId);
		});

	m_entityChangedMutex.lock();
	if (m_entityChanged)
	{
		m_wolfInstance->evaluateUserInterfaceScript("resetEntityList()");
		const std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
		for (const Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
		{
			std::string scriptToAddModelToList = "addEntityToList(\"" + entity->getName() + "\", \"" + entity->computeEscapedLoadingPath() + "\", " + (entity->isTransient() ? "true" : "false") + ", ";
			scriptToAddModelToList += (entity->getParentEntity() ? "\"" + entity->getParentEntity()->computeEscapedLoadingPath() + "\"" : "null") + ")";

			m_wolfInstance->evaluateUserInterfaceScript(scriptToAddModelToList);
		}
		m_entityChanged = false;
	}
	m_entityChangedMutex.unlock();

	if (m_entityReloadRequested)
	{
		if (m_selectedEntity)
			updateUISelectedEntity();
		m_entityReloadRequested = false;
	}

	if (m_selectedEntity && (*m_selectedEntity)->hasMeshComponent())
	{
		if (m_showAABBForSelectedEntity)
		{
			m_debugRenderingManager->addAABB((*m_selectedEntity)->getAABB());
		}

		if (m_showBoundingSphereForSelectedEntity)
		{
			Wolf::BoundingSphere boundingSphere = (*m_selectedEntity)->getBoundingSphere();
			m_debugRenderingManager->addWiredSphere(boundingSphere.getCenter(), boundingSphere.getRadius(), glm::vec3(1.0f));
		}
	}

	m_assetManager->updateBeforeFrame();

	std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();

	Wolf::ResourceNonOwner<Wolf::DefaultMeshRenderer> renderList = m_wolfInstance->getDefaultMeshRenderer();
	Wolf::ResourceNonOwner<Wolf::LightManager> lightManager = m_wolfInstance->getLightManager().createNonOwnerResource();
	DebugRenderingManager& debugRenderingManager = *m_debugRenderingManager;

	if (m_debugPhysics)
	{
		m_editorPhysicsManager->addDebugInfo(debugRenderingManager);
	}

	m_wolfInstance->getCameraList().addCameraForThisFrame(m_camera.get(), CommonCameraIndices::CAMERA_IDX_MAIN);
	m_camera->setAspect(m_editorParams->getAspect());
	m_camera->setViewport(m_editorParams->getRenderViewport());

	Wolf::ResourceNonOwner<Wolf::InputHandler> inputHandler = m_wolfInstance->getInputHandler();

	// Select object by click
	if (m_entitySelectionRequested && inputHandler->mouseButtonPressedThisFrame(GLFW_MOUSE_BUTTON_LEFT))
	{
		float currentMousePosX, currentMousePosY;
		inputHandler->getMousePosition(currentMousePosX, currentMousePosY);
		m_renderer->requestPixelId(static_cast<uint32_t>(currentMousePosX), static_cast<uint32_t>(currentMousePosY), [this](uint32_t entityIdx)
		{
			if (entityIdx != -1)
			{
				m_selectedEntity.reset(new Wolf::ResourceNonOwner<Entity>(m_entityContainer->getEntities()[entityIdx].createNonOwnerResource()));
				updateUISelectedEntity();
			}

			m_wolfInstance->evaluateUserInterfaceScript("finishEntitySelection();");
		});

		m_entitySelectionRequested = false;
	}

	m_renderer->update(&*m_wolfInstance);

	m_drawManager->activateCameras(m_wolfInstance->getCameraList());
	m_wolfInstance->addStreamingJob([this]() { m_drawManager->updateStreaming(); });

	Wolf::ResourceNonOwner<DrawManager> drawManager = m_drawManager.createNonOwnerResource();
	Wolf::ResourceNonOwner<EditorPhysicsManager> editorPhysicsManager= m_editorPhysicsManager.createNonOwnerResource();
	const Wolf::Timer& globalTimer = m_wolfInstance->getGlobalTimer();

	// Window drag
	float cursoXPos, cursorYPos;
	inputHandler->getMousePosition(cursoXPos, cursorYPos);

	if (inputHandler->mouseButtonPressedThisFrame(GLFW_MOUSE_BUTTON_LEFT))
	{
		if (cursorYPos < m_editorParams->getRenderOffsetTop())
		{
			m_isDraggingWindow = true;
			inputHandler->getMousePosition(m_lastWindowDraggingX, m_lastWindowDraggingY);
		}
	}

	if (inputHandler->mouseButtonReleasedThisFrame(GLFW_MOUSE_BUTTON_LEFT))
	{
		m_isDraggingWindow = false;
	}

	if (m_isDraggingWindow)
	{
		uint32_t winX, winY;
		m_wolfInstance->getWindowPos(winX, winY);
		m_wolfInstance->setWindowPos(static_cast<float>(winX) + (cursoXPos - m_lastWindowDraggingX), static_cast<float>(winY) + (cursorYPos - m_lastWindowDraggingY));
	}

	uint32_t startRange = 0;
	uint32_t elementCountPerThread = static_cast<uint32_t>(allEntities.size()) / THREAD_COUNT_BEFORE_FRAME;
	for (uint32_t i = 0; i < THREAD_COUNT_BEFORE_FRAME; ++i)
	{
		uint32_t endRange = startRange + elementCountPerThread;
		if (i == THREAD_COUNT_BEFORE_FRAME - 1)
			endRange = static_cast<uint32_t>(allEntities.size());
		m_wolfInstance->addJobBeforeFrame([&allEntities, startRange, endRange, inputHandler, &globalTimer, drawManager, editorPhysicsManager, &debugRenderingManager, lightManager]()
			{
				for (uint32_t entityIdx = startRange; entityIdx < endRange; ++entityIdx)
				{
					allEntities[entityIdx]->updateBeforeFrame(inputHandler, globalTimer, drawManager, editorPhysicsManager);
					allEntities[entityIdx]->addDebugInfo(debugRenderingManager);
					allEntities[entityIdx]->addLightToLightManager(lightManager);
				}
			});

		startRange += elementCountPerThread;
	}

	m_wolfInstance->addJobBeforeFrame([this, renderList]() { m_debugRenderingManager->addMeshesToRenderList(renderList); }, true);

	m_wolfInstance->addJobBeforeFrame([this, &allEntities]()
	{
		if (m_rayTracedWorldBuildNeeded)
		{
			RayTracedWorldManager::RayTracedWorldInfo tlasInfo;

			bool errorEncountered = false;
			for (Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
			{
				if (!entity->getInstancesForRayTracedWorld(tlasInfo.m_instances))
				{
					errorEncountered = true;
					break;
				}
			}

			if (!tlasInfo.m_instances.empty() && !errorEncountered)
			{
				m_rayTracedWorldManager->requestBuild(tlasInfo);
				m_rayTracedWorldBuildNeeded = false;
			}
		}
	}, true);

	m_wolfInstance->updateBeforeFrame();

	if (inputHandler->keyPressedThisFrame(GLFW_KEY_ESCAPE))
	{
		m_isCameraLocked = !m_isCameraLocked;
		m_camera->setLocked(m_isCameraLocked);
	}

	const glm::vec3 cameraPosition = m_camera->getPosition();
	m_wolfInstance->evaluateUserInterfaceScript("setCameraPosition(" + std::to_string(cameraPosition.x) + ", " + std::to_string(cameraPosition.y) + ", " + std::to_string(cameraPosition.z) + ")");

	// Don't reset earlier to avoid displaying all resources warnings to the UI
	if (m_isLoading)
	{
		m_isLoading = false;
	}
}

void SystemManager::loadScene()
{
	m_isLoading = true;
	m_wolfInstance->waitIdle();

	m_wolfInstance->getDefaultMeshRenderer()->clear();
	m_wolfInstance->getInstanceMeshRenderer()->clear();
	m_debugRenderingManager->clearBeforeFrame();

	m_selectedEntity.reset(nullptr);
	m_entityContainer->clear();

	m_drawManager->clear();

	m_wolfInstance->evaluateUserInterfaceScript("resetEntityList()");
	m_wolfInstance->evaluateUserInterfaceScript("resetSelectedEntity()");

	addFakeEntities();

	Wolf::JSONReader jsonReader(Wolf::JSONReader::FileReadInfo { m_configuration->computeFullPathFromLocalPath(m_loadSceneRequest) });

	const std::string& sceneName = jsonReader.getRoot()->getPropertyString("sceneName");
	m_inModificationGameContext.currentSceneName = sceneName;

	// Camera
	if (Wolf::JSONReader::JSONObjectInterface* cameraObject = jsonReader.getRoot()->getPropertyObject("defaultCamera"))
	{
		float posX = cameraObject->getPropertyFloat("posX");
		float posY = cameraObject->getPropertyFloat("posY");
		float posZ = cameraObject->getPropertyFloat("posZ");

		float phi = cameraObject->getPropertyFloat("phi");
		float theta = cameraObject->getPropertyFloat("theta");

		m_camera->setPosition(glm::vec3(posX, posY, posZ));
		m_camera->setPhi(phi);
		m_camera->setTheta(theta);
	}

	// Assets
	Wolf::JSONReader::JSONObjectInterface* assetsObject = jsonReader.getRoot()->getPropertyObject("assets");

	uint32_t externalScenesCount = assetsObject->getArraySize("externalScenes");
	for (uint32_t externalSceneIdx = 0; externalSceneIdx < externalScenesCount; externalSceneIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* externalSceneObject = assetsObject->getArrayObjectItem("externalScenes", externalSceneIdx);
		const std::string& externalSceneLoadingPath = externalSceneObject->getPropertyString("loadingPath");

		m_assetManager->addExternalScene(externalSceneLoadingPath);
	}
	m_assetManager->updateBeforeFrame();

	uint32_t imageCount = assetsObject->getArraySize("images");
	for (uint32_t imageIdx = 0; imageIdx < imageCount; imageIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* imageObject = assetsObject->getArrayObjectItem("images", imageIdx);
		const std::string& imageLoadingPath = imageObject->getPropertyString("loadingPath");

		m_assetManager->addImage(imageLoadingPath);
	}

	uint32_t textureSetCount = assetsObject->getArraySize("textureSets");
	for (uint32_t textureSetIdx = 0; textureSetIdx < textureSetCount; textureSetIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* textureSetObject = assetsObject->getArrayObjectItem("textureSets", textureSetIdx);
		const std::string& textureSetLoadingPath = textureSetObject->getPropertyString("loadingPath");

		m_assetManager->addTextureSet(textureSetLoadingPath);
	}

	uint32_t materialCount = assetsObject->getArraySize("materials");
	for (uint32_t materialIdx = 0; materialIdx < materialCount; materialIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* materialObject = assetsObject->getArrayObjectItem("materials", materialIdx);
		const std::string& materialLoadingPath = materialObject->getPropertyString("loadingPath");

		m_assetManager->addMaterial(materialLoadingPath);
	}

	uint32_t particleCount = assetsObject->getArraySize("particles");
	for (uint32_t particleIdx = 0; particleIdx < particleCount; particleIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* particleObject = assetsObject->getArrayObjectItem("particles", particleIdx);
		const std::string& particleLoadingPath = particleObject->getPropertyString("loadingPath");

		m_assetManager->addParticle(particleLoadingPath);
	}

	m_assetManager->updateBeforeFrame();

	// Entities
	const uint32_t entityCount = static_cast<uint32_t>(jsonReader.getRoot()->getPropertyFloat("entityCount"));
	for(uint32_t entityIdx = 0; entityIdx < entityCount; entityIdx++)
	{
		Wolf::JSONReader::JSONObjectInterface* entityObject = jsonReader.getRoot()->getArrayObjectItem("entities", entityIdx);

		const std::string& entityLoadingPath = entityObject->getPropertyString("loadingPath");
		std::string deduplicatedLoadingPath;
		bool ignoreNextCharacter = false;
		for (const char character : entityLoadingPath)
		{
			if (ignoreNextCharacter)
			{
				ignoreNextCharacter = false;
				continue;
			}

			if (character == '\\')
			{
				deduplicatedLoadingPath += '/';
				ignoreNextCharacter = true;
			}
			else
			{
				deduplicatedLoadingPath += character;
			}
		}

		addEntity(deduplicatedLoadingPath);
	}

	m_wolfInstance->evaluateUserInterfaceScript("setSceneName(\"" + sceneName + "\")");
	m_currentSceneName = sceneName;
	m_currentSceneJSON = m_loadSceneRequest;

	m_loadSceneRequest.clear();
}

Entity* SystemManager::addEntity(const std::string& filePath, const std::string& parentFilePath, bool immediate)
{
	Entity* newEntity = new Entity(filePath, [this](Entity*)
		{
			m_entityChangedMutex.lock();
			m_entityChanged = true;
			m_entityChangedMutex.unlock();
		},
		[this](Entity*)
		{
			if (g_editorConfiguration->getEnableRayTracing())
			{
				m_rayTracedWorldBuildNeeded = true;
			}
		},
		m_getEntityFromLoadingPathCallback);
	m_entityContainer->addEntity(newEntity);

	Wolf::NullableResourceNonOwner<Entity> parentEntity;
	if (!parentFilePath.empty())
	{
		std::vector<Wolf::ResourceUniqueOwner<Entity>>& allEntities = m_entityContainer->getEntities();
		for (Wolf::ResourceUniqueOwner<Entity>& entity : allEntities)
		{
			if(entity->getLoadingPath() == parentFilePath)
			{
				parentEntity = entity.createNonOwnerResource();
				break;
			}
		}

		if (parentEntity)
		{
			newEntity->setParent(parentEntity);
		}
	}

	std::string scriptToAddModelToList = "addEntityToList(\"" + newEntity->getName() + "\", \"" + newEntity->computeEscapedLoadingPath() + "\", false, ";
	scriptToAddModelToList += (parentEntity ? "\"" + parentEntity->computeEscapedLoadingPath() + "\"" : "null") + ")";
	m_wolfInstance->evaluateUserInterfaceScript(scriptToAddModelToList);

	if (g_editorConfiguration->getEnableRayTracing())
	{
		m_rayTracedWorldBuildNeeded = true;
	}

	if (immediate)
	{
		m_entityContainer->moveToNextFrame([this](const std::string& componentId)
		{
			return m_componentInstancier->instanciateComponent(componentId);
		});
	}

	return newEntity;
}

Wolf::NullableResourceNonOwner<Entity> SystemManager::getEntityFromLoadingPath(const std::string& loadingPath)
{
	return m_getEntityFromLoadingPathCallback(loadingPath);
}

void SystemManager::duplicateEntity(const Wolf::ResourceNonOwner<Entity>& entityToDuplicate, const std::string& filePath)
{
	std::filesystem::copy(m_configuration->computeFullPathFromLocalPath(entityToDuplicate->getLoadingPath()), m_configuration->computeFullPathFromLocalPath(filePath));
	Entity* newEntity = addEntity(filePath);
	newEntity->setName(entityToDuplicate->getName() + " - Copy");
}

void SystemManager::addComponent(const std::string& componentId)
{
	if (!m_selectedEntity)
	{
		Wolf::Debug::sendError("No entity selected, can't add component");
		return;
	}
		
	(*m_selectedEntity)->addComponent(m_componentInstancier->instanciateComponent(componentId));
	updateUISelectedEntity();
}

void SystemManager::addFakeEntities()
{
	GraphicSettingsFakeEntity* graphicSettingsFakeEntity = new GraphicSettingsFakeEntity(m_renderer.createNonOwnerResource<RenderingPipelineInterface>(), this);
	m_entityContainer->addEntity(graphicSettingsFakeEntity);
	m_wolfInstance->evaluateUserInterfaceScript("addEntityToList(\"" + graphicSettingsFakeEntity->getName() + "\", \"" + graphicSettingsFakeEntity->computeEscapedLoadingPath() + "\", true)");

	AIChatFakeEntity* geminiFakeEntity = new AIChatFakeEntity(this);
	m_entityContainer->addEntity(geminiFakeEntity);
	m_wolfInstance->evaluateUserInterfaceScript("addEntityToList(\"" + geminiFakeEntity->getName() + "\", \"" + geminiFakeEntity->computeEscapedLoadingPath() + "\", true)");
}

void SystemManager::updateUISelectedEntity() const
{
	(*m_selectedEntity)->activateParams();
	std::string jsonParams;
	(*m_selectedEntity)->fillJSONForParams(jsonParams);

	std::string jsFunctionCall = "setNewParams(\"";
	std::string escapedJSON;
	for (const char character : jsonParams)
	{
		if (character == '\\')
			escapedJSON += R"(\\\\)";
		else if (character == '\"')
			escapedJSON += "\\\"";
		else if (character == '\n')
			continue;
		else if (character == '\t')
			escapedJSON += ' ';
		else
			escapedJSON += character;
	}
	jsFunctionCall += escapedJSON;
	jsFunctionCall += "\")";
	m_wolfInstance->evaluateUserInterfaceScript(jsFunctionCall);
	m_wolfInstance->evaluateUserInterfaceScript("refreshWindowSize()");
}

void SystemManager::exportScene()
{
	sol::state luaState;

	luaState.open_libraries(
		sol::lib::base,
		sol::lib::package,
		sol::lib::table,
		sol::lib::string,
		sol::lib::io,
		sol::lib::debug
	);

	luaState.set_function("getSceneName", [this]{ return m_currentSceneName; });
	luaState.set_function("getEntityCount", [this] { return m_entityContainer->getEntities().size(); });
	luaState.set_function("getEntity", [this] (uint32_t entityIdx) { return &*m_entityContainer->getEntities()[entityIdx]; });
	luaState.new_usertype<Entity>("Entity",
		"getName", [](const Entity& self) { return self.getName(); },
		"hasStaticMeshComponent", [](const Entity& self) { return self.hasComponent(StaticMesh::ID); },
		"getStaticMeshComponent", [](Entity& self) { return &*self.getComponent<StaticMesh>(); }
	);
	luaState.new_usertype<StaticMesh>("StaticMesh",
		"getMeshAssetId", [](const StaticMesh& self) { return self.getAssetId(); },
		"getTransform", [](const StaticMesh& self) { return self.getTransform(); },
		"getMaterialAssetId", [](const StaticMesh& self) { return self.getMaterialAssetId(); }
	);

	auto log = luaState.create_table("Log");
	log.set_function("info", [](const std::string& msg) { Wolf::Debug::sendInfo(msg); });
	log.set_function("error", [](const std::string& msg) { Wolf::Debug::sendError(msg); });

	m_assetManager->addScriptCallbacks(luaState);
	BinaryWriter::addScriptCallbacks(luaState);

	luaState.script_file(m_exportSceneRequest);

	m_exportSceneRequest = "";
}

void SystemManager::closeWindowJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_wolfInstance->closeWindow();
}

void SystemManager::minifyWindowJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args)
{
	m_wolfInstance->minifyWindow();
}
