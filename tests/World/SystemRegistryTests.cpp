#include "World/Core/Thread/JobSystem.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"

#include <chrono>
#include <cstdio>
#include <atomic>
#include <thread>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)
}

int main()
{
	try
	{
		using namespace World::Gameplay;
		World::JobSystem::Init();
		CHECK(World::JobSystem::IsRunning());

		SystemRegistry registry;
		std::vector<std::string> log;

		{
			CHECK(!registry.Register({ "", SystemPhase::Update, false, {} }, [](World::Timestep) {}));
			CHECK(!registry.Register({ "bad", static_cast<SystemPhase>(99), false, {} }, [](World::Timestep) {}));
			CHECK(registry.Register({ "physics", SystemPhase::Fixed, true, {} },
				[&log](World::Timestep) { log.push_back("physics"); }));
			CHECK(!registry.Register({ "physics", SystemPhase::Fixed, true, {} }, [](World::Timestep) {}));
			CHECK(!registry.Register({ "self", SystemPhase::Fixed, false, { "self" } }, [](World::Timestep) {}));
			CHECK(registry.GetSystemCount() == 1);
			CHECK(!registry.GetLastError().empty());
		}

		{
			CHECK(registry.Register({ "pre", SystemPhase::PreFixed, false, {} },
				[&log](World::Timestep) { log.push_back("pre"); }));
			CHECK(registry.Register({ "ai", SystemPhase::Update, false, { "physics" } },
				[&log](World::Timestep) { log.push_back("ai"); }));
			CHECK(registry.Register({ "camera", SystemPhase::Late, false, {} },
				[&log](World::Timestep) { log.push_back("camera"); }));

			CHECK(registry.RunPhase(SystemPhase::PreFixed, World::Timestep(0.016f)) == 1);
			CHECK(registry.RunPhase(SystemPhase::Fixed, World::Timestep(0.016f)) == 1);
			CHECK(registry.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 1);
			CHECK(registry.RunPhase(SystemPhase::Late, World::Timestep(0.016f)) == 1);
			CHECK(registry.RunPhase(SystemPhase::PreRender, World::Timestep(0.016f)) == 0);

			const std::vector<std::string> expected { "pre", "physics", "ai", "camera" };
			CHECK(log == expected);
		}

		{
			SystemRegistry ordered;
			std::vector<std::string> order;
			CHECK(ordered.Register({ "second", SystemPhase::Update, false, { "first" } },
				[&order](World::Timestep) { order.push_back("second"); }));
			CHECK(ordered.Register({ "first", SystemPhase::Update, false, {} },
				[&order](World::Timestep) { order.push_back("first"); }));
			CHECK(ordered.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(order.size() == 2 && order[0] == "first" && order[1] == "second");
		}

		{
			CHECK(registry.RunPhase(SystemPhase::Late, World::Timestep(0.016f)) == 1);
			const auto& timings = registry.GetLastTimings();
			CHECK(timings.size() == 1);
			CHECK(timings[0].Name == "camera");
			CHECK(timings[0].Phase == SystemPhase::Late);
			CHECK(timings[0].Milliseconds >= 0.0);
			CHECK(registry.GetRunCount() == 5);
		}

		{
			CHECK(!registry.Unregister("physics"));
			CHECK(registry.Unregister("ai"));
			CHECK(registry.Unregister("physics"));
			CHECK(registry.GetSystemCount() == 2);
			registry.Clear();
			CHECK(registry.GetSystemCount() == 0);
		}

		{
			SystemRegistry jobs;
			std::chrono::steady_clock::time_point startA, endA, startB, endB;
			const auto slowWork = [] { std::this_thread::sleep_for(std::chrono::milliseconds(25)); };
			CHECK(jobs.Register({ "jobA", SystemPhase::Update, true, {} },
				[&](World::Timestep)
				{
					startA = std::chrono::steady_clock::now();
					slowWork();
					endA = std::chrono::steady_clock::now();
				}));
			CHECK(jobs.Register({ "jobB", SystemPhase::Update, true, {} },
				[&](World::Timestep)
				{
					startB = std::chrono::steady_clock::now();
					slowWork();
					endB = std::chrono::steady_clock::now();
				}));
			uint32_t ran = 0;
			double bestElapsedMs = 1.0e9;
			bool overlapped = false;
			for (int attempt = 0; attempt < 3; ++attempt)
			{
				const auto phaseStart = std::chrono::steady_clock::now();
				ran = jobs.RunPhase(SystemPhase::Update, World::Timestep(0.016f));
				const double elapsedMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - phaseStart).count();
				bestElapsedMs = elapsedMs < bestElapsedMs ? elapsedMs : bestElapsedMs;
				overlapped = overlapped || (startA < endB && startB < endA);
			}
			CHECK(ran == 2);
			CHECK(overlapped);
			CHECK(bestElapsedMs < 45.0);
			CHECK(jobs.GetLastTimings().size() == 2);
			std::printf("World.Systems: parallel phase best of 3 = %.2f ms (overlap=%s)\n",
				bestElapsedMs, overlapped ? "true" : "false");
		}
		{
			SystemRegistry throttled;
			int runCount = 0;
			float totalAccumulatedDt = 0.0f;
			SystemDesc desc;
			desc.Name = "throttled";
			desc.Phase = SystemPhase::Update;
			desc.Interval = 0.2f;
			CHECK(throttled.Register(desc, [&runCount, &totalAccumulatedDt](World::Timestep dt) {
				++runCount;
				totalAccumulatedDt += dt.GetSeconds();
			}));

			for (int step = 0; step < 20; ++step)
			{
				throttled.RunPhase(SystemPhase::Update, World::Timestep(0.05f));
			}
			CHECK(runCount == 5);
			CHECK(std::abs(totalAccumulatedDt - 1.0f) < 0.01f);
		}

		{
			SystemRegistry gated;
			bool allowRun = false;
			int executionCount = 0;
			SystemDesc desc;
			desc.Name = "gated";
			desc.Phase = SystemPhase::Update;
			desc.Condition = [&allowRun]() { return allowRun; };
			CHECK(gated.Register(desc, [&executionCount](World::Timestep) {
				++executionCount;
			}));

			CHECK(gated.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 0);
			CHECK(executionCount == 0);

			allowRun = true;
			CHECK(gated.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 1);
			CHECK(executionCount == 1);

			allowRun = false;
			CHECK(gated.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 0);
			CHECK(executionCount == 1);
		}


		const auto awaitOverlap = [](std::atomic<int>& inFlight)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
			while (inFlight.load(std::memory_order_acquire) < 2)
			{
				if (std::chrono::steady_clock::now() >= deadline)
					return false;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return true;
		};
		const auto probeOverlap = [&awaitOverlap](std::atomic<int>& inFlight, std::atomic<bool>& overlapped)
		{
			if (awaitOverlap(inFlight))
				overlapped.store(true);
		};

		{
			SystemRegistry dag;
			constexpr entt::id_type kShared = 100;
			constexpr entt::id_type kWriteA = 101;
			constexpr entt::id_type kWriteB = 102;
			std::atomic<int> active { 0 };
			std::atomic<bool> overlapped { false };

			SystemDesc a;
			a.Name = "decl-a";
			a.Phase = SystemPhase::Update;
			a.ParallelSafe = true;
			a.Reads = { kShared };
			a.Writes = { kWriteA };
			a.AccessDeclared = true;
			SystemDesc b;
			b.Name = "decl-b";
			b.Phase = SystemPhase::Update;
			b.ParallelSafe = true;
			b.Reads = { kShared };
			b.Writes = { kWriteB };
			b.AccessDeclared = true;

			int ranA = 0, ranB = 0;
			CHECK(dag.Register(a, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				++ranA;
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(dag.Register(b, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				++ranB;
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(dag.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(ranA == 1 && ranB == 1);
			CHECK(overlapped.load());
			CHECK(dag.GetLastTimings().size() == 2);
		}

		{
			SystemRegistry conflicting;
			constexpr entt::id_type kComponent = 200;
			std::atomic<int> active { 0 };
			std::atomic<bool> overlapped { false };
			std::vector<std::string> sequence;

			SystemDesc writer;
			writer.Name = "zzz-writer";
			writer.Phase = SystemPhase::Update;
			writer.ParallelSafe = true;
			writer.Writes = { kComponent };
			writer.AccessDeclared = true;
			SystemDesc reader;
			reader.Name = "aaa-reader";
			reader.Phase = SystemPhase::Update;
			reader.ParallelSafe = true;
			reader.Reads = { kComponent };
			reader.AccessDeclared = true;

			CHECK(conflicting.Register(writer, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				sequence.push_back("zzz-writer");
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(conflicting.Register(reader, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				sequence.push_back("aaa-reader");
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(conflicting.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(!overlapped.load());
			CHECK(sequence.size() == 2 && sequence[0] == "zzz-writer" && sequence[1] == "aaa-reader");
		}

		{
			SystemRegistry conservative;
			constexpr entt::id_type kComp = 300;
			std::atomic<int> active { 0 };
			std::atomic<bool> overlapped { false };

			SystemDesc declared;
			declared.Name = "declared";
			declared.Phase = SystemPhase::Update;
			declared.Reads = { kComp };
			declared.AccessDeclared = true;
			SystemDesc legacy;
			legacy.Name = "legacy-undeclared";
			legacy.Phase = SystemPhase::Update;

			CHECK(conservative.Register(declared, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(conservative.Register(legacy, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(conservative.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(!overlapped.load());
		}

		{
			constexpr entt::id_type kReadOnly = 400;

			SystemRegistry readRead;
			std::atomic<int> activeRR { 0 };
			std::atomic<bool> overlappedRR { false };
			SystemDesc r1;
			r1.Name = "read-1";
			r1.Phase = SystemPhase::Update;
			r1.ParallelSafe = true;
			r1.Reads = { kReadOnly };
			r1.AccessDeclared = true;
			SystemDesc r2 = r1;
			r2.Name = "read-2";
			CHECK(readRead.Register(r1, [&](World::Timestep)
			{
				activeRR.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(activeRR, overlappedRR);
				activeRR.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(readRead.Register(r2, [&](World::Timestep)
			{
				activeRR.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(activeRR, overlappedRR);
				activeRR.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(readRead.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(overlappedRR.load());

			SystemRegistry writeWrite;
			std::atomic<int> activeWW { 0 };
			std::atomic<bool> overlappedWW { false };
			SystemDesc w1;
			w1.Name = "write-1";
			w1.Phase = SystemPhase::Update;
			w1.ParallelSafe = true;
			w1.Writes = { kReadOnly };
			w1.AccessDeclared = true;
			SystemDesc w2 = w1;
			w2.Name = "write-2";
			CHECK(writeWrite.Register(w1, [&](World::Timestep)
			{
				activeWW.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(activeWW, overlappedWW);
				activeWW.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(writeWrite.Register(w2, [&](World::Timestep)
			{
				activeWW.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(activeWW, overlappedWW);
				activeWW.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(writeWrite.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(!overlappedWW.load());
		}

		{
			SystemRegistry permissionGuard;
			constexpr entt::id_type kOnlyA = 500;
			constexpr entt::id_type kOnlyB = 501;
			std::atomic<int> active { 0 };
			std::atomic<bool> overlapped { false };

			SystemDesc granted;
			granted.Name = "granted";
			granted.Phase = SystemPhase::Update;
			granted.ParallelSafe = true;
			granted.Writes = { kOnlyA };
			granted.AccessDeclared = true;
			SystemDesc mainThreadOnly;
			mainThreadOnly.Name = "main-thread-only";
			mainThreadOnly.Phase = SystemPhase::Update;
			mainThreadOnly.ParallelSafe = false;
			mainThreadOnly.Writes = { kOnlyB };
			mainThreadOnly.AccessDeclared = true;

			CHECK(permissionGuard.Register(granted, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(permissionGuard.Register(mainThreadOnly, [&](World::Timestep)
			{
				active.fetch_add(1, std::memory_order_acq_rel);
				probeOverlap(active, overlapped);
				active.fetch_sub(1, std::memory_order_acq_rel);
			}));
			CHECK(permissionGuard.RunPhase(SystemPhase::Update, World::Timestep(0.016f)) == 2);
			CHECK(!overlapped.load());
		}

		World::JobSystem::Shutdown();
		std::printf("World.Systems: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Systems FAILED: %s\n", error.what());
		return 1;
	}
}
