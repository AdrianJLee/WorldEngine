#include "WUI/Panels/SettingsPanel.h"
#include "WUI/Panels/ReadoutPanels.h"
#include "Core/EditorPreferences.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Shell/SettingsUi.h"
#include "World/Ai/ProjectPackager.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"
#include "World/Audio/AudioSettings.h"
#include "World/Audio/AudioSystem.h"
#include "World/Command/CommandHistory.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Gameplay/Framework/InputSource.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Level/Runtime/LevelStreamingRuntime.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavMesh.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Profiling/MemoryTrack.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Gameplay/Framework/TimerSystem.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SelectionFilter.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Settings/SettingsRegistry.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiHost.h"
#include "World/Utils/Paths.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiScriptedInput.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	namespace fs = std::filesystem;
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool Near(float a, float b, float eps = 1e-3f)
	{
		return std::fabs(a - b) <= eps;
	}

	fs::path TempRoot(const char* name)
	{
		const fs::path root = fs::temp_directory_path() / name;
		std::error_code ec;
		fs::remove_all(root, ec);
		fs::create_directories(root, ec);
		return root;
	}

	void WriteText(const fs::path& path, const std::string& text)
	{
		std::error_code ec;
		fs::create_directories(path.parent_path(), ec);
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		CHECK(static_cast<bool>(stream));
		stream << text;
	}

	std::string ReadText(const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		CHECK(static_cast<bool>(stream));
		std::ostringstream buffer;
		buffer << stream.rdbuf();
		return buffer.str();
	}

	void ResetAllSettingsSingletons()
	{
		RenderSettings::ResetToDefaults();
		PhysicsSettings::ResetToDefaults();
		StreamingSettings::ResetToDefaults();
		InputSettings::ResetToDefaults();
		AudioSettings::ResetToDefaults();
		NavigationSettings::ResetToDefaults();
		ScriptingSettings::ResetToDefaults();
		LocalizationSettings::ResetToDefaults();
	}

	class MockGamepadSource final : public Gameplay::IInputSource
	{
	public:
		glm::vec2 NextMouseDelta { 0.0f };
		float LeftStickX = 0.0f;
		float RightStickY = 0.0f;
		bool Connected = true;

		void Poll(uint32_t player, Gameplay::RawInputState& outState, float dt) override
		{
			(void)dt;
			if (player != 0)
				return;
			outState.MouseDelta = NextMouseDelta;
			outState.GamepadConnected[0] = Connected;
			outState.GamepadAxes[0][0] = LeftStickX;
			outState.GamepadAxes[0][3] = RightStickY;
		}
	};

	class MockPanelHost final : public PanelHost
	{
	public:
		fs::path ManifestPath;
		SettingsPanel* SettingsDocument = nullptr;
		std::vector<std::string> Scenes { "scenes/Main.wlevel", "scenes/Arena.wlevel" };
		std::vector<DiscoveredPluginSummary> Plugins {
			{ "com.example.engine_fx", "Engine FX", true },
			{ "com.example.project_ai", "Project AI", false },
		};
		std::string LastActivatedPanel;
		int SnapshotSaveCount = 0;

		CommandHistory History;
		SelectionFilter Filter;
		Wui::WuiTheme HostTheme;

		Ref<Scene> ActiveScene;
		bool DocumentDirty = false;
		bool ReadOnly = false;
		bool IsReadOnlyMode() const override { return ReadOnly; }
		Ref<Scene> GetActiveScene() override { return ActiveScene; }
		Entity GetSelectedEntity() override { return {}; }
		void SetSelectedEntity(Entity) override {}
		void MarkDocumentDirty() override { DocumentDirty = true; }
		void DuplicateSelectedEntity() override {}
		void OpenScene(const std::filesystem::path&) override {}
		CommandHistory& GetCommandHistory() override { return History; }
		SelectionFilter& GetSelectionFilter() override { return Filter; }
		void PushCommand(std::unique_ptr<IEditorCommand>) override {}
		Wui::WuiTheme& Theme() override { return HostTheme; }
		uint64_t GetIconId(int) const override { return 0; }
		uint32_t TextureEpoch() const override { return 0; }
		size_t IndependentWindowCount() const override { return 0; }
		std::string IndependentWindowPanel(size_t) const override { return {}; }
		std::string IndependentWindowLabel(size_t) const override { return {}; }
		void FocusIndependentWindow(const std::string&) override {}
		void DockBackIndependentWindow(const std::string&) override {}
		bool AttachSlotHighlighted() const override { return false; }
		void AttachIndependentWindowToSlot(const std::string&) override {}

		void ActivatePanel(const std::string& panel) override
		{
			LastActivatedPanel = panel;
		}

		std::vector<std::string> ListProjectScenes() override
		{
			return Scenes;
		}

		std::vector<DiscoveredPluginSummary> ListDiscoveredPlugins() const override
		{
			return Plugins;
		}

		bool LoadProjectManifest(Asset::ProjectManifest* out, std::string* message) override
		{
			return Asset::ProjectManifest::Load(ManifestPath, out, message);
		}

		bool SaveProjectSettingsSnapshot(const Asset::ProjectManifest& settings, std::string* message) override
		{
			if (SettingsDocument)
			{
				auto candidate = settings;
				std::string detail;
				if (!SettingsDocument->CommitManifest(ManifestPath, false, candidate, detail))
				{
					if (message) *message = detail;
					return false;
				}
				PhysicsSettings::Apply(candidate);
				AudioSettings::Apply(candidate);
				++SnapshotSaveCount;
				return true;
			}
			Asset::ProjectManifest onDisk;
			if (!Asset::ProjectManifest::Load(ManifestPath, &onDisk, message))
				return false;
			onDisk.Id = settings.Id;
			onDisk.Version = settings.Version;
			onDisk.DisplayName = settings.DisplayName;
			onDisk.ContentRoot = settings.ContentRoot;
			onDisk.StartScene = settings.StartScene;
			onDisk.UiEntry = settings.UiEntry;
			onDisk.Renderer = settings.Renderer;
			onDisk.Packages = settings.Packages;
			onDisk.Plugins = settings.Plugins;
			onDisk.Rendering = settings.Rendering;
			onDisk.Physics = settings.Physics;
			onDisk.Streaming = settings.Streaming;
			onDisk.Window = settings.Window;
			onDisk.Packaging = settings.Packaging;
			onDisk.Input = settings.Input;
			onDisk.Audio = settings.Audio;
			onDisk.Navigation = settings.Navigation;
			onDisk.Scripting = settings.Scripting;
			onDisk.Localization = settings.Localization;
			if (!Asset::ProjectManifest::Save(ManifestPath, onDisk, message))
				return false;
			RenderSettings::Apply(onDisk);
			StreamingSettings::Apply(onDisk);
			InputSettings::Apply(onDisk);
			AudioSettings::Apply(onDisk);
			NavigationSettings::Apply(onDisk);
			ScriptingSettings::Apply(onDisk);
			LocalizationSettings::Apply(onDisk);
			++SnapshotSaveCount;
			return true;
		}

		bool SaveProjectStartupSettings(const std::string& renderer, const std::string& startScene,
			const std::string& contentRoot, std::string* message) override
		{
			Asset::ProjectManifest onDisk;
			if (!Asset::ProjectManifest::Load(ManifestPath, &onDisk, message))
				return false;
			if (!renderer.empty()) onDisk.Renderer = renderer;
			onDisk.StartScene = startScene;
			if (!contentRoot.empty()) onDisk.ContentRoot = contentRoot;
			return Asset::ProjectManifest::Save(ManifestPath, onDisk, message);
		}

		bool SaveProjectImportDefaults(const Asset::ModelImportSettings& settings, std::string* message) override
		{
			if (SettingsDocument)
			{
				Asset::ProjectManifest candidate;
				candidate.ImportDefaults = settings;
				std::string detail;
				if (!SettingsDocument->CommitManifest(ManifestPath, true, candidate, detail))
				{
					if (message) *message = detail;
					return false;
				}
				Asset::ModelImportSettings::SetProjectDefaults(candidate.ImportDefaults);
				return true;
			}
			Asset::ProjectManifest onDisk;
			if (!Asset::ProjectManifest::Load(ManifestPath, &onDisk, message))
				return false;
			onDisk.ImportDefaults = settings;
			if (!Asset::ProjectManifest::Save(ManifestPath, onDisk, message)) return false;
			Asset::ModelImportSettings::SetProjectDefaults(settings);
			return true;
		}
	};

	void RunPanelFrame(EditorPanel& panel, MockPanelHost& host, Wui::WuiContext& ctx,
		const glm::vec2& viewport = { 920.0f, 620.0f })
	{
		Wui::WuiAccessibility::Get().BeginFrame("settings-test", viewport);
		Wui::WuiInputState input;
		input.ViewportSize = viewport;
		Wui::WuiScriptedInput::Get().Apply("settings-test", input);
		ctx.BeginFrame(input);
		panel.OnRender(ctx, { 0.0f, 0.0f, viewport.x, viewport.y }, host);
		Editor::FinishAssetFields(ctx);
		ctx.EndFrame();
	}

	void ClickAccessNode(EditorPanel& panel, MockPanelHost& host, Wui::WuiContext& ctx, const char* idStr)
	{
		const Wui::WuiAccessNode* node = Wui::WuiAccessibility::Get().Find(Wui::HashId(idStr));
		if (!node)
		{
			std::fprintf(stderr, "Missing or ambiguous %s after frame %llu\n", idStr, static_cast<unsigned long long>(ctx.Frame()));
			for (const auto& candidate : Wui::WuiAccessibility::Get().Nodes())
				if (candidate.Visible && candidate.Interactive)
					std::fprintf(stderr, "  %u %s %s\n", unsigned(candidate.Id), candidate.Kind.c_str(), candidate.Label.c_str());
		}
		CHECK(node != nullptr);
		CHECK(node->Visible && node->Interactive);
		const glm::vec2 center { node->Rect.X + node->Rect.W * 0.5f, node->Rect.Y + node->Rect.H * 0.5f };
		Wui::WuiScriptedInput::Get().QueueClick("settings-test", center);
		RunPanelFrame(panel, host, ctx); // press
		RunPanelFrame(panel, host, ctx); // release
	}

	void ClickSettingsTab(SettingsPanel& panel, MockPanelHost& host, Wui::WuiContext& ctx, const char* label)
	{
		const Wui::WuiAccessNode* tab = nullptr;
		for (const Wui::WuiAccessNode& node : Wui::WuiAccessibility::Get().Nodes())
		{
			if (node.Kind == "tab" && node.Label == label && node.Visible)
			{
				tab = &node;
				break;
			}
		}
		CHECK(tab != nullptr);
		const glm::vec2 pos { tab->Rect.X + tab->Rect.W * 0.5f, tab->Rect.Y + tab->Rect.H * 0.5f };
		Wui::WuiScriptedInput::Get().QueueClick("settings-test", pos);
		RunPanelFrame(panel, host, ctx);
		RunPanelFrame(panel, host, ctx);
	}

	void TestMemoryReadout()
	{
		using Profiling::MemoryTrack;
		// Use the real decoded RGBA payload for the renderer's accounting calls.
		// This test owns no graphics context and checks the panel's sampling path.
		TextureAssetFile source;
		std::string error;
		CHECK(LoadTextureAssetFile("templates/project-example/assets/textures/Icon.wtex", source, error));
		auto icon = LoadTextureDataFromMemory(source.Payload);
		CHECK(icon.Valid && icon.Pixels.size() == size_t(icon.Width) * icon.Height * 4);
		auto& tree = Wui::WuiAccessibility::Get();
		tree.SetEnabled(true);
		MemoryPanel panel;
		MockPanelHost host;
		Wui::WuiContext ctx;
		const auto measure = [&] {
			RunPanelFrame(panel, host, ctx);
			const auto* summary = tree.Find(Wui::HashId("memory.summary"));
			CHECK(summary && summary->Visible);
			const auto number = [&](const std::string& key) {
				const auto pos = summary->Value.find(key + "=");
				CHECK(pos != std::string::npos);
				return std::stof(summary->Value.substr(pos + key.size() + 1));
			};
			const float low = number("minMiB"), high = number("maxMiB");
			CHECK(low >= 0.f && high - low >= .999f);
			uint64_t heap[600], gpu[600];
			const size_t count = MemoryTrack::CollectTrend(heap, gpu, 600);
			CHECK(number("trendFrames") == static_cast<float>(count));
			if (!count) return;
			for (size_t i = 0; i < count; ++i)
				for (const auto bytes : {heap[i], gpu[i]})
				{
					const float mib = static_cast<float>(bytes / (1024.0 * 1024.0));
					CHECK(low <= mib && mib <= high);
				}
			CHECK(Near(number("trendHeapMiB"), static_cast<float>(heap[count - 1] / (1024.0 * 1024.0))));
			CHECK(Near(number("trendGpuMiB"), static_cast<float>(gpu[count - 1] / (1024.0 * 1024.0))));
		};
		CHECK(!MemoryTrack::Enabled());
		MemoryTrack::Init();
		CHECK(MemoryTrack::Enabled());
		uint64_t sample;
		CHECK(MemoryTrack::CollectTrend(&sample, nullptr, 1) == 0);
		measure();
		MemoryTrack::RecordAllocate(icon.Pixels.data(), icon.Pixels.size());
		MemoryTrack::RecordAllocate(source.Payload.data(), source.Payload.size());
		const auto baseline = MemoryTrack::GpuResidentBytes();
		MemoryTrack::Tick();
		measure();
		MemoryTrack::AddGpuResident("Icon.wtex", icon.Pixels.size());
		CHECK(MemoryTrack::GpuResidentBytes() == baseline + icon.Pixels.size());
		CHECK(MemoryTrack::HeapLiveBytes() > MemoryTrack::GpuResidentBytes());
		MemoryTrack::Tick();
		MemoryTrack::Tick();
		measure();
		MemoryTrack::RemoveGpuResident("Icon.wtex", icon.Pixels.size());
		CHECK(MemoryTrack::GpuResidentBytes() == baseline);
		MemoryTrack::Tick();
		measure();
		MemoryTrack::RecordDeallocate(icon.Pixels.data());
		MemoryTrack::RecordDeallocate(source.Payload.data());
		MemoryTrack::Shutdown();
		tree.SetEnabled(false);
	}

	void TestSystemReadout()
	{
		const fs::path project = "templates/project-example";
		Asset::ProjectManifest manifest;
		std::string error;
		CHECK(Asset::ProjectManifest::Load(project / "project.we.yaml", &manifest, &error));
		const Timestep dt(1.f / manifest.Physics.FixedStepHz);
		Level::LevelPackage level;
		CHECK(level.Load(project / "assets/scenes/GameUiShowcase.wlevel", &error));
		WorldContext context;
		MockPanelHost host;
		SystemsPanel panel;
		Wui::WuiContext ctx;
		auto& tree = Wui::WuiAccessibility::Get();
		tree.SetEnabled(true);
		const auto name = Gameplay::TimerSystem::kSystemName;
		const std::string toggle = std::string("systems.enabled.") + name;
		const auto read = [&](bool enabled) {
			RunPanelFrame(panel, host, ctx);
			const auto* row = tree.Find(Wui::HashId(toggle.c_str()));
			CHECK(row && row->Visible && row->Interactive && row->Label == name);
			CHECK(row->Value == (enabled ? "true" : "false"));
			CHECK(host.ActiveScene->IsFrameSystemEnabled(name) == enabled);
		};
		const auto start = [&] {
			host.ActiveScene = level.Instantiate(context);
			CHECK(host.ActiveScene);
			host.ActiveScene->EnsureDefaultFrameSystems();
			host.ActiveScene->RunFixedFrameSystems(dt);
			host.ActiveScene->RunFixedFrameSystems(dt);
			host.ActiveScene->RunFrameSystems(dt);
			const auto& samples = host.ActiveScene->GetFrameSystemTimings();
			CHECK(std::count_if(samples.begin(), samples.end(), [&](const auto& t) { return t.Name == name; }) == 2);
			read(true);
		};
		start();
		const auto first = host.ActiveScene;
		CHECK(first->SetFrameSystemEnabled(name, false));
		// The last timing still says enabled. The UI must read the registry.
		read(false);
		for (int i = 0; i < 3; ++i)
		{
			first->RunFrameSystems(dt);
			const auto& samples = first->GetFrameSystemTimings();
			CHECK(std::none_of(samples.begin(), samples.end(), [&](const auto& t) { return t.Name == name; }));
			read(false);
		}
		ClickAccessNode(panel, host, ctx, toggle.c_str());
		CHECK(first->IsFrameSystemEnabled(name));
		first->RunFixedFrameSystems(dt);
		first->RunFrameSystems(dt);
		const auto& live = first->GetFrameSystemTimings();
		CHECK(std::any_of(live.begin(), live.end(), [&](const auto& t) { return t.Name == name && t.Enabled; }));
		CHECK(first->SetFrameSystemEnabled(name, false));
		read(false);
		start();
		CHECK(first != host.ActiveScene && !first->IsFrameSystemEnabled(name));
		CHECK(host.ActiveScene->UnregisterFrameSystem(name));
		RunPanelFrame(panel, host, ctx);
		CHECK(!tree.Find(Wui::HashId(toggle.c_str())));
		tree.SetEnabled(false);
	}

	void TestEditorPreferenceDefaults()
	{
		const auto root = TempRoot("we-settings-editor-preferences");
		const auto file = root / "editor-prefs.json";
		const auto missing = root / "missing.json";
		auto& prefs = Editor::EditorPreferences::Get();
		prefs.Load(file);
		auto& registry = Settings::SettingsRegistry::Get();
		constexpr auto key = "editor.workflow.startup_auto_open_last_project";
		constexpr auto rowKey = "settings.editor.workflow.startup_auto_open_last_project";
		const auto* row = registry.Find(key);
		CHECK(row && row->Apply == Settings::SettingApply::Restart && row->IsDefault());
		CHECK(!prefs.Data().StartupAutoOpenLastProject);

		auto& tree = Wui::WuiAccessibility::Get();
		tree.SetEnabled(true);
		Wui::WuiContext ctx;
		Wui::WuiTheme theme;
		Editor::SettingsPageState page;
		const auto frame = [&] {
			Wui::WuiInputState input;
			input.ViewportSize = { 920.f, 620.f };
			tree.BeginFrame("prefs-test", input.ViewportSize);
			Wui::WuiScriptedInput::Get().Apply("prefs-test", input);
			ctx.BeginFrame(input);
			const bool changed = Editor::DrawSettingsPage(ctx, { 0.f, 0.f, input.ViewportSize.x, input.ViewportSize.y },
				theme, Settings::SettingScope::Editor, { "Workflow" }, page);
			ctx.EndFrame();
			return changed;
		};
		const auto click = [&](const char* name) {
			const auto* node = tree.Find(Wui::HashId(name));
			CHECK(node && node->Visible && node->Enabled && node->Interactive);
			const auto& r = node->Rect;
			Wui::WuiScriptedInput::Get().QueueClick("prefs-test", { r.X + r.W * .5f, r.Y + r.H * .5f });
			bool changed = frame();
			bool restart = page.ChangedRestart;
			changed |= frame();
			return std::make_pair(changed, restart || page.ChangedRestart);
		};
		frame();
		CHECK(click(rowKey) == std::make_pair(true, true));
		CHECK(!row->IsDefault() && prefs.Data().StartupAutoOpenLastProject && prefs.LastSaveError().empty());
		prefs.Load(missing);
		CHECK(!prefs.Data().StartupAutoOpenLastProject);
		prefs.Load(file);
		CHECK(!row->IsDefault() && prefs.Data().StartupAutoOpenLastProject);
		frame();
		click("settings.only_modified");
		frame();
		const auto* modified = tree.Find(Wui::HashId(rowKey));
		CHECK(page.OnlyModified && modified && modified->Value == "true");
		CHECK(click("settings.editor.workflow.startup_auto_open_last_project.reset") == std::make_pair(true, true));
		frame();
		CHECK(!tree.Find(Wui::HashId(rowKey)) && row->IsDefault());
		prefs.Load(file);
		CHECK(!prefs.Data().StartupAutoOpenLastProject && row->IsDefault());
		CHECK(ReadText(file).find("\"startup_auto_open_last_project\": false") != std::string::npos);

		page.OnlyModified = false;
		frame();
		CHECK(click("settings.editor.workflow.asset_hot_reload") == std::make_pair(true, false));
		CHECK(!prefs.Data().AssetHotReload && prefs.LastSaveError().empty());
		prefs.SetAssetHotReload(true);
		frame();
		const auto* reflected = tree.Find(Wui::HashId("settings.editor.workflow.asset_hot_reload"));
		CHECK(reflected && reflected->Value == "true");
		tree.SetEnabled(false);
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	void TestSettingsCloseAndChannels()
	{
		ResetAllSettingsSingletons();
		const auto root = TempRoot("we-settings-close-channels");
		const auto project = fs::absolute("templates/project-example");
		const auto manifestPath = root / "project.we.yaml";
		fs::copy_file(project / "project.we.yaml", manifestPath);
		MockPanelHost host;
		host.ManifestPath = manifestPath;
		Wui::WuiAccessibility::Get().SetEnabled(true);
		Wui::WuiContext ctx;
		SettingsPanel panel;
		host.SettingsDocument = &panel;
		RunPanelFrame(panel, host, ctx);
		ClickSettingsTab(panel, host, ctx, "Import Defaults");
		auto& registry = Settings::SettingsRegistry::Get();
		std::string error;
		Asset::ProjectManifest disk;
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		const auto prior = disk.ImportDefaults;
		const float updated = prior.Scale * 2.f;
		CHECK(registry.Set("import.model.scale", std::to_string(updated), &error));
		RunPanelFrame(panel, host, ctx);
		const auto* scale = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.import.model.scale"));
		CHECK(scale && Near(std::stof(scale->Value), updated));
		ClickAccessNode(panel, host, ctx, "settings.import.model.export_materials");
		CHECK(registry.ReadBool("import.model.export_materials", prior.ExportMaterials) != prior.ExportMaterials);
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(Near(disk.ImportDefaults.Scale, updated) && disk.ImportDefaults.ExportMaterials != prior.ExportMaterials);
		CHECK(Near(Asset::ModelImportSettings::ResolveForImport().Scale, updated));

		Asset::WModelData model;
		CHECK(Asset::WModelIO::ReadFile((project / "assets/models/cloth/copper_load.wmodel").string(), model, &error));
		model.Meta.HasSettings = true;
		model.Meta.Settings = prior;
		model.Meta.SettingsHash = Asset::ModelImportSettings::Hash(prior);
		const auto localModel = (root / "copper_load.wmodel").string();
		CHECK(Asset::WModelIO::WriteFile(localModel, model, &error));
		bool fromAsset = false;
		CHECK(Near(Asset::ModelImportSettings::ResolveForImport(localModel, &error, &fromAsset).Scale, prior.Scale));
		CHECK(fromAsset);

		host.ManifestPath = root / "unavailable/project.we.yaml";
		CHECK(registry.Reset("import.model.scale", &error));
		CHECK(!panel.FlushBeforeClose(&error) && !error.empty());
		CHECK(Near(Asset::ModelImportSettings::ResolveForImport().Scale, updated));
		RunPanelFrame(panel, host, ctx);
		host.ManifestPath = manifestPath;
		ClickAccessNode(panel, host, ctx, "settings.retry");
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(Near(disk.ImportDefaults.Scale, Asset::ModelImportSettings::Default().Scale));
		CHECK(Near(Asset::ModelImportSettings::ResolveForImport().Scale, disk.ImportDefaults.Scale));

		ClickSettingsTab(panel, host, ctx, "Collision Matrix");
		ClickAccessNode(panel, host, ctx, "settings.collision.filter.trace");
		constexpr auto type = "settings.collision.ch.type.48";
		CHECK(PhysicsSettings::Get().Channels.GetChannelType(48) == Asset::CollisionChannelType::Trace);
		ClickAccessNode(panel, host, ctx, type);
		CHECK(PhysicsSettings::Get().Channels.GetChannelType(48) == Asset::CollisionChannelType::Object);
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(disk.Physics.Channels.GetChannelType(48) == Asset::CollisionChannelType::Object);
		RunPanelFrame(panel, host, ctx);
		CHECK(!Wui::WuiAccessibility::Get().Find(Wui::HashId(type)));
		const auto previous = disk.Physics.Channels.GetCollisionResponse(48, 0);
		ClickAccessNode(panel, host, ctx, "settings.collision.all_ignore");
		CHECK(PhysicsSettings::Get().Channels.GetCollisionResponse(48, 0) == previous);
		CHECK(PhysicsSettings::Get().Channels.GetCollisionResponse(49, 0) == Asset::CollisionResponse::Ignore);
		CHECK(PhysicsSettings::Get().Channels.GetCollisionResponse(0, 49) == Asset::CollisionResponse::Ignore);
		ClickAccessNode(panel, host, ctx, "settings.collision.filter.obj");
		RunPanelFrame(panel, host, ctx);
		const auto* object = Wui::WuiAccessibility::Get().Find(Wui::HashId(type));
		CHECK(object && object->Value == "object");
		ClickAccessNode(panel, host, ctx, type);
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(disk.Physics.Channels.GetChannelType(48) == Asset::CollisionChannelType::Trace);

		const auto presets = disk.Physics.Channels.Profiles;
		CHECK(!presets.empty() && presets.front().Responses.GetResponse(48) == Asset::CollisionResponse::Block);
		ClickAccessNode(panel, host, ctx, "settings.collision.goto_profiles");
		RunPanelFrame(panel, host, ctx);
		ClickAccessNode(panel, host, ctx, "settings.profile.all_ignore");
		const auto edited = PhysicsSettings::Get().Channels.Profiles;
		CHECK(!edited.empty() && edited.front().Responses.GetResponse(0) == Asset::CollisionResponse::Ignore);
		CHECK(edited.front().Responses.GetResponse(48) == Asset::CollisionResponse::Ignore);
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(disk.Physics.Channels.Profiles == edited);
		ClickAccessNode(panel, host, ctx, "settings.profiles.reset");
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &disk, &error));
		CHECK(disk.Physics.Channels.Profiles == presets);
		Wui::WuiAccessibility::Get().SetEnabled(false);
		Asset::ModelImportSettings::SetProjectDefaults(prior);
		ResetAllSettingsSingletons();
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	void TestManifestRevisionSafety()
	{
		ResetAllSettingsSingletons();
		const auto root = TempRoot("we-project-revision-safety");
		const auto path = root / "project.we.yaml";
		const auto source = ReadText("templates/project-example/project.we.yaml");
		const std::string extra =
			"\n# preserve external editor notes\n"
			"custom_editor:\n  palette: ocean\n"
			"audio:\n  extension:\n    master_volume: 0.17 # independent value\n"
			"plugins:\n  toolchain:\n    release: stable\n"
			"localization:\n  glossary: text/terms.json\n";
		const auto original = std::string("\xEF\xBB\xBF") + source + extra;
		WriteText(path, original);
		std::string error;
		Asset::ProjectManifest disk;
		CHECK(Asset::ProjectManifest::Load(path, &disk, &error));
		MockPanelHost host;
		host.ManifestPath = path;
		Wui::WuiAccessibility::Get().SetEnabled(true);
		Wui::WuiContext ctx;
		SettingsPanel panel;
		host.SettingsDocument = &panel;
		RunPanelFrame(panel, host, ctx);
		auto& registry = Settings::SettingsRegistry::Get();
		const auto oldTime = fs::last_write_time(path);
		disk.DisplayName = "Other editor";
		disk.Audio.MasterVolume = .49f;
		CHECK(Asset::ProjectManifest::Save(path, disk, &error));
		fs::last_write_time(path, oldTime);
		const auto external = ReadText(path);
		CHECK(external.compare(0, 3, "\xEF\xBB\xBF") == 0);
		for (const auto* value : { "# preserve external editor notes", "palette: ocean", "release: stable",
			"glossary: text/terms.json", "master_volume: 0.17 # independent value" })
			CHECK(external.find(value) != std::string::npos);
		CHECK(!Asset::ProjectManifest::SaveIfUnchanged(path, disk, original, &error));
		CHECK(!Asset::ProjectManifest::SaveIfUnchanged(path, disk, {}, &error));
		CHECK(ReadText(path) == external);

		CHECK(registry.Set("audio.music_volume", "0.41", &error));
		CHECK(panel.FlushBeforeClose(&error));
		CHECK(Asset::ProjectManifest::Load(path, &disk, &error));
		CHECK(disk.DisplayName == "Other editor" && Near(disk.Audio.MasterVolume, .49f));
		CHECK(Near(disk.Audio.MusicVolume, .41f) && Near(AudioSettings::Get().MasterVolume, .49f));

		disk.DisplayName = "Changed after open";
		CHECK(Asset::ProjectManifest::Save(path, disk, &error));
		const auto conflict = ReadText(path);
		CHECK(registry.Set("project.display_name", "Local unsaved draft", &error));
		CHECK(!panel.FlushBeforeClose(&error) && error.find("DisplayName") != std::string::npos);
		CHECK(ReadText(path) == conflict && registry.ReadText("project.display_name") == "Local unsaved draft");
		RunPanelFrame(panel, host, ctx);
		ClickAccessNode(panel, host, ctx, "settings.use_disk");
		RunPanelFrame(panel, host, ctx);
		CHECK(registry.ReadText("project.display_name") == "Local unsaved draft");
		ClickAccessNode(panel, host, ctx, "settings.discard_confirm");
		RunPanelFrame(panel, host, ctx);
		CHECK(registry.ReadText("project.display_name") == disk.DisplayName);
		CHECK(panel.FlushBeforeClose(&error) && ReadText(path) == conflict);
		Wui::WuiAccessibility::Get().SetEnabled(false);

		disk.Window.Width = 1520;
#ifdef _WIN32
		// Reads (including readback of the staged file) remain legal, but the
		// destination is held without FILE_SHARE_DELETE until publication fails.
		const HANDLE pin = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		CHECK(pin != INVALID_HANDLE_VALUE);
		const bool published = Asset::ProjectManifest::Save(path, disk, &error);
		CloseHandle(pin);
		CHECK(!published && !error.empty() && ReadText(path) == conflict);
#endif
		CHECK(Asset::ProjectManifest::Save(path, disk, &error));
		CHECK(Asset::ProjectManifest::Load(path, &disk, &error) && disk.Window.Width == 1520);
		for (const auto& entry : fs::directory_iterator(root))
			CHECK(entry.path() == path);

		auto& profile = disk.Physics.Channels.Profiles.front();
		profile.Name = "Custom: profile";
		profile.ObjectType = 1;
		profile.Responses.SetResponse(0, Asset::CollisionResponse::Overlap);
		profile.Responses.SetResponse(48, Asset::CollisionResponse::Ignore);
		for (const auto& target : { path, root / "new.we.yaml" })
		{
			CHECK(Asset::ProjectManifest::Save(target, disk, &error));
			Asset::ProjectManifest reloaded;
			CHECK(Asset::ProjectManifest::Load(target, &reloaded, &error));
			CHECK(reloaded.Physics.Channels.Profiles == disk.Physics.Channels.Profiles);
		}
		for (const auto& damaged : { std::string(), source + "\n---\nother: metadata\n", source + "\nextra: [\n" })
		{
			WriteText(path, damaged);
			CHECK(!Asset::ProjectManifest::Save(path, disk, &error));
			CHECK(!error.empty() && ReadText(path) == damaged);
		}
		ResetAllSettingsSingletons();
		std::error_code ec;
		fs::remove_all(root, ec);
		std::printf("[PASS] TestManifestRevisionSafety\n");
	}

	void TestBackwardCompatibility()
	{
		const fs::path root = TempRoot("we-proj-settings-compat");
		const fs::path templates[] = {
			fs::path("templates/project-empty/project.we.yaml"),
			fs::path("templates/project-example/project.we.yaml"),
		};

		for (size_t i = 0; i < 2; ++i)
		{
			CHECK(fs::is_regular_file(templates[i]));
			Asset::ProjectManifest manifest;
			std::string error;
			CHECK(Asset::ProjectManifest::Load(templates[i], &manifest, &error));
			CHECK(error.empty());
			CHECK(manifest.DisplayName.empty());
			CHECK(manifest.Window.IsDefault());
			CHECK(manifest.Packaging.IsDefault());
			CHECK(manifest.Input.IsDefault());
			CHECK(manifest.Audio.IsDefault());
			CHECK(manifest.Navigation.IsDefault());
			CHECK(manifest.Scripting.IsDefault());
			CHECK(manifest.Localization.IsDefault());
			CHECK(manifest.Streaming.IsDefault());
			CHECK(manifest.Streaming.MaxConcurrentLoads == 4u);

			const fs::path copyPath = root / ("copy_" + std::to_string(i) + ".we.yaml");
			WriteText(copyPath, ReadText(templates[i]));
			CHECK(Asset::ProjectManifest::Save(copyPath, manifest, &error));
			const std::string saved = ReadText(copyPath);
			CHECK(saved.find("display_name:") == std::string::npos);
			CHECK(saved.find("window:") == std::string::npos);
			CHECK(saved.find("packaging:") == std::string::npos);
			CHECK(saved.find("input:") == std::string::npos);
			CHECK(saved.find("audio:") == std::string::npos);
			CHECK(saved.find("navigation:") == std::string::npos);
			CHECK(saved.find("scripting:") == std::string::npos);
			CHECK(saved.find("localization:") == std::string::npos);
		}

		std::error_code ec;
		fs::remove_all(root, ec);
		std::printf("[PASS] TestBackwardCompatibility\n");
	}

	void TestManifestRoundTripAndValidation()
	{
		const fs::path root = TempRoot("we-proj-settings-yaml");
		const fs::path manifestPath = root / "project.we.yaml";

		WriteText(manifestPath,
			"# Preserve header comment\n"
			"id: com.test.legacy\n"
			"version: \"1.0.0\"\n"
			"content_root: assets\n"
			"start_scene: scenes/Main.wlevel\n"
			"renderer: opengl\n"
			"physics:\n"
			"  fixed_step_hz: 60\n"
			"  gravity: -9.81 # keep trailing comment\n"
			"plugins:\n"
			"  enabled:\n"
			"    - com.old.plugin\n"
			"packages:\n"
			"  - packages/Old.wpak\n");

		Asset::ProjectManifest manifest;
		std::string error;
		CHECK(Asset::ProjectManifest::Load(manifestPath, &manifest, &error));

		manifest.Id = "com.studio.epic";
		manifest.Version = "2.4.1";
		manifest.DisplayName = "Epic Game: Special #1";
		manifest.Renderer = "vulkan";
		manifest.Packages = { "packages/Base.wpak", "packages/DLC.wpak" };
		manifest.Plugins.Enabled = { "com.vendor.weather", "com.vendor.ai" };
		manifest.Plugins.TolerateMissing = { "com.vendor.optional" };
		manifest.Plugins.Shipped = { "com.vendor.weather" };

		manifest.Streaming.CellSize = 128;
		manifest.Streaming.Plane = "Isometric";
		manifest.Streaming.ViewDistance = 384.0f;
		manifest.Streaming.UnloadDistance = 512.0f;
		manifest.Streaming.TimeBudgetMs = 4.5f;
		manifest.Streaming.AsyncIO = false;
		manifest.Streaming.MaxConcurrentLoads = 12;

		manifest.Window.Title = "World: #1 \"Quoted\"";
		manifest.Window.Width = 1920;
		manifest.Window.Height = 1080;
		manifest.Window.Fullscreen = true;
		manifest.Window.Resizable = false;

		manifest.Packaging.DefaultProfile = "shipping";
		manifest.Packaging.StripSourceTextures = true;
		manifest.Packaging.OutputDir = "dist/win64";

		manifest.Input.MapPath = "config/custom.weinput";
		manifest.Input.DefaultDeadZone = 0.28f;
		manifest.Input.MouseSensitivity = 2.25f;
		manifest.Input.InvertMouseY = true;
		manifest.Input.PairingMode = "explicit";
		manifest.Input.EnableGamepad = false;

		manifest.Audio.MasterVolume = 0.75f;
		manifest.Audio.MusicVolume = 0.5f;
		manifest.Audio.SfxVolume = 1.25f;
		manifest.Audio.VoiceVolume = 0.9f;
		manifest.Audio.UiVolume = 0.6f;
		manifest.Audio.AmbienceVolume = 0.4f;
		manifest.Audio.SpatialAudioEnabled = false;
		manifest.Audio.MultiRayOcclusion = false;
		manifest.Audio.MaxPhysicalVoices = 24;
		manifest.Audio.DopplerScale = 1.75f;

		manifest.Navigation.DefaultAgentRadius = 0.75f;
		manifest.Navigation.DefaultAgentHeight = 2.4f;
		manifest.Navigation.MaxClimbSlopeDeg = 55.0f;
		manifest.Navigation.StepHeight = 0.6f;
		manifest.Navigation.VoxelSize = 0.5f;
		manifest.Navigation.AutoRebuildOnLoad = true;

		manifest.Scripting.HotReloadEnabled = false;
		manifest.Scripting.HotReloadPollIntervalMs = 250;
		manifest.Scripting.SandboxInstructionLimit = 250000;
		manifest.Scripting.SandboxTimeLimitMs = 25;
		manifest.Scripting.GenerateLuaStubsOnStart = false;

		manifest.Localization.DefaultLocale = "zh-CN";
		manifest.Localization.FallbackLocale = "ja-JP";
		manifest.Localization.SupportedLocales = { "zh-CN", "en", "ja-JP" };

		CHECK(manifest.Physics.Channels.SetChannelName(12, "CustomSensor"));
		manifest.Physics.Channels.SetCollisionResponse(12, 1, Asset::CollisionResponse::Overlap);

		CHECK(Asset::ProjectManifest::Save(manifestPath, manifest, &error));
		const std::string savedText = ReadText(manifestPath);
		CHECK(savedText.find("# Preserve header comment") != std::string::npos);
		CHECK(savedText.find("# keep trailing comment") != std::string::npos);

		Asset::ProjectManifest reloaded;
		CHECK(Asset::ProjectManifest::Load(manifestPath, &reloaded, &error));
		CHECK(reloaded.Id == manifest.Id);
		CHECK(reloaded.Version == manifest.Version);
		CHECK(reloaded.DisplayName == manifest.DisplayName);
		CHECK(reloaded.Renderer == manifest.Renderer);
		CHECK(reloaded.Packages == manifest.Packages);
		CHECK(reloaded.Plugins.Enabled == manifest.Plugins.Enabled);
		CHECK(reloaded.Plugins.TolerateMissing == manifest.Plugins.TolerateMissing);
		CHECK(reloaded.Plugins.Shipped == manifest.Plugins.Shipped);
		CHECK(reloaded.Streaming == manifest.Streaming);
		CHECK(reloaded.Window == manifest.Window);
		CHECK(reloaded.Packaging == manifest.Packaging);
		CHECK(reloaded.Input == manifest.Input);
		CHECK(reloaded.Audio == manifest.Audio);
		CHECK(reloaded.Navigation == manifest.Navigation);
		CHECK(reloaded.Scripting == manifest.Scripting);
		CHECK(reloaded.Localization == manifest.Localization);
		CHECK(reloaded.Physics.Channels.GetChannelName(12) == "CustomSensor");
		CHECK(reloaded.Physics.Channels.GetCollisionResponse(12, 1) == Asset::CollisionResponse::Overlap);

		// Clearing plugins and packages on an existing file must remain valid YAML Map / Sequence.
		reloaded.Plugins = Asset::PluginPackageSettings {};
		reloaded.Packages.clear();
		CHECK(Asset::ProjectManifest::Save(manifestPath, reloaded, &error));
		Asset::ProjectManifest cleared;
		CHECK(Asset::ProjectManifest::Load(manifestPath, &cleared, &error));
		CHECK(cleared.Plugins.IsDefault());
		CHECK(cleared.Packages.empty());

		// Validation rejections.
		const auto expectReject = [&](const std::string& label, const auto& mutate)
		{
			Asset::ProjectManifest bad = reloaded;
			mutate(bad);
			std::string err;
			const fs::path badPath = root / (label + ".we.yaml");
			CHECK(!Asset::ProjectManifest::Save(badPath, bad, &err));
			CHECK(!err.empty());
		};
		expectReject("empty_version", [](Asset::ProjectManifest& m) { m.Version.clear(); });
		expectReject("bad_win_w", [](Asset::ProjectManifest& m) { m.Window.Width = 100; });
		expectReject("bad_win_h", [](Asset::ProjectManifest& m) { m.Window.Height = 100; });
		expectReject("bad_pkg_prof", [](Asset::ProjectManifest& m) { m.Packaging.DefaultProfile = "invalid"; });
		expectReject("bad_pkg_dir", [](Asset::ProjectManifest& m) { m.Packaging.OutputDir = "../escape"; });
		expectReject("bad_deadzone", [](Asset::ProjectManifest& m) { m.Input.DefaultDeadZone = 0.95f; });
		expectReject("bad_sens", [](Asset::ProjectManifest& m) { m.Input.MouseSensitivity = 0.0f; });
		expectReject("bad_pairing", [](Asset::ProjectManifest& m) { m.Input.PairingMode = "other"; });
		expectReject("bad_audio_vol", [](Asset::ProjectManifest& m) { m.Audio.MasterVolume = -0.5f; });
		expectReject("bad_audio_voices", [](Asset::ProjectManifest& m) { m.Audio.MaxPhysicalVoices = 100; });
		expectReject("bad_audio_doppler", [](Asset::ProjectManifest& m) { m.Audio.DopplerScale = 5.0f; });
		expectReject("bad_nav_rad", [](Asset::ProjectManifest& m) { m.Navigation.DefaultAgentRadius = 0.01f; });
		expectReject("bad_nav_slope", [](Asset::ProjectManifest& m) { m.Navigation.MaxClimbSlopeDeg = 90.0f; });
		expectReject("bad_script_poll", [](Asset::ProjectManifest& m) { m.Scripting.HotReloadPollIntervalMs = 5; });
		expectReject("bad_loc_def", [](Asset::ProjectManifest& m) { m.Localization.DefaultLocale.clear(); });
		expectReject("bad_stream_conc", [](Asset::ProjectManifest& m) { m.Streaming.MaxConcurrentLoads = 0; });

		std::error_code ec;
		fs::remove_all(root, ec);
		std::printf("[PASS] TestManifestRoundTripAndValidation\n");
	}

	void TestSubsystemLinkages()
	{
		ResetAllSettingsSingletons();
		const fs::path root = TempRoot("we-proj-settings-subsystems");

		struct JobSystemGuard
		{
			explicit JobSystemGuard(uint32_t threads) { JobSystem::Init(threads); }
			~JobSystemGuard()
			{
				JobSystem::WaitAll();
				JobSystem::Shutdown();
			}
		};

		// 1. Streaming linkage: MaxConcurrentLoads & TimeBudgetMs
		{
			JobSystemGuard jobGuard(2);
			WorldContext ctx;
			const fs::path levelDir = root / "StreamTestLevel";
			const fs::path cookedDir = levelDir / "cooked";
			fs::create_directories(cookedDir);

			Level::ChunkIndex index;
			for (int i = 0; i < 6; ++i)
			{
				Scene chunkScene(ctx);
				Entity e = Entity::CreateEntity(&chunkScene, "Node_" + std::to_string(i), UUID(5000 + i));
				auto& tr = e.AddComponent<TransformComponent>();
				tr.Location = glm::vec3(static_cast<float>(i) * 32.0f, 0.0f, 0.0f);

				Level::LevelPackage pkg;
				pkg.CaptureFromScene(chunkScene, "ChunkSrc_" + std::to_string(i), 16);
				const fs::path subCookDir = root / ("subcook_" + std::to_string(i));
				const Level::CookResult cooked = Level::LevelCooker::CookPackage(pkg, subCookDir, { 16, 0 });
				CHECK(cooked.Success && !cooked.OutputChunkFiles.empty());

				const std::string fileName = "chunk_" + std::to_string(i) + ".wchunk";
				fs::copy_file(cooked.OutputChunkFiles[0], cookedDir / fileName, fs::copy_options::overwrite_existing);

				Level::StreamableChunk probe;
				CHECK(probe.LoadFromFile(cookedDir / fileName));
				Level::ChunkIndexEntry entry;
				entry.ChunkID = probe.GetChunkID();
				entry.File = fileName;
				entry.Bounds = probe.GetBounds();
				entry.EntityCount = static_cast<uint32_t>(probe.GetRecordCount());
				index.Entries().push_back(entry);
			}
			std::string idxErr;
			CHECK(Level::ChunkIndex::Save(cookedDir / Level::ChunkIndex::FileName, index, &idxErr));

			Level::LevelStreamingRuntime streaming;
			std::string initErr;
			CHECK(streaming.Initialize(ctx, "StreamTestLevel", levelDir, &initErr));
			Scene scene(ctx);
			streaming.SetScene(&scene);
			streaming.SetViewDistances(400.0f, 500.0f);
			streaming.SetAsyncIO(true);
			streaming.SetMaxConcurrentLoads(2);
			streaming.SetTimeBudgetMs(0.001f); // Forces at most 1 chunk processed per frame after elapsed check
			CHECK(streaming.GetMaxConcurrentLoads() == 2u);

			streaming.Update(Timestep(0.016f), glm::vec3(80.0f, 0.0f, 0.0f), glm::mat4(1.0f));
			CHECK(streaming.PendingPrefetches() <= 2u);

			// Wait for background reads, then verify TimeBudgetMs defers full activation across multiple frames
			for (int waitIter = 0; waitIter < 200 && streaming.PendingPrefetches() > 0; ++waitIter)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				streaming.Update(Timestep(0.016f), glm::vec3(80.0f, 0.0f, 0.0f), glm::mat4(1.0f));
			}
			// Give enough frames for all 6 chunks to activate when budget increases
			streaming.SetTimeBudgetMs(100.0f);
			for (int f = 0; f < 30 && streaming.ActiveChunks() < 6; ++f)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				streaming.Update(Timestep(0.016f), glm::vec3(80.0f, 0.0f, 0.0f), glm::mat4(1.0f));
			}
			CHECK(streaming.ActiveChunks() == 6u);
		}

		// 2. Audio linkage: bus volumes, spatial toggle, doppler, and MaxPhysicalVoices cap
		{
			Audio::AudioSystem& audio = Audio::AudioSystem::Get();
			CHECK(audio.Initialize(true));

			Asset::AudioSettingsData cfg;
			cfg.MasterVolume = 0.55f;
			cfg.MusicVolume = 0.40f;
			cfg.SfxVolume = 0.85f;
			cfg.VoiceVolume = 0.65f;
			cfg.UiVolume = 0.70f;
			cfg.AmbienceVolume = 0.30f;
			cfg.SpatialAudioEnabled = false;
			cfg.MultiRayOcclusion = false;
			cfg.MaxPhysicalVoices = 8;
			cfg.DopplerScale = 2.0f;
			AudioSettings::Set(cfg);

			CHECK(Near(audio.GetBusVolume(Audio::kBusMaster), 0.55f));
			CHECK(Near(audio.GetBusVolume(Audio::kBusMusic), 0.40f));
			CHECK(Near(audio.GetBusVolume(Audio::kBusSfx), 0.85f));
			CHECK(Near(audio.GetBusVolume(Audio::kBusVoice), 0.65f));
			CHECK(Near(audio.GetBusVolume(Audio::kBusUi), 0.70f));
			CHECK(Near(audio.GetBusVolume(Audio::kBusAmbience), 0.30f));
			CHECK(!audio.IsSpatialAudioEnabled());
			CHECK(!audio.IsMultiRayOcclusionEnabled());
			CHECK(audio.GetMaxPhysicalVoices() == 8u);
			CHECK(Near(audio.GetDopplerScale(), 2.0f));

			auto buf = std::make_shared<Audio::AudioBuffer>(
				Audio::AudioBuffer::GenerateSineWave(440.0f, 1.0f, 0.5f, 48000));
			for (int i = 0; i < 12; ++i)
				audio.GetVoicePool().AllocateVoice(buf, Audio::kBusSfx, 1.0f, 1.0f, true, 128);
			CHECK(audio.GetVoicePool().GetActivePhysicalVoiceCount() == 8u);

			// Verify Voice preserves SpatialMode when spatialAudio is toggled off and back on
			Audio::Voice v;
			v.Setup(99, buf, Audio::kBusSfx, 1.0f, 1.0f, true, 128);
			v.SetSpatialParameters(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
				1.0f, 50.0f, Audio::AttenuationModel::InverseSquare);
			v.UpdateSpatial(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 48000.0f, false, 2.0f);
			CHECK(v.GetSpatialMode() == Audio::SpatialMode::Spatial3D);
			CHECK(Near(v.GetLeftGain(), v.GetRightGain()));
			v.UpdateSpatial(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 48000.0f, true, 2.0f);
			CHECK(v.GetRightGain() > v.GetLeftGain());

			audio.Shutdown();
		}

		// 3. Input linkage: MouseSensitivity, InvertMouseY, DefaultDeadZone, EnableGamepad
		{
			WorldContext ctx;
			Scene scene(ctx);
			Gameplay::InputService service;
			auto mockSource = std::make_shared<MockGamepadSource>();
			service.SetInputSource(mockSource);

			Gameplay::InputMap map;
			Gameplay::InputAxis moveAxis;
			moveAxis.Name = "Move";
			moveAxis.GamepadAxis = "LX";
			moveAxis.HasCustomDeadZone = false;
			Gameplay::InputAxis customAxis;
			customAxis.Name = "CustomAim";
			customAxis.GamepadAxis = "RY";
			customAxis.DeadZone = 0.05f;
			customAxis.HasCustomDeadZone = true;
			map.Axes().push_back(moveAxis);
			map.Axes().push_back(customAxis);
			service.SetMap(map);

			mockSource->NextMouseDelta = glm::vec2(10.0f, 4.0f);
			mockSource->LeftStickX = 0.25f;
			mockSource->RightStickY = 0.25f;
			mockSource->Connected = true;

			service.SetMouseSensitivity(2.5f);
			service.SetInvertMouseY(true);
			service.SetDefaultDeadZone(0.40f);
			service.SetGamepadEnabled(true);
			service.Poll(0.016f, false);
			service.BuildSnapshot(0);

			const auto& snap = Gameplay::InputSystem::Sample(scene, service);
			CHECK(Near(snap.MouseDelta.x, 25.0f));
			CHECK(Near(snap.MouseDelta.y, -10.0f));
			CHECK(Near(service.Axis("Move"), 0.0f));       // Filtered by DefaultDeadZone=0.40
			CHECK(Near(service.Axis("CustomAim"), 0.25f)); // Uses axis custom DeadZone=0.05
			service.EndFrame();

			service.SetDefaultDeadZone(0.10f);
			service.Poll(0.016f, false);
			service.BuildSnapshot(0);
			CHECK(Near(service.Axis("Move"), 0.25f));
			service.EndFrame();

			service.SetGamepadEnabled(false);
			service.Poll(0.016f, false);
			service.BuildSnapshot(0);
			CHECK(Near(service.Axis("Move"), 0.0f));
			CHECK(Near(service.Axis("CustomAim"), 0.0f));
			service.EndFrame();
		}

		// 4. Navigation linkage: DefaultProjectBakeSettings & AutoRebuildOnLoad
		{
			Asset::NavigationSettingsData nav;
			nav.DefaultAgentRadius = 0.4f;
			nav.DefaultAgentHeight = 1.8f;
			nav.MaxClimbSlopeDeg = 50.0f;
			nav.StepHeight = 0.4f;
			nav.VoxelSize = 0.5f;
			nav.AutoRebuildOnLoad = true;
			NavigationSettings::Set(nav);

			const NavMeshBakeSettings denseSettings = NavMesh::DefaultProjectBakeSettings();
			CHECK(Near(denseSettings.VoxelSize, 0.5f));
			CHECK(Near(denseSettings.MaxClimbSlopeDeg, 50.0f));

			WorldContext ctx;
			Scene scene(ctx);
			Entity floorEnt = Entity::CreateEntity(&scene, "WalkableFloor");
			auto& tr = floorEnt.AddComponent<TransformComponent>();
			tr.Scale = glm::vec3(12.0f, 1.0f, 12.0f);
			floorEnt.AddComponent<BoxCollider3DComponent>();

			NavMesh denseMesh;
			denseMesh.BakeFromScene(scene, NavMesh::DefaultProjectBakeSettings());
			const size_t densePolys = denseMesh.GetPolygonCount();
			CHECK(densePolys > 0);

			nav.VoxelSize = 2.0f;
			NavigationSettings::Set(nav);
			NavMesh coarseMesh;
			coarseMesh.BakeFromScene(scene, NavMesh::DefaultProjectBakeSettings());
			CHECK(coarseMesh.GetPolygonCount() > 0);
			CHECK(densePolys > coarseMesh.GetPolygonCount());

			// AutoRebuildOnLoad during OnRuntimeStart
			scene.OnRuntimeStart();
			CHECK(scene.GetNavMesh() != nullptr && scene.GetNavMesh()->GetPolygonCount() > 0);
			scene.OnRuntimeStop();
		}

		// 5. Scripting linkage: SandboxInstructionLimit & HotReloadEnabled
		{
			Asset::ScriptingSettingsData scr;
			scr.HotReloadEnabled = false;
			scr.HotReloadPollIntervalMs = 120;
			scr.SandboxInstructionLimit = 25000;
			scr.SandboxTimeLimitMs = 0;
			scr.GenerateLuaStubsOnStart = false;
			ScriptingSettings::Set(scr);

			WorldContext ctx;
			ScriptEngine::Init(ctx);
			ScriptEngine::Init();
			CHECK(ScriptEngine::GetSandboxPolicy().Instructions == 25000ULL);
			std::string runErr;
			CHECK(!ScriptEngine::GetState().RunString("while true do end", "=settings-sandbox-test", &runErr));
			CHECK(runErr.find("script budget exceeded") != std::string::npos);

			// Live update via ScriptingSettings::Set while VM is already initialized
			scr.SandboxInstructionLimit = 45000;
			ScriptingSettings::Set(scr);
			CHECK(ScriptEngine::GetSandboxPolicy().Instructions == 45000ULL);

			Scene scene(ctx);
			CHECK(ScriptEngine::PollSystemScriptReload(scene, 5.0) == 0);
			ScriptEngine::Shutdown();
		}

		// 6. Localization linkage: FallbackLocale resolution & LocalizationSettings::Set
		{
			const fs::path locRoot = root / "localization";
			WriteText(locRoot / "zh-CN" / "test.json",
				"{\n  \"$format\": \"wld-localization/1\",\n  \"$layer\": \"project\",\n  \"$language\": \"zh-CN\",\n"
				"  \"$owns\": [\"test.\"],\n  \"test.fallback_key\": \"FallbackZhValue\"\n}\n");
			WriteText(locRoot / "fr-FR" / "test.json",
				"{\n  \"$format\": \"wld-localization/1\",\n  \"$layer\": \"project\",\n  \"$language\": \"fr-FR\",\n"
				"  \"$owns\": [\"test.\"]\n}\n");

			Wui::ClearLocalizationLayers();
			Wui::RegisterLocalizationLayer("test_project", locRoot, 100);
			EngineEnvironment::SetHostMode(EngineHostMode::Runtime);

			Asset::LocalizationSettingsData loc;
			loc.DefaultLocale = "fr-FR";
			loc.FallbackLocale = "zh-CN";
			LocalizationSettings::Set(loc);
			CHECK(Wui::GetLanguage() == "fr-FR");
			CHECK(Wui::GetFallbackLanguage() == "zh-CN");
			CHECK(Wui::Tr("test.fallback_key", "EnglishDefault") == "FallbackZhValue");
			Wui::ClearLocalizationLayers();
			Wui::SetLanguage("en");
			Wui::SetFallbackLanguage("en");
		}

		// 7. Packaging linkage: ProjectPackager uses manifest.Packaging defaults when omitted
		{
			const fs::path pkgProj = root / "pkg_proj";
			WriteText(pkgProj / "assets" / "materials" / "sample.txt", "sample asset");
			WriteText(pkgProj / "project.we.yaml",
				"id: com.test.pkg\n"
				"version: 1.0.0\n"
				"content_root: assets\n"
				"start_scene: scenes/Main.wlevel\n"
				"packaging:\n"
				"  default_profile: shipping\n"
				"  output_dir: out/custom_pkg\n");

			Ai::PackageConfig cfg;
			cfg.projectRoot = pkgProj.string();
			cfg.profile.clear();
			cfg.outputDir.clear();
			const Ai::PackageResult res = Ai::ProjectPackager::Package(cfg);
			CHECK(res.success);
			CHECK(res.profile == "shipping");
			CHECK(fs::exists(pkgProj / "out" / "custom_pkg" / "assets" / "materials" / "sample.txt"));
		}

		ResetAllSettingsSingletons();
		std::error_code ec;
		fs::remove_all(root, ec);
		std::printf("[PASS] TestSubsystemLinkages\n");
	}

	void TestUiEntrySettings()
	{
		using namespace World::UI;
		const auto assets = fs::absolute("templates/project-example/assets");
		const auto root = TempRoot("we-proj-settings-ui-entry");
		const auto source = assets.parent_path() / "project.we.yaml";
		const auto manifestPath = root / "project.we.yaml";
		const auto original = ReadText(source);
		WriteText(manifestPath, original);
		struct RootGuard
		{
			fs::path Previous = Paths::AssetRoot();
			std::string Layout = std::getenv("WLD_WUI_LAYOUT_PATH") ? std::getenv("WLD_WUI_LAYOUT_PATH") : "";
			static void SetLayout(const std::string& value)
			{
#ifdef _WIN32
				_putenv_s("WLD_WUI_LAYOUT_PATH", value.c_str());
#else
				if (value.empty()) unsetenv("WLD_WUI_LAYOUT_PATH");
				else setenv("WLD_WUI_LAYOUT_PATH", value.c_str(), 1);
#endif
			}
			~RootGuard() { Paths::SetAssetRootOverride(Previous); SetLayout(Layout); }
		} guard;
		RootGuard::SetLayout((root / "picker-layout.json").generic_u8string());
		const auto content = root / "assets";
		fs::create_directories(content);
		fs::copy(assets / "ui", content / "ui", fs::copy_options::recursive);
		fs::copy_file(assets / "input.weinput", content / "input.weinput");
		fs::copy_file(assets / "input.weinput", content / "alternate.weinput");
		Paths::SetAssetRootOverride(content);
		Asset::ProjectManifest manifest;
		std::string error;
		UiDocument broken;
		CHECK(UiDocumentIO::LoadFile(content / "ui/showcase_actions.wui", broken, &error));
		broken.DocumentKey = NewUiKey();
		broken.Nodes.front().Props.push_back({ "uiScript", "scripts/ui/entry.luau" });
		broken.Nodes.front().On.front().Command = EncodeUiSteps({ { "call", "activate" } });
		const std::string candidate = "ui/zz_entry.wui";
		WriteText(content / candidate, UiDocumentIO::Serialize(broken));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
		const auto start = manifest.StartScene;
		CHECK(ResolveUiEntry({}, {}).Mode == UiEntryMode::Legacy);
		CHECK(ResolveUiEntry("script", {}).Mode == UiEntryMode::Script);
		CHECK(ResolveUiEntry("ui/hud.wui", "ui/main_menu.wui").Target == "ui/main_menu.wui");
		CHECK(ResolveUiEntry("ui/hud.wui", "script").Origin == UiEntryOrigin::Level);
		CHECK(ResolveUiEntry("ui/hud.wui", "script").Mode == UiEntryMode::Script);
		CHECK(ResolveUiEntry("ui/hud.wui", {}, UiLaunchMode::Dedicated).Mode == UiEntryMode::Disabled);
		for (const auto* invalid : { "../hud.wui", "C:/ui/hud.wui", "ui/../hud.wui", "ui/hud.luau", "ui/hud.wui:side" })
		{
			manifest.UiEntry = invalid;
			CHECK(!Asset::ProjectManifest::Save(manifestPath, manifest, &error));
			CHECK(ReadText(manifestPath) == original);
		}
		manifest.UiEntry = "ui/showcase_actions.ui.luau";
		const auto freshPath = root / "fresh.yaml";
		CHECK(Asset::ProjectManifest::Save(freshPath, manifest, &error));
		Asset::ProjectManifest fresh;
		CHECK(Asset::ProjectManifest::Load(freshPath, &fresh, &error));
		CHECK(fresh.UiEntry == manifest.UiEntry && fresh.StartScene == start);

		WorldContext context;
		Level::LevelPackage level;
		CHECK(level.Load(assets / "scenes/GameUiShowcase.wlevel", &error));
		MockPanelHost host;
		host.ManifestPath = manifestPath;
		host.ActiveScene = level.Instantiate(context);
		CHECK(host.ActiveScene);
		Wui::WuiAccessibility::Get().SetEnabled(true);
		Wui::WuiContext ctx;
		SettingsPanel panel;
		auto& settings = Settings::SettingsRegistry::Get();
		const auto choose = [&](const char* fieldId, const char* option)
		{
			const auto* source = Wui::WuiAccessibility::Get().Find(Wui::HashId(fieldId));
			CHECK(source && source->Kind == "asset-reference");
			const std::string previous = source->Value;
			ClickAccessNode(panel, host, ctx, fieldId);
			// The project index is populated asynchronously. Resolve the visible,
			// clickable row by logical path, never its translated display name.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			for (;;)
			{
				const auto& nodes = Wui::WuiAccessibility::Get().Nodes();
				const auto row = std::find_if(nodes.begin(), nodes.end(), [&](const auto& node) {
					return node.Kind == "asset-option" && node.Value == option && node.Visible && node.Interactive;
				});
				if (row != nodes.end())
				{
					const auto& hit = row->HitRect;
					CHECK(hit.W > 0 && hit.H > 0);
					Wui::WuiScriptedInput::Get().QueueClick("settings-test", { hit.X + hit.W * .5f, hit.Y + hit.H * .5f });
					break;
				}
				CHECK(std::chrono::steady_clock::now() < deadline);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				RunPanelFrame(panel, host, ctx);
			}
			const auto* unchanged = Wui::WuiAccessibility::Get().Find(Wui::HashId(fieldId));
			CHECK(unchanged && unchanged->Value == previous);
			RunPanelFrame(panel, host, ctx);
			RunPanelFrame(panel, host, ctx);
			RunPanelFrame(panel, host, ctx);
			const auto* accepted = Wui::WuiAccessibility::Get().Find(Wui::HashId(fieldId));
			CHECK(accepted && accepted->Kind == "asset-reference" && accepted->Value == option);
		};
		RunPanelFrame(panel, host, ctx);
		ClickAccessNode(panel, host, ctx, "settings.category.input");
		choose("settings.input.map_path", "alternate.weinput");
		CHECK(InputSettings::Get().MapPath == "alternate.weinput");
		CHECK(panel.FlushPendingSave(&error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
		CHECK(manifest.Input.MapPath == "alternate.weinput");
		CHECK(settings.Reset("input.map_path", &error));
		RunPanelFrame(panel, host, ctx);
		const auto* resetMap = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.input.map_path"));
		CHECK(resetMap && resetMap->Value == "input.weinput");
		panel.OpenUiEntry(false);
		RunPanelFrame(panel, host, ctx);
		choose("settings.project.ui_entry", "ui/showcase_actions.ui.luau");
		CHECK(settings.ReadText("project.ui_entry") == "ui/showcase_actions.ui.luau");
		CHECK(!settings.Set("project.ui_entry", "missing/hud.wui", &error));
		RunPanelFrame(panel, host, ctx);
		const auto* field = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.project.ui_entry"));
		CHECK(field && field->Value == "ui/showcase_actions.ui.luau");
		CHECK(Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
		CHECK(manifest.UiEntry == field->Value && manifest.StartScene == start);
		panel.OpenUiEntry(true);
		RunPanelFrame(panel, host, ctx);
		choose("settings.world.ui_entry", "ui/hud.wui");
		CHECK(host.DocumentDirty && host.ActiveScene->GetWorldSettings().UiEntry == "ui/hud.wui");
		CHECK(!settings.Set("world.ui_entry", "ui/no_such_page.wui", &error));
		CHECK(host.ActiveScene->GetWorldSettings().UiEntry == "ui/hud.wui");
		const auto saved = ReadText(manifestPath);
		const auto behavior = content / "scripts/ui/entry.luau";
		host.DocumentDirty = false;
		UiHost play;
		// Play is embedded in the editor and must leave its accessibility channel
		// alive when returning to the settings panel.
		play.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		play.InitializeForLevels(content);
		CHECK(play.OpenDocument(content / "ui/hud.wui"));
		const auto live = play.PageInstance(play.Screen());
		for (const auto* invalid : { "", "return { activate = function(", "return { other = function() end }" })
		{
			if (*invalid) WriteText(behavior, invalid);
			CHECK(!settings.Set("project.ui_entry", candidate, &error) && !error.empty());
			CHECK(!settings.Set("world.ui_entry", candidate, &error) && !error.empty());
			CHECK(ReadText(manifestPath) == saved && !host.DocumentDirty);
			CHECK(settings.ReadText("project.ui_entry") == "ui/showcase_actions.ui.luau");
			CHECK(host.ActiveScene->GetWorldSettings().UiEntry == "ui/hud.wui");
			CHECK(UiHost::GetActive() == &play && play.PageInstance(play.Screen()) == live);
		}
		WriteText(behavior, "return { activate = function() end }");
		CHECK(settings.Set("world.ui_entry", candidate, &error) && host.DocumentDirty);
		CHECK(host.ActiveScene->GetWorldSettings().UiEntry == candidate);
		CHECK(UiHost::GetActive() == &play && play.PageInstance(play.Screen()) == live);
		play.Shutdown();
		CHECK(Wui::WuiAccessibility::Get().Enabled());
		host.ActiveScene->GetWorldSettings().UiEntry = "script";
		RunPanelFrame(panel, host, ctx);
		field = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.world.ui_entry"));
		CHECK(field && field->Value == "script");
		CHECK(settings.Reset("world.ui_entry", &error));
		CHECK(host.ActiveScene->GetWorldSettings().UiEntry.empty());
		CHECK(settings.Reset("project.ui_entry", &error));
		CHECK(Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
		CHECK(manifest.UiEntry.empty() && manifest.StartScene == start);

		// Exercise the same level and registry in Edit and on a runtime copy.
		const auto editScene = host.ActiveScene;
		const auto script = level.GetWorld().LevelScript;
		CHECK(!script.empty() && editScene->GetWorldSettings().LevelScript == script);
		CHECK(settings.Set("world.physics.gravity_mode", "custom", &error));
		const float gravity = manifest.Physics.Gravity * .5f;
		CHECK(settings.Set("world.physics.gravity", std::to_string(gravity), &error));
		CHECK(!settings.Set("world.physics.gravity", "invalid", &error));
		CHECK(Near(editScene->GetWorldSettings().Gravity, gravity));
		host.ActiveScene = level.Instantiate(context);
		CHECK(host.ActiveScene && host.ActiveScene != editScene);
		host.ActiveScene->GetWorldSettings().Gravity = gravity;
		host.ReadOnly = true;
		host.DocumentDirty = false;
		RunPanelFrame(panel, host, ctx);
		const auto* reset = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.reset_scope"));
		CHECK(reset && !reset->Enabled && !reset->Interactive);
		for (const auto* key : { "world.physics.gravity_mode", "world.physics.gravity", "world.scripting.level_script", "world.ui_entry" })
		{
			const auto* row = settings.Find(key);
			CHECK(row && row->IsEnabled && !row->IsEnabled());
			CHECK(!settings.Set(key, std::string(key) == "world.physics.gravity" ? "0" : "", &error));
			CHECK(!settings.Reset(key, &error));
		}
		CHECK(!Editor::ResetSettingsScope(Settings::SettingScope::World, &error));
		CHECK(!host.DocumentDirty && Near(host.ActiveScene->GetWorldSettings().Gravity, gravity));
		CHECK(host.ActiveScene->GetWorldSettings().LevelScript == script);
		host.ReadOnly = false;
		host.ActiveScene = editScene;
		CHECK(settings.Reset("world.scripting.level_script", &error));
		CHECK(host.DocumentDirty && editScene->GetWorldSettings().LevelScript.empty());
		Level::LevelPackage edited, reloaded;
		edited.CaptureFromScene(*editScene, level.GetName(), level.GetGridCellSize());
		CHECK(edited.Save(content / "scenes/Edited.wlevel", &error));
		CHECK(reloaded.Load(content / "scenes/Edited.wlevel", &error));
		CHECK(reloaded.GetWorld().HasGravityOverride && Near(reloaded.GetWorld().Gravity, gravity));
		CHECK(reloaded.GetWorld().LevelScript.empty() && level.GetWorld().LevelScript == script);
		CHECK(settings.Reset("world.physics.gravity_mode", &error));
		CHECK(!editScene->GetWorldSettings().HasGravityOverride());
		CHECK(!settings.Set("world.physics.gravity", "0", &error));
		Wui::WuiAccessibility::Get().SetEnabled(false);
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	void TestSettingsPanelTwoWayAndPersistence()
	{
		ResetAllSettingsSingletons();
		const fs::path root = TempRoot("we-proj-settings-ui");
		const fs::path manifestPath = root / "project.we.yaml";
		WriteText(manifestPath,
			"# UI Two-Way Test Header\n"
			"id: com.test.ui\n"
			"version: \"1.0.0\"\n"
			"content_root: assets\n"
			"start_scene: scenes/Main.wlevel\n"
			"renderer: opengl\n"
			"packages: []\n");

		MockPanelHost host;
		host.ManifestPath = manifestPath;

		Wui::WuiAccessibility::Get().SetEnabled(true);
		Wui::WuiContext ctx;
		SettingsPanel panel;

		// Initial render populates registry & registers sidebar + initial page nodes.
		RunPanelFrame(panel, host, ctx);
		CHECK(Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.status")) != nullptr);
		CHECK(Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.category.audio")) != nullptr);

		// Verify clicking Input category and clicking "Open Input Map Editor".
		ClickAccessNode(panel, host, ctx, "settings.category.input");
		ClickAccessNode(panel, host, ctx, "settings.input.open_editor");
		CHECK(host.LastActivatedPanel == "input");

		// Verify real WUI checkbox click on Audio Spatial Audio penetrates to AudioSettings::Get().
		ClickAccessNode(panel, host, ctx, "settings.category.audio");
		const bool spatialBefore = AudioSettings::Get().SpatialAudioEnabled;
		ClickAccessNode(panel, host, ctx, "settings.audio.spatial_audio");
		CHECK(AudioSettings::Get().SpatialAudioEnabled == !spatialBefore);
		ClickAccessNode(panel, host, ctx, "settings.audio.spatial_audio");
		CHECK(AudioSettings::Get().SpatialAudioEnabled == spatialBefore);

		// Verify Plugins category discovered plugin toggle click penetrates to manifest.Plugins.Enabled.
		std::string err;
		ClickAccessNode(panel, host, ctx, "settings.category.plugins");
		ClickAccessNode(panel, host, ctx, "settings.plugins.disc.toggle.0");
		CHECK(panel.FlushPendingSave(&err));
		{
			Asset::ProjectManifest pluginCheck;
			CHECK(Asset::ProjectManifest::Load(manifestPath, &pluginCheck, &err));
			CHECK(std::find(pluginCheck.Plugins.Enabled.begin(), pluginCheck.Plugins.Enabled.end(),
				"com.example.engine_fx") != pluginCheck.Plugins.Enabled.end());
		}

		// Verify narrow layout (<580px wide) renders category combo safely, and Tabs 1..3 render cleanly.
		RunPanelFrame(panel, host, ctx, { 500.0f, 560.0f });
		CHECK(Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.category.combo")) != nullptr);
		RunPanelFrame(panel, host, ctx, { 920.0f, 620.0f });
		ClickAccessNode(panel, host, ctx, "settings.category.all");
		{
			// Exercise Tab 1 (Import Defaults), Tab 2 (Collision Matrix + Profiles), Tab 3 (World), then back to Tab 0.
			const auto clickTab = [&](const char* label) { ClickSettingsTab(panel, host, ctx, label); };
			clickTab("Import Defaults");
			clickTab("Collision Matrix");
			ClickAccessNode(panel, host, ctx, "settings.collision.goto_profiles");
			// The release selects the subpage after the current page has been drawn.
			// Inspect the newly presented controls before sending another gesture.
			RunPanelFrame(panel, host, ctx);
			ClickAccessNode(panel, host, ctx, "settings.profiles.back");
			RunPanelFrame(panel, host, ctx);
			CHECK(Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.collision.goto_profiles")) != nullptr);
			CHECK(Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.profiles.back")) == nullptr);
			clickTab("World");
			clickTab("Project");
		}

		// Forward Penetration: modify settings across new & existing categories via SettingsRegistry::Set.
		Settings::SettingsRegistry& reg = Settings::SettingsRegistry::Get();
		CHECK(reg.Set("project.display_name", "TwoWay Showcase", &err));
		CHECK(reg.Set("window.width", "1600", &err));
		CHECK(reg.Set("window.height", "900", &err));
		CHECK(reg.Set("window.fullscreen", "true", &err));
		CHECK(reg.Set("packaging.default_profile", "shipping", &err));
		CHECK(reg.Set("packaging.strip_source_textures", "true", &err));
		CHECK(reg.Set("packaging.output_dir", "dist/game", &err));
		CHECK(reg.Set("plugins.enabled", "com.example.engine_fx", &err));
		CHECK(reg.Set("plugins.tolerate_missing", "com.example.optional", &err));
		CHECK(reg.Set("streaming.unload_distance", "480", &err));
		CHECK(reg.Set("streaming.time_budget_ms", "3.5", &err));
		CHECK(reg.Set("streaming.async_io", "false", &err));
		CHECK(reg.Set("streaming.max_concurrent_loads", "8", &err));
		CHECK(reg.Set("input.map_path", "config/hero.weinput", &err));
		CHECK(reg.Set("input.mouse_sensitivity", "1.8", &err));
		CHECK(reg.Set("input.invert_mouse_y", "true", &err));
		CHECK(reg.Set("audio.master_volume", "0.65", &err));
		CHECK(reg.Set("audio.spatial_audio", "false", &err));
		CHECK(reg.Set("audio.max_physical_voices", "16", &err));
		CHECK(reg.Set("navigation.agent_radius", "0.8", &err));
		CHECK(reg.Set("navigation.auto_rebuild_on_load", "true", &err));
		CHECK(reg.Set("scripting.hot_reload", "false", &err));
		CHECK(reg.Set("scripting.sandbox_instruction_limit", "40000", &err));
		CHECK(reg.Set("localization.default_locale", "zh-CN", &err));
		CHECK(reg.Set("localization.fallback_locale", "en", &err));
		CHECK(reg.Set("localization.supported_locales", "zh-CN, en", &err));
		CHECK(reg.Set("culling", "false", &err));
		CHECK(reg.Set("opengl_present_wait_ms", "8", &err));
		CHECK(reg.Set("vulkan_present_wait_ms", "6", &err));
		CHECK(!reg.Set("opengl_present_wait_ms", "-1", &err));
		CHECK(!reg.Set("vulkan_present_wait_ms", "4.5", &err));
		CHECK(!reg.Set("vulkan_present_wait_ms", "9000000000000000", &err));
		err.clear();
		CHECK(reg.Set("physics.gravity", "-12.5", &err));

		// Check singletons immediately reflect forward writes.
		CHECK(StreamingSettings::Get().MaxConcurrentLoads == 8u);
		CHECK(Near(StreamingSettings::Get().UnloadDistance, 480.0f));
		CHECK(InputSettings::Get().MapPath == "config/hero.weinput");
		CHECK(Near(AudioSettings::Get().MasterVolume, 0.65f));
		CHECK(AudioSettings::Get().MaxPhysicalVoices == 16u);
		CHECK(Near(NavigationSettings::Get().DefaultAgentRadius, 0.8f));
		CHECK(ScriptingSettings::Get().SandboxInstructionLimit == 40000ULL);
		CHECK(LocalizationSettings::Get().DefaultLocale == "zh-CN");
		CHECK(!RenderSettings::Get().Culling);
		CHECK(RenderSettings::Get().OpenGLPresentWaitMs == 8u);
		CHECK(RenderSettings::Get().VulkanPresentWaitMs == 6u);
		CHECK(Near(PhysicsSettings::Get().Gravity, -12.5f));

		// Flush save -> reload from disk -> verify persistence and comment preservation.
		CHECK(panel.FlushPendingSave(&err));
		CHECK(host.SnapshotSaveCount >= 1);
		const std::string savedYaml = ReadText(manifestPath);
		CHECK(savedYaml.find("# UI Two-Way Test Header") != std::string::npos);

		Asset::ProjectManifest diskManifest;
		CHECK(Asset::ProjectManifest::Load(manifestPath, &diskManifest, &err));
		CHECK(diskManifest.DisplayName == "TwoWay Showcase");
		CHECK(diskManifest.Window.Width == 1600u && diskManifest.Window.Height == 900u);
		CHECK(diskManifest.Window.Fullscreen);
		CHECK(diskManifest.Rendering.OpenGLPresentWaitMs == 8u);
		CHECK(diskManifest.Rendering.VulkanPresentWaitMs == 6u);
		CHECK(diskManifest.Packaging.DefaultProfile == "shipping");
		CHECK(diskManifest.Packaging.StripSourceTextures);
		CHECK(diskManifest.Packaging.OutputDir == "dist/game");
		CHECK(diskManifest.Plugins.Enabled == std::vector<std::string>({ "com.example.engine_fx" }));
		CHECK(diskManifest.Plugins.TolerateMissing == std::vector<std::string>({ "com.example.optional" }));
		CHECK(diskManifest.Streaming.MaxConcurrentLoads == 8u);
		CHECK(!diskManifest.Streaming.AsyncIO);
		CHECK(diskManifest.Input.MapPath == "config/hero.weinput");
		CHECK(diskManifest.Input.InvertMouseY);
		CHECK(Near(diskManifest.Audio.MasterVolume, 0.65f));
		CHECK(diskManifest.Audio.MaxPhysicalVoices == 16u);
		CHECK(diskManifest.Navigation.AutoRebuildOnLoad);
		CHECK(!diskManifest.Scripting.HotReloadEnabled);
		CHECK(diskManifest.Localization.SupportedLocales == std::vector<std::string>({ "zh-CN", "en" }));

		// Reverse Data Penetration: mutate C++ Engine singletons behind SettingsPanel's back.
		Asset::AudioSettingsData revAudio = AudioSettings::Get();
		revAudio.MasterVolume = 0.25f;
		revAudio.MaxPhysicalVoices = 12;
		AudioSettings::Set(revAudio);

		Asset::InputSettingsData revInput = InputSettings::Get();
		revInput.MapPath = "input/backend_override.weinput";
		revInput.MouseSensitivity = 3.2f;
		InputSettings::Set(revInput);

		Asset::RenderingSettings rendering = RenderSettings::Get();
		rendering.OpenGLPresentWaitMs = 5;
		rendering.VulkanPresentWaitMs = 3;
		RenderSettings::Set(rendering);
		ClickAccessNode(panel, host, ctx, "settings.category.rendering");
		const auto* waitNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.opengl_present_wait_ms"));
		CHECK(waitNode != nullptr && waitNode->Value == "5");
		CHECK(reg.ReadText("opengl_present_wait_ms") == "5");
		const auto* vkWaitNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.vulkan_present_wait_ms"));
		CHECK(vkWaitNode != nullptr && vkWaitNode->Value == "3");
		CHECK(reg.ReadText("vulkan_present_wait_ms") == "3");

		// Render Audio category -> assert accessibility node matches backend value!
		ClickAccessNode(panel, host, ctx, "settings.category.audio");
		const Wui::WuiAccessNode* masterVolNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.audio.master_volume"));
		CHECK(masterVolNode != nullptr);
		CHECK(std::fabs(std::atof(masterVolNode->Value.c_str()) - 0.25) < 0.02);
		const Wui::WuiAccessNode* voicesNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.audio.max_physical_voices"));
		CHECK(voicesNode != nullptr && voicesNode->Value == "12");

		// Render Input category -> assert Text/Path field accessibility node updated via SettingsUi sync!
		ClickAccessNode(panel, host, ctx, "settings.category.input");
		const Wui::WuiAccessNode* mapPathNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.input.map_path"));
		CHECK(mapPathNode != nullptr);
		CHECK(mapPathNode->Value == "input/backend_override.weinput");
		CHECK(reg.ReadText("input.map_path") == "input/backend_override.weinput");

		// Reset Scope -> verify UI, singletons, and disk revert to defaults.
		CHECK(Editor::ResetSettingsScope(Settings::SettingScope::Project, &err));
		CHECK(panel.FlushPendingSave(&err));
		RunPanelFrame(panel, host, ctx);
		CHECK(AudioSettings::Get().IsDefault());
		CHECK(InputSettings::Get().IsDefault());
		CHECK(StreamingSettings::Get().IsDefault());
		CHECK(NavigationSettings::Get().IsDefault());
		CHECK(ScriptingSettings::Get().IsDefault());
		CHECK(LocalizationSettings::Get().IsDefault());
		CHECK(RenderSettings::Get().Culling);
		CHECK(RenderSettings::Get().OpenGLPresentWaitMs == 0u);
		CHECK(RenderSettings::Get().VulkanPresentWaitMs == 0u);
		CHECK(Asset::ProjectManifest::Load(manifestPath, &diskManifest, &err));
		CHECK(diskManifest.Rendering.OpenGLPresentWaitMs == 0u);
		CHECK(diskManifest.Rendering.VulkanPresentWaitMs == 0u);
		const Wui::WuiAccessNode* resetMapNode = Wui::WuiAccessibility::Get().Find(Wui::HashId("settings.input.map_path"));
		CHECK(resetMapNode != nullptr && resetMapNode->Value == "input.weinput");

		ResetAllSettingsSingletons();
		Wui::WuiAccessibility::Get().SetEnabled(false);
		std::error_code ec;
		fs::remove_all(root, ec);
		std::printf("[PASS] TestSettingsPanelTwoWayAndPersistence\n");
	}
}

void RunAssetReferenceFieldTests();
void RunAssetFavoritesTests();
void RunAssetPickerModalTests();
void RunAssetOpenServiceTests();

int main()
{
	World::Log::Init();
	try
	{
		TestMemoryReadout();
		TestSystemReadout();
		TestBackwardCompatibility();
		TestManifestRoundTripAndValidation();
		TestSubsystemLinkages();
		TestSettingsPanelTwoWayAndPersistence();
		TestSettingsCloseAndChannels();
		TestManifestRevisionSafety();
		TestUiEntrySettings();
		RunAssetReferenceFieldTests();
		RunAssetOpenServiceTests();
		RunAssetFavoritesTests();
		RunAssetPickerModalTests();
		TestEditorPreferenceDefaults();
		std::printf("World.ProjectSettings: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.ProjectSettings: FAILED: %s\n", error.what());
		return 1;
	}
}
