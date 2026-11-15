#include "HotReload/EditorHotReloadHost.h"

#include <cstdlib>
#include <string>
#include <utility>

namespace World::Editor
{
	namespace
	{
		bool TextureHotReloadEnabled()
		{
			static const bool enabled = []
			{
				const char* value = std::getenv("WLD_TEXTURE_HOTRELOAD");
				return !(value != nullptr && *value != '\0' && std::string(value) == "0");
			}();
			return enabled;
		}

		bool ModelHotReloadEnabled()
		{
			static const bool enabled = []
			{
				const char* value = std::getenv("WLD_MODEL_HOTRELOAD");
				return !(value != nullptr && *value != '\0' && std::string(value) == "0");
			}();
			return enabled;
		}
	}

	EditorHotReloadHost::~EditorHotReloadHost()
	{
		Shutdown();
	}

	void EditorHotReloadHost::Poll(bool assetHotReloadEnabled, double deltaSeconds)
	{
		m_EngineShaderHotReload.Poll(deltaSeconds);
		if (!assetHotReloadEnabled)
			return;
		if (TextureHotReloadEnabled())
			m_TextureImportWatch.Poll(deltaSeconds);
		if (ModelHotReloadEnabled())
			m_ModelImportWatch.Poll(deltaSeconds);
	}

	void EditorHotReloadHost::Pump(bool assetHotReloadEnabled)
	{
		if (!assetHotReloadEnabled)
			return;
		m_ShaderHotReload.Pump();
		if (TextureHotReloadEnabled())
			m_TextureImportWatch.Pump();
		if (ModelHotReloadEnabled())
			m_ModelImportWatch.Pump();
	}

	void EditorHotReloadHost::Shutdown()
	{
		m_ShaderHotReload.Shutdown();
		m_EngineShaderHotReload.Shutdown();
		m_TextureImportWatch.Shutdown();
		m_ModelImportWatch.Shutdown();
	}

	void EditorHotReloadHost::EnqueueShader(const std::string& logicalPath)
	{
		m_ShaderHotReload.Enqueue(logicalPath);
	}

	void EditorHotReloadHost::SetModelSkipProbe(ModelImportWatch::SkipProbe probe)
	{
		m_ModelImportWatch.SetSkipProbe(std::move(probe));
	}

	std::size_t EditorHotReloadHost::WatchedTextureAssets() const
	{
		return m_TextureImportWatch.WatchedAssetCount();
	}

	std::size_t EditorHotReloadHost::WatchedModelAssets() const
	{
		return m_ModelImportWatch.WatchedModelCount();
	}
}
