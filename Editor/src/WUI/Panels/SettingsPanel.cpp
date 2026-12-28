#include "wldpch.h"
#include "WUI/Panels/SettingsPanel.h"

#include "WUI/Shell/SettingsUi.h"
#include "World/Audio/AudioSettings.h"
#include "World/Core/KeyCodes.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Settings/SettingsRegistry.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiHost.h"
#include "World/Utils/Paths.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace World
{
	namespace
	{
		const SettingsPanel* s_RegistryOwner = nullptr;

		double SettingsNowSeconds()
		{
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}
	}

	SettingsPanel::~SettingsPanel()
	{
		if (s_RegistryOwner == this)
		{
			Settings::SettingsRegistry& registry = Settings::SettingsRegistry::Get();
			registry.ClearScope(Settings::SettingScope::Project);
			registry.ClearScope(Settings::SettingScope::Import);
			registry.ClearScope(Settings::SettingScope::World);
			s_RegistryOwner = nullptr;
		}
	}

	void SettingsPanel::ClaimRegistryOwnership()
	{
		s_RegistryOwner = this;
	}

	void SettingsPanel::SyncFromEngine()
	{
		if (RenderSettings::Generation() != m_LastRenderGen)
		{
			m_Manifest.Rendering = RenderSettings::Get();
			m_LastRenderGen = RenderSettings::Generation();
		}
		if (PhysicsSettings::Generation() != m_LastPhysicsGen)
		{
			m_Manifest.Physics = PhysicsSettings::Get();
			m_LastPhysicsGen = PhysicsSettings::Generation();
			if (m_Manifest.Physics.Channels.Profiles.empty())
				EnsureDefaultProfiles();
		}
		if (StreamingSettings::Generation() != m_LastStreamingGen)
		{
			m_Manifest.Streaming = StreamingSettings::Get();
			m_LastStreamingGen = StreamingSettings::Generation();
		}
		if (InputSettings::Generation() != m_LastInputGen)
		{
			m_Manifest.Input = InputSettings::Get();
			m_LastInputGen = InputSettings::Generation();
		}
		if (AudioSettings::Generation() != m_LastAudioGen)
		{
			m_Manifest.Audio = AudioSettings::Get();
			m_LastAudioGen = AudioSettings::Generation();
		}
		if (NavigationSettings::Generation() != m_LastNavigationGen)
		{
			m_Manifest.Navigation = NavigationSettings::Get();
			m_LastNavigationGen = NavigationSettings::Generation();
		}
		if (ScriptingSettings::Generation() != m_LastScriptingGen)
		{
			m_Manifest.Scripting = ScriptingSettings::Get();
			m_LastScriptingGen = ScriptingSettings::Generation();
		}
		if (LocalizationSettings::Generation() != m_LastLocalizationGen)
		{
			m_Manifest.Localization = LocalizationSettings::Get();
			m_LastLocalizationGen = LocalizationSettings::Generation();
		}
	}

	bool SettingsPanel::FlushPendingSave(std::string* message)
	{
		m_PendingSave = false;
		if (!m_Host)
		{
			const std::string err = "settings panel is not wired to a host";
			m_Status = err;
			m_StatusIsError = true;
			if (message) *message = err;
			return false;
		}

		std::string saveMessage;
		if (m_Host->SaveProjectSettingsSnapshot(m_Manifest, &saveMessage))
		{
			m_Status = Wui::Tr("settings.status.saved", "Saved automatically to project.we.yaml");
			m_StatusIsError = false;
			if (message) *message = saveMessage;
			return true;
		}

		m_Status = saveMessage.empty()
			? Wui::Tr("settings.status.save_failed", "Save failed")
			: saveMessage;
		m_StatusIsError = true;
		if (message) *message = m_Status;
		return false;
	}

	void SettingsPanel::RegisterImportSettings()
	{
		ClaimRegistryOwnership();
		using Settings::SettingApply;
		using Settings::SettingDescriptor;
		using Settings::SettingsRegistry;
		using Settings::SettingScope;
		using Settings::SettingType;
		using ReadFn = std::function<std::string()>;
		using WriteFn = std::function<bool(const std::string&, std::string*)>;
		using FlagFn = std::function<bool()>;

		SettingsRegistry& registry = SettingsRegistry::Get();
		registry.ClearScope(SettingScope::Import);

		static const Asset::ModelImportSettings importDefaults;
		const auto sameAsDefault = [this](const std::function<bool(const Asset::ModelImportSettings&,
			const Asset::ModelImportSettings&)>& compare)
		{
			return FlagFn([this, compare] { return compare(m_Manifest.ImportDefaults, importDefaults); });
		};

		auto describe = [](const char* id, SettingType type, SettingApply apply, const char* label,
			const char* tooltip, const char* unit, double min, double max, double step)
		{
			SettingDescriptor descriptor;
			descriptor.Id = id;
			descriptor.Group = "Model";
			descriptor.Type = type;
			descriptor.Scope = SettingScope::Import;
			descriptor.Apply = apply;
			descriptor.Label = label;
			descriptor.Tooltip = tooltip;
			descriptor.Unit = unit;
			descriptor.Min = min;
			descriptor.Max = max;
			descriptor.Step = step;
			return descriptor;
		};
		auto registerRow = [&registry](SettingDescriptor descriptor, ReadFn read, WriteFn write,
			FlagFn isDefault, FlagFn reset)
		{
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			registry.Register(std::move(descriptor));
		};

		registerRow(describe("import.model.scale", SettingType::Float, SettingApply::Immediate,
				"Model Scale",
				"Model scale\nScales the source during import and bakes it into geometry and nodes (not a runtime scale).\nDefault: 1.0. Applies on the next import.",
				"x", 0.001, 1000.0, 0.1),
			[this] { return std::to_string(m_Manifest.ImportDefaults.Scale); },
			[this](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed <= 0.0f)
				{
					if (error) *error = Wui::Tr("settings.import.model.scale.error",
						"Scale must be a positive number");
					return false;
				}
				m_Manifest.ImportDefaults.Scale = parsed;
				return true;
			},
			sameAsDefault([](const Asset::ModelImportSettings& a, const Asset::ModelImportSettings& b)
				{ return std::fabs(a.Scale - b.Scale) < 1e-4f; }),
			[this] { m_Manifest.ImportDefaults.Scale = importDefaults.Scale; return true; });

		{
			SettingDescriptor descriptor = describe("import.model.up_axis", SettingType::Enum,
				SettingApply::Immediate, "Source Up Axis",
				"Source up axis\nY = engine coordinates; Z = rotated -90 deg around X during import (Blender/DCC default).\nDefault: Y.",
				"", 0.0, 0.0, 0.0);
			descriptor.Options = {
				{ "y", "Y (engine)" },
				{ "z", "Z (convert)" },
			};
			registerRow(std::move(descriptor),
				[this] { return m_Manifest.ImportDefaults.UpAxis == 1 ? "z" : "y"; },
				[this](const std::string& value, std::string*)
				{
					m_Manifest.ImportDefaults.UpAxis = value == "z" ? 1 : 0;
					return true;
				},
				sameAsDefault([](const Asset::ModelImportSettings& a, const Asset::ModelImportSettings& b)
					{ return a.UpAxis == b.UpAxis; }),
				[this] { m_Manifest.ImportDefaults.UpAxis = importDefaults.UpAxis; return true; });
		}

		struct BoolRow
		{
			const char* Id;
			const char* Label;
			const char* Tooltip;
			bool Asset::ModelImportSettings::* Field;
		};
		static const BoolRow boolRows[] = {
			{ "import.model.export_materials", "Export Materials",
				"Export materials\nCreate or reuse .wmat material assets on import; when off, material slots remain empty.\nDefault: on.",
				&Asset::ModelImportSettings::ExportMaterials },
			{ "import.model.export_textures", "Export Textures",
				"Export textures\nExtract embedded or referenced textures into the content directory; when off, texture paths stay empty.\nDefault: on.",
				&Asset::ModelImportSettings::ExportTextures },
			{ "import.model.import_animations", "Import Animations",
				"Import animations\nBake source animation clips into fixed-rate keyframe tracks.\nDefault: on.",
				&Asset::ModelImportSettings::ImportAnimations },
			{ "import.model.import_skins", "Import Skins",
				"Import skeleton\nWhen off, skinned meshes are treated as static (skeleton/skin data is not written).\nDefault: on.",
				&Asset::ModelImportSettings::ImportSkins },
			{ "import.model.generate_normals", "Generate Normals",
				"Generate normals\nFill missing normals from face normals; when off, missing normals cause an error.\nDefault: on.",
				&Asset::ModelImportSettings::GenerateNormals },
			{ "import.model.reuse_materials", "Reuse Materials",
				"Reuse materials\nHash content before import and reuse an existing material path when identical content exists.\nDefault: on.",
				&Asset::ModelImportSettings::ReuseMaterials },
			{ "import.model.reuse_textures", "Reuse Textures",
				"Reuse textures\nSame policy as materials: identical texture content reuses the same file.\nDefault: on.",
				&Asset::ModelImportSettings::ReuseTextures },
		};
		for (const BoolRow& row : boolRows)
		{
			bool Asset::ModelImportSettings::* field = row.Field;
			registerRow(describe(row.Id, SettingType::Bool, SettingApply::Immediate, row.Label, row.Tooltip,
					"", 0.0, 0.0, 0.0),
				[this, field] { return (m_Manifest.ImportDefaults.*field) ? "true" : "false"; },
				[this, field](const std::string& value, std::string*)
				{
					m_Manifest.ImportDefaults.*field = value == "true";
					return true;
				},
				FlagFn([this, field] { return (m_Manifest.ImportDefaults.*field) == (importDefaults.*field); }),
				FlagFn([this, field] { m_Manifest.ImportDefaults.*field = importDefaults.*field; return true; }));
		}

		registerRow(describe("import.model.animation_sample_rate", SettingType::Float,
				SettingApply::Immediate, "Animation Sample Rate",
				"Animation sample rate\nResample animations into uniform keyframes during import (1-120 Hz).\nDefault: 30 Hz.",
				"Hz", 1.0, 120.0, 1.0),
			[this] { return std::to_string(m_Manifest.ImportDefaults.AnimationSampleRate); },
			[this](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 1.0f || parsed > 120.0f)
				{
					if (error) *error = Wui::Tr("settings.import.model.animation_sample_rate.error",
						"Sample rate must be in [1, 120] Hz");
					return false;
				}
				m_Manifest.ImportDefaults.AnimationSampleRate = parsed;
				return true;
			},
			sameAsDefault([](const Asset::ModelImportSettings& a, const Asset::ModelImportSettings& b)
				{ return std::fabs(a.AnimationSampleRate - b.AnimationSampleRate) < 1e-4f; }),
			[this] { m_Manifest.ImportDefaults.AnimationSampleRate = importDefaults.AnimationSampleRate; return true; });

		{
			SettingDescriptor descriptor = describe("import.model.shared_material_folder", SettingType::Text,
				SettingApply::Immediate, "Shared Material Folder",
				"Shared Material Directory\nAdditional lookup scope for reuse (relative to the content root, e.g. materials/shared).\nEmpty = search only the import destination.",
				"", 0.0, 0.0, 0.0);
			registerRow(std::move(descriptor),
				[this] { return m_Manifest.ImportDefaults.SharedMaterialFolder; },
				[this](const std::string& value, std::string*)
				{
					m_Manifest.ImportDefaults.SharedMaterialFolder = value;
					return true;
				},
				sameAsDefault([](const Asset::ModelImportSettings& a, const Asset::ModelImportSettings& b)
					{ return a.SharedMaterialFolder == b.SharedMaterialFolder; }),
				[this] { m_Manifest.ImportDefaults.SharedMaterialFolder = importDefaults.SharedMaterialFolder; return true; });
		}
	}

	void SettingsPanel::OpenUiEntry(bool world)
	{
		m_Tab = world ? 3 : 0;
		if (!world) m_ProjectCategory = 1;
		auto& page = world ? m_WorldPage : m_Page;
		page = {};
		page.Search = "ui_entry";
		m_UiDocumentsDirty = true;
	}

	void SettingsPanel::RegisterUiEntry(bool world)
	{
		using namespace Settings;
		SettingDescriptor descriptor;
		descriptor.Id = world ? "world.ui_entry" : "project.ui_entry";
		descriptor.Group = world ? "Scripting" : "Startup";
		descriptor.Scope = world ? SettingScope::World : SettingScope::Project;
		descriptor.Apply = SettingApply::NextPlay;
		descriptor.Type = SettingType::Enum;
		descriptor.Searchable = true;
		descriptor.Label = world ? "Level UI entry" : "Default UI entry";
		descriptor.Tooltip = world
			? "First UI page when this level becomes primary. Inherit the project by default, choose a saved layout, or let scripts open it. Save the level to keep changes."
			: "Default first page for levels that inherit it. The default preserves existing startup behavior. Script managed opens no automatic page. This does not change the start scene.";
		descriptor.Read = [this, world]() -> std::string {
			if (!world) return m_Manifest.UiEntry;
			const auto scene = m_Host ? m_Host->GetActiveScene() : nullptr;
			return scene ? scene->GetWorldSettings().UiEntry : std::string();
		};
		const auto enabled = [this, world]() {
			return m_Host && !m_Host->IsReadOnlyMode() && (!world || m_Host->GetActiveScene() != nullptr);
		};
		descriptor.IsEnabled = enabled;
		descriptor.DisabledReason = "Stop Play or Simulate and open an editable level.";
		descriptor.Options.push_back({ "", world ? Wui::Tr("settings.ui_entry.inherit", "Inherit project")
			: Wui::Tr("settings.ui_entry.legacy", "Keep existing startup") });
		descriptor.Options.push_back({ "script", Wui::Tr("settings.ui_entry.script", "Script managed") });
		for (const auto& path : m_UiDocuments)
			descriptor.Options.push_back({ path, path });
		const auto selected = descriptor.Read();
		if (world) m_UiWorldSelection = selected;
		if (!selected.empty() && selected != "script" &&
			!std::binary_search(m_UiDocuments.begin(), m_UiDocuments.end(), selected))
			descriptor.Options.push_back({ selected, Wui::Tr("settings.ui_entry.missing", "Missing") + " · " + selected });
		descriptor.Write = [this, world, enabled](const std::string& value, std::string* error)
		{
			const auto fail = [&](const std::string& message) {
				m_Status = message;
				m_StatusIsError = true;
				if (error) *error = message;
				return false;
			};
			if (!enabled()) return fail("UI entry is read-only while playing or without a level");
			const auto decision = UI::ResolveUiEntry(value, {});
			if (decision.Mode == UI::UiEntryMode::Invalid) return fail(decision.Error);
			if (decision.Mode == UI::UiEntryMode::Document)
			{
				const auto& root = Paths::AssetRoot();
				std::filesystem::path logical;
				std::string reason;
				UI::UiDocument draft;
				// Validate the saved layout and its UI-only scripts exactly as a
				// page open would, without replacing the active Play host.
				UiHost validation;
				validation.InitializeSimulation(root);
				if (!UI::UiDocumentLogicalPath(root, std::filesystem::u8path(decision.Target), logical, &reason) ||
					!UI::UiDocumentIO::LoadFile(root / logical, draft, &reason) ||
					!validation.OpenDraft(draft, logical, &reason))
					return fail(value + " — " + reason);
			}
			const auto& normalized = decision.Mode == UI::UiEntryMode::Document ? decision.Target : value;
			if (world)
			{
				m_Host->GetActiveScene()->GetWorldSettings().UiEntry = normalized;
				m_Host->MarkDocumentDirty();
				m_UiWorldSelection = normalized;
				return true;
			}
			const auto previous = m_Manifest.UiEntry;
			m_Manifest.UiEntry = normalized;
			// Play can start on the next input edge, before the normal debounce.
			const bool pending = m_PendingSave;
			if (FlushPendingSave(error)) return true;
			m_Manifest.UiEntry = previous;
			m_PendingSave = pending;
			return false;
		};
		descriptor.IsDefault = [read = descriptor.Read] { return read().empty(); };
		descriptor.Reset = [write = descriptor.Write] { return write({}, nullptr); };
		SettingsRegistry::Get().Register(std::move(descriptor));
	}

	void SettingsPanel::RegisterWorldSettings()
	{
		ClaimRegistryOwnership();
		using Settings::SettingApply;
		using Settings::SettingDescriptor;
		using Settings::SettingsRegistry;
		using Settings::SettingScope;
		using Settings::SettingType;

		SettingsRegistry& registry = SettingsRegistry::Get();
		registry.ClearScope(SettingScope::World);
		RegisterUiEntry(true);

		const auto worldOf = [this]() -> Scene*
		{
			if (!m_Host)
				return nullptr;
			const Ref<Scene> scene = m_Host->GetActiveScene();
			return scene.get();
		};

		{
			SettingDescriptor descriptor;
			descriptor.Id = "world.physics.debug";
			descriptor.Group = "Physics";
			descriptor.Type = SettingType::Bool;
			descriptor.Scope = SettingScope::World;
			descriptor.Apply = SettingApply::Immediate;
			descriptor.Label = "Physics Debug Draw";
			descriptor.Tooltip = "Physics debug wireframes\nDraw collider and contact world-space lines in the viewport.\nDefault: off. Visible in Play/Simulate.";
			descriptor.Read = [worldOf]()
			{
				const Scene* scene = worldOf();
				return (scene && scene->GetWorldSettings().PhysicsDebug) ? "true" : "false";
			};
			descriptor.Write = [worldOf](const std::string& value, std::string* error)
			{
				Scene* scene = worldOf();
				if (!scene)
				{
					if (error) *error = Wui::Tr("settings.world.no_scene",
						"No scene is open — open a .wlevel first");
					return false;
				}
				scene->GetWorldSettings().PhysicsDebug = value == "true";
				return true;
			};
			descriptor.IsDefault = [worldOf]
			{
				const Scene* scene = worldOf();
				return !scene || !scene->GetWorldSettings().PhysicsDebug;
			};
			descriptor.Reset = [worldOf]
			{
				Scene* scene = worldOf();
				if (!scene) return false;
				scene->GetWorldSettings().PhysicsDebug = false;
				return true;
			};
			descriptor.IsEnabled = [worldOf] { return worldOf() != nullptr; };
			descriptor.DisabledReason = "No scene is open — open a .wlevel first";
			registry.Register(std::move(descriptor));
		}

		auto modeIsCustom = [worldOf]()
		{
			const Scene* scene = worldOf();
			return scene && scene->GetWorldSettings().HasGravityOverride();
		};
		{
			SettingDescriptor descriptor;
			descriptor.Id = "world.physics.gravity_mode";
			descriptor.Group = "Physics";
			descriptor.Type = SettingType::Enum;
			descriptor.Scope = SettingScope::World;
			descriptor.Apply = SettingApply::NextPlay;
			descriptor.Label = "Scene Gravity";
			descriptor.Tooltip = "Scene gravity mode\nFollow project = use physics.gravity from project.we.yaml;\nCustom = override gravity for this level only.\nDefault: Follow project. Applies on next Play.";
			descriptor.Options = {
				{ "project", "Follow project" },
				{ "custom", "Custom" },
			};
			descriptor.Read = [modeIsCustom] { return modeIsCustom() ? "custom" : "project"; };
			descriptor.Write = [worldOf](const std::string& value, std::string* error)
			{
				Scene* scene = worldOf();
				if (!scene)
				{
					if (error) *error = Wui::Tr("settings.world.no_scene",
						"No scene is open — open a .wlevel first");
					return false;
				}
				if (value == "custom")
				{
					if (!scene->GetWorldSettings().HasGravityOverride())
						scene->GetWorldSettings().Gravity = PhysicsSettings::Get().Gravity;
				}
				else
				{
					scene->GetWorldSettings().Gravity = std::numeric_limits<float>::quiet_NaN();
				}
				return true;
			};
			descriptor.IsDefault = [modeIsCustom] { return !modeIsCustom(); };
			descriptor.Reset = [worldOf]
			{
				Scene* scene = worldOf();
				if (!scene) return false;
				scene->GetWorldSettings().Gravity = std::numeric_limits<float>::quiet_NaN();
				return true;
			};
			descriptor.IsEnabled = [worldOf] { return worldOf() != nullptr; };
			descriptor.DisabledReason = "No scene is open — open a .wlevel first";
			registry.Register(std::move(descriptor));
		}
		{
			SettingDescriptor descriptor;
			descriptor.Id = "world.physics.gravity";
			descriptor.Group = "Physics";
			descriptor.Type = SettingType::Float;
			descriptor.Scope = SettingScope::World;
			descriptor.Apply = SettingApply::NextPlay;
			descriptor.Label = "Scene Gravity Value";
			descriptor.Tooltip = "Scene gravity value\nY-axis acceleration (m/s^2); active only when Scene Gravity is Custom.\nDefault: Follow project. Applies on next Play.";
			descriptor.Unit = "m/s^2";
			descriptor.Min = -100.0;
			descriptor.Max = 100.0;
			descriptor.Step = 0.1;
			descriptor.Read = [worldOf, modeIsCustom]
			{
				const Scene* scene = worldOf();
				if (!scene)
					return std::string("0");
				if (!modeIsCustom())
					return std::to_string(PhysicsSettings::Get().Gravity);
				return std::to_string(scene->GetWorldSettings().Gravity);
			};
			descriptor.Write = [worldOf](const std::string& value, std::string* error)
			{
				Scene* scene = worldOf();
				if (!scene)
				{
					if (error) *error = Wui::Tr("settings.world.no_scene",
						"No scene is open — open a .wlevel first");
					return false;
				}
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed))
				{
					if (error) *error = Wui::Tr("settings.world.physics.gravity.error",
						"Gravity must be a finite number");
					return false;
				}
				scene->GetWorldSettings().Gravity = parsed;
				return true;
			};
			descriptor.IsEnabled = [modeIsCustom] { return modeIsCustom(); };
			descriptor.DisabledReason = "Gravity mode is 'Follow project' — switch it to Custom first";
			registry.Register(std::move(descriptor));
		}
		{
			SettingDescriptor descriptor;
			descriptor.Id = "world.scripting.level_script";
			descriptor.Group = "Scripting";
			descriptor.Type = SettingType::Path;
			descriptor.Scope = SettingScope::World;
			descriptor.Apply = SettingApply::NextPlay;
			descriptor.Label = "Level Script";
			descriptor.Tooltip = "Level Script\n"
				"Optional level-scoped Luau orchestration script path (e.g. scripts/levels/ScriptingShowcase.luau).\n"
				"Automatically loaded when entering Play on this level and unloaded when leaving the level.\n"
				"Default: empty. Takes effect on next Play.";
			descriptor.Read = [worldOf]
			{
				const Scene* scene = worldOf();
				return scene ? scene->GetWorldSettings().LevelScript : std::string();
			};
			descriptor.Write = [worldOf](const std::string& value, std::string* error)
			{
				Scene* scene = worldOf();
				if (!scene)
				{
					if (error) *error = Wui::Tr("settings.world.no_scene",
						"No scene is open — open a .wlevel first");
					return false;
				}
				std::string normalized = value;
				while (!normalized.empty() && (normalized.front() == ' ' || normalized.front() == '\t'))
					normalized.erase(normalized.begin());
				while (!normalized.empty() && (normalized.back() == ' ' || normalized.back() == '\t'))
					normalized.pop_back();
				std::replace(normalized.begin(), normalized.end(), '\\', '/');
				scene->GetWorldSettings().LevelScript = std::move(normalized);
				return true;
			};
			descriptor.IsDefault = [worldOf]
			{
				const Scene* scene = worldOf();
				return !scene || scene->GetWorldSettings().LevelScript.empty();
			};
			descriptor.Reset = [worldOf]
			{
				Scene* scene = worldOf();
				if (!scene) return false;
				scene->GetWorldSettings().LevelScript.clear();
				return true;
			};
			descriptor.IsEnabled = [worldOf] { return worldOf() != nullptr; };
			descriptor.DisabledReason = "No scene is open — open a .wlevel first";
			registry.Register(std::move(descriptor));
		}
	}

	void SettingsPanel::EnsureDefaultProfiles()
	{
		if (m_Manifest.Physics.Channels.Profiles.empty())
		{
			m_Manifest.Physics.Channels = Asset::CollisionChannelConfig::Default();
		}
	}

	void SettingsPanel::RenderCollisionTab(Wui::WuiContext& ctx, const Wui::WuiRect& page,
		const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		EnsureDefaultProfiles();

		const float subTabH = 28.0f;
		const Wui::WuiRect subTabRect { page.X, page.Y, page.W, subTabH };
		std::vector<std::string> subTabs = {
			Wui::Tr("settings.collision.subtab.matrix", "Collision Matrix"),
			Wui::Tr("settings.collision.subtab.profiles", "Collision Profiles")
		};
		Wui::TabBar(ctx, Wui::HashId("settings.collision.subtabs"), subTabRect, subTabs, m_CollisionSubTab, theme);

		const Wui::WuiRect subPage { page.X, page.Y + 32.0f, page.W, std::max(60.0f, page.H - 32.0f) };
		if (m_CollisionSubTab == 1)
		{
			RenderCollisionProfiles(ctx, subPage, theme, host);
			return;
		}

		auto& channels = m_Manifest.Physics.Channels;
		auto commitPhysics = [this]()
		{
			PhysicsSettings::Set(m_Manifest.Physics);
			m_LastPhysicsGen = PhysicsSettings::Generation();
			m_PendingSave = true;
			m_LastChangeSeconds = SettingsNowSeconds();
			m_Status = Wui::Tr("settings.status.applied", "Applied — saving...");
			m_StatusIsError = false;
		};

		std::vector<uint8_t> activeObjectChannels;
		std::vector<uint8_t> activeTraceChannels;
		std::vector<uint8_t> activeAllChannels;
		activeObjectChannels.reserve(Asset::CollisionChannelConfig::kTraceChannelStart);
		activeTraceChannels.reserve(Asset::CollisionChannelConfig::kMaxChannels - Asset::CollisionChannelConfig::kTraceChannelStart);
		activeAllChannels.reserve(Asset::CollisionChannelConfig::kMaxChannels);

		for (uint8_t i = 0; i < static_cast<uint8_t>(Asset::CollisionChannelConfig::kMaxChannels); ++i)
		{
			if (!channels.ChannelNames[i].empty())
			{
				activeAllChannels.push_back(i);
				if (channels.GetChannelType(i) == Asset::CollisionChannelType::Trace ||
					i >= Asset::CollisionChannelConfig::kTraceChannelStart)
				{
					activeTraceChannels.push_back(i);
				}
				else
				{
					activeObjectChannels.push_back(i);
				}
			}
		}
		if (activeObjectChannels.empty())
		{
			channels.SetChannelName(0, "Default");
			channels.SetChannelType(0, Asset::CollisionChannelType::Object);
			activeObjectChannels.push_back(0);
			activeAllChannels.push_back(0);
		}

		float curY = subPage.Y;
		float curX = subPage.X;

		const bool isObj = (m_ChannelFilter == 0);
		const bool isTrace = (m_ChannelFilter == 1);
		const bool isAll = (m_ChannelFilter == 2);

		if (Wui::ButtonEx(ctx, Wui::HashId("settings.collision.filter.obj"),
			{ curX, curY, 144.0f, 24.0f },
			Wui::Tr("settings.collision.filter.obj", "Object Channels (0..47)"), theme, true, isObj,
			Wui::Tr("settings.collision.filter.obj.tooltip",
				"Filter to Object channels (physical rigid bodies and collision shapes)")))
		{
			m_ChannelFilter = 0;
		}
		curX += 148.0f;

		if (Wui::ButtonEx(ctx, Wui::HashId("settings.collision.filter.trace"),
			{ curX, curY, 140.0f, 24.0f },
			Wui::Tr("settings.collision.filter.trace", "Trace Channels (48..63)"), theme, true, isTrace,
			Wui::Tr("settings.collision.filter.trace.tooltip",
				"Filter to Trace channels (Visibility, Camera, WeaponBullet, rays and sweep queries)")))
		{
			m_ChannelFilter = 1;
		}
		curX += 144.0f;

		if (Wui::ButtonEx(ctx, Wui::HashId("settings.collision.filter.all"),
			{ curX, curY, 116.0f, 24.0f },
			Wui::Tr("settings.collision.filter.all", "All Channels (0..63)"), theme, true, isAll,
			Wui::Tr("settings.collision.filter.all.tooltip",
				"Display full 64-channel cross-category matrix")))
		{
			m_ChannelFilter = 2;
		}
		curX += 124.0f;

		char countBuf[128] = {};
		std::snprintf(countBuf, sizeof(countBuf), "%d Active (%d Obj, %d Trace)",
			static_cast<int>(activeAllChannels.size()),
			static_cast<int>(activeObjectChannels.size()),
			static_cast<int>(activeTraceChannels.size()));
		Wui::Label(ctx, { curX + 4.0f, curY + 5.0f }, countBuf, theme.TextMuted, 12.0f);

		curY = subPage.Y + 28.0f;
		curX = subPage.X;

		if (Wui::Button(ctx, Wui::HashId("settings.collision.reset"),
			{ curX, curY, 104.0f, 24.0f },
			Wui::Tr("settings.collision.reset", "Reset Defaults"), theme))
		{
			channels = Asset::CollisionChannelConfig::Default();
			EnsureDefaultProfiles();
			commitPhysics();
		}
		Wui::Tooltip(ctx, { curX, curY, 104.0f, 24.0f },
			Wui::Tr("settings.collision.reset.tooltip",
				"Reset all collision channels, matrix, and profiles to factory defaults"));
		curX += 108.0f;

		if (Wui::Button(ctx, Wui::HashId("settings.collision.all_block"),
			{ curX, curY, 84.0f, 24.0f },
			Wui::Tr("settings.collision.all_block", "All Block"), theme))
		{
			const auto& targetCols = (m_ChannelFilter == 1)
				? (activeObjectChannels.empty() ? activeTraceChannels : activeObjectChannels)
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);
			const auto& targetRows = (m_ChannelFilter == 1) ? activeTraceChannels
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);

			for (uint8_t a : targetRows)
				for (uint8_t b : targetCols)
					channels.SetCollisionResponse(a, b, Asset::CollisionResponse::Block);
			commitPhysics();
		}
		Wui::Tooltip(ctx, { curX, curY, 84.0f, 24.0f },
			Wui::Tr("settings.collision.all_block.tooltip",
				"Set collision response between active channels to Block"));
		curX += 88.0f;

		if (Wui::Button(ctx, Wui::HashId("settings.collision.all_overlap"),
			{ curX, curY, 88.0f, 24.0f },
			Wui::Tr("settings.collision.all_overlap", "All Overlap"), theme))
		{
			const auto& targetCols = (m_ChannelFilter == 1)
				? (activeObjectChannels.empty() ? activeTraceChannels : activeObjectChannels)
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);
			const auto& targetRows = (m_ChannelFilter == 1) ? activeTraceChannels
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);

			for (uint8_t a : targetRows)
				for (uint8_t b : targetCols)
					channels.SetCollisionResponse(a, b, Asset::CollisionResponse::Overlap);
			commitPhysics();
		}
		Wui::Tooltip(ctx, { curX, curY, 88.0f, 24.0f },
			Wui::Tr("settings.collision.all_overlap.tooltip",
				"Set collision response between active channels to Overlap"));
		curX += 92.0f;

		if (Wui::Button(ctx, Wui::HashId("settings.collision.all_ignore"),
			{ curX, curY, 84.0f, 24.0f },
			Wui::Tr("settings.collision.all_ignore", "All Ignore"), theme))
		{
			const auto& targetCols = (m_ChannelFilter == 1)
				? (activeObjectChannels.empty() ? activeTraceChannels : activeObjectChannels)
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);
			const auto& targetRows = (m_ChannelFilter == 1) ? activeTraceChannels
				: ((m_ChannelFilter == 0) ? activeObjectChannels : activeAllChannels);

			for (uint8_t a : targetRows)
				for (uint8_t b : targetCols)
					channels.SetCollisionResponse(a, b, Asset::CollisionResponse::Ignore);
			commitPhysics();
		}
		Wui::Tooltip(ctx, { curX, curY, 84.0f, 24.0f },
			Wui::Tr("settings.collision.all_ignore.tooltip",
				"Set collision response between active channels to Ignore"));
		curX += 88.0f;

		const std::string viewLabel = m_CollisionTriangleOnly
			? Wui::Tr("settings.collision.view_triangle", "View: Triangle")
			: Wui::Tr("settings.collision.view_full", "View: Full Grid");
		if (Wui::Button(ctx, Wui::HashId("settings.collision.view_mode"),
			{ curX, curY, 116.0f, 24.0f }, viewLabel, theme))
		{
			m_CollisionTriangleOnly = !m_CollisionTriangleOnly;
		}
		Wui::Tooltip(ctx, { curX, curY, 116.0f, 24.0f },
			Wui::Tr("settings.collision.view_mode.tooltip",
				"Toggle between Full Matrix and Lower Triangle view"));
		curX += 120.0f;

		char profBtnBuf[64] = {};
		std::snprintf(profBtnBuf, sizeof(profBtnBuf), "Profiles (%d)...",
			static_cast<int>(channels.Profiles.size()));
		if (Wui::Button(ctx, Wui::HashId("settings.collision.goto_profiles"),
			{ curX, curY, 112.0f, 24.0f }, profBtnBuf, theme))
		{
			m_CollisionSubTab = 1;
		}
		Wui::Tooltip(ctx, { curX, curY, 112.0f, 24.0f },
			Wui::Tr("settings.collision.goto_profiles.tooltip", "Switch to Collision Profiles selector and manager"));

		const float contentTop = subPage.Y + 56.0f;
		const float contentH = std::max(60.0f, subPage.H - 56.0f);
		const bool narrow = subPage.W < 640.0f;
		const float listW = narrow ? subPage.W : 260.0f;
		const float listH = narrow ? 160.0f : contentH;
		const Wui::WuiRect listRect { subPage.X, contentTop, listW, listH };

		const float matrixX = narrow ? subPage.X : subPage.X + listW + 12.0f;
		const float matrixY = narrow ? contentTop + listH + 8.0f : contentTop;
		const float matrixW = narrow ? subPage.W : subPage.W - listW - 12.0f;
		const float matrixH = narrow ? std::max(60.0f, contentH - listH - 8.0f) : contentH;
		const Wui::WuiRect matrixRect { matrixX, matrixY, matrixW, matrixH };

		{
			Wui::Label(ctx, { listRect.X + 2.0f, listRect.Y + 3.0f },
				Wui::Tr("settings.collision.channels", "Active Channels"), theme.Text, 13.0f);

			const std::string filterLabel = m_ShowAllChannels
				? Wui::Tr("settings.collision.show_all", "All Slots")
				: Wui::Tr("settings.collision.show_active", "Active");
			if (Wui::Button(ctx, Wui::HashId("settings.collision.ch.filter"),
				{ listRect.X + listRect.W - 136.0f, listRect.Y, 64.0f, 20.0f }, filterLabel, theme))
			{
				m_ShowAllChannels = !m_ShowAllChannels;
			}
			Wui::Tooltip(ctx, { listRect.X + listRect.W - 136.0f, listRect.Y, 64.0f, 20.0f },
				Wui::Tr("settings.collision.ch.filter.tooltip",
					"Toggle between active channels and all available slots in category"));

			int nextFreeSlot = -1;
			const uint8_t rangeStart = (m_ChannelFilter == 1) ? static_cast<uint8_t>(Asset::CollisionChannelConfig::kTraceChannelStart) : 0u;
			const uint8_t rangeEnd = (m_ChannelFilter == 0)
				? static_cast<uint8_t>(Asset::CollisionChannelConfig::kTraceChannelStart)
				: static_cast<uint8_t>(Asset::CollisionChannelConfig::kMaxChannels);
			for (uint8_t i = rangeStart; i < rangeEnd; ++i)
			{
				if (channels.ChannelNames[i].empty())
				{
					nextFreeSlot = static_cast<int>(i);
					break;
				}
			}

			if (nextFreeSlot != -1)
			{
				if (Wui::Button(ctx, Wui::HashId("settings.collision.ch.add"),
					{ listRect.X + listRect.W - 68.0f, listRect.Y, 68.0f, 20.0f },
					Wui::Tr("settings.collision.add", "+ Add Slot"), theme))
				{
					const uint8_t slot = static_cast<uint8_t>(nextFreeSlot);
					const bool isSlotTrace = (slot >= Asset::CollisionChannelConfig::kTraceChannelStart);
					const std::string defName = (isSlotTrace ? "Trace_" : "Object_") + std::to_string(slot);
					channels.SetChannelName(slot, defName);
					channels.SetChannelType(slot,
						isSlotTrace ? Asset::CollisionChannelType::Trace : Asset::CollisionChannelType::Object);
					channels.Matrix[slot].SetAll(Asset::CollisionResponse::Block);
					for (size_t k = 0; k < Asset::CollisionChannelConfig::kMaxChannels; ++k)
						channels.Matrix[k].SetResponse(slot, Asset::CollisionResponse::Block);
					commitPhysics();
				}
				Wui::Tooltip(ctx, { listRect.X + listRect.W - 68.0f, listRect.Y, 68.0f, 20.0f },
					Wui::Tr("settings.collision.add.tooltip", "Claim next available channel slot in this category"));
			}

			const float listBodyTop = listRect.Y + 24.0f;
			const float listBodyHeight = std::max(20.0f, listRect.H - 24.0f);
			const Wui::WuiRect listViewport { listRect.X, listBodyTop, listRect.W, listBodyHeight };

			std::vector<uint8_t> channelsToDisplay;
			if (m_ShowAllChannels)
			{
				for (uint8_t i = rangeStart; i < rangeEnd; ++i)
					channelsToDisplay.push_back(i);
			}
			else
			{
				if (m_ChannelFilter == 0) channelsToDisplay = activeObjectChannels;
				else if (m_ChannelFilter == 1) channelsToDisplay = activeTraceChannels;
				else channelsToDisplay = activeAllChannels;

				if (nextFreeSlot != -1)
					channelsToDisplay.push_back(static_cast<uint8_t>(nextFreeSlot));
			}

			const float totalListContentH = static_cast<float>(channelsToDisplay.size()) * 24.0f;
			Wui::BeginScrollArea(ctx, listViewport, totalListContentH, m_ChannelsScrollY, theme,
				Wui::HashId("settings.collision.ch.scroll"));

			for (size_t itemIdx = 0; itemIdx < channelsToDisplay.size(); ++itemIdx)
			{
				const uint8_t chIdx = channelsToDisplay[itemIdx];
				const float rowY = listViewport.Y + static_cast<float>(itemIdx) * 24.0f - m_ChannelsScrollY;
				if (rowY + 24.0f < listViewport.Y || rowY > listViewport.Y + listViewport.H)
					continue;

				const bool isActive = !channels.ChannelNames[chIdx].empty();
				const bool isTraceSlot = (channels.GetChannelType(chIdx) == Asset::CollisionChannelType::Trace ||
					chIdx >= Asset::CollisionChannelConfig::kTraceChannelStart);

				char badge[16] = {};
				std::snprintf(badge, sizeof(badge), "#%u", static_cast<unsigned>(chIdx));
				Wui::Label(ctx, { listViewport.X + 2.0f, rowY + 3.0f }, badge,
					isActive ? theme.Text : theme.TextDisabled, 11.0f);

				const Wui::WuiRect typeRect { listViewport.X + 28.0f, rowY + 2.0f, 32.0f, 20.0f };
				const Wui::WuiId typeId = Wui::HashId(("settings.collision.ch.type." + std::to_string(chIdx)).c_str());
				Wui::WuiButtonStyle typeStyle;
				typeStyle.FontSize = 10.0f;
				typeStyle.PaddingX = 4.0f;
				for (size_t s = 0; s < Wui::WuiButtonStyle::StateCount; ++s)
				{
					typeStyle.Colors[s].Text = isTraceSlot ? theme.Warning : theme.Accent;
					if (s == static_cast<size_t>(Wui::WuiButtonStyle::State::Normal))
						typeStyle.Colors[s].Bg = theme.ContentBg;
				}
				if (Wui::Button(ctx, typeId, typeRect, isTraceSlot ? "Trc" : "Obj", theme, &typeStyle))
				{
					channels.SetChannelType(chIdx,
						isTraceSlot ? Asset::CollisionChannelType::Object : Asset::CollisionChannelType::Trace);
					commitPhysics();
				}
				Wui::Tooltip(ctx, typeRect, isTraceSlot
					? ("Channel #" + std::to_string(chIdx) + " Type: Trace. Click to switch to Object.")
					: ("Channel #" + std::to_string(chIdx) + " Type: Object. Click to switch to Trace."));

				const bool canClear = isActive && chIdx > 0;
				const float fieldX = listViewport.X + 64.0f;
				const float fieldW = listViewport.W - 66.0f - (canClear ? 22.0f : 0.0f);
				const Wui::WuiRect fieldRect { fieldX, rowY + 2.0f, fieldW, 20.0f };

				if (isActive)
				{
					const Wui::WuiId fieldId = Wui::HashId(("settings.collision.ch." + std::to_string(chIdx)).c_str());
					std::string& buf = ctx.Persist<std::string>(
						Wui::HashId(("settings.collision.ch." + std::to_string(chIdx) + ".buf").c_str()),
						channels.ChannelNames[chIdx]);

					if (ctx.Focus() != fieldId)
						buf = channels.ChannelNames[chIdx];

					if (Wui::TextField(ctx, fieldId, fieldRect, buf, theme) && buf != channels.ChannelNames[chIdx])
					{
						channels.SetChannelName(chIdx, buf);
						commitPhysics();
					}

					if (canClear)
					{
						const Wui::WuiRect clearRect { listViewport.X + listViewport.W - 20.0f, rowY + 2.0f, 18.0f, 20.0f };
						if (Wui::Button(ctx, Wui::HashId(("settings.collision.ch.del." + std::to_string(chIdx)).c_str()),
							clearRect, "x", theme))
						{
							channels.ChannelNames[chIdx].clear();
							buf.clear();
							commitPhysics();
						}
						Wui::Tooltip(ctx, clearRect, Wui::Tr("settings.collision.clear_channel", "Deactivate channel"));
					}
				}
				else
				{
					if (Wui::Button(ctx, Wui::HashId(("settings.collision.ch.claim." + std::to_string(chIdx)).c_str()),
						fieldRect, Wui::Tr("settings.collision.claim", "+ Claim Slot"), theme))
					{
						const bool isDefaultTrace = (chIdx >= Asset::CollisionChannelConfig::kTraceChannelStart);
						channels.SetChannelName(chIdx, (isDefaultTrace ? "Trace_" : "Object_") + std::to_string(chIdx));
						channels.SetChannelType(chIdx,
							isDefaultTrace ? Asset::CollisionChannelType::Trace : Asset::CollisionChannelType::Object);
						channels.Matrix[chIdx].SetAll(Asset::CollisionResponse::Block);
						for (size_t k = 0; k < Asset::CollisionChannelConfig::kMaxChannels; ++k)
							channels.Matrix[k].SetResponse(chIdx, Asset::CollisionResponse::Block);
						commitPhysics();
					}
					Wui::Tooltip(ctx, fieldRect, "Activate and claim channel slot #" + std::to_string(chIdx));
				}
			}
			Wui::EndScrollArea(ctx);
		}

		{
			std::vector<uint8_t> matrixRows;
			std::vector<uint8_t> matrixCols;
			bool isSymmetric = false;

			if (m_ChannelFilter == 0)
			{
				matrixRows = activeObjectChannels;
				matrixCols = activeObjectChannels;
				isSymmetric = true;
			}
			else if (m_ChannelFilter == 1)
			{
				matrixRows = activeTraceChannels;
				matrixCols = activeObjectChannels.empty() ? activeTraceChannels : activeObjectChannels;
				isSymmetric = false;
			}
			else
			{
				matrixRows = activeAllChannels;
				matrixCols = activeAllChannels;
				isSymmetric = true;
			}

			const size_t numRows = matrixRows.size();
			const size_t numCols = matrixCols.size();
			constexpr float kRowHeaderW = 104.0f;
			constexpr float kColW = 42.0f;
			constexpr float kHeaderH = 24.0f;
			constexpr float kRowH = 24.0f;

			const std::string cornerLabel = (m_ChannelFilter == 1) ? "Trace / Obj" : "Channel";
			Wui::Label(ctx, { matrixRect.X + 4.0f, matrixRect.Y + 4.0f },
				cornerLabel, theme.TextMuted, 11.0f);

			for (size_t c = 0; c < numCols; ++c)
			{
				const uint8_t chB = matrixCols[c];
				const float colX = matrixRect.X + kRowHeaderW + static_cast<float>(c) * kColW;
				if (colX + kColW > matrixRect.X + matrixRect.W + 4.0f)
					break;
				const Wui::WuiRect colHeaderRect { colX, matrixRect.Y, kColW, kHeaderH };

				const std::string& colName = channels.ChannelNames[chB];
				const std::string shortName = Wui::EllipsizeMiddleToWidth(ctx, colName, kColW - 18.0f, 11.0f);
				const std::string colLabel = "#" + std::to_string(chB) + " " + shortName;

				Wui::Label(ctx, { colX + 2.0f, matrixRect.Y + 4.0f }, colLabel, theme.TextMuted, 11.0f);
				const bool isTraceB = (channels.GetChannelType(chB) == Asset::CollisionChannelType::Trace);
				Wui::Tooltip(ctx, colHeaderRect,
					"Column #" + std::to_string(chB) + ": " + colName + (isTraceB ? " (Trace)" : " (Object)"));
			}

			const float rowsTop = matrixRect.Y + kHeaderH + 2.0f;
			const float rowsH = std::max(20.0f, matrixRect.H - kHeaderH - 2.0f);
			const Wui::WuiRect rowsViewport { matrixRect.X, rowsTop, matrixW, rowsH };

			const float totalRowsH = static_cast<float>(numRows) * kRowH;
			Wui::BeginScrollArea(ctx, rowsViewport, totalRowsH, m_CollisionScrollY, theme,
				Wui::HashId("settings.collision.matrix.scroll"));

			for (size_t r = 0; r < numRows; ++r)
			{
				const float rowY = rowsViewport.Y + static_cast<float>(r) * kRowH - m_CollisionScrollY;
				if (rowY + kRowH < rowsViewport.Y || rowY > rowsViewport.Y + rowsViewport.H)
					continue;

				const uint8_t chA = matrixRows[r];
				const Wui::WuiRect rowHeaderRect { rowsViewport.X, rowY, kRowHeaderW, kRowH };

				const std::string& rName = channels.ChannelNames[chA];
				const std::string shortRName = Wui::EllipsizeMiddleToWidth(ctx, rName, kRowHeaderW - 34.0f, 11.0f);
				const std::string rowLabel = "#" + std::to_string(chA) + " " + shortRName;

				const bool isTraceA = (channels.GetChannelType(chA) == Asset::CollisionChannelType::Trace);
				Wui::Label(ctx, { rowsViewport.X + 4.0f, rowY + 4.0f }, rowLabel,
					isTraceA ? theme.Warning : theme.Text, 11.0f);
				Wui::Tooltip(ctx, rowHeaderRect,
					"Row #" + std::to_string(chA) + ": " + rName + (isTraceA ? " (Trace)" : " (Object)"));

				for (size_t c = 0; c < numCols; ++c)
				{
					const uint8_t chB = matrixCols[c];
					const float cellX = rowsViewport.X + kRowHeaderW + static_cast<float>(c) * kColW;
					if (cellX + kColW > rowsViewport.X + rowsViewport.W + 4.0f)
						break;
					const Wui::WuiRect cellRect { cellX, rowY, kColW - 2.0f, kRowH - 2.0f };

					if (isSymmetric && m_CollisionTriangleOnly && c > r)
					{
						Wui::Label(ctx, { cellX + (kColW - 8.0f) * 0.5f, rowY + 4.0f },
							"-", theme.TextDisabled, 11.0f);
						continue;
					}

					const Asset::CollisionResponse current = channels.GetCollisionResponse(chA, chB);
					Asset::CollisionResponse nextResp = Asset::CollisionResponse::Block;
					if (current == Asset::CollisionResponse::Block)
						nextResp = Asset::CollisionResponse::Overlap;
					else if (current == Asset::CollisionResponse::Overlap)
						nextResp = Asset::CollisionResponse::Ignore;
					else
						nextResp = Asset::CollisionResponse::Block;

					std::string cellLabel = "[-]";
					std::string tipKind = "Ignore";
					Wui::WuiColor textColor = theme.TextDisabled;

					if (current == Asset::CollisionResponse::Block)
					{
						cellLabel = "[B]";
						tipKind = "Block";
						textColor = theme.Success;
					}
					else if (current == Asset::CollisionResponse::Overlap)
					{
						cellLabel = "[O]";
						tipKind = "Overlap";
						textColor = theme.Warning;
					}

					Wui::WuiButtonStyle cellStyle;
					cellStyle.FontSize = 11.0f;
					cellStyle.PaddingX = (cellRect.W - 18.0f) * 0.5f;
					for (size_t s = 0; s < Wui::WuiButtonStyle::StateCount; ++s)
					{
						cellStyle.Colors[s].Text = textColor;
						if (s == static_cast<size_t>(Wui::WuiButtonStyle::State::Normal))
							cellStyle.Colors[s].Bg = theme.ContentBg;
					}

					const Wui::WuiId cellId = Wui::HashId(
						("settings.collision.cell." + std::to_string(chA) + "." + std::to_string(chB)).c_str());

					if (Wui::Button(ctx, cellId, cellRect, cellLabel, theme, &cellStyle))
					{
						channels.SetCollisionResponse(chA, chB, nextResp);
						commitPhysics();
					}

					const std::string tipStr = tipKind + "\n#" + std::to_string(chA) + " (" + rName +
						") <-> #" + std::to_string(chB) + " (" + channels.ChannelNames[chB] +
						")\nClick to cycle: Block -> Overlap -> Ignore";
					Wui::Tooltip(ctx, cellRect, tipStr);
				}
			}

			Wui::EndScrollArea(ctx);
		}
	}

	void SettingsPanel::RenderCollisionProfiles(Wui::WuiContext& ctx, const Wui::WuiRect& page,
		const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		EnsureDefaultProfiles();
		auto& channels = m_Manifest.Physics.Channels;
		auto commitPhysics = [this]()
		{
			PhysicsSettings::Set(m_Manifest.Physics);
			m_LastPhysicsGen = PhysicsSettings::Generation();
			m_PendingSave = true;
			m_LastChangeSeconds = SettingsNowSeconds();
			m_Status = Wui::Tr("settings.status.applied", "Applied — saving...");
			m_StatusIsError = false;
		};

		float curX = page.X;
		const float toolBarY = page.Y;
		if (Wui::Button(ctx, Wui::HashId("settings.profiles.back"),
			{ curX, toolBarY, 116.0f, 24.0f },
			Wui::Tr("settings.profiles.back", "< Back to Matrix"), theme))
		{
			m_CollisionSubTab = 0;
		}
		Wui::Tooltip(ctx, { curX, toolBarY, 116.0f, 24.0f }, "Return to Collision Matrix grid view");
		curX += 120.0f;

		if (Wui::Button(ctx, Wui::HashId("settings.profiles.reset"),
			{ curX, toolBarY, 156.0f, 24.0f },
			Wui::Tr("settings.profiles.reset", "Reset Default Profiles"), theme))
		{
			channels.Profiles = Asset::CollisionChannelConfig::Default().Profiles;
			EnsureDefaultProfiles();
			commitPhysics();
		}
		Wui::Tooltip(ctx, { curX, toolBarY, 156.0f, 24.0f },
			"Restore preset collision profiles to default response configurations");

		const float contentTop = page.Y + 28.0f;
		const float contentH = std::max(60.0f, page.H - 28.0f);
		const bool narrow = page.W < 600.0f;
		const float listW = narrow ? page.W : 220.0f;
		const float listH = narrow ? 140.0f : contentH;
		const Wui::WuiRect profListRect { page.X, contentTop, listW, listH };

		const float detailX = narrow ? page.X : page.X + listW + 12.0f;
		const float detailY = narrow ? contentTop + listH + 8.0f : contentTop;
		const float detailW = narrow ? page.W : page.W - listW - 12.0f;
		const float detailH = narrow ? std::max(60.0f, contentH - listH - 8.0f) : contentH;
		const Wui::WuiRect detailRect { detailX, detailY, detailW, detailH };

		{
			char profHeaderBuf[64] = {};
			std::snprintf(profHeaderBuf, sizeof(profHeaderBuf), "Profiles (%d)",
				static_cast<int>(channels.Profiles.size()));
			Wui::Label(ctx, { profListRect.X + 2.0f, profListRect.Y + 2.0f },
				profHeaderBuf, theme.Text, 13.0f);

			const float listBodyTop = profListRect.Y + 24.0f;
			const float listBodyH = std::max(20.0f, profListRect.H - 24.0f);
			const Wui::WuiRect listViewport { profListRect.X, listBodyTop, profListRect.W, listBodyH };

			const float totalListH = static_cast<float>(channels.Profiles.size()) * 28.0f;
			Wui::BeginScrollArea(ctx, listViewport, totalListH, m_ProfileListScrollY, theme,
				Wui::HashId("settings.collision.profiles.scroll"));

			for (size_t i = 0; i < channels.Profiles.size(); ++i)
			{
				const float itemY = listViewport.Y + static_cast<float>(i) * 28.0f - m_ProfileListScrollY;
				if (itemY + 28.0f < listViewport.Y || itemY > listViewport.Y + listViewport.H)
					continue;

				const auto& prof = channels.Profiles[i];
				const bool isSelected = (m_SelectedProfile == static_cast<int>(i));
				const Wui::WuiRect itemRect { listViewport.X, itemY + 2.0f, listViewport.W - 6.0f, 24.0f };
				const Wui::WuiId itemId = Wui::HashId(("settings.profile.item." + std::to_string(i)).c_str());

				std::string itemLabel = prof.Name;
				if (prof.ObjectType < Asset::CollisionChannelConfig::kMaxChannels &&
					!channels.ChannelNames[prof.ObjectType].empty())
				{
					itemLabel += " [" + channels.ChannelNames[prof.ObjectType] + "]";
				}

				if (Wui::ButtonEx(ctx, itemId, itemRect, itemLabel, theme, true, isSelected,
					"Select profile: " + prof.Name))
				{
					m_SelectedProfile = static_cast<int>(i);
				}
			}

			Wui::EndScrollArea(ctx);
		}

		if (m_SelectedProfile < 0) m_SelectedProfile = 0;
		if (m_SelectedProfile >= static_cast<int>(channels.Profiles.size()))
			m_SelectedProfile = static_cast<int>(channels.Profiles.size()) - 1;

		if (m_SelectedProfile >= 0 && m_SelectedProfile < static_cast<int>(channels.Profiles.size()))
		{
			auto& profile = channels.Profiles[static_cast<size_t>(m_SelectedProfile)];

			float cardY = detailRect.Y;
			Wui::Label(ctx, { detailRect.X + 2.0f, cardY + 2.0f },
				"Profile: " + profile.Name, theme.Text, 14.0f);

			const std::string objTypeName = (profile.ObjectType < Asset::CollisionChannelConfig::kMaxChannels &&
				!channels.ChannelNames[profile.ObjectType].empty())
				? channels.ChannelNames[profile.ObjectType]
				: "Channel #" + std::to_string(profile.ObjectType);

			char objTypeBuf[128] = {};
			std::snprintf(objTypeBuf, sizeof(objTypeBuf), "Object Type: #%u (%s)",
				static_cast<unsigned>(profile.ObjectType), objTypeName.c_str());
			Wui::Label(ctx, { detailRect.X + 180.0f, cardY + 2.0f }, objTypeBuf, theme.Accent, 12.0f);

			if (Wui::Button(ctx, Wui::HashId("settings.profile.prev_obj"),
				{ detailRect.X + 380.0f, cardY, 24.0f, 20.0f }, "<", theme))
			{
				for (int ch = static_cast<int>(profile.ObjectType) - 1; ch >= 0; --ch)
				{
					if (!channels.ChannelNames[ch].empty() &&
						channels.GetChannelType(static_cast<uint8_t>(ch)) == Asset::CollisionChannelType::Object)
					{
						profile.ObjectType = static_cast<uint8_t>(ch);
						commitPhysics();
						break;
					}
				}
			}
			Wui::Tooltip(ctx, { detailRect.X + 380.0f, cardY, 24.0f, 20.0f }, "Switch to previous active Object channel");

			if (Wui::Button(ctx, Wui::HashId("settings.profile.next_obj"),
				{ detailRect.X + 408.0f, cardY, 24.0f, 20.0f }, ">", theme))
			{
				for (size_t ch = profile.ObjectType + 1; ch < Asset::CollisionChannelConfig::kTraceChannelStart; ++ch)
				{
					if (!channels.ChannelNames[ch].empty() &&
						channels.GetChannelType(static_cast<uint8_t>(ch)) == Asset::CollisionChannelType::Object)
					{
						profile.ObjectType = static_cast<uint8_t>(ch);
						commitPhysics();
						break;
					}
				}
			}
			Wui::Tooltip(ctx, { detailRect.X + 408.0f, cardY, 24.0f, 20.0f }, "Switch to next active Object channel");

			cardY += 28.0f;
			float batchX = detailRect.X;

			if (Wui::Button(ctx, Wui::HashId("settings.profile.all_block"),
				{ batchX, cardY, 84.0f, 22.0f }, Wui::Tr("settings.profile.all_block", "All Block"), theme))
			{
				profile.Responses.SetAll(Asset::CollisionResponse::Block);
				commitPhysics();
			}
			Wui::Tooltip(ctx, { batchX, cardY, 84.0f, 22.0f }, "Set all channel responses in this profile to Block");
			batchX += 88.0f;

			if (Wui::Button(ctx, Wui::HashId("settings.profile.all_overlap"),
				{ batchX, cardY, 92.0f, 22.0f }, Wui::Tr("settings.profile.all_overlap", "All Overlap"), theme))
			{
				profile.Responses.SetAll(Asset::CollisionResponse::Overlap);
				commitPhysics();
			}
			Wui::Tooltip(ctx, { batchX, cardY, 92.0f, 22.0f }, "Set all channel responses in this profile to Overlap");
			batchX += 96.0f;

			if (Wui::Button(ctx, Wui::HashId("settings.profile.all_ignore"),
				{ batchX, cardY, 84.0f, 22.0f }, Wui::Tr("settings.profile.all_ignore", "All Ignore"), theme))
			{
				profile.Responses.SetAll(Asset::CollisionResponse::Ignore);
				commitPhysics();
			}
			Wui::Tooltip(ctx, { batchX, cardY, 84.0f, 22.0f }, "Set all channel responses in this profile to Ignore");
			batchX += 96.0f;

			const bool profFilterAll = (m_ProfileChannelFilter == 0);
			const bool profFilterObj = (m_ProfileChannelFilter == 1);
			const bool profFilterTrace = (m_ProfileChannelFilter == 2);

			if (Wui::ButtonEx(ctx, Wui::HashId("settings.profile.filter.all"),
				{ batchX, cardY, 64.0f, 22.0f }, "All", theme, true, profFilterAll, "Show all active channels"))
			{
				m_ProfileChannelFilter = 0;
			}
			batchX += 68.0f;

			if (Wui::ButtonEx(ctx, Wui::HashId("settings.profile.filter.obj"),
				{ batchX, cardY, 72.0f, 22.0f }, "Object", theme, true, profFilterObj, "Filter to Object channels"))
			{
				m_ProfileChannelFilter = 1;
			}
			batchX += 76.0f;

			if (Wui::ButtonEx(ctx, Wui::HashId("settings.profile.filter.trace"),
				{ batchX, cardY, 72.0f, 22.0f }, "Trace", theme, true, profFilterTrace, "Filter to Trace channels"))
			{
				m_ProfileChannelFilter = 2;
			}

			const float tableTop = cardY + 28.0f;
			const float tableH = std::max(40.0f, detailRect.H - 58.0f);

			Wui::Label(ctx, { detailRect.X + 4.0f, tableTop + 2.0f }, "Target Channel", theme.TextMuted, 11.0f);
			Wui::Label(ctx, { detailRect.X + 160.0f, tableTop + 2.0f }, "Type", theme.TextMuted, 11.0f);
			Wui::Label(ctx, { detailRect.X + 224.0f, tableTop + 2.0f }, "Response Selection", theme.TextMuted, 11.0f);

			std::vector<uint8_t> channelsToDisplay;
			channelsToDisplay.reserve(Asset::CollisionChannelConfig::kMaxChannels);
			for (uint8_t ch = 0; ch < static_cast<uint8_t>(Asset::CollisionChannelConfig::kMaxChannels); ++ch)
			{
				if (channels.ChannelNames[ch].empty())
					continue;
				const bool isChTrace = (channels.GetChannelType(ch) == Asset::CollisionChannelType::Trace ||
					ch >= Asset::CollisionChannelConfig::kTraceChannelStart);
				if (m_ProfileChannelFilter == 1 && isChTrace)
					continue;
				if (m_ProfileChannelFilter == 2 && !isChTrace)
					continue;
				channelsToDisplay.push_back(ch);
			}

			const float rowsViewportTop = tableTop + 20.0f;
			const float rowsViewportH = std::max(20.0f, tableH - 20.0f);
			const Wui::WuiRect tableArea { detailRect.X, rowsViewportTop, detailRect.W, rowsViewportH };

			const float totalTableH = static_cast<float>(channelsToDisplay.size()) * 26.0f;
			Wui::BeginScrollArea(ctx, tableArea, totalTableH, m_ProfileScrollY, theme,
				Wui::HashId("settings.profile.responses.scroll"));

			for (size_t rowIdx = 0; rowIdx < channelsToDisplay.size(); ++rowIdx)
			{
				const uint8_t ch = channelsToDisplay[rowIdx];
				const float rowY = tableArea.Y + static_cast<float>(rowIdx) * 26.0f - m_ProfileScrollY;
				if (rowY + 26.0f < tableArea.Y || rowY > tableArea.Y + tableArea.H)
					continue;

				const std::string& chName = channels.ChannelNames[ch];
				const bool isChTrace = (channels.GetChannelType(ch) == Asset::CollisionChannelType::Trace ||
					ch >= Asset::CollisionChannelConfig::kTraceChannelStart);
				const Asset::CollisionResponse curResp = profile.Responses.GetResponse(ch);

				const std::string chLabel = "#" + std::to_string(ch) + " " + chName;
				Wui::Label(ctx, { tableArea.X + 4.0f, rowY + 5.0f }, chLabel, theme.Text, 12.0f);

				Wui::Label(ctx, { tableArea.X + 160.0f, rowY + 5.0f },
					isChTrace ? "Trace" : "Object", isChTrace ? theme.Warning : theme.Accent, 11.0f);

				const float btnBaseX = tableArea.X + 224.0f;
				const bool isBlock = (curResp == Asset::CollisionResponse::Block);
				const bool isOverlap = (curResp == Asset::CollisionResponse::Overlap);
				const bool isIgnore = (curResp == Asset::CollisionResponse::Ignore);

				const Wui::WuiId blockId = Wui::HashId(("settings.profile.resp.b." + std::to_string(m_SelectedProfile) + "." + std::to_string(ch)).c_str());
				Wui::WuiButtonStyle blockStyle;
				blockStyle.FontSize = 11.0f;
				blockStyle.PaddingX = 8.0f;
				for (size_t s = 0; s < Wui::WuiButtonStyle::StateCount; ++s)
				{
					blockStyle.Colors[s].Text = isBlock ? theme.Success : theme.TextDisabled;
					if (s == static_cast<size_t>(Wui::WuiButtonStyle::State::Normal))
						blockStyle.Colors[s].Bg = isBlock ? theme.ActiveBg : theme.ContentBg;
				}
				if (Wui::Button(ctx, blockId, { btnBaseX, rowY + 2.0f, 56.0f, 22.0f }, "[B] Block", theme, &blockStyle))
				{
					profile.Responses.SetResponse(ch, Asset::CollisionResponse::Block);
					commitPhysics();
				}
				Wui::Tooltip(ctx, { btnBaseX, rowY + 2.0f, 56.0f, 22.0f },
					"Block — Profile '" + profile.Name + "' <-> Channel '" + chName + "'");

				const Wui::WuiId overlapId = Wui::HashId(("settings.profile.resp.o." + std::to_string(m_SelectedProfile) + "." + std::to_string(ch)).c_str());
				Wui::WuiButtonStyle overlapStyle;
				overlapStyle.FontSize = 11.0f;
				overlapStyle.PaddingX = 6.0f;
				for (size_t s = 0; s < Wui::WuiButtonStyle::StateCount; ++s)
				{
					overlapStyle.Colors[s].Text = isOverlap ? theme.Warning : theme.TextDisabled;
					if (s == static_cast<size_t>(Wui::WuiButtonStyle::State::Normal))
						overlapStyle.Colors[s].Bg = isOverlap ? theme.ActiveBg : theme.ContentBg;
				}
				if (Wui::Button(ctx, overlapId, { btnBaseX + 60.0f, rowY + 2.0f, 68.0f, 22.0f }, "[O] Overlap", theme, &overlapStyle))
				{
					profile.Responses.SetResponse(ch, Asset::CollisionResponse::Overlap);
					commitPhysics();
				}
				Wui::Tooltip(ctx, { btnBaseX + 60.0f, rowY + 2.0f, 68.0f, 22.0f },
					"Overlap — Profile '" + profile.Name + "' <-> Channel '" + chName + "'");

				const Wui::WuiId ignoreId = Wui::HashId(("settings.profile.resp.i." + std::to_string(m_SelectedProfile) + "." + std::to_string(ch)).c_str());
				Wui::WuiButtonStyle ignoreStyle;
				ignoreStyle.FontSize = 11.0f;
				ignoreStyle.PaddingX = 8.0f;
				for (size_t s = 0; s < Wui::WuiButtonStyle::StateCount; ++s)
				{
					ignoreStyle.Colors[s].Text = isIgnore ? theme.Text : theme.TextDisabled;
					if (s == static_cast<size_t>(Wui::WuiButtonStyle::State::Normal))
						ignoreStyle.Colors[s].Bg = isIgnore ? theme.ActiveBg : theme.ContentBg;
				}
				if (Wui::Button(ctx, ignoreId, { btnBaseX + 132.0f, rowY + 2.0f, 56.0f, 22.0f }, "[-] Ignore", theme, &ignoreStyle))
				{
					profile.Responses.SetResponse(ch, Asset::CollisionResponse::Ignore);
					commitPhysics();
				}
				Wui::Tooltip(ctx, { btnBaseX + 132.0f, rowY + 2.0f, 56.0f, 22.0f },
					"Ignore — Profile '" + profile.Name + "' <-> Channel '" + chName + "'");
			}

			Wui::EndScrollArea(ctx);
		}
	}

	bool SettingsPanel::OwnsClothHistory() const
	{
		return m_Tab == 0 && (m_ProjectCategory == 5 || m_ProjectCategory == 0) && m_ClothEditActive;
	}

	bool SettingsPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool, bool alt)
	{
		// The WUI key edge is handled once in the panel's own window.
		return OwnsClothHistory() && ctrl && !alt && (keyCode == KeyCodes::Z || keyCode == KeyCodes::Y);
	}

	void SettingsPanel::HandleClothHistoryKeys(Wui::WuiContext& ctx)
	{
		if (!OwnsClothHistory() || !ctx.Input().Ctrl || ctx.Input().Alt || ctx.IsTextInputActive() ||
			ctx.Modal() || ctx.Input().MouseDown[0] || m_ClothDragStart) return;
		if (ctx.WasKeyPressed(KeyCodes::Y) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::Z)))
			m_ClothHistory.Redo();
		else if (ctx.WasKeyPressed(KeyCodes::Z))
			m_ClothHistory.Undo();
	}

	void SettingsPanel::RestoreClothQuality(const ClothQualitySettings& quality)
	{
		auto next = PhysicsSettings::Get();
		next.Cloth = quality;
		PhysicsSettings::Set(next);
		SyncFromEngine();
		FlushPendingSave();
		m_ClothEditActive = true;
	}

	void SettingsPanel::DrawClothHistory(Wui::WuiContext& ctx, Wui::WuiRect& area, const Wui::WuiTheme& theme)
	{
		const float gap = theme.PadSmall;
		const float h = theme.ControlHeight;
		const float w = std::max(0.f, (area.W - gap) * .5f);
		const auto button = [&](bool redo, const std::string& label, const std::string& description)
		{
			const bool enabled = redo ? m_ClothHistory.CanRedo() : m_ClothHistory.CanUndo();
			const std::string tip = enabled ? description : description + "\n" +
				Wui::Tr("settings.physics.cloth_history.empty", "No cloth quality change is available in this direction.");
			const auto id = Wui::HashId(redo ? "settings.physics.cloth_redo" : "settings.physics.cloth_undo");
			return Wui::ButtonEx(ctx, id, { area.X + (redo ? w + gap : 0.f), area.Y, w, h },
				Wui::EllipsizeMiddleToWidth(ctx, label, std::max(0.f, w - theme.Pad * 2), theme.FontSizeTitle),
				theme, enabled, false, tip);
		};
		if (button(false, Wui::Tr("settings.physics.cloth_undo", "Undo cloth change"),
			Wui::Tr("settings.physics.cloth_undo.tip", "Undo the last project cloth quality or budget edit. Ctrl+Z")))
			m_ClothHistory.Undo();
		if (button(true, Wui::Tr("settings.physics.cloth_redo", "Redo cloth change"),
			Wui::Tr("settings.physics.cloth_redo.tip", "Reapply the last undone project cloth setting. Ctrl+Y")))
			m_ClothHistory.Redo();
		area.Y += h + gap;
		area.H = std::max(0.f, area.H - h - gap);
	}

	void SettingsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.settings", "Project Settings");
		const Wui::WuiTheme& theme = host.Theme();
		m_Host = &host;

		if (!m_Initialized)
		{
			Asset::ProjectManifest loaded;
			std::string manifestError;
			bool manifestLoaded = host.LoadProjectManifest(&loaded, &manifestError);
			if (!manifestLoaded)
			{
				std::filesystem::path manifestPath;
				if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
					manifestLoaded = Asset::ProjectManifest::Load(manifestPath, &loaded, &manifestError);
			}
			if (manifestLoaded)
			{
				m_Manifest = std::move(loaded);
			}
			else
			{
				m_Manifest = Asset::ProjectManifest {};
				m_Manifest.Id = "com.example.project";
				m_Manifest.Version = "1.0.0";
				m_Manifest.ContentRoot = "assets";
				m_Manifest.StartScene = "scenes/Main.wlevel";
				m_Manifest.Renderer = Renderer::GetBackendName();
			}

			if (m_Manifest.Renderer.empty())
				m_Manifest.Renderer = Renderer::GetBackendName();
			if (m_Manifest.Version.empty())
				m_Manifest.Version = "1.0.0";
			if (m_Manifest.ContentRoot.empty())
				m_Manifest.ContentRoot = "assets";

			if (RenderSettings::Generation() > 0) m_Manifest.Rendering = RenderSettings::Get();
			else if (manifestLoaded) RenderSettings::Apply(m_Manifest);
			m_LastRenderGen = RenderSettings::Generation();

			if (PhysicsSettings::Generation() > 0) m_Manifest.Physics = PhysicsSettings::Get();
			else if (manifestLoaded) PhysicsSettings::Apply(m_Manifest);
			m_LastPhysicsGen = PhysicsSettings::Generation();

			if (StreamingSettings::Generation() > 0) m_Manifest.Streaming = StreamingSettings::Get();
			else if (manifestLoaded) StreamingSettings::Apply(m_Manifest);
			m_LastStreamingGen = StreamingSettings::Generation();

			if (InputSettings::Generation() > 0) m_Manifest.Input = InputSettings::Get();
			else if (manifestLoaded) InputSettings::Apply(m_Manifest);
			m_LastInputGen = InputSettings::Generation();

			if (AudioSettings::Generation() > 0) m_Manifest.Audio = AudioSettings::Get();
			else if (manifestLoaded) AudioSettings::Apply(m_Manifest);
			m_LastAudioGen = AudioSettings::Generation();

			if (NavigationSettings::Generation() > 0) m_Manifest.Navigation = NavigationSettings::Get();
			else if (manifestLoaded) NavigationSettings::Apply(m_Manifest);
			m_LastNavigationGen = NavigationSettings::Generation();

			if (ScriptingSettings::Generation() > 0) m_Manifest.Scripting = ScriptingSettings::Get();
			else if (manifestLoaded) ScriptingSettings::Apply(m_Manifest);
			m_LastScriptingGen = ScriptingSettings::Generation();

			if (LocalizationSettings::Generation() > 0) m_Manifest.Localization = LocalizationSettings::Get();
			else if (manifestLoaded) LocalizationSettings::Apply(m_Manifest);
			m_LastLocalizationGen = LocalizationSettings::Generation();

			EnsureDefaultProfiles();
			Asset::ModelImportSettings::SetProjectDefaults(m_Manifest.ImportDefaults);
			m_SceneOptions = host.ListProjectScenes();
			m_Status = Wui::Tr("settings.status.loaded", "project.we.yaml");
			m_Initialized = true;
		}

		SyncFromEngine();

		if (m_UiDocumentsDirty)
		{
			namespace fs = std::filesystem;
			const auto& root = Paths::AssetRoot();
			m_UiDocuments.clear();
			std::error_code ec;
			fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
			for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
			{
				const auto& path = it->path();
				auto suffix = path.extension().u8string();
				std::transform(suffix.begin(), suffix.end(), suffix.begin(), [](unsigned char c) { return char(std::tolower(c)); });
				if (suffix != ".wui" && suffix != ".luau") continue;
				std::error_code fileError;
				fs::path logical;
				if (it->is_regular_file(fileError) && UI::UiDocumentLogicalPath(root, path, logical))
					m_UiDocuments.push_back(logical.generic_u8string());
			}
			std::sort(m_UiDocuments.begin(), m_UiDocuments.end());
			m_UiDocumentsDirty = m_Registered = m_WorldRegistered = false;
		}
		if (!m_Registered)
		{
			RegisterProjectSettings();
			m_Registered = true;
		}

		const float pad = 10.0f;
		const float tabHeight = 28.0f;
		{
			const std::vector<std::string> tabs {
				Wui::Tr("panel.settings.tab.project", "Project"),
				Wui::Tr("panel.settings.tab.imports", "Import Defaults"),
				Wui::Tr("panel.settings.tab.collision", "Collision Matrix"),
				Wui::Tr("panel.settings.tab.world", "World"),
			};
			const Wui::WuiRect tabRect { rect.X + pad, rect.Y + 4.0f, rect.W - pad * 2.0f, tabHeight };
			if (Wui::TabBar(ctx, Wui::HashId("settings.tabs"), tabRect, tabs, m_Tab, theme))
			{
				m_Page.Search.clear();
				m_ImportPage.Search.clear();
				m_WorldPage.Search.clear();
				if (m_Tab == 0 || m_Tab == 3) m_UiDocumentsDirty = true;
			}
		}

		const bool needsRendererRestart = (!m_Manifest.Renderer.empty() && m_Manifest.Renderer != Renderer::GetBackendName());
		const float footerHeight = 48.0f + (needsRendererRestart ? 28.0f : 0.0f);
		const float pageTop = rect.Y + 4.0f + tabHeight + 8.0f;
		const Wui::WuiRect page { rect.X + pad, pageTop, rect.W - pad * 2.0f,
			std::max(140.0f, rect.Y + rect.H - pageTop - footerHeight - 6.0f) };

		bool changed = false;
		bool clothCommit = false;
		if (m_Tab == 0)
		{
			const bool wide = page.W >= 580.0f;
			Wui::WuiRect rightPane = page;
			if (wide)
			{
				constexpr float kSidebarW = 168.0f;
				const Wui::WuiRect sidebar { page.X, page.Y, kSidebarW, page.H };
				DrawProjectCategorySidebar(ctx, sidebar, theme);
				rightPane = { page.X + kSidebarW + 12.0f, page.Y, std::max(180.0f, page.W - kSidebarW - 12.0f), page.H };
			}
			else
			{
				const std::vector<std::string> catLabels = ProjectCategoryLabels();
				Wui::Combo(ctx, Wui::HashId("settings.category.combo"), { page.X, page.Y, page.W, 24.0f },
					Wui::Tr("settings.category.select", "Category"), catLabels, m_ProjectCategory, theme);
				rightPane = { page.X, page.Y + 30.0f, page.W, std::max(100.0f, page.H - 30.0f) };
			}

			if (m_ProjectCategory == 5) DrawClothHistory(ctx, rightPane, theme);
			const auto before = PhysicsSettings::Get().Cloth;
			const std::vector<std::string> groups = ProjectGroupsForSelectedCategory();
			if (m_ProjectCategory == 7) // Input
			{
				const float barH = 30.0f;
				DrawProjectCategoryExtras(ctx, { rightPane.X, rightPane.Y, rightPane.W, barH }, theme, host);
				const Wui::WuiRect settingsRect { rightPane.X, rightPane.Y + barH + 4.0f, rightPane.W,
					std::max(80.0f, rightPane.H - barH - 4.0f) };
				changed = Editor::DrawSettingsPage(ctx, settingsRect, theme, Settings::SettingScope::Project, groups, m_Page);
			}
			else if (m_ProjectCategory == 1 || m_ProjectCategory == 3 || m_ProjectCategory == 11)
			{
				const float settingsH = (m_ProjectCategory == 3)
					? std::min(156.0f, std::max(96.0f, rightPane.H * 0.36f))
					: std::max(110.0f, rightPane.H * 0.56f);
				const Wui::WuiRect settingsRect { rightPane.X, rightPane.Y, rightPane.W, settingsH };
				changed = Editor::DrawSettingsPage(ctx, settingsRect, theme, Settings::SettingScope::Project, groups, m_Page);

				const float extrasY = rightPane.Y + settingsH + 6.0f;
				const float extrasH = std::max(40.0f, rightPane.H - settingsH - 6.0f);
				if (DrawProjectCategoryExtras(ctx, { rightPane.X, extrasY, rightPane.W, extrasH }, theme, host))
					changed = true;
			}
			else
			{
				changed = Editor::DrawSettingsPage(ctx, rightPane, theme, Settings::SettingScope::Project, groups, m_Page);
			}
			const auto after = PhysicsSettings::Get().Cloth;
			if (before != after && !m_ClothDragStart) m_ClothDragStart = before;
			if (changed) m_ClothEditActive = m_ClothDragStart.has_value();
			if (m_ClothDragStart && !ctx.Input().MouseDown[0])
			{
				const auto start = *m_ClothDragStart;
				m_ClothDragStart.reset();
				if (start != after)
				{
					m_ClothHistory.Push(Wui::Tr("settings.physics.cloth_quality", "Cloth quality"),
						[this, start] { RestoreClothQuality(start); }, [this, after] { RestoreClothQuality(after); });
					clothCommit = true;
				}
			}
			if (ctx.WindowKey() != "main") HandleClothHistoryKeys(ctx);
		}
		else if (m_Tab == 1)
		{
			if (!m_ImportRegistered)
			{
				RegisterImportSettings();
				m_ImportRegistered = true;
			}
			if (Editor::DrawSettingsPage(ctx, page, theme, Settings::SettingScope::Import, { "Model" }, m_ImportPage))
			{
				m_ImportDirty = true;
				m_LastChangeSeconds = SettingsNowSeconds();
				m_Status = Wui::Tr("settings.status.applied", "Applied — saving...");
				m_StatusIsError = false;
			}
		}
		else if (m_Tab == 2)
		{
			RenderCollisionTab(ctx, page, theme, host);
		}
		else
		{
			const auto scene = host.GetActiveScene();
			if (!m_WorldRegistered || (scene && m_UiWorldSelection != scene->GetWorldSettings().UiEntry))
			{
				RegisterWorldSettings();
				m_WorldRegistered = true;
			}
			if (Editor::DrawSettingsPage(ctx, page, theme, Settings::SettingScope::World, { "Physics", "Scripting" }, m_WorldPage))
			{
				host.MarkDocumentDirty();
				m_Status = Wui::Tr("settings.world.status.applied",
					"Applied to the current scene — save the scene to keep it");
				m_StatusIsError = false;
			}
		}

		if (changed)
		{
			m_PendingSave = true;
			m_LastChangeSeconds = SettingsNowSeconds();
			m_Status = Wui::Tr("settings.status.applied", "Applied — saving...");
			m_StatusIsError = false;
		}

		if (m_PendingSave && (clothCommit || SettingsNowSeconds() - m_LastChangeSeconds >= 0.4))
		{
			FlushPendingSave();
		}

		if (m_ImportDirty && SettingsNowSeconds() - m_LastChangeSeconds >= 0.4)
		{
			std::string message;
			if (host.SaveProjectImportDefaults(m_Manifest.ImportDefaults, &message))
			{
				m_Status = Wui::Tr("settings.status.saved", "Saved automatically to project.we.yaml");
				m_StatusIsError = false;
			}
			else
			{
				m_Status = message.empty() ? Wui::Tr("settings.status.save_failed", "Save failed") : message;
				m_StatusIsError = true;
			}
			m_ImportDirty = false;
		}

		float y = page.Y + page.H + 6.0f;
		if (needsRendererRestart)
		{
			if (Wui::Button(ctx, Wui::HashId("settings.project.renderer.restart"),
				{ rect.X + pad, y, 220.0f, 22.0f },
				Wui::Tr("settings.project.renderer.restart", "Restart Now to Apply"), theme))
			{
				host.ApplyProjectRendererChange(m_Manifest.Renderer);
			}
			y += 26.0f;
		}

		{
			const Asset::RenderingSettings& rs = RenderSettings::Get();
			const Asset::PhysicsSettingsData& ps = PhysicsSettings::Get();
			const Asset::AudioSettingsData& as = AudioSettings::Get();
			const Asset::LocalizationSettingsData& ls = LocalizationSettings::Get();

			char gravBuf[24] = {};
			std::snprintf(gravBuf, sizeof(gravBuf), "%.2f", ps.Gravity);
			char volBuf[24] = {};
			std::snprintf(volBuf, sizeof(volBuf), "%.2f", as.MasterVolume);

			const std::string renderLine = Wui::TrFormat("settings.footer.render_summary",
				"Render: cull={culling} shadow={shadows} vsync={vsync} inst={instancing} sm={shadow_size} lights={dir_lights}+{point_lights} aniso={anisotropy}",
				{
					{ "culling", rs.Culling ? "on" : "off" },
					{ "shadows", rs.Shadows ? "on" : "off" },
					{ "vsync", Renderer::IsVsyncEnabled() ? "on" : "off" },
					{ "instancing", rs.Instancing ? "on" : "off" },
					{ "shadow_size", std::to_string(Renderer3D::GetShadowMapSize()) },
					{ "dir_lights", std::to_string(Renderer3D::GetMaxDirectionalLights()) },
					{ "point_lights", std::to_string(Renderer3D::GetMaxPointLights()) },
					{ "anisotropy", std::to_string(rs.Anisotropy) },
				});
			Wui::Label(ctx, { rect.X + pad, y }, renderLine, theme.TextMuted, 11.0f);
			y += 16.0f;

			const std::string runtimeLine = Wui::TrFormat("settings.footer.runtime_summary",
				"Physics: {fixed_hz}Hz g={gravity} | Audio: master={master_vol} voices={voices} | Locale: {locale}",
				{
					{ "fixed_hz", std::to_string(ps.FixedStepHz) },
					{ "gravity", gravBuf },
					{ "master_vol", volBuf },
					{ "voices", std::to_string(as.MaxPhysicalVoices) },
					{ "locale", ls.DefaultLocale },
				});
			Wui::Label(ctx, { rect.X + pad, y }, runtimeLine, theme.TextMuted, 11.0f);
			y += 16.0f;
		}

		Wui::WuiAccessNode statusNode;
		statusNode.Id = Wui::HashId("settings.status");
		statusNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		statusNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		statusNode.Kind = "status";
		statusNode.Label = "project settings status";
		statusNode.Value = m_Status;
		statusNode.Rect = { rect.X + pad, y, rect.W - pad * 2.0f, 16.0f };
		statusNode.Interactive = false;
		Wui::WuiAccessibility::Get().Register(statusNode);
		Wui::Label(ctx, { rect.X + pad, y }, m_Status,
			m_StatusIsError ? theme.Danger : theme.TextMuted, 12.0f);
	}
}
