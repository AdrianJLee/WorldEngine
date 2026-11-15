//
//   AddSceneSystemsHook / RemoveSceneSystemsHook / RunSceneAttachHooks / RunSceneDetachHooks
//
//

#include "World/Core/WorldContext.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Scene.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

	std::string JoinSequence(const std::vector<std::string>& items)
	{
		std::string text = "[";
		for (std::size_t i = 0; i < items.size(); ++i)
		{
			if (i != 0)
				text += ", ";
			text += items[i];
		}
		text += "]";
		return text;
	}

	void CheckSequence(const std::vector<std::string>& actual, const std::vector<std::string>& expected, int line)
	{
		if (actual == expected)
			return;
		throw std::runtime_error("line " + std::to_string(line) + ": hook call order mismatch; expected " +
			JoinSequence(expected) + " but got " + JoinSequence(actual));
	}
#define CHECK_SEQUENCE(actual, expected) CheckSequence((actual), (expected), __LINE__)

	class ProbeSystem : public ISystem
	{
	public:
		static constexpr const char* kName = "WorldProjectSystemsHookProbeSystem";

		std::string_view Name() const override { return kName; }
		void Update(Scene&, Timestep) override {}
	};

	int g_TimingAttachCalls = 0;
	int g_TimingDetachCalls = 0;
	bool g_BuiltinFrameSystemsReadyAtAttach = false;

	void TimingAttach(Scene& scene)
	{
		++g_TimingAttachCalls;
		g_BuiltinFrameSystemsReadyAtAttach = scene.HasFrameSystem("physics-2d") && scene.HasFrameSystem("camera-system");
		scene.RegisterSystem<ProbeSystem>();
		CHECK(scene.HasSystem<ProbeSystem>());
	}

	void TimingDetach(Scene& scene)
	{
		++g_TimingDetachCalls;
		CHECK(scene.UnregisterSystem<ProbeSystem>());
		CHECK(!scene.HasSystem<ProbeSystem>());
	}

	std::vector<std::string> g_OrderLog;

	void OrderAttachA(Scene&) { g_OrderLog.emplace_back("attach:A"); }
	void OrderAttachB(Scene&) { g_OrderLog.emplace_back("attach:B"); }
	void OrderDetachA(Scene&) { g_OrderLog.emplace_back("detach:A"); }
	void OrderDetachB(Scene&) { g_OrderLog.emplace_back("detach:B"); }

	int g_IdempotentAttachCalls = 0;
	int g_IdempotentDetachCalls = 0;

	void IdempotentAttach(Scene&) { ++g_IdempotentAttachCalls; }
	void IdempotentDetach(Scene&) { ++g_IdempotentDetachCalls; }

	int g_KeptAttachCalls = 0;
	int g_KeptDetachCalls = 0;
	int g_RemovedAttachCalls = 0;
	int g_RemovedDetachCalls = 0;

	void KeptAttach(Scene&) { ++g_KeptAttachCalls; }
	void KeptDetach(Scene&) { ++g_KeptDetachCalls; }
	void RemovedAttach(Scene&) { ++g_RemovedAttachCalls; }
	void RemovedDetach(Scene&) { ++g_RemovedDetachCalls; }
	void NeverRegisteredAttach(Scene&) { CHECK(false); }
	void NeverRegisteredDetach(Scene&) { CHECK(false); }
}

int main()
{
	try
	{
		using namespace World;

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		{
			WorldContext context;
			Scene scene(context);
			context.AddSceneSystemsHook(&TimingAttach, &TimingDetach);

			CHECK(g_TimingAttachCalls == 0);
			CHECK(g_TimingDetachCalls == 0);
			CHECK(!scene.HasFrameSystem(ProbeSystem::kName));
			CHECK(!scene.HasSystem<ProbeSystem>());

			scene.OnRuntimeStart();
			CHECK(g_TimingAttachCalls == 1);
			CHECK(g_TimingDetachCalls == 0);
			CHECK(g_BuiltinFrameSystemsReadyAtAttach);
			CHECK(scene.IsRunning());
			CHECK(scene.HasFrameSystem(ProbeSystem::kName));

			scene.OnRuntimeStart();
			CHECK(g_TimingAttachCalls == 1);

			scene.OnRuntimeStop();
			CHECK(g_TimingDetachCalls == 1);
			CHECK(!scene.HasFrameSystem(ProbeSystem::kName));
			CHECK(!scene.IsRunning());

			scene.OnRuntimeStop();
			CHECK(g_TimingDetachCalls == 1);
			CHECK(g_TimingAttachCalls == 1);
		}

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		{
			WorldContext context;
			Scene scene(context);

			g_OrderLog.clear();
			context.AddSceneSystemsHook(nullptr, nullptr);
			context.AddSceneSystemsHook(nullptr, &OrderDetachB);
			context.AddSceneSystemsHook(&OrderAttachA, &OrderDetachA);
			context.AddSceneSystemsHook(&OrderAttachB, &OrderDetachB);

			const std::vector<std::string> expectedAttach{ "attach:A", "attach:B" };
			const std::vector<std::string> expectedDetach{ "attach:A", "attach:B", "detach:B", "detach:A" };

			scene.OnRuntimeStart();
			CHECK_SEQUENCE(g_OrderLog, expectedAttach);

			scene.OnRuntimeStop();
			CHECK_SEQUENCE(g_OrderLog, expectedDetach);
		}

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		{
			WorldContext context;
			Scene scene(context);

			context.AddSceneSystemsHook(nullptr, nullptr);
			context.AddSceneSystemsHook(nullptr, &IdempotentDetach);
			context.AddSceneSystemsHook(&IdempotentAttach, &IdempotentDetach);
			context.AddSceneSystemsHook(&IdempotentAttach, &IdempotentDetach);

			scene.OnRuntimeStart();
			CHECK(g_IdempotentAttachCalls == 1);

			scene.OnRuntimeStop();
			CHECK(g_IdempotentDetachCalls == 1);
		}

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		{
			WorldContext context;
			Scene scene(context);

			context.AddSceneSystemsHook(&RemovedAttach, &RemovedDetach);
			context.AddSceneSystemsHook(&KeptAttach, &KeptDetach);
			context.RemoveSceneSystemsHook(&RemovedAttach, &RemovedDetach);
			context.RemoveSceneSystemsHook(&NeverRegisteredAttach, &NeverRegisteredDetach);

			scene.OnRuntimeStart();
			CHECK(g_RemovedAttachCalls == 0);
			CHECK(g_KeptAttachCalls == 1);

			scene.OnRuntimeStop();
			CHECK(g_RemovedDetachCalls == 0);
			CHECK(g_KeptDetachCalls == 1);
		}

		std::puts("[World.ProjectSystemsHook] All scene systems hook assertions passed.");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[World.ProjectSystemsHook] Test failed: %s\n", e.what());
		return 1;
	}
}
