#include "wldpch.h"
#include "World/UI/UiEffectStack.h"

#include "World/Renderer/Renderer.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Renderer/UiMaterialCompiler.h"
#include "World/UI/UiBinding.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiTimeline.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace World::UI
{
	namespace
	{
		constexpr std::array<const char*, 6> Kinds { "frost", "sweep", "tint", "grayscale", "texture", "custom" };
		constexpr std::array<const char*, 4> Layers { "background", "content", "foreground", "group" };
		constexpr size_t MaxEffects = 16;

		void Check(bool ok, const std::string& message)
		{
			if (!ok) throw std::runtime_error(message);
		}

		template<typename Table>
		size_t Index(const Table& options, const std::string& value)
		{
			const auto found = std::find(options.begin(), options.end(), value);
			Check(found != options.end(), "Unknown UI effect type or layer: " + value);
			return static_cast<size_t>(found - options.begin());
		}

		std::string Number(float value)
		{
			char text[48] {};
			const auto formatted = std::to_chars(text, text + sizeof(text), value);
			Check(formatted.ec == std::errc {} && std::isfinite(value), "Expected a finite UI effect value");
			return { text, formatted.ptr };
		}

		float Scalar(const std::string& name, const std::string& text, float low, float high)
		{
			float value = 0;
			const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
			Check(parsed.ec == std::errc {} && parsed.ptr == text.data() + text.size() && std::isfinite(value)
				&& value >= low && value <= high, name + " must be in [" + Number(low) + ", " + Number(high) + "]");
			return value;
		}

		bool Boolean(const std::string& name, const std::string& value)
		{
			Check(value == "true" || value == "false" || value == "1" || value == "0", name + " must be true or false");
			return value == "true" || value == "1";
		}

		bool Bindable(std::string_view parameter)
		{
			return parameter == "strength" || parameter == "radius" || parameter == "speed" ||
				parameter == "angle" || parameter == "width" || parameter == "tint";
		}

		Wui::WuiColor Tint(const std::string& name, const std::string& text)
		{
			Wui::WuiColor color;
			Check((text.size() == 7 || text.size() == 9) && text.front() == '#' &&
				Wui::ParseComponentColor(text, color), name + ": expected #RRGGBB or #RRGGBBAA");
			return color;
		}

		// Animation targets live on this same node. Clip names cannot contain
		// dots, so removal can identify the exact stable pass key even if a
		// track's value is malformed or its clip is currently inactive.
		std::string_view AnimationTarget(std::string_view property)
		{
			constexpr std::string_view transition = "transition.", timeline = "timeline.";
			if (property.substr(0, transition.size()) == transition) return property.substr(transition.size());
			if (property.substr(0, timeline.size()) != timeline) return {};
			const auto dot = property.find('.', timeline.size());
			return dot == std::string_view::npos ? std::string_view{} : property.substr(dot + 1);
		}

		bool SafeTexture(const std::string& path)
		{
			if (path.empty() || path.find_first_of("\\:*?\"<>|\r\n\t") != std::string::npos || path.find('\0') != std::string::npos)
				return false;
			const auto relative = std::filesystem::u8path(path);
			if (relative.has_root_path() || relative.filename().empty() || relative.generic_u8string() != path) return false;
			for (const auto& part : relative)
				if (part.empty() || part == ".." || part == ".") return false;
			const auto extension = relative.extension().u8string();
			return extension == ".wtex" || TextureCompiler::IsTextureSourceExtension(extension);
		}

		bool ValidKey(const std::string& key)
		{
			return !key.empty() && key.size() <= 64 &&
				key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
		}

		UiEffectStack Decode(const UiNode& node, const UiNodePaintContext* paint)
		{
			std::map<std::string, std::string> props;
			for (const auto& item : node.Props)
			{
				const auto target = AnimationTarget(item.Name);
				if (IsUiEffectProperty(target))
				{
					UiTimelineField field;
					Check(node.FindProp(target) && DescribeUiTimelineField(node, target, field),
						"Inactive UI effect animation target: " + item.Name);
				}
				if (!IsUiEffectProperty(item.Name)) continue;
				const auto* value = &item.Value;
				const auto last = item.Name.rfind('.');
				if (paint && last != std::string::npos && Bindable(std::string_view(item.Name).substr(last + 1)))
				{
					if (paint->Options.Overrides)
						if (const auto* runtime = paint->Options.Overrides->Find(node.Id, item.Name)) value = runtime;
					if (IsUiTokenRef(*value))
					{
						std::string resolved;
						Check(paint->ResolveTokenValue(item.Name, *value, resolved), "Cannot resolve " + item.Name);
						Check(props.emplace(item.Name, std::move(resolved)).second, "Duplicate " + item.Name);
						continue;
					}
				}
				Check(props.emplace(item.Name, *value).second, "Duplicate " + item.Name);
			}
			std::set<std::string> bindings;
			for (const auto& binding : node.Bind)
			{
				if (!IsUiEffectProperty(binding.Target)) continue;
				UiTimelineField field;
				Check(props.count(binding.Target) && DescribeUiTimelineField(node, binding.Target, field) &&
					bindings.insert(binding.Target).second, "Invalid UI effect binding: " + binding.Target);
				UiBindingSource parsed;
				std::string why;
				if (!UiBinding::Parse(binding.Source, parsed, &why)) throw std::runtime_error(binding.Target + ": " + why);
				// Reject invalid literals during authoring and Cook as well as paint.
				// A live override must not mask a broken persisted binding.
				if (parsed.Scheme == UiBindingScheme::Const && !IsUiTokenRef(parsed.Text))
				{
					if (field.Color) Tint(binding.Target, parsed.Text);
					else Scalar(binding.Target, parsed.Text, field.Min, field.Max);
				}
				// The design canvas has no game binding table. A literal can be
				// previewed locally without invoking gameplay or masking a scrubbed
				// animation sample. Runtime overrides always take precedence.
				if (paint && parsed.Scheme == UiBindingScheme::Const &&
					(!paint->Options.Overrides || !paint->Options.Overrides->Find(node.Id, binding.Target)) &&
					!UiTimelineOwnsProperty(node, binding.Target))
				{
					auto& value = props.at(binding.Target);
					if (IsUiTokenRef(parsed.Text))
						Check(paint->ResolveTokenValue(binding.Target, parsed.Text, value), "Cannot resolve " + binding.Target);
					else value = parsed.Text;
				}
			}
			if (props.empty()) return {};
			const auto take = [&](const std::string& name)
			{
				auto found = props.extract(name);
				Check(!found.empty(), "Missing UI effect field " + name);
				return std::move(found.mapped());
			};
			Check(take("uiFx.version") == "1", "Unsupported UI effect stack version");
			const std::string order = take("uiFx.order");
			std::set<std::string> seen;
			UiEffectStack result;
			size_t start = 0;
			// A pass samples the previous completed pass only. No author-provided
			// render target or arbitrary graph edge is accepted.
			for (;;)
			{
				const auto comma = order.find(',', start);
				auto& effect = result.emplace_back();
				effect.Key = order.substr(start, comma - start);
				Check(result.size() <= MaxEffects && ValidKey(effect.Key) && seen.insert(effect.Key).second,
					"Invalid or repeated UI effect key: " + effect.Key);
				const auto name = [&](const char* field) { return UiEffectProperty(effect.Key, field); };
				const auto number = [&](const char* field, float min, float max)
				{
					const auto key = name(field);
					return Scalar(key, take(key), min, max);
				};
				effect.Kind = static_cast<UiEffectKind>(Index(Kinds, take(name("kind"))));
				effect.Layer = static_cast<UiEffectLayer>(Index(Layers, take(name("layer"))));
				effect.Enabled = Boolean(name("enabled"), take(name("enabled")));
				effect.Strength = number("strength", 0, 1);
				effect.Radius = number("radius", 0, 32);
				effect.Speed = number("speed", -4, 4);
				effect.Angle = number("angle", -180, 180);
				effect.Width = number("width", 0.01f, 1);
				effect.Tint = Tint(name("tint"), take(name("tint")));
				if (effect.Kind == UiEffectKind::Frost)
					effect.Frozen = Boolean(name("frozen"), take(name("frozen")));
				if (effect.Kind == UiEffectKind::Texture)
				{
					effect.Texture = take(name("texture"));
					Check((!effect.Enabled && effect.Texture.empty()) || SafeTexture(effect.Texture),
						name("texture") + ": choose a project texture");
				}
				if (effect.Kind == UiEffectKind::Custom)
				{
					if (props.count(name("artifact")))
					{
						effect.Artifact = take(name("artifact"));
						Check(effect.Artifact.size() == 32 && effect.Artifact.find_first_not_of("0123456789abcdef") == std::string::npos,
							name("artifact") + ": invalid compiled effect identifier");
					}
					else
					{
						effect.Source = take(name("source"));
						Check(!effect.Source.empty() && effect.Source.size() <= 32768, name("source") + ": invalid Slang source length");
					}
				}
				if (comma == std::string::npos) break;
				start = comma + 1;
			}
			if (!props.empty()) throw std::runtime_error("Unrecognized UI effect field or input: " + props.begin()->first);
			return result;
		}

		struct InstalledStack
		{
			std::string Owner, FailedSource, Diagnostic;
			std::filesystem::path AssetRoot;
			UiEffectStack LastGood;
			RendererAPI::API Backend = RendererAPI::API::None;
			uint32_t TextureGeneration = 0;
			bool Packaged = false;
		};
	}

	bool IsUiEffectProperty(std::string_view name) { return name.substr(0, 5) == "uiFx."; }

	std::string UiEffectProperty(const std::string& key, std::string_view parameter)
	{
		return "uiFx." + key + "." + std::string(parameter);
	}

	UiEffectPass MakeUiEffect(UiEffectKind kind)
	{
		UiEffectPass effect;
		effect.Key = NewUiKey();
		effect.Kind = kind;
		if (kind == UiEffectKind::Frost) effect.Layer = UiEffectLayer::Background;
		if (kind == UiEffectKind::Sweep) effect.Layer = UiEffectLayer::Foreground;
		if (kind == UiEffectKind::Tint) effect.Tint = { 0.38f, 0.68f, 1.0f, 1.0f };
		if (kind == UiEffectKind::Texture) effect.Enabled = false;
		if (kind == UiEffectKind::Custom) effect.Source = UiMaterialCompiler::Starter();
		return effect;
	}

	bool ReadUiEffects(const UiNode& node, UiEffectStack& out, std::string* error)
	{
		try
		{
			auto candidate = Decode(node, nullptr);
			out = std::move(candidate);
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
	}

	bool WriteUiEffects(UiNode& node, const UiEffectStack& effects, std::string* error)
	{
		try
		{
			Check(effects.size() <= MaxEffects, "A control supports at most 16 effects");
			UiNode candidate;
			candidate.Id = node.Id;
			std::string order;
			std::set<std::string> retained;
			for (const auto& effect : effects)
			{
				Check(ValidKey(effect.Key) && retained.insert(effect.Key).second, "Duplicate or invalid UI effect key");
				Check(effect.Kind == UiEffectKind::Texture || effect.Texture.empty(),
					effect.Key + ": only texture effects can reference an image");
				Check(effect.Kind == UiEffectKind::Custom || (effect.Source.empty() && effect.Artifact.empty()),
					effect.Key + ": only custom effects can reference a shader");
				if (!order.empty()) order += ',';
				order += effect.Key;
			}
			const auto removed = [&](std::string_view target)
			{
				if (!IsUiEffectProperty(target)) return false;
				const auto split = target.find('.', 5);
				return split == std::string_view::npos || !retained.count(std::string(target.substr(5, split - 5)));
			};
			for (const auto& prop : node.Props)
				if (!IsUiEffectProperty(prop.Name) && !removed(AnimationTarget(prop.Name)))
					candidate.Props.push_back(prop);
			if (!order.empty())
			{
				candidate.Props.push_back({ "uiFx.version", "1" });
				candidate.Props.push_back({ "uiFx.order", order });
			}
			for (const auto& effect : effects)
			{
				const auto add = [&](const char* field, std::string value)
				{
					candidate.Props.push_back({ UiEffectProperty(effect.Key, field), std::move(value) });
				};
				add("kind", Kinds.at(static_cast<size_t>(effect.Kind)));
				add("layer", Layers.at(static_cast<size_t>(effect.Layer)));
				add("enabled", effect.Enabled ? "true" : "false");
				add("strength", Number(effect.Strength));
				add("radius", Number(effect.Radius));
				add("speed", Number(effect.Speed));
				add("angle", Number(effect.Angle));
				add("width", Number(effect.Width));
				for (const auto channel : { effect.Tint.R, effect.Tint.G, effect.Tint.B, effect.Tint.A })
					Check(std::isfinite(channel) && channel >= 0 && channel <= 1, "Tint channels must be within [0, 1]");
				add("tint", Wui::FormatComponentColor(effect.Tint));
				if (effect.Kind == UiEffectKind::Frost) add("frozen", effect.Frozen ? "true" : "false");
				if (effect.Kind == UiEffectKind::Texture) add("texture", effect.Texture);
				if (effect.Kind == UiEffectKind::Custom)
				{
					Check(effect.Source.empty() || effect.Artifact.empty(), "A UI effect cannot have both source and compiled input");
					if (!effect.Artifact.empty()) add("artifact", effect.Artifact);
					else add("source", effect.Source);
				}
			}
			for (const auto& binding : node.Bind)
			{
				if (!removed(binding.Target)) candidate.Bind.push_back(binding);
			}
			(void)Decode(candidate, nullptr);
			node.Props.swap(candidate.Props);
			node.Bind.swap(candidate.Bind);
			if (error) error->clear();
			return true;
		}
		catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
	}

	bool ResolveUiEffects(const UiNodePaintContext& ctx, UiEffectStack& out, std::string* error)
	{
		const auto* node = ctx.Node.Source;
		out.clear();
		if (error) error->clear();
		if (!node) return true;
		// Removing the last pass is a successful empty stack. Invalidate the
		// previous snapshot without allocating an owner or state for plain nodes.
		const auto& nodeKey = node->NodeKey.empty() ? node->Id : node->NodeKey;
		const std::string_view document = ctx.Document ?
			std::string_view(ctx.Document->DocumentKey.empty() ? ctx.Document->Screen : ctx.Document->DocumentKey) :
			std::string_view{};
		auto id = Wui::HashId("ui.effects:");
		const auto mix = [&id](uint64_t word) {
			id = (id ^ static_cast<uint32_t>(word ^ (word >> 32))) * 16777619u;
		};
		const std::hash<std::string_view> hash;
		mix(hash(ctx.Options.WindowKey));
		mix(hash(ctx.Options.PanelId));
		mix(hash(ctx.Options.Page));
		mix(hash(document));
		mix(ctx.Options.PageInstance);
		mix(hash(nodeKey));
		if (std::none_of(node->Props.begin(), node->Props.end(), [](const UiProp& prop) {
			return IsUiEffectProperty(prop.Name);
		}))
		{
			ctx.Context.ErasePersist(id);
			return true;
		}
		const auto owner = ctx.Options.WindowKey + "\n" + ctx.Options.PanelId + "\n" + ctx.Options.Page + "\n" +
			std::string(document) + "\n" + std::to_string(ctx.Options.PageInstance) + "\n" + nodeKey;
		const bool packaged = UiPackageOnly();
		const auto generation = Wui::WuiTextureRegistry::Get().Generation();
		auto& installed = ctx.Context.Persist<InstalledStack>(id, {});
		if (installed.Owner != owner || installed.Backend != Renderer::GetAPI() || installed.Packaged != packaged ||
			installed.AssetRoot != Paths::AssetRoot() || installed.TextureGeneration != generation)
		{
			installed = {};
			installed.Owner = owner;
			installed.Backend = Renderer::GetAPI();
			installed.Packaged = packaged;
			installed.AssetRoot = Paths::AssetRoot();
			installed.TextureGeneration = generation;
		}
		bool success = false;
		try
		{
			auto candidate = Decode(*node, &ctx);
			candidate.erase(std::remove_if(candidate.begin(), candidate.end(), [](const auto& pass) { return !pass.Enabled; }),
				candidate.end());
			for (auto& pass : candidate)
			{
				if (pass.Kind == UiEffectKind::Texture)
				{
					// TextureLibrary may return its white fallback for a missing
					// resource. Check the logical source or stripped Cook artifact
					// before installing a new dependency.
					const bool known = std::any_of(installed.LastGood.begin(), installed.LastGood.end(),
						[&](const auto& old) { return old.TextureId && old.Texture == pass.Texture; });
					if (!known)
					{
						auto path = std::filesystem::u8path(pass.Texture);
						Check(UiResourceExists(path) || UiResourceExists(path.replace_extension(".wtexc")),
							"UI effect texture missing: " + pass.Texture);
					}
					pass.TextureId = ResolveUiTexture(pass.Texture);
					Check(pass.TextureId != 0, "UI effect texture unavailable: " + pass.Texture);
				}
				if (pass.Kind != UiEffectKind::Custom) continue;
				for (const auto& previous : installed.LastGood)
					if (previous.Kind == UiEffectKind::Custom && previous.Program && previous.Source == pass.Source &&
						previous.Artifact == pass.Artifact) { pass.Program = previous.Program; break; }
				if (pass.Program) continue;
				// Only a source diagnostic is stable. A missing or damaged stage
				// can be repaired without changing its logical artifact key.
				if (!pass.Source.empty() && installed.FailedSource == pass.Source)
					throw std::runtime_error(pass.Key + ": " + installed.Diagnostic);
				std::string diagnostic;
				const bool ok = pass.Artifact.empty() ? UiMaterialCompiler::Compile(pass.Source, pass.Program, &diagnostic)
					: UiMaterialCompiler::Load(pass.Artifact, pass.Program, &diagnostic);
				if (!ok)
				{
					installed.FailedSource = pass.Source;
					installed.Diagnostic = diagnostic;
					throw std::runtime_error(pass.Key + ": " + diagnostic);
				}
			}
			installed.FailedSource.clear();
			installed.Diagnostic.clear();
			installed.LastGood = std::move(candidate);
			success = true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
		}
		// The fallback is an authored snapshot. Scale and motion preferences
		// belong to the current frame even while a replacement is failing.
		out = installed.LastGood;
		for (auto& pass : out)
		{
			pass.Radius *= ctx.Scale;
			if (ctx.Options.ReducedMotion) pass.Speed = 0;
		}
		return success;
	}

	bool CookUiEffects(UiDocument& document, const std::filesystem::path& archive, std::string* error)
	{
		auto candidate = document;
		bool valid = true;
		candidate.ForEachNode([&](UiNode& node, const std::string& path)
		{
			if (!valid) return;
			UiEffectStack stack;
			std::string why;
			if (!ReadUiEffects(node, stack, &why)) valid = false;
			if (valid && stack.empty()) return;
			if (valid)
			{
				for (auto& pass : stack)
				{
					if (pass.Kind != UiEffectKind::Custom) continue;
					if (!pass.Artifact.empty()) { why = "Expected authoring source, not a precompiled shader reference"; valid = false; break; }
					if (!UiMaterialCompiler::Bake(pass.Source, archive, pass.Artifact, &why)) { valid = false; break; }
					// Change only the authored source property. Keep unrelated fields,
					// their order and original numeric spellings intact for publication.
					const auto source = UiEffectProperty(pass.Key, "source");
					for (auto& prop : node.Props)
						if (prop.Name == source)
						{
							prop.Name = UiEffectProperty(pass.Key, "artifact");
							prop.Value = pass.Artifact;
							break;
						}
				}
			}
			if (valid) valid = ReadUiEffects(node, stack, &why);
			if (!valid && error) *error = path + ": " + why;
		});
		if (!valid) return false;
		document = std::move(candidate);
		if (error) error->clear();
		return true;
	}
}
