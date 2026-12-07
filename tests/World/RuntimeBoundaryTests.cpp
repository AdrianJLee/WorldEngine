#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Core/Window.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
		{
			std::cerr << "[FAIL] Line " << line << ": " << expression << std::endl;
			throw std::runtime_error(std::string("Assertion failed at line ") + std::to_string(line) + ": " + expression);
		}
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void TestHostEnvironmentContract()
	{
		std::cout << "[Test] 1. Host Environment Mode Contract..." << std::endl;

		EngineEnvironment::SetHostMode(EngineHostMode::Editor);
		CHECK(EngineEnvironment::IsEditor());
		CHECK(!EngineEnvironment::IsRuntime());
		CHECK(!EngineEnvironment::IsPackaged());
		CHECK(!EngineEnvironment::IsPureGameRuntime());
		CHECK(EngineEnvironment::GetHostModeName() == "Editor");

		EngineEnvironment::SetHostMode(EngineHostMode::Runtime);
		CHECK(!EngineEnvironment::IsEditor());
		CHECK(EngineEnvironment::IsRuntime());
		CHECK(!EngineEnvironment::IsPackaged());
		CHECK(EngineEnvironment::IsPureGameRuntime());
		CHECK(EngineEnvironment::GetHostModeName() == "Runtime");

		EngineEnvironment::SetHostMode(EngineHostMode::Packaged);
		CHECK(!EngineEnvironment::IsEditor());
		CHECK(!EngineEnvironment::IsRuntime());
		CHECK(EngineEnvironment::IsPackaged());
		CHECK(EngineEnvironment::IsPureGameRuntime());
		CHECK(EngineEnvironment::GetHostModeName() == "Packaged");

		EngineEnvironment::SetHostMode(EngineHostMode::Headless);
		CHECK(EngineEnvironment::IsHeadless());
		CHECK(!EngineEnvironment::IsPureGameRuntime());
		CHECK(EngineEnvironment::GetHostModeName() == "Headless");

		EngineEnvironment::SetHostMode(EngineHostMode::Tool);
		CHECK(EngineEnvironment::IsTool());
		CHECK(EngineEnvironment::GetHostModeName() == "Tool");
	}

	void TestEditorOnlyComponentHierarchy()
	{
		std::cout << "[Test] 2. EditorOnlyComponent and Hierarchy Cascade..." << std::endl;

		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity parent = Entity::CreateEntity(scene.get(), "DebugMarkerParent");
		Entity child = Entity::CreateEntity(scene.get(), "DebugMarkerChild");

		Hierarchy::SetParent(scene->GetRegistry(), child, parent);

		CHECK(!parent.IsEditorOnly());
		CHECK(!child.IsEditorOnly());

		auto& comp = parent.AddComponent<EditorOnlyComponent>();
		comp.IncludeChildren = 1;

		CHECK(parent.IsEditorOnly());
		CHECK(child.IsEditorOnly());

		comp.IncludeChildren = 0;
		CHECK(parent.IsEditorOnly());
		CHECK(!child.IsEditorOnly());

		parent.RemoveComponent<EditorOnlyComponent>();
		CHECK(!parent.IsEditorOnly());
		CHECK(!child.IsEditorOnly());
	}

	void TestSceneRendererOptionsDefaults()
	{
		std::cout << "[Test] 3. SceneRendererOptions Safe Defaults..." << std::endl;

		SceneRendererOptions options;
		CHECK(!options.ShowGrid);
		CHECK(!options.ShowDebugColliders);
		CHECK(!options.ShowDebugLights);
		CHECK(!options.ShowSelectionOutline);
		CHECK(!options.ShowNavMesh);
		CHECK(!options.ShowEditorWireframes);
		CHECK(!options.ShowAllColliders);
		CHECK(!options.ShowAllLights);
		CHECK(!options.ShowAllAudio);
		CHECK(!options.ShowLocalWindAll);
		CHECK(!options.ShowWorldPartition);
		CHECK(!options.ShowOctreeBounds);
		CHECK(!options.ShowMeshletClusters);
		CHECK(!options.ShowPhysicsDebug);
	}

	void TestLevelCookerEditorOnlyStripping()
	{
		std::cout << "[Test] 4. LevelCooker Stripping Gate..." << std::endl;

		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity gameplayEnt = Entity::CreateEntity(scene.get(), "NormalGameplayEntity");
		gameplayEnt.AddComponent<TransformComponent>().Location = { 5.0f, 0.0f, 5.0f };

		Entity editorOnlyEnt = Entity::CreateEntity(scene.get(), "EditorHelperEntity");
		editorOnlyEnt.AddComponent<TransformComponent>().Location = { 10.0f, 0.0f, 10.0f };
		editorOnlyEnt.AddComponent<EditorOnlyComponent>();

		Level::LevelPackage package;
		package.CaptureFromScene(*scene, "TestLevel", 64);
		CHECK(package.GetEntityCount() == 2);

		const std::filesystem::path tempOutputDir = std::filesystem::temp_directory_path() / "we_test_cooked_boundary";
		std::error_code ec;
		std::filesystem::remove_all(tempOutputDir, ec);

		Level::CookSettings settings;
		settings.GridCellSize = 64;
		const Level::CookResult cookResult = Level::LevelCooker::CookPackage(package, tempOutputDir, settings);

		CHECK(cookResult.Success);
		CHECK(cookResult.TotalEntitiesCooked == 1);

		std::filesystem::remove_all(tempOutputDir, ec);
	}

	void TestSceneSerializerEditorOnlyDefense()
	{
		std::cout << "[Test] 5. SceneSerializer Deserialization Defense in Pure Runtime..." << std::endl;

		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		const std::string docWithEditorOnly = R"(
Entities:
  - World::TagComponent:
      Tag: "EditorOnlyNPC"
    World::UUIDComponent:
      ID: { m_UUID: 1234567890 }
    World::TransformComponent:
      Location: [0, 0, 0]
      Rotation: [0, 0, 0]
      Scale: [1, 1, 1]
    World::EditorOnlyComponent:
      IncludeChildren: 1
)";

		EngineEnvironment::SetHostMode(EngineHostMode::Editor);
		std::string err;
		size_t appliedInEditor = SceneSerializer::AppendEntityYaml(*scene, docWithEditorOnly, &err);
		CHECK(appliedInEditor == 1);
		CHECK(scene->GetRegistry().view<TagComponent>().size() == 1);

		EngineEnvironment::SetHostMode(EngineHostMode::Packaged);
		Ref<Scene> runtimeScene = CreateRef<Scene>(context);
		size_t appliedInRuntime = SceneSerializer::AppendEntityYaml(*runtimeScene, docWithEditorOnly, &err);
		CHECK(appliedInRuntime == 0);
		CHECK(runtimeScene->GetRegistry().view<TagComponent>().size() == 0);

		EngineEnvironment::SetHostMode(EngineHostMode::Editor);
	}

	void TestCursorPolicyContract()
	{
		std::cout << "[Test] 6. Cursor Policy Contract..." << std::endl;

		class DummyWindow : public Window
		{
		public:
			DummyWindow() : m_Locked(false), m_Visible(true) {}
			void OnUpdate() override {}
			uint32_t GetWidth() const override { return 1280; }
			uint32_t GetHeight() const override { return 720; }
			void SetEventCallback(const EventCallbackFn& callback) override { (void)callback; }
			void SetVsync(bool enabled) override { (void)enabled; }
			bool IsVsync() const override { return true; }
			void* GetNativeWindow() const override { return nullptr; }
			void MakeCurrent() override {}
			void SwapBuffers() override {}
			void SetPosition(int, int) override {}
			void GetPosition(int* x, int* y) const override { if (x) *x = 0; if (y) *y = 0; }
			void SetSize(uint32_t, uint32_t) override {}
			bool ShouldClose() const override { return false; }
			void SetShouldClose(bool) override {}
			void Focus() override {}
			void SetVisible(bool) override {}
			void BeginSystemDrag() override {}
			void SetFrameless(bool) override {}
			bool IsFrameless() const override { return false; }
			void Minimize() override {}
			void MaximizeOrRestore() override {}
			bool IsMaximized() const override { return false; }

			void SetCursorLocked(bool locked) override
			{
				m_Locked = locked;
				m_Visible = !locked;
			}
			bool IsCursorLocked() const override { return m_Locked; }
			void SetCursorVisible(bool visible) override { m_Visible = visible; }
			bool IsCursorVisible() const override { return m_Visible; }
		private:
			bool m_Locked;
			bool m_Visible;
		};

		DummyWindow win;
		CHECK(!win.IsCursorLocked());
		CHECK(win.IsCursorVisible());

		win.SetCursorLocked(true);
		CHECK(win.IsCursorLocked());
		CHECK(!win.IsCursorVisible());

		win.SetCursorLocked(false);
		CHECK(!win.IsCursorLocked());
		CHECK(win.IsCursorVisible());

		win.SetCursorVisible(false);
		CHECK(!win.IsCursorVisible());
		win.SetCursorVisible(true);
		CHECK(win.IsCursorVisible());
	}
}

int main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	try
	{
		TestHostEnvironmentContract();
		TestEditorOnlyComponentHierarchy();
		TestSceneRendererOptionsDefaults();
		TestLevelCookerEditorOnlyStripping();
		TestSceneSerializerEditorOnlyDefense();
		TestCursorPolicyContract();

		std::cout << "[SUCCESS] All RuntimeBoundaryTests passed successfully!" << std::endl;
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << "[FATAL] Test exception: " << e.what() << std::endl;
		return 1;
	}
}
