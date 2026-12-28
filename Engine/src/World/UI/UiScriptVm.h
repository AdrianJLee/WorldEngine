#pragma once

#include "World/UI/UiInputRouter.h"
#include "World/UI/UiTimeline.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace World::UI
{
	// No pointers into a Scene, GameApp, gameplay VM, or host services. All writes
	// belong to the caller's uncommitted action and expire when Invoke returns.
	struct UiScriptContext
	{
		const UiInputCommand& Event;
		std::function<bool(std::string_view, std::string_view, std::string&)> Get;
		std::function<bool(std::string_view, std::string_view, std::string)> Set;
		std::function<bool(std::string_view, std::string&)> GetState;
		std::function<bool(std::string_view, std::string)> SetState;
		std::function<bool(std::string, std::string)> Request;
		std::function<bool(std::string)> Navigate;
		std::function<bool(double, std::string)> After;
		std::function<bool(UiTimelineControl)> Control;
	};

	class UiScriptVm
	{
	public:
		UiScriptVm();
		~UiScriptVm();
		UiScriptVm(const UiScriptVm&) = delete;
		UiScriptVm& operator=(const UiScriptVm&) = delete;

		bool Load(const std::string& logicalPath, std::string_view source, bool packaged, std::string& error);
		bool Exports(const std::string& function) const;
		bool Invoke(const std::string& function, UiScriptContext& context, std::string& error);
	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
