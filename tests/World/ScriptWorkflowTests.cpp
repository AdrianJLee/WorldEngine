//
//

#include "wldpch.h"

#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Script/Runtime/LuaStubGenerator.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Script/Bindings/BindECS.h"
#include "World/Script/Bindings/BindEvents.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Bindings/BindAudio.h"
#include "World/Script/Bindings/BindGameplay.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindUI.h"
#include "World/Script/Bindings/BindPhysics.h"
#include "World/Script/Bindings/BindCamera.h"
#include "World/Script/Bindings/BindGameplay.h"
#include "World/Script/Bindings/BindStreaming.h"
#include "World/Script/Bindings/BindNetwork.h"
#include "World/Script/Bindings/BindParticle.h"
#include "World/Script/Bindings/BindCurve.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Script/Tooling/LuauFormatter.h"
#include "World/Script/Tooling/LuauHighlighter.h"
#include "World/Script/Tooling/LuauSyntax.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiTextBuffer.h"
#include "../../Editor/src/WUI/Common/GameplayDraft.h"

#include "Generated/Game/GameSchemaRegistration.h"

#include <fstream>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;
	namespace fs = std::filesystem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	std::string ReadText(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			throw std::runtime_error("cannot read " + path.generic_string());
		return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	}

	void WriteText(const fs::path& path, const std::string& text)
	{
		fs::create_directories(path.parent_path());
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file.write(text.data(), static_cast<std::streamsize>(text.size()));
		file.flush();
		if (!file.good())
			throw std::runtime_error("cannot write " + path.generic_string());
	}

	WorldContext& TestContext()
	{
		static WorldContext context;
		return context;
	}

	fs::path RunDirectory()
	{
		return fs::temp_directory_path() /
			("WorldScriptWorkflowTests-" + std::to_string(static_cast<unsigned long long>(GetCurrentProcessId())));
	}

	struct TempDirectory
	{
		fs::path Path;
		~TempDirectory()
		{
			std::error_code ignored;
			fs::remove_all(Path, ignored);
		}
	};


	void ScriptDraftRejectsExternalMutation()
	{
		const auto input = fs::path("templates/project-example/assets/scripts/levels/ScriptingShowcase.luau");
		TempDirectory temp{ RunDirectory() / "conflict" };
		const auto copy = temp.Path / input.filename();
		const auto original = ReadText(input);
		const auto local = original + "\n-- unsaved editor change\n";
		const auto external = original + "\n-- external change\n";
		WriteText(copy, original);
		GameplayDraft::Baseline opened, observed, recovered;
		std::string error, restored;
		CHECK(opened.Capture(copy) && opened.Exists);
		const auto snapshot = opened.Pack(local);
		WriteText(copy, external);
		CHECK(!opened.Matches(copy, error, &observed));
		CHECK(observed.Exists && observed.Bytes == external && ReadText(copy) == external);
		CHECK(recovered.Unpack(snapshot, restored, error) && restored == local);
		CHECK(!recovered.Matches(copy, error));
		CHECK(!recovered.Unpack(snapshot.substr(0, 12), restored, error));
		// The overwrite button is bound to exactly the compared bytes, including equal-size rewrites.
		CHECK(observed.Matches(copy, error));
		auto changed = external;
		changed[changed.size() - 2] = '!';
		WriteText(copy, changed);
		CHECK(!observed.Matches(copy, error) && ReadText(copy) == changed);
		CHECK(fs::remove(copy));
		CHECK(!observed.Matches(copy, error) && !fs::exists(copy));
		CHECK(ReadText(input) == original);
	}

	void ResolveDiskPathHitsRealFile()
	{
		const std::string logical = "scripts/templates/WorldScript.lua";
		const fs::path expected = fs::path(WLD_TEST_ASSETPATH) / fs::path(logical);
		CHECK(fs::is_regular_file(expected));

		fs::path resolved;
		std::string error = "stale";
		CHECK(ResolveScriptDiskPath(logical, resolved, &error));
		CHECK(error.empty());
		CHECK(resolved.is_absolute());
		CHECK(fs::is_regular_file(resolved));
		CHECK(fs::equivalent(resolved, expected));

		fs::path separated;
		CHECK(ResolveScriptDiskPath("scripts\\templates//WorldScript.lua", separated, nullptr));
		CHECK(fs::equivalent(separated, resolved));
	}


	void ResolveDiskPathRejectsInvalidPaths()
	{
		const char* const invalid[] = {
			"",
			".",
			"..",
			"../outside.lua",
			"scripts/../../escape.lua",
			"/absolute/script.lua",
			"\\absolute\\script.lua",
			"C:/absolute/script.lua",
			"scripts/./probe.lua",
		};
		for (const char* candidate : invalid)
		{
			fs::path resolved = "unchanged";
			std::string error;
			CHECK(!ResolveScriptDiskPath(candidate, resolved, &error));
			CHECK(!error.empty());
			CHECK(resolved == fs::path("unchanged"));
		}
	}


	void ResolveDiskPathRejectsMissingFile()
	{
		fs::path resolved;
		std::string error;
		CHECK(!ResolveScriptDiskPath("scripts/__w8_not_on_disk.lua", resolved, &error));
		CHECK(error.find("not found") != std::string::npos);
		CHECK(resolved.empty());
	}


	void ResolveDiskPathRejectsPackageSource()
	{
		const fs::path directory = RunDirectory() / "package";
		TempDirectory cleanup { directory };
		const std::string logical = "scripts/w8/package_probe.luau";
		WriteText(directory / "cooked" / fs::path(logical), "return {}\n");
		const fs::path package = directory / "w8.pak";
		std::error_code error;
		CHECK(World::Vfs::PackageProvider::BuildFromDirectory(directory / "cooked", package, error));
		CHECK(!error);
		std::shared_ptr<World::Vfs::PackageProvider> provider = World::Vfs::PackageProvider::Open(package, error);
		CHECK(provider != nullptr);
		CHECK(!error);

		CHECK(!fs::exists(fs::path(WLD_TEST_ASSETPATH) / fs::path(logical)));

		WorldContext& context = TestContext();
		const Vfs::MountId mountId = context.Vfs().Mount("w8-script-workflow-package", provider, 100);
		CHECK(mountId != 0);
		ScriptEngine::Init(context);

		fs::path resolved = "unchanged";
		std::string message;
		CHECK(!ResolveScriptDiskPath(logical, resolved, &message));
		CHECK(message.find("Read-only in package") != std::string::npos);
		CHECK(resolved == fs::path("unchanged"));

		context.Vfs().Unmount(mountId);
	}


	void ScaffoldCreateIfMissing()
	{
		const fs::path directory = RunDirectory() / "scaffold";
		TempDirectory cleanup { directory };
		fs::create_directories(directory);

		std::string error = "stale";
		CHECK(EnsureScriptEditorScaffold(directory, &error));
		CHECK(error.empty());
		const fs::path settings = directory / ".vscode" / "settings.json";
		const fs::path lspConfig = directory / ".luau-lsp" / "config.json";
		CHECK(fs::is_regular_file(settings));
		CHECK(fs::is_regular_file(lspConfig));

		const fs::path expectedScaffold = fs::path(WLD_TEST_ASSETPATH) / "scaffold-expected";
		CHECK(ReadText(settings) == ReadText(expectedScaffold / "vscode-settings.json"));
		CHECK(ReadText(lspConfig) == ReadText(expectedScaffold / "luau-lsp-config.json"));
		CHECK(ReadText(settings).find("assets/scripts/intermediate/WorldEngineAPI.luau") != std::string::npos);
		CHECK(ReadText(lspConfig).find("assets/scripts/intermediate/WorldEngineAPI.luau") != std::string::npos);

		const std::string userSettings = "{\n  \"user\": true\n}\n";
		const std::string userConfig = "{\"mine\": 1}\n";
		WriteText(settings, userSettings);
		WriteText(lspConfig, userConfig);
		CHECK(EnsureScriptEditorScaffold(directory, &error));
		CHECK(error.empty());
		CHECK(ReadText(settings) == userSettings);
		CHECK(ReadText(lspConfig) == userConfig);
	}

	//
	//
	std::string RenderStubWithEditorInputs()
	{
		WorldContext& context = TestContext();
		if (!World::Schema::RegisterGameSchemaModule(context.Schemas()))
			throw std::runtime_error("could not register the Game schema module for stub rendering");

		const std::vector<const Schema::TypeSchema*> components =
			context.Schemas().List(Schema::TypeCategory::Component);
		CHECK(components.size() >= 14);

		std::size_t serviceCount = 0;
		const ScriptServiceBinding* services = GameplayServiceBindings(&serviceCount);
		std::vector<const ScriptServiceBinding*> serviceList;
		serviceList.reserve(serviceCount + 2);
		for (std::size_t index = 0; index < serviceCount; ++index)
			serviceList.push_back(&services[index]);
		std::size_t audioCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&audioCount);
		for (std::size_t index = 0; index < audioCount; ++index)
			serviceList.push_back(&audioTables[index]);
		std::size_t physicsCount = 0; const ScriptServiceBinding* physicsTables = PhysicsServiceBindings(&physicsCount); for (std::size_t i = 0; i < physicsCount; ++i) serviceList.push_back(&physicsTables[i]);
		std::size_t cameraCount = 0; const ScriptServiceBinding* cameraTables = CameraServiceBindings(&cameraCount); for (std::size_t i = 0; i < cameraCount; ++i) serviceList.push_back(&cameraTables[i]);
		std::size_t gpCount = 0; const ScriptServiceBinding* gpTables = GameplayCoreServiceBindings(&gpCount); for (std::size_t i = 0; i < gpCount; ++i) serviceList.push_back(&gpTables[i]);
		std::size_t strCount = 0; const ScriptServiceBinding* strTables = StreamingServiceBindings(&strCount); for (std::size_t i = 0; i < strCount; ++i) serviceList.push_back(&strTables[i]);
		std::size_t netCount = 0;
		const ScriptServiceBinding* netTables = NetworkServiceBindings(&netCount);
		for (std::size_t i = 0; i < netCount; ++i) serviceList.push_back(&netTables[i]);
		std::size_t particleCount = 0; const ScriptServiceBinding* particleTables = ParticleServiceBindings(&particleCount); for (std::size_t i = 0; i < particleCount; ++i) serviceList.push_back(&particleTables[i]);
		std::size_t vfxCount = 0; const ScriptServiceBinding* vfxTables = VfxServiceBindings(&vfxCount); for (std::size_t i = 0; i < vfxCount; ++i) serviceList.push_back(&vfxTables[i]);
		std::size_t curveCount = 0; const ScriptServiceBinding* curveTables = CurveServiceBindings(&curveCount); for (std::size_t i = 0; i < curveCount; ++i) serviceList.push_back(&curveTables[i]);
		std::size_t eventCount = 0;
		const ScriptServiceBinding* eventTables = ScriptEventBindings(&eventCount);
		for (std::size_t index = 0; index < eventCount; ++index)
			serviceList.push_back(&eventTables[index]);
		std::size_t ecsCount = 0;
		const ScriptServiceBinding* ecsTables = ScriptEcsBindings(&ecsCount);
		for (std::size_t index = 0; index < ecsCount; ++index)
			serviceList.push_back(&ecsTables[index]);
		std::size_t taskCount = 0;
		const ScriptServiceBinding* taskTables = ScriptTaskScheduler::TaskServiceBindings(&taskCount);
		for (std::size_t index = 0; index < taskCount; ++index)
			serviceList.push_back(&taskTables[index]);

		std::size_t uiCount = 0;
		const ScriptServiceBinding* uiTables = ScriptUiBindings(&uiCount);
		std::vector<const ScriptServiceBinding*> uiList;
		uiList.reserve(uiCount);
		for (std::size_t index = 0; index < uiCount; ++index)
			uiList.push_back(&uiTables[index]);

		std::string rendered, error;
		if (!LuaStubGenerator::Render(LuaReflectionRegistry::GetTable(), components, serviceList, uiList,
			rendered, error))
			throw std::runtime_error("Luau stub generation: " + error);
		World::Schema::UnregisterGameSchemaModule(context.Schemas());
		return rendered;
	}

	fs::path CommittedStubPath()
	{
		return fs::path(WLD_TEST_ASSETPATH) / "scripts" / "intermediate" / "WorldEngineAPI.luau";
	}

	void CommittedStubMatchesEditorRendering()
	{
		WorldContext& context = TestContext();
		(void)context;
		const std::string rendered = RenderStubWithEditorInputs();

		const fs::path committed = CommittedStubPath();
		CHECK(fs::is_regular_file(committed));
		const auto normalizeEol = [](std::string text)
		{
			std::string out;
			out.reserve(text.size());
			for (std::size_t index = 0; index < text.size(); ++index)
			{
				if (text[index] == '\r' && index + 1 < text.size() && text[index + 1] == '\n')
					continue;
				out.push_back(text[index]);
			}
			return out;
		};
		CHECK(normalizeEol(ReadText(committed)) == normalizeEol(rendered));
		CHECK(rendered.find("---@field OnUI? fun(self: WorldScript)") != std::string::npos);
		CHECK(rendered.find("---@field OnCreate? fun(self: WorldScript)") != std::string::npos);
		CHECK(rendered.find("---@class UiActionEvent\n") != std::string::npos);
		CHECK(rendered.find("---@field pageInstance string") != std::string::npos);
		CHECK(rendered.find("---@field activationId string") != std::string::npos);
		CHECK(rendered.find("---@alias UiActionHandler fun(event: UiActionEvent)") != std::string::npos);
		CHECK(rendered.find("---@param handler UiActionHandler") != std::string::npos);
		CHECK(rendered.find("function ui.onAction(action, handler)") != std::string::npos);
		CHECK(rendered.find("function ui.pageInstance()") != std::string::npos);
		CHECK(rendered.find("function ui.getPage(pageInstance, nodeKey, prop)") != std::string::npos);
		CHECK(rendered.find("function ui.setPage(pageInstance, nodeKey, prop, value)") != std::string::npos);

		CHECK(!fs::exists(fs::path(WLD_TEST_ASSETPATH) / "scripts" / "intermediate" / "WorldEngineAPI.lua"));
	}

	int WriteCommittedStub()
	{
		const fs::path committed = CommittedStubPath();
		const std::string rendered = RenderStubWithEditorInputs();
		const std::string previous = fs::is_regular_file(committed) ? ReadText(committed) : std::string();
		std::error_code ec;
		fs::create_directories(committed.parent_path(), ec);
		std::ofstream out(committed, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
		{
			std::fprintf(stderr, "--write-stub: cannot write %s\n", committed.string().c_str());
			return 1;
		}
		out << rendered;
		out.close();
		if (!out.good())
		{
			std::fprintf(stderr, "--write-stub: write failed: %s\n", committed.string().c_str());
			return 1;
		}
		std::printf("--write-stub: %s %s (%zu bytes)\n",
			previous == rendered ? "unchanged" : "updated", committed.string().c_str(), rendered.size());
		return 0;
	}


	void LuauSyntaxFlagsErrors()
	{
		World::LuauSyntaxError error;
		CHECK(World::CheckLuauSyntax("local x = 1\nreturn x\n", "probe", &error));
		CHECK(!World::CheckLuauSyntax("local x = 1\nlocal y = \n", "probe", &error));
		CHECK(error.Line == 3);
		CHECK(!error.Message.empty());
	}

	void LuauFormatterReindentsAndTrims()
	{
		const std::string messy =
			"   local a = 1   \n"
			" function f()\n"
			"      if a then\n"
			"    return a\n"
			"   else\n"
			" return 0\n"
			"     end\n"
			"end\n";
		const std::string formatted = World::FormatLuauSource(messy);
		const std::string expected =
			"local a = 1\n"
			"function f()\n"
			"    if a then\n"
			"        return a\n"
			"    else\n"
			"        return 0\n"
			"    end\n"
			"end\n";
		CHECK(formatted == expected);

		const std::string raw =
			"local s = [[\n"
			"   keep   me   \n"
			"]]\n";
		CHECK(World::FormatLuauSource(raw) == raw);

		CHECK(World::FormatLuauSource("local   a =    1\n") == "local a = 1\n");
		CHECK(World::FormatLuauSource("f( a ,  b )\n") == "f(a, b)\n");
		CHECK(World::FormatLuauSource("local s = \"a   b\"\n") == "local s = \"a   b\"\n");
	}

	void ReplaceAllIsSingleUndo()
	{
		World::Wui::WuiTextBuffer buffer;
		buffer.SetText("a\nb\n");
		CHECK(buffer.ReplaceAll("a\nB\n"));
		CHECK(buffer.Text() == "a\nB\n");
		CHECK(buffer.Undo());
		CHECK(buffer.Text() == "a\nb\n");
		CHECK(buffer.Redo());
		CHECK(buffer.Text() == "a\nB\n");
	}

	void AudioServiceBindingsExpose2DAndCombo()
	{
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		CHECK(audioTables != nullptr);
		CHECK(serviceCount == 2);
		CHECK(std::string(audioTables[0].Name) == "Audio");

		const ScriptServiceMethod* postEvent2D = nullptr;
		const ScriptServiceMethod* postCombo = nullptr;
		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			if (std::string(audioTables[0].Methods[i].Name) == "PostEvent2D")
				postEvent2D = &audioTables[0].Methods[i];
			else if (std::string(audioTables[0].Methods[i].Name) == "PostCombo")
				postCombo = &audioTables[0].Methods[i];
		}
		CHECK(postEvent2D != nullptr);
		CHECK(postEvent2D->ParamCount == 6);
		CHECK(std::string(postEvent2D->Params[0].Name) == "eventId");
		CHECK(std::string(postEvent2D->Params[1].Name) == "screenX");
		CHECK(std::string(postEvent2D->Params[2].Name) == "screenY");
		CHECK(std::string(postEvent2D->Params[3].Name) == "volume");
		CHECK(std::string(postEvent2D->Params[4].Name) == "pitch");
		CHECK(std::string(postEvent2D->Params[5].Name) == "loop");

		CHECK(postCombo != nullptr);
		CHECK(postCombo->ParamCount == 5);
		CHECK(std::string(postCombo->Params[0].Name) == "eventId");
		CHECK(std::string(postCombo->Params[1].Name) == "comboGroup");
		CHECK(std::string(postCombo->Params[2].Name) == "screenX");
		CHECK(std::string(postCombo->Params[3].Name) == "screenY");
		CHECK(std::string(postCombo->Params[4].Name) == "volume");
	}

	void AudioServiceBindingsExpose3DSpatialAndDspClock()
	{
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		CHECK(audioTables != nullptr);
		CHECK(serviceCount == 2);
		CHECK(std::string(audioTables[0].Name) == "Audio");

		const ScriptServiceMethod* setVolumetric = nullptr;
		const ScriptServiceMethod* setVelocity = nullptr;
		const ScriptServiceMethod* setOcclusion = nullptr;
		const ScriptServiceMethod* getDspTime = nullptr;

		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			const std::string name = audioTables[0].Methods[i].Name;
			if (name == "SetVoiceVolumetricRadius")
				setVolumetric = &audioTables[0].Methods[i];
			else if (name == "SetVoiceVelocity")
				setVelocity = &audioTables[0].Methods[i];
			else if (name == "SetVoiceOcclusion")
				setOcclusion = &audioTables[0].Methods[i];
			else if (name == "GetDspTime")
				getDspTime = &audioTables[0].Methods[i];
		}

		CHECK(setVolumetric != nullptr);
		CHECK(setVolumetric->ParamCount == 2);
		CHECK(std::string(setVolumetric->Params[0].Name) == "voiceHandle");
		CHECK(std::string(setVolumetric->Params[1].Name) == "radius");

		CHECK(setVelocity != nullptr);
		CHECK(setVelocity->ParamCount == 4);
		CHECK(std::string(setVelocity->Params[0].Name) == "voiceHandle");
		CHECK(std::string(setVelocity->Params[1].Name) == "vx");
		CHECK(std::string(setVelocity->Params[2].Name) == "vy");
		CHECK(std::string(setVelocity->Params[3].Name) == "vz");

		CHECK(setOcclusion != nullptr);
		CHECK(setOcclusion->ParamCount == 2);
		CHECK(std::string(setOcclusion->Params[0].Name) == "voiceHandle");
		CHECK(std::string(setOcclusion->Params[1].Name) == "occlusion");

		CHECK(getDspTime != nullptr);
		CHECK(getDspTime->ParamCount == 0);
		CHECK(std::string(getDspTime->ReturnType) == "number");
	}

	void AudioServiceBindingsExposeRhythmFftAndAiStimulus()
	{
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		CHECK(audioTables != nullptr);
		CHECK(serviceCount == 2);
		CHECK(std::string(audioTables[0].Name) == "Audio");

		const ScriptServiceMethod* getSpectrum = nullptr;
		const ScriptServiceMethod* isBeat = nullptr;
		const ScriptServiceMethod* broadcastStimulus = nullptr;
		const ScriptServiceMethod* getProfilerStats = nullptr;

		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			const std::string name = audioTables[0].Methods[i].Name;
			if (name == "GetSpectrum")
				getSpectrum = &audioTables[0].Methods[i];
			else if (name == "IsBeat")
				isBeat = &audioTables[0].Methods[i];
			else if (name == "BroadcastAiStimulus")
				broadcastStimulus = &audioTables[0].Methods[i];
			else if (name == "GetProfilerStats")
				getProfilerStats = &audioTables[0].Methods[i];
		}

		CHECK(getSpectrum != nullptr);
		CHECK(getSpectrum->ParamCount == 1);
		CHECK(std::string(getSpectrum->Params[0].Name) == "bandCount");
		CHECK(!getSpectrum->Params[0].Required);
		CHECK(std::string(getSpectrum->ReturnType) == "table");

		CHECK(isBeat != nullptr);
		CHECK(isBeat->ParamCount == 0);
		CHECK(std::string(isBeat->ReturnType) == "boolean");

		CHECK(broadcastStimulus != nullptr);
		CHECK(broadcastStimulus->ParamCount == 6);
		CHECK(std::string(broadcastStimulus->Params[0].Name) == "x");
		CHECK(std::string(broadcastStimulus->Params[1].Name) == "y");
		CHECK(std::string(broadcastStimulus->Params[2].Name) == "z");
		CHECK(std::string(broadcastStimulus->Params[3].Name) == "radius");
		CHECK(std::string(broadcastStimulus->Params[4].Name) == "loudness");
		CHECK(std::string(broadcastStimulus->Params[5].Name) == "tag");
		CHECK(std::string(broadcastStimulus->ReturnType) == "");

		CHECK(getProfilerStats != nullptr);
		CHECK(getProfilerStats->ParamCount == 0);
		CHECK(std::string(getProfilerStats->ReturnType) == "table");
	}

	void AudioBroadcastAiStimulusRecordsCorrectly()
	{
		ClearRecentAiStimuli();
		CHECK(GetRecentAiStimuli().empty());

		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		const ScriptServiceMethod* broadcastMethod = nullptr;
		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			if (std::string(audioTables[0].Methods[i].Name) == "BroadcastAiStimulus")
			{
				broadcastMethod = &audioTables[0].Methods[i];
				break;
			}
		}
		CHECK(broadcastMethod != nullptr);

		const ScriptValue args[] = {
			ScriptValue::Number(10.5),
			ScriptValue::Number(2.0),
			ScriptValue::Number(-15.0),
			ScriptValue::Number(25.0),
			ScriptValue::Number(0.85),
			ScriptValue::String("gunshot")
		};
		ScriptValue result = broadcastMethod->Function(args, 6);
		CHECK(result.IsNil());

		auto stimuli = GetRecentAiStimuli();
		CHECK(stimuli.size() == 1);
		CHECK(std::abs(stimuli[0].position.x - 10.5f) < 0.001f);
		CHECK(std::abs(stimuli[0].position.y - 2.0f) < 0.001f);
		CHECK(std::abs(stimuli[0].position.z - (-15.0f)) < 0.001f);
		CHECK(std::abs(stimuli[0].radius - 25.0f) < 0.001f);
		CHECK(std::abs(stimuli[0].loudness - 0.85f) < 0.001f);
		CHECK(stimuli[0].tag == "gunshot");

		ClearRecentAiStimuli();
		CHECK(GetRecentAiStimuli().empty());
	}

	void AudioIsBeatReturnsBoolean()
	{
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		const ScriptServiceMethod* isBeatMethod = nullptr;
		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			if (std::string(audioTables[0].Methods[i].Name) == "IsBeat")
			{
				isBeatMethod = &audioTables[0].Methods[i];
				break;
			}
		}
		CHECK(isBeatMethod != nullptr);
		ScriptValue result = isBeatMethod->Function(nullptr, 0);
		CHECK(result.IsBoolean());
	}

	void AudioServiceBindingsExposeRtpcAndFootstep()
	{
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		CHECK(audioTables != nullptr);
		CHECK(serviceCount == 2);
		CHECK(std::string(audioTables[0].Name) == "Audio");

		const ScriptServiceMethod* setParameter = nullptr;
		const ScriptServiceMethod* setVoiceParameter = nullptr;
		const ScriptServiceMethod* getParameter = nullptr;
		const ScriptServiceMethod* playFootstep = nullptr;

		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			const std::string name = audioTables[0].Methods[i].Name;
			if (name == "SetParameter")
				setParameter = &audioTables[0].Methods[i];
			else if (name == "SetVoiceParameter")
				setVoiceParameter = &audioTables[0].Methods[i];
			else if (name == "GetParameter")
				getParameter = &audioTables[0].Methods[i];
			else if (name == "PlayFootstep")
				playFootstep = &audioTables[0].Methods[i];
		}

		CHECK(setParameter != nullptr);
		CHECK(setParameter->ParamCount == 2);
		CHECK(std::string(setParameter->Params[0].Name) == "name");
		CHECK(std::string(setParameter->Params[1].Name) == "value");
		CHECK(std::string(setParameter->ReturnType) == "");

		CHECK(setVoiceParameter != nullptr);
		CHECK(setVoiceParameter->ParamCount == 3);
		CHECK(std::string(setVoiceParameter->Params[0].Name) == "voiceHandle");
		CHECK(std::string(setVoiceParameter->Params[1].Name) == "name");
		CHECK(std::string(setVoiceParameter->Params[2].Name) == "value");
		CHECK(std::string(setVoiceParameter->ReturnType) == "");

		CHECK(getParameter != nullptr);
		CHECK(getParameter->ParamCount == 1);
		CHECK(std::string(getParameter->Params[0].Name) == "name");
		CHECK(std::string(getParameter->ReturnType) == "number");

		CHECK(playFootstep != nullptr);
		CHECK(playFootstep->ParamCount == 4);
		CHECK(std::string(playFootstep->Params[0].Name) == "surface");
		CHECK(playFootstep->Params[0].Required);
		CHECK(std::string(playFootstep->Params[1].Name) == "x");
		CHECK(!playFootstep->Params[1].Required);
		CHECK(std::string(playFootstep->Params[2].Name) == "y");
		CHECK(!playFootstep->Params[2].Required);
		CHECK(std::string(playFootstep->Params[3].Name) == "z");
		CHECK(!playFootstep->Params[3].Required);
		CHECK(std::string(playFootstep->ReturnType) == "number");
	}

	void AudioRtpcAndFootstepFunctionality()
	{
		ClearAudioParameters();
		CHECK(std::abs(GetAudioParameter("RainIntensity") - 0.0f) < 0.001f);

		std::size_t serviceCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&serviceCount);
		const ScriptServiceMethod* setParamMethod = nullptr;
		const ScriptServiceMethod* getParamMethod = nullptr;
		const ScriptServiceMethod* setVoiceParamMethod = nullptr;
		const ScriptServiceMethod* playFootstepMethod = nullptr;

		for (std::size_t i = 0; i < audioTables[0].MethodCount; ++i)
		{
			const std::string name = audioTables[0].Methods[i].Name;
			if (name == "SetParameter")
				setParamMethod = &audioTables[0].Methods[i];
			else if (name == "GetParameter")
				getParamMethod = &audioTables[0].Methods[i];
			else if (name == "SetVoiceParameter")
				setVoiceParamMethod = &audioTables[0].Methods[i];
			else if (name == "PlayFootstep")
				playFootstepMethod = &audioTables[0].Methods[i];
		}

		CHECK(setParamMethod != nullptr);
		CHECK(getParamMethod != nullptr);
		CHECK(setVoiceParamMethod != nullptr);
		CHECK(playFootstepMethod != nullptr);

		// Test SetParameter & GetParameter via script binding function
		const ScriptValue setArgs[] = {
			ScriptValue::String("RainIntensity"),
			ScriptValue::Number(0.75)
		};
		ScriptValue setRes = setParamMethod->Function(setArgs, 2);
		CHECK(setRes.IsNil());

		const ScriptValue getArgs[] = {
			ScriptValue::String("RainIntensity")
		};
		ScriptValue getRes = getParamMethod->Function(getArgs, 1);
		CHECK(getRes.IsNumber());
		double paramVal = 0.0;
		CHECK(getRes.AsNumber(&paramVal));
		CHECK(std::abs(paramVal - 0.75) < 0.001);

		// Direct C++ API verification
		CHECK(std::abs(GetAudioParameter("RainIntensity") - 0.75f) < 0.001f);

		// Test SetVoiceParameter
		const ScriptValue voiceArgs[] = {
			ScriptValue::Number(1001.0),
			ScriptValue::String("Cutoff"),
			ScriptValue::Number(1200.0)
		};
		ScriptValue voiceRes = setVoiceParamMethod->Function(voiceArgs, 3);
		CHECK(voiceRes.IsNil());
		CHECK(std::abs(GetVoiceAudioParameter(1001, "Cutoff") - 1200.0f) < 0.001f);

		// Test PlayFootstep with surface materials Grass, Stone, Wood
		const ScriptValue stepGrass[] = {
			ScriptValue::String("Grass"),
			ScriptValue::Number(1.0),
			ScriptValue::Number(0.0),
			ScriptValue::Number(2.0)
		};
		ScriptValue grassRes = playFootstepMethod->Function(stepGrass, 4);
		CHECK(grassRes.IsNumber());

		const ScriptValue stepStone[] = {
			ScriptValue::String("Stone")
		};
		ScriptValue stoneRes = playFootstepMethod->Function(stepStone, 1);
		CHECK(stoneRes.IsNumber());

		const ScriptValue stepWood[] = {
			ScriptValue::String("Wood"),
			ScriptValue::Number(5.0),
			ScriptValue::Number(1.0)
		};
		ScriptValue woodRes = playFootstepMethod->Function(stepWood, 3);
		CHECK(woodRes.IsNumber());

		ClearAudioParameters();
		CHECK(std::abs(GetAudioParameter("RainIntensity") - 0.0f) < 0.001f);
		CHECK(std::abs(GetVoiceAudioParameter(1001, "Cutoff") - 0.0f) < 0.001f);
	}

	void AnimGraphAndMotionMatchingLuauBindingsWork()
	{
		std::size_t count = 0;
		const ScriptServiceBinding* bindings = GameplayCoreServiceBindings(&count);
		const ScriptServiceBinding* animSvc = nullptr;
		const ScriptServiceBinding* mmSvc = nullptr;
		for (std::size_t i = 0; i < count; ++i)
		{
			if (std::string(bindings[i].Name) == "AnimGraph") animSvc = &bindings[i];
			if (std::string(bindings[i].Name) == "MotionMatching") mmSvc = &bindings[i];
		}
		CHECK(animSvc != nullptr && animSvc->MethodCount >= 5u);
		CHECK(mmSvc != nullptr && mmSvc->MethodCount >= 2u);

		auto findMethod = [](const ScriptServiceBinding* svc, const char* name) -> const ScriptServiceMethod*
		{
			for (std::size_t i = 0; i < svc->MethodCount; ++i)
				if (std::string(svc->Methods[i].Name) == name) return &svc->Methods[i];
			return nullptr;
		};
		const ScriptServiceMethod* setVel = findMethod(mmSvc, "SetDesiredVelocity");
		const ScriptServiceMethod* getState = findMethod(mmSvc, "GetState");
		const ScriptServiceMethod* playMontage = findMethod(animSvc, "PlayMontage");
		const ScriptServiceMethod* isMontage = findMethod(animSvc, "IsMontagePlaying");
		CHECK(setVel && getState && playMontage && isMontage);

		Scene scene(TestContext());
		ScriptEngine::SetActiveScene(&scene);
		Entity ent = Entity::CreateEntity(&scene, "LuauMMTest");
		ent.AddComponent<TransformComponent>();
		ent.AddComponent<MotionMatchingComponent>();
		const double entNum = static_cast<double>(static_cast<uint32_t>(static_cast<entt::entity>(ent)));

		const ScriptValue args[5] = {
			ScriptValue::Number(entNum), ScriptValue::Number(1.2), ScriptValue::Number(0.0),
			ScriptValue::Number(3.4), ScriptValue::Number(45.0)
		};
		bool ok = false;
		CHECK(setVel->Function(args, 5).AsBool(&ok) && ok);
		const auto& liveMm = scene.GetRegistry().get<MotionMatchingComponent>(ent);
		CHECK(std::abs(liveMm.DesiredVelocity.x - 1.2f) < 1e-4f);
		CHECK(std::abs(liveMm.DesiredVelocity.z - 3.4f) < 1e-4f);
		CHECK(std::abs(liveMm.DesiredFacingDeg - 45.0f) < 1e-4f);
		ScriptEngine::SetActiveScene(nullptr);
	}

	int RunAll()
	{
		const std::pair<const char*, void(*)()> tests[] = {
			{ "Audio service descriptors expose 2D screen panning and combo escalation", AudioServiceBindingsExpose2DAndCombo },
			{ "Audio service descriptors expose 3D spatial parameters and DSP clock", AudioServiceBindingsExpose3DSpatialAndDspClock },
			{ "Audio service descriptors expose rhythm beat, FFT spectrum, AI stimulus, and profiler", AudioServiceBindingsExposeRhythmFftAndAiStimulus },
			{ "Audio BroadcastAiStimulus records acoustic stimuli with tag and coordinates", AudioBroadcastAiStimulusRecordsCorrectly },
			{ "Audio IsBeat returns valid boolean state", AudioIsBeatReturnsBoolean },
			{ "Audio service descriptors expose RTPC parameter control and surface footstep", AudioServiceBindingsExposeRtpcAndFootstep },
			{ "Audio SetParameter, GetParameter, SetVoiceParameter, and PlayFootstep execute correctly", AudioRtpcAndFootstepFunctionality },
			{ "Luau conflict keeps local and external versions and rechecks compared bytes", ScriptDraftRejectsExternalMutation },
			{ "ResolveScriptDiskPath hits a real disk file", ResolveDiskPathHitsRealFile },
			{ "ResolveScriptDiskPath rejects invalid logical paths", ResolveDiskPathRejectsInvalidPaths },
			{ "ResolveScriptDiskPath rejects a missing file", ResolveDiskPathRejectsMissingFile },
			{ "ResolveScriptDiskPath rejects package-sourced scripts", ResolveDiskPathRejectsPackageSource },
			{ "LSP scaffold is created if missing and never overwritten", ScaffoldCreateIfMissing },
			{ "committed WorldEngineAPI.luau matches the editor renderer", CommittedStubMatchesEditorRendering },
			{ "AnimGraph & MotionMatching Luau service bindings execute on real Scene entity", AnimGraphAndMotionMatchingLuauBindingsWork },
			{ "CheckLuauSyntax flags the error line", LuauSyntaxFlagsErrors },
			{ "FormatLuauSource reindents/trims but keeps long strings", LuauFormatterReindentsAndTrims },
			{ "WuiTextBuffer::ReplaceAll is a single undo step", ReplaceAllIsSingleUndo },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try
			{
				test();
				std::printf("[PASS] %s\n", name);
			}
			catch (const std::exception& error)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what());
			}
			catch (...)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name);
			}
		}
		return failures;
	}
}

int main(int argc, char** argv)
{
	try
	{
		World::Paths::SetAssetRootOverride(WLD_TEST_ASSETPATH);
		World::Log::Init();
		World::ScriptEngine::Init();
		bool writeStub = false;
		for (int index = 1; index < argc; ++index)
		{
			const std::string argument = argv[index] ? argv[index] : "";
			if (argument == "--write-stub")
				writeStub = true;
		}
		const int failures = writeStub ? WriteCommittedStub() : RunAll();
		World::ScriptEngine::Shutdown();
		if (failures == 0)
		{
			if (!writeStub)
				std::printf("World.ScriptWorkflow: all checks passed\n");
			return 0;
		}
		std::fprintf(stderr, "World.ScriptWorkflow: %d group(s) failed\n", failures);
		return 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "Test setup failed: %s\n", error.what());
		if (World::ScriptEngine::IsInitialized())
			World::ScriptEngine::Shutdown();
		return 1;
	}
	catch (...)
	{
		std::fprintf(stderr, "Test setup failed: unknown exception\n");
		if (World::ScriptEngine::IsInitialized())
			World::ScriptEngine::Shutdown();
		return 1;
	}
}
