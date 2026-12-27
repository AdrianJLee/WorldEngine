#include "World/Ai/WriteGuard.h"
#include "World/Ai/ChangesetTracker.h"
#include "World/Ai/FingerprintValidator.h"
#include "World/Ai/CommandRegistry.h"
#include "World/WUI/WuiJson.h"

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
	using namespace World::Ai;
	using namespace World::Wui;

	std::printf("Running WorldAiWriteGuardTests...\n");

	{
		const std::string text = "hello";
		const std::string sha = FingerprintValidator::ComputeStringSha256(text);
		CHECK(sha == "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824");
	}

	const fs::path tempProj = fs::current_path() / "build" / "tmp_test_writeguard";
	std::error_code ec;
	fs::remove_all(tempProj, ec);
	fs::create_directories(tempProj / "assets" / "scripts", ec);
	fs::create_directories(tempProj / "design", ec);

	{
		auto& guard = WriteGuard::Get();
		std::string reason;

		CHECK(!guard.CanWrite("Engine/src/Core.cpp", tempProj.string(), nullptr, reason));
		CHECK(reason.find("Forbidden: Cannot write into protected engine source tree") != std::string::npos);

		CHECK(!guard.CanWrite("third_party/yaml/foo.cpp", tempProj.string(), nullptr, reason));
		CHECK(!guard.CanWrite("Editor/src/AiControl/bar.cpp", tempProj.string(), nullptr, reason));

		CHECK(!guard.CanWrite("../../outside.txt", tempProj.string(), nullptr, reason));

		WritePermission designerPerm;
		designerPerm.roleId = "designer";
		designerPerm.allowedGlobs = { "design/**", "assets/data/**" };

		CHECK(guard.CanWrite("design/gdd.md", tempProj.string(), &designerPerm, reason));

		CHECK(!guard.CanWrite("assets/scripts/player.luau", tempProj.string(), &designerPerm, reason));
		CHECK(reason.find("not in role's allowed globs") != std::string::npos);
	}

	{
		auto& guard = WriteGuard::Get();
		const fs::path testFile = tempProj / "design" / "audit_test.md";
		{
			std::ofstream f(testFile);
			f << "audit log test content\n";
		}

		CHECK(guard.RecordWrite(testFile.string(), tempProj.string(), "designer", "session_123"));

		const fs::path logFile = tempProj / ".we" / "ai" / "writes" / "session_123.jsonl";
		CHECK(fs::exists(logFile));

		std::ifstream log(logFile);
		std::string line;
		CHECK(std::getline(log, line));
		CHECK(line.find("\"role\":\"designer\"") != std::string::npos);
		CHECK(line.find("audit_test.md") != std::string::npos);
		CHECK(line.find("\"sha256\":") != std::string::npos);
	}

	{
		auto& tracker = ChangesetTracker::Get();
		tracker.Clear();

		const fs::path origFile = tempProj / "design" / "config.yaml";
		const std::string originalContent = "version: 1.0\nauthor: human\n";
		{
			std::ofstream f(origFile, std::ios::binary);
			f.write(originalContent.data(), originalContent.size());
		}

		const std::string csId = tracker.BeginChangeset(tempProj.string(), "designer", "Tweak config");
		CHECK(!csId.empty());

		std::string err;
		const std::string modifiedContent = "version: 2.0\nauthor: ai\n";
		CHECK(tracker.StageFileWrite(csId, tempProj.string(), "design/config.yaml", modifiedContent, err));

		const std::string newContent = "# New Feature\n";
		CHECK(tracker.StageFileWrite(csId, tempProj.string(), "design/new_feature.md", newContent, err));

		{
			std::ifstream f(origFile, std::ios::binary);
			std::string cur((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			CHECK(cur == modifiedContent);
		}
		CHECK(fs::exists(tempProj / "design" / "new_feature.md"));

		CHECK(tracker.RevertChangeset(csId, tempProj.string(), err));

		{
			std::ifstream f(origFile, std::ios::binary);
			std::string restored((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			CHECK(restored == originalContent);
		}

		CHECK(!fs::exists(tempProj / "design" / "new_feature.md"));
	}

	{
		auto& reg = CommandRegistry::Get();
		CHECK(reg.HasCommand("changeset.begin"));
		CHECK(reg.HasCommand("changeset.apply"));
		CHECK(reg.HasCommand("changeset.revert"));
		CHECK(reg.HasCommand("changeset.list"));

		std::string result;
		std::string error;
		std::map<std::string, std::string> args = {
			{"role", "artist"},
			{"desc", "Create sprite textures"},
			{"root", tempProj.string()}
		};
		CHECK(reg.Dispatch("changeset.begin", args, result, error));
		auto json = JsonValue::Parse(result, nullptr);
		CHECK(json.has_value());
		CHECK(json->Find("changeset_id") != nullptr);
	}

	{
		auto& guard = WriteGuard::Get();
		std::string reason;

		const WritePermission prodPerm = WriteGuard::GetDefaultPermissionForRole("producer");
		CHECK(prodPerm.roleId == "producer");
		CHECK(guard.CanWrite("design/gdd.md", tempProj.string(), &prodPerm, reason));
		CHECK(guard.CanWrite("assets/data/loot.json", tempProj.string(), &prodPerm, reason));
		CHECK(!guard.CanWrite("assets/scripts/systems/GameplaySystems.luau", tempProj.string(), &prodPerm, reason));
		CHECK(!guard.CanWrite("src/GameProject.cpp", tempProj.string(), &prodPerm, reason));
		CHECK(!guard.CanWrite("assets/ui/showcase_actions.wui", tempProj.string(), &prodPerm, reason));
		CHECK(!guard.CanWrite("assets/textures/ui/button.png", tempProj.string(), &prodPerm, reason));

		const WritePermission uiPerm = WriteGuard::GetDefaultPermissionForRole("ui_artist");
		CHECK(guard.CanWrite("assets/ui/showcase_actions.wui", tempProj.string(), &uiPerm, reason));
		CHECK(guard.CanWrite("assets/ui/showcase_actions.ui.luau", tempProj.string(), &uiPerm, reason));
		CHECK(guard.CanWrite("assets/textures/ui/generated/button.png", tempProj.string(), &uiPerm, reason));
		CHECK(guard.CanWrite("assets/textures/ui/generated/button.watlas", tempProj.string(), &uiPerm, reason));
		CHECK(!guard.CanWrite("assets/textures/ui_extra/button.png", tempProj.string(), &uiPerm, reason));
		CHECK(!guard.CanWrite("assets/ui/../scripts/Player.luau", tempProj.string(), &uiPerm, reason));
		CHECK(!guard.CanWrite("assets/levels/Test.wlevel", tempProj.string(), &uiPerm, reason));
		CHECK(!guard.CanWrite("src/GameProject.cpp", tempProj.string(), &uiPerm, reason));
		CHECK(!guard.CanWrite("project.we.yaml", tempProj.string(), &uiPerm, reason));

		const WritePermission artPerm = WriteGuard::GetDefaultPermissionForRole("2d_artist");
		CHECK(guard.CanWrite("assets/textures/sprites/hero.png", tempProj.string(), &artPerm, reason));
		CHECK(!guard.CanWrite("assets/scripts/Player.luau", tempProj.string(), &artPerm, reason));

		const WritePermission progPerm = WriteGuard::GetDefaultPermissionForRole("gameplay_programmer");
		CHECK(guard.CanWrite("assets/scripts/systems/GameplaySystems.luau", tempProj.string(), &progPerm, reason));
		CHECK(guard.CanWrite("src/GameProject.cpp", tempProj.string(), &progPerm, reason));

		auto& tracker = ChangesetTracker::Get();
		tracker.Clear();
		const std::string prodCsId = tracker.BeginChangeset(tempProj.string(), "producer", "Producer attempt code fix");
		std::string csError;
		CHECK(!tracker.StageFileWrite(prodCsId, tempProj.string(), "assets/scripts/GameplaySystems.luau", "-- cheat code\n", csError));
		CHECK(csError.find("Forbidden") != std::string::npos);

		const std::string progCsId = tracker.BeginChangeset(tempProj.string(), "gameplay_programmer", "Programmer legit fix");
		CHECK(tracker.StageFileWrite(progCsId, tempProj.string(), "assets/scripts/GameplaySystems.luau", "-- legit code\n", csError));
	}

	fs::remove_all(tempProj, ec);

	std::printf("WorldAiWriteGuardTests PASSED.\n");
	return 0;
}
