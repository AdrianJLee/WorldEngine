#include "wldpch.h"
#include "World/Script/Bindings/BindGameplay.h"

#include "World/Core/StringPool.h"
#include "World/Gameplay/Framework/DamageSystem.h"
#include "World/Gameplay/Framework/SmartObjectSystem.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/MotionMatching.h"
#include "World/Level/Spline3D.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/UI/UiHost.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	namespace
	{
		void NormalizeArgs(const ScriptValue*& args, std::size_t& count)
		{
			if (count > 0 && args[0].IsTable())
			{
				++args;
				--count;
			}
		}

		const char* TypeNameOf(const ScriptValue& value)
		{
			return value.TypeName();
		}

		entt::entity RequireEntityId(const std::string& table, const ScriptServiceMethod& method,
		                             const ScriptValue* args, std::size_t count, std::size_t index)
		{
			if (index >= count || args[index].IsNil())
				throw std::logic_error(table + "." + method.Name + ": missing entity argument " + std::to_string(index + 1));

			const ScriptValue& val = args[index];
			if (val.IsNumber())
			{
				double num = 0.0;
				val.AsNumber(&num);
				return static_cast<entt::entity>(static_cast<uint32_t>(num));
			}

			ScriptBindingContext& context = ScriptEngine::GetBindingContext();
			Entity* entityPtr = nullptr;
			if (context.Unwrap<Entity>("Entity", val, &entityPtr) && entityPtr && entityPtr->IsValid())
			{
				return static_cast<entt::entity>(*entityPtr);
			}

			throw std::logic_error(table + "." + method.Name + ": argument " + std::to_string(index + 1) +
				" ('" + method.Params[index].Name + "') must be number or Entity, got " + TypeNameOf(val));
		}

		double RequireNum(const std::string& table, const ScriptServiceMethod& method,
		                  const ScriptValue* args, std::size_t count, std::size_t index)
		{
			if (index >= count || args[index].IsNil())
				throw std::logic_error(table + "." + method.Name + ": missing number argument " + std::to_string(index + 1));
			double num = 0.0;
			if (!args[index].AsNumber(&num) || !std::isfinite(num))
				throw std::logic_error(table + "." + method.Name + ": argument " + std::to_string(index + 1) + " must be finite number");
			return num;
		}

		double OptionalNum(const ScriptValue* args, std::size_t count, std::size_t index, double fallback)
		{
			if (index >= count || args[index].IsNil())
				return fallback;
			double num = fallback;
			if (args[index].AsNumber(&num) && std::isfinite(num))
				return num;
			return fallback;
		}

		bool OptionalBoolean(const ScriptValue* args, std::size_t count, std::size_t index, bool fallback)
		{
			if (index >= count || args[index].IsNil())
				return fallback;
			bool val = fallback;
			if (args[index].AsBool(&val))
				return val;
			return fallback;
		}

		std::string OptionalStr(const ScriptValue* args, std::size_t count, std::size_t index, const std::string& fallback)
		{
			if (index >= count || args[index].IsNil())
				return fallback;
			std::string val = fallback;
			if (args[index].AsString(&val))
				return val;
			return fallback;
		}

		float EvaluateEase(const std::string& ease, float t)
		{
			t = std::clamp(t, 0.0f, 1.0f);
			if (ease == "easeIn" || ease == "in")
				return t * t;
			if (ease == "easeOut" || ease == "out")
				return 1.0f - (1.0f - t) * (1.0f - t);
			if (ease == "easeInOut" || ease == "inOut")
				return t < 0.5f ? 2.0f * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 2.0f) * 0.5f;
			if (ease == "backOut")
			{
				constexpr float c1 = 1.70158f;
				constexpr float c3 = c1 + 1.0f;
				return 1.0f + c3 * std::pow(t - 1.0f, 3.0f) + c1 * std::pow(t - 1.0f, 2.0f);
			}
			if (ease == "bounceOut")
			{
				constexpr float n1 = 7.5625f;
				constexpr float d1 = 2.75f;
				if (t < 1.0f / d1) return n1 * t * t;
				if (t < 2.0f / d1) { t -= 1.5f / d1; return n1 * t * t + 0.75f; }
				if (t < 2.5f / d1) { t -= 2.25f / d1; return n1 * t * t + 0.9375f; }
				t -= 2.625f / d1;
				return n1 * t * t + 0.984375f;
			}
			return t;
		}

		enum class TweenKind : uint8_t
		{
			Move3D = 0,
			Move2D = 1,
			Scale = 2,
			PunchScale = 3,
			RotateEuler = 4,
			Color = 5,
			FlashColor = 6,
			UiProp = 7
		};

		struct ActiveTween
		{
			uint32_t Id = 0;
			TweenKind Kind = TweenKind::Move3D;
			entt::entity EntityHandle = entt::null;
			std::string UiNodeId;
			std::string UiPropName;
			std::string Ease = "easeOut";
			glm::vec4 StartVal { 0.0f };
			glm::vec4 TargetVal { 0.0f };
			float Elapsed = 0.0f;
			float Duration = 0.25f;
		};

		std::vector<ActiveTween>& GetActiveTweens()
		{
			static std::vector<ActiveTween> s_Tweens;
			return s_Tweens;
		}

		uint32_t NextTweenId()
		{
			static uint32_t s_Counter = 1;
			return s_Counter++;
		}

		glm::vec4 ReadEntityColor(const entt::registry& reg, entt::entity ent)
		{
			if (const auto* sp = reg.try_get<SpriteComponent>(ent))
				return sp->Color;
			if (const auto* mr = reg.try_get<MeshRendererComponent>(ent))
				return mr->Color;
			if (const auto* cr = reg.try_get<CircleRendererComponent>(ent))
				return cr->Color;
			return glm::vec4(1.0f);
		}

		void WriteEntityColor(entt::registry& reg, entt::entity ent, const glm::vec4& color)
		{
			if (auto* sp = reg.try_get<SpriteComponent>(ent))
				sp->Color = color;
			if (auto* mr = reg.try_get<MeshRendererComponent>(ent))
				mr->Color = color;
			if (auto* cr = reg.try_get<CircleRendererComponent>(ent))
				cr->Color = color;
		}

		struct ActiveSpriteGridAnim
		{
			int Cols = 1;
			int Rows = 1;
			int StartFrame = 0;
			int EndFrame = 0;
			float Fps = 12.0f;
			float Elapsed = 0.0f;
			bool Loop = true;
			bool Playing = true;
		};

		std::unordered_map<uint32_t, ActiveSpriteGridAnim>& GetSpriteGridAnims()
		{
			static std::unordered_map<uint32_t, ActiveSpriteGridAnim> s_Anims;
			return s_Anims;
		}

		void ApplySpriteGridFrame(SpriteComponent& sp, int cols, int rows, int frame)
		{
			cols = std::max(1, cols);
			rows = std::max(1, rows);
			const int total = cols * rows;
			const int clamped = ((frame % total) + total) % total;
			char buf[64];
			std::snprintf(buf, sizeof(buf), "__grid:%d:%d:%d", cols, rows, clamped);
			sp.SubTextureName = StringPool::Get().InternName(buf);
		}

		// ---- Health Impls ----
		ScriptValue HealthGetImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Health.Get requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[0].Methods[0];
			entt::entity ent = RequireEntityId("Health", method, args, count, 0);

			const auto* health = static_cast<const Scene*>(scene)->GetRegistry().try_get<HealthComponent>(ent);
			if (!health) return ScriptValue::Nil();

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("CurrentHealth", ScriptValue::Number(health->CurrentHealth));
			res.SetField("MaxHealth", ScriptValue::Number(health->MaxHealth));
			res.SetField("Shield", ScriptValue::Number(health->Shield));
			res.SetField("MaxShield", ScriptValue::Number(health->MaxShield));
			res.SetField("Armor", ScriptValue::Number(health->Armor));
			res.SetField("MitigationMode", ScriptValue::Number(static_cast<double>(health->MitigationMode)));
			res.SetField("IsDead", ScriptValue::Boolean(health->IsDead != 0));
			res.SetField("Invulnerable", ScriptValue::Boolean(health->InvulnerableTimer > 0.0f));
			return res.ToValue();
		}

		ScriptValue HealthDamageImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Health.Damage requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[0].Methods[1];
			entt::entity ent = RequireEntityId("Health", method, args, count, 0);
			float amount = static_cast<float>(RequireNum("Health", method, args, count, 1));
			uint8_t dmgType = (count >= 3 && args[2].IsNumber()) ? static_cast<uint8_t>(RequireNum("Health", method, args, count, 2)) : 0;
			uint32_t flags = (count >= 4 && args[3].IsNumber()) ? static_cast<uint32_t>(RequireNum("Health", method, args, count, 3)) : 0;

			Gameplay::DamageEvent event;
			event.Target = ent;
			event.Amount = amount;
			event.Type = static_cast<Gameplay::DamageType>(dmgType);
			event.Flags = flags;
			if (count >= 5 && args[4].IsString())
			{
				std::string tagStr;
				args[4].AsString(&tagStr);
				event.Tag = StringPool::Get().InternName(tagStr);
			}

			float dealt = Gameplay::DamageSystem::ApplyDamage(*scene, event);
			return ScriptValue::Number(dealt);
		}

		ScriptValue HealthHealImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Health.Heal requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[0].Methods[2];
			entt::entity ent = RequireEntityId("Health", method, args, count, 0);
			float amount = static_cast<float>(RequireNum("Health", method, args, count, 1));
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* health = reg.try_get<HealthComponent>(ent);
			float healed = health ? Gameplay::DamageSystem::Heal(*health, amount) : 0.0f;
			return ScriptValue::Number(healed);
		}

		ScriptValue HealthSetMitigationModeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Health.SetMitigationMode requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[0].Methods[3];
			entt::entity ent = RequireEntityId("Health", method, args, count, 0);
			uint8_t mode = static_cast<uint8_t>(RequireNum("Health", method, args, count, 1));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* health = reg.try_get<HealthComponent>(ent);
			if (!health) return ScriptValue::Boolean(false);
			health->MitigationMode = mode;
			return ScriptValue::Boolean(true);
		}

		// ---- SmartObject Impls ----
		ScriptValue SmartObjectClaimImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("SmartObject.Claim requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[1].Methods[0];
			entt::entity so = RequireEntityId("SmartObject", method, args, count, 0);
			entt::entity claimer = RequireEntityId("SmartObject", method, args, count, 1);
			return ScriptValue::Boolean(Gameplay::SmartObjectSystem::ClaimSlot(*scene, so, claimer));
		}

		ScriptValue SmartObjectUseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("SmartObject.Use requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[1].Methods[1];
			entt::entity so = RequireEntityId("SmartObject", method, args, count, 0);
			entt::entity user = RequireEntityId("SmartObject", method, args, count, 1);
			return ScriptValue::Boolean(Gameplay::SmartObjectSystem::UseSlot(*scene, so, user));
		}

		ScriptValue SmartObjectReleaseImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("SmartObject.Release requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[1].Methods[2];
			entt::entity so = RequireEntityId("SmartObject", method, args, count, 0);
			return ScriptValue::Boolean(Gameplay::SmartObjectSystem::ReleaseSlot(*scene, so));
		}

		ScriptValue SmartObjectGetStateImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("SmartObject.GetState requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[1].Methods[3];
			entt::entity so = RequireEntityId("SmartObject", method, args, count, 0);
			const auto* comp = static_cast<const Scene*>(scene)->GetRegistry().try_get<SmartObjectComponent>(so);
			if (!comp) return ScriptValue::Nil();
			return ScriptValue::Number(static_cast<double>(static_cast<uint8_t>(comp->SlotState)));
		}

		ScriptValue SmartObjectGetPositionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("SmartObject.GetPosition requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[1].Methods[4];
			entt::entity so = RequireEntityId("SmartObject", method, args, count, 0);
			glm::vec3 pos = Gameplay::SmartObjectSystem::GetSlotWorldPosition(*scene, so);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(pos.x));
			res.SetField("y", ScriptValue::Number(pos.y));
			res.SetField("z", ScriptValue::Number(pos.z));
			return res.ToValue();
		}

		// ---- Tween Impls ----
		void RemoveConflictingTweens(entt::entity ent, TweenKind kind)
		{
			auto& tweens = GetActiveTweens();
			tweens.erase(std::remove_if(tweens.begin(), tweens.end(), [&](const ActiveTween& tw) {
				if (tw.EntityHandle != ent) return false;
				if (tw.Kind == kind) return true;
				if ((tw.Kind == TweenKind::Scale || tw.Kind == TweenKind::PunchScale) &&
				    (kind == TweenKind::Scale || kind == TweenKind::PunchScale))
					return true;
				if ((tw.Kind == TweenKind::Color || tw.Kind == TweenKind::FlashColor) &&
				    (kind == TweenKind::Color || kind == TweenKind::FlashColor))
					return true;
				return false;
			}), tweens.end());
		}

		ScriptValue TweenMoveImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.Move requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[0];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float tx = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float ty = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float tz = static_cast<float>(RequireNum("Tween", method, args, count, 3));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 4, 0.25)));
			const std::string ease = OptionalStr(args, count, 5, "easeOut");

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Number(0.0);

			RemoveConflictingTweens(ent, TweenKind::Move3D);
			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::Move3D;
			tw.EntityHandle = ent;
			tw.Ease = ease;
			tw.StartVal = glm::vec4(tr->Location, 0.0f);
			tw.TargetVal = glm::vec4(tx, ty, tz, 0.0f);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenMove2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.Move2D requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[1];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float tx = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float ty = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 3, 0.25)));
			const std::string ease = OptionalStr(args, count, 4, "easeOut");

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Number(0.0);

			RemoveConflictingTweens(ent, TweenKind::Move2D);
			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::Move2D;
			tw.EntityHandle = ent;
			tw.Ease = ease;
			tw.StartVal = glm::vec4(tr->Location, 0.0f);
			tw.TargetVal = glm::vec4(tx, ty, tr->Location.z, 0.0f);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.Scale requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[2];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float sx = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float sy = static_cast<float>(OptionalNum(args, count, 2, sx));
			const float sz = static_cast<float>(OptionalNum(args, count, 3, 1.0));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 4, 0.25)));
			const std::string ease = OptionalStr(args, count, 5, "easeOut");

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Number(0.0);

			RemoveConflictingTweens(ent, TweenKind::Scale);
			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::Scale;
			tw.EntityHandle = ent;
			tw.Ease = ease;
			tw.StartVal = glm::vec4(tr->Scale, 0.0f);
			tw.TargetVal = glm::vec4(sx, sy, sz, 0.0f);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenPunchScaleImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.PunchScale requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[3];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float px = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float py = static_cast<float>(OptionalNum(args, count, 2, px));
			const float pz = static_cast<float>(OptionalNum(args, count, 3, 0.0));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 4, 0.22)));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Number(0.0);

			for (const auto& existing : GetActiveTweens())
			{
				if (existing.EntityHandle == ent && existing.Kind == TweenKind::PunchScale)
				{
					tr->Scale = glm::vec3(existing.StartVal);
					break;
				}
			}
			RemoveConflictingTweens(ent, TweenKind::PunchScale);

			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::PunchScale;
			tw.EntityHandle = ent;
			tw.StartVal = glm::vec4(tr->Scale, 0.0f);
			tw.TargetVal = glm::vec4(px, py, pz, 0.0f);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenRotateEulerImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.RotateEuler requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[4];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float rx = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float ry = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float rz = static_cast<float>(RequireNum("Tween", method, args, count, 3));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 4, 0.25)));
			const std::string ease = OptionalStr(args, count, 5, "easeOut");

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Number(0.0);

			RemoveConflictingTweens(ent, TweenKind::RotateEuler);
			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::RotateEuler;
			tw.EntityHandle = ent;
			tw.Ease = ease;
			tw.StartVal = glm::vec4(TransformSystem::ToEulerDegrees(tr->Rotation), 0.0f);
			tw.TargetVal = glm::vec4(rx, ry, rz, 0.0f);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenColorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.Color requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[5];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float r = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float g = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float b = static_cast<float>(RequireNum("Tween", method, args, count, 3));
			const float a = static_cast<float>(OptionalNum(args, count, 4, 1.0));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 5, 0.25)));
			const std::string ease = OptionalStr(args, count, 6, "easeOut");

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			if (!reg.valid(ent)) return ScriptValue::Number(0.0);

			RemoveConflictingTweens(ent, TweenKind::Color);
			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::Color;
			tw.EntityHandle = ent;
			tw.Ease = ease;
			tw.StartVal = ReadEntityColor(reg, ent);
			tw.TargetVal = glm::vec4(r, g, b, a);
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenFlashColorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Tween.FlashColor requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[6];
			entt::entity ent = RequireEntityId("Tween", method, args, count, 0);
			const float r = static_cast<float>(RequireNum("Tween", method, args, count, 1));
			const float g = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float b = static_cast<float>(RequireNum("Tween", method, args, count, 3));
			const float a = static_cast<float>(OptionalNum(args, count, 4, 1.0));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 5, 0.16)));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent)) return ScriptValue::Number(0.0);

			for (const auto& existing : GetActiveTweens())
			{
				if (existing.EntityHandle == ent && existing.Kind == TweenKind::FlashColor)
				{
					WriteEntityColor(reg, ent, existing.TargetVal);
					break;
				}
			}
			RemoveConflictingTweens(ent, TweenKind::FlashColor);

			const glm::vec4 baseColor = ReadEntityColor(reg, ent);
			const glm::vec4 flashColor(r, g, b, a);
			WriteEntityColor(reg, ent, flashColor);

			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::FlashColor;
			tw.EntityHandle = ent;
			tw.StartVal = flashColor;
			tw.TargetVal = baseColor;
			tw.Duration = duration;
			GetActiveTweens().push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenUiImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 4 || !args[0].IsString() || !args[1].IsString())
				throw std::logic_error("Tween.Ui(nodeId, prop, targetVal, duration, ease?) requires nodeId and prop strings");
			std::string nodeId, prop;
			args[0].AsString(&nodeId);
			args[1].AsString(&prop);
			const auto& method = GameplayCoreServiceBindings(nullptr)[2].Methods[7];
			const float targetVal = static_cast<float>(RequireNum("Tween", method, args, count, 2));
			const float duration = std::max(0.001f, static_cast<float>(OptionalNum(args, count, 3, 0.25)));
			const std::string ease = OptionalStr(args, count, 4, "easeOut");

			float startVal = 0.0f;
			if (UiHost* host = UiHost::GetActive())
			{
				const std::string curText = host->GetProperty(nodeId, prop);
				if (!curText.empty())
				{
					try { startVal = std::stof(curText); } catch (...) {}
				}
			}

			auto& tweens = GetActiveTweens();
			tweens.erase(std::remove_if(tweens.begin(), tweens.end(), [&](const ActiveTween& tw) {
				return tw.Kind == TweenKind::UiProp && tw.UiNodeId == nodeId && tw.UiPropName == prop;
			}), tweens.end());

			ActiveTween tw;
			tw.Id = NextTweenId();
			tw.Kind = TweenKind::UiProp;
			tw.UiNodeId = std::move(nodeId);
			tw.UiPropName = std::move(prop);
			tw.Ease = ease;
			tw.StartVal = glm::vec4(startVal, 0.0f, 0.0f, 0.0f);
			tw.TargetVal = glm::vec4(targetVal, 0.0f, 0.0f, 0.0f);
			tw.Duration = duration;
			tweens.push_back(std::move(tw));
			return ScriptValue::Number(static_cast<double>(tw.Id));
		}

		ScriptValue TweenCancelImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1 || args[0].IsNil())
				return ScriptValue::Boolean(false);

			auto& tweens = GetActiveTweens();
			const std::size_t before = tweens.size();
			ScriptBindingContext& context = ScriptEngine::GetBindingContext();
			Entity* entityPtr = nullptr;
			if (context.Unwrap<Entity>("Entity", args[0], &entityPtr) && entityPtr)
			{
				const entt::entity ent = static_cast<entt::entity>(*entityPtr);
				tweens.erase(std::remove_if(tweens.begin(), tweens.end(), [ent](const ActiveTween& tw) {
					return tw.EntityHandle == ent;
				}), tweens.end());
			}
			else if (args[0].IsNumber())
			{
				double num = 0.0;
				args[0].AsNumber(&num);
				const uint32_t id = static_cast<uint32_t>(num);
				const entt::entity ent = static_cast<entt::entity>(id);
				tweens.erase(std::remove_if(tweens.begin(), tweens.end(), [id, ent](const ActiveTween& tw) {
					return tw.Id == id || tw.EntityHandle == ent;
				}), tweens.end());
			}
			return ScriptValue::Boolean(tweens.size() < before);
		}

		ScriptValue TweenClearAllImpl(const ScriptValue* args, std::size_t count)
		{
			(void)args; (void)count;
			GetActiveTweens().clear();
			return ScriptValue::Nil();
		}

		ScriptValue TweenStepImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return ScriptValue::Nil();
			const float dt = static_cast<float>(OptionalNum(args, count, 0, 0.016));
			TickGameplayScriptKits(*scene, dt);
			return ScriptValue::Nil();
		}
		// ---- Sprite Impls ----
		ScriptValue SpriteSetColorImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.SetColor requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[0];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* sp = reg.try_get<SpriteComponent>(ent);
			if (!sp) return ScriptValue::Boolean(false);

			const float r = static_cast<float>(RequireNum("Sprite", method, args, count, 1));
			const float g = static_cast<float>(RequireNum("Sprite", method, args, count, 2));
			const float b = static_cast<float>(RequireNum("Sprite", method, args, count, 3));
			const float a = static_cast<float>(OptionalNum(args, count, 4, 1.0));
			sp->Color = glm::vec4(r, g, b, a);
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpriteSetFlipImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.SetFlip requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[1];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* sp = reg.try_get<SpriteComponent>(ent);
			if (!sp) return ScriptValue::Boolean(false);

			sp->FlipX = OptionalBoolean(args, count, 1, false);
			if (count >= 3 && !args[2].IsNil())
				sp->FlipY = OptionalBoolean(args, count, 2, sp->FlipY);
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpriteSetSheetFrameImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.SetSheetFrame requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[2];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			const int cols = std::max(1, static_cast<int>(RequireNum("Sprite", method, args, count, 1)));
			const int rows = std::max(1, static_cast<int>(RequireNum("Sprite", method, args, count, 2)));
			const int frame = static_cast<int>(RequireNum("Sprite", method, args, count, 3));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* sp = reg.try_get<SpriteComponent>(ent);
			if (!sp) return ScriptValue::Boolean(false);

			GetSpriteGridAnims().erase(static_cast<uint32_t>(ent));
			ApplySpriteGridFrame(*sp, cols, rows, frame);
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpritePlayGridImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.PlayGrid requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[3];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			const int cols = std::max(1, static_cast<int>(RequireNum("Sprite", method, args, count, 1)));
			const int rows = std::max(1, static_cast<int>(RequireNum("Sprite", method, args, count, 2)));
			const int startFrame = std::max(0, static_cast<int>(RequireNum("Sprite", method, args, count, 3)));
			const int endFrame = std::max(startFrame, static_cast<int>(RequireNum("Sprite", method, args, count, 4)));
			const float fps = std::max(0.1f, static_cast<float>(OptionalNum(args, count, 5, 12.0)));
			const bool loop = OptionalBoolean(args, count, 6, true);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* sp = reg.try_get<SpriteComponent>(ent);
			if (!sp) return ScriptValue::Boolean(false);

			ActiveSpriteGridAnim anim;
			anim.Cols = cols;
			anim.Rows = rows;
			anim.StartFrame = startFrame;
			anim.EndFrame = endFrame;
			anim.Fps = fps;
			anim.Elapsed = 0.0f;
			anim.Loop = loop;
			anim.Playing = true;
			GetSpriteGridAnims()[static_cast<uint32_t>(ent)] = anim;
			ApplySpriteGridFrame(*sp, cols, rows, startFrame);
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpritePlayImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.Play requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[4];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			const std::string animPath = OptionalStr(args, count, 1, "");
			const float speed = static_cast<float>(OptionalNum(args, count, 2, 1.0));
			const bool loop = OptionalBoolean(args, count, 3, true);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent)) return ScriptValue::Boolean(false);
			auto& animator = reg.get_or_emplace<SpriteAnimatorComponent>(ent);
			if (!animPath.empty())
				animator.Animation = AssetRef::FromPath(animPath);
			animator.Speed = speed;
			animator.LoopMode = loop ? 0 : 1;
			animator.CurrentTime = 0.0f;
			animator.CurrentFrame = 0;
			animator.Playing = true;
			animator.Finished = false;
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpriteStopImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.Stop requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[5];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);

			GetSpriteGridAnims().erase(static_cast<uint32_t>(ent));
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (auto* animator = reg.try_get<SpriteAnimatorComponent>(ent))
				animator->Playing = false;
			return ScriptValue::Boolean(true);
		}

		ScriptValue SpriteSetSortingOrderImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Sprite.SetSortingOrder requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[3].Methods[6];
			entt::entity ent = RequireEntityId("Sprite", method, args, count, 0);
			const int32_t order = static_cast<int32_t>(RequireNum("Sprite", method, args, count, 1));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* sp = reg.try_get<SpriteComponent>(ent);
			if (!sp) return ScriptValue::Boolean(false);
			sp->OrderInLayer = order;
			if (count >= 3 && !args[2].IsNil())
				sp->SortingLayer = static_cast<int32_t>(OptionalNum(args, count, 2, sp->SortingLayer));
			return ScriptValue::Boolean(true);
		}

		// ---- Nav Impls ----
		ScriptValue NavBakeImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Nav.Bake requires an active scene");

			NavMeshBakeSettings settings = NavMesh::DefaultProjectBakeSettings();
			settings.VoxelSize = std::max(0.1f, static_cast<float>(OptionalNum(args, count, 0, settings.VoxelSize)));
			settings.AgentRadius = std::max(0.1f, static_cast<float>(OptionalNum(args, count, 1, settings.AgentRadius)));
			settings.AgentHeight = std::max(0.2f, static_cast<float>(OptionalNum(args, count, 2, settings.AgentHeight)));

			auto nav = scene->GetOrCreateNavMesh();
			nav->BakeFromScene(*scene, settings);
			return ScriptValue::Number(static_cast<double>(nav->GetPolygonCount()));
		}

		ScriptValue NavFindPathImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Nav.FindPath requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[4].Methods[1];
			const glm::vec3 start(
				static_cast<float>(RequireNum("Nav", method, args, count, 0)),
				static_cast<float>(RequireNum("Nav", method, args, count, 1)),
				static_cast<float>(RequireNum("Nav", method, args, count, 2)));
			const glm::vec3 end(
				static_cast<float>(RequireNum("Nav", method, args, count, 3)),
				static_cast<float>(RequireNum("Nav", method, args, count, 4)),
				static_cast<float>(RequireNum("Nav", method, args, count, 5)));

			std::vector<glm::vec3> path;
			auto nav = scene->GetOrCreateNavMesh();
			if (nav->GetPolygonCount() == 0)
			{
				nav->BakeFromScene(*scene, NavMesh::DefaultProjectBakeSettings());
			}
			if (!nav->FindPath(start, end, path) || path.empty())
			{
				path.clear();
				path.push_back(start);
				path.push_back(end);
			}

			ScriptTableRef arr = ScriptEngine::GetState().CreateTable();
			for (std::size_t i = 0; i < path.size(); ++i)
			{
				ScriptTableRef pt = ScriptEngine::GetState().CreateTable();
				pt.SetField("x", ScriptValue::Number(path[i].x));
				pt.SetField("y", ScriptValue::Number(path[i].y));
				pt.SetField("z", ScriptValue::Number(path[i].z));
				arr.SetArrayElement(i + 1, pt.ToValue());
			}
			return arr.ToValue();
		}

		ScriptValue NavMoveToImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Nav.MoveTo requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[4].Methods[2];
			entt::entity ent = RequireEntityId("Nav", method, args, count, 0);
			const float tx = static_cast<float>(RequireNum("Nav", method, args, count, 1));
			const float ty = static_cast<float>(RequireNum("Nav", method, args, count, 2));
			const float tz = static_cast<float>(RequireNum("Nav", method, args, count, 3));
			const float speed = std::max(0.0f, static_cast<float>(OptionalNum(args, count, 4, 4.5)));
			const float dt = std::max(0.0f, static_cast<float>(OptionalNum(args, count, 5, 0.016)));
			const float stopDist = std::max(0.01f, static_cast<float>(OptionalNum(args, count, 6, 0.25)));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(ent);
			if (!tr) return ScriptValue::Nil();

			const glm::vec3 start = tr->Location;
			const glm::vec3 target(tx, ty, tz);
			glm::vec3 nextWaypoint = target;

			if (const auto& nav = scene->GetNavMesh())
			{
				if (nav->GetPolygonCount() > 0)
				{
					std::vector<glm::vec3> path;
					if (nav->FindPath(start, target, path) && path.size() >= 2)
					{
						nextWaypoint = path[1];
					}
				}
			}

			const glm::vec3 toTarget = target - start;
			const float totalDist = glm::length(toTarget);
			bool arrived = (totalDist <= stopDist);
			if (!arrived && speed > 0.0f && dt > 0.0f)
			{
				const glm::vec3 stepVec = nextWaypoint - start;
				const float stepDist = glm::length(stepVec);
				const float maxMove = speed * dt;
				if (stepDist <= maxMove && glm::length(target - nextWaypoint) < 1e-3f)
				{
					tr->Location = target;
					arrived = true;
				}
				else if (stepDist > 1e-5f)
				{
					const glm::vec3 dir = stepVec / stepDist;
					tr->Location += dir * std::min(stepDist, maxMove);
					const glm::vec3 flatDir(dir.x, 0.0f, dir.z);
					if (glm::dot(flatDir, flatDir) > 1e-6f)
					{
						TransformSystem::SetRotation(*tr, glm::quatLookAt(glm::normalize(flatDir), glm::vec3(0.0f, 1.0f, 0.0f)));
					}
				}
				tr->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
			}

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("arrived", ScriptValue::Boolean(arrived));
			res.SetField("x", ScriptValue::Number(tr->Location.x));
			res.SetField("y", ScriptValue::Number(tr->Location.y));
			res.SetField("z", ScriptValue::Number(tr->Location.z));
			res.SetField("remainingDistance", ScriptValue::Number(glm::distance(tr->Location, target)));
			return res.ToValue();
		}

		ScriptValue NavSamplePositionImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Nav.SamplePosition requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[4].Methods[3];
			const glm::vec3 queryPt(
				static_cast<float>(RequireNum("Nav", method, args, count, 0)),
				static_cast<float>(RequireNum("Nav", method, args, count, 1)),
				static_cast<float>(RequireNum("Nav", method, args, count, 2)));
			const float maxDist = std::max(0.1f, static_cast<float>(OptionalNum(args, count, 3, 10.0)));

			glm::vec3 projected = queryPt;
			bool valid = false;
			if (const auto& nav = scene->GetNavMesh())
			{
				uint32_t polyIdx = 0;
				if (nav->SamplePosition(queryPt, maxDist, projected, polyIdx))
					valid = true;
			}

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("valid", ScriptValue::Boolean(valid));
			res.SetField("x", ScriptValue::Number(projected.x));
			res.SetField("y", ScriptValue::Number(projected.y));
			res.SetField("z", ScriptValue::Number(projected.z));
			return res.ToValue();
		}

		// ---- Spline Impls ----
		Spline3D BuildSplineFromEntity(Scene& scene, entt::entity splineEnt, glm::vec3& outOrigin)
		{
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			outOrigin = glm::vec3(0.0f);
			if (const auto* tr = reg.try_get<TransformComponent>(splineEnt))
				outOrigin = tr->Location;

			Spline3D spline;
			if (const auto* comp = reg.try_get<SplineComponent>(splineEnt))
			{
				spline.SetMode(comp->Mode == 1 ? SplineMode::Bezier : SplineMode::CatmullRom);
				spline.SetClosedLoop(comp->ClosedLoop == 1);
			}

			std::vector<glm::vec3> knots;
			const auto& children = Hierarchy::ChildrenOf(reg, splineEnt);
			for (const entt::entity child : children)
			{
				if (const auto* ctr = reg.try_get<TransformComponent>(child))
					knots.push_back(ctr->Location);
			}
			if (knots.size() < 2)
			{
				knots.push_back({ -15.0f, 0.05f, -6.0f });
				knots.push_back({  -5.0f, 0.25f,  4.0f });
				knots.push_back({   5.0f, 0.35f, -3.0f });
				knots.push_back({  15.0f, 0.10f,  6.0f });
			}
			for (const auto& pt : knots)
				spline.AddPoint(pt);
			return spline;
		}

		ScriptValue SplineAddPointImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.AddPoint requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[0];
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 0);
			const float x = static_cast<float>(RequireNum("Spline", method, args, count, 1));
			const float y = static_cast<float>(RequireNum("Spline", method, args, count, 2));
			const float z = static_cast<float>(RequireNum("Spline", method, args, count, 3));

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(splineEnt)) return ScriptValue::Boolean(false);

			auto executeAdd = [&]() -> bool
			{
				if (!reg.all_of<SplineComponent>(splineEnt))
					reg.emplace<SplineComponent>(splineEnt);
				const std::size_t knotIdx = Hierarchy::ChildrenOf(reg, splineEnt).size();
				Entity knot = Entity::CreateEntity(scene, "SplineKnot_" + std::to_string(knotIdx));
				auto& tr = knot.HasComponent<TransformComponent>() ? knot.GetComponent<TransformComponent>() : knot.AddComponent<TransformComponent>();
				tr.Location = glm::vec3(x, y, z);
				tr.Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
				return Hierarchy::SetParent(reg, static_cast<entt::entity>(knot), splineEnt);
			};

			bool ok = false;
			if (scene->IsActive() && scene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*scene);
				ok = executeAdd();
			}
			else
			{
				ok = executeAdd();
			}
			return ScriptValue::Boolean(ok);
		}

		ScriptValue SplineClearPointsImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.ClearPoints requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[1];
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 0);

			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			if (!reg.valid(splineEnt)) return ScriptValue::Boolean(false);
			const std::vector<entt::entity> children = Hierarchy::ChildrenOf(reg, splineEnt);
			for (entt::entity child : children)
			{
				Entity::DestroyEntity(scene, Entity(scene, child));
			}
			return ScriptValue::Boolean(true);
		}

		ScriptValue SplineSetClosedImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.SetClosed requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[2];
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 0);
			const bool closed = OptionalBoolean(args, count, 1, true);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* comp = reg.try_get<SplineComponent>(splineEnt);
			if (!comp) return ScriptValue::Boolean(false);
			comp->ClosedLoop = closed ? 1 : 0;
			return ScriptValue::Boolean(true);
		}

		ScriptValue SplineGetLengthImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.GetLength requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[3];
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 0);

			glm::vec3 origin(0.0f);
			Spline3D spline = BuildSplineFromEntity(*scene, splineEnt, origin);
			return ScriptValue::Number(static_cast<double>(spline.GetTotalLength()));
		}

		ScriptValue SplineSampleAtDistanceImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.SampleAtDistance requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[4];
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 0);
			float dist = static_cast<float>(RequireNum("Spline", method, args, count, 1));

			glm::vec3 origin(0.0f);
			Spline3D spline = BuildSplineFromEntity(*scene, splineEnt, origin);
			const float totalLen = spline.GetTotalLength();
			if (spline.IsClosedLoop() && totalLen > 1e-4f)
			{
				dist = std::fmod(dist, totalLen);
				if (dist < 0.0f) dist += totalLen;
			}
			glm::vec3 localPos(0.0f), tangent(0.0f, 0.0f, -1.0f);
			spline.SampleAtDistance(dist, localPos, tangent);
			const glm::vec3 worldPos = origin + localPos;

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(worldPos.x));
			res.SetField("y", ScriptValue::Number(worldPos.y));
			res.SetField("z", ScriptValue::Number(worldPos.z));
			res.SetField("dirX", ScriptValue::Number(tangent.x));
			res.SetField("dirY", ScriptValue::Number(tangent.y));
			res.SetField("dirZ", ScriptValue::Number(tangent.z));
			return res.ToValue();
		}

		ScriptValue SplineMoveAlongImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) throw std::logic_error("Spline.MoveAlong requires an active scene");
			const auto& method = GameplayCoreServiceBindings(nullptr)[5].Methods[5];
			entt::entity followerEnt = RequireEntityId("Spline", method, args, count, 0);
			entt::entity splineEnt = RequireEntityId("Spline", method, args, count, 1);
			float dist = static_cast<float>(RequireNum("Spline", method, args, count, 2));
			const bool alignRot = OptionalBoolean(args, count, 3, true);

			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			auto* tr = reg.try_get<TransformComponent>(followerEnt);
			if (!tr) return ScriptValue::Nil();

			glm::vec3 origin(0.0f);
			Spline3D spline = BuildSplineFromEntity(*scene, splineEnt, origin);
			const float totalLen = spline.GetTotalLength();
			if (spline.IsClosedLoop() && totalLen > 1e-4f)
			{
				dist = std::fmod(dist, totalLen);
				if (dist < 0.0f) dist += totalLen;
			}

			glm::vec3 localPos(0.0f), tangent(0.0f, 0.0f, -1.0f);
			spline.SampleAtDistance(dist, localPos, tangent);
			tr->Location = origin + localPos;
			if (alignRot && glm::dot(tangent, tangent) > 1e-6f)
			{
				const glm::vec3 fwd = glm::normalize(tangent);
				glm::vec3 up(0.0f, 1.0f, 0.0f);
				if (std::abs(glm::dot(fwd, up)) > 0.999f)
					up = glm::vec3(0.0f, 0.0f, 1.0f);
				TransformSystem::SetRotation(*tr, glm::quatLookAt(fwd, up));
			}
			tr->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);

			ScriptTableRef res = ScriptEngine::GetState().CreateTable();
			res.SetField("x", ScriptValue::Number(tr->Location.x));
			res.SetField("y", ScriptValue::Number(tr->Location.y));
			res.SetField("z", ScriptValue::Number(tr->Location.z));
			res.SetField("dirX", ScriptValue::Number(tangent.x));
			res.SetField("dirY", ScriptValue::Number(tangent.y));
			res.SetField("dirZ", ScriptValue::Number(tangent.z));
			return res.ToValue();
		}
		static const ScriptServiceParam healthGetParams[] = {
			{ "entityId", "number", ScriptServiceArgType::Number, true, "Target entity ID or Entity object." }
		};
		static const ScriptServiceParam healthDamageParams[] = {
			{ "targetId", "number", ScriptServiceArgType::Number, true, "Target entity ID." },
			{ "amount", "number", ScriptServiceArgType::Number, true, "Raw damage amount." },
			{ "damageType", "number", ScriptServiceArgType::Number, false, "Damage type (0=Physical, 1=Fire, 2=TrueDamage, 3=Custom)." },
			{ "flags", "number", ScriptServiceArgType::Number, false, "Damage flags (1=IgnoreArmor, 2=IgnoreShield, 4=IgnoreInvulnerability)." },
			{ "tag", "string", ScriptServiceArgType::String, false, "Optional damage tag name (e.g. Damage.Fire)." }
		};
		static const ScriptServiceParam healthHealParams[] = {
			{ "targetId", "number", ScriptServiceArgType::Number, true, "Target entity ID." },
			{ "amount", "number", ScriptServiceArgType::Number, true, "Healing amount." }
		};
		static const ScriptServiceParam healthModeParams[] = {
			{ "targetId", "number", ScriptServiceArgType::Number, true, "Target entity ID." },
			{ "mode", "number", ScriptServiceArgType::Number, true, "Mitigation mode (0=Hyperbolic, 1=Flat, 2=Percentage)." }
		};

		static const ScriptServiceMethod healthMethods[] = {
			{ "Get", [](const ScriptValue* args, std::size_t count) { return HealthGetImpl(args, count); }, healthGetParams, 1, 1, "table", "Query entity health status." },
			{ "Damage", [](const ScriptValue* args, std::size_t count) { return HealthDamageImpl(args, count); }, healthDamageParams, 5, 2, "number", "Apply mitigated damage to target entity." },
			{ "Heal", [](const ScriptValue* args, std::size_t count) { return HealthHealImpl(args, count); }, healthHealParams, 2, 2, "number", "Heal target entity up to MaxHealth." },
			{ "SetMitigationMode", [](const ScriptValue* args, std::size_t count) { return HealthSetMitigationModeImpl(args, count); }, healthModeParams, 2, 2, "boolean", "Set damage mitigation formula mode (0=Hyperbolic, 1=Flat, 2=Percentage)." }
		};

		static const ScriptServiceParam soSlotParams[] = {
			{ "smartObjectId", "number", ScriptServiceArgType::Number, true, "Smart object entity ID." },
			{ "userId", "number", ScriptServiceArgType::Number, true, "User entity ID." }
		};
		static const ScriptServiceParam soSingleParams[] = {
			{ "smartObjectId", "number", ScriptServiceArgType::Number, true, "Smart object entity ID." }
		};

		static const ScriptServiceMethod soMethods[] = {
			{ "Claim", [](const ScriptValue* args, std::size_t count) { return SmartObjectClaimImpl(args, count); }, soSlotParams, 2, 2, "boolean", "Claim an available interaction slot." },
			{ "Use", [](const ScriptValue* args, std::size_t count) { return SmartObjectUseImpl(args, count); }, soSlotParams, 2, 2, "boolean", "Begin using an interaction slot." },
			{ "Release", [](const ScriptValue* args, std::size_t count) { return SmartObjectReleaseImpl(args, count); }, soSingleParams, 1, 1, "boolean", "Release an interaction slot." },
			{ "GetState", [](const ScriptValue* args, std::size_t count) { return SmartObjectGetStateImpl(args, count); }, soSingleParams, 1, 1, "number", "Query interaction slot state (0=Available, 1=Claimed, 2=InUse, 3=Cooldown)." },
			{ "GetPosition", [](const ScriptValue* args, std::size_t count) { return SmartObjectGetPositionImpl(args, count); }, soSingleParams, 1, 1, "table", "Get interaction slot world position." }
		};

		static const ScriptServiceParam tweenMove3DParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Target X coordinate." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Target Y coordinate." },
			{ "z", "number", ScriptServiceArgType::Number, true, "Target Z coordinate." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.25)." },
			{ "ease", "string", ScriptServiceArgType::String, false, "Easing curve ('linear', 'easeIn', 'easeOut', 'easeInOut', 'backOut', 'bounceOut')." }
		};
		static const ScriptServiceParam tweenMove2DParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Target X coordinate." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Target Y coordinate." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.25)." },
			{ "ease", "string", ScriptServiceArgType::String, false, "Easing curve ('linear', 'easeIn', 'easeOut', 'easeInOut', 'backOut', 'bounceOut')." }
		};
		static const ScriptServiceParam tweenScaleParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "sx", "number", ScriptServiceArgType::Number, true, "Target scale X." },
			{ "sy", "number", ScriptServiceArgType::Number, false, "Target scale Y (defaults to sx)." },
			{ "sz", "number", ScriptServiceArgType::Number, false, "Target scale Z (defaults to 1.0)." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.25)." },
			{ "ease", "string", ScriptServiceArgType::String, false, "Easing curve." }
		};
		static const ScriptServiceParam tweenPunchParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "punchX", "number", ScriptServiceArgType::Number, true, "Additive scale punch X (e.g. 0.25 for +25% squash/stretch)." },
			{ "punchY", "number", ScriptServiceArgType::Number, false, "Additive scale punch Y (defaults to punchX)." },
			{ "punchZ", "number", ScriptServiceArgType::Number, false, "Additive scale punch Z (default 0.0)." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.22)." }
		};
		static const ScriptServiceParam tweenColorParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "r", "number", ScriptServiceArgType::Number, true, "Target red [0, 1]." },
			{ "g", "number", ScriptServiceArgType::Number, true, "Target green [0, 1]." },
			{ "b", "number", ScriptServiceArgType::Number, true, "Target blue [0, 1]." },
			{ "a", "number", ScriptServiceArgType::Number, false, "Target alpha [0, 1] (default 1.0)." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.25)." },
			{ "ease", "string", ScriptServiceArgType::String, false, "Easing curve." }
		};
		static const ScriptServiceParam tweenFlashParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Entity or ID." },
			{ "r", "number", ScriptServiceArgType::Number, true, "Flash red [0, 1]." },
			{ "g", "number", ScriptServiceArgType::Number, true, "Flash green [0, 1]." },
			{ "b", "number", ScriptServiceArgType::Number, true, "Flash blue [0, 1]." },
			{ "a", "number", ScriptServiceArgType::Number, false, "Flash alpha [0, 1] (default 1.0)." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Fade-back duration in seconds (default 0.16)." }
		};
		static const ScriptServiceParam tweenUiParams[] = {
			{ "nodeId", "string", ScriptServiceArgType::String, true, "Declarative .wui node ID." },
			{ "prop", "string", ScriptServiceArgType::String, true, "Numeric property name (e.g. 'value', 'opacity', 'x', 'y')." },
			{ "targetValue", "number", ScriptServiceArgType::Number, true, "Target numeric property value." },
			{ "duration", "number", ScriptServiceArgType::Number, false, "Duration in seconds (default 0.25)." },
			{ "ease", "string", ScriptServiceArgType::String, false, "Easing curve." }
		};
		static const ScriptServiceParam tweenCancelParams[] = {
			{ "entityOrTweenId", "Entity", ScriptServiceArgType::Number, true, "Entity handle or numeric tween ID to cancel." }
		};
		static const ScriptServiceParam tweenStepParams[] = {
			{ "dt", "number", ScriptServiceArgType::Number, true, "Delta time in seconds." }
		};

		static const ScriptServiceMethod tweenMethods[] = {
			{ "Move", [](const ScriptValue* args, std::size_t count) { return TweenMoveImpl(args, count); }, tweenMove3DParams, 6, 4, "number", "Smoothly tween an entity's 3D position over duration." },
			{ "Move2D", [](const ScriptValue* args, std::size_t count) { return TweenMove2DImpl(args, count); }, tweenMove2DParams, 5, 3, "number", "Smoothly tween an entity's 2D XY position over duration." },
			{ "Scale", [](const ScriptValue* args, std::size_t count) { return TweenScaleImpl(args, count); }, tweenScaleParams, 6, 2, "number", "Smoothly tween an entity's scale over duration." },
			{ "PunchScale", [](const ScriptValue* args, std::size_t count) { return TweenPunchScaleImpl(args, count); }, tweenPunchParams, 5, 2, "number", "Apply an elastic squash-and-stretch scale punch that automatically returns to the original scale." },
			{ "RotateEuler", [](const ScriptValue* args, std::size_t count) { return TweenRotateEulerImpl(args, count); }, tweenMove3DParams, 6, 4, "number", "Smoothly tween an entity's Euler rotation in degrees." },
			{ "Color", [](const ScriptValue* args, std::size_t count) { return TweenColorImpl(args, count); }, tweenColorParams, 7, 4, "number", "Smoothly tween an entity's Sprite or MeshRenderer RGBA color." },
			{ "FlashColor", [](const ScriptValue* args, std::size_t count) { return TweenFlashColorImpl(args, count); }, tweenFlashParams, 6, 4, "number", "Immediately flash an entity's Sprite or MeshRenderer color and smoothly fade back to its original color." },
			{ "Ui", [](const ScriptValue* args, std::size_t count) { return TweenUiImpl(args, count); }, tweenUiParams, 5, 3, "number", "Smoothly tween a declarative .wui node's numeric property (e.g. 'value', 'opacity')." },
			{ "Cancel", [](const ScriptValue* args, std::size_t count) { return TweenCancelImpl(args, count); }, tweenCancelParams, 1, 1, "boolean", "Cancel active tweens for an entity or tween ID." },
			{ "ClearAll", [](const ScriptValue* args, std::size_t count) { return TweenClearAllImpl(args, count); }, nullptr, 0, 0, "", "Cancel all active tweens." },
			{ "Step", [](const ScriptValue* args, std::size_t count) { return TweenStepImpl(args, count); }, tweenStepParams, 1, 1, "", "Manually advance active tweens and sprite grid animations by dt seconds." }
		};

		static const ScriptServiceParam spriteColorParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "r", "number", ScriptServiceArgType::Number, true, "Red [0, 1]." },
			{ "g", "number", ScriptServiceArgType::Number, true, "Green [0, 1]." },
			{ "b", "number", ScriptServiceArgType::Number, true, "Blue [0, 1]." },
			{ "a", "number", ScriptServiceArgType::Number, false, "Alpha [0, 1] (default 1.0)." }
		};
		static const ScriptServiceParam spriteFlipParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "flipX", "boolean", ScriptServiceArgType::Boolean, true, "Flip horizontally." },
			{ "flipY", "boolean", ScriptServiceArgType::Boolean, false, "Optional flip vertically." }
		};
		static const ScriptServiceParam spriteSheetFrameParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "cols", "number", ScriptServiceArgType::Number, true, "Number of columns in the spritesheet." },
			{ "rows", "number", ScriptServiceArgType::Number, true, "Number of rows in the spritesheet." },
			{ "frameIndex", "number", ScriptServiceArgType::Number, true, "0-based frame index to display." }
		};
		static const ScriptServiceParam spritePlayGridParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "cols", "number", ScriptServiceArgType::Number, true, "Spritesheet column count." },
			{ "rows", "number", ScriptServiceArgType::Number, true, "Spritesheet row count." },
			{ "startFrame", "number", ScriptServiceArgType::Number, true, "0-based start frame index." },
			{ "endFrame", "number", ScriptServiceArgType::Number, true, "0-based inclusive end frame index." },
			{ "fps", "number", ScriptServiceArgType::Number, false, "Frames per second (default 12)." },
			{ "loop", "boolean", ScriptServiceArgType::Boolean, false, "Loop playback (default true)." }
		};
		static const ScriptServiceParam spritePlayParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "animPath", "string", ScriptServiceArgType::String, true, "Path to .wanim asset." },
			{ "speed", "number", ScriptServiceArgType::Number, false, "Playback speed multiplier (default 1.0)." },
			{ "loop", "boolean", ScriptServiceArgType::Boolean, false, "Loop playback (default true)." }
		};
		static const ScriptServiceParam spriteSingleParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." }
		};
		static const ScriptServiceParam spriteOrderParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target Sprite entity." },
			{ "orderInLayer", "number", ScriptServiceArgType::Number, true, "Order within sorting layer." },
			{ "sortingLayer", "number", ScriptServiceArgType::Number, false, "Optional sorting layer index." }
		};

		static const ScriptServiceMethod spriteMethods[] = {
			{ "SetColor", [](const ScriptValue* args, std::size_t count) { return SpriteSetColorImpl(args, count); }, spriteColorParams, 5, 4, "boolean", "Set the RGBA tint color of a 2D Sprite entity." },
			{ "SetFlip", [](const ScriptValue* args, std::size_t count) { return SpriteSetFlipImpl(args, count); }, spriteFlipParams, 3, 2, "boolean", "Set horizontal/vertical flip on a 2D Sprite entity." },
			{ "SetSheetFrame", [](const ScriptValue* args, std::size_t count) { return SpriteSetSheetFrameImpl(args, count); }, spriteSheetFrameParams, 4, 4, "boolean", "Slice a texture into a cols x rows grid and display the 0-based frameIndex without needing a .watlas file." },
			{ "PlayGrid", [](const ScriptValue* args, std::size_t count) { return SpritePlayGridImpl(args, count); }, spritePlayGridParams, 7, 5, "boolean", "Automatically animate a 2D Sprite across a cols x rows spritesheet frame range [startFrame..endFrame] at fps." },
			{ "Play", [](const ScriptValue* args, std::size_t count) { return SpritePlayImpl(args, count); }, spritePlayParams, 4, 2, "boolean", "Play a .wanim sprite animation asset on the entity." },
			{ "Stop", [](const ScriptValue* args, std::size_t count) { return SpriteStopImpl(args, count); }, spriteSingleParams, 1, 1, "boolean", "Stop active spritesheet grid or .wanim playback on the entity." },
			{ "SetSortingOrder", [](const ScriptValue* args, std::size_t count) { return SpriteSetSortingOrderImpl(args, count); }, spriteOrderParams, 3, 2, "boolean", "Set 2D Sprite OrderInLayer and optional SortingLayer." }
		};

		static const ScriptServiceParam navBakeParams[] = {
			{ "voxelSize", "number", ScriptServiceArgType::Number, false, "Voxel step size in meters (default 1.0)." },
			{ "agentRadius", "number", ScriptServiceArgType::Number, false, "Navigation agent radius (default 0.5)." },
			{ "agentHeight", "number", ScriptServiceArgType::Number, false, "Navigation agent height (default 2.0)." }
		};
		static const ScriptServiceParam navFindPathParams[] = {
			{ "startX", "number", ScriptServiceArgType::Number, true, "Start X." },
			{ "startY", "number", ScriptServiceArgType::Number, true, "Start Y." },
			{ "startZ", "number", ScriptServiceArgType::Number, true, "Start Z." },
			{ "endX", "number", ScriptServiceArgType::Number, true, "Destination X." },
			{ "endY", "number", ScriptServiceArgType::Number, true, "Destination Y." },
			{ "endZ", "number", ScriptServiceArgType::Number, true, "Destination Z." }
		};
		static const ScriptServiceParam navMoveToParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Agent Entity or ID." },
			{ "targetX", "number", ScriptServiceArgType::Number, true, "Target X." },
			{ "targetY", "number", ScriptServiceArgType::Number, true, "Target Y." },
			{ "targetZ", "number", ScriptServiceArgType::Number, true, "Target Z." },
			{ "speed", "number", ScriptServiceArgType::Number, false, "Movement speed in m/s (default 4.5)." },
			{ "dt", "number", ScriptServiceArgType::Number, false, "Frame delta time (default 0.016)." },
			{ "stoppingDist", "number", ScriptServiceArgType::Number, false, "Arrival threshold distance (default 0.25)." }
		};
		static const ScriptServiceParam navSampleParams[] = {
			{ "x", "number", ScriptServiceArgType::Number, true, "Query X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Query Y." },
			{ "z", "number", ScriptServiceArgType::Number, true, "Query Z." },
			{ "maxDist", "number", ScriptServiceArgType::Number, false, "Max search radius (default 10.0)." }
		};

		static const ScriptServiceMethod navMethods[] = {
			{ "Bake", [](const ScriptValue* args, std::size_t count) { return NavBakeImpl(args, count); }, navBakeParams, 3, 0, "number", "Bake 3D NavMesh from active scene geometry and return walkable polygon count." },
			{ "FindPath", [](const ScriptValue* args, std::size_t count) { return NavFindPathImpl(args, count); }, navFindPathParams, 6, 6, "table", "Compute a 3D A* + Funnel smoothed path and return an array of {x, y, z} waypoints." },
			{ "MoveTo", [](const ScriptValue* args, std::size_t count) { return NavMoveToImpl(args, count); }, navMoveToParams, 7, 4, "table", "Advance a 3D entity along the NavMesh path toward target and return {arrived, x, y, z, remainingDistance}." },
			{ "SamplePosition", [](const ScriptValue* args, std::size_t count) { return NavSamplePositionImpl(args, count); }, navSampleParams, 4, 3, "table", "Project a 3D point onto the nearest walkable NavMesh surface and return {valid, x, y, z}." }
		};

		static const ScriptServiceParam splineAddPointParams[] = {
			{ "splineEntity", "Entity", ScriptServiceArgType::Number, true, "Spline Entity or ID." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Local knot X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Local knot Y." },
			{ "z", "number", ScriptServiceArgType::Number, true, "Local knot Z." }
		};
		static const ScriptServiceParam splineSingleParams[] = {
			{ "splineEntity", "Entity", ScriptServiceArgType::Number, true, "Spline Entity or ID." }
		};
		static const ScriptServiceParam splineClosedParams[] = {
			{ "splineEntity", "Entity", ScriptServiceArgType::Number, true, "Spline Entity or ID." },
			{ "closed", "boolean", ScriptServiceArgType::Boolean, true, "Whether the spline forms a closed loop." }
		};
		static const ScriptServiceParam splineSampleParams[] = {
			{ "splineEntity", "Entity", ScriptServiceArgType::Number, true, "Spline Entity or ID." },
			{ "distance", "number", ScriptServiceArgType::Number, true, "Arc-length distance in meters along the spline." }
		};
		static const ScriptServiceParam splineMoveAlongParams[] = {
			{ "followerEntity", "Entity", ScriptServiceArgType::Number, true, "Entity to move along the spline." },
			{ "splineEntity", "Entity", ScriptServiceArgType::Number, true, "Spline Entity or ID." },
			{ "distance", "number", ScriptServiceArgType::Number, true, "Arc-length distance in meters along the spline." },
			{ "alignRotation", "boolean", ScriptServiceArgType::Boolean, false, "Align follower 3D rotation to spline tangent (default true)." }
		};

		static const ScriptServiceMethod splineMethods[] = {
			{ "AddPoint", [](const ScriptValue* args, std::size_t count) { return SplineAddPointImpl(args, count); }, splineAddPointParams, 4, 4, "boolean", "Add a 3D control knot to a Spline entity." },
			{ "ClearPoints", [](const ScriptValue* args, std::size_t count) { return SplineClearPointsImpl(args, count); }, splineSingleParams, 1, 1, "boolean", "Clear all custom control knots on a Spline entity." },
			{ "SetClosed", [](const ScriptValue* args, std::size_t count) { return SplineSetClosedImpl(args, count); }, splineClosedParams, 2, 2, "boolean", "Set whether the 3D spline forms a closed loop." },
			{ "GetLength", [](const ScriptValue* args, std::size_t count) { return SplineGetLengthImpl(args, count); }, splineSingleParams, 1, 1, "number", "Return the total arc-length of the 3D spline in meters." },
			{ "SampleAtDistance", [](const ScriptValue* args, std::size_t count) { return SplineSampleAtDistanceImpl(args, count); }, splineSampleParams, 2, 2, "table", "Sample world position and tangent at arc-length distance; returns {x, y, z, dirX, dirY, dirZ}." },
			{ "MoveAlong", [](const ScriptValue* args, std::size_t count) { return SplineMoveAlongImpl(args, count); }, splineMoveAlongParams, 4, 3, "table", "Move an entity to arc-length distance along a 3D spline and optionally align its rotation; returns {x, y, z, dirX, dirY, dirZ}." }
		};

		// ---- AnimGraph (PlayMontage / StopMontage / IsMontagePlaying / Parameters) ----
		ScriptValue AnimGraphPlayMontageImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 2) throw std::logic_error("AnimGraph.PlayMontage expects (entity, clipName, blendIn?, blendOut?, weight?, isAdditive?)");
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return ScriptValue::Boolean(false);
			double entNum = 0.0;
			if (!args[0].AsNumber(&entNum)) return ScriptValue::Boolean(false);
			const entt::entity e = static_cast<entt::entity>(static_cast<uint32_t>(entNum));
			std::string clipName;
			if (!args[1].AsString(&clipName) || clipName.empty()) return ScriptValue::Boolean(false);

			AnimMontageRequest req;
			req.ClipName = clipName;
			double d = 0.0;
			bool b = false;
			if (count >= 3 && args[2].AsNumber(&d)) req.BlendIn = static_cast<float>(d);
			if (count >= 4 && args[3].AsNumber(&d)) req.BlendOut = static_cast<float>(d);
			if (count >= 5 && args[4].AsNumber(&d)) req.Weight = static_cast<float>(d);
			if (count >= 6 && args[5].AsBool(&b)) req.IsAdditive = b;
			return ScriptValue::Boolean(AnimGraphSystem::PlayMontage(*scene, e, req));
		}

		ScriptValue AnimGraphStopMontageImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1) throw std::logic_error("AnimGraph.StopMontage expects (entity, blendOut?)");
			double entNum = 0.0;
			if (!args[0].AsNumber(&entNum)) return ScriptValue::Boolean(false);
			float blendOut = 0.15f;
			double d = 0.0;
			if (count >= 2 && args[1].AsNumber(&d)) blendOut = static_cast<float>(d);
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return ScriptValue::Boolean(false);
			AnimGraphSystem::StopMontage(*scene, static_cast<entt::entity>(static_cast<uint32_t>(entNum)), blendOut);
			return ScriptValue::Boolean(true);
		}

		ScriptValue AnimGraphIsMontagePlayingImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1) throw std::logic_error("AnimGraph.IsMontagePlaying expects (entity)");
			double entNum = 0.0;
			if (!args[0].AsNumber(&entNum)) return ScriptValue::Boolean(false);
			return ScriptValue::Boolean(AnimGraphSystem::IsMontagePlaying(static_cast<entt::entity>(static_cast<uint32_t>(entNum))));
		}

		ScriptValue AnimGraphSetParameterImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 3) throw std::logic_error("AnimGraph.SetParameter expects (entity, name, value)");
			double entNum = 0.0, val = 0.0;
			std::string name;
			if (!args[0].AsNumber(&entNum) || !args[1].AsString(&name) || !args[2].AsNumber(&val))
				return ScriptValue::Boolean(false);
			return ScriptValue::Boolean(AnimGraphSystem::SetParameter(
				static_cast<entt::entity>(static_cast<uint32_t>(entNum)), name, static_cast<float>(val)));
		}

		ScriptValue AnimGraphGetStateImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1) throw std::logic_error("AnimGraph.GetState expects (entity)");
			double entNum = 0.0;
			if (!args[0].AsNumber(&entNum)) return ScriptValue::String("");
			AnimGraphRuntimeInfo info;
			if (!AnimGraphSystem::GetRuntimeInfo(static_cast<entt::entity>(static_cast<uint32_t>(entNum)), info))
				return ScriptValue::String("");
			return ScriptValue::String(info.CurrentState);
		}

		// ---- MotionMatching (SetDesiredVelocity / GetState) ----
		ScriptValue MotionMatchingSetDesiredVelocityImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 4) throw std::logic_error("MotionMatching.SetDesiredVelocity expects (entity, vx, vy, vz, facingDeg?)");
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return ScriptValue::Boolean(false);
			double entNum = 0.0, vx = 0.0, vy = 0.0, vz = 0.0;
			if (!args[0].AsNumber(&entNum) || !args[1].AsNumber(&vx) || !args[2].AsNumber(&vy) || !args[3].AsNumber(&vz))
				return ScriptValue::Boolean(false);
			const entt::entity e = static_cast<entt::entity>(static_cast<uint32_t>(entNum));
			auto& reg = scene->GetRegistry();
			if (!reg.valid(e) || !reg.all_of<MotionMatchingComponent>(e))
				return ScriptValue::Boolean(false);
			auto& mm = reg.get<MotionMatchingComponent>(e);
			mm.DesiredVelocity = glm::vec3(static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vz));
			double fDeg = 0.0;
			if (count >= 5 && args[4].AsNumber(&fDeg))
				mm.DesiredFacingDeg = static_cast<float>(fDeg);
			return ScriptValue::Boolean(true);
		}

		ScriptValue MotionMatchingGetStateImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1) throw std::logic_error("MotionMatching.GetState expects (entity)");
			Scene* scene = ScriptEngine::GetActiveScene();
			ScriptTableRef tbl = ScriptEngine::GetState().CreateTable();
			double entNum = 0.0;
			if (!scene || !args[0].AsNumber(&entNum)) return tbl.ToValue();
			const entt::entity e = static_cast<entt::entity>(static_cast<uint32_t>(entNum));
			const auto& reg = static_cast<const Scene&>(*scene).GetRegistry();
			if (!reg.valid(e) || !reg.all_of<MotionMatchingComponent>(e)) return tbl.ToValue();
			const auto& mm = reg.get<MotionMatchingComponent>(e);
			tbl.SetField("loaded", ScriptValue::Boolean(mm.DatabaseLoaded != 0));
			tbl.SetField("clipIndex", ScriptValue::Number(static_cast<double>(mm.ActiveClipIndex)));
			tbl.SetField("clipName", ScriptValue::String(MotionMatchingSystem::GetActiveClipName(e)));
			tbl.SetField("clipTime", ScriptValue::Number(static_cast<double>(mm.CurrentClipTime)));
			tbl.SetField("matchCost", ScriptValue::Number(static_cast<double>(mm.LastMatchCost)));
			tbl.SetField("poseCount", ScriptValue::Number(static_cast<double>(mm.TotalPoseCount)));
			return tbl.ToValue();
		}

		static const ScriptServiceParam animPlayMontageParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target character entity with AnimGraphComponent." },
			{ "clipName", "string", ScriptServiceArgType::String, true, "Clip name or .wclip path to play as montage." },
			{ "blendIn", "number", ScriptServiceArgType::Number, false, "Blend-in duration in seconds (default 0.12)." },
			{ "blendOut", "number", ScriptServiceArgType::Number, false, "Blend-out duration in seconds (default 0.18)." },
			{ "weight", "number", ScriptServiceArgType::Number, false, "Overlay blend weight [0..1] (default 1.0)." },
			{ "isAdditive", "boolean", ScriptServiceArgType::Boolean, false, "Apply as additive delta over base pose (default false)." }
		};
		static const ScriptServiceParam animStopMontageParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target character entity." },
			{ "blendOut", "number", ScriptServiceArgType::Number, false, "Blend-out duration in seconds (default 0.15)." }
		};
		static const ScriptServiceParam animEntityOnlyParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target character entity." }
		};
		static const ScriptServiceParam animSetParamParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target character entity." },
			{ "name", "string", ScriptServiceArgType::String, true, "Graph parameter name." },
			{ "value", "number", ScriptServiceArgType::Number, true, "Float parameter value." }
		};
		static const ScriptServiceMethod animGraphMethods[] = {
			{ "PlayMontage", [](const ScriptValue* args, std::size_t count) { return AnimGraphPlayMontageImpl(args, count); }, animPlayMontageParams, 6, 2, "boolean", "Play a one-shot AnimMontage overlay on a character's AnimGraph." },
			{ "StopMontage", [](const ScriptValue* args, std::size_t count) { return AnimGraphStopMontageImpl(args, count); }, animStopMontageParams, 2, 1, "boolean", "Fade out and stop the active AnimMontage on a character." },
			{ "IsMontagePlaying", [](const ScriptValue* args, std::size_t count) { return AnimGraphIsMontagePlayingImpl(args, count); }, animEntityOnlyParams, 1, 1, "boolean", "Return true if a Montage is currently active on the character." },
			{ "SetParameter", [](const ScriptValue* args, std::size_t count) { return AnimGraphSetParameterImpl(args, count); }, animSetParamParams, 3, 3, "boolean", "Set a float parameter on a character's live AnimGraph." },
			{ "GetState", [](const ScriptValue* args, std::size_t count) { return AnimGraphGetStateImpl(args, count); }, animEntityOnlyParams, 1, 1, "string", "Return the name of the currently active AnimGraph state." }
		};

		static const ScriptServiceParam mmSetVelParams[] = {
			{ "entity", "Entity", ScriptServiceArgType::Number, true, "Target character entity with MotionMatchingComponent." },
			{ "vx", "number", ScriptServiceArgType::Number, true, "Desired world velocity X (m/s)." },
			{ "vy", "number", ScriptServiceArgType::Number, true, "Desired world velocity Y (m/s)." },
			{ "vz", "number", ScriptServiceArgType::Number, true, "Desired world velocity Z (m/s)." },
			{ "facingDeg", "number", ScriptServiceArgType::Number, false, "Optional desired facing yaw in degrees." }
		};
		static const ScriptServiceMethod motionMatchingMethods[] = {
			{ "SetDesiredVelocity", [](const ScriptValue* args, std::size_t count) { return MotionMatchingSetDesiredVelocityImpl(args, count); }, mmSetVelParams, 5, 4, "boolean", "Drive desired locomotion velocity and optional facing yaw for Motion Matching." },
			{ "GetState", [](const ScriptValue* args, std::size_t count) { return MotionMatchingGetStateImpl(args, count); }, animEntityOnlyParams, 1, 1, "table", "Return {loaded, clipIndex, clipName, clipTime, matchCost, poseCount} for the MotionMatching entity." }
		};

		static const ScriptServiceBinding gameplayBindingsTable[] = {
			{ "Health", "Generic gameplay health, damage mitigation, and healing service.", healthMethods, sizeof(healthMethods) / sizeof(healthMethods[0]) },
			{ "SmartObject", "Smart Object interaction slot reservation and querying service.", soMethods, sizeof(soMethods) / sizeof(soMethods[0]) },
			{ "Tween", "WorldEngine ECS property tweening, squash-and-stretch punch scale, hit color flash, and declarative UI animation service.", tweenMethods, sizeof(tweenMethods) / sizeof(tweenMethods[0]) },
			{ "Sprite", "2D Sprite tint, flip, spritesheet UV grid slicing, and flipbook animation service.", spriteMethods, sizeof(spriteMethods) / sizeof(spriteMethods[0]) },
			{ "Nav", "3D NavMesh baking, A* + Funnel pathfinding, and agent movement service.", navMethods, sizeof(navMethods) / sizeof(navMethods[0]) },
			{ "Spline", "3D parametric spline path authoring, arc-length sampling, and rail/patrol follower service.", splineMethods, sizeof(splineMethods) / sizeof(splineMethods[0]) },
			{ "AnimGraph", "3D skeletal AnimGraph parameter, state query, and one-shot AnimMontage overlay service.", animGraphMethods, sizeof(animGraphMethods) / sizeof(animGraphMethods[0]) },
			{ "MotionMatching", "27-dim Z-score Motion Matching locomotion trajectory steering and runtime query service.", motionMatchingMethods, sizeof(motionMatchingMethods) / sizeof(motionMatchingMethods[0]) }
		};

		bool RegisterServiceTable(ScriptBindingContext& bindings, const ScriptServiceBinding& service, std::string* error)
		{
			LuauVm* vm = bindings.Vm();
			if (!vm)
			{
				if (error) *error = std::string("cannot bind ") + service.Name + ": Luau VM is not available";
				return false;
			}
			ScriptTableRef table = vm->CreateTable();
			for (std::size_t index = 0; index < service.MethodCount; ++index)
			{
				const ScriptServiceMethod& method = service.Methods[index];
				if (!table.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
				{
					if (error) *error = std::string("failed to bind ") + std::string(service.Name) + "." + std::string(method.Name);
					return false;
				}
			}
			if (!table.SetMetaField("__newindex", bindings.CreateFunction(service.Name,
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					throw std::logic_error("service tables are read-only; use the documented methods");
				})))
			{
				if (error) *error = std::string("failed to lock the service table: ") + service.Name;
				return false;
			}
			if (!vm->SetGlobal(service.Name, table.ToValue()))
			{
				if (error) *error = std::string("failed to publish the service table: ") + service.Name;
				return false;
			}
			return true;
		}
	}

	void TickGameplayScriptKits(Scene& scene, float dt)
	{
		if (dt <= 0.0f) return;
		auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());

		auto& tweens = GetActiveTweens();
		for (std::size_t i = 0; i < tweens.size(); )
		{
			ActiveTween& tw = tweens[i];
			tw.Elapsed += dt;
			const float rawT = std::clamp(tw.Elapsed / std::max(0.0001f, tw.Duration), 0.0f, 1.0f);
			const float easedT = EvaluateEase(tw.Ease, rawT);
			bool finished = (tw.Elapsed >= tw.Duration);

			if (tw.Kind == TweenKind::UiProp)
			{
				const float val = tw.StartVal.x + (tw.TargetVal.x - tw.StartVal.x) * easedT;
				if (UiHost* host = UiHost::GetActive())
				{
					char buf[64];
					std::snprintf(buf, sizeof(buf), "%.4f", val);
					host->SetProperty(tw.UiNodeId, tw.UiPropName, buf);
				}
			}
			else
			{
				if (!reg.valid(tw.EntityHandle))
				{
					tweens.erase(tweens.begin() + static_cast<std::ptrdiff_t>(i));
					continue;
				}
				switch (tw.Kind)
				{
					case TweenKind::Move3D:
					case TweenKind::Move2D:
					{
						if (auto* tr = reg.try_get<TransformComponent>(tw.EntityHandle))
						{
							const glm::vec3 pos = glm::mix(glm::vec3(tw.StartVal), glm::vec3(tw.TargetVal), easedT);
							tr->Location = pos;
							tr->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
							if (scene.IsPhysics2DRunning() && reg.all_of<RigidBody2DComponent>(tw.EntityHandle))
								scene.SyncPhysicsBodyFromTransform(tw.EntityHandle);
						}
						break;
					}
					case TweenKind::Scale:
					{
						if (auto* tr = reg.try_get<TransformComponent>(tw.EntityHandle))
						{
							tr->Scale = glm::mix(glm::vec3(tw.StartVal), glm::vec3(tw.TargetVal), easedT);
							tr->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
						}
						break;
					}
					case TweenKind::PunchScale:
					{
						if (auto* tr = reg.try_get<TransformComponent>(tw.EntityHandle))
						{
							if (finished)
							{
								tr->Scale = glm::vec3(tw.StartVal);
							}
							else
							{
								const float damper = 1.0f - rawT;
								const float wave = std::sin(rawT * 3.14159265f);
								tr->Scale = glm::vec3(tw.StartVal) + glm::vec3(tw.TargetVal) * (damper * wave);
							}
							tr->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
						}
						break;
					}
					case TweenKind::RotateEuler:
					{
						if (auto* tr = reg.try_get<TransformComponent>(tw.EntityHandle))
						{
							const glm::vec3 euler = glm::mix(glm::vec3(tw.StartVal), glm::vec3(tw.TargetVal), easedT);
							TransformSystem::SetRotation(*tr, euler);
						}
						break;
					}
					case TweenKind::Color:
					case TweenKind::FlashColor:
					{
						const glm::vec4 col = glm::mix(tw.StartVal, tw.TargetVal, easedT);
						WriteEntityColor(reg, tw.EntityHandle, col);
						break;
					}
					default:
						break;
				}
			}

			if (finished)
				tweens.erase(tweens.begin() + static_cast<std::ptrdiff_t>(i));
			else
				++i;
		}

		auto& anims = GetSpriteGridAnims();
		for (auto it = anims.begin(); it != anims.end(); )
		{
			const entt::entity ent = static_cast<entt::entity>(it->first);
			if (!reg.valid(ent) || !reg.all_of<SpriteComponent>(ent))
			{
				it = anims.erase(it);
				continue;
			}
			ActiveSpriteGridAnim& anim = it->second;
			if (!anim.Playing)
			{
				++it;
				continue;
			}
			anim.Elapsed += dt;
			const int span = std::max(1, anim.EndFrame - anim.StartFrame + 1);
			const int rawSteps = static_cast<int>(std::floor(anim.Elapsed * anim.Fps));
			int frame = anim.StartFrame;
			if (anim.Loop)
			{
				frame = anim.StartFrame + (rawSteps % span);
			}
			else
			{
				if (rawSteps >= span - 1)
				{
					frame = anim.EndFrame;
					anim.Playing = false;
				}
				else
				{
					frame = anim.StartFrame + rawSteps;
				}
			}
			ApplySpriteGridFrame(reg.get<SpriteComponent>(ent), anim.Cols, anim.Rows, frame);
			++it;
		}

		ScriptTaskScheduler::Tick(scene, dt);
	}

	void ClearGameplayScriptKits()
	{
		GetActiveTweens().clear();
		GetSpriteGridAnims().clear();
		ScriptTaskScheduler::Reset();
	}

	const ScriptServiceBinding* GameplayCoreServiceBindings(std::size_t* count)
	{
		if (count) *count = sizeof(gameplayBindingsTable) / sizeof(gameplayBindingsTable[0]);
		return gameplayBindingsTable;
	}

	bool RegisterGameplayBindings(ScriptBindingContext& bindings, std::string* error)
	{
		std::size_t count = 0;
		const ScriptServiceBinding* services = GameplayCoreServiceBindings(&count);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (!RegisterServiceTable(bindings, services[index], error))
				return false;
		}
		if (error) error->clear();
		return true;
	}
}
