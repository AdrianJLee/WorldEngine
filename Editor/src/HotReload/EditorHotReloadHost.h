#pragma once

#include "Asset/ModelImportWatch.h"
#include "Integrations/EngineShaderHotReload.h"
#include "Integrations/ShaderHotReload.h"
#include "Texture/TextureImportWatch.h"

#include <cstddef>
#include <string>

namespace World::Editor
{
	//
	class EditorHotReloadHost
	{
	public:
		EditorHotReloadHost() = default;
		~EditorHotReloadHost();

		EditorHotReloadHost(const EditorHotReloadHost&) = delete;
		EditorHotReloadHost& operator=(const EditorHotReloadHost&) = delete;

		void Poll(bool assetHotReloadEnabled, double deltaSeconds);
		void Pump(bool assetHotReloadEnabled);
		void Shutdown();
		void EnqueueShader(const std::string& logicalPath);

		void SetModelSkipProbe(ModelImportWatch::SkipProbe probe);

		std::size_t WatchedTextureAssets() const;
		std::size_t WatchedModelAssets() const;

	private:
		ShaderHotReload m_ShaderHotReload;
		EngineShaderHotReload m_EngineShaderHotReload;
		TextureImportWatch m_TextureImportWatch;
		ModelImportWatch m_ModelImportWatch;
	};
}
