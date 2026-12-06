#include "App/EditorLayer.h"
#include "Core/EditorCooker.h"
#include "Core/EditorPreferences.h"
#include "Core/EditorResources.h"
#include "App/EditorStartup.h"
#include "Integrations/VisualStudioAutomation.h"
#include "Project/ProjectLauncher.h"
#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Vfs/DirectoryProvider.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/ModelInstance.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Modules/GameModuleHost.h"
#include "World/Modules/GameModuleReload.h"
#include "World/Plugins/PluginManager.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/MeshletBuilder.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Foliage/Foliage.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiJson.h"
#include <filesystem>
#include <fstream>
#include <set>
#include <shellapi.h>
#include <stdexcept>
#include <chrono>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>
#include "World/Events/MouseEvent.h"
namespace World
{
namespace EditorLayerDetail {}
using namespace EditorLayerDetail;
	namespace EditorLayerDetail
	{
		struct LayerTiming
		{
			bool Enabled = false;
			double Update = 0, SceneTick = 0, SceneRender = 0, UiFrame = 0, Begin = 0, Shell = 0, WuiRender = 0;
			uint32_t Frames = 0;
		};
LayerTiming& LayerTimingState();

double LayerTimingNowMs();


		struct LayerTimingScope
		{
			explicit LayerTimingScope(double& sink) : m_Sink(&sink), m_Start(0.0)
			{
				if (LayerTimingState().Enabled)
					m_Start = LayerTimingNowMs();
			}
			~LayerTimingScope()
			{
				if (m_Sink && LayerTimingState().Enabled)
					*m_Sink += LayerTimingNowMs() - m_Start;
			}
			double* m_Sink;
			double m_Start;
		};
void LayerTimingFlush();

bool IsModelPreviewPanelOpen(const EditorShell& shell, const std::string& assetLogical);

bool AssetHotReloadEnabled();

bool LoadGameModuleForEditor(WorldContext& context, std::string* error);


		//
		// Viewport pan cursor tracking with 1:1 delta response.
		//
		//
		constexpr float kPanUnitsPerViewportHeight = 1.0f;
bool PanTraceEnabled();

std::string JsonEscape(const std::string& text);

	}

	namespace EditorLayerDetail
	{
uint32_t CountPrefabSubtreeEntities(const Scene& scene, entt::entity root);

entt::entity OwningPrefabInstanceRoot(const Scene& scene, entt::entity entity);

	}

	namespace EditorLayerDetail
	{
const std::filesystem::path& VisualStudioDevenvPath();

	}


}
