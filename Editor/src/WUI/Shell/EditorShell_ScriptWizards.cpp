#include "EditorShell_Internal.h"
#include "World/Core/StringPool.h"

namespace World
{

using namespace EditorShellDetail;

namespace EditorShellDetail
{
std::string CppScriptBaseName(const std::string& text){
			std::string name = text;
			while (!name.empty() && (name.front() == ' ' || name.front() == '\t'))
				name.erase(name.begin());
			while (!name.empty() && (name.back() == ' ' || name.back() == '\t'))
				name.pop_back();
			if (name.size() > 2 && name.compare(name.size() - 2, 2, ".h") == 0)
				name.erase(name.size() - 2);
			return name;
		}


bool IsValidCppIdentifier(const std::string& name){
			if (name.empty())
				return false;
			const auto letter = [](unsigned char c)
			{
				return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
			};
			if (!letter(static_cast<unsigned char>(name[0])) && name[0] != '_')
				return false;
			for (const char character : name)
			{
				const unsigned char c = static_cast<unsigned char>(character);
				if (!letter(c) && !(c >= '0' && c <= '9') && c != '_')
					return false;
			}
			return true;
		}


const char* CppScriptKindTerm(int kind){
			switch (kind)
			{
				case kCppScriptKindSystem: return kCppScriptKindSystemTerm;
				case kCppScriptKindEmpty: return kCppScriptKindEmptyTerm;
				default: return kCppScriptKindComponentTerm;
			}
		}


const char* CppScriptKindLabelKey(int kind){
			switch (kind)
			{
				case kCppScriptKindSystem: return "modal.newscript.kind.system";
				case kCppScriptKindEmpty: return "modal.newscript.kind.empty";
				default: return "modal.newscript.kind.component";
			}
		}


std::string CppScriptRelativePath(int kind, const std::string& name){
			switch (kind)
			{
				case kCppScriptKindSystem: return "src/Systems/" + name + ".h";
				case kCppScriptKindEmpty: return "src/" + name + ".h";
				default: return "src/Components/" + name + ".h";
			}
		}


std::string CppScriptRelativeDir(int kind){
			switch (kind)
			{
				case kCppScriptKindSystem: return "src/Systems";
				case kCppScriptKindEmpty: return "src";
				default: return "src/Components";
			}
		}


		// ---- PECS-T9:File ▸ New Lua System… ----

std::string LuaSystemBaseName(const std::string& text){
			std::string name = text;
			while (!name.empty() && (name.front() == ' ' || name.front() == '\t'))
				name.erase(name.begin());
			while (!name.empty() && (name.back() == ' ' || name.back() == '\t'))
				name.pop_back();
			for (const char* suffix : { ".luau", ".lua" })
			{
				const size_t length = std::strlen(suffix);
				if (name.size() > length && name.compare(name.size() - length, length, suffix) == 0)
				{
					name.erase(name.size() - length);
					break;
				}
			}
			return name;
		}


bool IsValidLuaScriptFileName(const std::string& name){
			if (name.empty() || name == "." || name == "..")
				return false;
			for (const char character : name)
			{
				if (character == '\\' || character == '/' || character == ':' || character == '*'
					|| character == '?' || character == '"' || character == '<' || character == '>'
					|| character == '|')
					return false;
			}
			return name.back() != '.' && name.back() != ' ';
		}


std::string NewLuaSystemTemplateSource(){
			std::string source;
			source += "-- New system script template.\n";
			source += "-- Place under <ContentRoot>/scripts/systems/ to be auto-loaded; it runs once at scene start,\n";
			source += "-- then every frame according to the phases you register.\n";
			source += "-- Hint: stubs are generated at assets/scripts/intermediate/WorldEngineAPI.luau.\n\n";
			source += "-- Use the Comp constants instead of raw strings: Comp.Transform == \"TransformComponent\"\n";
			source += "local query = ecs:Query({ Comp.Transform, Comp.Velocity })\n\n";
			source += "-- ; Phase .\n";
			source += "-- : ecs:AddSystem({ name = \"NewSystem\", update = function(dt: number) ... end, phase = Phase.Update })\n";
			source += "ecs:AddSystem(\"NewSystem\", function(dt: number)\n";
			source += "    query:Each(function(entity: Entity, transform: any, velocity: any)\n";
			source += "        transform.Location.x = transform.Location.x + velocity.Linear.x * dt\n";
			source += "        transform.Location.y = transform.Location.y + velocity.Linear.y * dt\n";
			source += "        transform.Location.z = transform.Location.z + velocity.Linear.z * dt\n";
			source += "    end)\n";
			source += "end, Phase.Update)\n\n";
			source += "-- To react once when a component appears/disappears, use observers instead of polling:\n";
			source += "-- ecs:OnAdd(Comp.Tag, function(entity: Entity) print(\"tag added\", entity:GetName()) end)\n";
			return source;
		}


const char* LuaScriptKindTerm(int kind){
			switch (kind)
			{
				case kLuaScriptKindLibrary: return kLuaScriptKindLibraryTerm;
				case kLuaScriptKindEmpty: return kLuaScriptKindEmptyTerm;
				default: return kLuaScriptKindSystemTerm;
			}
		}


const char* LuaScriptKindLabelKey(int kind){
			switch (kind)
			{
				case kLuaScriptKindLibrary: return "modal.newlua.kind.library";
				case kLuaScriptKindEmpty: return "modal.newlua.kind.empty";
				default: return "modal.newlua.kind.system";
			}
		}


std::string LuaScriptRelativePath(int kind, const std::string& name){
			switch (kind)
			{
				case kLuaScriptKindLibrary: return "scripts/lib/" + name + ".luau";
				case kLuaScriptKindEmpty: return "scripts/" + name + ".luau";
				default: return "scripts/systems/" + name + ".luau";
			}
		}


std::string LuaScriptRelativeDir(int kind){
			switch (kind)
			{
				case kLuaScriptKindLibrary: return "scripts/lib";
				case kLuaScriptKindEmpty: return "scripts";
				default: return "scripts/systems";
			}
		}


std::string NewLuaLibraryTemplateSource(){
			std::string source;
			source += "-- Lua library (scripts/lib/): reusable helpers shared by scripts/systems/.\n";
			source += "-- Reusable library code goes here (convention: local M = {} ... return M).\n\n";
			source += "local M = {}\n\n";
			source += "return M\n";
			return source;
		}


std::string NewLuaEmptyTemplateSource(){
			std::string source;
			source += "-- Lua script: <ContentRoot>/scripts/.\n";
			source += "-- Files under scripts/systems/ are auto-loaded and run once at scene start.\n";
			source += "-- Prefer scripts/systems/ for auto-loaded systems registered with ecs.AddSystem.\n";
			return source;
		}


std::string NewCppScriptTemplateSource(const std::string& name){
			std::string source;
			source += "#pragma once\n";
			source += "#include \"World/Scene/Components.h\"\n\n";
			source += "#include <map>\n";
			source += "#include <string>\n";
			source += "#include <vector>\n\n";
			source += "namespace World\n";
			source += "{\n";
			source += "\t// ============================================================================\n";
			source += "\t// " + name + " - ECS component generated by the editor.\n";
			source += "\t//\n";
			source += "\t// 1) Declare fields with WE_FIELD inside WE_SCHEMA_BODY;\n";
			source += "\t//    supported kinds: scalar, enum, nested struct, Array, and Map.\n";
			source += "\t// 2) Place this header under <ProjectRoot>/src/Components/ (or Systems/), then register in\n";
			source += "\t// AttachProjectSystems scene.RegisterSystem<...>;\n";
			source += "\t// DetachProjectSystems scene.UnregisterSystem<...>;\n";
			source += "\t//    The system lives only for a single runtime session (start/stop once per Play).\n";
			source += "\t// ③ After building the project, use File > Reload C++ Modules to load the new component.\n";
			source += "\t//\n";
			source += "\t// <ProjectRoot>/src/GameProject.cpp:\n";
			source += "\t//    AttachProjectSystems -> scene.RegisterSystem<...>();\n";
			source += "\t//    DetachProjectSystems -> scene.UnregisterSystem<...>();\n";
			source += "\t// ============================================================================\n\n";
			source += "\t// Enum sample: declare with WE_ENUM_SCHEMA and WE_ENUM_VALUE.\n";
			source += "\tenum class " + name + "Mode : int32_t\n";
			source += "\t{\n";
			source += "\t\tIdle = 0,\n";
			source += "\t\tActive = 1,\n";
			source += "\t};\n";
			source += "\tWE_ENUM_SCHEMA(Game, " + name + "Mode, Int32)\n";
			source += "\t\tWE_ENUM_VALUE(Idle);\n";
			source += "\t\tWE_ENUM_VALUE(Active);\n";
			source += "\tWE_ENUM_END\n\n";
			source += "\t// Nested struct sample.\n";
			source += "\tstruct " + name + "Data\n";
			source += "\t{\n";
			source += "\t\tfloat Amount = 1.0f;\n";
			source += "\t\tint32_t Count = 0;\n\n";
			source += "\t\tWE_SCHEMA_BODY(Game, " + name + "Data, Struct)\n";
			source += "\t\t\tWE_FIELD(Amount, Float, Range(0.0f, 1000.0f),\n";
			source += "\t\t\t\tDoc(\"Nested struct sample: one editable number.\"));\n";
			source += "\t\t\tWE_FIELD(Count, Int32,\n";
			source += "\t\t\t\tDoc(\"Nested struct sample: one editable integer.\"));\n";
			source += "\t\tWE_SCHEMA_END\n";
			source += "\t};\n\n";
			source += "\t// Plain data component: no base class and no lifecycle methods (legacy ScriptableEntity was removed).\n";
			source += "\tstruct " + name + "\n";
			source += "\t{\n";
			source += "\t\t// Scalar fields support Default/Range/Unit/Step/Doc.\n";
			source += "\t\tfloat Speed = 1.0f;\n";
			source += "\t\t" + name + "Mode Mode = " + name + "Mode::Idle;\n";
			source += "\t\t// Nested struct field using Of(...).\n";
			source += "\t\t" + name + "Data Data {};\n";
			source += "\t\t// Container fields: std::vector<> / std::map<std::string, T>.\n";
			source += "\t\tstd::vector<float> Values {};\n";
			source += "\t\tstd::map<std::string, float> Weights {};\n\n";
			source += "\t\tWE_SCHEMA_BODY(Game, " + name + ", Component)\n";
			source += "\t\t\tWE_SCHEMA_META(Category(\"Project\"),\n";
			source += "\t\t\t\tDoc(\"C++ component template generated from the editor: scalar with edit metadata, enum, nested struct and Array/Map container samples.\"))\n";
			source += "\t\t\tWE_FIELD(Speed, Float, Default(1.0f), Range(0.0f, 100.0f), Unit(\"m/s\"), Step(0.1f),\n";
			source += "\t\t\t\tDoc(\"Scalar sample: Step(0.1) is the drag increment; Unit('m/s') is drawn after the value.\"));\n";
			source += "\t\t\tWE_FIELD(Mode, Enum, Of(" + name + "Mode),\n";
			source += "\t\t\t\tDoc(\"Enum sample: the dropdown stores the integer value in the scene.\"));\n";
			source += "\t\t\tWE_FIELD(Data, Object, Of(" + name + "Data),\n";
			source += "\t\t\t\tDoc(\"Nested struct sample: expandable child rows declared once by " + name + "Data.\"));\n";
			source += "\t\t\tWE_FIELD(Values, Array, Of(Float),\n";
			source += "\t\t\t\tDoc(\"Array<Float> sample: one row per element; '+' appends and '-' removes.\"));\n";
			source += "\t\t\tWE_FIELD(Weights, Map, Of(Float),\n";
			source += "\t\t\t\tDoc(\"Map<Float> sample: string key -> number; '+' asks for the key name first.\"));\n";
			source += "\t\tWE_SCHEMA_END\n";
			source += "\t};\n";
			source += "}\n";
			return source;
		}


		//

std::string LowerFileExtension(const std::filesystem::path& path){
			std::string extension = path.extension().string();
			for (char& character : extension)
				character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
			return extension;
		}


std::string DeclaredTypeInLine(const std::string& line){
			size_t start = 0;
			while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
				++start;
			for (const char* keyword : { "class ", "struct " })
			{
				const size_t length = std::strlen(keyword);
				if (line.compare(start, length, keyword) != 0)
					continue;
				size_t at = start + length;
				while (at < line.size() && (line[at] == ' ' || line[at] == '\t'))
					++at;
				const size_t begin = at;
				while (at < line.size())
				{
					const unsigned char character = static_cast<unsigned char>(line[at]);
					if (!((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z')
						|| (character >= '0' && character <= '9') || character == '_'))
						break;
					++at;
				}
				if (at > begin)
					return line.substr(begin, at - begin);
			}
			return {};
		}


std::vector<std::string> CollectProjectDeclaredTypes(const std::filesystem::path& sourceRoot){
			std::vector<std::string> names;
			std::error_code walkError;
			const std::filesystem::directory_options options =
				std::filesystem::directory_options::skip_permission_denied;
			for (std::filesystem::recursive_directory_iterator iterator(sourceRoot, options, walkError), end;
				iterator != end; iterator.increment(walkError))
			{
				if (walkError)
				{
					walkError.clear();
					continue;
				}
				const std::filesystem::directory_entry& entry = *iterator;
				std::error_code entryError;
				if (entry.is_directory(entryError) && !entryError)
				{
					const std::string directory = entry.path().filename().string();
					if (directory == "Generated" || (!directory.empty() && directory.front() == '.'))
						iterator.disable_recursion_pending();
					continue;
				}
				if (!entry.is_regular_file(entryError) || entryError)
					continue;
				const std::string extension = LowerFileExtension(entry.path());
				if (extension != ".h" && extension != ".hpp" && extension != ".cpp")
					continue;
				std::ifstream in(entry.path(), std::ios::binary);
				if (!in.is_open())
					continue;
				std::string line;
				while (std::getline(in, line))
				{
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					std::string declared = DeclaredTypeInLine(line);
					if (!declared.empty())
						names.push_back(std::move(declared));
				}
			}
			return names;
		}


bool TextRegistersSystem(const std::string& text, const std::string& name){
			size_t pos = 0;
			while (pos < text.size())
			{
				const size_t nextPos = text.find('\n', pos);
				std::string_view line = (nextPos == std::string::npos)
					? std::string_view(text).substr(pos)
					: std::string_view(text).substr(pos, nextPos - pos);
				pos = (nextPos == std::string::npos) ? text.size() : nextPos + 1;

				while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
					line.remove_prefix(1);

				if (line.rfind("//", 0) == 0 || line.rfind("/*", 0) == 0 || line.rfind("*", 0) == 0)
					continue;

				if (line.find("UnregisterSystem<" + name + ">") != std::string_view::npos
					|| line.find("UnregisterFrameSystem(\"" + name + "\")") != std::string_view::npos
					|| line.find("RegisterSystem<" + name + ">(") != std::string_view::npos)
					return true;
			}
			return false;
		}


std::string NewCppEmptyTemplateSource(const std::string& name){
			std::string source;
			source += "#pragma once\n";
			source += "\n";
			source += "// " + name + " - blank file generated by File > New C++ ... (Empty).\n";
			source += "// Place component headers under src/Components/ and systems under src/Systems/.\n";
			source += "// Register systems in src/GameProject.cpp:\n";
			source += "// Attach -> RegisterSystem, Detach -> UnregisterFrameSystem.\n";
			return source;
		}

}

std::filesystem::path EditorShell::NewCppScriptTargetPath() const{
		switch (m_NewCppScriptKind)
		{
			case kCppScriptKindSystem:
				return CurrentProjectRoot() / "src" / "Systems"
					/ (CppScriptBaseName(m_NewCppScriptName) + ".h");
			case kCppScriptKindEmpty:
				return CurrentProjectRoot() / "src" / (CppScriptBaseName(m_NewCppScriptName) + ".h");
			default:
				return CurrentProjectRoot() / "src" / "Components"
					/ (CppScriptBaseName(m_NewCppScriptName) + ".h");
		}
	}


bool EditorShell::NewCppScriptIsSystem() const{
		return m_NewCppScriptKind == kCppScriptKindSystem;
	}


void EditorShell::RefreshCppNameProbe() const{
		const std::filesystem::path root = CurrentProjectRoot();
		const double now = ShellNowSeconds();
		if (m_CppProbeRoot == root.string() && now < m_CppProbeNextScan)
			return;
		m_CppProbeRoot = root.string();
		m_CppProbeNextScan = now + 0.5;
		m_CppProbeTypes.clear();
		m_CppProbeGameProject.clear();
		if (root.empty())
			return;
		m_CppProbeTypes = CollectProjectDeclaredTypes(root / "src");
		const std::filesystem::path gameProject = root / "src" / "GameProject.cpp";
		std::error_code fileError;
		if (!std::filesystem::is_regular_file(gameProject, fileError))
			return;
		std::ifstream in(gameProject, std::ios::binary);
		std::string line;
		while (std::getline(in, line))
		{
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			m_CppProbeGameProject += line;
			m_CppProbeGameProject.push_back('\n');
		}
	}


std::string EditorShell::NewCppScriptNameError() const{
		if (CurrentProjectRoot().empty())
			return Wui::Tr("modal.newscript.no_project",
				"No project is open — open or create a project in the launcher first.");
		const std::string name = CppScriptBaseName(m_NewCppScriptName);
		if (name.empty())
			return Wui::Tr("modal.newscript.name.empty", "Name cannot be empty");
		if (!IsValidCppIdentifier(name))
			return Wui::Tr("modal.newscript.name.invalid",
				"Name must be a valid C++ identifier: start with a letter or '_' and use only "
				"letters, digits and '_'");
		std::error_code existsError;
		if (std::filesystem::exists(NewCppScriptTargetPath(), existsError))
		{
			const std::string relative = CppScriptRelativePath(m_NewCppScriptKind, name);
			return Wui::TrFormat("modal.newscript.name.exists",
				"A file with this name already exists: {path}", { { "path", relative } });
		}
		RefreshCppNameProbe();
		if (NewCppScriptIsSystem() && TextRegistersSystem(m_CppProbeGameProject, name))
			return Wui::TrFormat("modal.newscript.name.system_exists",
				"A system named {name} is already registered in GameProject.cpp — pick another name.",
				{ { "name", name } });
		for (const std::string& declared : m_CppProbeTypes)
		{
			if (declared == name)
				return Wui::TrFormat("modal.newscript.name.type_exists",
					"A type named {name} already exists under <project>/src — pick another name.",
					{ { "name", name } });
		}
		return {};
	}


void EditorShell::OpenNewCppScriptModal(Wui::WuiContext& ctx){
		if (CurrentProjectRoot().empty())
		{
			const std::string notice = Wui::Tr("notice.newscript.no_project",
				"No project is open — open or create a project in the launcher first, "
				"then create C++ components.");
			PushNotice(notice);
			ctx.RecordOp("script", "new-cpp-no-project", m_NewCppScriptName, "");
			WLD_CORE_WARN("[new-cpp-script] rejected: no current project");
			return;
		}
		m_NewCppScriptOpen = true;
		m_NewCppScriptOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		m_NewCppScriptKind = kCppScriptKindComponent;
		m_NewCppScriptName = "MyComponent";
		m_NewCppScriptFailure.clear();
		m_NewCppScriptFailureFor.clear();
		ctx.SetModal(Wui::HashId("modal.newscript"));
		ctx.SetFocus(Wui::HashId("script.new.name"));
		ctx.RecordOp("script", "new-cpp-ask", m_NewCppScriptName, CppScriptRelativeDir(m_NewCppScriptKind));
	}


bool EditorShell::CreateNewCppScript(Wui::WuiContext& ctx){
		const bool isSystem = NewCppScriptIsSystem();
		const bool isEmpty = m_NewCppScriptKind == kCppScriptKindEmpty;
		const std::string name = CppScriptBaseName(m_NewCppScriptName);
		const std::string nameError = NewCppScriptNameError();
		if (!nameError.empty())
		{
			m_NewCppScriptFailure = nameError;
			m_NewCppScriptFailureFor = NewCppScriptTargetPath().string();
			return false;
		}

		const std::filesystem::path target = NewCppScriptTargetPath();
		const std::filesystem::path parent = target.parent_path();
		std::error_code folderError;
		if (!std::filesystem::is_directory(parent, folderError))
			std::filesystem::create_directories(parent, folderError);

		std::string error;
		bool wrote = false;
		if (folderError)
		{
			error = Wui::Tr("modal.newscript.folder_failed", "Could not create the folder: ")
				+ parent.string();
		}
		else
		{
			const std::filesystem::path temporary = parent / (target.filename().string() + ".tmp-write");
			std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				error = Wui::Tr("modal.newscript.write_failed", "Could not write the file: ")
					+ temporary.string();
			}
			else
			{
				out << (isSystem ? Editor::GameProjectSystemHeaderSource(name)
					: (isEmpty ? NewCppEmptyTemplateSource(name) : NewCppScriptTemplateSource(name)));
				out.close();
				std::error_code renameError;
				std::filesystem::rename(temporary, target, renameError);
				if (renameError)
				{
					std::error_code cleanupError;
					std::filesystem::remove(temporary, cleanupError);
					error = Wui::Tr("modal.newscript.write_failed", "Could not write the file: ")
						+ target.string() + " (" + renameError.message() + ")";
				}
				else
				{
					wrote = true;
				}
			}
		}
		if (!wrote)
		{
			m_NewCppScriptFailure = error;
			m_NewCppScriptFailureFor = target.string();
			WLD_CORE_WARN("[new-cpp-script] write failed: {0}", error);
			return false;
		}

		//
		const std::filesystem::path manifest =
			target.parent_path().parent_path() / "Generated" / "Game.manifest";
		std::error_code manifestFileError;
		if (isSystem)
		{
			WLD_CORE_INFO("[new-cpp-script] system '{0}' declares no schema types; type ledger untouched",
				name);
		}
		else if (isEmpty)
		{
			WLD_CORE_INFO("[new-cpp-script] empty header '{0}' declares no schema types; type ledger untouched",
				name);
		}
		else if (!std::filesystem::is_regular_file(manifest, manifestFileError))
		{
			WLD_CORE_WARN("[new-cpp-script] type ledger not found ({0}); "
				"skipping registration of {1}, {1}Data, {1}Mode", manifest.string(), name);
		}
		else
		{
			std::string manifestText;
			{
				std::ifstream in(manifest, std::ios::binary);
				std::string line;
				while (std::getline(in, line))
				{
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					manifestText += line;
					manifestText.push_back('\n');
				}
			}
			const std::vector<std::string> entries = {
				"struct World::" + name,
				"struct World::" + name + "Data",
				"enum World::" + name + "Mode",
			};
			bool manifestChanged = false;
			for (const std::string& entry : entries)
			{
				if (manifestText.find(entry + "\n") != std::string::npos)
					continue;
				manifestText += entry;
				manifestText.push_back('\n');
				manifestChanged = true;
			}
			if (manifestChanged)
			{
				const std::filesystem::path temporary = manifest.string() + ".tmp-write";
				std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
				if (!out.is_open())
				{
					WLD_CORE_WARN("[new-cpp-script] could not update manifest '{0}'", manifest.string());
				}
				else
				{
					out << manifestText;
					out.close();
					std::error_code renameError;
					std::filesystem::rename(temporary, manifest, renameError);
					if (renameError)
					{
						std::error_code cleanupError;
						std::filesystem::remove(temporary, cleanupError);
						WLD_CORE_WARN("[new-cpp-script] could not update manifest '{0}': {1}",
							manifest.string(), renameError.message());
					}
				}
			}
		}

		const std::string relative = CppScriptRelativePath(m_NewCppScriptKind, name);
		ctx.RecordOp("script", "new-cpp", name, relative);
		WLD_CORE_INFO("[new-cpp-script] created '{0}'", target.string());
		OpenScriptEditor(target.generic_string());
		if (isEmpty)
		{
			PushNotice(Wui::TrFormat("notice.newscript.created.empty",
				"Created {path} — a blank header: it is not part of schema discovery and it is not "
				"registered in GameProject.cpp. Move it under src/Components/ (component) or "
				"src/Systems/ plus a GameProject.cpp registration (system) to make it live.",
				{ { "path", relative } }));
			return true;
		}
		if (!isSystem)
		{
			PushNotice(Wui::TrFormat("notice.newscript.created",
				"Created {path} — build this project with Visual Studio (output under {project}/build), "
				"then use File ▶ Build & Reload C++ Module.",
				{ { "path", relative }, { "project", CurrentProjectRoot().generic_string() } }));
			return true;
		}

		const Editor::GameProjectSystemRegistration registration =
			Editor::RegisterProjectSystem(CurrentProjectRoot(), name);
		if (!registration.Ok)
		{
			PushNotice(Wui::TrFormat("notice.newscript.register_failed",
				"Created {path}, but it could not be registered in GameProject.cpp: {error} — add one "
				"line inside AttachProjectSystems and one inside DetachProjectSystems manually.",
				{ { "path", relative }, { "error", registration.Error } }));
			WLD_CORE_WARN("[new-cpp-script] register failed: {0}", registration.Error);
			return true;
		}
		if (registration.AlreadyRegistered)
		{
			PushNotice(Wui::TrFormat("notice.newscript.register_already",
				"Created {path}; this system is already registered in GameProject.cpp.",
				{ { "path", relative } }));
			return true;
		}
		PushNotice(Wui::TrFormat("notice.newscript.registered",
			"Created {path} and registered it in GameProject.cpp (attached when the runtime starts, "
			"detached when it stops).",
			{ { "path", relative } }));
		return true;
	}


void EditorShell::DrawNewCppScriptModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.newscript");
		if (m_NewCppScriptOpen)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!m_NewCppScriptOpen)
			return;

		Wui::WuiRect frame;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("modal.newscript.title", "New C++ …");
		frameDesc.Size = { 560.0f, 286.0f };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, m_Theme))
		{
			m_NewCppScriptOpen = false;
			return;
		}

		const float labelX = frame.X + 16.0f;
		const float fieldX = frame.X + 130.0f;
		const float suffixW = 30.0f;
		const float fieldW = frame.W - 146.0f - suffixW - 16.0f;
		const Wui::WuiId nameId = Wui::HashId("script.new.name");
		const Wui::WuiId okId = Wui::HashId("script.new.ok");
		const Wui::WuiId cancelId = Wui::HashId("script.new.cancel");
		const Wui::WuiId kindId = Wui::HashId("script.new.kind");
		const bool justOpened = ctx.Frame() == m_NewCppScriptOpenedFrame;

		float cursorY = frame.Y + 46.0f;
		const std::string kindLabel = Wui::Tr("modal.newscript.kind", "Kind");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, kindLabel, m_Theme.TextMuted, 13.0f);
		int kindIndex = m_NewCppScriptKind;
		const std::vector<std::string> kindOptions {
			Wui::Tr(CppScriptKindLabelKey(kCppScriptKindComponent), kCppScriptKindComponentTerm),
			Wui::Tr(CppScriptKindLabelKey(kCppScriptKindSystem), kCppScriptKindSystemTerm),
			Wui::Tr(CppScriptKindLabelKey(kCppScriptKindEmpty), kCppScriptKindEmptyTerm),
		};
		const Wui::WuiRect kindRect { fieldX, cursorY, fieldW + suffixW, 24.0f };
		if (Wui::Combo(ctx, kindId, kindRect, kindLabel, kindOptions, kindIndex, m_Theme))
			m_NewCppScriptKind = kindIndex;
		{
			Wui::WuiAccessNode node;
			node.Id = kindId;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "combo";
			node.Label = kindLabel;
			node.Value = CppScriptKindTerm(m_NewCppScriptKind);
			node.Rect = kindRect;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = ctx.Focus() == kindId;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 34.0f;
		const bool isSystem = NewCppScriptIsSystem();
		const bool isEmpty = m_NewCppScriptKind == kCppScriptKindEmpty;

		const std::string nameLabel = Wui::Tr("modal.newscript.name", "Name");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, nameLabel, m_Theme.TextMuted, 13.0f);
		const Wui::WuiRect nameRect { fieldX, cursorY, fieldW, 24.0f };
		if (!m_NewCppScriptFailure.empty() && m_NewCppScriptFailureFor != NewCppScriptTargetPath().string())
		{
			m_NewCppScriptFailure.clear();
			m_NewCppScriptFailureFor.clear();
		}
		const std::string nameError = NewCppScriptNameError();
		const std::string inlineError = nameError.empty() ? m_NewCppScriptFailure : nameError;
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = nameLabel;
		nameA11y.Placeholder = isSystem
			? Wui::Tr("modal.newscript.name.placeholder.system", "System name (valid C++ identifier)")
			: (isEmpty
				? Wui::Tr("modal.newscript.name.placeholder.empty", "File name (valid C++ identifier)")
				: Wui::Tr("modal.newscript.name.placeholder", "Component name (valid C++ identifier)"));
		const bool nameFocused = ctx.Focus() == nameId;
		const bool submitted = Wui::TextFieldEx(ctx, nameId, nameRect, m_NewCppScriptName, m_Theme,
			inlineError, &nameA11y);
		Wui::Label(ctx, { nameRect.X + nameRect.W + 8.0f, cursorY + 6.0f }, ".h", m_Theme.TextMuted, 13.0f);
		cursorY += 46.0f;

		const std::string relative =
			CppScriptRelativePath(m_NewCppScriptKind, CppScriptBaseName(m_NewCppScriptName));
		const std::string targetLabel = Wui::Tr("modal.newscript.target", "Will create");
		Wui::Label(ctx, { labelX, cursorY + 3.0f }, targetLabel, m_Theme.TextMuted, 12.0f);
		Wui::Label(ctx, { fieldX, cursorY + 1.0f }, relative, m_Theme.Text, 13.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("script.new.target");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "text";
			node.Label = targetLabel;
			node.Value = relative;
			node.Tooltip = NewCppScriptTargetPath().generic_string();
			node.Rect = { fieldX, cursorY - 3.0f, fieldW + suffixW, 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 24.0f;

		Wui::Label(ctx, { labelX, cursorY + 2.0f },
			isSystem
				? Wui::Tr("modal.newscript.hint.system",
					"The system is registered in <project>/src/GameProject.cpp automatically (attached when "
					"the runtime starts, detached when it stops). Build this project with Visual Studio "
					"(output under <project>/build), then File ▶ Build & Reload C++ Module.")
				: (isEmpty
					? Wui::Tr("modal.newscript.hint.empty",
						"A blank header under <project>/src/ — it is not part of schema discovery and is "
						"not registered, so building alone will not put it in the property panel.")
					: Wui::Tr("modal.newscript.hint",
						"Build this project with Visual Studio (output under <project>/build), "
						"then File ▶ Build & Reload C++ Module.")),
			m_Theme.TextMuted, 12.0f);

		const bool canCreate = nameError.empty();
		const Wui::ModalResult footerResult = Wui::ModalFooter(ctx, frame,
			Wui::Tr("modal.newscript.ok", "Create"),
			Wui::Tr("modal.newscript.cancel", "Cancel"),
			okId, cancelId, canCreate, m_Theme);

		bool closeRequested = false;
		bool created = false;
		if ((footerResult == Wui::ModalResult::Confirm || (submitted && nameFocused && !justOpened))
			&& canCreate)
		{
			created = CreateNewCppScript(ctx);
			closeRequested = created;
		}
		else if (footerResult == Wui::ModalResult::Cancel || escapePressed)
		{
			ctx.RecordOp("script", "new-cpp-cancel", CppScriptBaseName(m_NewCppScriptName), relative);
			closeRequested = true;
		}

		if (closeRequested)
		{
			m_NewCppScriptOpen = false;
			m_NewCppScriptFailure.clear();
			m_NewCppScriptFailureFor.clear();
			ctx.ClearModal();
		}
		Wui::EndModalFrame(ctx);
		(void)created;
	}


std::filesystem::path EditorShell::NewLuaSystemTargetPath() const{
		return World::Paths::AssetRoot()
			/ std::filesystem::path(LuaScriptRelativePath(m_NewLuaSystemKind,
				LuaSystemBaseName(m_NewLuaSystemName)));
	}


std::string EditorShell::NewLuaSystemNameError() const{
		if (CurrentProjectRoot().empty())
			return Wui::Tr("modal.newlua.no_project",
				"No project is open — open or create a project in the launcher first.");
		if (World::Paths::AssetRoot().empty())
			return Wui::Tr("modal.newlua.no_content_root",
				"The project has no content root — expected <project>/assets.");
		const std::string name = LuaSystemBaseName(m_NewLuaSystemName);
		if (name.empty())
			return Wui::Tr("modal.newlua.name.empty", "Name cannot be empty");
		if (!IsValidLuaScriptFileName(name))
			return Wui::Tr("modal.newlua.name.invalid",
				"Name cannot contain \\ / : * ? \" < > | and cannot end with a dot or a space");
		std::error_code existsError;
		if (std::filesystem::exists(NewLuaSystemTargetPath(), existsError))
		{
			const std::string relative = LuaScriptRelativePath(m_NewLuaSystemKind, name);
			return Wui::TrFormat("modal.newlua.name.exists",
				"A file with this name already exists: {path}", { { "path", relative } });
		}
		return {};
	}


void EditorShell::OpenNewLuaSystemModal(Wui::WuiContext& ctx){
		if (CurrentProjectRoot().empty() || World::Paths::AssetRoot().empty())
		{
			PushNotice(Wui::Tr("notice.newlua.no_project",
				"No project is open — open or create a project in the launcher first, "
				"then create Lua systems."));
			ctx.RecordOp("script", "new-lua-no-project", m_NewLuaSystemName, "");
			WLD_CORE_WARN("[new-lua-system] rejected: no current project");
			return;
		}
		m_NewLuaSystemOpen = true;
		m_NewLuaSystemOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		m_NewLuaSystemKind = kLuaScriptKindSystem;
		m_NewLuaSystemName = "MySystem";
		m_NewLuaSystemFailure.clear();
		m_NewLuaSystemFailureFor.clear();
		ctx.SetModal(Wui::HashId("modal.newlua"));
		ctx.SetFocus(Wui::HashId("lua.new.name"));
		ctx.RecordOp("script", "new-lua-ask", m_NewLuaSystemName, LuaScriptRelativeDir(m_NewLuaSystemKind));
	}


bool EditorShell::CreateNewLuaSystem(Wui::WuiContext& ctx){
		const int kind = m_NewLuaSystemKind;
		const std::string name = LuaSystemBaseName(m_NewLuaSystemName);
		const std::string nameError = NewLuaSystemNameError();
		if (!nameError.empty())
		{
			m_NewLuaSystemFailure = nameError;
			m_NewLuaSystemFailureFor = NewLuaSystemTargetPath().string();
			return false;
		}

		const std::filesystem::path target = NewLuaSystemTargetPath();
		const std::filesystem::path parent = target.parent_path();
		std::error_code folderError;
		if (!std::filesystem::is_directory(parent, folderError))
			std::filesystem::create_directories(parent, folderError);

		std::string error;
		bool wrote = false;
		if (folderError)
		{
			error = Wui::Tr("modal.newlua.folder_failed", "Could not create the folder: ")
				+ parent.string();
		}
		else
		{
			const std::filesystem::path templatePath =
				World::Paths::AssetRoot() / "scripts" / "templates" / "WorldScript.lua";
			std::error_code templateError;
			if (kind == kLuaScriptKindSystem
				&& std::filesystem::is_regular_file(templatePath, templateError))
			{
				std::error_code copyError;
				std::filesystem::copy_file(templatePath, target,
					std::filesystem::copy_options::none, copyError);
				if (copyError)
				{
					error = Wui::Tr("modal.newlua.write_failed", "Could not write the file: ")
						+ target.string() + " (" + copyError.message() + ")";
				}
				else
				{
					wrote = true;
				}
			}
			else
			{
				const std::filesystem::path temporary = parent / (target.filename().string() + ".tmp-write");
				std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
				if (!out.is_open())
				{
					error = Wui::Tr("modal.newlua.write_failed", "Could not write the file: ")
						+ temporary.string();
				}
				else
				{
					out << (kind == kLuaScriptKindLibrary ? NewLuaLibraryTemplateSource()
						: (kind == kLuaScriptKindEmpty ? NewLuaEmptyTemplateSource()
							: NewLuaSystemTemplateSource()));
					out.close();
					std::error_code renameError;
					std::filesystem::rename(temporary, target, renameError);
					if (renameError)
					{
						std::error_code cleanupError;
						std::filesystem::remove(temporary, cleanupError);
						error = Wui::Tr("modal.newlua.write_failed", "Could not write the file: ")
							+ target.string() + " (" + renameError.message() + ")";
					}
					else
					{
						wrote = true;
					}
				}
			}
		}
		if (!wrote)
		{
			m_NewLuaSystemFailure = error;
			m_NewLuaSystemFailureFor = target.string();
			WLD_CORE_WARN("[new-lua-system] write failed: {0}", error);
			return false;
		}

		const std::string relative = LuaScriptRelativePath(kind, name);
		ctx.RecordOp("script", "new-lua", name, relative);
		WLD_CORE_INFO("[new-lua-system] created '{0}'", target.string());
		const std::string panelId = std::string(kScriptPanelPrefix) + relative;
		const auto foundPanel = m_PanelRegistry.find(panelId);
		if (foundPanel != m_PanelRegistry.end() && foundPanel->second)
		{
			if (auto* scriptPanel = dynamic_cast<ScriptEditorPanel*>(foundPanel->second.get()))
			{
				scriptPanel->LoadFromDisk();
			}
		}
		OpenScriptEditor(relative);
		if (kind == kLuaScriptKindLibrary)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.library",
				"Created {path} — a script library under scripts/lib/; it is NOT auto-loaded on Play.",
				{ { "path", relative } }));
		}
		else if (kind == kLuaScriptKindEmpty)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.empty",
				"Created {path} — it is NOT auto-loaded: only scripts/systems/ is loaded on Play.",
				{ { "path", relative } }));
		}
		else
		{
			PushNotice(Wui::TrFormat("notice.newlua.created",
				"Created {path} — it loads automatically when you press Play (scripts/systems/).",
				{ { "path", relative } }));
		}
		return true;
	}


void EditorShell::DrawNewLuaSystemModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.newlua");
		if (m_NewLuaSystemOpen)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!m_NewLuaSystemOpen)
			return;

		Wui::WuiRect frame;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("modal.newlua.title", "New Lua …");
		frameDesc.Size = { 560.0f, 272.0f };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, m_Theme))
		{
			m_NewLuaSystemOpen = false;
			return;
		}

		const float labelX = frame.X + 16.0f;
		const float fieldX = frame.X + 130.0f;
		const float suffixW = 30.0f;
		const float fieldW = frame.W - 146.0f - suffixW - 16.0f;
		const Wui::WuiId nameId = Wui::HashId("lua.new.name");
		const Wui::WuiId okId = Wui::HashId("lua.new.ok");
		const Wui::WuiId cancelId = Wui::HashId("lua.new.cancel");
		const Wui::WuiId kindId = Wui::HashId("lua.new.kind");
		const bool justOpened = ctx.Frame() == m_NewLuaSystemOpenedFrame;

		float cursorY = frame.Y + 46.0f;
		const std::string kindLabel = Wui::Tr("modal.newlua.kind", "Kind");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, kindLabel, m_Theme.TextMuted, 13.0f);
		int kindIndex = m_NewLuaSystemKind;
		const std::vector<std::string> kindOptions {
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindSystem), kLuaScriptKindSystemTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindLibrary), kLuaScriptKindLibraryTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindEmpty), kLuaScriptKindEmptyTerm),
		};
		const Wui::WuiRect kindRect { fieldX, cursorY, fieldW + suffixW, 24.0f };
		if (Wui::Combo(ctx, kindId, kindRect, kindLabel, kindOptions, kindIndex, m_Theme))
			m_NewLuaSystemKind = kindIndex;
		{
			Wui::WuiAccessNode node;
			node.Id = kindId;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "combo";
			node.Label = kindLabel;
			node.Value = LuaScriptKindTerm(m_NewLuaSystemKind);
			node.Rect = kindRect;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = ctx.Focus() == kindId;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 34.0f;
		const int kind = m_NewLuaSystemKind;

		const std::string nameLabel = Wui::Tr("modal.newlua.name", "Name");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, nameLabel, m_Theme.TextMuted, 13.0f);
		const Wui::WuiRect nameRect { fieldX, cursorY, fieldW, 24.0f };
		if (!m_NewLuaSystemFailure.empty() && m_NewLuaSystemFailureFor != NewLuaSystemTargetPath().string())
		{
			m_NewLuaSystemFailure.clear();
			m_NewLuaSystemFailureFor.clear();
		}
		const std::string nameError = NewLuaSystemNameError();
		const std::string inlineError = nameError.empty() ? m_NewLuaSystemFailure : nameError;
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = nameLabel;
		nameA11y.Placeholder = kind == kLuaScriptKindLibrary
			? Wui::Tr("modal.newlua.name.placeholder.library", "Library name (used as the file name)")
			: (kind == kLuaScriptKindEmpty
				? Wui::Tr("modal.newlua.name.placeholder.empty", "File name (used as the file name)")
				: Wui::Tr("modal.newlua.name.placeholder", "System name (used as the file name)"));
		const bool nameFocused = ctx.Focus() == nameId;
		const bool submitted = Wui::TextFieldEx(ctx, nameId, nameRect, m_NewLuaSystemName, m_Theme,
			inlineError, &nameA11y);
		Wui::Label(ctx, { nameRect.X + nameRect.W + 8.0f, cursorY + 6.0f }, ".luau", m_Theme.TextMuted, 13.0f);
		cursorY += 46.0f;

		const std::string relative =
			LuaScriptRelativePath(kind, LuaSystemBaseName(m_NewLuaSystemName));
		const std::string targetLabel = Wui::Tr("modal.newlua.target", "Will create");
		Wui::Label(ctx, { labelX, cursorY + 3.0f }, targetLabel, m_Theme.TextMuted, 12.0f);
		Wui::Label(ctx, { fieldX, cursorY + 1.0f }, relative, m_Theme.Text, 13.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("lua.new.target");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "text";
			node.Label = targetLabel;
			node.Value = relative;
			node.Tooltip = NewLuaSystemTargetPath().generic_string();
			node.Rect = { fieldX, cursorY - 3.0f, fieldW + suffixW, 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 24.0f;

		Wui::Label(ctx, { labelX, cursorY + 2.0f },
			kind == kLuaScriptKindLibrary
				? Wui::Tr("modal.newlua.hint.library",
					"Saved under scripts/lib/ — it is NOT auto-loaded on Play; keep reusable code here.")
				: (kind == kLuaScriptKindEmpty
					? Wui::Tr("modal.newlua.hint.empty",
						"Saved under scripts/ — it is NOT auto-loaded: only scripts/systems/ is loaded "
						"when you press Play.")
					: Wui::Tr("modal.newlua.hint",
						"Saved under scripts/systems/ — it is loaded automatically when you press Play, "
						"no build step needed.")),
			m_Theme.TextMuted, 12.0f);

		const bool canCreate = nameError.empty();
		const Wui::ModalResult footerResult = Wui::ModalFooter(ctx, frame,
			Wui::Tr("modal.newlua.ok", "Create"),
			Wui::Tr("modal.newlua.cancel", "Cancel"),
			okId, cancelId, canCreate, m_Theme);

		bool closeRequested = false;
		bool created = false;
		if ((footerResult == Wui::ModalResult::Confirm || (submitted && nameFocused && !justOpened))
			&& canCreate)
		{
			created = CreateNewLuaSystem(ctx);
			closeRequested = created;
		}
		else if (footerResult == Wui::ModalResult::Cancel || escapePressed)
		{
			ctx.RecordOp("script", "new-lua-cancel", LuaSystemBaseName(m_NewLuaSystemName), relative);
			closeRequested = true;
		}

		if (closeRequested)
		{
			m_NewLuaSystemOpen = false;
			m_NewLuaSystemFailure.clear();
			m_NewLuaSystemFailureFor.clear();
			ctx.ClearModal();
		}
		Wui::EndModalFrame(ctx);
		(void)created;
	}

}
