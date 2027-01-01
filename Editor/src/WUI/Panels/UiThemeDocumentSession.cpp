#include "WUI/Panels/UiThemeDocumentSession.h"

#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiThemePreset.h"
#include "World/UI/UiThemeResolver.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		void Require(bool valid, const std::string& message)
		{
			if (!valid) throw std::runtime_error(message);
		}

		std::string Lower(std::string text)
		{
			for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return text;
		}

		bool Engine(const std::string& logical) { return Lower(logical).rfind("engine/", 0) == 0; }

		// The package copier computes a lexical path relative to the project.
		// Use the same physical root as Resource(), including when Windows hands
		// us an 8.3 spelling for the project or its temporary parent directory.
		fs::path ProjectRoot()
		{
			const auto& base = Paths::AssetRoot();
			return !base.empty() && fs::is_directory(base) ? fs::canonical(base) : fs::path {};
		}

		fs::path Resource(const std::string& logical, bool projectOnly = false)
		{
			const bool engine = Engine(logical);
			const auto part = engine ? logical.substr(7) : logical;
			const auto relative = fs::u8path(part);
			const auto base = engine ? Paths::EngineContentRoot() : ProjectRoot();
			const auto issue = Wui::Tr("panel.theme.bad_path", "Invalid or redirected asset path") + "  " + logical;
			Require(!(engine && projectOnly) && !base.empty() && !part.empty() && !relative.has_root_path() &&
				relative.has_filename() && relative != "." && *relative.begin() != ".." &&
				relative.lexically_normal().generic_u8string() == part && part.find(':') == std::string::npos, issue);
			for (const auto& segment : relative)
			{
				const auto text = segment.u8string();
				Require(!text.empty() && text.back() != '.' && text.back() != ' ', issue);
			}
			const auto file = (engine ? fs::canonical(base) : base) / relative;
			Require(fs::weakly_canonical(file) == file && !fs::is_symlink(fs::symlink_status(file)), issue);
			return file;
		}

		bool Locked(const std::string& logical, const fs::path& file)
		{
			return Engine(logical) || Lower(logical).rfind("ui/theme-packs/", 0) == 0 ||
				fs::exists(file.parent_path() / "theme.lock.yaml");
		}

		std::string Read(const fs::path& file)
		{
			std::ifstream stream(file, std::ios::binary);
			std::string bytes((std::istreambuf_iterator<char>(stream)), {});
			Require(!stream.bad() && !bytes.empty(), Wui::Tr("panel.theme.read_error", "Cannot read asset") + "  " + file.u8string());
			return bytes;
		}

		Wui::WuiTheme Resolve(const std::string& source, const std::string& logical)
		{
			std::string diagnostic;
			UI::UiDocument probe;
			probe.Theme = logical;
			auto palette = UI::ResolveGameThemeDraft(probe, source, diagnostic);
			Require(diagnostic.empty(), diagnostic);
			return palette;
		}

		std::optional<std::string> ThemeField(const YAML::Node& root, const std::string& scope, const std::string& key)
		{
			const auto fields = scope.empty() ? root : scope == "Palette" ? root["Palette"] : root["Controls"][scope];
			if (!fields || !fields.IsMap() || !fields[key] || !fields[key].IsScalar()) return std::nullopt;
			return fields[key].Scalar();
		}

		std::string EncodeDraft(YAML::Node data, const YAML::Node& preset)
		{
			if (!data["EditorPreset"]) data["EditorPreset"] = YAML::Clone(preset);
			return YAML::Dump(data) + "\n";
		}

		// A map's order, empty-map style and editor metadata can change during a
		// YAML round trip without changing an authored field. Compare only the
		// editable depth; preserve unrelated extension data verbatim on a no-op.
		bool SameFields(const YAML::Node& a, const YAML::Node& b, unsigned depth = 0)
		{
			if (a.IsScalar() && b.IsScalar()) return a.Scalar() == b.Scalar();
			if (depth >= 3 || !a.IsMap() || !b.IsMap()) return YAML::Dump(a) == YAML::Dump(b);
			auto size = [depth](const YAML::Node& map) {
				return map.size() - (depth == 0 && map["EditorPreset"] ? 1u : 0u);
			};
			if (size(a) != size(b)) return false;
			for (const auto& field : a)
			{
				const auto& key = field.first.Scalar();
				if (depth == 0 && key == "EditorPreset") continue;
				if (!b[key] || !SameFields(field.second, b[key], depth + 1)) return false;
			}
			return true;
		}

		// The renderer caches atlases. Validate against the files again at publication,
		// including a sprite removed by an external artwork edit during this session.
		using CheckedArt = std::map<std::string, std::set<std::string>>;
		void CheckArt(const std::string& path, const std::string& sprite, CheckedArt& checked)
		{
			if (path.empty() || UI::IsUiTokenRef(path)) return;
			const auto issue = Wui::Tr("panel.theme.bad_art", "Invalid artwork or sprite") + "  " +
				path + (sprite.empty() ? "" : "#" + sprite);
			const auto found = checked.find(path);
			if (found != checked.end())
			{
				Require(sprite.empty() || UI::IsUiTokenRef(sprite) || found->second.count(sprite), issue);
				return;
			}
			const auto file = Resource(path);
			Require(fs::is_regular_file(file), issue);
			const auto ext = Lower(file.extension().u8string());
			if (ext != ".watlas")
			{
				Require(sprite.empty() && (ext == ".wtex" || ext == ".jpg" || ext == ".jpeg" ||
					ext == ".png" || ext == ".tga" || ext == ".bmp"), issue);
				checked.try_emplace(path);
				return;
			}
			const auto atlas = YAML::Load(Read(file));
			const auto texture = atlas["TexturePath"].as<std::string>();
			Require(!texture.empty() && Lower(fs::u8path(texture).extension().u8string()) != ".watlas", issue);
			CheckArt(texture, {}, checked);
			const double width = atlas["Width"].as<double>(), height = atlas["Height"].as<double>();
			auto& entries = checked[path];
			Require(std::isfinite(width) && std::isfinite(height) && width > 0 && height > 0 &&
				atlas["Sprites"].IsSequence(), issue);
			for (const auto& sub : atlas["Sprites"])
			{
				const auto name = sub["Name"].as<std::string>();
				const auto box = sub["Rect"].as<std::vector<double>>();
				Require(!name.empty() && entries.insert(name).second && box.size() == 4 &&
					box[0] >= 0 && box[1] >= 0 && box[2] > 0 && box[3] > 0 &&
					box[0] + box[2] <= width && box[1] + box[3] <= height, issue);
			}
			Require(sprite.empty() || UI::IsUiTokenRef(sprite) || entries.count(sprite) != 0, issue);
		}

		void CheckThemeArt(const YAML::Node& data)
		{
			CheckedArt checked;
			for (const auto& control : data["Controls"])
			{
				const auto sprite = control.second["sprite"].as<std::string>("");
				for (const auto* key : { "skin", "atlas", "texture" })
					CheckArt(control.second[key].as<std::string>(""), sprite, checked);
			}
		}

		struct StagedTheme
		{
			fs::path File;
			explicit StagedTheme(const fs::path& file, const std::string& source) : File(file)
			{
				std::ofstream out(file, std::ios::binary | std::ios::trunc);
				out.write(source.data(), static_cast<std::streamsize>(source.size()));
				out.close();
				if (!out)
				{
					std::error_code ignored;
					fs::remove(file, ignored);
					throw std::runtime_error(Wui::Tr("panel.theme.write_error", "Cannot write theme") + "  " + file.u8string());
				}
			}
			~StagedTheme()
			{
				std::error_code ignored;
				if (!File.empty()) fs::remove(File, ignored);
			}
		};

		// Retain the bytes displaced by the atomic exchange until both sides have
		// been checked. A check followed by a blind rename can lose another writer.
		void Replace(const fs::path& file, StagedTheme& stage, const std::string& previous,
			const std::string& source, const std::string& logical)
		{
			auto displaced = stage.File;
			displaced += ".recovery";
			const auto recovery = Wui::Tr("panel.theme.recovery", "Check the theme and the retained original") + "  ";
#ifdef _WIN32
			if (!ReplaceFileW(file.c_str(), stage.File.c_str(), displaced.c_str(), 0, nullptr, nullptr))
			{
				const std::error_code cause(static_cast<int>(GetLastError()), std::system_category());
				if (fs::exists(displaced)) throw std::runtime_error(recovery + displaced.u8string());
				throw std::runtime_error(cause.message());
			}
#elif defined(__linux__) && defined(SYS_renameat2)
			if (::syscall(SYS_renameat2, AT_FDCWD, stage.File.c_str(), AT_FDCWD, file.c_str(), 2) != 0)
				throw std::system_error(errno, std::generic_category());
			displaced = stage.File;
#else
			throw std::runtime_error(Wui::Tr("panel.theme.no_replace", "Safe theme replacement is unavailable on this platform."));
#endif
			stage.File.clear();
			try
			{
				const auto reloaded = Read(file);
				Require(Read(displaced) == previous && reloaded == source, recovery);
				Resolve(reloaded, logical);
			}
			catch (const std::exception&)
			{
				throw std::runtime_error(recovery + displaced.u8string());
			}
			std::error_code ignored;
			fs::remove(displaced, ignored);
		}
	}

	void UiThemeDocumentSession::Adopt(const std::string& source)
	{
		auto data = YAML::Load(source);
		// Undo may cross the first save of an older theme. Keep its original
		// preset even when the undo record predates the embedded snapshot.
		auto bytes = source;
		if (source != m_Disk && !data["EditorPreset"]) bytes = EncodeDraft(data, m_Preset);
		if (bytes != m_Disk && SameFields(data, m_Saved))
		{
			bytes = m_Disk;
			data.reset(YAML::Load(bytes));
		}
		const auto palette = Resolve(bytes, m_Logical);
		m_Data.reset(data);
		m_Resolved = palette;
		m_Text = std::move(bytes);
		++m_Revision;
	}

	bool UiThemeDocumentSession::Open(const std::string& logical, bool packageSource, std::string& error, bool discard)
	{
		error.clear();
		try
		{
			Require(discard || !Dirty(), Wui::Tr("panel.theme.dirty", "Save or discard the theme draft first."));
			const auto file = Resource(logical);
			Require(Lower(file.extension().u8string()) == ".wuitheme",
				Wui::Tr("panel.theme.bad_theme", "Choose a .wuitheme file."));
			const auto bytes = Read(file);
			const auto palette = Resolve(bytes, logical);
			const auto data = YAML::Load(bytes);
			const auto readOnly = packageSource || Locked(logical, file);
			// Legacy documents have no creation record. Opening is read-only:
			// pin their current values in memory until the first explicit save.
			const auto preset = data["EditorPreset"] ? YAML::Clone(data["EditorPreset"])
				: UI::Detail::CaptureThemePreset(data);
			if (data["EditorPreset"]) Resolve(YAML::Dump(preset), logical);
			m_Project = ProjectRoot();
			m_File = file;
			m_Logical = logical;
			m_PackageSource = packageSource;
			m_ReadOnly = readOnly;
			m_Data.reset(data);
			m_Preset.reset(preset);
			m_Saved.reset(data);
			m_Resolved = palette;
			m_Text = m_Disk = bytes;
			m_Undo.clear();
			m_Redo.clear();
			EndGesture();
			++m_Revision;
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::Relocate(const std::string& logical, std::string& error)
	{
		error.clear();
		try
		{
			const auto file = Resource(logical, true);
			Require(Loaded() && !m_PackageSource && ProjectRoot() == m_Project &&
				Lower(file.extension().u8string()) == ".wuitheme" && Read(file) == m_Disk,
				Wui::Tr("panel.theme.conflict", "The theme changed on disk. Copy your draft or reload the file."));
			const auto palette = Resolve(m_Text, logical);
			m_ReadOnly = Locked(logical, file);
			m_File = file;
			m_Logical = logical;
			m_Resolved = palette;
			EndGesture();
			++m_Revision;
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::Reload(std::string& error)
	{
		return Open(m_Logical, m_PackageSource, error);
	}

	std::optional<std::string> UiThemeDocumentSession::PresetValue(const std::string& scope, const std::string& key) const
	{
		return ThemeField(m_Preset, scope, key);
	}

	static bool DifferentFieldValue(const Wui::WuiComponentProperty& property,
		const std::optional<std::string>& value, const std::optional<std::string>& preset)
	{
		// Explicit and inherited values may look identical today but respond
		// differently to future palette changes.
		if (!value || !preset || value == preset) return value != preset;
		using Kind = Wui::WuiComponentProperty::Kind;
		if (property.Type == Kind::Color)
		{
			Wui::WuiColor a, b;
			if (Wui::ParseComponentColor(*value, a) && Wui::ParseComponentColor(*preset, b))
				return Wui::FormatComponentColor(a) != Wui::FormatComponentColor(b);
		}
		if (property.Type == Kind::Int || property.Type == Kind::Float)
		{
			float a, b;
			if (YAML::convert<float>::decode(YAML::Node(*value), a) &&
				YAML::convert<float>::decode(YAML::Node(*preset), b)) return a != b;
		}
		if (property.Type == Kind::Bool)
		{
			bool a, b;
			if (YAML::convert<bool>::decode(YAML::Node(*value), a) &&
				YAML::convert<bool>::decode(YAML::Node(*preset), b)) return a != b;
		}
		return true;
	}

	bool UiThemeDocumentSession::DiffersFromPreset(const std::string& scope,
		const Wui::WuiComponentProperty& property) const
	{
		return Loaded() && !UI::Detail::IsThemeArtField(property.Name) &&
			DifferentFieldValue(property, ThemeField(m_Data, scope, property.Name), PresetValue(scope, property.Name));
	}

	bool UiThemeDocumentSession::EditField(const std::string& scope, const Wui::WuiComponentProperty& property,
		const std::string& value, Wui::WuiId gesture, std::string& error)
	{
		// The picker omits opaque alpha and number fields shorten decimals.
		// Preserve the disk spelling if the user returns to the same value.
		const auto saved = ThemeField(m_Saved, scope, property.Name);
		const auto& text = saved && !DifferentFieldValue(property, value, saved) ? *saved : value;
		return Edit(scope, { { property.Name, text } }, gesture, error);
	}

	bool UiThemeDocumentSession::RestorePreset(const std::string& scope,
		const Wui::WuiComponentProperty& property, std::string& error)
	{
		error.clear();
		if (!DiffersFromPreset(scope, property)) return false;
		return Edit(scope, { { property.Name, PresetValue(scope, property.Name) } }, 0, error);
	}

	void UiThemeDocumentSession::Discard()
	{
		if (!Dirty()) return;
		Adopt(m_Disk);
		m_Undo.clear();
		m_Redo.clear();
		EndGesture();
	}

	void UiThemeDocumentSession::CancelGesture(Wui::WuiId gesture)
	{
		if (!gesture || m_Gesture != gesture || m_Undo.empty()) return;
		Adopt(m_Undo.back());
		m_Undo.pop_back();
		EndGesture();
	}

	bool UiThemeDocumentSession::Edit(const std::string& scope, const std::vector<Change>& changes,
		Wui::WuiId gesture, std::string& error)
	{
		error.clear();
		try
		{
			Require(Loaded() && !ReadOnly(), Wui::Tr("panel.theme.read_only", "Read-only theme"));
			// yaml-cpp node assignments write through aliases. Clone before changing
			// even one leaf, keeping both disk bytes and previous snapshots immutable.
			auto next = YAML::Clone(m_Data);
			auto fields = scope.empty() ? next : scope == "Palette" ? next["Palette"] : next["Controls"][scope];
			for (const auto& change : changes)
			{
				if (change.second) fields[change.first] = *change.second;
				else if (fields.IsMap()) fields.remove(change.first);
			}
			if (!scope.empty() && scope != "Palette" && !fields.size())
			{
				const auto& saved = m_Saved;
				if (!saved["Controls"][scope] || saved["Controls"][scope].size()) next["Controls"].remove(scope);
			}
			if (SameFields(next, m_Data)) return true;
			const auto source = SameFields(next, m_Saved) ? m_Disk : EncodeDraft(next, m_Preset);
			auto previous = m_Text;
			Adopt(source);
			if (!gesture || gesture != m_Gesture)
			{
				m_Undo.push_back(std::move(previous));
				while (m_Undo.size() > 96) m_Undo.pop_front();
			}
			m_Gesture = gesture;
			m_Redo.clear();
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::Navigate(bool redo, std::string& error)
	{
		error.clear();
		if (!CanNavigate(redo)) return false;
		auto& from = redo ? m_Redo : m_Undo;
		auto& to = redo ? m_Undo : m_Redo;
		try
		{
			auto previous = m_Text;
			Adopt(from.back());
			from.pop_back();
			to.push_back(std::move(previous));
			EndGesture();
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::CheckSource(std::string& error) const
	{
		error.clear();
		try
		{
			Require(Loaded() && ProjectRoot() == m_Project && Resource(m_Logical) == m_File &&
				Read(m_File) == m_Disk, Wui::Tr("panel.theme.conflict",
					"The theme changed on disk. Copy your draft or reload the file."));
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::Save(std::string& error)
	{
		if (!CheckSource(error)) return false;
		if (!Dirty()) return true;
		try
		{
			const auto locked = Wui::Tr("panel.theme.read_only", "Read-only theme");
			Require(!ReadOnly() && !Locked(m_Logical, m_File), locked);
			CheckThemeArt(m_Data);
			const auto file = m_File.parent_path() / (".theme-" + UI::NewUiKey() + ".tmp");
			StagedTheme stage(file, m_Text);
			const auto staged = Read(file);
			Require(staged == m_Text, Wui::Tr("panel.theme.verify_error", "Theme verification failed."));
			Resolve(staged, m_Logical);
			if (!CheckSource(error)) return false;
			Require(!Locked(m_Logical, m_File), locked);
			Replace(m_File, stage, m_Disk, m_Text, m_Logical);
			m_Disk = m_Text;
			m_Saved.reset(m_Data);
			EndGesture();
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::Copy(const std::string& target, std::string& error) const
	{
		error.clear();
		try
		{
			const auto dest = Resource(target, true);
			Require(Loaded() && ProjectRoot() == m_Project && !Locked(target, dest) &&
				Lower(dest.extension().u8string()) == ".wuitheme", Wui::Tr("panel.theme.copy_path", "Choose a new project .wuitheme path."));
			if (!Dirty())
				return CheckSource(error) && UI::CopyUiThemeAsset(m_Logical, m_Project, dest, error);
			// Copy from the unsaved snapshot, even if another editor changed the
			// original. The engine owns dependency relocation and fresh identities.
			CheckThemeArt(m_Data);
			const auto staged = ".theme-copy-" + UI::NewUiKey() + ".wuitheme";
			StagedTheme temporary(Resource(staged, true), m_Text);
			Require(Read(temporary.File) == m_Text, Wui::Tr("panel.theme.verify_error", "Theme verification failed."));
			return UI::CopyUiThemeAsset(staged, m_Project, dest, error);
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	UiDocumentSession::Ptr UiThemeDocumentSession::OpenPage(const std::string& logical, std::string& error)
	{
		error.clear();
		try
		{
			const auto file = Resource(logical, true);
			Require(UiDocumentSession::IsLayout(file), Wui::Tr("panel.theme.page_type", "Choose a project .wui or .ui.luau layout."));
			auto page = UiDocumentSession::Open(file, &error);
			if (!page || !page->Valid())
			{
				if (page) error = page->Diagnostic();
				return {};
			}
			return page;
		}
		catch (const std::exception& ex) { error = ex.what(); return {}; }
	}

	bool UiThemeDocumentSession::CheckPage(const std::string& logical, const UiDocumentSession::Ptr& page,
		uint64_t previewRevision, std::string& error)
	{
		error.clear();
		try
		{
			const auto file = Resource(logical, true);
			Require(page && page == UiDocumentSession::Find(file) && page->Revision() == previewRevision &&
				page->Valid() && !page->Dirty() && !page->HasConflicts() && Read(file) == page->Source(),
				Wui::Tr("panel.theme.page_changed", "The page has edits or changed on disk. Review it in the UI Designer and preview again."));
			return true;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}

	bool UiThemeDocumentSession::ApplyToPage(const std::string& logical, const UiDocumentSession::Ptr& page,
		uint64_t previewRevision, const std::string& theme, std::string& error)
	{
		if (!CheckPage(logical, page, previewRevision, error)) return false;
		try
		{
			const auto file = Resource(theme);
			Require(fs::is_regular_file(file) && Lower(file.extension().u8string()) == ".wuitheme",
				Wui::Tr("panel.theme.bad_theme", "Choose a .wuitheme file."));
			if (Lower(theme).rfind("ui/theme-packs/", 0) == 0 &&
				!UI::VerifyInstalledUiTheme(theme, Paths::AssetRoot(), error)) return false;
			auto candidate = page->Document();
			candidate.Theme = theme;
			UI::UiScreen check;
			if (!check.Build(candidate, &error)) return false;
			Require(check.ThemeDiagnostic().empty(), check.ThemeDiagnostic());
			// Inspect expanded components and local overrides as they will be
			// painted. Never commit inherited properties back into the page.
			CheckedArt checked;
			check.Document().ForEachNode([&](const UI::UiNode& node, const std::string&) {
				if (node.Type != "Image" && node.Type != "Panel" && node.Type != "Button") return;
				const auto value = [&](const char* key) {
					const auto* prop = node.FindProp(key);
					if (!prop) return std::string {};
					auto resolved = UI::ResolveUiToken(check.Document(), key, prop->Value);
					Require(resolved.Ok, resolved.Error);
					return resolved.Value;
				};
				const auto sprite = value("sprite");
				auto path = value(node.Type == "Image" ? "texture" : "skin");
				if (path.empty() && node.Type == "Image") path = value("atlas");
				Require(sprite.empty() || !path.empty(), Wui::Tr("panel.theme.missing_atlas", "Missing atlas for sprite") + "  " + sprite);
				if (!path.empty()) CheckArt(path, sprite, checked);
			});
			if (UiDocumentSession::IsLuau(page->File()))
			{
				std::string rewritten;
				if (!UI::UiLuauDocument::Rewrite(page->Source(), candidate, rewritten, &error)) return false;
			}
			if (!CheckPage(logical, page, previewRevision, error)) return false;
			if (page->Edit(candidate, Wui::Tr("panel.theme.apply_history", "Apply UI theme"), previewRevision, &error)) return true;
			// Edit can retain a failed visual rewrite for inspector repair. A theme
			// command has no partial fields, so restore the exact preceding state.
			if (!page->Valid() && page->Revision() == previewRevision + 1) page->Undo();
			return false;
		}
		catch (const std::exception& ex) { error = ex.what(); return false; }
	}
}
