#pragma once

#include <FirstPersonCamera.h>
#include <WolfEngine.h>

#include "ComponentInstancier.h"
#include "DebugRenderingManager.h"
#include "EditorConfiguration.h"
#include "EditorParams.h"
#include "EntityContainer.h"
#include "GameContext.h"
#include "RayTracedWorldManager.h"
#include "RenderingPipeline.h"
#include "AssetManager.h"
#include "EditorGPUDataTransfersManager.h"
#include "MeshletStreamingTelemetry.h"

class SystemManager
{
public:
	SystemManager();
	void run();

	[[nodiscard]] GameContext& getInModificationGameContext() { return m_inModificationGameContext; }
	[[nodiscard]] Wolf::ResourceNonOwner<Wolf::WolfEngine> getWolfInstance() const { return m_wolfInstance.createNonOwnerResource(); }
	[[nodiscard]] Wolf::ResourceNonOwner<AssetManager> getAssetManager() const { return m_assetManager.createNonOwnerResource(); }
	[[nodiscard]] Wolf::ResourceNonOwner<ComponentInstancier> getComponentInstancier() const { return m_componentInstancier.createNonOwnerResource(); }

	Entity* addEntity(const std::string& filePath, const std::string& parentFilePath = "", bool immediate = false);
	Wolf::NullableResourceNonOwner<Entity> getEntityFromLoadingPath(const std::string& loadingPath);

private:
	static constexpr uint32_t THREAD_COUNT_BEFORE_FRAME = 6;
	void createWolfInstance();
	void createRenderer();
	void updateBeforeFrame();

	void loadScene();
	void duplicateEntity(const Wolf::ResourceNonOwner<Entity>& entityToDuplicate, const std::string& filePath);
	void addComponent(const std::string& componentId);

	void addFakeEntities();

	void debugCallback(Wolf::Debug::Severity severity, Wolf::Debug::Type type, const std::string& message) const;
	void bindUltralightCallbacks(ultralight::JSObject& jsObject);
	void resizeCallback(uint32_t width, uint32_t height) const;

	void forceCustomViewForMesh(const std::string& loadingPath);
	void removeCustomView();

	void exportScene();

	// JS callbacks
	void closeWindowJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void minifyWindowJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getFrameRateJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getVRAMAllocatedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getVRAMRequestedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getUniqueTriangleRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalTriangleRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalInstanceRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalTriangleRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalTriangleOutOfScreenCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalTriangleTooSmallCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getMeshletRegisteredCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getTotalMeshletRenderedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getMeshletTooDetailedCountJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getCurrentMaxDeviationInPixelJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getAllowedMaxDeviationInPixelJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void openVRAMTrackingPageJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void openSystemRAMTrackingPageJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue pickFileJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue pickFolderJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	ultralight::JSValue getRenderHeightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	ultralight::JSValue getRenderWidthJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	ultralight::JSValue getRenderOffsetRightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	ultralight::JSValue getRenderOffsetLeftJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	void setRenderOffsetLeftJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void setRenderOffsetRightJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void setRenderOffsetBotJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void addEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void addComponentJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void selectEntityByNameJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void saveSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void loadSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void exportSceneJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void createAssetJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void displayTypeSelectChangedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void openUIInBrowserJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void takeScreenshotJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue getAllComponentTypesJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void requestEntitySelectionJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void disableEntityPickingJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void duplicateEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void editAssetJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void debugPhysicsCheckboxChangedJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void onGoToEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void onRemoveEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	void toggleAABBDisplayForSelectedEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue isAABBShowedForSelectedEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	void toggleBoundingSphereDisplayForSelectedEntity(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);
	ultralight::JSValue isBoundingSphereShowedForSelectedEntityJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args) const;
	void reloadEntityUIJSCallback(const ultralight::JSObject& thisObject, const ultralight::JSArgs& args);

	void selectEntity() const;
	void goToEntity(Entity* entity) const;
	void goToSelectedEntity() const;
	void removeSelectedEntity();
	void updateUISelectedEntity() const;

	Wolf::ResourceUniqueOwner<EditorGPUDataTransfersManager> m_editorPushDataToGPU; // Needs to be deleted after wolf instance
	Wolf::ResourceUniqueOwner<Wolf::WolfEngine> m_wolfInstance;
	Wolf::ResourceUniqueOwner<RayTracedWorldManager> m_rayTracedWorldManager; // Needs to be deleted after renderer
	Wolf::ResourceUniqueOwner<EditorConfiguration> m_configuration; // Needs to be deleted after asset manager
	Wolf::ResourceUniqueOwner<AssetManager> m_assetManager; // Needs to be deleted after renderer
	Wolf::ResourceUniqueOwner<RenderingPipeline> m_renderer;
	Wolf::NullableResourceNonOwner<Wolf::BufferPoolInterface> m_bufferPoolInterface;
	Wolf::ResourceUniqueOwner<MeshletStreamingTelemetry> m_meshletStreamingTelemetry;

	/* FPS counter */
	uint32_t m_currentFramesAccumulated = 0;
	uint32_t m_stableFPS = 0;
	std::chrono::steady_clock::time_point m_startTimeFPSCounter = std::chrono::steady_clock::now();

	/* Window dragging */
	float m_lastWindowDraggingX, m_lastWindowDraggingY;
	bool m_isDraggingWindow = false;

	std::string m_currentSceneName = "Unknown scene";
	std::string m_currentSceneJSON = "";

	GameContext m_inModificationGameContext;
	std::mutex m_contextMutex;
	std::vector<GameContext> m_gameContexts;
	bool m_entitySelectionRequested = false;
	Wolf::ResourceUniqueOwner<EntityContainer> m_entityContainer;
	Wolf::ResourceUniqueOwner<ComponentInstancier> m_componentInstancier;
	std::unique_ptr<Wolf::FirstPersonCamera> m_camera;
	Wolf::ResourceUniqueOwner<DrawManager> m_drawManager;
	bool m_rayTracedWorldBuildNeeded = false;
	Wolf::ResourceUniqueOwner<EditorPhysicsManager> m_editorPhysicsManager;

	std::unique_ptr<EditorParams> m_editorParams;

	std::function<Wolf::NullableResourceNonOwner<Entity>(const std::string&)> m_getEntityFromLoadingPathCallback;
	std::unique_ptr<Wolf::ResourceNonOwner<Entity>> m_selectedEntity;
	std::mutex m_entityChangedMutex;
	bool m_entityChanged = false;
	bool m_entityReloadRequested = false;
	bool m_isCameraLocked = true;
	bool m_debugPhysics = false;
	bool m_showAABBForSelectedEntity = false;
	bool m_showBoundingSphereForSelectedEntity = false;
	bool m_requestRemoveSelectedEntity = false;

	Wolf::ResourceUniqueOwner<DebugRenderingManager> m_debugRenderingManager;

	std::string m_loadSceneRequest;
	bool m_isLoading = false;
	bool m_screenshotRequested = false;

	std::string m_exportSceneRequest;

	Wolf::ResourceUniqueOwner<Entity> m_temporaryEntityForThumbnailSetup;
	glm::vec3 m_positionBeforeCustomView;
	float m_phiBeforeCustomView = 0.0f;
	float m_thetaBeforeCustomView = 0.0f;
};
