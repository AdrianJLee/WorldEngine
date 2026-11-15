#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include <entt.hpp>
#include <string_view>
#include <string>
#include <vector>

namespace World
{
	class Scene;

	class SystemAccess
	{
	public:
		void Read(entt::id_type component)  { Reads.push_back(component); Declared = true; }
		void Write(entt::id_type component) { Writes.push_back(component); Declared = true; }
		bool Declared = false;
		std::vector<entt::id_type> Reads;
		std::vector<entt::id_type> Writes;
	};

	enum class SystemKind : uint8_t
	{
		Pipeline = 0,
		Interval,
		Startup,
		Teardown,
	};

	class WLD_API ISystem
	{
	public:
		virtual ~ISystem() = default;
		virtual std::string_view Name() const = 0;
		virtual Gameplay::SystemPhase Phase() const { return Gameplay::SystemPhase::Update; }
		virtual SystemKind Kind() const { return Interval() > 0.0f ? SystemKind::Interval : SystemKind::Pipeline; }
		virtual float Interval() const { return 0.0f; }
		virtual bool ParallelSafe() const { return false; }
		virtual void DeclareAccess(SystemAccess& access) { (void)access; }
		virtual bool AccessDeclared() const { return false; }
		virtual std::vector<std::string> After() const { return {}; }
		virtual bool ShouldRun(const Scene& scene) const { (void)scene; return true; }
		virtual void Update(Scene& scene, Timestep dt) = 0;
	};
}
