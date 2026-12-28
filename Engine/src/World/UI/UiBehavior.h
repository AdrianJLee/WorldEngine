#pragma once

#include "World/Core/Export.h"
#include "World/UI/UiInputRouter.h"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	class UiFrameState;
	using UiBehaviorLoader = std::function<bool(const std::filesystem::path&, std::string&, std::string&)>;
	using UiBehaviorSteps = std::vector<std::vector<std::string>>;
	struct UiBehaviorSnapshot
	{
		std::map<std::pair<std::string, std::string>, std::string> Values;
		std::map<std::string, std::string> Modules;
	};
	inline constexpr std::string_view kUiStepsPrefix = "ui.steps:";

	WLD_API bool DecodeUiSteps(std::string_view command, UiBehaviorSteps& out, std::string& error);
	WLD_API std::string EncodeUiSteps(const UiBehaviorSteps& steps);
	WLD_API bool IsUiBehaviorPath(std::string_view logical);

	// A page owns its modules, committed local state, and timers. Preparing a
	// replacement never touches the currently running page.
	class UiBehavior
	{
	public:
		UiBehavior();
		~UiBehavior();
		bool Prepare(const UiDocument& document, const std::filesystem::path& contentRoot,
			const UiBehaviorLoader& loader, std::string& error);
		bool CheckDependencies(const UiBehaviorLoader& loader, std::string& error) const;
		UiBehaviorSnapshot SaveState() const;
		bool RestoreState(const UiBehaviorSnapshot& snapshot);
		void Advance(float seconds);
		bool HasTimers() const;
		void Process(const UiScreen& screen, UiFrameState& frame, UiCommandQueue& commands, std::string& error);
	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
