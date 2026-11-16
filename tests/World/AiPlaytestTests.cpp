#include "World/Ai/PlaytestRunner.h"
#include "World/Scene/Scene.h"
#include "World/Core/WorldContext.h"
#include "World/Core/WorldContext.h"
#include "World/Ai/ProjectPackager.h"
#include "World/Ai/CommandRegistry.h"
#include "World/WUI/WuiJson.h"
#include "World/Scene/Components.h"
#include "World/Core/Input.h"
#include "World/Core/KeyCodes.h"
#include "World/Script/Runtime/ScriptEngine.h" 

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#define CHECK(expr) \
	do { \
		if (!(expr)) { \
			std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
			std::exit(1); \
		} \
	} while (false)

namespace fs = std::filesystem;

int main()
{
	using namespace World;
	using namespace World::Ai;
	using namespace World::Wui;

	std::printf("Running WorldAiPlaytestTests...\n");

	auto& registry = CommandRegistry::Get();

	{
		CHECK(registry.HasCommand("playtest.run"));
		CHECK(registry.HasCommand("build.package"));

		const auto* descPlay = registry.GetDescriptor("playtest.run");
		CHECK(descPlay != nullptr && descPlay->effect == CommandEffect::Exec);

		const auto* descPkg = registry.GetDescriptor("build.package");
		CHECK(descPkg != nullptr && descPkg->effect == CommandEffect::Exec);
	}

	{
		std::string result;
		std::string error;
		std::map<std::string, std::string> args = {
			{"frames", "15"},
			{"dt", "0.016666"}
		};
		CHECK(registry.Dispatch("playtest.run", args, result, error));
		CHECK(!result.empty());

		auto json = JsonValue::Parse(result, nullptr);
		CHECK(json.has_value());
		const auto* passVal = json->Find("pass");
		CHECK(passVal && passVal->AsBool());

		const auto* framesVal = json->Find("frames_simulated");
		CHECK(framesVal && framesVal->AsNumber() == 15.0);

		const auto* perfObj = json->Find("perf");
		CHECK(perfObj && perfObj->type == JsonValue::Type::Object);
		CHECK(perfObj->Find("simulated_fps") != nullptr);
	}

	{
		WorldContext context;
		Scene testScene(context);
		const entt::entity e = testScene.GetRegistry().create(); testScene.GetRegistry().emplace<TagComponent>(e, "Player");
		(void)e;

		PlaytestConfig cfg;
		cfg.frames = 5;
		cfg.asserts = { "entity_count > 0", "entity:Player exists" };

		PlaytestResult rPass = PlaytestRunner::Run(cfg, &testScene);
		CHECK(rPass.pass);
		CHECK(rPass.failures.empty());

		cfg.asserts.push_back("entity:NonExistentBoss exists");
		PlaytestResult rFail = PlaytestRunner::Run(cfg, &testScene);
		CHECK(!rFail.pass);
		CHECK(!rFail.failures.empty());
		CHECK(rFail.failures[0].find("NonExistentBoss") != std::string::npos);
	}

	{
		WorldContext context;
		Scene testScene(context);

		PlaytestConfig cfg;
		cfg.frames = 4;
		cfg.inputs = {
			{ 1, "key_down", "Space", 0.0f, 0.0f },
			{ 3, "key_up", "Space", 0.0f, 0.0f },
			{ 1, "key_down", "R", 0.0f, 0.0f },
			{ 3, "key_up", "R", 0.0f, 0.0f }
		};

		int pressedCount = 0;
		int justPressedCount = 0;
		int justReleasedCount = 0;
		int skippedFrameJustPressedCount = 0;
		int tickIndex = 0;

		testScene.RegisterFrameSystem({
			"InputTestSystem",
			false,
			[&](Timestep)
			{
				++tickIndex;
				if (Input::IsKeyPressed(KeyCodes::Space))
					pressedCount++;
				if (Input::IsKeyJustPressed(KeyCodes::Space))
					justPressedCount++;
				if (Input::IsKeyJustReleased(KeyCodes::Space))
					justReleasedCount++;
				// Skip querying Space on frame 1 (like short-circuit `or`), then query on frame 2 while held.
				if (tickIndex >= 3 && Input::IsKeyJustPressed(KeyCodes::R))
					skippedFrameJustPressedCount++;
			}
		});

		PlaytestResult r = PlaytestRunner::Run(cfg, &testScene);
		CHECK(r.pass);
		CHECK(pressedCount == 2);
		CHECK(justPressedCount == 1);
		CHECK(justReleasedCount == 1);
		CHECK(skippedFrameJustPressedCount == 0);
	}

	{
		WorldContext context;
		Scene testScene(context);

		PlaytestConfig cfg;
		cfg.frames = 5;
		cfg.asserts = { "no_script_errors" };

		testScene.RegisterFrameSystem({
			"FailingScriptSystem",
			false,
			[&](Timestep)
			{
				ScriptEngine::RecordScriptError("Simulated syntax error in test script");
			}
		});

		PlaytestResult r = PlaytestRunner::Run(cfg, &testScene);
		CHECK(!r.pass);
		CHECK(!r.failures.empty());
		CHECK(r.failures[0].find("Simulated syntax error") != std::string::npos);
	}

	{
		WorldContext context;
		Scene testScene(context);
		const entt::entity e = testScene.GetRegistry().create();
		testScene.GetRegistry().emplace<TagComponent>(e, "Hero");
		auto& hp = testScene.GetRegistry().emplace<HealthComponent>(e);
		hp.CurrentHealth = 60.0f;
		hp.MaxHealth = 80.0f;

		PlaytestConfig cfg;
		cfg.frames = 2;
		cfg.asserts = {
			"assert:HealthComponent.CurrentHealth < 80",
			"assert:Hero.HealthComponent.CurrentHealth >= 60",
			"assert:Hero.HealthComponent.CurrentHealth == 60"
		};

		PlaytestResult rPass = PlaytestRunner::Run(cfg, &testScene);
		CHECK(rPass.pass);
		CHECK(rPass.failures.empty());

		cfg.asserts.push_back("assert:Hero.HealthComponent.CurrentHealth < 50");
		PlaytestResult rFail = PlaytestRunner::Run(cfg, &testScene);
		CHECK(!rFail.pass);
		CHECK(!rFail.failures.empty());
		CHECK(rFail.failures[0].find("HealthComponent.CurrentHealth < 50") != std::string::npos);
	}

	{
		const fs::path tempProj = fs::current_path() / "build" / "tmp_test_packaging";
		std::error_code ec;
		fs::remove_all(tempProj, ec);
		fs::create_directories(tempProj / "assets" / "materials", ec);

		PackageConfig cfgFail;
		cfgFail.projectRoot = tempProj.string();
		auto resFail = ProjectPackager::Package(cfgFail);
		CHECK(!resFail.success);
		CHECK(!resFail.errors.empty());

		{
			std::ofstream f(tempProj / "project.we.yaml");
			f << "id: TestPackageProj\nname: TestPackageProj\nversion: 1.0.0\ncontent_root: assets\n";
		}
		{
			std::ofstream a(tempProj / "assets" / "materials" / "dummy.txt");
			a << "placeholder content for package test\n";
		}

		PackageConfig cfgOk;
		cfgOk.projectRoot = tempProj.string();
		cfgOk.profile = "debug";
		auto resOk = ProjectPackager::Package(cfgOk);
		CHECK(resOk.success);
		CHECK(resOk.errors.empty());
		CHECK(resOk.artifactsCount > 0);
		CHECK(resOk.totalSizeBytes > 0);
		CHECK(fs::exists(fs::u8path(resOk.outputDirectory) / "assets" / "materials" / "dummy.txt"));

		std::string result;
		std::string error;
		std::map<std::string, std::string> args = {
			{"root", tempProj.string()},
			{"profile", "shipping"}
		};
		CHECK(registry.Dispatch("build.package", args, result, error));
		auto jsonPkg = JsonValue::Parse(result, nullptr);
		CHECK(jsonPkg.has_value());
		CHECK(jsonPkg->Find("success") && jsonPkg->Find("success")->AsBool());

		fs::remove_all(tempProj, ec);
	}

	{
		WorldContext context;
		Scene scene(context);

		const entt::entity dummy = scene.GetRegistry().create();
		scene.GetRegistry().emplace<TagComponent>(dummy, "FakeBoss");
		scene.GetRegistry().emplace<SpriteComponent>(dummy);
		auto& tc = scene.GetRegistry().emplace<TransformComponent>(dummy);
		tc.Scale = glm::vec3(0.0f, 0.0f, 0.0f);

		PlaytestConfig cfgScale;
		cfgScale.frames = 10;
		auto resScale = PlaytestRunner::Run(cfgScale, &scene);
		CHECK(!resScale.pass);
		bool foundScaleError = false;
		for (const auto& f : resScale.failures) {
			if (f.find("degenerate zero scale") != std::string::npos) foundScaleError = true;
		}
		CHECK(foundScaleError);

		tc.Scale = glm::vec3(1.0f, 1.0f, 1.0f);

		const entt::entity pEnt = scene.GetRegistry().create();
		scene.GetRegistry().emplace<TagComponent>(pEnt, "char_hero");
		scene.GetRegistry().emplace<SpriteComponent>(pEnt);
		scene.GetRegistry().emplace<AudioListenerComponent>(pEnt);
		auto& pTc = scene.GetRegistry().emplace<TransformComponent>(pEnt);
		pTc.Location = glm::vec3(0.0f, 0.0f, 0.0f);
		pTc.Scale = glm::vec3(1.0f, 1.0f, 1.0f);

		PlaytestConfig cfgMove;
		cfgMove.frames = 30;
		for (int f = 0; f < 15; ++f) {
			PlaytestInputEvent inp;
			inp.frame = f;
			inp.type = "key_down";
			inp.key = "D";
			cfgMove.inputs.push_back(inp);
		}

		auto resMoveFail = PlaytestRunner::Run(cfgMove, &scene);
		CHECK(!resMoveFail.pass);
		bool foundStationaryError = false;
		for (const auto& f : resMoveFail.failures) {
			if (f.find("remained stationary") != std::string::npos) foundStationaryError = true;
		}
		CHECK(foundStationaryError);

		PlaytestConfig cfgExplicit;
		cfgExplicit.frames = 10;
		cfgExplicit.asserts.push_back("player_moved");
		auto resExplicit = PlaytestRunner::Run(cfgExplicit, &scene);
		CHECK(!resExplicit.pass);
	}

	std::printf("WorldAiPlaytestTests PASSED.\n");
	return 0;
}
