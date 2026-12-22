#pragma once

// Shared by the editor command pump and headless level authoring. No command
// owns solver state or edits the source asset. Persistent edits use scene.set.
#include "World/Ai/CommandRegistry.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Schema/Schema.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace World::Ai::ClothCommands
{
	inline std::string_view ComponentName(std::string_view name)
	{
		if (name == "Cloth" || name == "cloth" || name == "clothcomponent") return "ClothComponent";
		if (name == "ClothInteraction" || name == "clothinteraction" || name == "cloth_interaction" ||
			name == "clothinteractioncomponent") return "ClothInteractionComponent";
		if (name == "ClothDamage" || name == "clothdamage" || name == "cloth_damage" ||
			name == "clothdamagecomponent") return "ClothDamageComponent";
		return name;
	}

	inline bool IsCloth(std::string_view name)
	{
		name = ComponentName(name);
		return name == "ClothComponent" || name == "ClothInteractionComponent" ||
			name == "World::ClothComponent" || name == "World::ClothInteractionComponent" ||
			name == "ClothDamageComponent" || name == "World::ClothDamageComponent";
	}

	template<class T>
	bool Number(std::string_view text, T& value)
	{
		const auto first = text.find_first_not_of(" \t\r\n");
		if (first == std::string_view::npos) return false;
		text = text.substr(first, text.find_last_not_of(" \t\r\n") + 1 - first);
		const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
		return parsed.ec == std::errc() && parsed.ptr == text.data() + text.size() && std::isfinite(value);
	}

	// Parse directly to the destination width. A narrowing cast before validation
	// could turn 257 into an enabled toggle or a valid-looking substep count.
	inline bool ParseNumericField(const Schema::FieldSchema& field, const std::string& text,
		Schema::Value& out, std::string& error)
	{
		auto parse = [&](auto value)
		{
			if (!Number(text, value)) return false;
			const double number = static_cast<double>(value);
			if ((field.Meta.Min && number < *field.Meta.Min) || (field.Meta.Max && number > *field.Meta.Max)) return false;
			if (field.K == Schema::Kind::UInt8 && !field.Meta.Max && value > 1) return false;
			if (field.K == Schema::Kind::Int32 && number < -1.) return false;
			out = value;
			return true;
		};
		switch (field.K)
		{
			case Schema::Kind::UInt8:  if (parse(uint8_t{})) return true; break;
			case Schema::Kind::UInt32: if (parse(uint32_t{})) return true; break;
			case Schema::Kind::UInt64: if (parse(uint64_t{})) return true; break;
			case Schema::Kind::Int32:  if (parse(int32_t{})) return true; break;
			case Schema::Kind::Float:  if (parse(float{})) return true; break;
			default: break;
		}
		error = "invalid or out-of-range cloth field '" + field.Name + "'";
		return false;
	}

	template<class Register>
	void RegisterAll(Register add)
	{
		auto command = [&](const char* name, const char* help, CommandEffect effect,
			const char* fields = "", const char* required = "")
		{
			std::string schema = R"({"type":"object","properties":{"handle":{"type":"string"},"uuid":{"type":"string"},"name":{"type":"string"})";
			schema += fields;
			schema += "}";
			if (*required) schema += std::string(",\"required\":[") + required + "]";
			schema += "}";
			add(name, help, effect, schema);
		};
		command("cloth.stats", "Inspect the published simulation frame, solver time, topology and optional zero-based vertex.",
			CommandEffect::Read, R"(,"vertex":{"type":"integer","minimum":0})");
		command("cloth.raycast", "Cast a ray against the displayed cloth. Use world-space x,y,z triples.",
			CommandEffect::Read, R"(,"origin":{"type":"string"},"direction":{"type":"string"})", R"("origin","direction")");
		command("cloth.grab", "Grab or move a free vertex to a world target x,y,z in metres.",
			CommandEffect::Exec, R"(,"vertex":{"type":"integer","minimum":0},"target":{"type":"string"})", R"("vertex","target")");
		command("cloth.release", "Release the transient grab.", CommandEffect::Exec);
		command("cloth.cut", "Separate segments along a world-space stroke. Supply x,y,z endpoints and radius in metres.",
			CommandEffect::Exec, R"(,"from":{"type":"string"},"to":{"type":"string"},"radius":{"type":"number","minimum":0,"maximum":1})", R"("from","to","radius")");
		command("cloth.pause", "Pause or resume the selected cloth without pausing the scene.",
			CommandEffect::Exec, R"(,"paused":{"type":"boolean"})", R"("paused")");
		command("cloth.step", "Run one fixed simulation tick and leave this cloth paused.", CommandEffect::Exec);
		command("cloth.reset", "Restore rest geometry and discard grabs and cuts on the next update.", CommandEffect::Exec);
		command("cloth.preview", "Start or freeze edit-mode preview. Leaves the component Enabled field unchanged.",
			CommandEffect::Exec, R"(,"enabled":{"type":"boolean"})", R"("enabled")");
	}

	inline bool Vector(std::string_view text, glm::vec3& vector)
	{
		for (int i = 0; i < 3; ++i)
		{
			const auto comma = text.find(',');
			if ((comma == std::string_view::npos) != (i == 2) || !Number(text.substr(0, comma), vector[i])) return false;
			if (comma != std::string_view::npos) text.remove_prefix(comma + 1);
		}
		return std::isfinite(glm::dot(vector, vector));
	}

	inline bool Execute(const std::string& cmd, const std::map<std::string, std::string>& args,
		Scene* scene, const Entity& selected, bool editMode, bool headless, std::string& result, std::string& error)
	{
		auto fail = [&](const std::string& why) { error = why; return false; };
		auto arg = [&](const char* key) -> std::string_view
		{
			const auto it = args.find(key);
			return it == args.end() ? std::string_view() : std::string_view(it->second);
		};
		if (!scene) return fail("no active scene");
		if (cmd == "cloth.preview" && !editMode) return fail("preview requires Edit mode");
		const auto& registry = static_cast<const Scene&>(*scene).GetRegistry();
		entt::entity owner = entt::null;
		if (args.count("handle"))
		{
			uint32_t handle;
			if (!Number(arg("handle"), handle)) return fail("invalid entity handle");
			owner = static_cast<entt::entity>(handle);
		}
		else if (args.count("uuid"))
		{
			uint64_t uuid;
			if (!Number(arg("uuid"), uuid) || !uuid) return fail("invalid entity uuid");
			const auto target = scene->GetEntityByUUID(uuid);
			if (target.IsValid()) owner = static_cast<entt::entity>(target);
		}
		else if (args.count("name"))
		{
			for (const auto handle : registry.view<TagComponent>())
				if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == arg("name"))
				{
					if (owner != entt::null) return fail("ambiguous name, use handle or uuid");
					owner = handle;
				}
		}
		else if (selected.IsValid() && selected.GetScene() == scene)
			owner = static_cast<entt::entity>(selected);
		if (!registry.valid(owner) || scene->IsPendingDestroy(owner)) return fail("cloth entity not found");
		const auto* cloth = registry.try_get<ClothComponent>(owner);
		if (!cloth) return fail("entity has no ClothComponent");
		const bool enabled = cloth->Enabled && scene->IsEntityInActiveDataLayers(owner);
		bool flag = false;
		if (cmd == "cloth.pause" || cmd == "cloth.preview")
		{
			const auto value = arg(cmd == "cloth.pause" ? "paused" : "enabled");
			if (value == "true" || value == "1") flag = true;
			else if (value != "false" && value != "0") return fail("expected true, false, 1 or 0");
		}
		if (enabled && cmd == "cloth.preview") ClothSystem::PrepareFrame(*scene, 0.f);
		const auto* frame = enabled ? ClothSystem::GetFrame(*scene, owner) : nullptr;
		const bool ready = frame && frame->Error.empty() && !frame->Positions.empty();
		std::ostringstream out;
		out.imbue(std::locale::classic());
		out << std::boolalpha << std::setprecision(std::numeric_limits<float>::max_digits10);
		auto point = [&](glm::vec3 v) { out << '[' << v.x << ',' << v.y << ',' << v.z << ']'; };
		if (cmd == "cloth.stats")
		{
			out << "{\"handle\":" << static_cast<uint32_t>(owner) << ",\"enabled\":" << enabled
				<< ",\"ready\":" << ready << ",\"paused\":" << ClothSystem::IsPaused(*scene, owner)
				<< ",\"error\":" << Wui::JsonValue::MakeString(frame ? frame->Error : "Cloth frame unavailable").Dump();
			if (ready)
			{
				out << ",\"revision\":" << frame->Revision << ",\"topologyRevision\":" << frame->TopologyRevision
					<< ",\"vertices\":" << frame->Positions.size() << ",\"triangles\":" << frame->Indices.size() / 3
					<< ",\"sleeping\":" << frame->Sleeping << ",\"solverMs\":" << frame->SolverMs
					<< ",\"quality\":\"" << ClothQualityName(frame->Quality.Mode) << "\""
					<< ",\"budgetMs\":" << frame->Quality.BudgetMs << ",\"targetMs\":" << frame->Quality.TargetMs()
					<< ",\"effectiveSubsteps\":" << frame->EffectiveSubsteps
					<< ",\"effectiveIterations\":" << frame->EffectiveIterations
					<< ",\"qualityReasons\":" << frame->QualityReasons << ",\"renderDetail\":" << unsigned(frame->RenderDetail)
					<< ",\"cutMs\":" << frame->CutMs << ",\"activeFragments\":" << frame->ActiveFragments
					<< ",\"sleepingFragments\":" << frame->SleepingFragments << ",\"activeVertices\":" << frame->ActiveVertices
					<< ",\"contactConstraints\":" << frame->ContactConstraints << ",\"recycledFragments\":" << frame->RecycledFragments
					<< ",\"solveMs\":" << frame->SolveMs << ",\"collisionMs\":" << frame->CollisionMs
					<< ",\"topologyMs\":" << frame->TopologyMs << ",\"publishMs\":" << frame->PublishMs
					<< ",\"gpuMs\":" << frame->GpuMs << ",\"performancePressure\":" << frame->PerformancePressure
					<< ",\"contacts\":" << std::count_if(frame->Contact.begin(), frame->Contact.end(), [](float c) { return c > 0.f; })
					<< ",\"maxPenetration\":" << frame->MaxPenetration << ",\"maxSpeed\":" << frame->MaxSpeed
					<< ",\"tornEdges\":" << frame->TornEdges << ",\"cutSegments\":" << frame->CutSegments
					<< ",\"tornLength\":" << frame->TornLength << ",\"layerContacts\":" << frame->LayerContacts
					<< ",\"gripSlipped\":" << (frame->GripSlipped ? "true" : "false");
				if (args.count("vertex"))
				{
					uint32_t i;
					if (!Number(arg("vertex"), i) || i >= frame->Positions.size()) return fail("vertex out of range");
					out << ",\"vertex\":" << i << ",\"position\":";
					point(frame->Positions[i]);
					out << ",\"previous\":";
					point(frame->PrevPositions[i]);
					out << ",\"normal\":";
					point(frame->Normals[i]);
					const auto& weights = frame->Weights[i];
					out << ",\"pin\":" << weights.Pin << ",\"maxDistance\":" << weights.MaxDistance
						<< ",\"stiffness\":" << weights.Stiffness << ",\"thickness\":" << weights.Thickness
						<< ",\"strength\":" << weights.Strength << ",\"contact\":" << frame->Contact[i]
						<< ",\"stress\":" << frame->Stress[i];
				}
			}
			out << '}';
			result = out.str();
			return true;
		}
		if (!ready) return fail(frame && !frame->Error.empty() ? frame->Error : "cloth unavailable, enable it and run cloth.preview first");
		if (cmd == "cloth.raycast")
		{
			glm::vec3 origin, direction;
			if (!Vector(arg("origin"), origin) || !Vector(arg("direction"), direction) || !(glm::dot(direction, direction) > 0.f))
				return fail("expected finite x,y,z origin and nonzero direction");
			ClothHit hit;
			const bool found = ClothSystem::Raycast(*scene, owner, origin, direction, hit);
			out << "{\"hit\":" << found;
			if (found)
			{
				out << ",\"vertex\":" << hit.Vertex << ",\"triangle\":" << hit.Triangle << ",\"distance\":" << hit.Distance << ",\"point\":";
				point(hit.Point);
			}
			out << '}';
		}
		else if (cmd == "cloth.grab")
		{
			uint32_t vertex;
			glm::vec3 target;
			if (!Number(arg("vertex"), vertex) || vertex >= frame->Positions.size() || !Vector(arg("target"), target))
				return fail("expected a valid vertex and finite x,y,z target");
			if (!ClothSystem::Grab(*scene, owner, vertex, target)) return fail("grab rejected, check pin weight and AllowGrab");
			out << "{\"vertex\":" << vertex << '}';
		}
		else if (cmd == "cloth.release")
		{
			if (!ClothSystem::Release(*scene, owner)) return fail("release rejected");
			out << "{\"released\":true}";
		}
		else if (cmd == "cloth.cut")
		{
			glm::vec3 from, to;
			float radius;
			if (!Vector(arg("from"), from) || !Vector(arg("to"), to) || !Number(arg("radius"), radius) || radius < 0.f || radius > 1.f)
				return fail("expected finite x,y,z stroke endpoints and radius in [0,1] metres");
			out << "{\"segments\":" << ClothSystem::Cut(*scene, owner, from, to, radius) << '}';
		}
		else if (cmd == "cloth.pause" || cmd == "cloth.preview")
		{
			ClothSystem::SetPaused(*scene, owner, cmd == "cloth.pause" ? flag : !flag);
			out << "{\"paused\":" << ClothSystem::IsPaused(*scene, owner) << '}';
		}
		else if (cmd == "cloth.reset" || cmd == "cloth.step")
		{
			const bool step = cmd == "cloth.step";
			if (step) ClothSystem::SingleStep(*scene, owner);
			else ClothSystem::Reset(*scene, owner);
			// The editor already owns its frame loop. A headless authoring scene
			// has no clock and advances only on an explicit command.
			if (headless)
			{
				if (step) ClothSystem::FixedUpdate(*scene, 1.f / static_cast<float>(std::clamp(PhysicsSettings::Get().FixedStepHz, 1u, 240u)));
				ClothSystem::PrepareFrame(*scene, 0.f);
			}
			out << "{\"queued\":" << !headless << '}';
		}
		else return fail("unknown cloth command");
		result = out.str();
		return true;
	}
}
