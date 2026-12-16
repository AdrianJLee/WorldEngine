#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Thread/JobQueue.h"
#include "World/Renderer/Renderer2D.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct AccumulateJob
	{
		std::atomic<int>* Executed = nullptr;
		std::atomic<long long>* Sum = nullptr;
		int Value = 0;

		void operator()() const
		{
			Executed->fetch_add(1, std::memory_order_relaxed);
			Sum->fetch_add(Value, std::memory_order_relaxed);
		}
	};

}

int main()
{
	try
	{
		World::JobSystem::Init();
		CHECK(World::JobSystem::IsRunning());
		CHECK(World::JobSystem::WorkerCount() >= 1);

		{
			constexpr int kJobs = 4096;
			World::JobCounter counter;
			std::atomic<int> executed { 0 };
			std::atomic<long long> sum { 0 };
			for (int i = 1; i <= kJobs; ++i)
			{
				AccumulateJob payload { &executed, &sum, i };
				World::JobDecl job;
				job.Emplace(payload);
				job.Entry = [](void* data) { (*static_cast<AccumulateJob*>(data))(); };
				job.Counter = &counter;
				World::JobSystem::Kick(std::move(job));
			}
			World::JobSystem::Wait(&counter);
			CHECK(executed.load() == kJobs);
			const long long expected = static_cast<long long>(kJobs) * (kJobs + 1) / 2;
			CHECK(sum.load() == expected);
		}

		{
			constexpr uint32_t kCount = 1u << 20;
			std::atomic<long long> sum { 0 };
			World::JobSystem::ParallelFor(kCount, 4096, [&sum](uint32_t index)
			{
				sum.fetch_add(index, std::memory_order_relaxed);
			});
			const long long expected = static_cast<long long>(kCount) * (kCount - 1) / 2;
			CHECK(sum.load() == expected);
		}

		{
			World::JobCounter outerCounter;
			World::JobCounter innerCounter;
			std::atomic<int> innerExecuted { 0 };
			std::atomic<long long> innerSum { 0 };

			struct OuterJob
			{
				World::JobCounter* Inner;
				std::atomic<int>* InnerExecuted;
				std::atomic<long long>* InnerSum;
			};
			OuterJob outer { &innerCounter, &innerExecuted, &innerSum };

			World::JobDecl job;
			job.Emplace(outer);
			job.Entry = [](void* data)
			{
				auto* payload = static_cast<OuterJob*>(data);
				constexpr int kInnerJobs = 64;
				for (int i = 1; i <= kInnerJobs; ++i)
				{
					AccumulateJob innerPayload { payload->InnerExecuted, payload->InnerSum, i };
					World::JobDecl innerJob;
					innerJob.Emplace(innerPayload);
					innerJob.Entry = [](void* innerData) { (*static_cast<AccumulateJob*>(innerData))(); };
					innerJob.Counter = payload->Inner;
					World::JobSystem::Kick(std::move(innerJob));
				}
				World::JobSystem::Wait(payload->Inner);
			};
			job.Counter = &outerCounter;
			World::JobSystem::Kick(std::move(job));
			World::JobSystem::Wait(&outerCounter);
			CHECK(innerExecuted.load() == 64);
			CHECK(innerSum.load() == 64 * 65 / 2);
		}

		{
			constexpr int kJobs = 4096;
			World::JobCounter counter;
			counter.Cancel();
			std::atomic<int> executed { 0 };
			std::atomic<long long> sum { 0 };
			for (int i = 1; i <= kJobs; ++i)
			{
				AccumulateJob payload { &executed, &sum, i };
				World::JobDecl job;
				job.Emplace(payload);
				job.Entry = [](void* data) { (*static_cast<AccumulateJob*>(data))(); };
				job.Counter = &counter;
				World::JobSystem::Kick(std::move(job));
			}
			World::JobSystem::Wait(&counter);
			CHECK(counter.IsComplete());
			CHECK(executed.load() == 0);
			CHECK(sum.load() == 0);
		}

		{
			constexpr int kJobs = 200000;
			World::JobCounter counter;
			std::atomic<int> executed { 0 };
			std::atomic<long long> sum { 0 };
			for (int i = 0; i < kJobs; ++i)
			{
				AccumulateJob payload { &executed, &sum, 1 };
				World::JobDecl job;
				job.Emplace(payload);
				job.Entry = [](void* data) { (*static_cast<AccumulateJob*>(data))(); };
				job.Counter = &counter;
				const World::JobPriority priority = (i % 3 == 0) ? World::JobPriority::High
					: (i % 3 == 1 ? World::JobPriority::Normal : World::JobPriority::Low);
				World::JobSystem::Kick(std::move(job), priority);
			}
			World::JobSystem::Wait(&counter);
			CHECK(executed.load() == kJobs);
			CHECK(sum.load() == kJobs);
		}

		{
			const World::JobSystem::Stats stats = World::JobSystem::GetStats();
			CHECK(stats.Executed > 0);
			CHECK(stats.Waits >= 4);
			CHECK(!World::JobSystem::DescribeStats().empty());
		}

		{
			constexpr uint32_t kQuads = 20000;
			std::vector<glm::mat4> transforms(kQuads);
			for (uint32_t i = 0; i < kQuads; i++)
				transforms[i] = glm::translate(glm::mat4(1.0f), glm::vec3(i * 0.01f, i * 0.02f, 0.0f))
					* glm::rotate(glm::mat4(1.0f), i * 0.001f, glm::vec3(0.0f, 0.0f, 1.0f));
			std::vector<std::array<glm::vec3, 4>> serial(kQuads), parallel(kQuads);

			const auto serialBegin = std::chrono::steady_clock::now();
			for (uint32_t i = 0; i < kQuads; i++)
				World::Renderer2D::ComputeQuadPositions(transforms[i], serial[i].data());
			const auto serialEnd = std::chrono::steady_clock::now();

			const auto parallelBegin = std::chrono::steady_clock::now();
			World::JobSystem::ParallelFor(kQuads, 32, [&](uint32_t i)
			{
				World::Renderer2D::ComputeQuadPositions(transforms[i], parallel[i].data());
			});
			const auto parallelEnd = std::chrono::steady_clock::now();

			CHECK(std::memcmp(serial.data(), parallel.data(), serial.size() * sizeof(serial[0])) == 0);
			const double serialMs = std::chrono::duration<double, std::milli>(serialEnd - serialBegin).count();
			const double parallelMs = std::chrono::duration<double, std::milli>(parallelEnd - parallelBegin).count();
			std::printf("World.Tasks: geometry prep serial=%.3f ms parallel=%.3f ms speedup=%.2fx (%u quads, %u workers)\n",
				serialMs, parallelMs, serialMs / (parallelMs > 0.0 ? parallelMs : 1.0),
				kQuads, World::JobSystem::WorkerCount());
		}

		World::JobSystem::Shutdown();
		CHECK(!World::JobSystem::IsRunning());

		// Hold the only worker until a whole priority queue has overflowed.
		// WaitAll must include jobs already claimed as well as the overflow.
		World::JobSystem::Init(1);
		// No cooperative Wait on the submitting thread: even the first job
		// after an idle period must wake the sleeping worker on its own.
		for (int i = 0; i < 8; ++i)
		{
			std::promise<std::thread::id> completed;
			auto result = completed.get_future();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			World::JobDecl job;
			job.Emplace(&completed);
			job.Entry = [](void* data) {
				auto* done = *static_cast<std::promise<std::thread::id>**>(data);
				done->set_value(std::this_thread::get_id());
			};
			World::JobSystem::Kick(std::move(job), World::JobPriority::Low);
			const auto status = result.wait_for(std::chrono::seconds(5));
			World::JobSystem::WaitAll();
			CHECK(status == std::future_status::ready);
			CHECK(result.get() != std::this_thread::get_id());
		}
		{
			struct Block
			{
				std::atomic<bool> Entered { false };
				std::atomic<bool> Release { false };
			} block;
			World::JobDecl blocker;
			blocker.Emplace(&block);
			blocker.Entry = [](void* data) {
				auto* b = *static_cast<Block**>(data);
				b->Entered.store(true, std::memory_order_release);
				while (!b->Release.load(std::memory_order_acquire)) std::this_thread::yield();
			};
			World::JobSystem::Kick(std::move(blocker));
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!block.Entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
				std::this_thread::yield();
			const bool entered = block.Entered.load(std::memory_order_acquire);
			const auto before = World::JobSystem::GetStats();
			constexpr int kJobs = World::JobQueue::CAPACITY + 73;
			World::JobCounter counter;
			std::atomic<int> executed { 0 };
			std::atomic<long long> sum { 0 };
			for (int i = 1; i <= kJobs; ++i)
			{
				World::JobDecl job;
				job.Emplace(AccumulateJob { &executed, &sum, i });
				job.Entry = [](void* data) { (*static_cast<AccumulateJob*>(data))(); };
				job.Counter = &counter;
				World::JobSystem::Kick(std::move(job));
			}
			block.Release.store(true, std::memory_order_release);
			World::JobSystem::WaitAll();
			CHECK(entered && counter.IsComplete());
			CHECK(World::JobSystem::GetStats().OverflowPushes == before.OverflowPushes + kJobs - World::JobQueue::CAPACITY);
			CHECK(executed.load() == kJobs);
			CHECK(sum.load() == static_cast<long long>(kJobs) * (kJobs + 1) / 2);
		}
		World::JobSystem::Shutdown();

		{
			std::atomic<int> executed { 0 };
			std::atomic<long long> sum { 0 };
			AccumulateJob payload { &executed, &sum, 42 };
			World::JobDecl job;
			job.Emplace(payload);
			job.Entry = [](void* data) { (*static_cast<AccumulateJob*>(data))(); };
			World::JobSystem::Kick(std::move(job));
			CHECK(executed.load() == 1);
			CHECK(sum.load() == 42);
		}

		std::printf("World.Tasks: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Tasks: FAILED: %s\n", error.what());
		return 1;
	}
}


