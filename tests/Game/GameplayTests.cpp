#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Runtime/GameFlow.h"
#include "World/Gameplay/Runtime/GameHost.h"

#include "World/Core/WorldContext.h"
#include "World/Scene/Scene.h"

#include <cmath>
#include <cstdio>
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

	using World::Timestep;
	using World::Gameplay::FlowState;
	using World::Gameplay::FlowStateName;
	using World::Gameplay::GameApp;
	using World::Gameplay::GameAppDesc;
	using World::Gameplay::GameFlow;
	using World::Gameplay::GameHost;

	constexpr float kStep60 = 1.0f / 60.0f;
}

int main()
{
	try
	{
		{
			GameFlow flow;
			std::vector<std::string> log;
			const auto record = [&log](const char* phase, FlowState other)
			{
				log.push_back(std::string(phase) + ":" + FlowStateName(other));
			};

			CHECK(flow.Current() == FlowState::Boot);
			CHECK(!flow.ApplyPending(1));

			flow.RegisterState(FlowState::Boot,
				[&log](FlowState) { log.push_back("enter:Boot"); });
			flow.RegisterState(FlowState::Playing,
				[&log](FlowState) { log.push_back("enter:Playing"); },
				[&log](FlowState) { log.push_back("exit:Playing"); });
			flow.RegisterState(FlowState::Paused,
				[&log](FlowState) { log.push_back("enter:Paused"); },
				[&log](FlowState) { log.push_back("exit:Paused"); });

			flow.Start(FlowState::Boot, 0);
			CHECK(flow.Current() == FlowState::Boot);
			CHECK(flow.History().empty());
			CHECK(log.size() == 1);
			CHECK(log[0] == "enter:Boot");

			flow.Start(FlowState::MainMenu, 5);
			CHECK(flow.Current() == FlowState::Boot);
			CHECK(log.size() == 1);

			flow.Request(FlowState::Playing);
			CHECK(flow.HasPending());
			CHECK(flow.Current() == FlowState::Boot);

			CHECK(flow.ApplyPending(10));
			CHECK(flow.Current() == FlowState::Playing);
			CHECK(!flow.HasPending());
			CHECK(log.size() == 2);
			CHECK(log[1] == "enter:Playing");
			CHECK(flow.History().size() == 1);
			CHECK(flow.History()[0].From == FlowState::Boot);
			CHECK(flow.History()[0].To == FlowState::Playing);
			CHECK(flow.History()[0].Frame == 10);

			CHECK(!flow.ApplyPending(11));
			CHECK(flow.History().size() == 1);

			flow.Request(FlowState::Paused);
			flow.Request(FlowState::Playing);
			CHECK(!flow.ApplyPending(12));
			CHECK(flow.Current() == FlowState::Playing);
			CHECK(log.size() == 2);

			flow.Request(FlowState::Paused);
			CHECK(flow.ApplyPending(13));
			CHECK(flow.Current() == FlowState::Paused);
			CHECK(log.size() == 4);
			CHECK(log[2] == "exit:Playing");
			CHECK(log[3] == "enter:Paused");
			CHECK(flow.History().size() == 2);
			CHECK(flow.History()[1].Frame == 13);
		}

		{
			GameAppDesc desc;
			desc.ProjectId = "gameplay-test";
			desc.FixedStepHz = 60;
			desc.MaxFixedStepsPerFrame = 4;

			if (GameApp::Exists())
				GameApp::Shutdown();
			GameApp::Create(desc);
			CHECK(GameApp::Exists());
			CHECK(GameApp::TryGet() != nullptr);
			CHECK(std::fabs(GameApp::Get().FixedStepSeconds() - 1.0 / 60.0) < 1e-9);

			int fixedCount = 0;
			int updateCount = 0;
			int lateCount = 0;
			double fixedSeconds = 0.0;
			GameApp::Get().SetPhaseCallbacks(
				[&](Timestep ts) { ++fixedCount; fixedSeconds += ts.GetSeconds(); },
				[&](Timestep) { ++updateCount; },
				[&](Timestep) { ++lateCount; });

			GameApp::Get().Tick(Timestep(kStep60));
			CHECK(GameApp::Get().LastFixedSteps() == 1);
			CHECK(fixedCount == 1);
			CHECK(updateCount == 1);
			CHECK(lateCount == 1);
			CHECK(std::fabs(fixedSeconds - 1.0 / 60.0) < 1e-6);

			GameApp::Get().Tick(Timestep(2.0f * kStep60));
			CHECK(GameApp::Get().LastFixedSteps() == 2);
			CHECK(fixedCount == 3);
			CHECK(updateCount == 2);

			GameApp::Get().Tick(Timestep(1.0f));
			CHECK(GameApp::Get().LastFixedSteps() == 4);
			CHECK(fixedCount == 7);

			GameApp::Get().SetPaused(true);
			CHECK(GameApp::Get().IsPaused());
			GameApp::Get().Tick(Timestep(kStep60));
			CHECK(GameApp::Get().LastFixedSteps() == 0);
			CHECK(fixedCount == 7);
			CHECK(updateCount == 3);

			GameApp::Get().SetPaused(false);
			GameApp::Get().Tick(Timestep(kStep60));
			CHECK(GameApp::Get().LastFixedSteps() == 2);
			CHECK(fixedCount == 9);
			CHECK(updateCount == 4);

			CHECK(GameApp::Get().FrameNumber() == 5);
			CHECK(!GameApp::Get().LastFramePhases().empty());
			CHECK(GameApp::Get().Flow().Current() == FlowState::Boot);

			GameAppDesc other;
			other.FixedStepHz = 120;
			GameApp::Create(other);
			CHECK(GameApp::Get().Desc().FixedStepHz == 60);

			GameApp::Get().Shutdown();
			CHECK(!GameApp::Exists());
			CHECK(GameApp::TryGet() == nullptr);
		}

		{
			GameAppDesc desc;
			desc.ProjectId = "paused-fixed-test";
			desc.FixedStepHz = 30;
			desc.RunFixedWhenPaused = true;

			GameApp::Create(desc);
			int fixedCount = 0;
			int updateCount = 0;
			GameApp::Get().SetPhaseCallbacks(
				[&](Timestep) { ++fixedCount; },
				[&](Timestep) { ++updateCount; },
				nullptr);

			GameApp::Get().SetPaused(true);
			GameApp::Get().Tick(Timestep(1.0f / 30.0f));
			CHECK(fixedCount == 1);
			CHECK(updateCount == 0);
			CHECK(std::fabs(GameApp::Get().FixedStepSeconds() - 1.0 / 30.0) < 1e-9);

			GameApp::Get().Shutdown();
			GameAppDesc sanitized;
			sanitized.FixedStepHz = 0;
			sanitized.MaxFixedStepsPerFrame = 0;
			GameApp::Create(sanitized);
			CHECK(GameApp::Get().Desc().FixedStepHz == 60);
			CHECK(std::fabs(GameApp::Get().FixedStepSeconds() - 1.0 / 60.0) < 1e-9);
			GameApp::Get().Shutdown();
		}

		{
			World::WorldContext context;
			World::Ref<World::Scene> scene = World::CreateRef<World::Scene>(context);

			GameAppDesc desc;
			desc.ProjectId = "host-test";
			desc.FixedStepHz = 60;

			GameHost host;
			host.Init(desc);
			CHECK(GameApp::Exists());
			GameApp* session = GameApp::TryGet();

			host.Init(desc);
			CHECK(GameApp::TryGet() == session);

			CHECK(!host.LoadLevel("scenes/__worldengine_missing_scene__.wlevel"));
			CHECK(host.GetScene() == nullptr);
			host.Tick(Timestep(kStep60), true);

			host.SetScene(scene, false);
			CHECK(host.GetScene() == scene);
			CHECK(!host.IsRuntimeStarted());
			host.Tick(Timestep(kStep60), true);
			CHECK(!scene->IsRunning());

			host.StartRuntime();
			CHECK(host.IsRuntimeStarted());
			CHECK(scene->IsRunning());
			host.Tick(Timestep(kStep60), true);

			host.StopRuntime();
			CHECK(!host.IsRuntimeStarted());
			CHECK(!scene->IsRunning());
			host.Tick(Timestep(kStep60), false);

			host.Shutdown();
			CHECK(host.GetScene() == nullptr);
			CHECK(!GameApp::Exists());
		}

		std::printf("World.Gameplay: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::printf("World.Gameplay FAILED: %s\n", error.what());
		return 1;
	}
}
