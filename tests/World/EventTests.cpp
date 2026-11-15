//
#include "World/Core/Timestep.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Gameplay/Runtime/GameApp.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <stdexcept>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct DamageEvent
	{
		int Amount = 0;
		int Target = 0;
	};

	struct DeathEvent
	{
		int Entity = 0;
	};
}

int main()
{
	try
	{
		using namespace World;
		using namespace World::Gameplay;

		{
			EventBus bus;
			std::vector<std::string> log;
			const auto damageId = EventBus::TypeIdOf<DamageEvent>();
			CHECK(damageId != EventBus::TypeIdOf<DeathEvent>());

			const auto a = bus.Subscribe<DamageEvent>([&log](const DamageEvent& e)
				{ log.push_back("a:" + std::to_string(e.Amount)); });
			const auto b = bus.Subscribe<DamageEvent>([&log](const DamageEvent& e)
				{ log.push_back("b:" + std::to_string(e.Amount)); });
			const auto death = bus.Subscribe<DeathEvent>([&log](const DeathEvent& e)
				{ log.push_back("death:" + std::to_string(e.Entity)); });
			CHECK(bus.GetSubscriberCount(damageId) == 2);

			bus.Emit(DamageEvent { 7, 3 });
			CHECK(log.size() == 2);
			CHECK(log[0] == "a:7" && log[1] == "b:7");

			bus.Emit(DeathEvent { 42 });
			CHECK(log.size() == 3 && log[2] == "death:42");

			bus.Unsubscribe(b);
			CHECK(bus.GetSubscriberCount(damageId) == 1);
			bus.Emit(DamageEvent { 5, 1 });
			CHECK(log.size() == 4 && log[3] == "a:5");
			(void)a;
			(void)death;
		}

		{
			EventBus bus;
			int hits = 0;
			EventBus::Subscription self;
			self = bus.Subscribe<DamageEvent>([&](const DamageEvent&)
				{
					hits++;
					bus.Unsubscribe(self);
				});
			bus.EmitDeferred(DamageEvent { 1, 1 });
			bus.EmitDeferred(DamageEvent { 2, 1 });
			CHECK(hits == 0);
			CHECK(bus.GetPendingCount() == 2);
			CHECK(bus.DispatchPending() == 2);
			CHECK(hits == 1);
			CHECK(bus.GetSubscriberCount(EventBus::TypeIdOf<DamageEvent>()) == 0);
			CHECK(bus.DispatchPending() == 0);
		}

		{
			TimerService timers;
			int afterHits = 0;
			int everyHits = 0;
			int cancelledHits = 0;
			timers.After(0.5, [&afterHits] { afterHits++; });
			timers.Every(0.25, [&everyHits] { everyHits++; });
			const auto cancelled = timers.Every(0.25, [&cancelledHits] { cancelledHits++; });
			CHECK(timers.GetActiveCount() == 3);

			for (int step = 0; step < 4; ++step)   // 4 * 0.25s = 1.0s
				timers.Advance(0.25);
			CHECK(afterHits == 1);
			CHECK(everyHits == 4);
			CHECK(cancelledHits == 4);

			timers.Cancel(cancelled);
			timers.Advance(0.25);
			CHECK(cancelledHits == 4);
			CHECK(everyHits == 5);

			int limitedHits = 0;
			timers.Every(0.1, [&limitedHits] { limitedHits++; }, 2);
			for (int step = 0; step < 6; ++step)
				timers.Advance(0.1);
			CHECK(limitedHits == 2);

			timers.Clear();
			CHECK(timers.GetActiveCount() == 0);
		}

		{
			EventBus bus;
			int delivered = 0;
			const auto throwing = bus.Subscribe<DamageEvent>([](const DamageEvent&)
				{ throw std::runtime_error("handler exploded"); });
			const auto counting = bus.Subscribe<DamageEvent>([&delivered](const DamageEvent&) { ++delivered; });

			bus.Emit(DamageEvent { 1, 0 });
			CHECK(delivered == 1);
			CHECK(bus.GetHandlerErrorCount() == 1);
			CHECK(!bus.GetLastHandlerError().empty());

			bus.EmitDeferred(DamageEvent { 2, 0 });
			bus.EmitDeferred(DamageEvent { 3, 0 });
			CHECK(bus.DispatchPending() == 2);
			CHECK(delivered == 3);
			CHECK(bus.GetHandlerErrorCount() == 3);

			bus.Unsubscribe(throwing);
			CHECK(bus.GetSubscriberCount(EventBus::TypeIdOf<DamageEvent>()) == 1);
			bus.Emit(DamageEvent { 4, 0 });
			CHECK(delivered == 4);
			CHECK(bus.GetHandlerErrorCount() == 3);
			(void)counting;
		}

		{
			EventBus bus;
			std::vector<std::string> log;
			bus.Subscribe<DamageEvent>([&](const DamageEvent& e)
				{
					log.push_back("a:" + std::to_string(e.Amount));
					if (e.Amount == 1)
						bus.EmitDeferred(DamageEvent { 2, 0 });
				});
			bus.Subscribe<DamageEvent>([&](const DamageEvent& e)
				{ log.push_back("b:" + std::to_string(e.Amount)); });

			bus.EmitDeferred(DamageEvent { 1, 0 });
			CHECK(bus.DispatchPending() == 1);
			CHECK(log.size() == 2 && log[0] == "a:1" && log[1] == "b:1");
			CHECK(bus.GetPendingCount() == 1);
			CHECK(bus.DispatchPending() == 1);
			CHECK(log.size() == 4 && log[2] == "a:2" && log[3] == "b:2");
			CHECK(bus.DispatchPending() == 0);

			int lateHits = 0;
			EventBus::Subscription late;
			bus.Subscribe<DeathEvent>([&](const DeathEvent&)
				{
					if (!late.IsValid())
						late = bus.Subscribe<DeathEvent>([&lateHits](const DeathEvent&) { ++lateHits; });
				});
			bus.EmitDeferred(DeathEvent { 1 });
			CHECK(bus.DispatchPending() == 1);
			CHECK(lateHits == 0);
			bus.EmitDeferred(DeathEvent { 2 });
			CHECK(bus.DispatchPending() == 1);
			CHECK(lateHits == 1);
		}

		{
			TimerService timers;
			std::vector<std::string> log;
			TimerService::Handle self;
			self = timers.Every(0.1, [&]
				{
					log.push_back("every");
					timers.After(0.1, [&] { log.push_back("nested"); });
					timers.Cancel(self);
				});
			CHECK(timers.Advance(0.1) == 1);
			CHECK(log.size() == 1 && log[0] == "every");
			CHECK(timers.GetActiveCount() == 1);
			timers.Advance(0.1);
			CHECK(log.size() == 2 && log[1] == "nested");
			CHECK(timers.Advance(0.1) == 0);

			TimerService clearing;
			int hits = 0;
			clearing.Every(0.1, [&] { ++hits; clearing.Clear(); });
			clearing.Every(0.1, [&] { hits += 100; });
			CHECK(clearing.Advance(0.1) == 1);
			CHECK(hits == 1);
			CHECK(clearing.GetActiveCount() == 0);
			CHECK(clearing.Advance(0.1) == 0);

			TimerService throwingTimers;
			int later = 0;
			throwingTimers.After(0.1, [] { throw std::runtime_error("timer exploded"); });
			throwingTimers.After(0.1, [&later] { ++later; });
			CHECK(throwingTimers.Advance(0.1) == 2);
			CHECK(later == 1);
			CHECK(throwingTimers.GetCallbackErrorCount() == 1);
			CHECK(!throwingTimers.GetLastCallbackError().empty());
		}

		{
			constexpr double kStep = 1.0 / 60.0;
			TimerService timers;
			std::vector<int> everyFires;
			int afterFires = 0;
			int afterStep = -1;
			int step = 0;
			timers.Every(0.5, [&] { everyFires.push_back(step); });
			timers.After(1.0, [&] { ++afterFires; if (afterStep < 0) afterStep = step; });
			for (step = 1; step <= 121; ++step)
				timers.Advance(kStep);

			CHECK(afterFires == 1);
			CHECK(std::fabs(static_cast<double>(afterStep - 60)) < 1.0);
			CHECK(everyFires.size() == 4);
			for (std::size_t index = 0; index < everyFires.size(); ++index)
			{
				const double expected = 30.0 * static_cast<double>(index + 1);
				CHECK(std::fabs(static_cast<double>(everyFires[index]) - expected) < 1.0);
			}

			TimerService thirds;
			std::vector<int> thirdFires;
			step = 0;
			thirds.Every(1.0 / 3.0, [&] { thirdFires.push_back(step); });
			for (step = 1; step <= 60; ++step)
				thirds.Advance(kStep);
			CHECK(thirdFires.size() == 3);
			CHECK(std::fabs(static_cast<double>(thirdFires[0]) - 20.0) < 1.0);
		}

		{
			GameApp::Shutdown();
			GameAppDesc desc;
			desc.ProjectId = "events-tick-wiring-test";
			desc.FixedStepHz = 60;
			GameApp::Create(desc);
			GameApp& app = GameApp::Get();

			std::vector<std::string> order;
			app.Events().Subscribe<DamageEvent>([&order](const DamageEvent&)
				{ order.push_back("event"); });
			app.SetPhaseCallbacks(
				[&order](Timestep) { order.push_back("fixed"); },
				[&order](Timestep) { order.push_back("update"); },
				nullptr);
			app.Timers().After(app.FixedStepSeconds(), [&order] { order.push_back("timer"); });
			app.Events().EmitDeferred(DamageEvent { 1, 0 });
			app.Tick(Timestep(static_cast<float>(app.FixedStepSeconds())));
			CHECK(order.size() == 4);
			CHECK(order[0] == "timer");
			CHECK(order[1] == "fixed");
			CHECK(order[2] == "update");
			CHECK(order[3] == "event");

			int pausedTimerHits = 0;
			int pausedEventHits = 0;
			app.Timers().After(app.FixedStepSeconds(), [&pausedTimerHits] { ++pausedTimerHits; });
			app.Events().Subscribe<DeathEvent>([&pausedEventHits](const DeathEvent&) { ++pausedEventHits; });
			app.SetPaused(true);
			app.Events().EmitDeferred(DeathEvent { 7 });
			app.Tick(Timestep(static_cast<float>(app.FixedStepSeconds())));
			CHECK(app.LastFixedSteps() == 0);
			CHECK(pausedTimerHits == 0);
			CHECK(pausedEventHits == 1);

			app.SetPaused(false);
			app.Tick(Timestep(static_cast<float>(app.FixedStepSeconds())));
			CHECK(pausedTimerHits == 1);
			CHECK(!app.LastFramePhases().empty());
			GameApp::Shutdown();
			CHECK(!GameApp::Exists());
		}

		std::printf("World.Events: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Events FAILED: %s\n", error.what());
		return 1;
	}
}
