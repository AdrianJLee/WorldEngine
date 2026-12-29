#include "WUI/Common/GameplayDraft.h"
#include "EditorShell_Internal.h"
#include "World/Core/StringPool.h"
#include "World/Core/UUID.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"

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


constexpr int kLuaScriptKindComponent = 3;
		constexpr int kLuaScriptKindLevel = 4;
		constexpr int kLuaScriptKindAiAction = 5;
		const char* const kLuaScriptKindComponentTerm = "Component";
		const char* const kLuaScriptKindLevelTerm = "Level Script";
		const char* const kLuaScriptKindAiActionTerm = "AI Action";

		int LuaKindToComboIndex(int kind)
		{
			switch (kind)
			{
				case kLuaScriptKindComponent: return 1;
				case kLuaScriptKindLevel: return 2;
				case kLuaScriptKindAiAction: return 3;
				case kLuaScriptKindLibrary: return 4;
				case kLuaScriptKindEmpty: return 5;
				default: return 0;
			}
		}

		int ComboIndexToLuaKind(int index)
		{
			switch (index)
			{
				case 1: return kLuaScriptKindComponent;
				case 2: return kLuaScriptKindLevel;
				case 3: return kLuaScriptKindAiAction;
				case 4: return kLuaScriptKindLibrary;
				case 5: return kLuaScriptKindEmpty;
				default: return kLuaScriptKindSystem;
			}
		}

		std::string DefaultLuaNameForKind(int kind)
		{
			switch (kind)
			{
				case kLuaScriptKindComponent: return "MyComponent";
				case kLuaScriptKindLevel: return "MyLevelScript";
				case kLuaScriptKindAiAction: return "MyAiAction";
				case kLuaScriptKindLibrary: return "MyLibrary";
				case kLuaScriptKindEmpty: return "MyScript";
				default: return "MySystem";
			}
		}

		bool IsDefaultLuaWizardName(const std::string& name)
		{
			return name.empty() || name == "MySystem" || name == "MyComponent"
				|| name == "MyLevelScript" || name == "MyAiAction"
				|| name == "MyLibrary" || name == "MyScript";
		}

		std::string NewLuaSystemTemplateSourceFor(const std::string& systemName)
		{
			const std::string id = systemName.empty() ? std::string("NewSystem") : systemName;
			std::string source;
			source += "--!strict\n";
			source += "-- Global ECS system script (scripts/systems/).\n";
			source += "-- Auto-loaded when entering Play / Simulate; hot-reloads cleanly without leaking hooks.\n";
			source += "-- Type stubs: assets/scripts/intermediate/WorldEngineAPI.luau\n\n";
			source += "local query = ecs:Query({ Comp.Transform, Comp.Velocity })\n\n";
			source += "ecs:AddSystem(\"" + id + "\", function(dt: number)\n";
			source += "    query:Each(function(entity: Entity, transform: any, velocity: any)\n";
			source += "        -- Luau native vector is an immutable value type; assign the updated vector back:\n";
			source += "        transform.Location = transform.Location + velocity.Linear * dt\n";
			source += "    end)\n";
			source += "end, Phase.Update)\n\n";
			source += "-- Reactive observers are automatically unregistered on hot reload:\n";
			source += "-- ecs:OnAdd(Comp.Tag, function(entity: Entity) print(\"tag added\", entity:GetName()) end)\n";
			return source;
		}

std::string NewLuaSystemTemplateSource(){
			return NewLuaSystemTemplateSourceFor("NewSystem");
		}

		std::string NewLuaComponentTemplateSource(const std::string& name)
		{
			const std::string compName = name.empty() ? std::string("MyComponent") : name;
			std::string source;
			source += "--!strict\n";
			source += "---@component " + compName + " Category(\"Scripting\") Doc(\"Declarative script data component (<= 64B POD).\")\n";
			source += "---@field Enabled boolean true Enable or disable this behavior\n";
			source += "---@field Speed number 5.0 @range(0, 50) @step(0.5) @unit(m/s) Movement or response speed\n";
			source += "---@field Target Entity Target entity reference (pick in Inspector)\n";
			source += "---@field Offset vec3 vec3(0, 1, 0) @unit(m) Local world-space offset\n\n";
			source += "-- Save this file under scripts/components/ to sync immediately into Add Component,\n";
			source += "-- Properties Inspector, Viewport entity-link Gizmo, and WorldEngineAPI.luau.\n";
			source += "local M = {}\n";
			source += "return M\n";
			return source;
		}

		std::string NewLuaLevelTemplateSource(const std::string& name)
		{
			const std::string levelName = name.empty() ? std::string("MyLevelScript") : name;
			std::string source;
			source += "--!strict\n";
			source += "-- Level-scoped orchestration script (scripts/levels/).\n";
			source += "-- Bind via Project Settings -> World -> Level Script (or Scripts Panel).\n";
			source += "-- Auto-loaded when this level enters Play and disposed when leaving the level.\n\n";
			source += "local state = ecs:HotState(\"" + levelName + "\", {\n";
			source += "    stage = 1,\n";
			source += "    switchesActivated = 0,\n";
			source += "})\n\n";
			source += "ecs:AddStartupSystem(\"" + levelName + "_Start\", function()\n";
			source += "    print(\"[LevelScript] Initialized:\", \"" + levelName + "\", \"stage=\", state.stage)\n";
			source += "    task.spawn(function()\n";
			source += "        task.wait(0.5)\n";
			source += "        print(\"[LevelScript] Opening sequence complete\")\n";
			source += "    end)\n";
			source += "end)\n\n";
			source += "-- Example trigger / event choreography using frame-synchronized coroutines:\n";
			source += "-- events.on(\"TriggerEntered\", function(payload: any)\n";
			source += "--     task.spawn(function()\n";
			source += "--         state.switchesActivated += 1\n";
			source += "--         task.wait(0.25)\n";
			source += "--         print(\"[LevelScript] Triggered count:\", state.switchesActivated)\n";
			source += "--     end)\n";
			source += "-- end)\n";
			return source;
		}

		std::string NewLuaAiActionTemplateSource(const std::string& name)
		{
			const std::string nodeName = name.empty() ? std::string("MyAiAction") : name;
			std::string source;
			source += "--!strict\n";
			source += "-- Behavior Tree script node (" + nodeName + ") under scripts/ai/actions/.\n";
			source += "-- Bind this script path on a BehaviorTree ScriptAction or ScriptCondition node.\n";
			source += "-- Return \"Running\", \"Success\", or \"Failure\" from OnTick (or boolean for ScriptCondition).\n\n";
			source += "local Node = {}\n\n";
			source += "function Node.OnEnter(entity: Entity, bt: any, blackboard: any)\n";
			source += "    blackboard.action_elapsed = 0.0\n";
			source += "end\n\n";
			source += "function Node.OnTick(entity: Entity, bt: any, blackboard: any, dt: number): string\n";
			source += "    local elapsed = (blackboard.action_elapsed or 0.0) + dt\n";
			source += "    blackboard.action_elapsed = elapsed\n\n";
			source += "    local transform = entity:GetComponent(Comp.Transform)\n";
			source += "    local velocity = entity:GetComponent(Comp.Velocity)\n";
			source += "    if transform and velocity then\n";
			source += "        transform.Location = transform.Location + velocity.Linear * dt\n";
			source += "    end\n\n";
			source += "    if elapsed >= 1.0 then\n";
			source += "        return \"Success\"\n";
			source += "    end\n";
			source += "    return \"Running\"\n";
			source += "end\n\n";
			source += "function Node.OnExit(entity: Entity, bt: any, blackboard: any, reason: string)\n";
			source += "end\n\n";
			source += "return Node\n";
			return source;
		}


const char* LuaScriptKindTerm(int kind){
			switch (kind)
			{
				case kLuaScriptKindComponent: return kLuaScriptKindComponentTerm;
				case kLuaScriptKindLevel: return kLuaScriptKindLevelTerm;
				case kLuaScriptKindAiAction: return kLuaScriptKindAiActionTerm;
				case kLuaScriptKindLibrary: return kLuaScriptKindLibraryTerm;
				case kLuaScriptKindEmpty: return kLuaScriptKindEmptyTerm;
				default: return kLuaScriptKindSystemTerm;
			}
		}


const char* LuaScriptKindLabelKey(int kind){
			switch (kind)
			{
				case kLuaScriptKindComponent: return "modal.newlua.kind.component";
				case kLuaScriptKindLevel: return "modal.newlua.kind.level";
				case kLuaScriptKindAiAction: return "modal.newlua.kind.ai_action";
				case kLuaScriptKindLibrary: return "modal.newlua.kind.library";
				case kLuaScriptKindEmpty: return "modal.newlua.kind.empty";
				default: return "modal.newlua.kind.system";
			}
		}


std::string LuaScriptRelativePath(int kind, const std::string& name){
			switch (kind)
			{
				case kLuaScriptKindComponent: return "scripts/components/" + name + ".luau";
				case kLuaScriptKindLevel: return "scripts/levels/" + name + ".luau";
				case kLuaScriptKindAiAction: return "scripts/ai/actions/" + name + ".luau";
				case kLuaScriptKindLibrary: return "scripts/lib/" + name + ".luau";
				case kLuaScriptKindEmpty: return "scripts/" + name + ".luau";
				default: return "scripts/systems/" + name + ".luau";
			}
		}


std::string LuaScriptRelativeDir(int kind){
			switch (kind)
			{
				case kLuaScriptKindComponent: return "scripts/components";
				case kLuaScriptKindLevel: return "scripts/levels";
				case kLuaScriptKindAiAction: return "scripts/ai/actions";
				case kLuaScriptKindLibrary: return "scripts/lib";
				case kLuaScriptKindEmpty: return "scripts";
				default: return "scripts/systems";
			}
		}


std::string NewLuaLibraryTemplateSource(){
			std::string source;
			source += "--!strict\n";
			source += "-- Shared Luau library (scripts/lib/): imported via ecs:RequireLib(\"<Name>\").\n";
			source += "-- Edits automatically cascade-reload dependent systems and level scripts.\n\n";
			source += "local M = {}\n\n";
			source += "function M.AdvancePosition(position: vector, velocity: vector, dt: number): vector\n";
			source += "    return position + velocity * dt\n";
			source += "end\n\n";
			source += "return M\n";
			return source;
		}


std::string NewLuaEmptyTemplateSource(){
			std::string source;
			source += "--!strict\n";
			source += "-- Luau script under <ContentRoot>/scripts/.\n";
			source += "-- Auto-discovered folders: scripts/systems/, scripts/components/, scripts/levels/, scripts/ai/actions/, scripts/lib/.\n";
			return source;
		}


std::string NewCppScriptTemplateSource(const std::string& name){
			std::string source;
			source += "#pragma once\n";
			source += "#include \"World/Scene/Components.h\"\n\n";
			source += "#include <type_traits>\n\n";
			source += "namespace World\n";
			source += "{\n";
			source += "\t// Keep ECS fields trivially copyable and within one 64-byte cache line.\n";
			source += "\t// Register runtime systems separately in src/GameProject.cpp.\n";
			source += "\t// Use File > Scripting & Build > Build & Reload C++ Module after editing.\n\n";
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
			source += "\t\tWE_SCHEMA_BODY(Game, " + name + ", Component)\n";
			source += "\t\t\tWE_SCHEMA_META(Category(\"Project\"),\n";
			source += "\t\t\t\tDoc(\"C++ component template generated from the editor: scalar with edit metadata, an enum and a nested struct.\"))\n";
			source += "\t\t\tWE_FIELD(Speed, Float, Default(1.0f), Range(0.0f, 100.0f), Unit(\"m/s\"), Step(0.1f),\n";
			source += "\t\t\t\tDoc(\"Scalar sample: Step(0.1) is the drag increment; Unit('m/s') is drawn after the value.\"));\n";
			source += "\t\t\tWE_FIELD(Mode, Enum, Of(" + name + "Mode),\n";
			source += "\t\t\t\tDoc(\"Enum sample: the dropdown stores the integer value in the scene.\"));\n";
			source += "\t\t\tWE_FIELD(Data, Object, Of(" + name + "Data),\n";
			source += "\t\t\t\tDoc(\"Nested struct sample: expandable child rows declared once by " + name + "Data.\"));\n";
			source += "\t\tWE_SCHEMA_END\n";
			source += "\t};\n";
			source += "\tstatic_assert(sizeof(" + name + ") <= 64 && std::is_trivially_copyable_v<" + name + ">);\n";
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
				if (out) std::filesystem::rename(temporary, target, renameError);
				else renameError = std::make_error_code(std::errc::io_error);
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
		bool manifestRegistered = false;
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
		else
		{
			// A fresh project has only Generated/.gitkeep. Its first component
			// seeds the same ledger that game-schema-build.cmake synchronizes.
			std::filesystem::create_directories(manifest.parent_path(), manifestFileError);
			GameplayDraft::Baseline previous;
			if (manifestFileError || !previous.Capture(manifest))
			{
				PushNotice(GameplayDraft::Text("File created. Cannot read type manifest. ", "文件已创建，类型清单读取失败。 ") +
					target.u8string() + " · " + manifest.u8string());
				FocusContentBrowserProjectSources();
				return true;
			}
			std::string manifestText = previous.Bytes;
			if (!manifestText.empty() && manifestText.back() != '\n') manifestText.push_back('\n');
			const std::vector<std::string> entries = {
				"struct World::" + name,
				"struct World::" + name + "Data",
				"enum World::" + name + "Mode",
			};
			bool manifestChanged = false;
			for (const std::string& entry : entries)
			{
				const auto lines = "\n" + manifestText;
				if (lines.find("\n" + entry + "\n") != std::string::npos ||
					lines.find("\n" + entry + "\r\n") != std::string::npos) continue;
				manifestText += entry;
				manifestText.push_back('\n');
				manifestChanged = true;
			}
			manifestRegistered = !manifestChanged;
			if (manifestChanged)
			{
				auto temporary = manifest;
				temporary += ".tmp-" + std::to_string(static_cast<uint64_t>(UUID{}));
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
					std::string conflict;
					if (out && previous.Matches(manifest, conflict))
						std::filesystem::rename(temporary, manifest, renameError);
					else renameError = std::make_error_code(std::errc::io_error);
					manifestRegistered = !renameError;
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
			if (!manifestRegistered)
			{
				PushNotice(GameplayDraft::Text("File created, schema registration failed. ", "文件已创建，Schema 注册失败。 ") +
					target.u8string() + " · " + manifest.u8string());
				FocusContentBrowserProjectSources();
				return true;
			}
			PushNotice(GameplayDraft::Text("Registered in Game.manifest. ", "已登记到 Game.manifest。 ") +
				Wui::TrFormat("notice.newscript.created",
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
		if (m_NewLuaSystemKind == kLuaScriptKindComponent && !IsValidCppIdentifier(name))
			return Wui::Tr("modal.newlua.name.invalid_component",
				"Component name must be a valid identifier (letters, digits, underscore; cannot start with a digit)");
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
			std::string generatedSource;
			switch (kind)
			{
				case kLuaScriptKindComponent:
					generatedSource = NewLuaComponentTemplateSource(name);
					break;
				case kLuaScriptKindLevel:
					generatedSource = NewLuaLevelTemplateSource(name);
					break;
				case kLuaScriptKindAiAction:
					generatedSource = NewLuaAiActionTemplateSource(name);
					break;
				case kLuaScriptKindLibrary:
					generatedSource = NewLuaLibraryTemplateSource();
					break;
				case kLuaScriptKindEmpty:
					generatedSource = NewLuaEmptyTemplateSource();
					break;
				default:
					generatedSource = NewLuaSystemTemplateSourceFor(name);
					break;
			}

			const std::filesystem::path temporary = parent / (target.filename().string() + ".tmp-write");
			std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				error = Wui::Tr("modal.newlua.write_failed", "Could not write the file: ")
					+ temporary.string();
			}
			else
			{
				out << generatedSource;
				out.close();
				std::error_code renameError;
				if (out) std::filesystem::rename(temporary, target, renameError);
				else renameError = std::make_error_code(std::errc::io_error);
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
				if (!scriptPanel->Dirty()) scriptPanel->LoadFromDisk();
			}
		}
		if (kind == kLuaScriptKindComponent)
		{
			std::vector<std::string> diagnostics;
			const std::size_t synced = ScriptComponentRegistry::SyncProjectComponents(
				Application::Get().GetContext(), &diagnostics);
			WLD_CORE_INFO("[script-components] synced {0} component(s) after creating '{1}' ({2} diagnostic(s))",
				synced, relative, diagnostics.size());
			for (const std::string& diag : diagnostics)
				WLD_CORE_WARN("[script-components] {0}", diag);
			const auto& declarations = ScriptComponentRegistry::ActiveDeclarations();
			const bool registered = std::any_of(declarations.begin(), declarations.end(),
				[&](const auto& decl) { return decl.LogicalPath == relative; });
			const bool canGenerate = ScriptEngine::IsInitialized() && m_Editor.IsCppModuleLoaded();
			const bool generated = canGenerate && ScriptEngine::GenerateLuaStubs();
			std::string status = GameplayDraft::Text("File created. ", "文件已创建。 ") + relative +
				(registered ? GameplayDraft::Text(" · Registered", " · 已注册") : GameplayDraft::Text(" · Registration failed", " · 注册失败")) +
				(!canGenerate ? GameplayDraft::Text(" · Module unavailable, stubs skipped", " · 模块未加载，已跳过存根生成") :
					generated ? GameplayDraft::Text(" · Stubs generated", " · 存根已生成") : GameplayDraft::Text(" · Stub generation failed", " · 存根生成失败"));
			if (!registered && !diagnostics.empty()) status += " · " + diagnostics.front();
			PushNotice(status);
			OpenScriptEditor(relative);
			return true;
		}
		OpenScriptEditor(relative);
		if (kind == kLuaScriptKindLevel)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.level",
				"Created {path} — bind it via World Settings (Level Script) or the Scripts Panel.",
				{ { "path", relative } }));
		}
		else if (kind == kLuaScriptKindAiAction)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.ai_action",
				"Created {path} — assign it to a Behavior Tree ScriptAction / ScriptCondition node.",
				{ { "path", relative } }));
		}
		else if (kind == kLuaScriptKindLibrary)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.library",
				"Created {path} — shared library under scripts/lib/ (import with ecs:RequireLib).",
				{ { "path", relative } }));
		}
		else if (kind == kLuaScriptKindEmpty)
		{
			PushNotice(Wui::TrFormat("notice.newlua.created.empty",
				"Created {path} — not auto-loaded unless placed under scripts/systems/ or bound as a Level Script.",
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
		frameDesc.Size = { 580.0f, 288.0f };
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
		int kindIndex = LuaKindToComboIndex(m_NewLuaSystemKind);
		const std::vector<std::string> kindOptions {
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindSystem), kLuaScriptKindSystemTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindComponent), kLuaScriptKindComponentTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindLevel), kLuaScriptKindLevelTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindAiAction), kLuaScriptKindAiActionTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindLibrary), kLuaScriptKindLibraryTerm),
			Wui::Tr(LuaScriptKindLabelKey(kLuaScriptKindEmpty), kLuaScriptKindEmptyTerm),
		};
		const Wui::WuiRect kindRect { fieldX, cursorY, fieldW + suffixW, 24.0f };
		if (Wui::Combo(ctx, kindId, kindRect, kindLabel, kindOptions, kindIndex, m_Theme))
		{
			const int nextKind = ComboIndexToLuaKind(kindIndex);
			if (nextKind != m_NewLuaSystemKind)
			{
				m_NewLuaSystemKind = nextKind;
				if (IsDefaultLuaWizardName(LuaSystemBaseName(m_NewLuaSystemName)))
					m_NewLuaSystemName = DefaultLuaNameForKind(nextKind);
			}
		}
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
		switch (kind)
		{
			case kLuaScriptKindComponent:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder.component",
					"Component identifier (e.g. SwitchMechanism)");
				break;
			case kLuaScriptKindLevel:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder.level",
					"Level script name (e.g. ScriptingShowcase)");
				break;
			case kLuaScriptKindAiAction:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder.ai_action",
					"AI action node name (e.g. PatrolWaypoint)");
				break;
			case kLuaScriptKindLibrary:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder.library",
					"Library name (used with ecs:RequireLib)");
				break;
			case kLuaScriptKindEmpty:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder.empty",
					"File name (used as the file name)");
				break;
			default:
				nameA11y.Placeholder = Wui::Tr("modal.newlua.name.placeholder",
					"System name (used as the file name)");
				break;
		}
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

		std::string hintText;
		switch (kind)
		{
			case kLuaScriptKindComponent:
				hintText = Wui::Tr("modal.newlua.hint.component",
					"Saved under scripts/components/ — synced live into Add Component & Inspector (<= 64B POD).");
				break;
			case kLuaScriptKindLevel:
				hintText = Wui::Tr("modal.newlua.hint.level",
					"Saved under scripts/levels/ — bind to a level's World Settings (Level Script) to auto-load.");
				break;
			case kLuaScriptKindAiAction:
				hintText = Wui::Tr("modal.newlua.hint.ai_action",
					"Saved under scripts/ai/actions/ — used by Behavior Tree ScriptAction & ScriptCondition nodes.");
				break;
			case kLuaScriptKindLibrary:
				hintText = Wui::Tr("modal.newlua.hint.library",
					"Saved under scripts/lib/ — shared module loaded via ecs:RequireLib(); cascade hot-reloads dependents.");
				break;
			case kLuaScriptKindEmpty:
				hintText = Wui::Tr("modal.newlua.hint.empty",
					"Saved under scripts/ — not auto-loaded unless placed under scripts/systems/ or bound to a level.");
				break;
			default:
				hintText = Wui::Tr("modal.newlua.hint",
					"Saved under scripts/systems/ — auto-loaded on Play, no build step needed.");
				break;
		}
		Wui::Label(ctx, { labelX, cursorY + 2.0f }, hintText, m_Theme.TextMuted, 12.0f);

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
