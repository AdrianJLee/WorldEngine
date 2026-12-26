#include "World/Script/Bindings/BindSimulation.h"

#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Network/NetSession.h"
#include "World/Network/NetSimulation.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"

#include <charconv>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>

namespace World
{
    namespace
    {
        using namespace Network;
        using Value = ScriptValue;
        using Arg = ScriptServiceArgType;

        struct Actor
        {
            NetMotion Motion;
            float Radius;
            uint32_t Mask;

            Actor(uint32_t hz, float speed, const glm::vec3& origin, float radius, uint32_t mask)
                : Motion(hz, speed, origin), Radius(radius), Mask(mask) {}
        };

        struct Simulation
        {
            std::map<uint32_t, Actor> Actors;
            std::unique_ptr<NetHistory> History;
            std::unique_ptr<NetTurn> Turn;
            Scene* Owner = nullptr;
            uint16_t Slot = 0, Generation = 0;
            uint32_t Epoch = 0;

            bool Alive() const
            {
                return Epoch == NetSession::Get().SceneEpoch() &&
                    (!Owner || Scene::IsSceneAlive(Owner, Slot, Generation));
            }
        };

        std::unique_ptr<Simulation> simulation;

        Simulation& CurrentSimulation()
        {
            Scene* scene = ScriptEngine::GetActiveScene();
            if (!simulation || !simulation->Alive() || (scene && scene != simulation->Owner))
            {
                simulation = std::make_unique<Simulation>();
                simulation->Epoch = NetSession::Get().SceneEpoch();
                if (scene)
                {
                    simulation->Owner = scene;
                    simulation->Slot = scene->GetSceneSlot();
                    simulation->Generation = scene->GetSceneGeneration();
                }
            }
            return *simulation;
        }

        uint32_t FixedHz()
        {
            const auto* app = Gameplay::GameApp::TryGet();
            return app ? app->Desc().FixedStepHz : PhysicsSettings::Get().FixedStepHz;
        }

        struct Args
        {
            const Value* Data;
            size_t Count;

            const Value& At(size_t i) const
            {
                if (i >= Count) throw std::invalid_argument("Missing simulation argument");
                return Data[i];
            }

            double Number(size_t i) const
            {
                double n = 0;
                if (!At(i).AsNumber(&n) || !std::isfinite(n))
                    throw std::invalid_argument("Expected finite number");
                return n;
            }

            uint64_t Integer(size_t i, uint64_t max = UINT32_MAX) const
            {
                const double n = Number(i);
                if (n < 0 || n > double(max) || std::floor(n) != n)
                    throw std::invalid_argument("Simulation integer out of range");
                return uint64_t(n);
            }

            uint32_t Id(size_t i) const { return uint32_t(Integer(i)); }
            uint64_t Tick(size_t i) const { return Integer(i, (uint64_t{1} << 53) - 1); }
            bool Present(size_t i) const { return i < Count && !Data[i].IsNil(); }

            uint64_t Object(size_t i) const
            {
                std::string text;
                if (!At(i).AsString(&text)) throw std::invalid_argument("Expected decimal UUID string");
                uint64_t id = 0;
                const auto end = text.data() + text.size();
                const auto parsed = std::from_chars(text.data(), end, id);
                if (!id || parsed.ec != std::errc{} || parsed.ptr != end)
                    throw std::invalid_argument("Invalid UUID");
                return id;
            }

            glm::vec3 Vector(size_t i) const
            {
                glm::vec3 v;
                if (!At(i).AsVector(&v) || !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                    throw std::invalid_argument("Expected finite vector");
                return v;
            }
        };

        Value MotionCall(const std::string& method, Args a)
        {
            auto& net = NetSession::Get();
            auto& sim = CurrentSimulation();
            const auto yes = Value::Boolean;
            if (method == "TrackEye")
            {
                if (!net.IsAuthority() || !sim.Owner) return yes(false);
                if (!sim.History) sim.History = std::make_unique<NetHistory>(FixedHz());
                const auto id = a.Object(0);
                if (!a.Present(1)) { sim.History->ForgetEye(id); return yes(true); }
                return yes(sim.History->TrackEye(id, a.Vector(1)));
            }
            if (method == "SampleHistory")
            {
                if (!net.IsAuthority() || !sim.History) return Value::Nil();
                uint64_t hit = 0;
                float distance = 0;
                glm::vec3 origin;
                if (!sim.History->SampleHistory(net.Tick(), a.Tick(0), a.Object(1), a.Vector(2),
                                                float(a.Number(3)), hit, distance, origin)) return Value::Nil();
                auto result = ScriptEngine::GetState().CreateTable();
                result.SetField("hit", Value::String(std::to_string(hit)));
                result.SetField("distance", Value::Number(distance));
                result.SetField("origin", Value::Vector(origin));
                return result.ToValue();
            }

            const auto id = a.Id(0);
            if (method == "Open")
            {
                const float radius = a.Present(3) ? float(a.Number(3)) : 0;
                const uint32_t mask = a.Present(4) ? a.Id(4) : UINT32_MAX;
                const float speed = float(a.Number(2));
                const auto origin = a.Vector(1);
                if (!id || (sim.Actors.size() >= 256 && !sim.Actors.count(id)) ||
                    !(radius >= 0 && radius <= 100) || (radius && (!net.IsAuthority() || !sim.Owner || !mask)) ||
                    !(speed > 0 && speed <= 1000) || glm::any(glm::greaterThan(glm::abs(origin), glm::vec3(1e6f))))
                    return yes(false);
                sim.Actors.erase(id);
                sim.Actors.try_emplace(id, FixedHz(), speed, origin, radius, mask);
                return yes(true);
            }
            if (method == "Close") return yes(sim.Actors.erase(id) != 0);
            auto it = sim.Actors.find(id);
            if (it == sim.Actors.end())
                return method == "SubmitInput" || method == "Snapshot" || method == "Reconcile" ? yes(false) : Value::Nil();
            auto& motion = it->second.Motion;
            if (method == "SubmitInput")
                return yes(motion.SubmitInput(a.Id(1), a.Vector(2), a.Present(3) ? a.Id(3) : 0));
            if (method == "Reconcile")
                return yes(!net.IsAuthority() && motion.Reconcile(a.Tick(1), a.Vector(2)));
            if (method == "Snapshot")
            {
                bool teleport = false;
                if (a.Present(3) && !a.At(3).AsBool(&teleport)) throw std::invalid_argument("Expected teleport flag");
                return yes(motion.Snapshot(a.Tick(1), net.Tick(), a.Vector(2), teleport));
            }
            if (method == "SampleRemote")
            {
                glm::vec3 position;
                const auto* app = Gameplay::GameApp::TryGet();
                const double tick = double(net.Tick()) + (app ? app->LastFixedStepAlpha() : 0.0f);
                return motion.SampleRemote(tick, a.Number(1), position) ? Value::Vector(position) : Value::Nil();
            }
            if (method == "NextEdge")
            {
                uint64_t tick = 0;
                uint32_t pressed = 0;
                if (!motion.NextEdge(tick, pressed)) return Value::Nil();
                auto result = ScriptEngine::GetState().CreateTable();
                result.SetField("tick", Value::Number(double(tick)));
                result.SetField("pressed", Value::Number(pressed));
                return result.ToValue();
            }
            if (method == "State")
            {
                auto result = ScriptEngine::GetState().CreateTable();
                result.SetField("tick", Value::Number(double(motion.Tick())));
                result.SetField("sequence", Value::Number(motion.Sequence()));
                result.SetField("position", Value::Vector(motion.Position()));
                result.SetField("pending", Value::Number(motion.PendingSteps()));
                result.SetField("correction", Value::Number(motion.LastCorrection()));
                result.SetField("clockOffset", Value::Number(motion.ClockOffset()));
                return result.ToValue();
            }
            throw std::invalid_argument("Unknown NetMotion method");
        }

        Value TurnCall(const std::string& method, Args a)
        {
            auto& net = NetSession::Get();
            if (!net.IsAuthority())
            {
                if (method == "View") return Value::Nil();
                if (method == "Play") return Value::String("denied");
                return Value::Boolean(false);
            }
            auto& turn = CurrentSimulation().Turn;
            if (method == "Reset" || !turn) turn = std::make_unique<NetTurn>();
            if (method == "Reset") return Value::Boolean(true);
            if (method == "Deal") return Value::Boolean(turn->Deal(a.Id(0), a.Id(1)));
            if (method == "Start") return Value::Boolean(turn->Start(net.Tick(), a.Id(0)));
            if (method == "Play")
            {
                constexpr const char* results[] = {
                    "played", "duplicate", "invalid-sequence", "stale-version", "out-of-turn", "missing-card", "closed"
                };
                return Value::String(results[size_t(turn->Play(net.Tick(), a.Id(0), a.Id(1), a.Id(2), a.Id(3)))]);
            }
            const uint32_t viewer = a.Id(0);
            if (method == "PublishHand")
            {
                if (!viewer || !turn->Version()) return Value::Boolean(false);
                std::string data = std::to_string(turn->Version());
                for (uint32_t i = 0; i < turn->CardCount(viewer); ++i)
                    data += "," + std::to_string(turn->Card(viewer, viewer, i));
                return Value::Boolean(net.Publish(a.Object(1), a.Id(2), data.data(), uint32_t(data.size()), viewer));
            }
            if (method == "View")
            {
                auto& vm = ScriptEngine::GetState();
                auto state = vm.CreateTable();
                state.SetField("version", Value::Number(turn->Version()));
                state.SetField("active", Value::Number(turn->ActivePlayer()));
                state.SetField("deadline", Value::Number(double(turn->Deadline())));
                auto hand = vm.CreateTable();
                for (uint32_t i = 0; i < turn->CardCount(viewer); ++i)
                    hand.SetArrayElement(i + 1, Value::Number(turn->Card(viewer, viewer, i)));
                state.SetField("hand", hand.ToValue());
                return state.ToValue();
            }
            throw std::invalid_argument("Unknown NetTurn method");
        }

        using Handler = Value (*)(const std::string&, Args);
        ScriptServiceMethod Method(Handler fn, const char* name, const ScriptServiceParam* params, size_t count,
                                   const char* result, const char* description)
        {
            size_t required = 0;
            while (required < count && params[required].Required) ++required;
            return {name, [fn, name](const Value* values, size_t n) {
                if (n && values[0].IsTable()) { ++values; --n; }
                return fn(name, {values, n});
            }, params, count, required, result, description};
        }

        constexpr ScriptServiceParam Number(const char* name, bool required = true)
        {
            return {name, "number", Arg::Number, required, name};
        }
        constexpr ScriptServiceParam Vector(const char* name, bool required = true)
        {
            return {name, "vec3", Arg::None, required, name};
        }

        constexpr ScriptServiceParam ActorId = Number("actor");
        constexpr ScriptServiceParam Shooter{"shooter", "string", Arg::String, true, "Decimal entity UUID."};
        constexpr ScriptServiceParam OpenArgs[] = {
            ActorId, Vector("origin"), Number("speed"), Number("radius", false), Number("mask", false)
        };
        constexpr ScriptServiceParam InputArgs[] = {
            ActorId, Number("sequence"), Vector("axes"), Number("pressed", false)
        };
        constexpr ScriptServiceParam ConfirmArgs[] = {ActorId, Number("confirmedTick"), Vector("position")};
        constexpr ScriptServiceParam SnapshotArgs[] = {
            ActorId, Number("serverTick"), Vector("position"), {"teleport", "boolean", Arg::Boolean, false, "Reset interpolation."}
        };
        constexpr ScriptServiceParam RemoteArgs[] = {ActorId, Number("delayTicks")};
        constexpr ScriptServiceParam EyeArgs[] = {Shooter, Vector("localEye", false)};
        constexpr ScriptServiceParam RayArgs[] = {Number("tick"), Shooter, Vector("direction"), Number("range")};
        constexpr ScriptServiceParam DealArgs[] = {Number("player"), Number("card")};
        constexpr ScriptServiceParam PlayArgs[] = {Number("player"), Number("command"), Number("version"), Number("card")};
        constexpr ScriptServiceParam PublishArgs[] = {
            Number("owner"), {"object", "string", Arg::String, true, "Owner-specific object id."}, Number("field")
        };
        constexpr ScriptServiceParam Viewer = Number("viewer");
        constexpr ScriptServiceParam Duration = Number("turnTicks");

        const ScriptServiceMethod motionMethods[] = {
            Method(MotionCall, "Open", OpenArgs, std::size(OpenArgs), "boolean", "Start or reset motion. Positive radius enables authority-only sphere sweeps."),
            Method(MotionCall, "Close", &ActorId, 1, "boolean", "Release an actor and its buffered samples."),
            Method(MotionCall, "SubmitInput", InputArgs, std::size(InputArgs), "boolean", "Stage ordered axes and one-shot button bits for the next fixed step."),
            Method(MotionCall, "State", &ActorId, 1, "any", "Read position, applied sequence, fixed tick, pending steps, correction and clock offset."),
            Method(MotionCall, "NextEdge", &ActorId, 1, "any", "Consume the next pressed mask and its tick, or nil."),
            Method(MotionCall, "Reconcile", ConfirmArgs, std::size(ConfirmArgs), "boolean", "Apply a correction at an acknowledged local fixed tick and replay newer movement."),
            Method(MotionCall, "Snapshot", SnapshotArgs, std::size(SnapshotArgs), "boolean", "Buffer an ordered remote pose. Teleports drop interpolation history."),
            Method(MotionCall, "SampleRemote", RemoteArgs, std::size(RemoteArgs), "any", "Read a presentation vector at the delayed clock, or nil."),
            Method(MotionCall, "TrackEye", EyeArgs, std::size(EyeArgs), "boolean", "Authority records the shooter's local eye offset. Omit offset to forget."),
            Method(MotionCall, "SampleHistory", RayArgs, std::size(RayArgs), "any", "Authority returns the closest historical box hit, or nil if no valid sample.")
        };
        const ScriptServiceMethod turnMethods[] = {
            Method(TurnCall, "Reset", nullptr, 0, "boolean", "Create a new authority round."),
            Method(TurnCall, "Deal", DealArgs, std::size(DealArgs), "boolean", "Deal a private card before start. First deal sets seating order."),
            Method(TurnCall, "Start", &Duration, 1, "boolean", "Start the turn clock with at least two players."),
            Method(TurnCall, "Play", PlayArgs, std::size(PlayArgs), "string", "Validate the authenticated sender, next command id, version and card."),
            Method(TurnCall, "View", &Viewer, 1, "any", "Authority reads a viewer-specific hand and public state. Viewer zero is a spectator."),
            Method(TurnCall, "PublishHand", PublishArgs, std::size(PublishArgs), "boolean", "Publish comma-separated version and card ids to the owner only.")
        };
    }

    void ResetSimulationBindings()
    {
        simulation.reset();
    }

    void StepSimulationBindings(uint64_t tick)
    {
        if (!simulation) return;
        if (!simulation->Alive()) { ResetSimulationBindings(); return; }
        auto& sim = *simulation;
        const bool authority = Network::NetSession::Get().IsAuthority();
        for (auto& entry : sim.Actors)
        {
            auto& actor = entry.second;
            actor.Motion.Advance(tick, authority ? sim.Owner : nullptr, authority ? actor.Radius : 0, actor.Mask);
        }
        if (authority && sim.History && sim.Owner) sim.History->Capture(*sim.Owner, tick);
        if (authority && sim.Turn) sim.Turn->Advance(tick);
    }

    const ScriptServiceBinding* SimulationServiceBindings(std::size_t* count)
    {
        static const ScriptServiceBinding services[] = {
            {"NetMotion", "Fixed-step prediction, remote presentation and historical box queries.", motionMethods, std::size(motionMethods)},
            {"NetTurn", "Authority-only card turns and private hands.", turnMethods, std::size(turnMethods)}
        };
        if (count) *count = std::size(services);
        return services;
    }

    bool RegisterSimulationBindings(ScriptBindingContext& bindings, std::string* error)
    {
        auto* vm = bindings.Vm();
        if (!vm) return false;
        size_t count = 0;
        const auto* services = SimulationServiceBindings(&count);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& service = services[i];
            auto table = vm->CreateTable();
            for (size_t j = 0; j < service.MethodCount; ++j)
            {
                const auto& method = service.Methods[j];
                if (!table.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
                {
                    if (error) *error = std::string("Cannot register ") + service.Name + "." + method.Name;
                    return false;
                }
            }
            if (!vm->SetGlobal(service.Name, table.ToValue()))
            {
                if (error) *error = std::string("Cannot install ") + service.Name;
                return false;
            }
        }
        return true;
    }
}
