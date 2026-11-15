#pragma once
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	class WLD_API SceneSerializer
	{
	public:
		SceneSerializer(const Ref<Scene>& scene);
		bool Serialize(const std::string& filepath);
		bool Deserialize(const std::string& filepath);

		static bool SerializeEntityDocument(const Entity& entity, const std::filesystem::path& filepath,
			std::string* error = nullptr);

		static bool SerializeEntityDocumentToYaml(const Entity& entity, std::string* outYaml,
			std::string* error = nullptr);

		static size_t AppendEntityDocument(Scene& scene, const std::filesystem::path& filepath,
			std::string* error = nullptr);

		static size_t AppendEntityYaml(Scene& scene, const std::string& documentYaml,
			std::string* error = nullptr);

		static size_t AppendEntityDocuments(Scene& scene, const std::vector<std::string>& documents,
			const std::vector<uint8_t>* skip = nullptr, std::vector<Entity>* outApplied = nullptr,
			std::string* error = nullptr);

		//
		static size_t MergeEntityDocuments(Scene& scene, const std::vector<std::string>& documents,
			bool overwriteExisting = true, std::string* error = nullptr);

		static bool ReadPrefabBlock(const std::string& documentYaml,
			Gameplay::PendingPrefabInstanceRecord* out);

		static void FinalizeEntityImport(Scene& scene);

		bool SerializeRuntime(const std::string& filepath);
		bool DeserializeRuntime(const std::string& filepath);

		const std::string& GetLastError() const { return m_LastError; }

	private:
		Ref<Scene> m_Scene;
		std::string m_LastError;
	};
}
