#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/AnimGraphPanel.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/Animation/AnimGraphCondition.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/Widgets/WuiChrome.h"

#if defined(__has_include)
#	if __has_include("World/Animation/AnimGraphSystem.h")
#		include "World/Animation/AnimGraphSystem.h"
#		define WE_HAS_ANIMGRAPH_SYSTEM 1
#	endif
#endif
#ifndef WE_HAS_ANIMGRAPH_SYSTEM
#	define WE_HAS_ANIMGRAPH_SYSTEM 0
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <string_view>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <unordered_set>
#include <system_error>
#include <utility>

namespace World
{
	namespace
	{
		constexpr float kToolbarH = 40.0f;
		constexpr float kStatusH = 24.0f;
		constexpr float kRowH = 24.0f;
		constexpr float kStateCardH = 236.0f;
		constexpr float kBlendCardH = 356.0f;
		constexpr float kLayerCardH = 652.0f;
		constexpr float kPoseCardH = 196.0f;
		constexpr float kGap = 8.0f;
		constexpr float kSampleRowH = 28.0f;
		constexpr float kTransitionBaseH = 52.0f;
		constexpr float kTransitionEditorRowH = 24.0f;
		constexpr size_t kHistoryLimit = 64;

		std::string ShortenPath(const std::string& path)
		{
			if (path.empty())
				return {};
			const size_t slash = path.find_last_of("/\\");
			return slash == std::string::npos ? path : path.substr(slash + 1);
		}

		std::string NormalizeSlashes(std::string text)
		{
			std::replace(text.begin(), text.end(), '\\', '/');
			return text;
		}

		bool StartsWith(const std::string& text, const char* prefix)
		{
			return text.rfind(prefix, 0) == 0;
		}

		std::string FormatFloat(float value, int decimals = 2)
		{
			char buffer[64] = {};
			std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, static_cast<double>(value));
			return buffer;
		}

		std::string AGTr(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.animgraph.") + key, fallback);
		}

		std::string AGFmt(const char* key, const char* fallback,
			std::initializer_list<std::pair<std::string_view, std::string_view>> args = {})
		{
			return Wui::TrFormat(std::string("panel.animgraph.") + key, fallback,
				std::vector<std::pair<std::string_view, std::string_view>>(args));
		}

		struct GraphToolbar
		{
			std::array<std::string, 9> Labels;
			std::array<Wui::WuiRect, 9> Buttons;
			Wui::WuiRect Path;
			float Height = kToolbarH;
		};

		GraphToolbar LayoutGraphToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, const Wui::WuiTheme& theme, bool dirty)
		{
			const float left = bar.X + theme.Pad, gap = theme.PadSmall;
			const float available = std::max(1.f, bar.W - 2 * theme.Pad);
			const bool compact = bar.W < 760;
			GraphToolbar layout;
			layout.Labels = {
				AGTr("toolbar.open", "Open"),
				compact ? AGTr("toolbar.preview_3d.compact", "3D") : AGTr("toolbar.preview_3d", "3D Preview"),
				AGTr("toolbar.locate", "Locate"), AGTr("toolbar.save", "Save"), AGTr("toolbar.reload", "Reload"),
				compact ? AGTr("toolbar.undo.compact", "Undo") : AGTr("toolbar.undo", "Undo"),
				compact ? AGTr("toolbar.redo.compact", "Redo") : AGTr("toolbar.redo", "Redo"),
				dirty ? AGTr("toolbar.apply_saved", "Use saved version")
					: compact ? AGTr("toolbar.apply.compact", "Apply") : AGTr("toolbar.apply", "Apply to Selected Entity"),
				dirty ? AGTr("toolbar.save_apply", "Save and apply") : std::string()
			};
			float total = -gap;
			for (size_t i = 0; i < layout.Buttons.size(); ++i)
			{
				auto& button = layout.Buttons[i];
				if (layout.Labels[i].empty()) continue;
				button.W = std::min(available, std::ceil(ctx.MeasureTextWidth(layout.Labels[i], theme.FontSizeBody)) + 2 * theme.Pad);
				button.H = kRowH;
				total += button.W + gap;
			}
			const bool separatePath = available - total < 96 + theme.Pad;
			float y = bar.Y + theme.Pad;
			layout.Path = {left, y, separatePath ? available : available - total - theme.Pad, kRowH};
			if (separatePath) y += kRowH + gap;
			float x = separatePath ? left : left + available - total;
			for (auto& button : layout.Buttons)
			{
				if (button.W == 0.0f) continue;
				if (x > left && x + button.W > left + available + 0.01f)
				{
					x = left;
					y += kRowH + gap;
				}
				button.X = x;
				button.Y = y;
				x += button.W + gap;
			}
			layout.Height = y + kRowH + theme.Pad - bar.Y;
			return layout;
		}

		std::string KindLabel(AnimStateKind kind)
		{
			switch (kind)
			{
				case AnimStateKind::BlendSpace1D: return AGTr("kind.blend1d", "Blend 1D");
				case AnimStateKind::BlendSpace2D: return AGTr("kind.blend2d", "Blend 2D");
				default: return AGTr("kind.single", "Single Clip");
			}
		}

		std::string KindBadge(AnimStateKind kind)
		{
			switch (kind)
			{
				case AnimStateKind::BlendSpace1D: return "1D";
				case AnimStateKind::BlendSpace2D: return "2D";
				default: return AGTr("badge.clip", "CLIP");
			}
		}

		Wui::WuiColor WithAlpha(Wui::WuiColor color, float alpha)
		{
			color.A = alpha;
			return color;
		}

		std::string UniqueStateName(const AnimGraph& graph, const std::string& base)
		{
			if (graph.FindState(base) == nullptr)
				return base;
			for (int i = 2; i < 1000; ++i)
			{
				const std::string candidate = base + " " + std::to_string(i);
				if (graph.FindState(candidate) == nullptr)
					return candidate;
			}
			return base + " Copy";
		}

		std::string UniqueLayerName(const AnimGraph& graph, const std::string& base)
		{
			const auto& layers = graph.GetLayers();
			auto taken = [&layers](const std::string& name)
			{
				return std::any_of(layers.begin(), layers.end(),
					[&name](const AnimLayer& layer) { return layer.Name == name; });
			};
			if (!taken(base))
				return base;
			for (int i = 2; i < 1000; ++i)
			{
				const std::string candidate = base + " " + std::to_string(i);
				if (!taken(candidate))
					return candidate;
			}
			return base + " Copy";
		}

		AnimGraph HistorySnapshot(const AnimGraph& graph, const std::string& initialStateHint)
		{
			AnimGraph snapshot = graph;
			if (!initialStateHint.empty() && snapshot.FindState(initialStateHint) != nullptr)
				snapshot.SetInitialState(initialStateHint);
			return snapshot;
		}

		std::string& PendingOpenPath()
		{
			static std::string pending;
			return pending;
		}

		std::string EntityTag(const entt::registry& registry, entt::entity entity)
		{
			if (const auto* tag = registry.try_get<TagComponent>(entity))
				return StringPool::Get().NameOf(tag->Tag);
			return std::string();
		}

		struct ModelClipInfo
		{
			const Asset::WModelAnimation* Clip = nullptr;
			float Duration = 0.0f;
			int Frames = 0;
		};

		std::string TrimAscii(std::string text)
		{
			const size_t first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const size_t last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		// Preserve extension properties authored by other tools (for example
		// sync_phase in the bundled v2 graph) on a surviving state. Only the
		// engine's own fields are regenerated from the edited graph.
		std::string PreserveStateExtensions(const std::string& source, const std::string& canonical)
		{
			std::unordered_map<std::string, std::string> extra;
			std::istringstream input(source);
			std::string line, state;
			while (std::getline(input, line))
			{
				const auto text = TrimAscii(line.substr(0, line.find('#')));
				if (StartsWith(text, "state ")) { state = TrimAscii(text.substr(6)); continue; }
				if (StartsWith(text, "layer ")) { state.clear(); continue; }
				const auto colon = text.find(':');
				if (state.empty() || colon == std::string::npos) continue;
				const auto key = TrimAscii(text.substr(0, colon));
				if (key == "kind" || key == "clip" || key == "loop" || key == "speed"
					|| key == "x" || key == "y" || key == "sample" || key == "sync_group"
					|| key == "transition" || key == "transition_inertial") continue;
				extra[state] += line + "\n";
			}
			if (extra.empty()) return canonical;
			std::istringstream generated(canonical);
			std::string saved;
			while (std::getline(generated, line))
			{
				saved += line + "\n";
				if (!StartsWith(line, "state ")) continue;
				const auto found = extra.find(TrimAscii(line.substr(6)));
				if (found != extra.end()) saved += found->second;
			}
			return saved;
		}

		bool IsIdentifierStart(char ch)
		{
			return std::isalpha(static_cast<unsigned char>(ch)) != 0 || ch == '_';
		}

		bool IsIdentifierChar(char ch)
		{
			return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
		}

		bool IsReservedConditionWord(const std::string& token)
		{
			return token == "true" || token == "false" || token == "and" || token == "or";
		}

		std::vector<std::string> CollectConditionIdentifiers(const std::string& expression)
		{
			std::vector<std::string> names;
			for (size_t i = 0; i < expression.size();)
			{
				if (!IsIdentifierStart(expression[i]))
				{
					++i;
					continue;
				}
				const size_t begin = i++;
				while (i < expression.size() && IsIdentifierChar(expression[i]))
					++i;
				const std::string token = expression.substr(begin, i - begin);
				if (!IsReservedConditionWord(token)
					&& std::find(names.begin(), names.end(), token) == names.end())
					names.push_back(token);
			}
			return names;
		}

		struct SimpleConditionClause
		{
			std::string Name;
			std::string Op;
			float Value = 0.0f;
		};

		bool ParseSimpleConditionClause(std::string expression, SimpleConditionClause& out)
		{
			expression = TrimAscii(std::move(expression));
			if (expression.empty() || expression.find("&&") != std::string::npos
				|| expression.find("||") != std::string::npos)
				return false;

			static const char* kOperators[] = { ">=", "<=", "==", "!=", ">", "<" };
			size_t opPos = std::string::npos;
			std::string op;
			for (const char* candidate : kOperators)
			{
				const size_t found = expression.find(candidate);
				if (found != std::string::npos && (opPos == std::string::npos || found < opPos))
				{
					opPos = found;
					op = candidate;
				}
			}
			if (opPos == std::string::npos)
				return false;

			const std::string name = TrimAscii(expression.substr(0, opPos));
			if (name.empty() || !IsIdentifierStart(name.front()))
				return false;
			for (char ch : name)
				if (!IsIdentifierChar(ch))
					return false;

			const std::string value = TrimAscii(expression.substr(opPos + op.size()));
			if (value.empty())
				return false;
			char* end = nullptr;
			const float parsed = std::strtof(value.c_str(), &end);
			if (end == value.c_str())
				return false;
			while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0)
				++end;
			if (*end != '\0')
				return false;

			out.Name = name;
			out.Op = op;
			out.Value = parsed;
			return true;
		}

		float TransitionRowHeight(bool expanded, bool advancedOpen, bool hasError, bool hasMultiNote = false)
		{
			float height = kTransitionBaseH;
			if (expanded)
			{
				height += 4.0f;
				if (hasMultiNote)
					height += 18.0f;
				height += kTransitionEditorRowH; // parameter + operator
				height += 4.0f;
				height += kTransitionEditorRowH; // float value (drag + text)
				height += 4.0f;
				height += kTransitionEditorRowH; // advanced header
				if (advancedOpen)
					height += 4.0f + kTransitionEditorRowH;
			}
			if (hasError)
				height += 16.0f;
			return height;
		}

		std::string TypeBadgeText(AnimGraph::AnimParameterType type)
		{
			return type == AnimGraph::AnimParameterType::Bool ? "bool" : "float";
		}

		std::string ParameterUnitSuffix(const AnimGraph::AnimParameterDefinition* definition)
		{
			if (definition == nullptr || definition->Unit.empty())
				return {};
			return " " + definition->Unit;
		}

		std::string FormatParameterValue(float value, AnimGraph::AnimParameterType type)
		{
			return type == AnimGraph::AnimParameterType::Bool
				? (value != 0.0f ? std::string("true") : std::string("false"))
				: FormatFloat(value, 2);
		}

		std::string TrimStateKeyIndex(const std::string& key, size_t& index)
		{
			const size_t separator = key.find('#');
			if (separator == std::string::npos)
				return {};
			const std::string name = key.substr(0, separator);
			const std::string number = key.substr(separator + 1);
			if (name.empty() || number.empty())
				return {};
			char* end = nullptr;
			const unsigned long long parsed = std::strtoull(number.c_str(), &end, 10);
			if (end == number.c_str() || *end != '\0')
				return {};
			index = static_cast<size_t>(parsed);
			return name;
		}

		void UniqueVectorPush(std::vector<std::string>& values, const std::string& value)
		{
			if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end())
				values.push_back(value);
		}

		ModelClipInfo FindModelClip(const Asset::WModelData& model, const std::string& clipName)
		{
			ModelClipInfo info;
			for (const Asset::WModelAnimation& animation : model.Animations)
			{
				if (animation.Name != clipName)
					continue;
				info.Clip = &animation;
				info.Duration = std::max(0.0f, animation.Duration);
				std::vector<float> times;
				for (const Asset::WModelAnimationChannel& channel : animation.Channels)
				{
					for (const Asset::WModelAnimationKey& key : channel.Keys)
					{
						info.Duration = std::max(info.Duration, key.Time);
						times.push_back(key.Time);
					}
				}
				std::sort(times.begin(), times.end());
				times.erase(std::unique(times.begin(), times.end(),
					[](float a, float b) { return std::fabs(a - b) < 0.0005f; }), times.end());
				if (!times.empty())
				{
					info.Frames = static_cast<int>(times.size());
				}
				else if (info.Duration > 0.0f)
				{
					const float rate = model.Meta.Settings.AnimationSampleRate > 0.0f
						? model.Meta.Settings.AnimationSampleRate : 30.0f;
					info.Frames = std::max(1, static_cast<int>(std::round(info.Duration * rate)));
				}
				break;
			}
			return info;
		}

		std::string SerializeBoneMask(const std::vector<BoneMaskEntry>& mask)
		{
			std::string text;
			for (size_t i = 0; i < mask.size(); ++i)
			{
				if (i > 0)
					text += ", ";
				text += mask[i].BoneName + " " + FormatFloat(mask[i].Weight, 2);
			}
			return text;
		}

		std::vector<BoneMaskEntry> ParseBoneMaskText(const std::string& text)
		{
			std::vector<BoneMaskEntry> mask;
			size_t start = 0;
			while (start < text.size())
			{
				size_t comma = text.find(',', start);
				if (comma == std::string::npos)
					comma = text.size();
				const std::string entry = text.substr(start, comma - start);
				const size_t firstNonSpace = entry.find_first_not_of(" \t");
				const size_t lastSpace = entry.find_last_of(' ');
				if (firstNonSpace != std::string::npos && lastSpace != std::string::npos
					&& lastSpace > firstNonSpace)
				{
					BoneMaskEntry bone;
					bone.BoneName = entry.substr(firstNonSpace, lastSpace - firstNonSpace);
					bone.Weight = std::clamp(
						static_cast<float>(std::atof(entry.substr(lastSpace + 1).c_str())), 0.0f, 1.0f);
					if (!bone.BoneName.empty())
						mask.push_back(bone);
				}
				start = comma + 1;
			}
			return mask;
		}

		std::filesystem::path ResolveLogical(const std::string& logicalPath)
		{
			std::string logical = NormalizeSlashes(logicalPath);
			if (logical.empty())
				return {};

			const std::filesystem::path direct(logical);
			std::error_code ec;
			if (direct.is_absolute())
				return direct;

			if (StartsWith(logical, "engine/"))
			{
				const std::filesystem::path engine = Paths::EngineContentRoot() / logical.substr(7);
				if (std::filesystem::exists(engine, ec))
					return engine;
			}
			if (StartsWith(logical, "assets/"))
				logical = logical.substr(7);

			const std::filesystem::path fromAsset = Paths::AssetRoot() / logical;
			if (std::filesystem::exists(fromAsset, ec))
				return fromAsset;
			const std::filesystem::path fromEngine = Paths::EngineContentRoot() / logical;
			if (std::filesystem::exists(fromEngine, ec))
				return fromEngine;
			const std::filesystem::path fromProject = Paths::ProjectDir() / logical;
			if (std::filesystem::exists(fromProject, ec))
				return fromProject;
			return fromAsset;
		}
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	AnimGraphPanel::AnimGraphPanel()
	{
		Renderer::RegisterDeviceReleaseHook(this, [this] { ReleasePreviewGpuResources(); });
		MakeDefaultGraph();
		m_LoadedPath.clear();
		m_Dirty = false;
		SetStatus(AGTr("status.new_graph", "New animation graph (not saved yet)"), false);
	}

	void AnimGraphPanel::RequestOpenPath(const std::string& logicalPath)
	{
		PendingOpenPath() = NormalizeSlashes(logicalPath);
	}

	void AnimGraphPanel::MakeDefaultGraph()
	{
		m_UndoStack.clear();
		m_RedoStack.clear();
		m_UndoInitialState.clear();
		m_EditTransactionKey.clear();

		m_Graph.Clear();
		m_Graph.SetGraphName(AGTr("graph.default_name", "New Animation Graph"));
		m_TargetModelPath = "engine/models/characters/mannequin.wmodel";
		m_Graph.SetModelHint(m_TargetModelPath);
		auto defineParameter = [this](const char* name, AnimGraph::AnimParameterType type, float defaultValue,
			float minValue, float maxValue, const char* unit)
		{
			AnimGraph::AnimParameterDefinition definition;
			definition.Name = name;
			definition.Type = type;
			definition.DefaultValue = defaultValue;
			definition.MinValue = minValue;
			definition.MaxValue = maxValue;
			definition.Unit = unit;
			m_Graph.SetParameterDefinition(definition);
		};
		defineParameter("Speed", AnimGraph::AnimParameterType::Float, 0.0f, 0.0f, 10.0f, "m/s");
		defineParameter("Direction", AnimGraph::AnimParameterType::Float, 0.0f, -180.0f, 180.0f, "deg");
		defineParameter("IsFalling", AnimGraph::AnimParameterType::Bool, 0.0f, 0.0f, 1.0f, "");
		defineParameter("AimWeight", AnimGraph::AnimParameterType::Float, 0.0f, 0.0f, 1.0f, "");

		AnimState idle;
		idle.Name = "Idle";
		idle.Kind = AnimStateKind::SingleClip;
		idle.ClipName = "Idle";
		idle.Loop = true;
		{
			AnimTransition toLocomotion;
			toLocomotion.TargetState = "Locomotion";
			toLocomotion.Duration = 0.20f;
			toLocomotion.ConditionExpression = "Speed > 0.10";
			idle.Transitions.push_back(toLocomotion);
		}
		m_Graph.AddState(idle);

		AnimState locomotion;
		locomotion.Name = "Locomotion";
		locomotion.Kind = AnimStateKind::BlendSpace2D;
		locomotion.ParameterX = "Speed";
		locomotion.ParameterY = "Direction";
		locomotion.Blend2D.AddSample({ 0.0f, 0.0f }, "Idle");
		locomotion.Blend2D.AddSample({ 1.6f, 0.0f }, "Walk");
		locomotion.Blend2D.AddSample({ 1.6f, 90.0f }, "StrafeRight");
		locomotion.Blend2D.AddSample({ 1.6f, -90.0f }, "StrafeLeft");
		locomotion.Blend2D.AddSample({ 1.6f, 180.0f }, "WalkBack");
		locomotion.Blend2D.AddSample({ 4.5f, 0.0f }, "Run");
		locomotion.Blend2D.AddSample({ 4.5f, 90.0f }, "StrafeRight");
		locomotion.Blend2D.AddSample({ 4.5f, -90.0f }, "StrafeLeft");
		locomotion.Blend2D.AddSample({ 4.5f, 180.0f }, "WalkBack");
		{
			AnimTransition toIdle;
			toIdle.TargetState = "Idle";
			toIdle.Duration = 0.18f;
			toIdle.ConditionExpression = "Speed < 0.10 && IsFalling < 0.50";
			locomotion.Transitions.push_back(toIdle);
		}
		m_Graph.AddState(locomotion);
		m_Graph.SetInitialState("Idle");
		m_InitialStateHint = "Idle";

		m_SelectedState = "Idle";
		m_SelectedSample = -1;
		m_DragSample = -1;
		m_DragPending = -1;
		m_DragChanged = false;
		m_HoverSample = -1;
		m_SelectedLayer.clear();
		m_SelectedTransition = -1;
		m_StateScroll = 0.0f;
		m_LayerScroll = 0.0f;
		m_CenterScroll = 0.0f;
		m_TrianglesDirty = true;
		m_ParamsInitialized = false;
		m_SimGraphReady = false;
		m_StateGraphPositions.clear();
		m_StateGraphDragPending.clear();
		m_StateGraphDragNode.clear();
		m_NewParameterRowVisible = false;
		m_NewParameterBuffer.clear();
		m_LayerMaskAdvancedOpen = false;
		m_LayerMaskScroll = 0.0f;
		m_LayerMaskTextKey.clear();
		m_LayerMaskTextBuffer.clear();
		m_MaskCollapsed.clear();
		m_TransitionEditKey.clear();
		m_TransitionExprBuffer.clear();
		m_TransitionValueBuffer.clear();
		m_TransitionError.clear();
		m_ParameterEditorOpen = false;
		m_ParameterError.clear();
		m_ParamScroll = 0.0f;
	}

	std::filesystem::path AnimGraphPanel::ResolvePhysicalPath(const std::string& logicalPath) const
	{
		std::string logical = NormalizeSlashes(logicalPath);
		if (logical.empty())
			logical = "animation/new_graph.wanimgraph";
		if (StartsWith(logical, "assets/"))
			logical = logical.substr(7);
		return ResolveLogical(logical);
	}

	std::string AnimGraphPanel::ToLogicalPath(const std::filesystem::path& physical) const
	{
		std::error_code ec;
		const std::filesystem::path fromAsset = std::filesystem::relative(physical, Paths::AssetRoot(), ec);
		if (!ec && !fromAsset.empty() && fromAsset.generic_string().rfind("..", 0) != 0)
			return fromAsset.generic_string();
		const std::filesystem::path fromEngine = std::filesystem::relative(physical, Paths::EngineContentRoot(), ec);
		if (!ec && !fromEngine.empty() && fromEngine.generic_string().rfind("..", 0) != 0)
			return "engine/" + fromEngine.generic_string();
		return NormalizeSlashes(physical.generic_string());
	}

	void AnimGraphPanel::ConsumeOpenRequest()
	{
		std::string pending = PendingOpenPath();
		if (pending.empty())
			return;
		PendingOpenPath().clear();
		LoadAsset(pending);
	}

	void AnimGraphPanel::AdoptGraphSession(AnimGraphEditSession session, bool replace)
	{
		auto& active = static_cast<AnimGraphEditSession&>(*this);
		if (!replace && (!m_LoadedPath.empty() || m_Dirty))
		{
			const auto previous = m_LoadedPath;
			m_Inactive.insert_or_assign(previous, std::move(active));
		}
		active = std::move(session);
		m_DragSample = m_DragPending = m_HoverSample = -1;
		m_DragChanged = m_StateGraphPanning = m_NewStateMenuOpen = false;
		m_StateGraphDragPending.clear();
		m_StateGraphDragNode.clear();
		m_EditTransactionKey.clear();
		m_NameFieldWasFocused = false;
		m_BoundEntity = entt::null;
		m_BoundScene = nullptr;
		m_BoundName.clear();
		m_TrianglesDirty = true;
		m_ModelKey.clear();
		m_ModelValid = false;
	}

	void AnimGraphPanel::LoadAsset(const std::string& logicalPath)
	{
		LoadGraph(logicalPath, false);
	}

	bool AnimGraphPanel::LoadGraph(const std::string& logicalPath, bool replace)
	{
		const auto physical = ResolvePhysicalPath(logicalPath);
		const std::string key = ToLogicalPath(physical);
		if (!replace)
		{
			if (key == m_LoadedPath) return true;
			auto pending = m_Inactive.extract(key);
			if (!pending.empty())
			{
				AdoptGraphSession(std::move(pending.mapped()), false);
				return true;
			}
		}
		AnimGraphEditSession next;
		std::string error;
		if (physical.empty() || !AssetDraftIO::Read(physical, next.m_DiskText)
			|| !next.m_Graph.LoadFromText(next.m_DiskText, &error))
		{
			SetStatus(AGFmt("status.load_failed", "Failed to load {file}: {error}",
				{ { "file", physical.filename().generic_string() },
				  { "error", error.empty() ? AGTr("status.unknown_error", "unknown error") : error } }), true);
			return false;
		}
		next.m_LoadedPath = key;
		next.m_TargetModelPath = next.m_Graph.GetModelHint();
		next.m_InitialStateHint = next.m_Graph.GetCurrentStateName();
		next.m_SelectedState = next.m_InitialStateHint;
		AdoptGraphSession(std::move(next), replace);
		SetStatus(AGTr("status.loaded", "Loaded ") + m_LoadedPath, false);
		return true;
	}

	bool AnimGraphPanel::SaveGraph(AnimGraphEditSession& session, std::string& error)
	{
		if (!session.m_TransitionEditKey.empty() && !session.m_TransitionError.empty())
		{
			error = AGTr("transitions.commit_blocked", "Fix the transition condition before saving.");
			return false;
		}
		const auto physical = ResolvePhysicalPath(session.m_LoadedPath);
		session.m_Graph.SetModelHint(session.m_TargetModelPath);
		const auto canonical = session.m_Graph.SerializeText();
		const auto text = PreserveStateExtensions(session.m_DiskText, canonical);
		AnimGraph verify;
		std::string readback;
		if (!verify.LoadFromText(text, &error) || verify.SerializeText() != canonical
			|| !AssetDraftIO::Write(physical, text, error,
				session.m_DiskText.empty() ? nullptr : &session.m_DiskText, session.m_DiskText.empty())
			|| !AssetDraftIO::Read(physical, readback) || readback != text
			|| !verify.LoadFromText(readback, &error) || verify.SerializeText() != canonical)
		{
			if (error.empty()) error = physical.u8string();
			return false;
		}
		session.m_LoadedPath = ToLogicalPath(physical);
		session.m_DiskText = std::move(readback);
		session.m_Dirty = false;
		return true;
	}

	bool AnimGraphPanel::SaveAsset()
	{
		CommitPendingCondition();
		std::string error;
		if (!SaveGraph(*this, error))
		{
			SetStatus(AGFmt("status.save_failed", "Save failed: {error}", { { "error", error } }), true);
			return false;
		}
		SetStatus(AGTr("status.saved", "Saved ") + m_LoadedPath, false);
		return true;
	}

	bool AnimGraphPanel::ReloadAsset()
	{
		if (m_LoadedPath.empty())
		{
			SetStatus(AGTr("status.nothing_to_reload", "Nothing to reload: this graph has not been saved yet"), true);
			return false;
		}
		return LoadGraph(m_LoadedPath, true);
	}

	void AnimGraphPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		const auto collect = [&](AnimGraphEditSession& session)
		{
			if (!session.m_Dirty) return;
			const std::string key = session.m_LoadedPath;
			const auto label = key.empty() ? AGTr("toolbar.untitled", "Untitled animation graph") : key;
			out.push_back({ key.empty() ? "animation/new_graph.wanimgraph" : key, label, session.m_EditRevision,
				[this, key](std::string& error){
					if (key == m_LoadedPath)
					{
						if (SaveAsset()) return true;
						error = m_Status;
						return false;
					}
					auto& pending = m_Inactive.at(key);
					if (!SaveGraph(pending, error)) return false;
					if (key.empty()) m_Inactive.erase(key);
					return true;
				},
				[this, key]{
					if (key != m_LoadedPath) m_Inactive.erase(key);
					else if (!key.empty()) ReloadAsset();
					else { AdoptGraphSession({}, true); MakeDefaultGraph(); }
				},
				[&session]{
					AnimGraph graph = session.m_Graph;
					graph.SetModelHint(session.m_TargetModelPath);
					return AssetDraftIO::Pack({ session.m_DiskText, graph.SerializeText(),
						session.m_TransitionEditKey, session.m_TransitionExprBuffer, session.m_TransitionError });
				} });
		};
		collect(*this);
		for (auto& item : m_Inactive) collect(item.second);
	}

	bool AnimGraphPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		AnimGraphEditSession next;
		std::string graph;
		if (!AssetDraftIO::Unpack(bytes, { &next.m_DiskText, &graph, &next.m_TransitionEditKey,
			&next.m_TransitionExprBuffer, &next.m_TransitionError }) || !next.m_Graph.LoadFromText(graph, &error))
			return false;
		next.m_LoadedPath = key;
		next.m_TargetModelPath = next.m_Graph.GetModelHint();
		next.m_SelectedState = next.m_InitialStateHint = next.m_Graph.GetCurrentStateName();
		next.m_Dirty = true;
		m_Inactive.erase(key);
		AdoptGraphSession(std::move(next), m_LoadedPath == key);
		return true;
	}

	bool AnimGraphPanel::ApplyToSelected(PanelHost& host)
	{
		// Binding consumes the persisted asset. The draft (including invalid
		// pending text) stays local unless Save and apply was chosen.
		Entity entity = host.GetSelectedEntity();
		const Ref<Scene> sceneRef = host.GetActiveScene();
		Scene* scene = sceneRef.get();
		if (scene == nullptr || !entity.IsValid() || entity.GetScene() != scene)
		{
			SetStatus(AGTr("status.select_entity_first", "Select a character entity in the scene first"), true);
			return false;
		}
		if (m_LoadedPath.empty())
		{
			SetStatus(AGTr("status.save_before_apply", "Save the graph before applying it to an entity"), true);
			return false;
		}

		std::string loadError;
		AnimGraph saved;
		if (host.IsReadOnlyMode() || !saved.LoadFromFile(ResolvePhysicalPath(m_LoadedPath).string(), &loadError))
		{
			SetStatus(loadError.empty() ? AGTr("status.scene_running", "scene is running") : loadError, true);
			return false;
		}
		const entt::entity handle = entity;
		const entt::registry& readRegistry = static_cast<const Scene&>(*scene).GetRegistry();
		const bool hasComponent = readRegistry.try_get<AnimGraphComponent>(handle) != nullptr;
		AnimGraphComponent* component = nullptr;
		if (!hasComponent)
		{
			std::string reason;
			if (!entity.CanAddComponent(entt::type_id<AnimGraphComponent>().hash(), &reason))
			{
				SetStatus(AGTr("status.cannot_add_component", "Cannot add AnimGraphComponent: ")
					+ (reason.empty() ? AGTr("status.scene_running", "scene is running") : reason), true);
				return false;
			}

			// Active scenes reject structural writes even when CanAddComponent() only checked
			// static dependencies. Reject before touching the mutable registry: GetRegistry()
			// itself throws on the read-only editor path during Play/Simulate.
			if (scene->IsActive())
			{
				SetStatus(AGTr("status.runtime_add_blocked", "Cannot add components while running; stop playback first"), true);
				return false;
			}
			component = &entity.AddOrReplaceComponent<AnimGraphComponent>();
		}
		else
		{
			// Existing component: mutate the component itself, never take a mutable registry.
			component = static_cast<AnimGraphComponent*>(
				entity.GetComponent(entt::type_id<AnimGraphComponent>().hash()));
			if (component == nullptr)
			{
				SetStatus(AGTr("status.cannot_add_component", "Cannot add AnimGraphComponent: ")
					+ AGTr("status.scene_running", "scene is running"), true);
				return false;
			}
		}

		component->AnimGraphAsset = AssetRef { StringPool::Get().InternPath(m_LoadedPath), AssetId {} };
#if WE_HAS_ANIMGRAPH_SYSTEM
		AnimGraphSystem::ReloadAsset(handle);
#endif
		host.MarkDocumentDirty();

		const bool hasSkin = readRegistry.try_get<SkinnedMeshRendererComponent>(handle) != nullptr;
		SetStatus(hasSkin
			? AGTr("status.applied", "Applied ") + m_LoadedPath + AGTr("status.applied_suffix", " to the selected entity")
			: AGTr("status.applied_no_skin", "Applied to the selected entity (no SkinnedMeshRendererComponent yet: nothing will draw)"),
			!hasSkin);
		return true;
	}

	void AnimGraphPanel::MarkDirty()
	{
		++m_EditRevision;
		m_Dirty = true;
		m_TrianglesDirty = true;
		m_SimGraphReady = false;
	}

	void AnimGraphPanel::PushUndo()
	{
		m_UndoStack.push_back(HistorySnapshot(m_Graph, m_InitialStateHint));
		if (m_UndoStack.size() > kHistoryLimit)
			m_UndoStack.erase(m_UndoStack.begin());
		m_UndoInitialState = m_InitialStateHint;
		m_RedoStack.clear();
	}

	bool AnimGraphPanel::BeginContinuousEdit(const std::string& key, bool continuous)
	{
		if (continuous && m_EditTransactionKey == key)
			return false;
		PushUndo();
		if (continuous)
			m_EditTransactionKey = key;
		return true;
	}

	void AnimGraphPanel::RestoreHistorySnapshot(AnimGraph snapshot, const std::string& initialStateHint)
	{
		const std::string previousState = m_SelectedState;
		const int previousSample = m_SelectedSample;
		const std::string previousLayer = m_SelectedLayer;
		const int previousTransition = m_SelectedTransition;

		m_Graph = std::move(snapshot);
		m_TargetModelPath = m_Graph.GetModelHint();
		m_InitialStateHint = initialStateHint;
		if (!m_InitialStateHint.empty() && m_Graph.FindState(m_InitialStateHint) != nullptr)
			m_Graph.SetInitialState(m_InitialStateHint);

		const auto& states = m_Graph.GetStates();
		m_SelectedState = (!previousState.empty() && m_Graph.FindState(previousState) != nullptr)
			? previousState
			: (states.empty() ? std::string() : states.begin()->first);

		const AnimState* state = SelectedState();
		size_t sampleCount = 0;
		if (state != nullptr)
		{
			sampleCount = state->Kind == AnimStateKind::BlendSpace1D ? state->Blend1D.GetSampleCount()
				: (state->Kind == AnimStateKind::BlendSpace2D ? state->Blend2D.GetSampleCount() : 0u);
		}
		m_SelectedSample = (previousSample >= 0 && static_cast<size_t>(previousSample) < sampleCount)
			? previousSample : -1;
		m_SelectedTransition = (state != nullptr && previousTransition >= 0
			&& static_cast<size_t>(previousTransition) < state->Transitions.size())
			? previousTransition : -1;

		const auto& layers = m_Graph.GetLayers();
		m_SelectedLayer = std::any_of(layers.begin(), layers.end(),
			[&previousLayer](const AnimLayer& layer) { return layer.Name == previousLayer; })
			? previousLayer : std::string();

		m_HoverSample = -1;
		m_DragSample = -1;
		m_DragPending = -1;
		m_DragChanged = false;
		m_DeleteArmState.clear();
		m_DeleteArmAge = 0.0f;
		m_NameBufferKey.clear();
		m_NameFieldWasFocused = false;
		m_TransitionEditKey.clear();
		m_TransitionExprBuffer.clear();
		m_TransitionValueBuffer.clear();
		m_TransitionError.clear();
		m_ParamsInitialized = false;
		m_SimGraphReady = false;
		m_EditTransactionKey.clear();
		MarkDirty();
		AnimGraph saved;
		if (!m_DiskText.empty() && saved.LoadFromText(m_DiskText, nullptr))
			m_Dirty = saved.SerializeText() != m_Graph.SerializeText();
	}

	bool AnimGraphPanel::Undo()
	{
		if (m_UndoStack.empty())
		{
			SetStatus(AGTr("status.nothing_to_undo", "Nothing to undo"), false);
			return false;
		}

		m_RedoStack.push_back(HistorySnapshot(m_Graph, m_InitialStateHint));
		if (m_RedoStack.size() > kHistoryLimit)
			m_RedoStack.erase(m_RedoStack.begin());

		const std::string restoreHint = m_UndoInitialState;
		AnimGraph restored = std::move(m_UndoStack.back());
		m_UndoStack.pop_back();
		m_UndoInitialState = m_UndoStack.empty() ? std::string() : m_UndoStack.back().GetCurrentStateName();
		RestoreHistorySnapshot(std::move(restored), restoreHint);
		SetStatus(AGTr("status.undone", "Undone"), false);
		return true;
	}

	bool AnimGraphPanel::Redo()
	{
		if (m_RedoStack.empty())
		{
			SetStatus(AGTr("status.nothing_to_redo", "Nothing to redo"), false);
			return false;
		}

		m_UndoStack.push_back(HistorySnapshot(m_Graph, m_InitialStateHint));
		if (m_UndoStack.size() > kHistoryLimit)
			m_UndoStack.erase(m_UndoStack.begin());
		m_UndoInitialState = m_InitialStateHint;

		AnimGraph restored = std::move(m_RedoStack.back());
		m_RedoStack.pop_back();
		const std::string restoreHint = restored.GetCurrentStateName();
		RestoreHistorySnapshot(std::move(restored), restoreHint);
		SetStatus(AGTr("status.redone", "Redone"), false);
		return true;
	}

	void AnimGraphPanel::SetStatus(const std::string& text, bool error)
	{
		m_Status = text;
		m_StatusError = error;
		m_StatusAge = 3.0f;
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	const AnimState* AnimGraphPanel::SelectedState() const
	{
		if (m_SelectedState.empty())
			return nullptr;
		return m_Graph.FindState(m_SelectedState);
	}

	bool AnimGraphPanel::ReplaceState(const std::string& originalName, const AnimState& state, bool recordUndo)
	{
		if (state.Name.empty())
		{
			SetStatus(AGTr("status.state_name_required", "A state needs a non-empty name"), true);
			return false;
		}
		if (m_Graph.FindState(originalName) == nullptr)
			return false;
		if (originalName != state.Name)
		{
			if (m_Graph.FindState(state.Name) != nullptr)
			{
				SetStatus(AGFmt("status.state_exists", "A state named '{name}' already exists",
				{ { "name", state.Name } }), true);
				return false;
			}
		}

		if (recordUndo)
			PushUndo();

		if (originalName != state.Name)
		{
			if (!m_Graph.RemoveState(originalName))
				return false;

			std::vector<AnimState> rewritten;
			for (const auto& entry : m_Graph.GetStates())
				rewritten.push_back(entry.second);
			for (AnimState& other : rewritten)
			{
				bool changed = false;
				for (AnimTransition& transition : other.Transitions)
				{
					if (transition.TargetState == originalName)
					{
						transition.TargetState = state.Name;
						changed = true;
					}
				}
				if (changed)
					m_Graph.AddState(other);
			}
		}
		else
		{
			m_Graph.RemoveState(originalName);
		}

		m_Graph.AddState(state);
		if (m_InitialStateHint == originalName)
		{
			m_InitialStateHint = state.Name;
			m_Graph.SetInitialState(state.Name);
		}
		m_SelectedState = state.Name;
		MarkDirty();
		return true;
	}

	void AnimGraphPanel::AddStateOfKind(AnimStateKind kind)
	{
		AnimState state;
		state.Kind = kind;
		state.Name = UniqueStateName(m_Graph, kind == AnimStateKind::SingleClip
			? AGTr("state.new", "New State") : AGTr("state.new_blend", "New Blend"));
		state.ClipName = "Idle";
		state.Loop = true;
		state.Speed = 1.0f;
		std::vector<std::string> floatParameters;
		for (const auto& entry : m_Graph.GetParameterDefinitions())
			if (entry.second.Type == AnimGraph::AnimParameterType::Float)
				floatParameters.push_back(entry.first);
		state.ParameterX = floatParameters.empty() ? "Speed" : floatParameters[0];
		state.ParameterY = floatParameters.size() > 1 ? floatParameters[1]
			: (!floatParameters.empty() ? floatParameters[0] : "Direction");

		if (kind == AnimStateKind::BlendSpace1D)
		{
			state.Blend1D.AddSample(0.0f, "Idle");
			state.Blend1D.AddSample(1.6f, "Walk");
			state.Blend1D.AddSample(4.5f, "Run");
		}
		else if (kind == AnimStateKind::BlendSpace2D)
		{
			state.Blend2D.AddSample({ 0.0f, 0.0f }, "Idle");
			state.Blend2D.AddSample({ 1.6f, 0.0f }, "Walk");
			state.Blend2D.AddSample({ 4.5f, 0.0f }, "Run");
			state.Blend2D.AddSample({ 1.6f, 90.0f }, "StrafeRight");
			state.Blend2D.AddSample({ 1.6f, -90.0f }, "StrafeLeft");
		}

		m_Graph.AddState(state);
		if (m_InitialStateHint.empty())
			m_InitialStateHint = state.Name;
		m_SelectedState = state.Name;
		m_SelectedSample = -1;
		m_SelectedTransition = -1;
		m_TransitionEditKey.clear();
		m_TrianglesDirty = true;
		MarkDirty();
		SetStatus(AGFmt("status.state_added", "Added {kind} state '{name}'",
				{ { "kind", KindLabel(kind) }, { "name", state.Name } }), false);
	}

	void AnimGraphPanel::DeleteSelectedState()
	{
		if (m_SelectedState.empty())
			return;
		CommitPendingCondition();
		const std::string removed = m_SelectedState;
		if (m_Graph.FindState(removed) == nullptr)
			return;
		PushUndo();
		if (!m_Graph.RemoveState(removed))
			return;

		std::vector<AnimState> rewritten;
		for (const auto& entry : m_Graph.GetStates())
			rewritten.push_back(entry.second);
		for (AnimState& other : rewritten)
		{
			const size_t before = other.Transitions.size();
			other.Transitions.erase(
				std::remove_if(other.Transitions.begin(), other.Transitions.end(),
					[&removed](const AnimTransition& t) { return t.TargetState == removed; }),
				other.Transitions.end());
			if (other.Transitions.size() != before)
				m_Graph.AddState(other);
		}

		m_SelectedState = m_Graph.GetStates().empty() ? std::string() : m_Graph.GetStates().begin()->first;
		if (m_InitialStateHint == removed)
		{
			m_InitialStateHint = m_SelectedState;
			m_Graph.SetInitialState(m_InitialStateHint);
		}

		m_SelectedSample = -1;
		m_SelectedTransition = -1;
		m_TransitionEditKey.clear();
		m_DeleteArmState.clear();
		m_TrianglesDirty = true;
		MarkDirty();
		SetStatus(AGFmt("status.state_deleted", "Deleted state '{name}'",
				{ { "name", removed } }), false);
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	std::string AnimGraphPanel::ModelLogicalPathForSelected(PanelHost& host) const
	{
		if (!m_TargetModelPath.empty())
			return m_TargetModelPath;
		Entity entity = host.GetSelectedEntity();
		const Ref<Scene> sceneRef = host.GetActiveScene();
		Scene* scene = sceneRef.get();
		if (scene != nullptr && entity.IsValid() && entity.GetScene() == scene)
		{
			const auto& registry = static_cast<const Scene&>(*scene).GetRegistry();
			if (const auto* skinned = registry.try_get<SkinnedMeshRendererComponent>(entity))
			{
				if (skinned->Mesh.HasPath())
					return StringPool::Get().PathOf(skinned->Mesh.Path);
			}
		}
		if (!m_Graph.GetModelHint().empty())
		{
			std::string hint = NormalizeSlashes(m_Graph.GetModelHint());
			std::error_code ec;
			if (hint.rfind("engine/", 0) != 0
				&& !std::filesystem::exists(Paths::AssetRoot() / hint, ec)
				&& std::filesystem::exists(Paths::EngineContentRoot() / hint, ec))
				return "engine/" + hint;
			return hint;
		}
		if (!m_Graph.GetSkeletonPath().empty())
		{
			std::filesystem::path sk(NormalizeSlashes(m_Graph.GetSkeletonPath()));
			const std::string cand = (sk.parent_path() / (sk.stem().string() + ".wmodel")).generic_string();
			if (std::filesystem::exists(ResolveLogical(cand)))
				return cand;
		}
		return {};
	}

	void AnimGraphPanel::RefreshModel(PanelHost& host)
	{
		std::string path = !m_TargetModelPath.empty() ? m_TargetModelPath : ModelLogicalPathForSelected(host);
		if (path == m_ModelKey)
			return;
		m_ModelKey = path;
		m_ModelValid = false;
		m_ModelError.clear();
		m_Model = Asset::WModelData {};

		if (path.empty())
			return;

		const std::filesystem::path physical = ResolveLogical(path);
		std::string error;
		if (!Asset::WModelIO::ReadFile(physical.string(), m_Model, &error))
		{
			m_ModelError = error.empty() ? (AGTr("state.cannot_read", "cannot read ") + physical.generic_string()) : error;
			return;
		}
		m_ModelValid = true;
	}

	bool AnimGraphPanel::RenderClipField(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiRect& rect,
		const std::string& key, const std::string& label, std::string& clip, const std::string& tooltip) const
	{
		Editor::AssetFieldOptions options;
		options.Extensions = ".wclip";
		options.Owner = "animgraph/" + m_LoadedPath + "/" + m_ModelKey + "/" + key;
		options.Tooltip = tooltip;
		if (m_ModelValid)
		{
			options.LocalValues.reserve(m_Model.Animations.size());
			for (const auto& animation : m_Model.Animations)
				if (!animation.Name.empty() && std::find(options.LocalValues.begin(), options.LocalValues.end(),
					animation.Name) == options.LocalValues.end())
					options.LocalValues.push_back(animation.Name);
		}
		return Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), rect, label, clip, options, host);
	}

	void AnimGraphPanel::RefreshLiveBinding(PanelHost& host)
	{
		Entity entity = host.GetSelectedEntity();
		const Ref<Scene> sceneRef = host.GetActiveScene();
		Scene* scene = sceneRef.get();
		if (scene == nullptr || !entity.IsValid() || entity.GetScene() != scene)
		{
			m_BoundEntity = entt::null;
			m_BoundScene = nullptr;
			m_BoundName.clear();
		}
		else
		{
			m_BoundEntity = entity;
			m_BoundScene = scene;
			m_BoundName = EntityTag(static_cast<const Scene&>(*scene).GetRegistry(), entity);
			if (m_BoundName.empty())
				m_BoundName = AGTr("live.entity", "Entity");
			m_BoundName += "  #" + std::to_string(static_cast<uint32_t>(entity));
		}
		RefreshModel(host);

		if (!m_ParamsInitialized)
			SyncParameterValues();
	}

	float AnimGraphPanel::ParamValue(const std::string& name) const
	{
		const auto found = m_ParamValues.find(name);
		if (found != m_ParamValues.end())
			return found->second;
		const AnimGraph::AnimParameterDefinition* definition = m_Graph.FindParameterDefinition(name);
		if (definition == nullptr)
			return 0.0f;
		return definition->Type == AnimGraph::AnimParameterType::Bool
			? (definition->DefaultValue != 0.0f ? 1.0f : 0.0f)
			: definition->DefaultValue;
	}

	void AnimGraphPanel::SetParamValue(const std::string& name, float value)
	{
		const AnimGraph::AnimParameterDefinition* definition = m_Graph.FindParameterDefinition(name);
		if (definition != nullptr)
		{
			if (definition->Type == AnimGraph::AnimParameterType::Bool)
				value = value != 0.0f ? 1.0f : 0.0f;
			else
				value = std::clamp(value, definition->MinValue, definition->MaxValue);
		}
		const auto existing = m_ParamValues.find(name);
		if (existing != m_ParamValues.end() && std::fabs(existing->second - value) <= 0.000001f)
			return;
		m_ParamValues[name] = value;
		m_SimGraphReady = false;
	}

	void AnimGraphPanel::SyncParameterValues()
	{
		const auto& definitions = m_Graph.GetParameterDefinitions();
		for (const auto& entry : definitions)
		{
			const AnimGraph::AnimParameterDefinition& definition = entry.second;
			auto found = m_ParamValues.find(definition.Name);
			if (found == m_ParamValues.end())
			{
				const float value = definition.Type == AnimGraph::AnimParameterType::Bool
					? (definition.DefaultValue != 0.0f ? 1.0f : 0.0f)
					: std::clamp(definition.DefaultValue, definition.MinValue, definition.MaxValue);
				m_ParamValues.emplace(definition.Name, value);
				continue;
			}
			if (definition.Type == AnimGraph::AnimParameterType::Bool)
				found->second = found->second != 0.0f ? 1.0f : 0.0f;
		}
		for (auto it = m_ParamValues.begin(); it != m_ParamValues.end();)
		{
			if (definitions.find(it->first) == definitions.end())
				it = m_ParamValues.erase(it);
			else
				++it;
		}
		m_ParamsInitialized = true;
	}

	std::vector<std::string> AnimGraphPanel::CollectReferencedParameters() const
	{
		std::vector<std::string> names;
		for (const auto& stateEntry : m_Graph.GetStates())
		{
			const AnimState& state = stateEntry.second;
			UniqueVectorPush(names, state.ParameterX);
			UniqueVectorPush(names, state.ParameterY);
			for (const AnimTransition& transition : state.Transitions)
			{
				const std::vector<std::string> conditionNames = CollectConditionIdentifiers(transition.ConditionExpression);
				for (const std::string& name : conditionNames)
					UniqueVectorPush(names, name);
			}
		}
		for (const AnimLayer& layer : m_Graph.GetLayers())
			UniqueVectorPush(names, layer.WeightParameter);
		return names;
	}

	void AnimGraphPanel::PushParameters(PanelHost& host)
	{
		(void)host;
#if WE_HAS_ANIMGRAPH_SYSTEM
		if (m_Simulate || m_Dirty || m_BoundEntity == entt::null || !m_BoundScene || !m_BoundScene->IsActive())
			return;
		const auto& registry = static_cast<const Scene&>(*m_BoundScene).GetRegistry();
		const auto* bound = registry.try_get<AnimGraphComponent>(m_BoundEntity);
		if (!bound || StringPool::Get().PathOf(bound->AnimGraphAsset.Path) != m_LoadedPath)
			return;
		for (const auto& entry : m_Graph.GetParameterDefinitions())
			AnimGraphSystem::SetParameter(m_BoundEntity, entry.first, ParamValue(entry.first));
#endif
	}

	void AnimGraphPanel::ResetSimulation()
	{
		m_SimGraphReady = false;
	}

	void AnimGraphPanel::EnsureSimulationGraph()
	{
		if (m_SimGraphReady)
			return;
		m_SimGraph = m_Graph;
		if (!m_InitialStateHint.empty() && m_SimGraph.FindState(m_InitialStateHint) != nullptr)
			m_SimGraph.SetInitialState(m_InitialStateHint);
		m_SimGraphReady = true;
	}

	void AnimGraphPanel::UpdateSimulation(float dt)
	{
		if (!m_Simulate && !m_Dirty)
			return;
		EnsureSimulationGraph();
		for (const auto& entry : m_Graph.GetParameterDefinitions())
		{
			const AnimGraph::AnimParameterDefinition& definition = entry.second;
			float value = ParamValue(definition.Name);
			if (definition.Type == AnimGraph::AnimParameterType::Bool)
				value = value != 0.0f ? 1.0f : 0.0f;
			m_SimGraph.SetFloat(definition.Name, value);
		}
		if (m_PreviewPlaying)
			m_SimGraph.Update(dt * m_PreviewSpeed);
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	bool AnimGraphPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (!ctrl || alt || Wui::WuiTextFocus::Get().BlocksShortcuts())
			return false;
		if (keyCode == KeyCodes::S && !shift)
		{
			SaveAsset();
			return true;
		}
		if (keyCode == KeyCodes::R && !shift)
		{
			ReloadAsset();
			return true;
		}
		if (keyCode == KeyCodes::Z)
		{
			if (shift)
				Redo();
			else
				Undo();
			return true;
		}
		if (keyCode == KeyCodes::Y && !shift)
		{
			Redo();
			return true;
		}
		return false;
	}
	void AnimGraphPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& inRect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.animgraph", "动画图");
		Wui::WuiRect rect = inRect;
		if (ctx.WindowKey().rfind("float:", 0) == 0)
		{
			const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			rect = { inRect.X / scale, inRect.Y / scale, inRect.W / scale, inRect.H / scale };
		}
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		const float dt = ctx.Input().FPS > 1.0f ? 1.0f / ctx.Input().FPS : 1.0f / 60.0f;
		if (m_StatusAge > 0.0f)
		{
			m_StatusAge = std::max(0.0f, m_StatusAge - dt);
			if (m_StatusAge == 0.0f)
				m_Status.clear();
		}
		if (!m_DeleteArmState.empty())
		{
			m_DeleteArmAge = std::max(0.0f, m_DeleteArmAge - dt);
			if (m_DeleteArmAge == 0.0f)
				m_DeleteArmState.clear();
		}

		const auto blank = PanelTargets::Press(ctx, "animgraph.blank", rect, PanelTargets::Id(m_LoadedPath), 0);
		if (blank.Pressed)
		{
			if (!Wui::HitTest(m_NameFieldRect, blank.PressPosition))
			{
				if (m_NameFieldWasFocused)
				{
					m_NameFieldWasFocused = false;
					RenameSelectedState(m_NameBuffer);
				}
			}
			if (!Wui::HitTest(m_ConditionFieldRect, blank.PressPosition))
				CommitPendingCondition();
		}
		if (ctx.PanelId().empty() || ctx.PanelId() == Id()) ConsumeOpenRequest();
		RefreshLiveBinding(host);
		if (m_ViewRevision != m_EditRevision)
		{
			m_ViewRevision = m_EditRevision;
			m_TrianglesDirty = true;
			m_SimGraphReady = false;
			if (!m_SelectedState.empty() && !m_Graph.FindState(m_SelectedState))
			{
				m_SelectedState = m_InitialStateHint;
				m_SelectedSample = m_SelectedTransition = -1;
				m_NameBufferKey.clear();
			}
		}
		UpdateSimulation(dt);
		const float outer = kGap;
		Wui::WuiRect toolbar { rect.X + outer, rect.Y + outer, rect.W - outer * 2.0f, kToolbarH };
		toolbar.H = LayoutGraphToolbar(ctx, toolbar, theme, m_Dirty).Height;
		RenderToolbar(ctx, toolbar, host, theme);

		float bodyTop = toolbar.Y + toolbar.H + kGap * 0.5f;
		if (m_OpenRowVisible)
		{
			const Wui::WuiRect openRow { toolbar.X, bodyTop, toolbar.W, kRowH + kGap };
			RenderOpenRow(ctx, openRow, host, theme);
			bodyTop += openRow.H + kGap * 0.5f;
		}

		const Wui::WuiRect modelRow { toolbar.X, bodyTop, toolbar.W, kRowH + 4.0f };
		RenderModelPickerRow(ctx, modelRow, host, theme);
		bodyTop += modelRow.H + kGap * 0.5f;

		const float bodyBottom = rect.Y + rect.H - outer - kStatusH - kGap * 0.5f;
		const float bodyH = std::max(0.0f, bodyBottom - bodyTop);
		const float bodyW = rect.W - outer * 2.0f;

		m_Narrow = bodyW < 760.0f;
		const float leftW = m_Narrow ? 185.0f : 226.0f;
		const float rightW = m_Narrow ? 0.0f : 316.0f;

		const Wui::WuiRect leftArea { rect.X + outer, bodyTop, leftW, bodyH };
		const float centerX = leftArea.X + leftArea.W + kGap;
		const float centerW = std::max(120.0f, bodyW - leftW - rightW - (m_Narrow ? kGap : kGap * 2.0f));
		const Wui::WuiRect centerArea { centerX, bodyTop, centerW, bodyH };

		RenderLeftColumn(ctx, leftArea, host, theme);

		if (m_Narrow)
		{
			RenderCenterColumn(ctx, centerArea, host, theme);
		}
		else
		{
			RenderCenterColumn(ctx, centerArea, host, theme);
			const Wui::WuiRect liveArea { centerArea.X + centerArea.W + kGap, bodyTop, rightW, bodyH };
			RenderLivePanel(ctx, liveArea, host, theme);
		}

		PushParameters(host);

		const Wui::WuiRect statusBar { rect.X + outer, rect.Y + rect.H - outer - kStatusH, bodyW, kStatusH };
		RenderStatusBar(ctx, statusBar, theme);

		const Wui::WuiId menuId = Wui::HashId("animgraph.newstate.menu");
		if (m_NewStateMenuOpen && !ctx.IsPopupOpen(menuId))
			ctx.OpenPopup(menuId);
		Wui::WuiRect newStatePanel {};
		if (Wui::BeginAutoPopup(ctx, menuId, m_NewStateMenuPos, 176.0f, &newStatePanel, theme, 4.0f, kRowH * 3.0f + 8.0f))
		{
			bool picked = false;
			const std::string labels[3] = { AGTr("kind.single", "Single Clip"), AGTr("kind.blend1d", "Blend 1D"),
				AGTr("kind.blend2d", "Blend 2D") };
			for (int i = 0; i < 3; ++i)
			{
				const Wui::WuiRect row = Wui::AutoPopupNextRow(ctx, kRowH, 0.0f);
				if (Wui::MenuItem(ctx, Wui::HashId(("animgraph.newstate.item." + std::to_string(i)).c_str()),
					row, labels[i], true, theme))
				{
					AddStateOfKind(static_cast<AnimStateKind>(i));
					picked = true;
				}
			}
			Wui::EndAutoPopup(ctx, menuId, theme, true, nullptr);
			if (picked || ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(menuId);
			if (!ctx.IsPopupOpen(menuId))
				m_NewStateMenuOpen = false;
		}
		else
		{
			m_NewStateMenuOpen = false;
		}

		if (!ctx.Input().MouseDown[0])
			m_EditTransactionKey.clear();
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::BarSurface(ctx, bar, theme.PanelHeader, theme.Border);

		const auto layout = LayoutGraphToolbar(ctx, bar, theme, m_Dirty);
		const auto path = m_LoadedPath.empty() ? AGTr("toolbar.untitled", "Untitled animation graph") : m_LoadedPath;
		Wui::LiteralLabel(ctx, layout.Path, path + (m_Dirty ? " *" : ""),
			m_Dirty ? theme.Warning : m_LoadedPath.empty() ? theme.TextMuted : theme.Text, theme.FontSizeBody);

		{
			Wui::WuiAccessNode document;
			document.Id = Wui::HashId("animgraph.document");
			document.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			document.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			document.Kind = "status";
			document.Label = path;
			document.Value = m_Dirty ? "dirty" : "clean";
			document.Tooltip = path;
			document.Rect = layout.Path;
			document.Interactive = false;
			Wui::WuiAccessibility::Get().Register(document);
		}
		struct ToolButton
		{
			Wui::WuiId Id;
			bool Enabled;
			std::string Tooltip;
		};
		const ToolButton buttons[] = {
			{ Wui::HashId("animgraph.toolbar.open"), true,
				AGTr("toolbar.open.tooltip", "Open a .wanimgraph by logical path (content-root relative, or engine/...).") },
			{ Wui::HashId("animgraph.toolbar.preview_3d"), true,
				AGTr("toolbar.preview_3d.tooltip", "Show or hide the embedded real-time 3D animation graph preview.") },
			{ Wui::HashId("animgraph.toolbar.locate"), !m_LoadedPath.empty(),
				AGTr("toolbar.locate.tooltip", "Reveal the asset file in the OS file explorer.") },
			{ Wui::HashId("animgraph.toolbar.save"), true,
				AGTr("toolbar.save.tooltip", "Save the graph to its .wanimgraph file (Ctrl+S while the panel is focused).") },
			{ Wui::HashId("animgraph.toolbar.reload"), !m_LoadedPath.empty(),
				AGTr("toolbar.reload.tooltip", "Discard unsaved edits and load the file again (Ctrl+R while the panel is focused).") },
			{ Wui::HashId("animgraph.toolbar.undo"), !m_UndoStack.empty(),
				m_UndoStack.empty() ? AGTr("toolbar.undo.disabled", "Nothing to undo.")
					: AGTr("toolbar.undo.tooltip", "Undo the last animation-graph edit (Ctrl+Z while the panel is focused).") },
			{ Wui::HashId("animgraph.toolbar.redo"), !m_RedoStack.empty(),
				m_RedoStack.empty() ? AGTr("toolbar.redo.disabled", "Nothing to redo.")
					: AGTr("toolbar.redo.tooltip", "Redo the last undone edit (Ctrl+Y or Ctrl+Shift+Z while the panel is focused).") },
			{ Wui::HashId("animgraph.toolbar.apply"), !host.IsReadOnlyMode() && !m_LoadedPath.empty(),
				AGTr("toolbar.apply.tooltip", "Bind the saved graph to the selected entity.") + " " + m_BoundName },
			{ Wui::HashId("animgraph.toolbar.save_apply"), !host.IsReadOnlyMode() && m_BoundEntity != entt::null,
				AGTr("toolbar.save_apply", "Save and apply") + " " + m_BoundName },
		};

		static_assert(std::size(buttons) == std::tuple_size_v<decltype(layout.Buttons)>);
		for (size_t i = 0; i < std::size(buttons); ++i)
		{
			const auto& button = buttons[i];
			if (layout.Labels[i].empty()) continue;
			const bool pressed = Wui::ActionButton(ctx, button.Id, layout.Buttons[i], layout.Labels[i], theme,
				button.Enabled, button.Tooltip, false);
			if (pressed)
			{
				if (button.Id == Wui::HashId("animgraph.toolbar.open"))
				{
					m_OpenRowVisible = !m_OpenRowVisible;
					if (m_OpenRowVisible)
					{
						m_OpenPathBuffer = m_LoadedPath;
						ctx.SetFocus(Wui::HashId("animgraph.open.path"));
					}
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.preview_3d"))
				{
					m_ShowPreview3D = !m_ShowPreview3D;
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.locate"))
				{
					if (!Wui::LocateAssetWithHook(m_LoadedPath))
						SetStatus(AGFmt("status.reveal_failed", "Could not reveal {path} in the file explorer",
				{ { "path", m_LoadedPath } }), true);
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.save"))
				{
					SaveAsset();
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.reload"))
				{
					ReloadAsset();
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.undo"))
				{
					Undo();
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.redo"))
				{
					Redo();
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.save_apply"))
				{
					if (SaveAsset()) ApplyToSelected(host);
				}
				else if (button.Id == Wui::HashId("animgraph.toolbar.apply"))
				{
					ApplyToSelected(host);
				}
			}
		}

		if (m_StatusAge > 0.0f)
		{
			const float alpha = std::min(1.0f, m_StatusAge / 1.5f);
			const Wui::WuiColor color = m_StatusError ? theme.Danger : theme.Success;
			Wui::PanelBackground(ctx, { bar.X, bar.Y + bar.H - 2.0f, bar.W, 2.0f },
				WithAlpha(color, alpha), 0.0f);
		}
	}

	void AnimGraphPanel::RenderOpenRow(Wui::WuiContext& ctx, const Wui::WuiRect& row, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		Wui::PanelBackground(ctx, row, theme.ContentBg, theme.Radius);

		const float openW = 64.0f;
		const float cancelW = 64.0f;
		const float fieldW = std::max(60.0f, row.W - openW - cancelW - theme.Pad * 3.0f);
		const Wui::WuiRect field { row.X + theme.Pad, row.Y + 2.0f, fieldW, kRowH };

		Wui::TextFieldA11y a11y;
		a11y.Label = AGTr("open.path", "Animation graph path");
		a11y.Placeholder = "animation/locomotion.wanimgraph";
		const bool submitted = Wui::TextField(ctx, Wui::HashId("animgraph.open.path"), field,
			m_OpenPathBuffer, theme, nullptr, &a11y);

		const Wui::WuiRect openButton { field.X + field.W + theme.PadSmall, field.Y, openW, kRowH };
		const Wui::WuiRect cancelButton { openButton.X + openW + theme.PadSmall, field.Y, cancelW, kRowH };

		const bool openPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.open.confirm"), openButton,
			AGTr("open.confirm", "Open"), theme, true,
			AGTr("open.confirm.tooltip", "Load the graph at this logical path (content root or engine/...)."), false);
		const bool cancelPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.open.cancel"), cancelButton,
			AGTr("open.cancel", "Cancel"), theme, true,
			AGTr("open.cancel.tooltip", "Close the path entry without loading anything."), false);

		if (submitted || openPressed)
		{
			if (!m_OpenPathBuffer.empty())
				host.OpenAnimGraph(m_OpenPathBuffer);
			m_OpenRowVisible = false;
			ctx.SetFocus(0);
		}
		else if (cancelPressed)
		{
			m_OpenRowVisible = false;
			ctx.SetFocus(0);
		}
	}

	void AnimGraphPanel::RenderModelPickerRow(Wui::WuiContext& ctx, const Wui::WuiRect& row, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, row, theme.ContentBg, theme.Radius);

		const float labelW = std::clamp(row.W * 0.28f, 96.0f, 130.0f);
		Wui::LabelWithTerm(ctx, { row.X + theme.Pad, row.Y + 5.0f },
			AGTr("target_model.label", "Target Model:"), "", theme.TextMuted, theme.FontSizeCaption, theme, labelW - theme.Pad - 4.0f);

		const float inspectW = 76.0f;
		const float comboW = std::max(40.0f, row.W - labelW - inspectW - theme.PadSmall - theme.Pad * 2.0f);
		const Wui::WuiRect comboRect { row.X + labelW + theme.Pad, row.Y + 2.0f, comboW, kRowH };
		Editor::AssetFieldOptions options;
		options.Extensions = ".wmodel";
		options.Owner = "animgraph.target_model/" + m_LoadedPath;
		options.EmptyLabel = AGTr("target_model.pick", "Auto / Entity Binding");
		options.Tooltip = AGTr("target_model.tooltip",
			"Specify a .wmodel to preview this AnimGraph in real time and populate clip pickers.");
		std::string model = m_TargetModelPath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), comboRect,
			AGTr("target_model.label", "Target Model"), model, options, host))
		{
			PushUndo();
			m_TargetModelPath = std::move(model);
			m_Graph.SetModelHint(m_TargetModelPath);
			RefreshModel(host);
			MarkDirty();
		}

		const std::string effectivePath = ModelLogicalPathForSelected(host);
		const Wui::WuiRect previewBtnRect { comboRect.X + comboRect.W + theme.PadSmall, row.Y + 2.0f, inspectW, kRowH };
		const bool hasValidModel = !effectivePath.empty() || m_ModelValid;
		const std::string previewPath = !effectivePath.empty() ? effectivePath : m_ModelKey;
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.target_model.preview"), previewBtnRect,
			AGTr("target_model.preview", "Inspect"), theme, hasValidModel,
			AGTr("target_model.preview_tip", "Open standalone Model Preview panel for this model"), false))
		{
			if (!previewPath.empty())
			{
				host.OpenModelPreview(previewPath);
				host.FocusIndependentWindow("model:" + previewPath);
			}
		}
	}


	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderLeftColumn(Wui::WuiContext& ctx, const Wui::WuiRect& viewport, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		if (viewport.H <= 0 || viewport.W <= 0) return;
		Wui::PanelBackground(ctx, viewport, theme.CardBg, theme.Radius);

		// The panel has a background press target for committing in-place edits.
		// Give each visible ListView row its own route so the background cannot
		// swallow a selection and a release over another row is cancelled.
		const auto pickRow = [&](const std::vector<Wui::ListViewItem>& items, const Wui::ListViewResult& result,
			const Wui::WuiRect& area, Wui::WuiId listId)
		{
			int selected = result.KeyMoveTo >= 0 ? result.KeyMoveTo : result.KeyActivate;
			for (size_t i = 0; i < items.size() && i < result.ItemRects.size(); ++i)
			{
				const auto row = Wui::IntersectRect(area, result.ItemRects[i]);
				if (row.W <= 0 || row.H <= 0 || items[i].Disabled) continue;
				if (ctx.RouteActionTarget(items[i].Id, row, "list-row", true, PanelTargets::Id(m_LoadedPath)).Activated)
				{
					selected = static_cast<int>(i);
					ctx.SetFocus(listId);
				}
			}
			return selected;
		};
		// Reserve both list headers, two action rows, and room for list contents
		// before placing the destructive footer. The layer selection can change this frame.
		const float minHeight = 4 * kRowH + 2 * kGap + 16 + 4 * theme.PadSmall + 152;
		Wui::WuiRect area = viewport;
		auto& scroll = ctx.Persist<float>(Wui::HashId("animgraph.left.offset"), 0.0f);
		if (viewport.H < minHeight)
		{
			area.W -= 16;
			area.H = minHeight;
			Wui::ScrollBar(ctx, Wui::HashId("animgraph.left.scroll"),
				{viewport.X + viewport.W - 12, viewport.Y, 12, viewport.H}, minHeight, viewport.H, scroll, theme, false);
			area.Y -= scroll;
		}
		else scroll = 0;
		const auto oldStateScroll = m_StateScroll, oldLayerScroll = m_LayerScroll;
		Wui::ClipScope clip(ctx, viewport);

		// ---- States ----
		Wui::Label(ctx, { area.X + theme.Pad, area.Y + 5.0f }, AGTr("states.header", "STATES"), theme.TextMuted,
			theme.FontSizeCaption);
		const Wui::WuiRect addState { area.X + area.W - kRowH - theme.PadSmall, area.Y + 1.0f, kRowH, kRowH };
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.states.add"), addState, "+", theme, true,
			AGTr("states.add.tooltip", "New state: Single Clip, Blend 1D or Blend 2D."), false))
		{
			m_NewStateMenuOpen = !m_NewStateMenuOpen;
			m_NewStateMenuPos = { addState.X - 136.0f, addState.Y + addState.H };
			if (m_NewStateMenuOpen)
				ctx.OpenPopup(Wui::HashId("animgraph.newstate.menu"));
			else
				ctx.ClosePopup(Wui::HashId("animgraph.newstate.menu"));
		}

		const float deleteH = kRowH + theme.PadSmall;
		const float layersHeaderH = kRowH + 16.0f + kGap;
		const float footerH = kRowH + theme.PadSmall;
		const float listTop = area.Y + kRowH + 1.0f;
		const float listBottom = area.Y + area.H - footerH - theme.PadSmall;
		const float listBudget = std::max(140.0f, listBottom - listTop - deleteH - layersHeaderH);
		const float statesH = std::max(72.0f, listBudget * 0.55f);

		const Wui::WuiRect statesList { area.X + theme.PadSmall, listTop,
			area.W - theme.PadSmall * 2.0f, statesH };

		std::vector<std::string> stateNames;
		std::vector<Wui::ListViewItem> stateItems;
		stateNames.reserve(m_Graph.GetStates().size());
		stateItems.reserve(m_Graph.GetStates().size());
		for (const auto& entry : m_Graph.GetStates())
		{
			stateNames.push_back(entry.first);
			Wui::ListViewItem item;
			item.Id = Wui::HashId(("animgraph.state.row." + entry.first).c_str());
			item.Label = entry.first;
			item.SubLabel = KindBadge(entry.second.Kind);
			item.Selected = entry.first == m_SelectedState;
			stateItems.push_back(std::move(item));
		}

		if (stateItems.empty())
		{
			Wui::EmptyState(ctx, statesList, "", AGTr("states.empty.title", "No states"),
				AGTr("states.empty.body", "Create Clip / Blend 1D / Blend 2D states with +."),
				"", 0, theme);
		}
		else
		{
			const Wui::ListViewResult result = Wui::ListView(ctx, statesList, stateItems, kRowH, m_StateScroll,
				theme, Wui::HashId("animgraph.states.list"));
			const int row = pickRow(stateItems, result, statesList, Wui::HashId("animgraph.states.list"));
			if (row >= 0 && static_cast<size_t>(row) < stateNames.size())
			{
				const std::string& picked = stateNames[static_cast<size_t>(row)];
				m_CenterTab = 0;
				if (picked != m_SelectedState)
				{
					CommitPendingCondition();
					if (m_TransitionEditKey.empty() || m_TransitionError.empty())
					{
						m_SelectedState = picked;
						m_SelectedSample = -1;
						m_SelectedTransition = -1;
						m_TransitionEditKey.clear();
						m_TransitionError.clear();
						m_TrianglesDirty = true;
						m_CenterScroll = 0.0f;
						m_NameBufferKey.clear();
					}
				}
			}
		}

		float y = statesList.Y + statesList.H + theme.PadSmall;
		const Wui::WuiRect deleteState { area.X + theme.Pad, y, area.W - theme.Pad * 2.0f, kRowH };
		const bool armed = !m_SelectedState.empty() && m_DeleteArmState == m_SelectedState;
		const std::string deleteLabel = armed
			? AGTr("states.delete.confirm", "Confirm Delete")
			: (m_SelectedState.empty() ? AGTr("states.delete.none", "Delete State")
				: AGFmt("states.delete.named", "Delete '{name}'", { { "name", m_SelectedState } }));
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.states.delete"), deleteState, deleteLabel, theme,
			!m_SelectedState.empty(),
			armed ? AGTr("states.delete.tooltip.armed", "Click again to delete this state. Transitions pointing at it are removed.")
				: AGTr("states.delete.tooltip", "Delete the selected state (two clicks: the first one only arms the action)."),
			true))
		{
			if (armed)
			{
				DeleteSelectedState();
			}
			else
			{
				m_DeleteArmState = m_SelectedState;
				m_DeleteArmAge = 3.0f;
			}
		}

		y += kRowH + kGap;
		Wui::Label(ctx, { area.X + theme.Pad, y + 5.0f }, AGTr("layers.header", "LAYERS"), theme.TextMuted, theme.FontSizeCaption);
		const Wui::WuiRect addLayer { area.X + area.W - kRowH - theme.PadSmall, y + 1.0f, kRowH, kRowH };
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layers.add"), addLayer, "+", theme, true,
			AGTr("layers.add.tooltip", "Add an additive upper-body layer (clip + weight parameter + bone mask)."), false))
		{
			PushUndo();
			AnimLayer layer;
			layer.Name = UniqueLayerName(m_Graph, "UpperBody");
			layer.ClipName = "Aim";
			layer.WeightParameter = "AimWeight";
			layer.BoneMask.push_back(BoneMaskEntry { "Spine", 0.25f });
			layer.BoneMask.push_back(BoneMaskEntry { "Chest", 1.0f });
			layer.BoneMask.push_back(BoneMaskEntry { "Neck", 1.0f });
			layer.BoneMask.push_back(BoneMaskEntry { "Head", 1.0f });
			std::vector<AnimLayer> layers = m_Graph.GetLayers();
			layers.push_back(layer);
			m_Graph.SetLayers(std::move(layers));
			m_SelectedLayer = layer.Name;
			MarkDirty();
		}

		Wui::Label(ctx, { area.X + theme.Pad, y + kRowH + 2.0f },
			Wui::EllipsizeMiddleToWidth(ctx, AGTr("layers.hint", "Select a layer, then edit clip / weight / mask in the center column."),
				area.W - theme.Pad * 2.0f, theme.FontSizeCaption),
			theme.TextDisabled, theme.FontSizeCaption);
		const float layersTop = y + kRowH + 16.0f;
		const Wui::WuiRect layersList { area.X + theme.PadSmall, layersTop,
			area.W - theme.PadSmall * 2.0f, std::max(40.0f, listBottom - layersTop) };
		std::vector<std::string> layerNames;
		std::vector<Wui::ListViewItem> layerItems;
		for (const AnimLayer& layer : m_Graph.GetLayers())
		{
			layerNames.push_back(layer.Name);
			Wui::ListViewItem item;
			item.Id = Wui::HashId(("animgraph.layer.row." + layer.Name).c_str());
			item.Label = layer.Name;
			const std::string clipLabel = layer.ClipName.empty() ? AGTr("layers.no_clip", "(no clip)") : layer.ClipName;
			const std::string weightLabel = layer.WeightParameter.empty()
				? AGTr("layers.no_weight", "(no weight parameter)") : layer.WeightParameter;
			item.SubLabel = clipLabel + "  ·  " + weightLabel;
			item.Selected = layer.Name == m_SelectedLayer;
			layerItems.push_back(std::move(item));
		}
		if (layerItems.empty())
		{
			Wui::EmptyState(ctx, layersList, "", AGTr("layers.empty.title", "No layers"),
				AGTr("layers.empty.body", "Add a layer to blend an upper-body clip over the base pose."), "", 0, theme);
		}
		else
		{
			const Wui::ListViewResult result = Wui::ListView(ctx, layersList, layerItems, kRowH, m_LayerScroll,
				theme, Wui::HashId("animgraph.layers.list"));
			const int row = pickRow(layerItems, result, layersList, Wui::HashId("animgraph.layers.list"));
			if (row >= 0 && static_cast<size_t>(row) < layerNames.size())
			{
				m_SelectedLayer = layerNames[static_cast<size_t>(row)];
				m_CenterScroll = 0.0f;
				m_LayerCardScroll = 0.0f;
				m_CenterTab = 1;
				m_LayerMaskScroll = 0.0f;
				m_LayerMaskTextKey.clear();
				m_NewParameterRowVisible = false;
				m_NewParameterBuffer.clear();
			}
		}

		if (!m_SelectedLayer.empty())
		{
			const Wui::WuiRect deleteLayer { area.X + theme.Pad, area.Y + area.H - kRowH - theme.PadSmall,
				area.W - theme.Pad * 2.0f, kRowH };
			if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layers.delete"), deleteLayer,
				AGTr("layers.delete", "Delete Layer"), theme, true,
				AGTr("layers.delete.tooltip", "Remove the selected layer."), true))
			{
				PushUndo();
				std::vector<AnimLayer> layers = m_Graph.GetLayers();
				layers.erase(std::remove_if(layers.begin(), layers.end(),
					[this](const AnimLayer& layer) { return layer.Name == m_SelectedLayer; }), layers.end());
				m_Graph.SetLayers(std::move(layers));
				m_SelectedLayer.clear();
				MarkDirty();
			}
		}
		if (viewport.H < minHeight && ctx.IsHovered(viewport)
			&& oldStateScroll == m_StateScroll && oldLayerScroll == m_LayerScroll)
			scroll = std::clamp(scroll - ctx.Input().Wheel * 40.0f, 0.0f, minHeight - viewport.H);
	}

	void AnimGraphPanel::RenderLayersCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		RenderLayerCard(ctx, area, host, theme);
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderCenterColumn(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		if (!m_TransitionEditKey.empty())
		{
			size_t editIndex = 0;
			const std::string editState = TrimStateKeyIndex(m_TransitionEditKey, editIndex);
			(void)editIndex;
			if (!editState.empty() && editState != m_SelectedState)
			{
				CommitPendingCondition();
				if (!m_TransitionEditKey.empty() && !m_TransitionError.empty())
					m_SelectedState = editState;
			}
		}
		const AnimState* state = SelectedState();
		const size_t transitionCount = state ? state->Transitions.size() : 0u;
		const size_t sampleCount = state
			? (state->Kind == AnimStateKind::BlendSpace1D ? state->Blend1D.GetSampleCount()
				: (state->Kind == AnimStateKind::BlendSpace2D ? state->Blend2D.GetSampleCount() : 0u))
			: 0u;

		const float samplesCardH = kRowH + 1.0f + kSampleRowH * static_cast<float>(sampleCount) + kRowH + 2.0f;
		const float availableH = std::max(120.0f, area.H - kRowH - kGap * 0.5f);
		const float graphH = std::min(
			std::clamp(availableH * (m_Narrow ? 0.60f : 0.52f), 200.0f, 620.0f), availableH);
		auto transitionRowHeight = [this, state](size_t index)
		{
			const bool expanded = m_TransitionEditKey == (m_SelectedState + "#" + std::to_string(index));
			bool multiNote = false;
			if (expanded && state && index < state->Transitions.size())
			{
				const std::string& expression = state->Transitions[index].ConditionExpression;
				SimpleConditionClause probe;
				multiNote = !TrimAscii(expression).empty()
					&& !ParseSimpleConditionClause(expression, probe);
			}
			return TransitionRowHeight(expanded, expanded && m_TransitionAdvancedOpen,
				expanded && !m_TransitionError.empty(), multiNote);
		};
		float transitionsBodyH = 0.0f;
		for (size_t i = 0; i < transitionCount; ++i)
			transitionsBodyH += transitionRowHeight(i) + theme.PadSmall;
		const float transitionsCardH = kRowH + theme.PadSmall + transitionsBodyH + kRowH + theme.PadSmall;

		const int tabCount = m_Narrow ? 3 : 2;
		const Wui::WuiRect tabBar { area.X + theme.PadSmall, area.Y,
			area.W - theme.PadSmall * 2.0f, kRowH };
		const float tabW = std::max(1.0f, (tabBar.W - theme.PadSmall * static_cast<float>(tabCount - 1))
			/ static_cast<float>(tabCount));
		const Wui::WuiRect stateTab { tabBar.X, tabBar.Y, tabW, kRowH };
		const Wui::WuiRect layerTab { stateTab.X + tabW + theme.PadSmall, tabBar.Y, tabW, kRowH };
		const std::string stateTabLabel = (m_CenterTab == 0 ? "● " : "")
			+ AGTr("center.tab.state", "State");
		const std::string layerTabLabel = (m_CenterTab == 1 ? "● " : "")
			+ AGTr("center.tab.layer", "Layer");
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.center.tab.state"), stateTab, stateTabLabel,
			theme, true, AGTr("center.tab.state.tooltip", "State properties / blend space / transitions."), false))
			m_CenterTab = 0;
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.center.tab.layer"), layerTab, layerTabLabel,
			theme, true, AGTr("center.tab.layer.tooltip", "Additive layers: clip / weight parameter / bone mask."), false))
			m_CenterTab = 1;

		if (m_Narrow)
		{
			const Wui::WuiRect liveTab { layerTab.X + tabW + theme.PadSmall, tabBar.Y,
				std::max(1.0f, tabBar.X + tabBar.W - (layerTab.X + tabW + theme.PadSmall)), kRowH };
			const std::string liveTabLabel = (m_CenterTab == 2 ? "● " : "")
				+ AGTr("center.tab.live", "Preview");
			if (Wui::ActionButton(ctx, Wui::HashId("animgraph.center.tab.live"), liveTab, liveTabLabel,
				theme, true, AGTr("center.tab.live.tooltip", "Live preview: parameters, runtime state and simulation."), false))
				m_CenterTab = 2;
		}
		else if (m_CenterTab > 1)
		{
			m_CenterTab = 0;
		}

		const Wui::WuiRect contentArea { area.X, tabBar.Y + kRowH + kGap * 0.5f, area.W,
			std::max(40.0f, area.H - kRowH - kGap * 0.5f) };

		if (m_CenterTab == 1)
		{
			const float layerH = std::max(kLayerCardH, contentArea.H - kGap * 2.0f);
			const float contentH = layerH + kGap * 2.0f;
			if (m_SelectedLayer.empty())
			{
				Wui::EmptyState(ctx, contentArea, "", AGTr("center.layer.empty.title", "No layer selected"),
					AGTr("center.layer.empty.body", "Pick a layer in the left column, or add one with +."),
					"", 0, theme);
				return;
			}
			if (!Wui::BeginScrollArea(ctx, contentArea, contentH, m_LayerCardScroll, theme, 0))
				return;
			const Wui::WuiRect layerCard { contentArea.X + theme.PadSmall, contentArea.Y + kGap - m_LayerCardScroll,
				contentArea.W - theme.PadSmall * 2.0f, layerH };
			RenderLayerCard(ctx, layerCard, host, theme);
			Wui::EndScrollArea(ctx);
			if (contentH > contentArea.H + 1.0f)
			{
				const float barW = 6.0f;
				Wui::ScrollBar(ctx, Wui::HashId("animgraph.center.layer.scrollbar"),
					{ contentArea.X + contentArea.W - barW - 2.0f, contentArea.Y, barW, contentArea.H },
					contentH, contentArea.H, m_LayerCardScroll, theme, false);
			}
			return;
		}

		if (m_Narrow && m_CenterTab == 2)
		{
			RenderLivePanel(ctx, contentArea, host, theme);
			return;
		}

		float contentH = kGap + graphH + kGap;
		contentH += kStateCardH + kGap;
		if (state && state->Kind != AnimStateKind::SingleClip)
		{
			contentH += kBlendCardH + kGap;
			contentH += samplesCardH + kGap;
		}
		contentH += transitionsCardH + kGap;
		contentH += kGap;

		m_CanvasWheel = 0.0f;
		{
			const Wui::WuiRect predictedGraph { area.X + theme.PadSmall, contentArea.Y + kGap - m_CenterScroll,
				area.W - theme.PadSmall * 2.0f, graphH };
			if (ctx.IsHovered(predictedGraph) && std::fabs(ctx.Input().Wheel) > 0.001f)
			{
				m_CanvasWheel = ctx.Input().Wheel;
				ctx.Input().Wheel = 0.0f;
			}
		}

		if (m_RevealTransitionRow)
		{
			float transitionTop = kGap + graphH + kGap + kStateCardH + kGap;
			if (state && state->Kind != AnimStateKind::SingleClip)
				transitionTop += kBlendCardH + kGap + samplesCardH + kGap;
			m_CenterScroll = std::max(0.0f, transitionTop - kGap);
			m_RevealTransitionRow = false;
		}

		if (!Wui::BeginScrollArea(ctx, contentArea, contentH, m_CenterScroll, theme, 0))
			return;

		float y = contentArea.Y + kGap - m_CenterScroll;
		const Wui::WuiRect stateGraph { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, graphH };
		RenderStateGraph(ctx, stateGraph, host, theme);
		y += graphH + kGap;

		const Wui::WuiRect stateCard { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, kStateCardH };
		RenderStateCard(ctx, stateCard, host, theme);
		y += kStateCardH + kGap;

		state = SelectedState();
		if (state && state->Kind != AnimStateKind::SingleClip)
		{
			const Wui::WuiRect blendCard { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, kBlendCardH };
			RenderBlendSpaceCard(ctx, blendCard, host, theme);
			y += kBlendCardH + kGap;

			state = SelectedState();
			const size_t liveSamples = state ? static_cast<size_t>(state->Kind == AnimStateKind::BlendSpace1D
				? state->Blend1D.GetSampleCount()
				: (state->Kind == AnimStateKind::BlendSpace2D ? state->Blend2D.GetSampleCount() : 0u)) : 0u;
			const float samplesH = kRowH + 1.0f + kSampleRowH * static_cast<float>(liveSamples) + kRowH + 2.0f;
			const Wui::WuiRect samplesCard { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, samplesH };
			RenderSamplesCard(ctx, samplesCard, host, theme);
			y += samplesH + kGap;
		}

		state = SelectedState();
		const size_t liveTransitions = state ? state->Transitions.size() : 0u;
		float liveTransitionsBodyH = 0.0f;
		for (size_t i = 0; i < liveTransitions; ++i)
			liveTransitionsBodyH += transitionRowHeight(i) + theme.PadSmall;
		const float transitionsH = kRowH + theme.PadSmall + liveTransitionsBodyH + kRowH + theme.PadSmall;
		const Wui::WuiRect transitionsCard { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, transitionsH };
		RenderTransitionsCard(ctx, transitionsCard, host, theme);
		y += transitionsH + kGap;

		Wui::EndScrollArea(ctx);
		if (contentH > contentArea.H + 1.0f)
		{
			const float barW = 6.0f;
			Wui::ScrollBar(ctx, Wui::HashId("animgraph.center.state.scrollbar"),
				{ contentArea.X + contentArea.W - barW - 2.0f, contentArea.Y, barW, contentArea.H },
				contentH, contentArea.H, m_CenterScroll, theme, false);
		}
	}

	void AnimGraphPanel::RenameSelectedState(const std::string& newName)
	{
		const AnimState* state = SelectedState();
		if (state == nullptr || newName.empty() || newName == state->Name)
			return;
		AnimState updated = *state;
		updated.Name = newName;
		if (ReplaceState(state->Name, updated))
			m_NameBufferKey.clear();
	}

	void AnimGraphPanel::CommitPendingCondition()
	{
		if (m_TransitionEditKey.empty())
			return;
		size_t index = 0;
		const std::string stateName = TrimStateKeyIndex(m_TransitionEditKey, index);
		const AnimState* live = stateName.empty() ? nullptr : m_Graph.FindState(stateName);
		if (live == nullptr || index >= live->Transitions.size())
		{
			m_TransitionEditKey.clear();
			m_TransitionError.clear();
			return;
		}

		const AnimTransition& transition = live->Transitions[index];
		std::string expression = transition.ConditionExpression;
		if (m_TransitionAdvancedOpen)
		{
			expression = TrimAscii(m_TransitionExprBuffer);
			if (!expression.empty())
			{
				std::string parseError;
				if (!AnimGraphCondition::Parse(expression, &parseError))
				{
					m_TransitionError = parseError.empty()
						? AGTr("transitions.invalid_expression", "Invalid condition expression.")
						: AGTr("transitions.invalid_expression_detail", "Invalid condition: ") + parseError;
					return;
				}
			}
		}
		else
		{
			SimpleConditionClause clause;
			if (ParseSimpleConditionClause(transition.ConditionExpression, clause))
			{
				const AnimGraph::AnimParameterDefinition* definition = m_Graph.FindParameterDefinition(clause.Name);
				if (definition != nullptr && definition->Type == AnimGraph::AnimParameterType::Float)
				{
					const std::string text = TrimAscii(m_TransitionValueBuffer);
					char* end = nullptr;
					const float parsed = std::strtof(text.c_str(), &end);
					if (text.empty() || end == text.c_str() || *end != '\0')
					{
						m_TransitionError = AGTr("transitions.invalid_value", "The condition value must be a number.");
						return;
					}
					const float value = std::clamp(parsed, definition->MinValue, definition->MaxValue);
					expression = clause.Name + " " + clause.Op + " " + FormatFloat(value, 2);
					m_TransitionValueBuffer = FormatFloat(value, 2);
				}
			}
		}

		m_TransitionError.clear();
		m_TransitionExprBuffer = expression;
		if (transition.ConditionExpression == expression)
		{
			m_TransitionEditKey.clear();
			m_ConditionFieldRect = {};
			return;
		}

		AnimState updated = *live;
		updated.Transitions[index].ConditionExpression = expression;
		if (ReplaceState(updated.Name, updated))
		{
			m_TransitionEditKey.clear();
			m_ConditionFieldRect = {};
		}
	}
	void AnimGraphPanel::RenderStateCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X + theme.Pad, area.Y + 2.0f, area.W - theme.Pad * 2.0f, kRowH },
			AGTr("state.title", "State"), theme.Text, theme, theme.FontSizeTitle);

		const AnimState* state = SelectedState();
		if (state == nullptr)
		{
			Wui::EmptyState(ctx, area, "", AGTr("state.empty.title", "No state selected"),
				AGTr("state.empty.body", "Pick a state on the left, or create one with the + button."), "", 0, theme);
			return;
		}
		const std::string stateName = state->Name;

		const float labelW = std::clamp(area.W * 0.28f, 76.0f, 110.0f);
		float y = area.Y + kRowH + 6.0f;
		const float controlX = area.X + theme.Pad + labelW;
		const float controlW = std::max(40.0f, area.W - theme.Pad * 2.0f - labelW);

		// Name
		Wui::LabelWithTerm(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("state.name", "Name"), "", theme.TextMuted, theme.FontSizeSmall, theme, labelW - 4.0f);
		if (m_NameBufferKey != stateName)
		{
			m_NameBufferKey = stateName;
			m_NameBuffer = stateName;
		}
		m_NameFieldRect = { controlX, y, controlW, kRowH };
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = AGTr("state.name.a11y", "State name");
		nameA11y.Placeholder = "Idle";
		const Wui::WuiId nameId = Wui::HashId("animgraph.state.name");
		const bool wasFocused = m_NameFieldWasFocused;
		const bool submitted = Wui::TextField(ctx, nameId, { controlX, y, controlW, kRowH }, m_NameBuffer,
			theme, nullptr, &nameA11y);
		Wui::Tooltip(ctx, { controlX, y, controlW, kRowH },
			AGTr("state.name.tooltip", "State name used by transitions and by the runtime readback. Enter or click away to commit."));
		const bool focused = ctx.Focus() == nameId;
		if (submitted)
		{
			RenameSelectedState(m_NameBuffer);
			ctx.SetFocus(0);
		}
		else if (wasFocused && !focused)
		{
			RenameSelectedState(m_NameBuffer);
		}
		m_NameFieldWasFocused = focused;
		y += kRowH + 4.0f;

		// Kind
		state = SelectedState();
		if (state == nullptr)
			return;
		Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("state.kind", "Kind"), theme.TextMuted, theme.FontSizeSmall);
		std::vector<std::string> kinds { AGTr("kind.single", "Single Clip"), AGTr("kind.blend1d", "Blend 1D"),
			AGTr("kind.blend2d", "Blend 2D") };
		int kindIndex = static_cast<int>(state->Kind);
		if (Wui::Combo(ctx, Wui::HashId("animgraph.state.kind"), { controlX, y, controlW, kRowH }, "",
			kinds, kindIndex, theme))
		{
			AnimState updated = *state;
			updated.Kind = static_cast<AnimStateKind>(kindIndex);
			if (updated.Kind == AnimStateKind::BlendSpace1D && updated.Blend1D.GetSampleCount() == 0)
			{
				updated.Blend1D.AddSample(0.0f, updated.ClipName.empty() ? "Idle" : updated.ClipName);
				updated.Blend1D.AddSample(1.6f, "Walk");
				updated.Blend1D.AddSample(4.5f, "Run");
			}
			if (updated.Kind == AnimStateKind::BlendSpace2D && updated.Blend2D.GetSampleCount() == 0)
			{
				updated.Blend2D.AddSample({ 0.0f, 0.0f }, updated.ClipName.empty() ? "Idle" : updated.ClipName);
				updated.Blend2D.AddSample({ 1.6f, 0.0f }, "Walk");
				updated.Blend2D.AddSample({ 4.5f, 0.0f }, "Run");
				updated.Blend2D.AddSample({ 1.6f, 90.0f }, "StrafeRight");
				updated.Blend2D.AddSample({ 1.6f, -90.0f }, "StrafeLeft");
			}
			if (ReplaceState(stateName, updated))
			{
				m_SelectedSample = -1;
				m_TrianglesDirty = true;
			}
		}
		Wui::Tooltip(ctx, { controlX, y, controlW, kRowH },
			AGTr("state.kind.tooltip", "Single Clip plays one clip; Blend 1D/2D blend samples by the state's X/Y parameter definitions."));
		y += kRowH + 4.0f;

		// Clip
		state = SelectedState();
		if (state == nullptr)
			return;
		Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("state.clip", "Clip"), theme.TextMuted, theme.FontSizeSmall);
		if (state->Kind == AnimStateKind::SingleClip)
		{
			std::string clip = state->ClipName;
			if (RenderClipField(ctx, host, { controlX, y, controlW, kRowH }, "state/" + stateName,
				AGTr("state.clip", "Clip"), clip,
				AGTr("state.clip_tooltip", "Select an animation clip asset (.wclip) or embedded model clip.")))
			{
				AnimState updated = *state;
				updated.ClipName = std::move(clip);
				ReplaceState(stateName, updated);
				state = SelectedState();
				if (!state)
					return;
			}

			y += kRowH + 4.0f;
			if (!state->ClipName.empty())
			{
				std::string metaLine;
				if (state->ClipName.find(".wclip") != std::string::npos)
				{
					metaLine = AGTr("state.clip.asset_prefix", "Clip asset - ") + ShortenPath(state->ClipName);
				}
				else
				{
					const ModelClipInfo selectedClip = FindModelClip(m_Model, state->ClipName);
					metaLine = selectedClip.Clip != nullptr
						? AGFmt("state.clip.selected_meta", "· {frames} 帧 / {seconds} 秒",
							{ { "frames", std::to_string(selectedClip.Frames) }, { "seconds", FormatFloat(selectedClip.Duration, 2) } })
						: (AGTr("state.clip.embedded_prefix", "片段: ") + state->ClipName);
				}
				Wui::Label(ctx, { controlX, y }, Wui::EllipsizeMiddleToWidth(ctx, metaLine, controlW, theme.FontSizeCaption),
					theme.TextMuted, theme.FontSizeCaption);
				Wui::Tooltip(ctx, { controlX, y, controlW, 14.0f }, metaLine);
				y += 18.0f;
			}
		}
		else
		{
			Wui::Label(ctx, { controlX, y + 4.0f },
				AGFmt("state.samples_hint", "{count} samples - edit the clip column below",
					{ { "count", std::to_string(state->Kind == AnimStateKind::BlendSpace1D
						? state->Blend1D.GetSampleCount() : state->Blend2D.GetSampleCount()) } }),
				theme.TextMuted, theme.FontSizeSmall);
			y += kRowH + 4.0f;
		}

		state = SelectedState();
		if (state == nullptr)
			return;
		bool loop = state->Loop;
		const float speedValue = state->Speed;
		const float loopW = 86.0f;
		if (Wui::Checkbox(ctx, Wui::HashId("animgraph.state.loop"), { area.X + theme.Pad, y, loopW, kRowH },
			AGTr("state.loop", "Loop"), loop, theme))
		{
			AnimState updated = *state;
			updated.Loop = loop;
			ReplaceState(stateName, updated);
		}
		Wui::Tooltip(ctx, { area.X + theme.Pad, y, loopW, kRowH },
			AGTr("state.loop.tooltip", "Loop the clip at its end. Non-looping clips clamp to the last frame."));

		const float speedFieldW = 80.0f;
		const Wui::WuiRect speedRect { area.X + theme.Pad + loopW + theme.Pad, y, speedFieldW, kRowH };
		float speed = speedValue;
		const Wui::WuiId speedId = Wui::HashId("animgraph.state.speed");
		if (Wui::DragFloat(ctx, speedId, speedRect, speed, 0.01f, 0.0f, 10.0f, theme)
			&& std::fabs(speed - speedValue) > 0.00001f)
		{
			const bool continuous = ctx.Input().MouseDown[0]
				&& (ctx.IsHovered(speedRect) || ctx.Focus() == speedId);
			BeginContinuousEdit("state.speed", continuous);
			state = SelectedState();
			if (state != nullptr)
			{
				AnimState updated = *state;
				updated.Speed = speed;
				ReplaceState(stateName, updated, false);
			}
		}
		Wui::Tooltip(ctx, speedRect, AGTr("state.speed.tooltip", "Clip playback speed multiplier (x), 0..10, default 1.0."));

		const Wui::WuiRect speedLabel { speedRect.X + speedRect.W + theme.PadSmall, y + 4.0f, 120.0f, kRowH };
		Wui::Label(ctx, { speedLabel.X, speedLabel.Y }, AGTr("state.speed_label", "Speed (x)"), theme.TextMuted, theme.FontSizeSmall);

		y += kRowH + 4.0f;

		state = SelectedState();
		if (state != nullptr)
		{
			if (m_SyncGroupKey != stateName)
			{
				m_SyncGroupKey = stateName;
				m_SyncGroupBuffer = state->SyncGroup;
			}
			const float syncLblW = 86.0f;
			Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("state.sync_group", "Sync Group"), theme.TextMuted, theme.FontSizeSmall);
			const Wui::WuiRect syncRect { area.X + theme.Pad + syncLblW, y, std::max(80.0f, area.W - theme.Pad * 2.0f - syncLblW), kRowH };
			const Wui::WuiId syncId = Wui::HashId("animgraph.state.sync_group");
			if (Wui::TextField(ctx, syncId, syncRect, m_SyncGroupBuffer, theme))
			{
				AnimState updated = *state;
				updated.SyncGroup = TrimAscii(m_SyncGroupBuffer);
				ReplaceState(stateName, updated, false);
			}
			if (ctx.Focus() == syncId)
				ctx.SetTextInputActive(true);
			Wui::Tooltip(ctx, syncRect, AGTr("state.sync_group.tooltip", "Optional locomotion sync group name (e.g. Locomotion). States in the same group preserve normalized phase across transitions."));
			y += kRowH + 6.0f;
		}

		const std::string modelHint = m_ModelKey.empty() ? m_Graph.GetModelHint() : m_ModelKey;
		if (!modelHint.empty())
		{
			const std::string line = AGTr("state.model_line", "Model: ") + ShortenPath(modelHint);
			const float modelY = std::max(y, area.Y + area.H - 20.0f);
			Wui::Label(ctx, { area.X + theme.Pad, modelY },
				Wui::EllipsizeMiddleToWidth(ctx, line, area.W - theme.Pad * 2.0f, theme.FontSizeCaption),
				theme.TextDisabled, theme.FontSizeCaption);
			Wui::Tooltip(ctx, { area.X + theme.Pad, modelY, area.W - theme.Pad * 2.0f, 16.0f },
				AGTr("state.model_tooltip", "Model used to populate clip names. Change it on the entity's SkinnedMeshRendererComponent."));
		}
	}
	void AnimGraphPanel::RenderTransitionsCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		(void)host;
		const AnimState* selected = SelectedState();
		if (selected == nullptr)
			return;
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X + theme.Pad, area.Y + 2.0f, area.W - theme.Pad * 2.0f, kRowH },
			AGFmt("transitions.title", "Transitions from {name}", { { "name", selected->Name } }), theme.Text, theme, theme.FontSizeTitle);

		const std::string stateName = selected->Name;
		const std::vector<AnimTransition> transitions = selected->Transitions;
		auto copyState = [this, &stateName]() -> AnimState
		{
			const AnimState* live = m_Graph.FindState(stateName);
			return live ? *live : AnimState {};
		};

		float y = area.Y + kRowH + theme.PadSmall;
		std::vector<std::string> targets;
		for (const auto& entry : m_Graph.GetStates())
			if (entry.first != stateName)
				targets.push_back(entry.first);
		if (targets.empty())
			targets.push_back(AGTr("transitions.no_other", "(no other state)"));

		const auto& definitions = m_Graph.GetParameterDefinitions();
		std::vector<std::string> parameterLabels { AGTr("transitions.always", "(Always)") };
		std::vector<std::string> parameterNames { std::string() };
		for (const auto& entry : definitions)
		{
			parameterLabels.push_back(entry.first + "  [" + TypeBadgeText(entry.second.Type) + "]");
			parameterNames.push_back(entry.first);
		}

		static const char* kFloatOperators[] = { ">", ">=", "<", "<=", "==", "!=" };
		auto operatorLabels = [&](const AnimGraph::AnimParameterDefinition* definition)
		{
			if (definition != nullptr && definition->Type == AnimGraph::AnimParameterType::Bool)
				return std::vector<std::string> { AGTr("transitions.bool.true", "True"),
					AGTr("transitions.bool.false", "False") };
			std::vector<std::string> labels;
			for (const char* op : kFloatOperators)
				labels.emplace_back(op);
			return labels;
		};

		auto openEditor = [&](size_t index, const AnimTransition& transition)
		{
			m_TransitionEditKey = stateName + "#" + std::to_string(index);
			m_TransitionAdvancedOpen = false;
			m_TransitionError.clear();
			m_TransitionExprBuffer = transition.ConditionExpression;
			m_TransitionParamIndex = 0;
			m_TransitionOpIndex = 0;
			m_TransitionValueBuffer.clear();

			SimpleConditionClause clause;
			if (!ParseSimpleConditionClause(transition.ConditionExpression, clause))
			{
				m_TransitionAdvancedOpen = !TrimAscii(transition.ConditionExpression).empty();
				return;
			}
			const auto found = std::find(parameterNames.begin() + 1, parameterNames.end(), clause.Name);
			if (found == parameterNames.end())
				return;
			m_TransitionParamIndex = static_cast<int>(std::distance(parameterNames.begin(), found));
			const AnimGraph::AnimParameterDefinition* definition = m_Graph.FindParameterDefinition(clause.Name);
			if (definition == nullptr)
				return;
			if (definition->Type == AnimGraph::AnimParameterType::Bool)
			{
				m_TransitionOpIndex = clause.Value != 0.0f ? 0 : 1;
			}
			else
			{
				const auto opIt = std::find_if(std::begin(kFloatOperators), std::end(kFloatOperators),
					[&clause](const char* op) { return clause.Op == op; });
				if (opIt != std::end(kFloatOperators))
					m_TransitionOpIndex = static_cast<int>(std::distance(std::begin(kFloatOperators), opIt));
			}
			m_TransitionValueBuffer = FormatFloat(clause.Value, 2);
		};

		auto applyExpression = [&](size_t index, const std::string& expression, bool recordUndo) -> bool
		{
			AnimState updated = copyState();
			if (index >= updated.Transitions.size())
				return false;
			if (updated.Transitions[index].ConditionExpression == expression)
			{
				m_TransitionExprBuffer = expression;
				return true;
			}
			updated.Transitions[index].ConditionExpression = expression;
			if (!ReplaceState(stateName, updated, recordUndo))
				return false;
			m_TransitionExprBuffer = expression;
			m_TransitionError.clear();
			return true;
		};

		auto structuredExpression = [&](int parameterIndex, int opIndex, float value, std::string& out) -> bool
		{
			out.clear();
			if (parameterIndex <= 0 || static_cast<size_t>(parameterIndex) >= parameterNames.size())
				return true;
			const std::string& name = parameterNames[static_cast<size_t>(parameterIndex)];
			const AnimGraph::AnimParameterDefinition* definition = m_Graph.FindParameterDefinition(name);
			if (definition == nullptr)
				return false;
			if (definition->Type == AnimGraph::AnimParameterType::Bool)
				out = name + (opIndex == 0 ? " == 1" : " == 0");
			else
			{
				const int count = static_cast<int>(std::size(kFloatOperators));
				const int clampedOp = std::clamp(opIndex, 0, count - 1);
				const float clampedValue = std::clamp(value, definition->MinValue, definition->MaxValue);
				out = name + " " + kFloatOperators[clampedOp] + " " + FormatFloat(clampedValue, 2);
			}
			return true;
		};

		if (m_TransitionEditKey.empty())
			m_ConditionFieldRect = {};

		for (size_t i = 0; i < transitions.size(); ++i)
		{
			const AnimTransition transition = transitions[i];
			const std::string key = stateName + "#" + std::to_string(i);
			const bool expanded = m_TransitionEditKey == key;
			SimpleConditionClause multiProbe;
			const bool multiNote = expanded && !TrimAscii(transition.ConditionExpression).empty()
				&& !ParseSimpleConditionClause(transition.ConditionExpression, multiProbe);
			const float rowH = TransitionRowHeight(expanded, expanded && m_TransitionAdvancedOpen,
				expanded && !m_TransitionError.empty(), multiNote);
			const Wui::WuiRect row { area.X + theme.Pad, y, area.W - theme.Pad * 2.0f, rowH };
			const Wui::WuiRect headerRow { row.X, row.Y, row.W, kRowH };
			Wui::HoverRow(ctx, headerRow, ctx.IsHovered(headerRow), static_cast<int>(i) == m_SelectedTransition,
				theme, 3.0f);
			const auto headerInput = PanelTargets::Action(ctx, "animgraph.transition.header." + key,
				headerRow, transition.TargetState, theme, true, PanelTargets::Id(m_LoadedPath + "/" + transition.TargetState));
			const bool doubleClickedHeader = headerInput.Activated && headerInput.DoubleClicked;

			const float deleteW = kRowH;
			const float durationW = 72.0f;
			const float inertW = row.W >= 480.0f ? 84.0f : 62.0f;
			const float editW = row.W >= 620.0f ? 92.0f : 30.0f;
			const float targetW = std::max(56.0f, row.W - deleteW - durationW - inertW - editW - theme.PadSmall * 4.0f);
			const Wui::WuiRect targetRect { row.X, row.Y, targetW, kRowH };
			const Wui::WuiRect durationRect { targetRect.X + targetW + theme.PadSmall, row.Y, durationW, kRowH };
			const Wui::WuiRect inertRect { durationRect.X + durationW + theme.PadSmall, row.Y, inertW, kRowH };
			const Wui::WuiRect deleteRect { inertRect.X + inertW + theme.PadSmall, row.Y, deleteW, kRowH };
			const Wui::WuiRect editRect { deleteRect.X + deleteW + theme.PadSmall, row.Y, editW, kRowH };

			if (!expanded && doubleClickedHeader)
			{
				openEditor(i, transition);
				y += rowH + theme.PadSmall;
				continue;
			}

			int targetIndex = 0;
			const auto found = std::find(targets.begin(), targets.end(), transition.TargetState);
			if (found != targets.end())
				targetIndex = static_cast<int>(std::distance(targets.begin(), found));
			if (Wui::Combo(ctx, Wui::HashId(("animgraph.transition.target." + std::to_string(i)).c_str()),
				targetRect, "", targets, targetIndex, theme,
				transition.TargetState.empty() ? AGTr("transitions.target", "Target") : transition.TargetState))
			{
				AnimState updated = copyState();
				if (i < updated.Transitions.size())
					updated.Transitions[i].TargetState = targets[static_cast<size_t>(targetIndex)];
				if (ReplaceState(stateName, updated))
				{
					m_TransitionEditKey.clear();
					m_TransitionError.clear();
					m_ConditionFieldRect = {};
				}
			}
			Wui::Tooltip(ctx, targetRect, AGTr("transitions.target.tooltip", "Target state reached when the condition expression is true."));

			float duration = transition.Duration;
			const Wui::WuiId durationId = Wui::HashId(("animgraph.transition.duration." + std::to_string(i)).c_str());
			if (Wui::DragFloat(ctx, durationId, durationRect, duration, 0.005f, 0.0f, 2.0f, theme)
				&& std::fabs(duration - transition.Duration) > 0.00001f)
			{
				const bool continuous = ctx.Input().MouseDown[0]
					&& (ctx.IsHovered(durationRect) || ctx.Focus() == durationId);
				BeginContinuousEdit(stateName + ".transition.duration." + std::to_string(i), continuous);
				AnimState updated = copyState();
				if (i < updated.Transitions.size())
					updated.Transitions[i].Duration = duration;
				ReplaceState(stateName, updated, false);
			}
			Wui::Tooltip(ctx, durationRect, AGTr("transitions.duration.tooltip", "Cross-fade / Inertialization duration in seconds (0..2, default 0.20)."));

			bool useInert = transition.UseInertialization;
			if (Wui::Checkbox(ctx, Wui::HashId(("animgraph.transition.inertial." + std::to_string(i)).c_str()),
				inertRect, inertW >= 80.0f ? AGTr("transitions.inertial", "Inertial") : AGTr("transitions.inertial_short", "Inert."), useInert, theme))
			{
				AnimState updated = copyState();
				if (i < updated.Transitions.size())
					updated.Transitions[i].UseInertialization = useInert;
				ReplaceState(stateName, updated);
			}
			Wui::Tooltip(ctx, inertRect, AGTr("transitions.inertial.tooltip", "Use C2 quintic PoseInertializer transition instead of linear cross-fade for zero-pop blend interruption."));

			if (Wui::ActionButton(ctx,
				Wui::HashId(("animgraph.transition.delete." + std::to_string(i)).c_str()), deleteRect, "-", theme,
				true, AGTr("transitions.delete.tooltip", "Remove this transition."), true))
			{
				AnimState updated = copyState();
				if (i < updated.Transitions.size())
					updated.Transitions.erase(updated.Transitions.begin() + static_cast<std::ptrdiff_t>(i));
				ReplaceState(stateName, updated);
				m_TransitionEditKey.clear();
				m_TransitionError.clear();
				m_ConditionFieldRect = {};
				break;
			}

			bool openedThisFrame = false;
			const std::string editLabel = editW >= 80.0f
				? AGTr("transitions.edit", "▶ Edit Conditions") : AGTr("transitions.edit.compact", "▶");
			if (Wui::ActionButton(ctx, Wui::HashId(("animgraph.transition.edit." + std::to_string(i)).c_str()),
				editRect, editLabel, theme, true,
				AGTr("transitions.edit.tooltip", "Open this transition's condition editor."), false))
			{
				openEditor(i, transition);
				openedThisFrame = true;
			}
			Wui::Tooltip(ctx, editRect, AGTr("transitions.edit.tooltip",
				"Open this transition's condition editor."));

			if (headerInput.Activated)
				m_SelectedTransition = static_cast<int>(i);

			const Wui::WuiRect summaryRect { row.X, row.Y + kRowH + 4.0f, row.W, kRowH };
			const std::string summary = transition.ConditionExpression.empty()
				? AGTr("transitions.always", "(Always)") : transition.ConditionExpression;
			const std::string shownSummary = Wui::EllipsizeMiddleToWidth(ctx, summary,
				std::max(20.0f, summaryRect.W - theme.Pad * 2.0f), theme.FontSizeSmall);
			if (Wui::ActionButton(ctx, Wui::HashId(("animgraph.transition.condition.summary." + std::to_string(i)).c_str()),
				summaryRect, shownSummary, theme, true,
				transition.ConditionExpression.empty()
					? AGTr("transitions.always.tooltip", "No expression: this transition always fires.")
					: AGFmt("transitions.condition.summary.tooltip", "Condition: {expression}", { { "expression", summary } }),
				false))
			{
				openEditor(i, transition);
				openedThisFrame = true;
			}
			if (openedThisFrame && !expanded)
			{
				y += rowH + theme.PadSmall;
				continue;
			}

			if (m_TransitionEditKey == key && !m_TransitionAdvancedOpen
				&& m_TransitionExprBuffer != transition.ConditionExpression)
			{
				openEditor(i, transition);
			}

			if (m_TransitionEditKey == key)
			{
				const float editorTop = row.Y + kTransitionBaseH + 4.0f;
				m_ConditionFieldRect = { row.X, editorTop, row.W, std::max(0.0f, rowH - kTransitionBaseH - 4.0f) };
				const float labelW = std::clamp(row.W * 0.25f, 76.0f, 110.0f);
				const float controlX = row.X + labelW;
				const float controlW = std::max(80.0f, row.W - labelW);
				float ey = editorTop;

				const int maxParamIndex = static_cast<int>(parameterLabels.size()) - 1;
				m_TransitionParamIndex = std::clamp(m_TransitionParamIndex, 0, maxParamIndex);
				SimpleConditionClause structuredClause;
				const bool multiCondition = !TrimAscii(transition.ConditionExpression).empty()
					&& !ParseSimpleConditionClause(transition.ConditionExpression, structuredClause);
				if (multiCondition)
				{
					const std::string note = AGTr("transitions.multi_only",
						"This expression has several comparisons. Only one condition is shown below - editing it replaces the whole expression. Use Advanced expression for the full rule.");
					Wui::Label(ctx, { controlX, ey + 2.0f },
						Wui::EllipsizeMiddleToWidth(ctx, note, controlW, theme.FontSizeCaption),
						theme.Warning, theme.FontSizeCaption);
					Wui::Tooltip(ctx, { controlX, ey, controlW, kRowH }, note);
					ey += 18.0f;
				}
				const float paramW = std::max(100.0f, (controlW - theme.PadSmall) * 0.62f);
				const float opW = std::max(60.0f, controlW - paramW - theme.PadSmall);
				const Wui::WuiRect paramRect { controlX, ey, paramW, kRowH };
				const Wui::WuiRect opRect { controlX + paramW + theme.PadSmall, ey, opW, kRowH };
				Wui::Label(ctx, { row.X, ey + 4.0f }, AGTr("transitions.parameter", "Parameter"), theme.TextMuted,
					theme.FontSizeCaption);
				if (Wui::Combo(ctx, Wui::HashId(("animgraph.transition.parameter." + std::to_string(i)).c_str()),
					paramRect, "", parameterLabels, m_TransitionParamIndex, theme,
					multiCondition && m_TransitionParamIndex == 0
						? AGTr("transitions.multi", "(multiple conditions…)") : std::string()))
				{
					const AnimGraph::AnimParameterDefinition* definition = m_TransitionParamIndex > 0
						? m_Graph.FindParameterDefinition(parameterNames[static_cast<size_t>(m_TransitionParamIndex)])
						: nullptr;
					std::string expression;
					if (definition == nullptr)
					{
						m_TransitionOpIndex = 0;
						m_TransitionValueBuffer.clear();
					}
					else if (definition->Type == AnimGraph::AnimParameterType::Bool)
					{
						const float current = ParamValue(definition->Name);
						m_TransitionOpIndex = current != 0.0f ? 0 : 1;
						m_TransitionValueBuffer = current != 0.0f ? "1" : "0";
					}
					else
					{
						m_TransitionOpIndex = 0;
						const float current = std::clamp(ParamValue(definition->Name), definition->MinValue,
							definition->MaxValue);
						m_TransitionValueBuffer = FormatFloat(current, 2);
					}
					float value = 0.0f;
					if (definition != nullptr)
						value = static_cast<float>(std::atof(m_TransitionValueBuffer.c_str()));
					if (structuredExpression(m_TransitionParamIndex, m_TransitionOpIndex, value, expression))
						applyExpression(i, expression, true);
				}
				Wui::Tooltip(ctx, paramRect, AGTr("transitions.parameter.tooltip",
					"Graph parameter used by this condition. (Always) means no expression."));

				const AnimGraph::AnimParameterDefinition* selectedDefinition = m_TransitionParamIndex > 0
					? m_Graph.FindParameterDefinition(parameterNames[static_cast<size_t>(m_TransitionParamIndex)])
					: nullptr;
				const std::vector<std::string> ops = operatorLabels(selectedDefinition);
				m_TransitionOpIndex = std::clamp(m_TransitionOpIndex, 0, static_cast<int>(ops.size()) - 1);
				if (selectedDefinition != nullptr
					&& Wui::Combo(ctx, Wui::HashId(("animgraph.transition.operator." + std::to_string(i)).c_str()),
						opRect, "", ops, m_TransitionOpIndex, theme))
				{
					const float value = static_cast<float>(std::atof(m_TransitionValueBuffer.c_str()));
					std::string expression;
					if (structuredExpression(m_TransitionParamIndex, m_TransitionOpIndex, value, expression))
						applyExpression(i, expression, true);
				}
				else if (selectedDefinition == nullptr)
				{
					Wui::Label(ctx, { opRect.X, opRect.Y + 4.0f },
						multiCondition ? AGTr("transitions.multi", "(multiple conditions…)")
							: AGTr("transitions.no_comparison", "(always)"),
						theme.TextDisabled, theme.FontSizeCaption);
				}
				Wui::Tooltip(ctx, opRect, AGTr("transitions.operator.tooltip",
					"Comparison. Bool parameters use True / False; float parameters use numeric operators."));
				ey += kTransitionEditorRowH + 4.0f;

				if (selectedDefinition != nullptr && selectedDefinition->Type == AnimGraph::AnimParameterType::Float)
				{
					float value = std::clamp(ParamValue(selectedDefinition->Name), selectedDefinition->MinValue,
						selectedDefinition->MaxValue);
					char* parsedEnd = nullptr;
					const float parsed = std::strtof(m_TransitionValueBuffer.c_str(), &parsedEnd);
					if (parsedEnd != m_TransitionValueBuffer.c_str())
						value = std::clamp(parsed, selectedDefinition->MinValue, selectedDefinition->MaxValue);
					const float dragW = std::max(90.0f, controlW * 0.52f);
					const Wui::WuiRect valueDrag { controlX, ey, dragW, kRowH };
					const Wui::WuiRect valueText { controlX + dragW + theme.PadSmall, ey,
						std::max(60.0f, controlW - dragW - theme.PadSmall), kRowH };
					Wui::Label(ctx, { row.X, ey + 4.0f }, AGTr("transitions.value", "Value"), theme.TextMuted,
						theme.FontSizeCaption);
					float dragValue = value;
					const Wui::WuiId dragId =
						Wui::HashId(("animgraph.transition.value." + std::to_string(i)).c_str());
					if (Wui::DragFloat(ctx, dragId, valueDrag, dragValue, 0.01f, selectedDefinition->MinValue,
						selectedDefinition->MaxValue, theme))
					{
						m_TransitionValueBuffer = FormatFloat(dragValue, 2);
						std::string expression;
						if (structuredExpression(m_TransitionParamIndex, m_TransitionOpIndex, dragValue, expression))
						{
							const bool continuous = ctx.Input().MouseDown[0]
								&& (ctx.IsHovered(valueDrag) || ctx.Focus() == dragId);
							BeginContinuousEdit(key + ".condition.value", continuous);
							applyExpression(i, expression, false);
						}
					}
					Wui::Tooltip(ctx, valueDrag, AGFmt("transitions.value.tooltip",
						"Numeric value, range {min}..{max}", { { "min", FormatFloat(selectedDefinition->MinValue, 2) },
							{ "max", FormatFloat(selectedDefinition->MaxValue, 2) } }));

					Wui::TextFieldA11y valueA11y;
					valueA11y.Label = AGTr("transitions.value.a11y", "Condition value");
					valueA11y.Placeholder = FormatFloat(selectedDefinition->DefaultValue, 2);
					if (Wui::TextField(ctx, Wui::HashId(("animgraph.transition.value.text." + std::to_string(i)).c_str()),
						valueText, m_TransitionValueBuffer, theme, nullptr, &valueA11y))
					{
						char* end = nullptr;
						const float typed = std::strtof(m_TransitionValueBuffer.c_str(), &end);
						if (end == m_TransitionValueBuffer.c_str() || *end != '\0')
						{
							m_TransitionError = AGTr("transitions.invalid_value",
								"The condition value must be a number.");
						}
						else
						{
							const float clamped = std::clamp(typed, selectedDefinition->MinValue,
								selectedDefinition->MaxValue);
							m_TransitionValueBuffer = FormatFloat(clamped, 2);
							std::string expression;
							if (structuredExpression(m_TransitionParamIndex, m_TransitionOpIndex, clamped, expression))
								applyExpression(i, expression, true);
						}
					}
					Wui::Tooltip(ctx, valueText, AGTr("transitions.value.text.tooltip",
						"Type a number and press Enter; values are clamped to the parameter range."));
				}
				else
				{
					Wui::Label(ctx, { controlX, ey + 4.0f },
						selectedDefinition == nullptr
							? (multiCondition
								? AGTr("transitions.multi.note", "Multiple comparisons: edit the full rule in Advanced expression.")
								: AGTr("transitions.always.note", "No expression: this transition always fires."))
							: AGTr("transitions.bool.note", "Bool conditions use True / False; no numeric value is required."),
						theme.TextMuted, theme.FontSizeCaption);
				}
				ey += kTransitionEditorRowH + 4.0f;

				const bool wasAdvanced = m_TransitionAdvancedOpen;
				const Wui::WuiRect advancedRect { row.X, ey, row.W, kTransitionEditorRowH };
				Wui::CollapsibleHeader(ctx, Wui::HashId(("animgraph.transition.advanced." + std::to_string(i)).c_str()),
					advancedRect, AGTr("transitions.advanced", "Advanced expression"), m_TransitionAdvancedOpen, theme,
					std::string(), std::string(), AGTr("transitions.advanced.tooltip",
						"Edit the full expression. It is validated before replacing the current condition."),
					theme.FontSizeSmall);
				if (wasAdvanced != m_TransitionAdvancedOpen)
				{
					if (m_TransitionAdvancedOpen)
					{
						const AnimState live = copyState();
						m_TransitionExprBuffer = i < live.Transitions.size()
							? live.Transitions[i].ConditionExpression : transition.ConditionExpression;
						m_TransitionError.clear();
					}
					else
					{
						const std::string expression = TrimAscii(m_TransitionExprBuffer);
						std::string parseError;
						if (!expression.empty() && !AnimGraphCondition::Parse(expression, &parseError))
						{
							m_TransitionAdvancedOpen = true;
							m_TransitionError = parseError.empty()
								? AGTr("transitions.invalid_expression", "Invalid condition expression.")
								: AGTr("transitions.invalid_expression_detail", "Invalid condition: ") + parseError;
						}
						else
						{
							applyExpression(i, expression, true);
						}
					}
				}
				ey += kTransitionEditorRowH;
				if (m_TransitionAdvancedOpen)
				{
					ey += 4.0f;
					Wui::TextFieldA11y exprA11y;
					exprA11y.Label = AGTr("transitions.expression.a11y", "Advanced condition expression");
					exprA11y.Placeholder = "Speed > 0.10 && IsFalling < 0.50";
					const bool submitted = Wui::TextField(ctx,
						Wui::HashId(("animgraph.transition.expression." + std::to_string(i)).c_str()),
						{ row.X, ey, row.W, kTransitionEditorRowH }, m_TransitionExprBuffer, theme, nullptr, &exprA11y);
					Wui::Tooltip(ctx, { row.X, ey, row.W, kTransitionEditorRowH },
						AGTr("transitions.expression.tooltip", "Press Enter to validate and commit. Empty = always true."));
					ey += kTransitionEditorRowH;
					if (submitted)
					{
						CommitPendingCondition();
						ctx.SetFocus(0);
					}
				}
				if (!m_TransitionError.empty())
				{
					Wui::Label(ctx, { row.X, ey + 2.0f },
						Wui::EllipsizeMiddleToWidth(ctx, m_TransitionError, row.W, theme.FontSizeCaption),
						theme.Danger, theme.FontSizeCaption);
				}
			}

			y += rowH + theme.PadSmall;
		}

		const Wui::WuiRect addRect { area.X + theme.Pad, area.Y + area.H - kRowH - theme.PadSmall,
			area.W - theme.Pad * 2.0f, kRowH };
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.transition.add"), addRect, AGTr("transitions.add", "+ Add Transition"),
			theme, !targets.empty() && m_Graph.GetStates().size() > 1,
			AGTr("transitions.add.tooltip", "Add a transition from this state to another state."), false))
		{
			AnimState updated = copyState();
			AnimTransition transition;
			transition.TargetState = targets.front();
			transition.Duration = 0.20f;
			updated.Transitions.push_back(transition);
			ReplaceState(stateName, updated);
		}
	}
	void AnimGraphPanel::RenderLayerCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X + theme.Pad, area.Y + 2.0f, area.W - theme.Pad * 2.0f, kRowH },
			AGTr("layer.title", "Layer"), theme.Text, theme, theme.FontSizeTitle);
		const Wui::WuiRect helpRect { area.X + area.W - theme.Pad - 18.0f, area.Y + 5.0f, 16.0f, 16.0f };
		Wui::PanelBackground(ctx, helpRect, theme.ButtonBg, 8.0f);
		Wui::Label(ctx, { helpRect.X + 5.0f, helpRect.Y + 1.0f }, "?", theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, helpRect,
			AGTr("layer.help.tooltip", "Layers are animations stacked on top of the base state machine; commonly used for upper-body aiming or reloads."));

		auto findLayer = [this]() -> const AnimLayer*
		{
			for (const AnimLayer& candidate : m_Graph.GetLayers())
				if (candidate.Name == m_SelectedLayer)
					return &candidate;
			return nullptr;
		};
		const AnimLayer* layer = findLayer();
		if (layer == nullptr)
			return;

		const float labelW = std::clamp(area.W * 0.28f, 76.0f, 110.0f);
		const float controlX = area.X + theme.Pad + labelW;
		const float controlW = std::max(40.0f, area.W - theme.Pad * 2.0f - labelW);
		float y = area.Y + kRowH + 6.0f;

		Wui::LabelWithTerm(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("layer.clip", "Clip"), "", theme.TextMuted, theme.FontSizeSmall, theme, labelW - 4.0f);
		{
			std::string clip = layer->ClipName;
			if (RenderClipField(ctx, host, { controlX, y, controlW, kRowH }, "layer/" + m_SelectedLayer,
				AGTr("layer.clip", "Clip"), clip, AGTr("layer.clip.tooltip", "Clip sampled by this layer.")))
			{
				PushUndo();
				std::vector<AnimLayer> updated = m_Graph.GetLayers();
				for (AnimLayer& candidate : updated)
					if (candidate.Name == m_SelectedLayer)
						candidate.ClipName = clip;
				m_Graph.SetLayers(std::move(updated));
				MarkDirty();
			}
		}
		y += kRowH + 2.0f;

		layer = findLayer();
		if (layer == nullptr)
			return;
		if (!layer->ClipName.empty())
		{
			const ModelClipInfo selectedClip = FindModelClip(m_Model, layer->ClipName);
			const std::string metaLine = selectedClip.Clip != nullptr
				? AGFmt("layer.clip.selected_meta", "· {frames} / {seconds}s",
					{ { "frames", std::to_string(selectedClip.Frames) }, { "seconds", FormatFloat(selectedClip.Duration, 2) } })
				: AGTr("layer.clip.no_model", "Select a character with a model to show clip frame count and duration.");
			Wui::Label(ctx, { controlX, y }, Wui::EllipsizeMiddleToWidth(ctx, metaLine, controlW, theme.FontSizeCaption),
				theme.TextMuted, theme.FontSizeCaption);
			Wui::Tooltip(ctx, { controlX, y, controlW, 14.0f }, metaLine);
		}
		y += 16.0f;

		const std::string aimExplain = AGTr("layer.aim_explain",
			"Aim = ,.");
		Wui::Label(ctx, { controlX, y }, Wui::EllipsizeMiddleToWidth(ctx, aimExplain, controlW, theme.FontSizeCaption),
			theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, { controlX, y, controlW, 14.0f }, aimExplain);
		y += 20.0f;

		layer = findLayer();
		if (layer == nullptr)
			return;
		Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("layer.weight", "Weight"), theme.TextMuted, theme.FontSizeSmall);
		{
			const auto& definitions = m_Graph.GetParameterDefinitions();
			std::vector<std::string> parameterNames;
			parameterNames.reserve(definitions.size() + 1);
			for (const auto& entry : definitions)
				if (entry.second.Type == AnimGraph::AnimParameterType::Float)
					parameterNames.push_back(entry.first);
			const auto weightDefinition = definitions.find(layer->WeightParameter);
			const bool weightDefined = weightDefinition != definitions.end()
				&& weightDefinition->second.Type == AnimGraph::AnimParameterType::Float;
			int weightIndex = 0;
			const auto found = std::find(parameterNames.begin(), parameterNames.end(), layer->WeightParameter);
			if (found != parameterNames.end())
				weightIndex = static_cast<int>(std::distance(parameterNames.begin(), found));
			const bool hasParameters = !parameterNames.empty();
			if (parameterNames.empty())
				parameterNames.push_back(AGTr("layer.weight.no_parameters", "(no parameters)"));

			const float badgeW = 42.0f;
			const bool compactWeightRow = controlW < 280.0f;
			const float createW = compactWeightRow ? 28.0f : 96.0f;
			const float weightComboW = std::max(60.0f, controlW - badgeW - createW - theme.PadSmall * 2.0f);
			if (Wui::Combo(ctx, Wui::HashId("animgraph.layer.weight.parameter"),
				{ controlX, y, weightComboW, kRowH }, "", parameterNames, weightIndex, theme,
				layer->WeightParameter.empty() ? AGTr("layer.weight.pick", "(pick a parameter)") : layer->WeightParameter))
			{
				if (hasParameters && static_cast<size_t>(weightIndex) < parameterNames.size())
				{
					PushUndo();
					std::vector<AnimLayer> updated = m_Graph.GetLayers();
					for (AnimLayer& candidate : updated)
						if (candidate.Name == m_SelectedLayer)
							candidate.WeightParameter = parameterNames[static_cast<size_t>(weightIndex)];
					m_Graph.SetLayers(std::move(updated));
					MarkDirty();
				}
			}
			Wui::Tooltip(ctx, { controlX, y, weightComboW, kRowH },
				AGTr("layer.weight.tooltip", "= float ,."));

			const Wui::WuiRect badge { controlX + weightComboW + theme.PadSmall, y + 2.0f, badgeW, kRowH - 4.0f };
			Wui::Badge(ctx, badge, "float", WithAlpha(theme.Accent, 0.22f), theme.Accent, theme, theme.FontSizeCaption);
			const Wui::WuiRect create { badge.X + badge.W + theme.PadSmall, y, createW, kRowH };
			if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.weight.create"), create,
				compactWeightRow ? std::string("+") : AGTr("layer.weight.create", "+ New Parameter"), theme, true,
				AGTr("layer.weight.create.tooltip", "0 float ,."), false))
			{
				m_NewParameterRowVisible = !m_NewParameterRowVisible;
				m_NewParameterBuffer.clear();
				ctx.SetFocus(m_NewParameterRowVisible
					? Wui::HashId("animgraph.layer.weight.new_name") : 0);
			}
			y += kRowH + 2.0f;

			if (!weightDefined && !layer->WeightParameter.empty())
			{
				const std::string warning = weightDefinition != definitions.end()
					? AGTr("layer.weight.not_float", "(not a float parameter; weights accept float only)")
					: AGTr("layer.weight.missing", "(undefined parameter; treated as 0 at runtime)");
				Wui::Label(ctx, { controlX, y }, warning, theme.Warning, theme.FontSizeCaption);
				Wui::Tooltip(ctx, { controlX, y, controlW, 14.0f }, AGTr("layer.weight.missing.tooltip",
					"float ; bool 0 ,."));
				y += 16.0f;
			}

			if (m_NewParameterRowVisible)
			{
				const float cancelW = 54.0f;
				const float confirmW = 58.0f;
				const float fieldW = std::max(70.0f, controlW - cancelW - confirmW - theme.PadSmall * 2.0f);
				const Wui::WuiRect field { controlX, y, fieldW, kRowH };
				Wui::TextFieldA11y a11y;
				a11y.Label = AGTr("layer.weight.new_name", "New float parameter name");
				a11y.Placeholder = AGTr("layer.weight.new_placeholder", "Parameter name, e.g. AimWeight");
				const Wui::WuiId fieldId = Wui::HashId("animgraph.layer.weight.new_name");
				const bool submitted = Wui::TextField(ctx, fieldId, field, m_NewParameterBuffer, theme, nullptr, &a11y);
				const Wui::WuiRect confirm { field.X + field.W + theme.PadSmall, y, confirmW, kRowH };
				const Wui::WuiRect cancel { confirm.X + confirm.W + theme.PadSmall, y, cancelW, kRowH };
				const bool createPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.weight.new_confirm"),
					confirm, AGTr("layer.weight.new_confirm", "Create"), theme, true,
					AGTr("layer.weight.new_confirm.tooltip", "float ."), false);
				const bool cancelPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.weight.new_cancel"),
					cancel, AGTr("layer.weight.new_cancel", "Cancel"), theme, true,
					AGTr("layer.weight.new_cancel.tooltip", "Close the new-parameter row."), true);
				if (submitted || createPressed)
				{
					const size_t first = m_NewParameterBuffer.find_first_not_of(" \t");
					const size_t last = m_NewParameterBuffer.find_last_not_of(" \t");
					const std::string name = first == std::string::npos ? std::string()
						: m_NewParameterBuffer.substr(first, last - first + 1);
					if (name.empty())
					{
						SetStatus(AGTr("layer.weight.new_empty", "Parameter name cannot be empty"), true);
					}
					else if (m_Graph.GetParameterDefinitions().find(name) != m_Graph.GetParameterDefinitions().end())
					{
						SetStatus(AGFmt("layer.weight.new_exists", "“{name}”", { { "name", name } }), true);
					}
					else
					{
						PushUndo();
						AnimGraph::AnimParameterDefinition definition;
						definition.Name = name;
						definition.Type = AnimGraph::AnimParameterType::Float;
						definition.DefaultValue = 0.0f;
						definition.MinValue = 0.0f;
						definition.MaxValue = 1.0f;
						m_Graph.SetParameterDefinition(definition);
						std::vector<AnimLayer> updated = m_Graph.GetLayers();
						for (AnimLayer& candidate : updated)
							if (candidate.Name == m_SelectedLayer)
								candidate.WeightParameter = name;
						m_Graph.SetLayers(std::move(updated));
						m_ParamsInitialized = false;
						m_SimGraphReady = false;
						MarkDirty();
						SetStatus(AGFmt("layer.weight.new_created", "float “{name}”",
							{ { "name", name } }), false);
						m_NewParameterRowVisible = false;
						m_NewParameterBuffer.clear();
						ctx.SetFocus(0);
					}
				}
				else if (cancelPressed)
				{
					m_NewParameterRowVisible = false;
					m_NewParameterBuffer.clear();
					ctx.SetFocus(0);
				}
				y += kRowH + 4.0f;
			}
		}

		layer = findLayer();
		if (layer == nullptr)
			return;
		{
			bool isAdditive = layer->IsAdditive;
			const Wui::WuiRect addRect { controlX, y, controlW, kRowH };
			Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("layer.blend_mode", "Blend"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::Checkbox(ctx, Wui::HashId("animgraph.layer.is_additive"), addRect,
				AGTr("layer.is_additive", "Additive Delta (Subtract Base Ref Pose)"), isAdditive, theme))
			{
				PushUndo();
				std::vector<AnimLayer> updated = m_Graph.GetLayers();
				for (AnimLayer& candidate : updated)
					if (candidate.Name == m_SelectedLayer)
						candidate.IsAdditive = isAdditive;
				m_Graph.SetLayers(std::move(updated));
				MarkDirty();
			}
			Wui::Tooltip(ctx, addRect, AGTr("layer.is_additive.tooltip", "When enabled, extracts additive delta relative to frame-0 reference pose and stacks it onto the base state machine."));
			y += kRowH + 4.0f;
		}

		layer = findLayer();
		if (layer == nullptr)
			return;
		Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, AGTr("layer.mask", "Mask"), theme.TextMuted, theme.FontSizeSmall);
		y += kRowH;

		struct MaskBone
		{
			int NodeIndex = -1;
			std::string Name;
			int Parent = -1;
			std::vector<int> Children;
		};
		std::vector<MaskBone> maskBones;
		std::unordered_map<int, int> nodeToMaskBone;
		std::unordered_set<int> skinJointNodes;
		const bool useSkinJoints = m_ModelValid && !m_Model.Skins.empty();
		if (useSkinJoints)
		{
			for (const Asset::WModelSkin& skin : m_Model.Skins)
				for (uint32_t nodeIndex : skin.JointNodes)
					if (nodeIndex < m_Model.Nodes.size())
						skinJointNodes.insert(static_cast<int>(nodeIndex));
		}
		auto addMaskBone = [&](int nodeIndex)
		{
			if (!m_ModelValid || nodeIndex < 0 || static_cast<size_t>(nodeIndex) >= m_Model.Nodes.size()
				|| nodeToMaskBone.find(nodeIndex) != nodeToMaskBone.end())
				return;
			const Asset::WModelNode& node = m_Model.Nodes[static_cast<size_t>(nodeIndex)];
			if (node.Name.empty())
				return;
			if (std::any_of(maskBones.begin(), maskBones.end(),
				[&node](const MaskBone& bone) { return bone.Name == node.Name; }))
				return;
			const int maskIndex = static_cast<int>(maskBones.size());
			nodeToMaskBone.emplace(nodeIndex, maskIndex);
			MaskBone bone;
			bone.NodeIndex = nodeIndex;
			bone.Name = node.Name;
			maskBones.push_back(std::move(bone));
		};
		for (int nodeIndex = 0; nodeIndex < static_cast<int>(m_Model.Nodes.size()); ++nodeIndex)
		{
			if (useSkinJoints)
			{
				if (skinJointNodes.find(nodeIndex) != skinJointNodes.end())
					addMaskBone(nodeIndex);
			}
			else
			{
				const Asset::WModelNode& node = m_Model.Nodes[static_cast<size_t>(nodeIndex)];
				if (node.MeshIndex < 0)
					addMaskBone(nodeIndex);
			}
		}
		for (size_t index = 0; index < maskBones.size(); ++index)
		{
			int parentNode = m_Model.Nodes[static_cast<size_t>(maskBones[index].NodeIndex)].Parent;
			while (parentNode >= 0 && static_cast<size_t>(parentNode) < m_Model.Nodes.size())
			{
				const auto parent = nodeToMaskBone.find(parentNode);
				if (parent != nodeToMaskBone.end())
				{
					maskBones[index].Parent = parent->second;
					maskBones[static_cast<size_t>(parent->second)].Children.push_back(static_cast<int>(index));
					break;
				}
				const int next = m_Model.Nodes[static_cast<size_t>(parentNode)].Parent;
				if (next == parentNode)
					break;
				parentNode = next;
			}
		}
		std::vector<int> maskRoots;
		for (size_t index = 0; index < maskBones.size(); ++index)
			if (maskBones[index].Parent < 0)
				maskRoots.push_back(static_cast<int>(index));

		std::vector<std::string> missingMaskBones;
		for (const BoneMaskEntry& bone : layer->BoneMask)
		{
			const bool inTree = std::any_of(maskBones.begin(), maskBones.end(),
				[&bone](const MaskBone& candidate) { return candidate.Name == bone.BoneName; });
			if (!inTree && std::find(missingMaskBones.begin(), missingMaskBones.end(), bone.BoneName) == missingMaskBones.end())
				missingMaskBones.push_back(bone.BoneName);
		}

		auto setMask = [this](std::vector<BoneMaskEntry> mask)
		{
			PushUndo();
			std::vector<AnimLayer> updated = m_Graph.GetLayers();
			for (AnimLayer& candidate : updated)
				if (candidate.Name == m_SelectedLayer)
					candidate.BoneMask = std::move(mask);
			m_Graph.SetLayers(std::move(updated));
			MarkDirty();
			m_LayerMaskTextKey.clear();
		};

		const float buttonGap = theme.PadSmall;
		const float clearW = std::max(60.0f, controlW * 0.36f);
		const float smallW = std::max(16.0f, (controlW - clearW - buttonGap * 2.0f) * 0.5f);
		const Wui::WuiRect clearButton { controlX, y, clearW, kRowH };
		const Wui::WuiRect expandButton { clearButton.X + clearButton.W + buttonGap, y, smallW, kRowH };
		const Wui::WuiRect collapseButton { expandButton.X + expandButton.W + buttonGap, y,
			std::max(16.0f, controlX + controlW - (expandButton.X + expandButton.W + buttonGap)), kRowH };
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.mask.clear"), clearButton,
			AGTr("layer.mask.clear", "Clear Mask"), theme, true,
			AGTr("layer.mask.clear.tooltip", "Clear the mask; no bones participate in this layer."), true))
		{
			setMask({});
		}
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.mask.expand_all"), expandButton,
			AGTr("layer.mask.expand_all", "Expand All"), theme, !maskBones.empty(),
			AGTr("layer.mask.expand_all.tooltip", "Expand all bone branches."), false))
		{
			m_MaskCollapsed.clear();
		}
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.layer.mask.collapse_all"), collapseButton,
			AGTr("layer.mask.collapse_all", "Collapse All"), theme, !maskBones.empty(),
			AGTr("layer.mask.collapse_all.tooltip", "Collapse all branches with child bones."), false))
		{
			for (const MaskBone& bone : maskBones)
				if (!bone.Children.empty())
					m_MaskCollapsed.insert(bone.Name);
		}
		y += kRowH + 2.0f;

		layer = findLayer();
		if (layer == nullptr)
			return;

		struct FlatMaskRow
		{
			int BoneIndex = -1;
			int Depth = 0;
			bool Missing = false;
			std::vector<bool> Guides;
			std::string Name;
		};
		std::vector<FlatMaskRow> flatRows;
		std::function<void(int, int, const std::vector<bool>&)> appendBranch =
			[&](int boneIndex, int depth, const std::vector<bool>& guides)
		{
			const MaskBone& bone = maskBones[static_cast<size_t>(boneIndex)];
			FlatMaskRow row;
			row.BoneIndex = boneIndex;
			row.Depth = depth;
			row.Guides = guides;
			row.Name = bone.Name;
			flatRows.push_back(std::move(row));
			if (m_MaskCollapsed.find(bone.Name) != m_MaskCollapsed.end())
				return;
			for (size_t childIndex = 0; childIndex < bone.Children.size(); ++childIndex)
			{
				std::vector<bool> childGuides = guides;
				childGuides.push_back(childIndex + 1 < bone.Children.size());
				appendBranch(bone.Children[childIndex], depth + 1, childGuides);
			}
		};
		for (int rootIndex : maskRoots)
			appendBranch(rootIndex, 0, {});
		for (const std::string& missing : missingMaskBones)
		{
			FlatMaskRow row;
			row.Missing = true;
			row.Name = missing;
			flatRows.push_back(std::move(row));
		}

		const Wui::WuiRect maskList { controlX, y, controlW, 260.0f };
		Wui::PanelBackground(ctx, maskList, theme.ContentBg, theme.Radius);
		if (flatRows.empty())
		{
			Wui::EmptyState(ctx, maskList, "", AGTr("layer.mask.empty.title", "No bones available"),
				AGTr("layer.mask.empty.body", "Select a character with a model, or use the advanced text editor."), "", 0, theme);
		}
		else
		{
			constexpr float kMaskRowH = 26.0f;
			const float maskContentH = std::max(maskList.H,
				static_cast<float>(flatRows.size()) * kMaskRowH + theme.PadSmall * 2.0f);
			if (Wui::BeginScrollArea(ctx, maskList, maskContentH, m_LayerMaskScroll, theme,
				Wui::HashId("animgraph.layer.mask.list")))
			{
				float rowY = maskList.Y + theme.PadSmall - m_LayerMaskScroll;
				for (const FlatMaskRow& flat : flatRows)
				{
					const Wui::WuiRect row { maskList.X + 2.0f, rowY, maskList.W - 10.0f, kMaskRowH };
					rowY += kMaskRowH;
					if (!ctx.ClipAllows(row))
						continue;

					Wui::WuiAccessNode rowNode;
					rowNode.Id = Wui::HashId(("animgraph.layer.mask.row." + flat.Name).c_str());
					rowNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					rowNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					rowNode.Kind = "bone-mask-row";
					rowNode.Label = flat.Name;
					rowNode.Rect = row;
					rowNode.Interactive = true;
					Wui::WuiAccessibility::Get().Register(rowNode);

					const AnimLayer* liveLayer = findLayer();
					if (liveLayer == nullptr)
						break;
					const auto found = std::find_if(liveLayer->BoneMask.begin(), liveLayer->BoneMask.end(),
						[&flat](const BoneMaskEntry& entry) { return entry.BoneName == flat.Name; });
					bool participating = found != liveLayer->BoneMask.end();
					if (flat.Missing)
						Wui::PanelBackground(ctx, row, WithAlpha(theme.Warning, 0.10f), 2.0f);
					Wui::HoverRow(ctx, row, ctx.IsHovered(row), m_MaskSelectedBone == flat.Name, theme, 2.0f);

					const float indent = static_cast<float>(flat.Depth) * 14.0f;
					for (size_t guide = 0; guide < flat.Guides.size(); ++guide)
					{
						if (!flat.Guides[guide])
							continue;
						const float x = row.X + 9.0f + static_cast<float>(guide) * 14.0f;
						Wui::LineSegment(ctx, { x, row.Y }, { x, row.Y + row.H },
							WithAlpha(theme.BorderStrong, 0.72f), 1.0f);
					}

					const bool hasChildren = flat.BoneIndex >= 0
						&& !maskBones[static_cast<size_t>(flat.BoneIndex)].Children.empty();
					const bool expanded = m_MaskCollapsed.find(flat.Name) == m_MaskCollapsed.end();
					const auto maskRow = PanelTargets::Action(ctx, "animgraph.layer.mask.row." + flat.Name,
						row, flat.Name, theme, true, PanelTargets::Id(m_LoadedPath + "/" + m_SelectedLayer), "tree-item");
					if (hasChildren)
					{
						const Wui::WuiRect chevron { row.X + 2.0f + indent, row.Y + 4.0f, 18.0f, 18.0f };
						if (Wui::TreeChevron(ctx, Wui::HashId(("animgraph.layer.mask.chevron." + flat.Name).c_str()),
							chevron, expanded, theme, AGTr("layer.mask.chevron.tooltip", "Expand or collapse this bone branch.")))
						{
							if (expanded)
								m_MaskCollapsed.insert(flat.Name);
							else
								m_MaskCollapsed.erase(flat.Name);
						}
					}

					const float dragW = 76.0f;
					const float checkX = row.X + 22.0f + indent;
					const Wui::WuiRect checkRect { checkX, row.Y, std::max(70.0f, row.X + row.W - dragW - 6.0f - checkX),
						row.H };
					if (Wui::Checkbox(ctx, Wui::HashId(("animgraph.layer.mask.check." + flat.Name).c_str()),
						checkRect, flat.Name, participating, theme))
					{
						std::vector<AnimLayer> updated = m_Graph.GetLayers();
						for (AnimLayer& candidate : updated)
						{
							if (candidate.Name != m_SelectedLayer)
								continue;
							candidate.BoneMask.erase(std::remove_if(candidate.BoneMask.begin(), candidate.BoneMask.end(),
								[&flat](const BoneMaskEntry& entry) { return entry.BoneName == flat.Name; }),
								candidate.BoneMask.end());
							if (participating)
								candidate.BoneMask.push_back(BoneMaskEntry { flat.Name, 1.0f });
						}
						PushUndo();
						m_Graph.SetLayers(std::move(updated));
						MarkDirty();
						m_LayerMaskTextKey.clear();
						continue;
					}
					Wui::Tooltip(ctx, checkRect, flat.Missing
						? AGTr("layer.mask.missing_bone.tooltip", "This bone is not present in the current model; it still stays in the mask.")
						: AGTr("layer.mask.check.tooltip", "Checked bones participate in this layer's blend."));

					const Wui::WuiRect weightRect { row.X + row.W - dragW, row.Y + 2.0f, dragW - 2.0f, 20.0f };
					if (participating)
					{
						float weight = found->Weight;
						const float previous = weight;
						const Wui::WuiId weightId =
							Wui::HashId(("animgraph.layer.mask.weight." + flat.Name).c_str());
						if (Wui::DragFloat(ctx, weightId, weightRect, weight, 0.05f, 0.0f, 1.0f, theme)
							&& std::fabs(weight - previous) > 0.0001f)
						{
							weight = std::clamp(std::round(weight / 0.05f) * 0.05f, 0.0f, 1.0f);
							const bool continuous = ctx.Input().MouseDown[0]
								&& (ctx.IsHovered(weightRect) || ctx.Focus() == weightId);
							BeginContinuousEdit("layer.mask." + flat.Name, continuous);
							std::vector<AnimLayer> updated = m_Graph.GetLayers();
							for (AnimLayer& candidate : updated)
								if (candidate.Name == m_SelectedLayer)
									for (BoneMaskEntry& entry : candidate.BoneMask)
										if (entry.BoneName == flat.Name)
											entry.Weight = weight;
							m_Graph.SetLayers(std::move(updated));
							MarkDirty();
							m_LayerMaskTextKey.clear();
						}
						Wui::Tooltip(ctx, weightRect, AGTr("layer.mask.weight.tooltip",
							"Bone weight in this layer (0..1, step 0.05). 0 = skip, 1 = full additive blend."));
					}
					else
					{
						Wui::PanelBackground(ctx, weightRect, theme.TrackBg, 3.0f);
						Wui::Label(ctx, { weightRect.X + 32.0f, weightRect.Y + 2.0f }, "—", theme.TextDisabled,
							theme.FontSizeCaption);
						Wui::Tooltip(ctx, weightRect, AGTr("layer.mask.weight.disabled.tooltip",
							"Check this bone first to edit its blend weight."));
					}

					if (maskRow.Activated)
						m_MaskSelectedBone = flat.Name;
				}
				Wui::EndScrollArea(ctx);
			}
		}
		y += maskList.H + theme.PadSmall;

		layer = findLayer();
		if (layer == nullptr)
			return;
		const Wui::WuiRect advancedHeader { area.X + theme.Pad, y, area.W - theme.Pad * 2.0f, kRowH };
		Wui::CollapsibleHeader(ctx, Wui::HashId("animgraph.layer.mask.advanced"), advancedHeader,
			AGTr("layer.mask.advanced", "Advanced: Text"), m_LayerMaskAdvancedOpen, theme, std::string(), std::string(),
			AGTr("layer.mask.advanced.tooltip", "'Bone 0.0..1.0' ,."),
			theme.FontSizeSmall);
		y += kRowH + 2.0f;
		if (m_LayerMaskAdvancedOpen)
		{
			const std::string serialized = SerializeBoneMask(layer->BoneMask);
			const std::string key = m_SelectedLayer + "|" + serialized;
			if (m_LayerMaskTextKey != key)
			{
				m_LayerMaskTextKey = key;
				m_LayerMaskTextBuffer = serialized;
			}
			Wui::TextFieldA11y maskA11y;
			maskA11y.Label = AGTr("layer.mask.a11y", "Bone mask");
			maskA11y.Placeholder = AGTr("layer.mask.advanced.placeholder", "Spine 0.25, Chest 1.0, Head 1.0");
			const bool submitted = Wui::TextField(ctx, Wui::HashId("animgraph.layer.mask.text"),
				{ controlX, y, controlW, kRowH }, m_LayerMaskTextBuffer, theme, nullptr, &maskA11y);
			if (submitted)
			{
				std::vector<BoneMaskEntry> mask = ParseBoneMaskText(m_LayerMaskTextBuffer);
				setMask(std::move(mask));
				m_LayerMaskTextKey.clear();
			}
			Wui::Tooltip(ctx, { controlX, y, controlW, kRowH },
				AGTr("layer.mask.tooltip", "Bone weights as 'Bone 0.0..1.0' separated by commas. Bones not listed get weight 0."));
			y += kRowH + 4.0f;
		}

		const std::string maskExplain = AGTr("layer.explain.mask",
			"The mask lists the bones that participate in this layer's blend; unlisted bones get weight 0. No humanoid skeleton is assumed.");
		Wui::Label(ctx, { controlX, y }, Wui::EllipsizeMiddleToWidth(ctx, maskExplain, controlW, theme.FontSizeCaption),
			theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, { controlX, y, controlW, 14.0f }, maskExplain);
	}
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderLivePanel(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);

		const AnimGraphComponent* component = nullptr;
		if (m_BoundEntity != entt::null && m_BoundScene != nullptr)
		{
			const auto& registry = static_cast<const Scene&>(*m_BoundScene).GetRegistry();
			component = registry.try_get<AnimGraphComponent>(m_BoundEntity);
		}

		Wui::SectionHeader(ctx, { area.X + theme.Pad, area.Y + 2.0f, area.W - theme.Pad * 2.0f, kRowH },
			AGTr("live.title", "Live Preview"), theme.Text, theme, theme.FontSizeTitle);
		const Wui::WuiRect helpRect { area.X + area.W - theme.Pad - 18.0f, area.Y + 5.0f, 16.0f, 16.0f };
		Wui::PanelBackground(ctx, helpRect, theme.ButtonBg, 8.0f);
		Wui::Label(ctx, { helpRect.X + 5.0f, helpRect.Y + 1.0f }, "?", theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, helpRect,
			AGTr("live.help.tooltip", "State = the AnimGraph state currently playing.\nIdle (no transition) = no CrossFade is active.\nState time = seconds played in the current state.\nRuntime = the graph parameters currently supplied by this panel."));

		const Wui::WuiRect simulateRect { helpRect.X - 86.0f, area.Y + 2.0f, 78.0f, kRowH };
		if (Wui::Checkbox(ctx, Wui::HashId("animgraph.live.simulate"), simulateRect,
			AGTr("live.simulate", "Simulate"), m_Simulate, theme))
		{
			if (m_Simulate)
			{
				ResetSimulation();
				EnsureSimulationGraph();
			}
		}
		Wui::Tooltip(ctx, simulateRect, AGTr("live.simulate.tooltip",
			"Drive an internal graph copy with the current parameter values; the preview no longer auto-cycles."));

		const float innerX = area.X + theme.Pad;
		const float innerW = area.W - theme.Pad * 2.0f;
		float y = area.Y + kRowH + 6.0f;

		if (m_BoundEntity != entt::null)
		{
			const std::string bound = m_BoundName + (component ? "" : AGTr("live.no_component", "  (no AnimGraphComponent)"));
			Wui::Label(ctx, { innerX, y }, Wui::EllipsizeMiddleToWidth(ctx, bound, innerW, theme.FontSizeSmall),
				component ? theme.Text : theme.Warning, theme.FontSizeSmall);
			Wui::Tooltip(ctx, { innerX, y, innerW, 18.0f },
				component
					? AGTr("live.params.tooltip", "Simulation and unsaved edits only change the preview. Disable simulation to drive the matching live graph.")
					: AGTr("live.apply_first", "Apply this graph first: the entity has no AnimGraphComponent yet."));
			y += 20.0f;
		}
		else if (!m_Simulate)
		{
			Wui::Label(ctx, { innerX, y }, AGTr("live.no_entity", "No entity selected"), theme.TextMuted,
				theme.FontSizeSmall);
			y += 18.0f;
		}

		if (m_ShowPreview3D)
		{
			const float previewH = DrawEmbeddedPreview3D(ctx,
				{ innerX, y, innerW, std::max(0.0f, area.Y + area.H - y) }, host, theme);
			if (previewH > 0.0f)
				y += previewH + theme.PadSmall;
		}

		std::string stateLine = m_Simulate
			? AGTr("live.sim.state", "State: simulated preview")
			: (m_BoundEntity == entt::null
				? AGTr("live.state.no_entity", "State: not selected")
				: AGTr("live.state.none", "State: -"));
		std::string progressLabel = AGTr("live.idle", "Idle (no transition)");
		std::string runtimeError;
		std::string runtimeParams;
		float progress = 0.0f;
		float stateTime = 0.0f;
		if ((m_Simulate || m_Dirty) && m_SimGraphReady)
		{
			const std::string current = m_SimGraph.GetCurrentStateName();
			stateLine = AGTr("live.state.prefix", "State: ")
				+ (current.empty() ? AGTr("live.state.none_name", "(none)") : current);
			if (m_SimGraph.IsInTransition())
			{
				const std::string target = m_SimGraph.GetTransitionTargetState();
				if (!target.empty())
				{
					stateLine += "  ->  " + target;
					progress = std::clamp(m_SimGraph.GetTransitionProgress(), 0.0f, 1.0f);
					progressLabel = AGFmt("live.crossfade", "Cross-fade {percent}%",
						{ { "percent", FormatFloat(progress * 100.0f, 0) } });
				}
			}
			stateTime = m_SimGraph.GetStateTime();
		}
		else
		{
#if WE_HAS_ANIMGRAPH_SYSTEM
			if (m_BoundEntity != entt::null)
			{
				AnimGraphRuntimeInfo info;
				if (AnimGraphSystem::GetRuntimeInfo(m_BoundEntity, info))
				{
					stateLine = AGTr("live.state.prefix", "State: ") + (info.CurrentState.empty() ? AGTr("live.state.none_name", "(none)") : info.CurrentState);
					if (info.InTransition && !info.TargetState.empty())
					{
						stateLine += "  ->  " + info.TargetState;
						progress = std::clamp(info.TransitionProgress, 0.0f, 1.0f);
						progressLabel = AGFmt("live.crossfade", "Cross-fade {percent}%",
							{ { "percent", FormatFloat(progress * 100.0f, 0) } });
					}
					stateTime = info.StateTime;
					runtimeError = info.Error;
				}
				else
				{
					stateLine = AGTr("live.state.not_updated", "State: runtime not updated yet");
				}
			}
#else
			stateLine = AGTr("live.state.unavailable", "State: animation runtime unavailable");
			runtimeError = AGTr("live.error.no_system", "AnimGraphSystem is not part of this build yet.");
#endif
		}

		auto buildRuntimeLine = [&]()
		{
			const auto& definitions = m_Graph.GetParameterDefinitions();
			std::string line = AGTr("live.runtime_prefix", "Runtime: ");
			if (definitions.empty())
				return line + AGTr("live.no_parameters", "(no parameters)");
			int shown = 0;
			for (const auto& entry : definitions)
			{
				if (shown == 3)
					break;
				if (shown++ > 0)
					line += "   ";
				line += entry.first + "=" + FormatParameterValue(ParamValue(entry.first), entry.second.Type)
					+ ParameterUnitSuffix(&entry.second);
			}
			return line;
		};
		runtimeParams = buildRuntimeLine();

		std::string errorText = runtimeError;
		if (component != nullptr && !m_LoadedPath.empty() && component->AnimGraphAsset.HasPath())
		{
			const std::string boundPath = StringPool::Get().PathOf(component->AnimGraphAsset.Path);
			if (boundPath != m_LoadedPath)
				errorText += (errorText.empty() ? "" : "\n")
					+ AGFmt("live.bound_differs", "Bound asset differs: {path} (press Apply)",
						{ { "path", boundPath } });
		}
		std::vector<std::string> errorLines;
		if (!errorText.empty())
			errorLines = Wui::WrapTextLines(errorText, theme.FontSizeCaption, innerW, Wui::WuiFontFamily::Ui);
		const size_t drawnErrorLines = std::min<size_t>(errorLines.size(), 3);
		const float errorReserve = drawnErrorLines == 0
			? 0.0f
			: static_cast<float>(drawnErrorLines) * (theme.FontSizeCaption + 1.0f) + 2.0f;
		const float bottomLimit = area.Y + area.H - errorReserve;
		const bool compact = area.H < 380.0f;
		auto drawErrorLines = [&]()
		{
			if (drawnErrorLines == 0)
				return;
			float lineY = bottomLimit + 2.0f;
			for (size_t i = 0; i < drawnErrorLines; ++i)
			{
				Wui::Label(ctx, { innerX, lineY }, errorLines[i], theme.Danger, theme.FontSizeCaption);
				lineY += theme.FontSizeCaption + 1.0f;
			}
		};

		auto drawReadout = [&](const Wui::WuiRect& readout, bool compact)
		{
			Wui::PanelBackground(ctx, readout, theme.ContentBg, theme.Radius);
			float ry = readout.Y + 4.0f;
			Wui::Label(ctx, { readout.X + theme.PadSmall, ry },
				Wui::EllipsizeMiddleToWidth(ctx, stateLine, readout.W - theme.PadSmall * 2.0f, theme.FontSizeSmall),
				theme.Text, theme.FontSizeSmall);
			ry += 16.0f;

			const Wui::WuiRect track { readout.X + theme.PadSmall, ry + 2.0f,
				readout.W - theme.PadSmall * 2.0f, 6.0f };
			Wui::PanelBackground(ctx, track, theme.TrackBg, 3.0f);
			if (progress > 0.0f)
				Wui::PanelBackground(ctx, { track.X, track.Y, track.W * progress, track.H }, theme.Accent, 3.0f);
			ry += 10.0f;

			if (compact)
			{
				Wui::Label(ctx, { readout.X + theme.PadSmall, ry },
					progressLabel + "   " + FormatFloat(stateTime, 2) + " s", theme.TextMuted,
					theme.FontSizeCaption);
			}
			else
			{
				Wui::Label(ctx, { readout.X + theme.PadSmall, ry + 2.0f }, progressLabel, theme.TextMuted,
					theme.FontSizeCaption);
				ry += 16.0f;
				Wui::Label(ctx, { readout.X + theme.PadSmall, ry }, AGFmt("live.state_time", "State time {time} s",
					{ { "time", FormatFloat(stateTime, 2) } }),
					theme.TextMuted, theme.FontSizeCaption);
				if (!runtimeParams.empty())
				{
					ry += 14.0f;
					Wui::Label(ctx, { readout.X + theme.PadSmall, ry }, runtimeParams, theme.TextDisabled,
						theme.FontSizeCaption);
				}
			}
			Wui::Tooltip(ctx, readout,
				AGTr("live.readout.tooltip", "State: current AnimGraph state; an arrow shows the CrossFade target.\nIdle (no transition): no CrossFade is active.\nState time: seconds played in the current state.\nRuntime: graph parameters currently supplied by this panel."));
		};

		auto describeParameterReferences = [&](const std::string& parameterName)
		{
			std::vector<std::string> locations;
			for (const auto& stateEntry : m_Graph.GetStates())
			{
				const AnimState& state = stateEntry.second;
				if (state.ParameterX == parameterName)
					locations.push_back(AGFmt("live.ref.state_x", "State '{state}' (X)",
						{ { "state", state.Name } }));
				if (state.Kind == AnimStateKind::BlendSpace2D && state.ParameterY == parameterName)
					locations.push_back(AGFmt("live.ref.state_y", "State '{state}' (Y)",
						{ { "state", state.Name } }));
				for (const AnimTransition& transition : state.Transitions)
				{
					const std::vector<std::string> conditionNames = CollectConditionIdentifiers(transition.ConditionExpression);
					if (std::find(conditionNames.begin(), conditionNames.end(), parameterName) != conditionNames.end())
						locations.push_back(AGFmt("live.ref.transition", "Transition '{from}' -> '{to}'",
							{ { "from", state.Name }, { "to", transition.TargetState } }));
				}
			}
			for (const AnimLayer& layer : m_Graph.GetLayers())
				if (layer.WeightParameter == parameterName)
					locations.push_back(AGFmt("live.ref.layer", "Layer '{layer}'",
						{ { "layer", layer.Name } }));
			std::string summary;
			for (const std::string& location : locations)
			{
				if (!summary.empty())
					summary += ", ";
				summary += location;
			}
			return summary;
		};

		const auto& liveDefinitions = m_Graph.GetParameterDefinitions();
		std::vector<std::string> undefinedParameters;
		for (const std::string& referenced : CollectReferencedParameters())
			if (liveDefinitions.find(referenced) == liveDefinitions.end())
				undefinedParameters.push_back(referenced);

		const float parameterLabelW = compact ? 58.0f : 72.0f;
		const float parameterBadgeW = 36.0f;
		const float parameterDeleteW = 24.0f;

		if (m_ParameterEditorOpen)
		{
			Wui::Label(ctx, { innerX, y + 3.0f }, AGTr("live.new_parameter", "New Parameter"),
				theme.Text, theme.FontSizeSmall);
			y += kRowH;
			if (bottomLimit - y < 24.0f)
			{
				drawErrorLines();
				return;
			}
			const Wui::WuiRect formArea { innerX, y, innerW, bottomLimit - y };
			const float formLabelW = 64.0f;
			const float formControlX = formArea.X + formLabelW;
			const float formControlW = std::max(60.0f, formArea.W - formLabelW);
			const float formContentH = (kRowH + 4.0f) * 7.0f + (m_ParameterError.empty() ? 0.0f : 16.0f);
			const bool formOpen = Wui::BeginScrollArea(ctx, formArea, formContentH, m_ParamScroll, theme,
				Wui::HashId("animgraph.live.parameter_form"));
			if (formOpen)
			{
				float fy = formArea.Y + 2.0f - m_ParamScroll;
				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.name", "Name"), theme.TextMuted,
					theme.FontSizeCaption);
				Wui::TextFieldA11y nameA11y;
				nameA11y.Label = AGTr("live.param.name.a11y", "New parameter name");
				nameA11y.Placeholder = "Speed";
				Wui::TextField(ctx, Wui::HashId("animgraph.live.param.name"),
					{ formControlX, fy, formControlW, kRowH }, m_ParameterNameBuffer, theme, nullptr, &nameA11y);
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.name.tooltip", "English identifier used by scripts, blend axes and conditions."));
				fy += kRowH + 4.0f;

				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.type", "Type"), theme.TextMuted,
					theme.FontSizeCaption);
				const std::vector<std::string> typeLabels { "float", "bool" };
				m_ParameterTypeIndex = std::clamp(m_ParameterTypeIndex, 0, 1);
				if (Wui::Combo(ctx, Wui::HashId("animgraph.live.param.type"),
					{ formControlX, fy, formControlW, kRowH }, "", typeLabels, m_ParameterTypeIndex, theme))
				{
					if (m_ParameterTypeIndex == 1)
					{
						m_ParameterDefaultBuffer = m_ParameterDefaultBuffer != 0.0f ? 1.0f : 0.0f;
						m_ParameterMinBuffer = 0.0f;
						m_ParameterMaxBuffer = 1.0f;
					}
				}
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.type.tooltip", "float for continuous axes; bool for true/false switches."));
				fy += kRowH + 4.0f;

				const bool boolParameter = m_ParameterTypeIndex == 1;
				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.default", "Default"), theme.TextMuted,
					theme.FontSizeCaption);
				if (boolParameter)
				{
					bool defaultValue = m_ParameterDefaultBuffer != 0.0f;
					if (Wui::Checkbox(ctx, Wui::HashId("animgraph.live.param.default.bool"),
						{ formControlX, fy, formControlW, kRowH }, defaultValue ? "true" : "false", defaultValue, theme))
						m_ParameterDefaultBuffer = defaultValue ? 1.0f : 0.0f;
				}
				else
				{
					const float minValue = std::min(m_ParameterMinBuffer, m_ParameterMaxBuffer);
					const float maxValue = std::max(m_ParameterMinBuffer, m_ParameterMaxBuffer);
					Wui::DragFloat(ctx, Wui::HashId("animgraph.live.param.default"),
						{ formControlX, fy, formControlW, kRowH }, m_ParameterDefaultBuffer,
						std::max(0.0001f, (maxValue - minValue) / 100.0f), minValue, maxValue, theme);
				}
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.default.tooltip", "Initial value used when this graph is bound."));
				fy += kRowH + 4.0f;

				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.min", "Min"), theme.TextMuted,
					theme.FontSizeCaption);
				if (boolParameter)
					Wui::Label(ctx, { formControlX, fy + 4.0f }, "0", theme.TextDisabled, theme.FontSizeSmall);
				else
					Wui::DragFloat(ctx, Wui::HashId("animgraph.live.param.min"),
						{ formControlX, fy, formControlW, kRowH }, m_ParameterMinBuffer, 0.01f, -100000.0f,
						100000.0f, theme);
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.min.tooltip", "Lower bound for float values; bool is fixed to 0."));
				fy += kRowH + 4.0f;

				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.max", "Max"), theme.TextMuted,
					theme.FontSizeCaption);
				if (boolParameter)
					Wui::Label(ctx, { formControlX, fy + 4.0f }, "1", theme.TextDisabled, theme.FontSizeSmall);
				else
					Wui::DragFloat(ctx, Wui::HashId("animgraph.live.param.max"),
						{ formControlX, fy, formControlW, kRowH }, m_ParameterMaxBuffer, 0.01f, -100000.0f,
						100000.0f, theme);
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.max.tooltip", "Upper bound for float values; bool is fixed to 1."));
				fy += kRowH + 4.0f;

				Wui::Label(ctx, { formArea.X, fy + 4.0f }, AGTr("live.param.unit", "Unit"), theme.TextMuted,
					theme.FontSizeCaption);
				Wui::TextFieldA11y unitA11y;
				unitA11y.Label = AGTr("live.param.unit.a11y", "Display unit");
				unitA11y.Placeholder = "m/s, deg, x";
				Wui::TextField(ctx, Wui::HashId("animgraph.live.param.unit"),
					{ formControlX, fy, formControlW, kRowH }, m_ParameterUnitBuffer, theme, nullptr, &unitA11y);
				Wui::Tooltip(ctx, { formControlX, fy, formControlW, kRowH },
					AGTr("live.param.unit.tooltip", "Optional suffix shown after values; identifiers stay English."));
				fy += kRowH + 4.0f;

				if (!m_ParameterError.empty())
				{
					Wui::Label(ctx, { formArea.X, fy }, Wui::EllipsizeMiddleToWidth(ctx, m_ParameterError,
						formArea.W, theme.FontSizeCaption), theme.Danger, theme.FontSizeCaption);
					fy += 16.0f;
				}

				const float actionW = std::max(64.0f, (formControlW - theme.PadSmall) * 0.5f);
				const Wui::WuiRect createRect { formControlX, fy, actionW, kRowH };
				const Wui::WuiRect cancelRect { createRect.X + createRect.W + theme.PadSmall, fy,
					std::max(64.0f, formControlX + formControlW - (createRect.X + createRect.W + theme.PadSmall)), kRowH };
				const bool createPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.live.param.create"),
					createRect, AGTr("live.param.create", "Create"), theme, true,
					AGTr("live.param.create.tooltip", "Create this graph parameter definition."), false);
				const bool cancelPressed = Wui::ActionButton(ctx, Wui::HashId("animgraph.live.param.cancel"),
					cancelRect, AGTr("live.param.cancel", "Cancel"), theme, true,
					AGTr("live.param.cancel.tooltip", "Close without creating a parameter."), true);
				if (createPressed)
				{
					const std::string name = TrimAscii(m_ParameterNameBuffer);
					bool validIdentifier = !name.empty() && IsIdentifierStart(name.front());
					for (char ch : name)
						if (!IsIdentifierChar(ch))
							validIdentifier = false;
					if (!validIdentifier)
						m_ParameterError = AGTr("live.param.error.name", "Name must be a non-empty identifier.");
					else if (liveDefinitions.find(name) != liveDefinitions.end())
						m_ParameterError = AGFmt("live.param.error.exists", "Parameter '{name}' already exists.",
							{ { "name", name } });
					else if (!boolParameter && m_ParameterMinBuffer > m_ParameterMaxBuffer)
						m_ParameterError = AGTr("live.param.error.range", "Min must be less than or equal to Max.");
					else if (boolParameter && (m_ParameterDefaultBuffer < 0.0f || m_ParameterDefaultBuffer > 1.0f
						|| m_ParameterMinBuffer < 0.0f || m_ParameterMinBuffer > 1.0f
						|| m_ParameterMaxBuffer < 0.0f || m_ParameterMaxBuffer > 1.0f))
						m_ParameterError = AGTr("live.param.error.bool_range", "Bool default and range must stay within 0..1.");
					else
					{
						AnimGraph::AnimParameterDefinition definition;
						definition.Name = name;
						definition.Type = boolParameter ? AnimGraph::AnimParameterType::Bool
							: AnimGraph::AnimParameterType::Float;
						definition.DefaultValue = boolParameter
							? (m_ParameterDefaultBuffer != 0.0f ? 1.0f : 0.0f)
							: std::clamp(m_ParameterDefaultBuffer, m_ParameterMinBuffer, m_ParameterMaxBuffer);
						definition.MinValue = boolParameter ? 0.0f : m_ParameterMinBuffer;
						definition.MaxValue = boolParameter ? 1.0f : m_ParameterMaxBuffer;
						definition.Unit = TrimAscii(m_ParameterUnitBuffer);
						PushUndo();
						m_Graph.SetParameterDefinition(definition);
						m_ParamsInitialized = false;
						m_SimGraphReady = false;
						MarkDirty();
						m_ParameterEditorOpen = false;
						m_ParameterError.clear();
						ctx.SetFocus(0);
						SetStatus(AGFmt("live.param.created", "Created parameter '{name}'.",
							{ { "name", name } }), false);
					}
				}
				else if (cancelPressed)
				{
					m_ParameterEditorOpen = false;
					m_ParameterError.clear();
					ctx.SetFocus(0);
				}
			}
			if (formOpen)
				Wui::EndScrollArea(ctx);
			drawErrorLines();
			return;
		}

		Wui::Label(ctx, { innerX, y + 4.0f }, AGFmt("live.parameters", "PARAMETERS ({count})",
			{ { "count", std::to_string(liveDefinitions.size()) } }), theme.TextMuted, theme.FontSizeCaption);
		y += 18.0f;
		const float listReserve = kRowH + theme.PadSmall;
		const float montageReserve = 76.0f;
		const float readoutReserve = compact ? 54.0f : 92.0f;
		const float maxParamSpace = std::max(40.0f, bottomLimit - y - listReserve - readoutReserve - montageReserve);
		float parameterViewportH = std::min(maxParamSpace, std::max(40.0f, area.H * 0.22f));
		parameterViewportH = std::min(parameterViewportH, std::max(24.0f, bottomLimit - y - listReserve - montageReserve));
		const Wui::WuiRect parameterViewport { innerX, y, innerW, std::max(24.0f, parameterViewportH) };
		float listContentH = static_cast<float>(liveDefinitions.size()) * (kRowH + 4.0f);
		if (!undefinedParameters.empty())
			listContentH += 20.0f + static_cast<float>(undefinedParameters.size()) * (kRowH + 4.0f);
		listContentH = std::max(parameterViewport.H, listContentH + 4.0f);
		if (!Wui::BeginScrollArea(ctx, parameterViewport, listContentH, m_ParamScroll, theme,
			Wui::HashId("animgraph.live.parameters.scroll")))
			return;

		float py = parameterViewport.Y + 2.0f - m_ParamScroll;
		if (liveDefinitions.empty() && undefinedParameters.empty())
		{
			Wui::EmptyState(ctx, parameterViewport, "", AGTr("live.parameters.empty.title", "No parameters"),
				AGTr("live.parameters.empty.body", "Use + Parameter to add a float or bool graph parameter."), "", 0, theme);
		}
		for (const auto& entry : liveDefinitions)
		{
			const AnimGraph::AnimParameterDefinition& definition = entry.second;
			const Wui::WuiRect row { parameterViewport.X + 2.0f, py, parameterViewport.W - 10.0f, kRowH };
			py += kRowH + 4.0f;
			if (!ctx.ClipAllows(row))
				continue;
			Wui::HoverRow(ctx, row, ctx.IsHovered(row), false, theme, 2.0f);
			const float controlX = row.X + parameterLabelW + theme.PadSmall + parameterBadgeW + theme.PadSmall;
			const float controlW = std::max(50.0f, row.X + row.W - parameterDeleteW - theme.PadSmall - controlX);
			Wui::Label(ctx, { row.X, row.Y + 4.0f }, Wui::EllipsizeMiddleToWidth(ctx, definition.Name,
				parameterLabelW, theme.FontSizeCaption), theme.Text, theme.FontSizeCaption);
			Wui::Badge(ctx, { row.X + parameterLabelW + theme.PadSmall, row.Y + 2.0f, parameterBadgeW, kRowH - 4.0f },
				TypeBadgeText(definition.Type), WithAlpha(theme.Accent, 0.22f), theme.Accent, theme,
				theme.FontSizeCaption);

			const std::string unitTooltip = AGFmt("live.param.value.tooltip",
				"{name}: {type}, range {min}..{max}{unit}. Changes drive the simulation copy and the bound entity.",
				{ { "name", definition.Name }, { "type", TypeBadgeText(definition.Type) },
					{ "min", FormatFloat(definition.MinValue, 2) }, { "max", FormatFloat(definition.MaxValue, 2) },
					{ "unit", definition.Unit.empty() ? std::string() : " " + definition.Unit } });
			if (definition.Type == AnimGraph::AnimParameterType::Bool)
			{
				bool value = ParamValue(definition.Name) != 0.0f;
				if (Wui::Checkbox(ctx, Wui::HashId(("animgraph.param.bool." + definition.Name).c_str()),
					{ controlX, row.Y, controlW, kRowH }, value ? "true" : "false", value, theme))
					SetParamValue(definition.Name, value ? 1.0f : 0.0f);
			}
			else
			{
				float value = ParamValue(definition.Name);
				Wui::WuiNumberStyle style;
				style.Unit = definition.Unit.c_str();
				style.Decimals = 2;
				style.ValueWidth = definition.Unit.empty() ? 54.0f : 78.0f;
				if (Wui::DragBarFloat(ctx, Wui::HashId(("animgraph.param.float." + definition.Name).c_str()),
					{ controlX, row.Y, controlW, kRowH }, value, definition.MinValue, definition.MaxValue, theme, style))
					SetParamValue(definition.Name, value);
			}
			Wui::Tooltip(ctx, { controlX, row.Y, controlW, kRowH }, unitTooltip);

			const Wui::WuiRect deleteRect { row.X + row.W - parameterDeleteW, row.Y, parameterDeleteW, kRowH };
			if (Wui::ActionButton(ctx, Wui::HashId(("animgraph.param.delete." + definition.Name).c_str()),
				deleteRect, "×", theme, true, AGTr("live.param.delete.tooltip",
					"Delete this definition. Existing references will be shown and will read as 0."), true))
			{
				const std::string deletedName = definition.Name;
				const std::string references = describeParameterReferences(deletedName);
				PushUndo();
				if (m_Graph.RemoveParameterDefinition(deletedName))
				{
					m_ParamsInitialized = false;
					m_SimGraphReady = false;
					MarkDirty();
					SetStatus(references.empty()
						? AGFmt("live.param.deleted", "Deleted parameter '{name}'. No references found.",
							{ { "name", deletedName } })
						: AGFmt("live.param.deleted_refs",
							"Deleted parameter '{name}'. References now read as 0: {refs}",
							{ { "name", deletedName }, { "refs", references } }), false);
				}
				break;
			}
			Wui::Tooltip(ctx, deleteRect, AGTr("live.param.delete.tooltip",
				"Delete this definition. Existing references will be shown and will read as 0."));
		}

		if (!undefinedParameters.empty())
		{
			Wui::Label(ctx, { parameterViewport.X + 4.0f, py + 3.0f },
				AGFmt("live.param.undefined_header", "Referenced but undefined ({count})",
					{ { "count", std::to_string(undefinedParameters.size()) } }), theme.Warning, theme.FontSizeCaption);
			py += 20.0f;
			for (const std::string& name : undefinedParameters)
			{
				const Wui::WuiRect row { parameterViewport.X + 2.0f, py, parameterViewport.W - 10.0f, kRowH };
				py += kRowH + 4.0f;
				if (!ctx.ClipAllows(row))
					continue;
				Wui::PanelBackground(ctx, row, WithAlpha(theme.Warning, 0.10f), 2.0f);
				Wui::Label(ctx, { row.X, row.Y + 4.0f }, Wui::EllipsizeMiddleToWidth(ctx, name,
					row.W - 78.0f, theme.FontSizeCaption), theme.Warning, theme.FontSizeCaption);
				const Wui::WuiRect createRect { row.X + row.W - 70.0f, row.Y, 70.0f, kRowH };
				if (Wui::ActionButton(ctx, Wui::HashId(("animgraph.param.create_missing." + name).c_str()),
					createRect, AGTr("live.param.undefined_create", "Create"), theme, true,
					AGTr("live.param.undefined_create.tooltip", "Create a float parameter 0..1 for this reference."), false))
				{
					AnimGraph::AnimParameterDefinition definition;
					definition.Name = name;
					definition.Type = AnimGraph::AnimParameterType::Float;
					definition.DefaultValue = 0.0f;
					definition.MinValue = 0.0f;
					definition.MaxValue = 1.0f;
					PushUndo();
					m_Graph.SetParameterDefinition(definition);
					m_ParamsInitialized = false;
					m_SimGraphReady = false;
					MarkDirty();
					SetStatus(AGFmt("live.param.created", "Created parameter '{name}'.",
						{ { "name", name } }), false);
					break;
				}
				Wui::Tooltip(ctx, createRect, AGTr("live.param.undefined_create.tooltip",
					"Create a float parameter 0..1 for this reference."));
			}
		}
		Wui::EndScrollArea(ctx);
		y = parameterViewport.Y + parameterViewport.H + theme.PadSmall;

		const Wui::WuiRect addParameterRect { innerX, y, innerW, kRowH };
		if (y + kRowH <= bottomLimit && Wui::ActionButton(ctx, Wui::HashId("animgraph.live.param.add"),
			addParameterRect, AGTr("live.param.add", "+ Parameter"), theme, true,
			AGTr("live.param.add.tooltip", "Create a graph parameter definition (float or bool)."), false))
		{
			m_ParameterEditorOpen = true;
			m_ParamScroll = 0.0f;
			m_ParameterNameBuffer.clear();
			m_ParameterTypeIndex = 0;
			m_ParameterDefaultBuffer = 0.0f;
			m_ParameterMinBuffer = 0.0f;
			m_ParameterMaxBuffer = 1.0f;
			m_ParameterUnitBuffer.clear();
			m_ParameterError.clear();
			ctx.SetFocus(Wui::HashId("animgraph.live.param.name"));
		}
		y += kRowH + theme.PadSmall;

		auto drawToggles = [&](float tx, float ty, float totalW, bool horizontal)
		{
			if (component == nullptr || m_BoundScene == nullptr || host.IsReadOnlyMode())
				return;
			Entity boundEntity(m_BoundScene, m_BoundEntity);
			AnimGraphComponent* writable = static_cast<AnimGraphComponent*>(
				boundEntity.GetComponent(entt::type_id<AnimGraphComponent>().hash()));
			if (writable == nullptr)
				return;
			bool rootMotion = component->EnableRootMotion != 0;
			FootIkComponent* footComp = static_cast<FootIkComponent*>(
				boundEntity.GetComponent(entt::type_id<FootIkComponent>().hash()));
			bool footIk = (footComp != nullptr && footComp->Enabled != 0);
			bool planar = (component->RootMotion == RootMotionMode::Planar);
			const std::string labels[3] = { AGTr("toggle.root_motion", "Root Motion"), AGTr("toggle.foot_ik", "Foot IK"),
				AGTr("toggle.planar_root", "Planar Root (XZ)") };
			bool* values[3] = { &rootMotion, &footIk, &planar };
			const float itemW = horizontal ? (totalW - theme.PadSmall * 2.0f) / 3.0f : totalW;
			for (int i = 0; i < 3; ++i)
			{
				const Wui::WuiRect r { tx + (horizontal ? (itemW + theme.PadSmall) * static_cast<float>(i) : 0.0f),
					ty + (horizontal ? 0.0f : (kRowH + 2.0f) * static_cast<float>(i)), itemW, kRowH };
				if (Wui::Checkbox(ctx, Wui::HashId((std::string("animgraph.toggle.") + labels[i]).c_str()),
					r, labels[i], *values[i], theme))
				{
					if (i == 0) writable->EnableRootMotion = rootMotion ? 1 : 0;
					if (i == 1 && footComp) footComp->Enabled = footIk ? 1 : 0;
					if (i == 2) writable->RootMotion = planar ? RootMotionMode::Planar : RootMotionMode::Full;
					if (i != 1 || footComp) host.MarkDocumentDirty();
				}
				Wui::Tooltip(ctx, r, i == 0
					? AGTr("toggle.root_motion.tooltip", "Write root motion into the entity transform (AnimGraphComponent.EnableRootMotion).")
					: (i == 1 ? AGTr("toggle.foot_ik.tooltip", "Align both feet to the terrain surface (FootIkComponent.Enabled).")
						: AGTr("toggle.planar_root.tooltip", "Extract horizontal root motion on the XZ plane only (RootMotionMode::Planar).")));
			}
		};

		if (y + kRowH + 18.0f <= bottomLimit)
		{
			const auto* binding = !m_Simulate && !m_Dirty && m_BoundScene && m_BoundScene->IsActive()
				&& m_BoundEntity != entt::null
				? static_cast<const Scene&>(*m_BoundScene).GetRegistry().try_get<AnimGraphComponent>(m_BoundEntity) : nullptr;
			const bool useBinding = binding && StringPool::Get().PathOf(binding->AnimGraphAsset.Path) == m_LoadedPath;
			const bool montageOn = m_SimGraph.IsMontagePlaying() || (useBinding && AnimGraphSystem::IsMontagePlaying(m_BoundEntity));
			const std::string montageHdr = montageOn
				? AGFmt("montage.playing", "Montage · Playing ({clip})", { { "clip", m_SimGraph.GetMontageClipName() } })
				: AGTr("montage.section", "Montage Preview");
			Wui::Label(ctx, { innerX, y + 1.0f },
				Wui::EllipsizeMiddleToWidth(ctx, montageHdr, innerW, theme.FontSizeSmall),
				montageOn ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
			y += 18.0f;

			const std::string addLbl = AGTr("montage.additive", "Additive");
			const std::string playLbl = AGTr("montage.play", "Play");
			const std::string stopLbl = AGTr("montage.stop", "Stop");
			const float addChkW = std::clamp(ctx.MeasureTextWidth(addLbl, theme.FontSizeBody) + 32.0f, 64.0f, 108.0f);
			const float playMinW = std::max(56.0f, ctx.MeasureTextWidth(playLbl, theme.FontSizeBody) + 22.0f);
			const float stopMinW = std::max(56.0f, ctx.MeasureTextWidth(stopLbl, theme.FontSizeBody) + 22.0f);

			const bool twoRows = (y + kRowH * 2.0f + 8.0f <= bottomLimit);
			const bool threeRows = (y + kRowH * 3.0f + 12.0f <= bottomLimit);
			Wui::WuiRect clipRect, addRect, playRect, stopRect;
			if (twoRows)
			{
				clipRect = { innerX, y, innerW, kRowH };
				y += kRowH + 4.0f;
				if (threeRows)
				{
					const std::string inLbl = AGTr("montage.blend_in", "In");
					const std::string outLbl = AGTr("montage.blend_out", "Out");
					const float inLblW = ctx.MeasureTextWidth(inLbl, theme.FontSizeCaption) + 4.0f;
					const float outLblW = ctx.MeasureTextWidth(outLbl, theme.FontSizeCaption) + 4.0f;
					const float dragW = std::max(44.0f, (innerW - addChkW - inLblW - outLblW - theme.PadSmall * 4.0f) * 0.5f);
					float mx = innerX;
					addRect = { mx, y, addChkW, kRowH };
					mx += addChkW + theme.PadSmall;
					Wui::Label(ctx, { mx, y + 4.0f }, inLbl, theme.TextMuted, theme.FontSizeCaption);
					mx += inLblW;
					const Wui::WuiRect inRect { mx, y, dragW, kRowH };
					Wui::DragFloat(ctx, Wui::HashId("animgraph.montage.blend_in"), inRect, m_MontageBlendIn, 0.01f, 0.0f, 2.0f, theme);
					Wui::Tooltip(ctx, inRect, AGTr("montage.blend_in.tooltip", "Montage blend-in duration in seconds (default 0.12 s)."));
					mx += dragW + theme.PadSmall;
					Wui::Label(ctx, { mx, y + 4.0f }, outLbl, theme.TextMuted, theme.FontSizeCaption);
					mx += outLblW;
					const Wui::WuiRect outRect { mx, y, dragW, kRowH };
					Wui::DragFloat(ctx, Wui::HashId("animgraph.montage.blend_out"), outRect, m_MontageBlendOut, 0.01f, 0.0f, 2.0f, theme);
					Wui::Tooltip(ctx, outRect, AGTr("montage.blend_out.tooltip", "Montage blend-out duration in seconds (default 0.18 s)."));
					y += kRowH + 4.0f;

					const float halfW = std::max(48.0f, (innerW - theme.PadSmall) * 0.5f);
					playRect = { innerX, y, halfW, kRowH };
					stopRect = { innerX + halfW + theme.PadSmall, y, halfW, kRowH };
					y += kRowH + 4.0f;
				}
				else
				{
					addRect = { innerX, y, addChkW, kRowH };
					const float remW = std::max(96.0f, innerW - addChkW - theme.PadSmall * 2.0f);
					const float halfW = std::max(44.0f, (remW - theme.PadSmall) * 0.5f);
					playRect = { innerX + addChkW + theme.PadSmall, y, halfW, kRowH };
					stopRect = { playRect.X + halfW + theme.PadSmall, y, halfW, kRowH };
					y += kRowH + 4.0f;
				}
			}
			else
			{
				const float clipW = std::max(60.0f, innerW - addChkW - playMinW - stopMinW - theme.PadSmall * 3.0f);
				clipRect = { innerX, y, clipW, kRowH };
				addRect = { clipRect.X + clipW + theme.PadSmall, y, addChkW, kRowH };
				playRect = { addRect.X + addChkW + theme.PadSmall, y, playMinW, kRowH };
				stopRect = { playRect.X + playMinW + theme.PadSmall, y, stopMinW, kRowH };
				y += kRowH + 4.0f;
			}

			RenderClipField(ctx, host, clipRect, "montage", AGTr("montage.clip", "Montage Clip"), m_MontageClipBuffer,
				AGTr("montage.clip.tooltip", "One-shot animation clip to overlay on top of the active state machine."));

			Wui::Checkbox(ctx, Wui::HashId("animgraph.montage.additive"), addRect, addLbl, m_MontageAdditive, theme);
			Wui::Tooltip(ctx, addRect, AGTr("montage.additive.tooltip", "Play montage as an additive delta relative to its frame-0 reference pose (default: on)."));

			if (Wui::ButtonEx(ctx, Wui::HashId("animgraph.montage.play"), playRect,
				threeRows ? AGTr("montage.play_full", "Play Montage") : playLbl, theme, !m_MontageClipBuffer.empty(), !montageOn,
				AGTr("montage.play.tooltip", "Trigger a one-shot AnimMontage overlay (BlendIn -> Hold -> BlendOut) on preview and bound entity.")))
			{
				EnsureSimulationGraph();
				AnimMontageRequest req;
				req.ClipName = m_MontageClipBuffer;
				req.BlendIn = m_MontageBlendIn;
				req.BlendOut = m_MontageBlendOut;
				req.Weight = 1.0f;
				req.IsAdditive = m_MontageAdditive;
				m_SimGraph.PlayMontage(req);
				if (useBinding)
					AnimGraphSystem::PlayMontage(*m_BoundScene, m_BoundEntity, req);
				SetStatus(AGFmt("status.montage_triggered", "Triggered montage: {clip}", { { "clip", ShortenPath(req.ClipName) } }), false);
			}

			if (Wui::ButtonEx(ctx, Wui::HashId("animgraph.montage.stop"), stopRect,
				threeRows ? AGTr("montage.stop_full", "Stop Montage") : stopLbl, theme, montageOn, false,
				montageOn ? AGTr("montage.stop.tooltip", "Fade out the active AnimMontage over BlendOut duration.")
					: AGTr("montage.stop.disabled", "No montage is currently playing.")))
			{
				m_SimGraph.StopMontage(m_MontageBlendOut);
				if (useBinding)
					AnimGraphSystem::StopMontage(*m_BoundScene, m_BoundEntity, m_MontageBlendOut);
			}
		}

		runtimeParams = buildRuntimeLine();
		const bool hasBoundToggles = (component != nullptr && m_BoundScene != nullptr);
		if (compact)
		{
			if (y + 50.0f <= bottomLimit)
			{
				const Wui::WuiRect readout { innerX, y, innerW, 50.0f };
				drawReadout(readout, true);
				y += readout.H + 4.0f;
			}
			else if (y + 16.0f <= bottomLimit)
			{
				const Wui::WuiRect compactState { innerX, y, innerW, 16.0f };
				Wui::Label(ctx, { innerX, y },
					Wui::EllipsizeMiddleToWidth(ctx, stateLine + "   " + FormatFloat(stateTime, 2) + " s",
						innerW, theme.FontSizeCaption),
					theme.TextMuted, theme.FontSizeCaption);
				Wui::Tooltip(ctx, compactState,
					AGTr("live.readout.tooltip", "State: current AnimGraph state; an arrow shows the CrossFade target.\nIdle (no transition): no CrossFade is active.\nState time: seconds played in the current state.\nRuntime: graph parameters currently supplied by this panel."));
				y += 16.0f;
			}

			if (hasBoundToggles && y + kRowH <= bottomLimit)
			{
				drawToggles(innerX, y, innerW, true);
				y += kRowH;
			}
		}
		else
		{
			if (y + 76.0f <= bottomLimit)
			{
				const Wui::WuiRect readout { innerX, y, innerW, 76.0f };
				drawReadout(readout, false);
				y += readout.H + kGap;
			}
			else if (y + 50.0f <= bottomLimit)
			{
				const Wui::WuiRect readout { innerX, y, innerW, 50.0f };
				drawReadout(readout, true);
				y += readout.H + 4.0f;
			}
			if (hasBoundToggles)
			{
				if (y + (kRowH + 2.0f) * 3.0f <= bottomLimit)
				{
					drawToggles(innerX, y, innerW, false);
					y += (kRowH + 2.0f) * 3.0f;
				}
				else if (y + kRowH <= bottomLimit)
				{
					drawToggles(innerX, y, innerW, true);
					y += kRowH + 2.0f;
				}
			}
		}
		drawErrorLines();
	}
	void AnimGraphPanel::RenderStatusBar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, const Wui::WuiTheme& theme)
	{
		Wui::BarSurface(ctx, bar, theme.PanelHeader, theme.Border);

		const AnimState* state = SelectedState();
		size_t samples = 0;
		if (state)
			samples = state->Kind == AnimStateKind::BlendSpace1D ? state->Blend1D.GetSampleCount()
				: (state->Kind == AnimStateKind::BlendSpace2D ? state->Blend2D.GetSampleCount() : 0u);
		const size_t triangles = state && state->Kind == AnimStateKind::BlendSpace2D ? m_Triangles.size() : 0u;

		const std::string left = AGFmt("statusbar.summary",
			"Samples {samples}   Triangles {triangles}   Parameters {params}   Layers {layers}",
			{ { "samples", std::to_string(samples) }, { "triangles", std::to_string(triangles) },
			  { "params", std::to_string(m_Graph.GetParameterDefaults().size()) },
			  { "layers", std::to_string(m_Graph.GetLayers().size()) } });
		Wui::Label(ctx, { bar.X + theme.Pad, bar.Y + 4.0f }, left, theme.TextMuted, theme.FontSizeCaption);

		if (!m_Status.empty())
		{
			const Wui::WuiColor color = m_StatusError ? theme.Danger : theme.Success;
			const float statusW = ctx.MeasureTextWidth(m_Status, theme.FontSizeCaption);
			const float statusX = bar.X + bar.W * 0.5f - statusW * 0.5f;
			Wui::Label(ctx, { std::max(bar.X + 320.0f, statusX), bar.Y + 4.0f },
				Wui::EllipsizeMiddleToWidth(ctx, m_Status, bar.W * 0.4f, theme.FontSizeCaption), color,
				theme.FontSizeCaption);
		}

		if (!m_LoadedPath.empty())
		{
			const float pathW = bar.W * 0.28f;
			const std::string path = Wui::EllipsizeMiddleToWidth(ctx, m_LoadedPath, pathW, theme.FontSizeCaption);
			const float x = bar.X + bar.W - theme.Pad - ctx.MeasureTextWidth(path, theme.FontSizeCaption);
			Wui::Label(ctx, { x, bar.Y + 4.0f }, path, theme.TextDisabled, theme.FontSizeCaption);
			Wui::Tooltip(ctx, { x, bar.Y, pathW, bar.H }, m_LoadedPath);
		}
	}
}

namespace World
{
	void AnimGraphPanel::BindDocumentView(EditorViewState& view)
	{
		view.Init(m_ViewId, view.Id);
		view.Copy(m_OpenRowVisible, m_OpenPathBuffer, m_SelectedState, m_SelectedSample, m_SelectedLayer,
			m_SelectedTransition, m_StateScroll, m_LayerScroll, m_CenterScroll, m_LayerCardScroll,
			m_CenterTab, m_ParamScroll, m_Simulate, m_StateGraphPositions, m_StateGraphPan,
			m_StateGraphZoom, m_LayerMaskAdvancedOpen, m_LayerMaskScroll, m_MaskCollapsed,
			m_MaskSelectedBone, m_BlendShowGrid, m_BlendCrosshairGuides, m_ShowPreview3D, m_PreviewPlaying,
			m_PreviewSpeed, m_OrbitYaw, m_OrbitPitch, m_CameraDistance, m_MinDistance, m_MaxDistance, m_Focus);
		view.Init(m_HoverSample, -1);
		view.Init(m_DragSample, -1);
		view.Init(m_DragPending, -1);
		view.Init(m_TrianglesDirty, true);
		view.Fresh(m_CanvasRect, m_DragStartPos, m_DragGrabOffset, m_DragChanged, m_DeleteArmState,
			m_DeleteArmAge, m_EditTransactionKey, m_NameBuffer, m_NameBufferKey, m_ConditionBuffer,
			m_ConditionKey, m_NameFieldWasFocused, m_ConditionFocusKey, m_NameFieldRect,
			m_ConditionFieldRect, m_NewStateMenuOpen, m_NewStateMenuPos, m_Triangles, m_ParamValues,
			m_ParamsInitialized, m_ParameterEditorOpen, m_ParameterNameBuffer, m_ParameterError,
			m_SimGraphReady, m_SimGraph, m_SyncGroupBuffer, m_SyncGroupKey, m_TransitionEditKey,
			m_TransitionExprBuffer, m_TransitionValueBuffer, m_TransitionParamIndex, m_TransitionOpIndex,
			m_TransitionAdvancedOpen, m_TransitionError, m_StateGraphDragPending, m_StateGraphDragNode,
			m_StateGraphDragStart, m_StateGraphDragOffset, m_CanvasWheel, m_StateGraphPanning, m_StateGraphPanStart,
			m_StateGraphPanOrigin, m_StateGraphFitRequested, m_RevealTransitionRow, m_NewParameterRowVisible,
			m_NewParameterBuffer, m_LayerMaskTextKey, m_LayerMaskTextBuffer, m_ClipEditBuffer,
			m_ClipEditBufferKey, m_Narrow, m_Orbiting, m_LastMouse);
		view.Copy(m_DragMinX, m_DragMaxX, m_DragMinY, m_DragMaxY, m_ParameterTypeIndex, m_ParameterDefaultBuffer,
			m_ParameterMinBuffer, m_ParameterMaxBuffer, m_ParameterUnitBuffer, m_MontageClipBuffer,
			m_MontageBlendIn, m_MontageBlendOut, m_MontageAdditive);
		view.Fresh(m_PreviewTargetW, m_PreviewTargetH, m_GpuDevice, m_PreviewTextureId,
			m_PreviewTextureHandle, m_UiTextureGeneration, m_PreviewPass, m_PreviewFramebuffer,
			m_PreviewColor, m_PreviewEntityId, m_PreviewGBuffer, m_PreviewAlbedo, m_PreviewDepth,
			m_PreviewColorMsaa, m_PreviewEntityMsaa, m_PreviewGBufferMsaa, m_PreviewAlbedoMsaa,
			m_PreviewDepthMsaa, m_PreviewCommands, m_PreviewCameraBuffer, m_PreviewLightBuffer,
			m_PreviewCameraSet, m_ViewRevision);
		view.ReleasePreview = [this](bool) {
			auto& registry = Wui::WuiTextureRegistry::Get();
			if (m_PreviewTextureId && registry.Generation() == m_UiTextureGeneration)
				registry.Update(m_PreviewTextureId, nullptr);
			m_PreviewTextureId = 0;
			ReleasePreviewGpuResources();
		};
	}
}
