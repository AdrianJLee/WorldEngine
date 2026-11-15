//
//
#include "World/Core/RuntimeContract.h"
#include "World/Core/WorldContext.h"
#include "World/Modules/WeModule.h"
#include "World/Scene/Scene.h"

#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

	const uint64_t kSceneSize = sizeof(World::Scene);
	const uint64_t kContextSize = sizeof(World::WorldContext);
	const uint64_t kSceneFp = World::Scene::LayoutFingerprint();
	const uint64_t kContextFp = World::WorldContext::LayoutFingerprint();
	const uint32_t kAbi = World::Modules::WE_MODULE_ABI_VERSION;
}

int main()
{
	try
	{
		CHECK(WE_RUNTIME_LAYOUT_MATCHES());

		CHECK(World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp, kContextFp, kAbi));

		CHECK(!World::RuntimeLayoutMatches(kSceneSize + 1, kContextSize, kSceneFp, kContextFp, kAbi));
		CHECK(!World::RuntimeLayoutMatches(kSceneSize - 1, kContextSize, kSceneFp, kContextFp, kAbi));
		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize + 1, kSceneFp, kContextFp, kAbi));

		CHECK(kSceneFp != 0);
		CHECK(kContextFp != 0);
		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp + 1, kContextFp, kAbi));
		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp, kContextFp + 1, kAbi));
		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp ^ 0x1ull, kContextFp, kAbi));

		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp + 1, kContextFp + 1, kAbi));
		CHECK(!World::RuntimeLayoutMatches(kSceneSize, kContextSize, kSceneFp, kContextFp, kAbi + 1));

		CHECK(World::Scene::LayoutFingerprint() == World::Scene::LayoutFingerprint());
		CHECK(World::WorldContext::LayoutFingerprint() == World::WorldContext::LayoutFingerprint());
		CHECK(kSceneFp != World::LayoutHash::kOffsetBasis);
		CHECK(kSceneFp != kContextFp);

		World::WorldContext context;
		World::Scene scene(context);
		CHECK(WE_RUNTIME_LAYOUT_MATCHES());
		CHECK(scene.GetWorldSettings().PhysicsDebug == false);
		CHECK(!scene.IsPhysics3DRunning());
		CHECK(scene.GetPhysics3DWorld() == nullptr);

		std::printf("[World.RuntimeContract] sizes: scene=%llu context=%llu | fingerprint: scene=%llu context=%llu\n",
			static_cast<unsigned long long>(kSceneSize), static_cast<unsigned long long>(kContextSize),
			static_cast<unsigned long long>(kSceneFp), static_cast<unsigned long long>(kContextFp));
		std::puts("[World.RuntimeContract] All runtime contract assertions passed.");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[World.RuntimeContract] Test failed: %s\n", e.what());
		return 1;
	}
}
