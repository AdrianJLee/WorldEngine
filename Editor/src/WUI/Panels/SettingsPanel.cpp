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
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <fstream>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace World
{
	namespace
	{
		const SettingsPanel* s_RegistryOwner = nullptr;

		// Keep measurement, painting and hit targets on the same row when labels change language.
		struct CollisionToolbar
		{
			Wui::WuiContext& Context;
			const Wui::WuiTheme& Theme;
			const Wui::WuiRect& Bounds;
			float X = Bounds.X;
			float Y = Bounds.Y;

			void NextRow()
			{
				X = Bounds.X;
				Y += Theme.ControlHeight + Theme.PadSmall;
			}

			Wui::WuiRect Place(const std::string& text)
			{
				const float w = std::min(Bounds.W, Context.MeasureTextWidth(text, Theme.FontSizeTitle) + 2.0f * Theme.Pad);
				if (X > Bounds.X && X + w > Bounds.X + Bounds.W) NextRow();
				const Wui::WuiRect rect { X, Y, w, Theme.ControlHeight };
				X += w + Theme.PadSmall;
				return rect;
			}

			bool Button(const char* id, const std::string& label, const std::string& tip, bool selected = false, bool enabled = true)
			{
				return Wui::ButtonEx(Context, Wui::HashId(id), Place(label), label, Theme, enabled, selected, tip);
			}
		};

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

	bool SettingsPanel::CommitManifest(const std::filesystem::path& path, bool imports,
		Asset::ProjectManifest& edits, std::string& error)
	{
		if (!m_DiskBaseline)
		{
			error = "No valid project manifest was loaded. Reopen settings after repairing project.we.yaml.";
			return false;
		}

		// Keep the revision used for the merge pinned while reading its typed
		// values. The engine compares those exact bytes again during publication.
		Asset::ProjectManifest current;
		std::string expected;
		{
#ifdef _WIN32
			struct ReadPin
			{
				HANDLE File;
				~ReadPin() { if (File != INVALID_HANDLE_VALUE) CloseHandle(File); }
			} pin { CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
				OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
			if (pin.File == INVALID_HANDLE_VALUE)
			{
				error = "Manifest missing or in use. Draft retained. " + path.u8string();
				return false;
			}
#endif
			std::ifstream input(path, std::ios::binary);
			expected.assign(std::istreambuf_iterator<char>(input), {});
			if (!input.is_open() || input.bad() || expected.empty())
			{
				error = "Cannot read manifest. Draft retained. " + path.u8string();
				return false;
			}
			if (!Asset::ProjectManifest::Load(path, &current, &error)) return false;
		}

		// Loaded runtime values can differ from the file. Compare edits to the
		// original controls, and concurrent changes to the original disk values.
		const auto merge = [&](const char* name, const auto& initial, const auto& edited,
			const auto& original, auto& latest)
		{
			if (edited == initial || edited == latest) return true;
			if (latest != original)
			{
				error = (Wui::GetLanguage().rfind("zh", 0) == 0
					? "磁盘上的同一设置已更改，已保留草稿。请检查后重试或采用磁盘版本。"
					: "The same setting changed on disk. Draft retained. Review and retry or use disk. ")
					+ std::string(name);
				return false;
			}
			latest = edited;
			return true;
		};
#define MERGE_SETTING(field) if (!merge(#field, m_EditorBaseline.field, edits.field, m_DiskBaseline->field, current.field)) return false
		if (imports)
		{
			MERGE_SETTING(ImportDefaults.Scale);
			MERGE_SETTING(ImportDefaults.UpAxis);
			MERGE_SETTING(ImportDefaults.ExportMaterials);
			MERGE_SETTING(ImportDefaults.ExportTextures);
			MERGE_SETTING(ImportDefaults.ImportAnimations);
			MERGE_SETTING(ImportDefaults.ImportSkins);
			MERGE_SETTING(ImportDefaults.AnimationSampleRate);
			MERGE_SETTING(ImportDefaults.GenerateNormals);
			MERGE_SETTING(ImportDefaults.ReuseMaterials);
			MERGE_SETTING(ImportDefaults.ReuseTextures);
			MERGE_SETTING(ImportDefaults.SharedMaterialFolder);
			MERGE_SETTING(ImportDefaults.GenerateCollision);
			MERGE_SETTING(ImportDefaults.DefaultCollisionType);
			MERGE_SETTING(ImportDefaults.ConvexHullCount);
			MERGE_SETTING(ImportDefaults.ConvexConcavityThreshold);
		}
		else
		{
			MERGE_SETTING(Id);
			MERGE_SETTING(Version);
			MERGE_SETTING(DisplayName);
			MERGE_SETTING(ContentRoot);
			MERGE_SETTING(StartScene);
			MERGE_SETTING(UiEntry);
			MERGE_SETTING(Renderer);
			MERGE_SETTING(Packages);
			MERGE_SETTING(Plugins.Enabled);
			MERGE_SETTING(Plugins.Shipped);
			MERGE_SETTING(Plugins.TolerateMissing);
			MERGE_SETTING(Rendering.Culling);
			MERGE_SETTING(Rendering.Shadows);
			MERGE_SETTING(Rendering.ShadowMapSize);
			MERGE_SETTING(Rendering.MaxDirectionalLights);
			MERGE_SETTING(Rendering.MaxPointLights);
			MERGE_SETTING(Rendering.GpuTiming);
			MERGE_SETTING(Rendering.Vsync);
			MERGE_SETTING(Rendering.Instancing);
			MERGE_SETTING(Rendering.OpenGLPresentWaitMs);
			MERGE_SETTING(Rendering.VulkanPresentWaitMs);
			MERGE_SETTING(Rendering.Anisotropy);
			MERGE_SETTING(Rendering.Msaa);
			MERGE_SETTING(Rendering.RenderScale);
			MERGE_SETTING(Physics.FixedStepHz);
			MERGE_SETTING(Physics.Gravity);
			MERGE_SETTING(Physics.Multithreaded);
			MERGE_SETTING(Physics.Cloth.Mode);
			MERGE_SETTING(Physics.Cloth.BudgetMs);
			MERGE_SETTING(Physics.Channels.ChannelNames);
			MERGE_SETTING(Physics.Channels.ChannelTypes);
			MERGE_SETTING(Physics.Channels.Matrix);
			MERGE_SETTING(Physics.Channels.Profiles);
			MERGE_SETTING(Streaming.ViewDistance);
			MERGE_SETTING(Streaming.UnloadDistance);
			MERGE_SETTING(Streaming.TimeBudgetMs);
			MERGE_SETTING(Streaming.AsyncIO);
			MERGE_SETTING(Streaming.CellSize);
			MERGE_SETTING(Streaming.Plane);
			MERGE_SETTING(Streaming.MaxConcurrentLoads);
			MERGE_SETTING(Window.Title);
			MERGE_SETTING(Window.Width);
			MERGE_SETTING(Window.Height);
			MERGE_SETTING(Window.Fullscreen);
			MERGE_SETTING(Window.Resizable);
			MERGE_SETTING(Packaging.DefaultProfile);
			MERGE_SETTING(Packaging.StripSourceTextures);
			MERGE_SETTING(Packaging.OutputDir);
			MERGE_SETTING(Input.MapPath);
			MERGE_SETTING(Input.DefaultDeadZone);
			MERGE_SETTING(Input.MouseSensitivity);
			MERGE_SETTING(Input.InvertMouseY);
			MERGE_SETTING(Input.PairingMode);
			MERGE_SETTING(Input.EnableGamepad);
			MERGE_SETTING(Audio.MasterVolume);
			MERGE_SETTING(Audio.MusicVolume);
			MERGE_SETTING(Audio.SfxVolume);
			MERGE_SETTING(Audio.VoiceVolume);
			MERGE_SETTING(Audio.UiVolume);
			MERGE_SETTING(Audio.AmbienceVolume);
			MERGE_SETTING(Audio.SpatialAudioEnabled);
			MERGE_SETTING(Audio.MultiRayOcclusion);
			MERGE_SETTING(Audio.MaxPhysicalVoices);
			MERGE_SETTING(Audio.DopplerScale);
			MERGE_SETTING(Navigation.DefaultAgentRadius);
			MERGE_SETTING(Navigation.DefaultAgentHeight);
			MERGE_SETTING(Navigation.MaxClimbSlopeDeg);
			MERGE_SETTING(Navigation.StepHeight);
			MERGE_SETTING(Navigation.VoxelSize);
			MERGE_SETTING(Navigation.AutoRebuildOnLoad);
			MERGE_SETTING(Scripting.HotReloadEnabled);
			MERGE_SETTING(Scripting.HotReloadPollIntervalMs);
			MERGE_SETTING(Scripting.SandboxInstructionLimit);
			MERGE_SETTING(Scripting.SandboxTimeLimitMs);
			MERGE_SETTING(Scripting.GenerateLuaStubsOnStart);
			MERGE_SETTING(Localization.DefaultLocale);
			MERGE_SETTING(Localization.FallbackLocale);
			MERGE_SETTING(Localization.SupportedLocales);
		}
#undef MERGE_SETTING
		if (!Asset::ProjectManifest::SaveIfUnchanged(path, current, expected, &error)) return false;
		edits = current;
		if (imports)
		{
			m_DiskBaseline->ImportDefaults = m_EditorBaseline.ImportDefaults =
				m_Manifest.ImportDefaults = current.ImportDefaults;
		}
		else
		{
			// An import draft may still be pending while project settings flush.
			if (m_ImportDirty) current.ImportDefaults = m_DiskBaseline->ImportDefaults;
			m_DiskBaseline = current;
			if (m_ImportDirty) current.ImportDefaults = m_EditorBaseline.ImportDefaults;
			m_EditorBaseline = current;
			if (m_ImportDirty) current.ImportDefaults = m_Manifest.ImportDefaults;
			else Asset::ModelImportSettings::SetProjectDefaults(current.ImportDefaults);
			m_Manifest = std::move(current);
		}
		return true;
	}

	bool SettingsPanel::FlushPendingSave(std::string* message)
	{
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
			m_PendingSave = false;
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

	bool SettingsPanel::FlushBeforeClose(std::string* message)
	{
		if (message) message->clear();
		m_SaveFailure.clear();
		std::string detail;
		if (m_PendingSave && !FlushPendingSave(&detail))
		{
			m_SaveFailure = detail;
			if (message) *message = detail;
			return false;
		}
		if (!m_ImportDirty) return true;
		detail.clear();
		if (!m_Host || !m_Host->SaveProjectImportDefaults(m_Manifest.ImportDefaults, &detail))
		{
			m_SaveFailure = detail.empty() ? Wui::Tr("settings.status.save_failed", "Save failed") : detail;
			m_Status = m_SaveFailure;
			m_StatusIsError = true;
			if (message) *message = m_SaveFailure;
			return false;
		}
		m_ImportDirty = false;
		m_Status = Wui::Tr("settings.status.saved", "Saved automatically to project.we.yaml");
		m_StatusIsError = false;
		return true;
	}

	void SettingsPanel::MarkImportDirty()
	{
		m_ImportDirty = true;
		m_SaveFailure.clear();
		m_LastChangeSeconds = SettingsNowSeconds();
		m_Status = Wui::Tr("settings.import.pending", "Pending save — the importer still uses the saved defaults.");
		m_StatusIsError = false;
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
		auto registerRow = [this, &registry](SettingDescriptor descriptor, ReadFn read, WriteFn write,
			FlagFn isDefault, FlagFn reset)
		{
			descriptor.Read = std::move(read);
			descriptor.Write = [this, write = std::move(write)](const std::string& value, std::string* error) {
				if (!write(value, error)) return false;
				MarkImportDirty();
				return true;
			};
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = [this, reset = std::move(reset)] {
				if (!reset()) return false;
				MarkImportDirty();
				return true;
			};
			registry.Register(std::move(descriptor));
		};

		registerRow(describe("import.model.scale", SettingType::Float, SettingApply::Immediate,
				"Model Scale",
				"Model scale\nScales the source during import and bakes it into geometry and nodes (not a runtime scale).\nDefault: 1.0. Applies on the next import.",
				"x", 0.001, 1000.0, 0.1),
			[this] { return std::to_string(m_Manifest.ImportDefaults.Scale); },
			[this](const std::string& value, std::string* error)
			{
				char* end = nullptr;
				const float parsed = std::strtof(value.c_str(), &end);
				if (end == value.c_str() || *end || !std::isfinite(parsed) || parsed < .001f || parsed > 1000.f)
				{
					if (error) *error = Wui::Tr("settings.import.model.scale.error",
						"Scale must be between 0.001 and 1000.");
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
	}

	bool SettingsPanel::CanEditWorld() const
	{
		return m_Host && !m_Host->IsReadOnlyMode() && m_Host->GetActiveScene() != nullptr;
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
			return world ? CanEditWorld() : m_Host && !m_Host->IsReadOnlyMode();
		};
		descriptor.IsEnabled = enabled;
		descriptor.DisabledReason = "Stop Play or Simulate and open an editable level.";
		descriptor.Options.push_back({ "", world ? Wui::Tr("settings.ui_entry.inherit", "Inherit project")
			: Wui::Tr("settings.ui_entry.legacy", "Keep existing startup") });
		descriptor.Options.push_back({ "script", Wui::Tr("settings.ui_entry.script", "Script managed") });
		descriptor.Write = [this, world, enabled](const std::string& value, std::string* error)
		{
			const auto fail = [&](const std::string& message) {
				m_Status = message;
				m_StatusIsError = true;
				if (error) *error = message;
				return false;
			};
			if (!enabled()) return fail(Wui::Tr("settings.world.stop_first", "Stop Play or Simulate and open an editable level."));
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
			descriptor.Write = [this, worldOf](const std::string& value, std::string* error)
			{
				Scene* scene = worldOf();
				if (!scene)
				{
					if (error) *error = Wui::Tr("settings.world.no_scene",
						"No scene is open — open a .wlevel first");
					return false;
				}
				scene->GetWorldSettings().PhysicsDebug = value == "true";
				if (CanEditWorld()) m_Host->MarkDocumentDirty();
				return true;
			};
			descriptor.IsDefault = [worldOf]
			{
				const Scene* scene = worldOf();
				return !scene || !scene->GetWorldSettings().PhysicsDebug;
			};
			descriptor.Reset = [this, worldOf]
			{
				if (!CanEditWorld()) return false;
				worldOf()->GetWorldSettings().PhysicsDebug = false;
				m_Host->MarkDocumentDirty();
				return true;
			};
			descriptor.IsEnabled = [worldOf] { return worldOf() != nullptr; };
			descriptor.DisabledReason = "No scene is open — open a .wlevel first";
			registry.Register(std::move(descriptor));
		}

		// The registry is also used outside the property rows. Guard both the
		// displayed state and the actual write/reset against a runtime clone.
		const auto registerPersistent = [this, &registry](SettingDescriptor descriptor) {
			const auto enabled = [this, dependency = descriptor.IsEnabled] {
				return CanEditWorld() && (!dependency || dependency());
			};
			descriptor.IsEnabled = enabled;
			descriptor.Write = [this, enabled, write = std::move(descriptor.Write)](const std::string& value, std::string* error) {
				if (!enabled())
				{
					if (error) *error = CanEditWorld()
						? Wui::Tr("settings.world.physics.gravity.disabled", "Switch Scene Gravity to Custom first.")
						: Wui::Tr("settings.world.stop_first", "Stop Play or Simulate and open an editable level.");
					return false;
				}
				if (!write(value, error)) return false;
				m_Host->MarkDocumentDirty();
				return true;
			};
			if (descriptor.Reset)
				descriptor.Reset = [this, enabled, reset = std::move(descriptor.Reset)] {
					if (!enabled() || !reset()) return false;
					m_Host->MarkDocumentDirty();
					return true;
				};
			registry.Register(std::move(descriptor));
		};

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
				if (value != "project" && value != "custom")
				{
					if (error) *error = Wui::Tr("settings.world.gravity_invalid", "Choose Follow project or Custom.");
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
			descriptor.DisabledReason = "Stop Play or Simulate and open an editable level.";
			registerPersistent(std::move(descriptor));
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
				char* end = nullptr;
				const float parsed = std::strtof(value.c_str(), &end);
				if (end == value.c_str() || *end || !std::isfinite(parsed) || parsed < -100.f || parsed > 100.f)
				{
					if (error) *error = Wui::Tr("settings.world.physics.gravity.error",
						"Gravity must be between -100 and 100 m/s².");
					return false;
				}
				scene->GetWorldSettings().Gravity = parsed;
				return true;
			};
			descriptor.IsEnabled = [modeIsCustom] { return modeIsCustom(); };
			descriptor.DisabledReason = "Gravity mode is 'Follow project' — switch it to Custom first";
			registerPersistent(std::move(descriptor));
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
			descriptor.DisabledReason = "Stop Play or Simulate and open an editable level.";
			registerPersistent(std::move(descriptor));
		}
	}

	void SettingsPanel::EnsureDefaultProfiles()
	{
		if (m_Manifest.Physics.Channels.Profiles.empty())
		{
			m_Manifest.Physics.Channels.Profiles = Asset::CollisionChannelConfig::Default().Profiles;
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

		const Wui::WuiRect viewport { page.X, page.Y + 32.0f, page.W, std::max(0.0f, page.H - 32.0f) };
		if (viewport.W <= 0.0f || viewport.H <= 0.0f) return;
		const bool profiles = m_CollisionSubTab == 1;
		const auto offsetId = Wui::HashId(profiles ? "settings.profiles.offset" : "settings.matrix.offset");
		float& offset = ctx.Persist<float>(offsetId, 0.0f);
		const auto minHeight = [](float width) { return width < 360.0f ? 448.0f : (width < 640.0f ? 336.0f : 212.0f); };
		const bool overflow = minHeight(viewport.W) > viewport.H;
		const float rail = overflow ? std::min(theme.Pad, viewport.W) : 0.0f;
		const Wui::WuiRect body { viewport.X, viewport.Y, viewport.W - rail, viewport.H };
		const float contentHeight = std::max(minHeight(body.W), body.H);
		if (overflow)
			Wui::ScrollBar(ctx, Wui::HashId(profiles ? "settings.profiles.viewport" : "settings.matrix.viewport"),
				{ body.X + body.W, body.Y, rail, body.H }, contentHeight, body.H, offset, theme, false);
		else
			offset = 0.0f;

		// Inner lists handle the wheel first. Only a wheel that left both lists in place
		// (outside a list or at its limit) can move the surrounding page.
		const float& listOffset = profiles ? m_ProfileListScrollY : m_ChannelsScrollY;
		const float& tableOffset = profiles ? m_ProfileScrollY : m_CollisionScrollY;
		const float listBefore = listOffset;
		const float tableBefore = tableOffset;
		const float wheel = overflow && ctx.IsHovered(viewport) ? ctx.Input().Wheel : 0.0f;
		const auto finishScroll = [&]()
		{
			if (wheel != 0.0f && listOffset == listBefore && tableOffset == tableBefore)
				offset = std::clamp(offset - wheel * 40.0f, 0.0f, contentHeight - body.H);
		};
		Wui::ClipScope clip(ctx, body);
		const Wui::WuiRect subPage { body.X, body.Y - offset, body.W, contentHeight };
		if (profiles)
		{
			RenderCollisionProfiles(ctx, subPage, theme, host);
			finishScroll();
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
				if (channels.GetChannelType(i) == Asset::CollisionChannelType::Trace)
				{
					activeTraceChannels.push_back(i);
				}
				else
				{
					activeObjectChannels.push_back(i);
				}
			}
		}

		CollisionToolbar tools { ctx, theme, subPage };

		const bool isObj = (m_ChannelFilter == 0);
		const bool isTrace = (m_ChannelFilter == 1);
		const bool isAll = (m_ChannelFilter == 2);

		if (tools.Button("settings.collision.filter.obj",
			Wui::Tr("settings.collision.filter.obj", "Object Channels"),
			Wui::Tr("settings.collision.filter.obj.tooltip",
				"Filter to Object channels (physical rigid bodies and collision shapes)"), isObj))
		{
			m_ChannelFilter = 0;
			m_ChannelsScrollY = m_CollisionScrollY = 0.f;
		}

		if (tools.Button("settings.collision.filter.trace",
			Wui::Tr("settings.collision.filter.trace", "Trace Channels"),
			Wui::Tr("settings.collision.filter.trace.tooltip",
				"Filter to Trace channels (Visibility, Camera, WeaponBullet, rays and sweep queries)"), isTrace))
		{
			m_ChannelFilter = 1;
			m_ChannelsScrollY = m_CollisionScrollY = 0.f;
		}

		if (tools.Button("settings.collision.filter.all",
			Wui::Tr("settings.collision.filter.all", "All Channels (0..63)"),
			Wui::Tr("settings.collision.filter.all.tooltip",
				"Display full 64-channel cross-category matrix"), isAll))
		{
			m_ChannelFilter = 2;
			m_ChannelsScrollY = m_CollisionScrollY = 0.f;
		}

		const auto countLabel = Wui::TrFormat("settings.collision.count", "{count} active ({objects} object, {traces} trace)",
			{ { "count", std::to_string(activeAllChannels.size()) },
			  { "objects", std::to_string(activeObjectChannels.size()) },
			  { "traces", std::to_string(activeTraceChannels.size()) } });
		if (tools.X + ctx.MeasureTextWidth(countLabel, theme.FontSizeSmall) > subPage.X + subPage.W)
			tools.NextRow();
		Wui::LiteralLabel(ctx, { tools.X, tools.Y, subPage.X + subPage.W - tools.X, theme.ControlHeight },
			countLabel, theme.TextMuted, theme.FontSizeSmall);
		tools.NextRow();

		if (tools.Button("settings.collision.reset", Wui::Tr("settings.collision.reset", "Reset Defaults"),
			Wui::Tr("settings.collision.reset.tooltip", "Reset all collision channels, matrix, and profiles to factory defaults")))
		{
			channels = Asset::CollisionChannelConfig::Default();
			EnsureDefaultProfiles();
			commitPhysics();
		}

		const auto& matrixRows = m_ChannelFilter == 1 ? activeTraceChannels :
			m_ChannelFilter == 0 ? activeObjectChannels : activeAllChannels;
		const auto& matrixCols = m_ChannelFilter == 2 ? activeAllChannels : activeObjectChannels;
		const bool isSymmetric = m_ChannelFilter != 1;
		const auto batch = [&](const char* id, const std::string& label, const std::string& tip, Asset::CollisionResponse response) {
			const bool enabled = !matrixRows.empty() && !matrixCols.empty();
			if (!tools.Button(id, label, enabled ? tip : Wui::Tr("settings.collision.no_pairs",
				"No active channel pairs match this filter."), false, enabled)) return;
			for (const uint8_t a : matrixRows)
				for (const uint8_t b : matrixCols)
					channels.SetCollisionResponse(a, b, response);
			commitPhysics();
		};
		batch("settings.collision.all_block", Wui::Tr("settings.collision.all_block", "All Block"),
			Wui::Tr("settings.collision.all_block.tooltip", "Block every pair in the filtered matrix."), Asset::CollisionResponse::Block);
		batch("settings.collision.all_overlap", Wui::Tr("settings.collision.all_overlap", "All Overlap"),
			Wui::Tr("settings.collision.all_overlap.tooltip", "Overlap every pair in the filtered matrix."), Asset::CollisionResponse::Overlap);
		batch("settings.collision.all_ignore", Wui::Tr("settings.collision.all_ignore", "All Ignore"),
			Wui::Tr("settings.collision.all_ignore.tooltip", "Ignore every pair in the filtered matrix."), Asset::CollisionResponse::Ignore);

		const std::string viewLabel = m_CollisionTriangleOnly
			? Wui::Tr("settings.collision.view_triangle", "View: Triangle")
			: Wui::Tr("settings.collision.view_full", "View: Full Grid");
		if (tools.Button("settings.collision.view_mode", viewLabel,
			Wui::Tr("settings.collision.view_mode.tooltip", "Toggle between Full Matrix and Lower Triangle view")))
			m_CollisionTriangleOnly = !m_CollisionTriangleOnly;

		const auto profileLabel = Wui::TrFormat("settings.collision.goto_profiles", "Profiles ({count})...",
			{ { "count", std::to_string(channels.Profiles.size()) } });
		if (tools.Button("settings.collision.goto_profiles", profileLabel,
			Wui::Tr("settings.collision.goto_profiles.tooltip", "Switch to Collision Profiles selector and manager")))
			m_CollisionSubTab = 1;

		tools.NextRow();
		const float contentTop = tools.Y;
		const float contentH = std::max(0.0f, subPage.Y + subPage.H - contentTop);
		const bool narrow = subPage.W < 640.0f;
		const float listW = narrow ? subPage.W : 260.0f;
		const float listH = narrow ? std::clamp(contentH * 0.45f, 72.0f, 160.0f) : contentH;
		const Wui::WuiRect listRect { subPage.X, contentTop, listW, listH };

		const float matrixX = narrow ? subPage.X : subPage.X + listW + 12.0f;
		const float matrixY = narrow ? contentTop + listH + 8.0f : contentTop;
		const float matrixW = narrow ? subPage.W : subPage.W - listW - 12.0f;
		const float matrixH = narrow ? std::max(60.0f, contentH - listH - 8.0f) : contentH;
		const Wui::WuiRect matrixRect { matrixX, matrixY, matrixW, matrixH };
		const auto traceLabel = Wui::Tr("settings.collision.trace", "Trace");
		const auto objectLabel = Wui::Tr("settings.collision.object", "Object");

		{
			const auto add = Wui::Tr("settings.collision.add", "+ Add Slot");
			const std::string filterLabel = m_ShowAllChannels
				? Wui::Tr("settings.collision.show_all", "All Slots")
				: Wui::Tr("settings.collision.show_active", "Active");
			const float addW = std::min(listRect.W * 0.48f, ctx.MeasureTextWidth(add, theme.FontSizeTitle) + 16.0f);
			const float filterW = std::min(listRect.W * 0.48f, ctx.MeasureTextWidth(filterLabel, theme.FontSizeTitle) + 16.0f);
			const Wui::WuiRect addRect { listRect.X + listRect.W - addW, listRect.Y, addW, 20.0f };
			const Wui::WuiRect filterRect { addRect.X - filterW - 4.0f, listRect.Y, filterW, 20.0f };
			Wui::LiteralLabel(ctx, { listRect.X, listRect.Y, filterRect.X - listRect.X - 4.0f, 20.0f },
				Wui::Tr("settings.collision.channels", "Active Channels"), theme.Text, theme.FontSizeSmall);
			if (Wui::Button(ctx, Wui::HashId("settings.collision.ch.filter"), filterRect, filterLabel, theme))
			{
				m_ShowAllChannels = !m_ShowAllChannels;
			}
			Wui::Tooltip(ctx, filterRect,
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
					addRect, add, theme))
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
				Wui::Tooltip(ctx, addRect,
					Wui::Tr("settings.collision.add.tooltip", "Claim next available channel slot in this category"));
			}

			const float listBodyTop = listRect.Y + 24.0f;
			const float listBodyHeight = std::max(20.0f, listRect.H - 24.0f);
			const Wui::WuiRect listViewport { listRect.X, listBodyTop, listRect.W, listBodyHeight };

			std::vector<uint8_t> channelsToDisplay;
			if (m_ShowAllChannels)
			{
				for (uint8_t i = 0; i < Asset::CollisionChannelConfig::kMaxChannels; ++i)
				{
					const bool trace = channels.ChannelNames[i].empty()
						? i >= Asset::CollisionChannelConfig::kTraceChannelStart
						: channels.GetChannelType(i) == Asset::CollisionChannelType::Trace;
					if (m_ChannelFilter == 2 || trace == (m_ChannelFilter == 1))
						channelsToDisplay.push_back(i);
				}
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
				const bool isTraceSlot = isActive ? channels.GetChannelType(chIdx) == Asset::CollisionChannelType::Trace
					: chIdx >= Asset::CollisionChannelConfig::kTraceChannelStart;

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
				const auto typeLabel = isTraceSlot ? Wui::Tr("settings.collision.trace_short", "Trc")
					: Wui::Tr("settings.collision.object_short", "Obj");
				if (!isActive)
				{
					Wui::ButtonEx(ctx, typeId, typeRect, typeLabel, theme, false, false,
						Wui::Tr("settings.collision.claim_first", "Claim the slot before changing its type."));
				}
				else
				{
					if (Wui::Button(ctx, typeId, typeRect, typeLabel, theme, &typeStyle) &&
						channels.SetChannelType(chIdx, isTraceSlot ? Asset::CollisionChannelType::Object : Asset::CollisionChannelType::Trace))
						commitPhysics();
					const auto tip = Wui::TrFormat("settings.collision.switch_type",
						"Channel #{id} ({type}). Switch to {next}.",
						{ { "id", std::to_string(chIdx) }, { "type", isTraceSlot ? traceLabel : objectLabel },
						  { "next", isTraceSlot ? objectLabel : traceLabel } });
					Wui::Tooltip(ctx, typeRect, tip);
					if (const auto* live = Wui::WuiAccessibility::Get().Find(typeId))
					{
						auto node = *live;
						node.Label = badge + std::string(" ") + channels.ChannelNames[chIdx];
						node.Value = channels.GetChannelType(chIdx) == Asset::CollisionChannelType::Trace ? "trace" : "object";
						node.Tooltip = tip;
						Wui::WuiAccessibility::Get().Register(node);
					}
				}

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

					if (Wui::TextField(ctx, fieldId, fieldRect, buf, theme) && buf != channels.ChannelNames[chIdx] &&
						buf.find_first_not_of(" \t\r\n") != std::string::npos)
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
					Wui::Tooltip(ctx, fieldRect, Wui::TrFormat("settings.collision.claim.tooltip",
						"Activate and claim channel slot #{id}", { { "id", std::to_string(chIdx) } }));
				}
			}
			Wui::EndScrollArea(ctx);
		}

		{
			const size_t numRows = matrixRows.size();
			const size_t numCols = matrixCols.size();
			const float kRowHeaderW = std::min(104.0f, std::max(0.0f, matrixW - 44.0f));
			constexpr float kColW = 44.0f;
			constexpr float kHeaderH = 24.0f;
			constexpr float kRowH = 24.0f;

			const size_t capacity = std::max<size_t>(1, static_cast<size_t>((matrixW - kRowHeaderW) / kColW));
			auto& first = ctx.Persist<size_t>(Wui::HashId("settings.collision.first_column"), 0);
			const size_t lastStart = numCols > capacity ? numCols - capacity : 0;
			first = std::min(first, lastStart);
			if (lastStart > 0)
			{
				const float navW = std::min(kRowHeaderW * 0.5f, 28.0f);
				if (Wui::ButtonEx(ctx, Wui::HashId("settings.collision.prev_columns"),
					{ matrixRect.X, matrixRect.Y, navW, 20.0f }, "<", theme, first > 0, false,
					Wui::Tr("settings.collision.prev_columns", "Previous channels")))
					first = first > capacity ? first - capacity : 0;
				if (Wui::ButtonEx(ctx, Wui::HashId("settings.collision.next_columns"),
					{ matrixRect.X + kRowHeaderW - navW, matrixRect.Y, navW, 20.0f }, ">", theme, first < lastStart, false,
					Wui::Tr("settings.collision.next_columns", "Next channels")))
					first = std::min(lastStart, first + capacity);
				Wui::LiteralLabel(ctx, { matrixRect.X + navW + 4.0f, matrixRect.Y, kRowHeaderW - navW * 2.0f - 8.0f, 20.0f },
					std::to_string(first + 1) + "-" + std::to_string(first + capacity), theme.TextMuted, theme.FontSizeCaption);
			}
			else
			{
				Wui::LiteralLabel(ctx, { matrixRect.X + 4.0f, matrixRect.Y, kRowHeaderW - 8.0f, kHeaderH }, m_ChannelFilter == 1
					? Wui::Tr("settings.collision.trace_object", "Trace / Obj") : Wui::Tr("settings.collision.channel", "Channel"),
					theme.TextMuted, theme.FontSizeCaption);
			}

			const size_t end = std::min(numCols, first + capacity);
			for (size_t c = first; c < end; ++c)
			{
				const uint8_t chB = matrixCols[c];
				const float colX = matrixRect.X + kRowHeaderW + static_cast<float>(c - first) * kColW;
				const Wui::WuiRect colHeaderRect { colX, matrixRect.Y, kColW, kHeaderH };

				const std::string& colName = channels.ChannelNames[chB];
				const std::string colLabel = "#" + std::to_string(chB) + " " + colName;
				Wui::LiteralLabel(ctx, { colX + 2.0f, matrixRect.Y, kColW - 4.0f, kHeaderH },
					colLabel, theme.TextMuted, theme.FontSizeCaption);
				const bool isTraceB = (channels.GetChannelType(chB) == Asset::CollisionChannelType::Trace);
				Wui::Tooltip(ctx, colHeaderRect, Wui::TrFormat("settings.collision.column", "Column {channel} ({type})",
					{ { "channel", colLabel }, { "type", isTraceB ? traceLabel : objectLabel } }));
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
				const std::string rowLabel = "#" + std::to_string(chA) + " " + rName;
				const bool isTraceA = (channels.GetChannelType(chA) == Asset::CollisionChannelType::Trace);
				Wui::LiteralLabel(ctx, { rowsViewport.X + 4.0f, rowY, kRowHeaderW - 8.0f, kRowH },
					rowLabel, isTraceA ? theme.Warning : theme.Text, theme.FontSizeCaption);
				Wui::Tooltip(ctx, rowHeaderRect, Wui::TrFormat("settings.collision.row", "Row {channel} ({type})",
					{ { "channel", rowLabel }, { "type", isTraceA ? traceLabel : objectLabel } }));

				for (size_t c = first; c < end; ++c)
				{
					const uint8_t chB = matrixCols[c];
					const float cellX = rowsViewport.X + kRowHeaderW + static_cast<float>(c - first) * kColW;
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

					std::string cellLabel = Wui::Tr("settings.collision.ignore_short", "[-]");
					std::string tipKind = Wui::Tr("settings.collision.ignore", "Ignore");
					Wui::WuiColor textColor = theme.TextDisabled;

					if (current == Asset::CollisionResponse::Block)
					{
						cellLabel = Wui::Tr("settings.collision.block_short", "[B]");
						tipKind = Wui::Tr("settings.collision.block", "Block");
						textColor = theme.Success;
					}
					else if (current == Asset::CollisionResponse::Overlap)
					{
						cellLabel = Wui::Tr("settings.collision.overlap_short", "[O]");
						tipKind = Wui::Tr("settings.collision.overlap", "Overlap");
						textColor = theme.Warning;
					}

					Wui::WuiButtonStyle cellStyle;
					cellStyle.FontSize = 11.0f;
					cellStyle.PaddingX = std::max(0.0f, (cellRect.W - ctx.MeasureTextWidth(cellLabel, cellStyle.FontSize)) * 0.5f);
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

					const auto combined = channels.EvaluateInteraction(chA, chB);
					const auto effective = combined == Asset::CollisionResponse::Block ? Wui::Tr("settings.collision.block", "Block")
						: combined == Asset::CollisionResponse::Overlap ? Wui::Tr("settings.collision.overlap", "Overlap")
						: Wui::Tr("settings.collision.ignore", "Ignore");
					const auto cellTip = Wui::TrFormat("settings.collision.cell.tooltip",
							"{from} ↔ {to}\nResponse: {response} · Effective: {effective}\nClick to cycle: Block → Overlap → Ignore",
							{ { "response", tipKind }, { "effective", effective }, { "from", rowLabel },
							  { "to", "#" + std::to_string(chB) + " " + channels.ChannelNames[chB] } });
					if (ctx.Focus() == cellId) ctx.SetTooltip(cellTip);
					else Wui::Tooltip(ctx, cellRect, cellTip);
					if (const auto* live = Wui::WuiAccessibility::Get().Find(cellId))
					{
						auto node = *live;
						node.Value = tipKind;
						node.Tooltip = cellTip;
						Wui::WuiAccessibility::Get().Register(node);
					}
				}
			}

			Wui::EndScrollArea(ctx);
		}
		finishScroll();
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

		CollisionToolbar tools { ctx, theme, page };
		if (tools.Button("settings.profiles.back", Wui::Tr("settings.profiles.back", "< Back to Matrix"),
			Wui::Tr("settings.profiles.back.tooltip", "Return to Collision Matrix grid view")))
			m_CollisionSubTab = 0;
		if (tools.Button("settings.profiles.reset", Wui::Tr("settings.profiles.reset", "Reset Default Profiles"),
			Wui::Tr("settings.profiles.reset.tooltip", "Restore preset collision profiles to default response configurations")))
		{
			channels.Profiles = Asset::CollisionChannelConfig::Default().Profiles;
			EnsureDefaultProfiles();
			commitPhysics();
		}

		tools.NextRow();
		const float contentTop = tools.Y;
		const float contentH = std::max(0.0f, page.Y + page.H - contentTop);
		const bool narrow = page.W < 600.0f;
		const float listW = narrow ? page.W : 220.0f;
		const float listH = narrow ? std::clamp(contentH * 0.28f, 64.0f, 140.0f) : contentH;
		const Wui::WuiRect profListRect { page.X, contentTop, listW, listH };

		const float detailX = narrow ? page.X : page.X + listW + 12.0f;
		const float detailY = narrow ? contentTop + listH + 8.0f : contentTop;
		const float detailW = narrow ? page.W : page.W - listW - 12.0f;
		const float detailH = narrow ? std::max(60.0f, contentH - listH - 8.0f) : contentH;
		const Wui::WuiRect detailRect { detailX, detailY, detailW, detailH };

		{
			Wui::LiteralLabel(ctx, { profListRect.X, profListRect.Y, profListRect.W, 20.0f },
				Wui::TrFormat("settings.profiles.count", "Profiles ({count})",
					{ { "count", std::to_string(channels.Profiles.size()) } }), theme.Text, theme.FontSizeSmall);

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
					Wui::TrFormat("settings.profiles.select", "Select profile: {name}", { { "name", itemLabel } })))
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
			const auto profileTitle = Wui::TrFormat("settings.profile.title", "Profile: {name}", { { "name", profile.Name } });
			const std::string objTypeName = (profile.ObjectType < Asset::CollisionChannelConfig::kMaxChannels &&
				!channels.ChannelNames[profile.ObjectType].empty())
				? channels.ChannelNames[profile.ObjectType]
				: Wui::Tr("settings.collision.channel", "Channel");
			const auto objectTitle = Wui::TrFormat("settings.profile.object_type", "Object Type: #{id} ({name})",
				{ { "id", std::to_string(profile.ObjectType) }, { "name", objTypeName } });
			const float nameW = ctx.MeasureTextWidth(profileTitle, theme.FontSizeBody);
			const float objectW = ctx.MeasureTextWidth(objectTitle, theme.FontSizeSmall);
			const float navW = std::min(24.0f, std::max(0.0f, (detailW - 4.0f) * 0.5f));
			const float prevX = detailX + detailW - 2.0f * navW - 4.0f;
			const bool stacked = nameW + objectW + 16.0f > prevX - detailX;
			Wui::LiteralLabel(ctx, { detailX, cardY, stacked ? detailW : nameW, 20.0f }, profileTitle,
				theme.Text, theme.FontSizeBody);
			if (stacked) cardY += 24.0f;
			const float typeX = stacked ? detailX : detailX + nameW + 8.0f;
			Wui::LiteralLabel(ctx, { typeX, cardY, prevX - typeX - 4.0f, 20.0f }, objectTitle,
				theme.Accent, theme.FontSizeSmall);

			const Wui::WuiRect prevRect { prevX, cardY, navW, 20.0f };
			const Wui::WuiRect nextRect { prevX + navW + 4.0f, cardY, navW, 20.0f };
			if (Wui::Button(ctx, Wui::HashId("settings.profile.prev_obj"), prevRect, "<", theme))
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
			Wui::Tooltip(ctx, prevRect, Wui::Tr("settings.profile.prev_obj", "Switch to previous active Object channel"));
			if (Wui::Button(ctx, Wui::HashId("settings.profile.next_obj"), nextRect, ">", theme))
			{
				for (size_t ch = profile.ObjectType + 1; ch < Asset::CollisionChannelConfig::kMaxChannels; ++ch)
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
			Wui::Tooltip(ctx, nextRect, Wui::Tr("settings.profile.next_obj", "Switch to next active Object channel"));

			CollisionToolbar actions { ctx, theme, detailRect };
			actions.Y = cardY + 24.0f;
			const auto matchesProfileFilter = [&](uint8_t ch) {
				if (channels.ChannelNames[ch].empty()) return false;
				const bool trace = channels.GetChannelType(ch) == Asset::CollisionChannelType::Trace;
				return m_ProfileChannelFilter == 0 || trace == (m_ProfileChannelFilter == 2);
			};
			const auto setAll = [&](const char* id, const std::string& label, const std::string& tip, Asset::CollisionResponse response)
			{
				if (actions.Button(id, label, tip))
				{
					for (uint8_t ch = 0; ch < Asset::CollisionChannelConfig::kMaxChannels; ++ch)
						if (matchesProfileFilter(ch)) profile.Responses.SetResponse(ch, response);
					commitPhysics();
				}
			};
			setAll("settings.profile.all_block", Wui::Tr("settings.profile.all_block", "All Block"),
				Wui::Tr("settings.profile.all_block.tooltip", "Set visible channel responses in this profile to Block"), Asset::CollisionResponse::Block);
			setAll("settings.profile.all_overlap", Wui::Tr("settings.profile.all_overlap", "All Overlap"),
				Wui::Tr("settings.profile.all_overlap.tooltip", "Set visible channel responses in this profile to Overlap"), Asset::CollisionResponse::Overlap);
			setAll("settings.profile.all_ignore", Wui::Tr("settings.profile.all_ignore", "All Ignore"),
				Wui::Tr("settings.profile.all_ignore.tooltip", "Set visible channel responses in this profile to Ignore"), Asset::CollisionResponse::Ignore);

			const auto allLabel = Wui::Tr("settings.profile.filter.all", "All");
			const auto objectLabel = Wui::Tr("settings.collision.object", "Object");
			const auto traceLabel = Wui::Tr("settings.collision.trace", "Trace");
			const float filtersW = ctx.MeasureTextWidth(allLabel, theme.FontSizeTitle)
				+ ctx.MeasureTextWidth(objectLabel, theme.FontSizeTitle) + ctx.MeasureTextWidth(traceLabel, theme.FontSizeTitle)
				+ theme.Pad * 6.0f + theme.PadSmall * 2.0f;
			if (actions.X + filtersW > detailX + detailW) actions.NextRow();
			if (actions.Button("settings.profile.filter.all", allLabel,
				Wui::Tr("settings.profile.filter.all.tooltip", "Show all active channels"), m_ProfileChannelFilter == 0))
				m_ProfileChannelFilter = 0;
			if (actions.Button("settings.profile.filter.obj", objectLabel,
				Wui::Tr("settings.profile.filter.obj.tooltip", "Filter to Object channels"), m_ProfileChannelFilter == 1))
				m_ProfileChannelFilter = 1;
			if (actions.Button("settings.profile.filter.trace", traceLabel,
				Wui::Tr("settings.profile.filter.trace.tooltip", "Filter to Trace channels"), m_ProfileChannelFilter == 2))
				m_ProfileChannelFilter = 2;

			actions.NextRow();
			const float tableTop = actions.Y;
			const auto block = Wui::Tr("settings.collision.block", "Block");
			const auto overlap = Wui::Tr("settings.collision.overlap", "Overlap");
			const auto ignore = Wui::Tr("settings.collision.ignore", "Ignore");
			const float responseW = std::min(std::max(0.0f, (detailW - 8.0f) / 3.0f),
				std::max({ ctx.MeasureTextWidth(block, theme.FontSizeSmall), ctx.MeasureTextWidth(overlap, theme.FontSizeSmall),
					ctx.MeasureTextWidth(ignore, theme.FontSizeSmall) }) + 16.0f);
			const float responsesW = responseW * 3.0f + 8.0f;
			const float typeW = std::max(ctx.MeasureTextWidth(objectLabel, theme.FontSizeSmall),
				ctx.MeasureTextWidth(traceLabel, theme.FontSizeSmall)) + 12.0f;
			const bool splitRow = detailW < responsesW + typeW + 112.0f;
			const float rowHeight = splitRow ? 48.0f : 28.0f;
			const float typeColumnX = detailX + detailW - typeW - (splitRow ? 0.0f : responsesW);
			const float channelW = typeColumnX - detailX - 8.0f;
			const float responseX = detailX + detailW - responsesW;
			Wui::LiteralLabel(ctx, { detailX + 4.0f, tableTop, channelW, 20.0f },
				Wui::Tr("settings.profile.channel", "Target Channel"), theme.TextMuted, theme.FontSizeCaption);
			Wui::LiteralLabel(ctx, { typeColumnX, tableTop, typeW, 20.0f },
				Wui::Tr("settings.profile.type", "Type"), theme.TextMuted, theme.FontSizeCaption);
			if (!splitRow)
				Wui::LiteralLabel(ctx, { responseX, tableTop, responsesW, 20.0f },
					Wui::Tr("settings.profile.response", "Response Selection"), theme.TextMuted, theme.FontSizeCaption);

			std::vector<uint8_t> channelsToDisplay;
			channelsToDisplay.reserve(Asset::CollisionChannelConfig::kMaxChannels);
			for (uint8_t ch = 0; ch < static_cast<uint8_t>(Asset::CollisionChannelConfig::kMaxChannels); ++ch)
			{
				if (!matchesProfileFilter(ch)) continue;
				channelsToDisplay.push_back(ch);
			}

			const float rowsViewportTop = tableTop + 20.0f;
			const float rowsViewportH = std::max(20.0f, detailY + detailH - rowsViewportTop);
			const Wui::WuiRect tableArea { detailRect.X, rowsViewportTop, detailRect.W, rowsViewportH };

			const float totalTableH = static_cast<float>(channelsToDisplay.size()) * rowHeight;
			Wui::BeginScrollArea(ctx, tableArea, totalTableH, m_ProfileScrollY, theme,
				Wui::HashId("settings.profile.responses.scroll"));

			for (size_t rowIdx = 0; rowIdx < channelsToDisplay.size(); ++rowIdx)
			{
				const uint8_t ch = channelsToDisplay[rowIdx];
				const float rowY = tableArea.Y + static_cast<float>(rowIdx) * rowHeight - m_ProfileScrollY;
				if (rowY + rowHeight < tableArea.Y || rowY > tableArea.Y + tableArea.H)
					continue;

				const std::string& chName = channels.ChannelNames[ch];
				const bool isChTrace = channels.GetChannelType(ch) == Asset::CollisionChannelType::Trace;
				const Asset::CollisionResponse curResp = profile.Responses.GetResponse(ch);

				const std::string chLabel = "#" + std::to_string(ch) + " " + chName;
				Wui::LiteralLabel(ctx, { detailX + 4.0f, rowY, channelW, 20.0f }, chLabel, theme.Text, theme.FontSizeSmall);
				Wui::LiteralLabel(ctx, { typeColumnX, rowY, typeW, 20.0f }, isChTrace ? traceLabel : objectLabel,
					isChTrace ? theme.Warning : theme.Accent, theme.FontSizeSmall);

				const auto response = [&](int index, const char* id, const std::string& label,
					Asset::CollisionResponse value, const Wui::WuiColor& color)
				{
					const bool selected = curResp == value;
					const Wui::WuiRect button { responseX + index * (responseW + 4.0f),
						rowY + (splitRow ? 20.0f : 0.0f), responseW, 24.0f };
					Wui::WuiButtonStyle style;
					style.FontSize = theme.FontSizeSmall;
					style.PaddingX = theme.Pad;
					for (auto& state : style.Colors)
						state.Text = selected ? color : theme.TextMuted;
					style.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Normal)].Bg =
						selected ? theme.ActiveBg : theme.ContentBg;
					const auto key = id + std::to_string(m_SelectedProfile) + "." + std::to_string(ch);
					if (Wui::Button(ctx, Wui::HashId(key.c_str()), button, label, theme, &style))
					{
						profile.Responses.SetResponse(ch, value);
						commitPhysics();
					}
					if (ctx.IsHovered(button))
						Wui::Tooltip(ctx, button, Wui::TrFormat("settings.profile.response.tooltip",
							"{response} — Profile '{profile}' <-> Channel '{channel}'",
							{ { "response", label }, { "profile", profile.Name }, { "channel", chName } }));
				};
				response(0, "settings.profile.resp.b.", block, Asset::CollisionResponse::Block, theme.Success);
				response(1, "settings.profile.resp.o.", overlap, Asset::CollisionResponse::Overlap, theme.Warning);
				response(2, "settings.profile.resp.i.", ignore, Asset::CollisionResponse::Ignore, theme.Text);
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
		m_Page.Host = m_WorldPage.Host = &host;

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
				m_DiskBaseline = loaded;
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
			m_EditorBaseline = m_Manifest;
			Asset::ModelImportSettings::SetProjectDefaults(m_Manifest.ImportDefaults);
			m_Status = Wui::Tr("settings.status.loaded", "project.we.yaml");
			m_Initialized = true;
		}

		SyncFromEngine();

		if (!m_Registered)
		{
			RegisterProjectSettings();
			m_Registered = true;
		}

		const float pad = theme.Pad;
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
			}
		}

		const bool needsRendererRestart = (!m_Manifest.Renderer.empty() && m_Manifest.Renderer != Renderer::GetBackendName());
		std::string scopeNote;
		if (m_Tab == 1 || m_Tab == 3)
			scopeNote = m_Tab == 1
				? Wui::Tr("settings.import.scope", "New models use project defaults. Saved per-model settings take priority.")
				: host.IsReadOnlyMode()
					? Wui::Tr("settings.world.runtime", "Stop Play or Simulate to edit this level. Debug drawing affects this run only.")
					: host.GetActiveScene()
						? Wui::Tr("settings.world.scope", "Overrides apply to this level. Save the level to keep them.")
						: Wui::Tr("settings.world.no_scene", "No scene is open — open a .wlevel first");
		const float noteHeight = scopeNote.empty() ? 32.f : std::max(32.f,
			Wui::MeasureWrappedTextHeight(scopeNote, std::max(1.f, rect.W - 2.f * pad), theme.FontSizeSmall) + theme.PadSmall);
		const float footerHeight = noteHeight + 20.f + (needsRendererRestart ? 28.0f : 0.0f);
		const float pageTop = rect.Y + 4.0f + tabHeight + 8.0f;
		const Wui::WuiRect page { rect.X + pad, pageTop, rect.W - pad * 2.0f,
			std::max(0.f, rect.Y + rect.H - pageTop - footerHeight - 6.f) };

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
			Editor::DrawSettingsPage(ctx, page, theme, Settings::SettingScope::Import, { "Model" }, m_ImportPage);
		}
		else if (m_Tab == 2)
		{
			RenderCollisionTab(ctx, page, theme, host);
		}
		else
		{
			if (!m_WorldRegistered)
			{
				RegisterWorldSettings();
				m_WorldRegistered = true;
			}
			if (Editor::DrawSettingsPage(ctx, page, theme, Settings::SettingScope::World, { "Physics", "Scripting" }, m_WorldPage))
			{
				m_Status = host.IsReadOnlyMode()
					? Wui::Tr("settings.world.runtime_debug", "Debug drawing affects this run only.")
					: Wui::Tr("settings.world.status.applied",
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

		if ((m_PendingSave || m_ImportDirty) && m_SaveFailure.empty() &&
			(clothCommit || SettingsNowSeconds() - m_LastChangeSeconds >= 0.4))
			FlushBeforeClose();

		float y = page.Y + page.H + 6.0f;
		if (needsRendererRestart)
		{
			if (Wui::Button(ctx, Wui::HashId("settings.project.renderer.restart"),
				{ rect.X + pad, y, std::min(220.0f, page.W), 22.0f },
				Wui::Tr("settings.project.renderer.restart", "Restart Now to Apply"), theme))
			{
				host.ApplyProjectRendererChange(m_Manifest.Renderer);
			}
			y += 26.0f;
		}

		if (!scopeNote.empty())
		{
			const auto noteRect = Wui::WuiRect { page.X, y, page.W, noteHeight };
			Wui::LabelWrapped(ctx, { page.X, y }, scopeNote, page.W, theme.TextMuted, theme.FontSizeSmall, theme);
			Wui::WuiAccessNode scope;
			scope.Id = Wui::HashId("settings.scope");
			scope.Kind = "status";
			scope.Label = m_PanelTitle;
			scope.Value = scopeNote;
			scope.Rect = noteRect;
			scope.Interactive = false;
			Wui::WuiAccessibility::Get().Register(scope);
			y += noteHeight;
		}
		else
		{
			const Asset::RenderingSettings& rs = RenderSettings::Get();
			const Asset::PhysicsSettingsData& ps = PhysicsSettings::Get();
			const Asset::AudioSettingsData& as = AudioSettings::Get();
			const Asset::LocalizationSettingsData& ls = LocalizationSettings::Get();

			char gravBuf[24] = {};
			std::snprintf(gravBuf, sizeof(gravBuf), "%.2f", ps.Gravity);
			char volBuf[24] = {};
			std::snprintf(volBuf, sizeof(volBuf), "%.2f", as.MasterVolume);
			const auto on = Wui::Tr("settings.footer.on", "on");
			const auto off = Wui::Tr("settings.footer.off", "off");
			const std::string renderLine = Wui::TrFormat("settings.footer.render_summary",
				"Render: cull={culling} shadow={shadows} vsync={vsync} inst={instancing} sm={shadow_size} lights={dir_lights}+{point_lights} aniso={anisotropy}",
				{
					{ "culling", rs.Culling ? on : off },
					{ "shadows", rs.Shadows ? on : off },
					{ "vsync", Renderer::IsVsyncEnabled() ? on : off },
					{ "instancing", rs.Instancing ? on : off },
					{ "shadow_size", std::to_string(Renderer3D::GetShadowMapSize()) },
					{ "dir_lights", std::to_string(Renderer3D::GetMaxDirectionalLights()) },
					{ "point_lights", std::to_string(Renderer3D::GetMaxPointLights()) },
					{ "anisotropy", std::to_string(rs.Anisotropy) },
				});
			Wui::LiteralLabel(ctx, { page.X, y, page.W, 16.0f }, renderLine, theme.TextMuted, theme.FontSizeCaption);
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
			Wui::LiteralLabel(ctx, { page.X, y, page.W, 16.0f }, runtimeLine, theme.TextMuted, theme.FontSizeCaption);
			y += 16.0f;
		}

		Wui::WuiAccessNode statusNode;
		statusNode.Id = Wui::HashId("settings.status");
		statusNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		statusNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		statusNode.Kind = "status";
		statusNode.Label = "project settings status";
		const bool failed = !m_SaveFailure.empty();
		auto& confirmDiscard = ctx.Persist<bool>(Wui::HashId("settings.use_disk.confirm"), false);
		if (!failed) confirmDiscard = false;
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const std::string retryText = Wui::Tr("settings.retry", "Retry save");
		const std::string diskText = confirmDiscard ? (zh ? "确认放弃" : "Discard edits?")
			: (zh ? "采用磁盘版本" : "Use disk");
		const float actionWidth = std::ceil((std::max(ctx.MeasureTextWidth(retryText, theme.FontSizeBody),
			ctx.MeasureTextWidth(diskText, theme.FontSizeBody)) + theme.Pad * 2.f) * .25f) * 4.f;
		const float retryWidth = failed ? std::min(actionWidth, std::max(0.f, (page.W - theme.PadSmall) / 3.f)) : 0.f;
		statusNode.Value = failed ? m_SaveFailure : m_Status;
		statusNode.Rect = { page.X, y, std::max(0.f, page.W - 2.f * (retryWidth + theme.PadSmall)), 16.f };
		statusNode.Interactive = false;
		Wui::WuiAccessibility::Get().Register(statusNode);
		Wui::LiteralLabel(ctx, statusNode.Rect, statusNode.Value, failed || m_StatusIsError ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);
		Wui::Tooltip(ctx, statusNode.Rect, statusNode.Value);
		if (!failed) return;
		if (Wui::ButtonEx(ctx, Wui::HashId("settings.retry"),
			{ page.X + page.W - 2.f * retryWidth - theme.PadSmall, y - 4.f, retryWidth, 20.f },
			retryText, theme, true, true, m_SaveFailure))
		{
			confirmDiscard = false;
			FlushBeforeClose();
			return;
		}
		const auto diskTip = zh ? "重新读取项目清单，放弃未保存的项目和导入设置。需要再次确认。"
			: "Reload project.we.yaml and discard unsaved project and import settings. Requires confirmation.";
		if (!Wui::ButtonEx(ctx, Wui::HashId(confirmDiscard ? "settings.discard_confirm" : "settings.use_disk"),
			{ page.X + page.W - retryWidth, y - 4.f, retryWidth, 20.f }, diskText, theme, true, false, diskTip))
			return;
		if (!confirmDiscard)
		{
			confirmDiscard = true;
			return;
		}
		confirmDiscard = false;
		Asset::ProjectManifest latest;
		std::string detail;
		if (!host.LoadProjectManifest(&latest, &detail))
		{
			m_SaveFailure = detail.empty() ? "Cannot read project.we.yaml" : detail;
			return;
		}
		m_Manifest = m_EditorBaseline = latest;
		m_DiskBaseline = latest;
		RenderSettings::Apply(latest);
		PhysicsSettings::Apply(latest);
		StreamingSettings::Apply(latest);
		InputSettings::Apply(latest);
		AudioSettings::Apply(latest);
		NavigationSettings::Apply(latest);
		ScriptingSettings::Apply(latest);
		const auto language = Wui::GetLanguage();
		LocalizationSettings::Apply(latest);
		if (Wui::GetLanguage() != language) Wui::SetLanguage(language);
		Asset::ModelImportSettings::SetProjectDefaults(latest.ImportDefaults);
		m_ClothHistory.Clear();
		m_ClothDragStart.reset();
		m_PendingSave = m_ImportDirty = m_StatusIsError = false;
		m_SaveFailure.clear();
		m_Status = Wui::Tr("settings.status.loaded", "project.we.yaml");
	}
}
