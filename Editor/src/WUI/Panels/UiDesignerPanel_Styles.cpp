#include "WUI/Panels/UiDesignerPanel.h"

#include "World/Utils/Paths.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/UI/UiNodeRegistry.h"
#include <yaml-cpp/yaml.h>
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace World
{
	namespace
	{
		const std::vector<std::string> kBuiltInThemes { "Ember", "Orbit", "Plain", "Pop" };

		void SetLocal(UI::UiNode& node, const std::string& name, const std::string& value)
		{
			auto it = std::find_if(node.Props.begin(), node.Props.end(),
				[&](const UI::UiProp& prop) { return prop.Name == name; });
			if (it == node.Props.end()) node.Props.push_back({ name, value });
			else it->Value = value;
		}

		void ClearLocal(UI::UiNode& node, const std::string& name)
		{
			node.Props.erase(std::remove_if(node.Props.begin(), node.Props.end(),
				[&](const UI::UiProp& prop) { return prop.Name == name; }), node.Props.end());
		}
	}

	namespace
	{
		namespace fs = std::filesystem;
		std::string ReadTheme(const fs::path& file)
		{
			std::ifstream input(file, std::ios::binary);
			if (!input) throw std::runtime_error("Cannot open " + file.u8string());
			std::ostringstream stream;
			stream << input.rdbuf();
			if (input.bad()) throw std::runtime_error("Cannot read " + file.u8string());
			return stream.str();
		}

		bool RelativeAsset(const fs::path& path)
		{
			const auto normal = path.lexically_normal();
			return !normal.empty() && !normal.has_root_path() && *normal.begin() != ".." && normal != ".";
		}

		fs::path ResourceDiskPath(const std::string& logical)
		{
			const auto path = fs::u8path(logical);
			if (!RelativeAsset(path)) return {};
			if (logical.rfind("engine/", 0) == 0)
			{
				const auto tail = fs::u8path(logical.substr(7));
				return RelativeAsset(tail) ? Paths::EngineContentRoot() / tail : fs::path {};
			}
			return Paths::AssetRoot() / path;
		}

		std::string Property(const UI::UiNode* node, const std::string& name, const std::string& fallback = {})
		{
			const auto* prop = node ? node->FindProp(name) : nullptr;
			return prop ? prop->Value : fallback;
		}

		float AsNumber(const std::string& value, float fallback)
		{
			char* end = nullptr;
			const float n = std::strtof(value.c_str(), &end);
			return end != value.c_str() && !*end && std::isfinite(n) ? n : fallback;
		}

		std::string Number(float value)
		{
			std::ostringstream text;
			text << value;
			return text.str();
		}

		Wui::WuiRect Intersection(const Wui::WuiRect& a, const Wui::WuiRect& b)
		{
			const float x = std::max(a.X, b.X);
			const float y = std::max(a.Y, b.Y);
			return { x, y, std::max(0.0f, std::min(a.X + a.W, b.X + b.W) - x),
				std::max(0.0f, std::min(a.Y + a.H, b.Y + b.H) - y) };
		}

		bool CanSkin(const std::string& type)
		{
			return type == "Image" || type == "Panel" || type == "Button";
		}

		bool IsAtlas(const std::string& path)
		{
			auto extension = fs::u8path(path).extension().u8string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension == ".watlas";
		}
	}

	bool UiDesignerPanel::CreateThemeAsset(const std::string& source, const fs::path& target, std::string* error)
	{
		std::error_code ec;
		const auto parent = fs::weakly_canonical(target.parent_path(), ec);
		const auto root = fs::weakly_canonical(Paths::AssetRoot(), ec);
		const auto relative = parent.lexically_relative(root);
		if (ec || root.empty() || target.extension() != ".wuitheme" || (parent != root && !RelativeAsset(relative)))
		{
			if (error) *error = Wui::Tr("panel.ui_designer.game.theme_path", "Choose a project .wuitheme path");
			return false;
		}
		auto temp = target;
		temp += "." + UI::NewUiKey() + ".tmp";
		try
		{
			const auto builtIn = std::find(kBuiltInThemes.begin(), kBuiltInThemes.end(), source);
			const auto file = builtIn == kBuiltInThemes.end() ? ResourceDiskPath(source)
				: Paths::EngineContentRoot() / "ui/themes" / (source + ".wuitheme");
			if (file.extension() != ".wuitheme") throw std::runtime_error("Invalid theme source");
			auto theme = YAML::Load(ReadTheme(file));
			if (theme["FormatVersion"].as<int>() != 1 || !theme["Palette"].IsMap() || !theme["Controls"].IsMap())
				throw std::runtime_error("Invalid theme: " + file.u8string());
			const auto id = UI::NewUiKey();
			theme["Id"] = id;
			theme["Name"] = target.stem().u8string();
			const auto encoded = YAML::Dump(theme) + "\n";
			fs::create_directories(parent);
			{
				std::ofstream out(temp, std::ios::binary | std::ios::trunc);
				out.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
				out.close();
				if (!out) throw std::runtime_error("Cannot write " + temp.u8string());
			}
			const auto verify = [&](const fs::path& path)
			{
				const auto bytes = ReadTheme(path);
				const auto reloaded = YAML::Load(bytes);
				if (bytes != encoded || reloaded["Id"].as<std::string>() != id ||
					reloaded["Name"].as<std::string>() != target.stem().u8string() ||
					YAML::Dump(reloaded["Palette"]) != YAML::Dump(theme["Palette"]) ||
					YAML::Dump(reloaded["Controls"]) != YAML::Dump(theme["Controls"]))
					throw std::runtime_error("Theme round trip failed: " + path.u8string());
			};
			verify(temp);
			// A concurrently created asset must not be replaced.
			fs::create_hard_link(temp, target);
			fs::remove(temp, ec);
			verify(target);
			return true;
		}
		catch (const std::exception& exception)
		{
			fs::remove(temp, ec);
			if (error) *error = exception.what();
			return false;
		}
	}

	bool UiDesignerPanel::SetGameAsset(UI::UiNode& node, const std::string& path)
	{
		if (!CanSkin(node.Type) || m_ReadOnly) return false;
		std::string logical = path;
		std::replace(logical.begin(), logical.end(), '\\', '/');
		const auto file = fs::u8path(logical);
		auto extension = file.extension().u8string();
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		std::error_code ec;
		if (!RelativeAsset(file) || !fs::is_regular_file(ResourceDiskPath(logical), ec) ||
			(extension != ".wtex" && extension != ".png" && extension != ".jpg" && extension != ".jpeg" &&
				extension != ".bmp" && extension != ".tga" && extension != ".watlas"))
		{
			m_Status = Wui::Tr("panel.ui_designer.game.bad_image", "Choose a project image or texture atlas") + "  " + logical;
			return false;
		}
		std::string sprite;
		if (IsAtlas(logical))
		{
			auto atlas = TextureAtlas::GetOrLoad(logical);
			if (!atlas || !atlas->GetSubTextureCount())
			{
				m_Status = Wui::Tr("panel.ui_designer.game.bad_atlas", "No usable atlas sprites") + "  " + logical;
				return false;
			}
			sprite = Property(&node, "sprite");
			if (!atlas->FindSubTexture(sprite))
				sprite = node.Type == "Panel" ? "panel" : node.Type == "Button" ? "button" : "heart";
			if (!atlas->FindSubTexture(sprite)) sprite = atlas->GetAllSubTextures().front().Name;
		}
		CommitNodeEdit();
		const auto before = m_Document;
		if (node.Type == "Image")
		{
			ClearLocal(node, "textureId");
			ClearLocal(node, sprite.empty() ? "atlas" : "texture");
			SetLocal(node, sprite.empty() ? "texture" : "atlas", logical);
		}
		else SetLocal(node, "skin", logical);
		if (sprite.empty()) ClearLocal(node, "sprite"); else SetLocal(node, "sprite", sprite);
		m_ScreenDirty = true;
		m_GameAssetOwner.clear();
		PushDocumentUndo(Wui::Tr("panel.ui_designer.game.apply_image", "Set image"), before);
		return true;
	}

	void UiDesignerPanel::GameAssetTarget(Wui::WuiContext& ctx, PanelHost& host, const std::string& nodeId,
		const Wui::WuiRect& box, const std::string& sink)
	{
		if (m_ReadOnly || box.W <= 0 || box.H <= 0) return;
		float originX = 0, originY = 0;
		const std::string key = m_Path.generic_u8string() + "#" + nodeId;
		auto& bridge = Editor::AssetDropBridge::Get();
		if (host.PanelWindowScreenOrigin(ctx, &originX, &originY))
		{
			const float scale = Wui::UiScale() > 0 ? Wui::UiScale() : 1.0f;
			bridge.Register({ Id(), sink, key, "file:", originX + box.X * scale, originY + box.Y * scale,
				box.W * scale, box.H * scale });
		}
		Editor::AssetDropBridge::Drop drop;
		std::string payload;
		if (bridge.TakeDrop(Id(), sink, key, &drop)) payload = std::move(drop.Payload);
		else if (ctx.IsHovered(box))
		{
			std::string active;
			if (ctx.IsDragActive(&active) && active.rfind("file:", 0) == 0)
				Wui::DropZoneOverlay(ctx, box, 0.3f, host.Theme().Radius);
			ctx.DropTarget(box, "file:");
			ctx.AcceptDrop(&payload, "file:");
		}
		if (payload.rfind("file:", 0) != 0) return;
		UI::UiNode* target = nullptr;
		m_Document.ForEachNode([&](UI::UiNode& node, const std::string&) { if (node.Id == nodeId) target = &node; });
		if (target && SetGameAsset(*target, payload.substr(5)))
		{
			m_SelectedId = nodeId;
			m_SelectedIds.clear();
		}
	}


	void UiDesignerPanel::DrawGameDiagnostics(Wui::WuiContext& ctx, const Wui::WuiRect& canvas,
		PanelHost& host, const UI::UiPaintResult& paint)
	{
		const auto& theme = host.Theme();
		m_GameDiagnostics.clear();
		auto issue = [&](std::string text)
		{
			if (m_GameDiagnostics.size() < 32) m_GameDiagnostics.push_back(std::move(text));
		};
		if (!m_Screen.ThemeDiagnostic().empty()) issue(m_Screen.ThemeDiagnostic());
		for (const auto& entry : paint.Errors) issue(entry.Path + "  " + entry.Message);
		for (const auto& entry : paint.Warnings) issue(entry.Path + "  " + entry.Message);

		const auto safe = m_Viewport.DesignRectToPhysical(m_Viewport.ContentRect);
		if (safe.W <= 0 || safe.H <= 0)
			issue(Wui::Tr("panel.ui_designer.game.safe_empty", "The safe insets leave no usable area."));
		struct Hit { const UI::UiNodeInstance* Node; Wui::WuiRect Box; };
		std::vector<Hit> hitAreas;
		const auto device = Intersection(canvas, m_DeviceBox);
		const auto& nodes = m_Screen.Nodes();
		const auto resolution = PreviewResolution();
		const float pixel = m_DeviceBox.W / resolution.x;
		Wui::WuiAccessNode viewport;
		viewport.Id = Wui::HashId("ui_designer.game.viewport");
		viewport.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		viewport.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		viewport.Kind = "property";
		viewport.Label = Wui::Tr("panel.ui_designer.game.device", "Device preview");
		viewport.Rect = device;
		viewport.Value = Number(resolution.x) + " × " + Number(resolution.y) + " px  " +
			Number(m_DeviceDpi * 100) + "%  " + m_Document.Theme + "  " + Number(safe.W / pixel) + " × " +
			Number(safe.H / pixel) + " px";
		viewport.Interactive = false;
		Wui::WuiAccessibility::Get().Register(viewport);
		for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
		{
			const auto& node = *it;
			const auto box = m_Viewport.DesignRectToPhysical(node.Rect);
			auto clipped = Intersection(m_DeviceBox, box);
			bool scroll = false;
			for (int i = node.Parent; i >= 0; i = nodes[static_cast<size_t>(i)].Parent)
			{
				const auto& ancestor = nodes[static_cast<size_t>(i)];
				if (m_Screen.IsScrollContainer(ancestor))
				{
					clipped = Intersection(clipped, m_Viewport.DesignRectToPhysical(ancestor.Rect));
					scroll = true;
				}
			}
			if (CanSkin(node.Type) && m_GamePreviewState != 5)
				GameAssetTarget(ctx, host, node.Id, Intersection(clipped, device), "ui-canvas");
			if (m_ShowClickAreas && !(m_GamePreviewState == 4 && node.Id == m_SelectedId) && UI::UiInputRouter::CanFocus(m_Screen, node))
			{
				const auto hit = Intersection(clipped, safe);
				hitAreas.push_back({ &node, hit });
				Wui::HighlightOutline(ctx, hit, theme.Success, 0.0f, 1.0f);
				Wui::WuiAccessNode access;
				access.Id = Wui::HashId(("ui_designer.hit." + node.Id).c_str());
				access.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				access.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				access.Kind = "property"; access.Label = node.Id; access.Rect = hit;
				access.Value = Number((hit.X - m_DeviceBox.X) / pixel) + ", " + Number((hit.Y - m_DeviceBox.Y) / pixel)
					+ "  " + Number(hit.W / pixel) + " × " + Number(hit.H / pixel) + " px";
				access.Interactive = false;
				Wui::WuiAccessibility::Get().Register(access);
			}
			if (!m_ShowOverflow || !node.Source) continue;
			const auto visible = Intersection(box, safe);
			if (!scroll && (visible.W + pixel < box.W || visible.H + pixel < box.H))
			{
				Wui::HighlightOutline(ctx, box, theme.Warning, 0, 1);
				issue(node.Id + "  " + Wui::Tr("panel.ui_designer.game.overflow", "Outside the safe area"));
			}
			if (node.Type != "Label" && node.Type != "Button") continue;
			auto text = Property(node.Source, node.Type == "Button" ? "label" : "text");
			if (!text.empty() && text[0] == '@')
			{
				const size_t end = text.find('|');
				const auto key = text.substr(1, end == std::string::npos ? end : end - 1);
				text = Wui::Tr(key, end == std::string::npos ? key : text.substr(end + 1));
			}
			if (text.empty()) continue;
			const float font = AsNumber(Property(node.Source, "fontSize"), 15) * m_Viewport.Scale;
			const bool bold = UI::IsUiPropertyTruthy(Property(node.Source, "bold"));
			const bool wrap = node.Type == "Label" && UI::IsUiPropertyTruthy(Property(node.Source, "wrap"));
			const float padding = node.Type == "Button" ? AsNumber(Property(node.Source, "padding"), 8) * m_Viewport.Scale : 0;
			const auto lines = Wui::WrapTextLines(text, font, wrap ? box.W : 0, Wui::WuiFontFamily::Ui, true, bold);
			const float height = (wrap || lines.size() > 1) ? float(lines.size()) * font *
				std::max(1.0f, AsNumber(Property(node.Source, "lineHeight"), 1.25f)) : font;
			bool overflow = height > box.H + pixel;
			for (const auto& line : lines)
				overflow |= Wui::MeasureTextWithHook(line, font, Wui::WuiFontFamily::Ui, bold) + padding * 2 > box.W + pixel;
			if (overflow)
			{
				Wui::HighlightOutline(ctx, box, theme.Danger, 0, 1);
				issue(node.Id + "  " + Wui::Tr("panel.ui_designer.game.text_overflow", "Text exceeds its box"));
			}
		}
		std::sort(hitAreas.begin(), hitAreas.end(), [](const Hit& a, const Hit& b) { return a.Box.X < b.Box.X; });
		for (size_t i = 0; i < hitAreas.size(); ++i)
		{
			const auto& a = hitAreas[i];
			for (size_t j = i + 1; j < hitAreas.size() && hitAreas[j].Box.X < a.Box.X + a.Box.W; ++j)
			{
				const auto& b = hitAreas[j];
				if (a.Node->Parent != b.Node->Parent || UI::IsUiPropertyTruthy(Property(a.Node->Source, "allowOverlap")) ||
					UI::IsUiPropertyTruthy(Property(b.Node->Source, "allowOverlap"))) continue;
				const auto overlap = Intersection(a.Box, b.Box);
				if (overlap.W <= pixel || overlap.H <= pixel) continue;
				Wui::HighlightOutline(ctx, overlap, theme.Danger, 0, 2);
				issue(a.Node->Id + " × " + b.Node->Id + "    " + Number(overlap.W / pixel) + " × " + Number(overlap.H / pixel) + " px");
			}
		}

		if (!m_GameDiagnostics.empty() && canvas.W > 80 && canvas.H > 32)
		{
			const Wui::WuiRect bar { canvas.X + 4, canvas.Y + canvas.H - 28, canvas.W - 8, 24 };
			Wui::PanelBackground(ctx, bar, theme.PanelHeader, theme.Radius);
			Wui::LabelWithTerm(ctx, { bar.X + 8, bar.Y + 4 }, m_GameDiagnostics.front(), {}, theme.Warning,
				theme.FontSizeSmall, theme, bar.W - 16);
			if (ctx.IsHovered(bar))
			{
				std::string details;
				for (const auto& message : m_GameDiagnostics) details += (details.empty() ? "" : "\n") + message;
				Wui::Tooltip(ctx, bar, details);
			}
		}
	}


	void UiDesignerPanel::DrawGameTools(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W < 120 || rect.H < 24) return;
		const auto& theme = host.Theme();
		auto* node = MutableSelectedNode();
		const auto* resolved = node ? m_Screen.Document().FindNode(node->Id) : nullptr;
		const auto& game = m_Screen.GameTheme();
		const std::string owner = m_Path.generic_u8string() + "#" + (node ? node->Id : "");
		Wui::PanelBackground(ctx, rect, theme.PanelBg, theme.Radius);
		Wui::BeginScrollArea(ctx, rect, m_GameToolsHeight, m_GameToolsScroll, theme, Wui::HashId("ui_designer.game.scroll"));
		float y = rect.Y + 4 - m_GameToolsScroll;
		const float width = rect.W - 24;
		auto row = [&]()
		{
			Wui::WuiRect box { rect.X + 8, y, width, 24 };
			y += 28;
			return box;
		};
		auto id = [&](const std::string& key)
		{
			return Wui::HashId(("ui_designer.game." + owner + "." + key).c_str());
		};
		auto group = [&](const std::string& key, const std::string& label, bool& open)
		{
			Wui::PropertyGroupHeaderDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.Open = open;
			if (Wui::PropertyGroupHeader(ctx, id(key + ".group"), row(), desc, theme).Toggled) open = !open;
			return open;
		};
		auto edit = [&]()
		{
			if (!m_PendingEditValid)
			{
				m_PendingEditValid = true;
				m_PendingEditBatch = true;
				m_PendingEditName = Wui::Tr("panel.ui_designer.tab.game", "Game style");
				m_PendingEditNodeId = m_SelectedId;
				m_PendingEditBeforeDoc = m_Document;
			}
			m_ScreenDirty = true;
		};
		auto property = [&](const std::string& key, const std::string& label, const std::string& value,
			const std::string& hint, bool local = false)
		{
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = value;
			desc.Tooltip = hint;
			desc.LabelWidth = std::min(108.0f, width * 0.40f);
			desc.FieldHeight = 24;
			desc.ShowReset = local;
			desc.Modified = desc.ResetEnabled = local && node && node->FindProp(key);
			desc.ResetId = id(key + ".reset");
			desc.ResetTooltip = Wui::Tr("panel.ui_designer.game.inherit", "Remove this override and inherit the theme or default");
			auto result = Wui::PropertyRow(ctx, id(key + ".row"), row(), desc, theme);
			if (result.ResetClicked && node && local)
			{
				edit();
				ClearLocal(*node, key);
			}
			return result.FieldRect;
		};
		auto button = [&](const char* key, const std::string& label, const std::string& hint, bool enabled = true)
		{
			return Wui::ButtonEx(ctx, id(key), row(), label, theme, enabled, false, hint);
		};
		auto toggle = [&](const std::string& key, const std::string& label, const std::string& hint, bool& checked,
			bool local = false)
		{
			const auto box = property(key, label, checked ? "true" : "false", hint, local);
			return Wui::Checkbox(ctx, id(key), box, {}, checked, theme);
		};
		auto number = [&](const std::string& key, const std::string& label, const std::string& hint,
			float& value, const char* unit, float lo, float hi, int decimals, bool local = false)
		{
			auto box = property(key, label, Number(value) + unit, hint, local);
			Wui::WuiNumberStyle style;
			style.Unit = unit; style.Decimals = decimals; style.Steppers = true;
			if (decimals == 0)
			{
				int64_t integer = static_cast<int64_t>(std::round(std::clamp(value, lo, hi)));
				if (!Wui::NumberFieldInt(ctx, id(key), box, integer, static_cast<int64_t>(lo), static_cast<int64_t>(hi),
					theme, style)) return false;
				value = static_cast<float>(integer);
			}
			else if (!Wui::DragBarFloat(ctx, id(key), box, value, lo, hi, theme, style)) return false;
			if (!std::isfinite(value)) return false;
			value = std::clamp(value, lo, hi);
			return true;
		};
		auto combo = [&](const std::string& key, const std::string& label, const std::vector<std::string>& values,
			int& selected, const std::string& hint, bool local = false)
		{
			const std::string display = selected >= 0 && size_t(selected) < values.size() ? values[selected] : "";
			const auto box = property(key, label, display, hint, local);
			return Wui::Combo(ctx, id(key), box, label, values, selected, theme);
		};
		auto textField = [&](const std::string& key, const std::string& label, std::string& value, const std::string& hint)
		{
			Wui::TextFieldA11y a11y;
			a11y.Label = label; a11y.Placeholder = hint;
			const auto box = property(key, label, value, hint);
			const bool done = Wui::TextField(ctx, id(key), box, value, theme, nullptr, &a11y);
			if (ctx.Focus() == id(key)) ctx.SetTextInputActive(true);
			return done;
		};
		auto note = [&](const std::string& text, const Wui::WuiColor& color)
		{
			y += Wui::LabelWrapped(ctx, { rect.X + 8, y + 4 }, text, width, color, theme.FontSizeSmall, theme) + 12;
		};
		auto propNumber = [&](const std::string& key, const std::string& label, const std::string& hint,
			float fallback, const char* unit, float lo, float hi, int decimals)
		{
			float value = AsNumber(Property(resolved, key), fallback);
			if (number(key, label, hint, value, unit, lo, hi, decimals, true))
			{
				edit();
				SetLocal(*node, key, Number(value));
			}
		};
		auto propToggle = [&](const std::string& key, const std::string& label, const std::string& hint)
		{
			bool value = UI::IsUiPropertyTruthy(Property(resolved, key));
			if (toggle(key, label, hint, value, true))
			{
				edit();
				SetLocal(*node, key, value ? "true" : "false");
			}
		};

		if (group("theme", Wui::Tr("panel.ui_designer.game.appearance", "Game theme"), m_GameThemeOpen))
		{
			auto options = kBuiltInThemes;
			const auto found = std::find(options.begin(), options.end(), m_Document.Theme);
			int selected = int(found - options.begin());
			if (found == options.end()) options.push_back(m_Document.Theme.empty() ?
				Wui::Tr("panel.ui_designer.game.default", "Default") : m_Document.Theme);
			if (combo("theme.select", Wui::Tr("panel.ui_designer.source.theme", "Theme"), options, selected,
				Wui::Tr("panel.ui_designer.game.theme_tip", "Change the whole page without altering its actions or bindings.")) &&
				selected >= 0 && size_t(selected) < kBuiltInThemes.size())
			{
				edit();
				m_Document.Theme = kBuiltInThemes[selected];
				m_GameThemeInput.clear();
				m_GameAssetOwner.clear();
			}
			const std::string themePath = m_Document.Theme;
			if (ctx.Focus() != id("theme.path")) m_GameThemeInput = themePath;
			if (textField("theme.path", Wui::Tr("panel.ui_designer.game.theme_file", "Theme file"), m_GameThemeInput, "ui/My.wuitheme"))
			{
				std::replace(m_GameThemeInput.begin(), m_GameThemeInput.end(), '\\', '/');
				const auto path = fs::u8path(m_GameThemeInput);
				const bool builtIn = std::find(kBuiltInThemes.begin(), kBuiltInThemes.end(), m_GameThemeInput) != kBuiltInThemes.end();
				if (builtIn || (RelativeAsset(path) && path.extension() == ".wuitheme"))
				{
					edit();
					m_Document.Theme = m_GameThemeInput;
					m_GameAssetOwner.clear();
				}
				else m_Status = Wui::Tr("panel.ui_designer.game.theme_path", "Choose a project .wuitheme path");
			}
			if (button("theme.duplicate", Wui::Tr("panel.ui_designer.game.copy", "Copy to project and apply"),
				Wui::Tr("panel.ui_designer.game.copy_tip", "Create a new theme in ui/ with its own ID. Keep the original resources.")))
			{
				const std::string source = themePath.empty() || themePath == "ui/default" ? "Ember" : themePath;
				const auto stem = fs::u8path(source).stem().u8string();
				auto path = ContentRoot() / "ui" / fs::u8path(stem + ".wuitheme");
				std::error_code ec;
				for (int suffix = 1; suffix < 10000 && fs::exists(path, ec); ++suffix)
					path = ContentRoot() / "ui" / fs::u8path(stem + "-" + std::to_string(suffix) + ".wuitheme");
				std::string error;
				if (CreateThemeAsset(source, path, &error))
				{
					edit();
					m_Document.Theme = path.lexically_relative(ContentRoot()).generic_u8string();
					m_Status = Wui::Tr("panel.ui_designer.game.copied", "Created project theme") + "  " + m_Document.Theme;
					host.SelectContentAsset(m_Document.Theme, "ui-theme-created");
				}
				else m_Status = error;
			}
			if (!m_Screen.ThemeDiagnostic().empty()) note(m_Screen.ThemeDiagnostic(), theme.Warning);
		}

		if (group("device", Wui::Tr("panel.ui_designer.game.device", "Device preview"), m_GameDeviceOpen))
		{
			const std::array<glm::vec2, 5> sizes { glm::vec2(0), glm::vec2(1280, 720), glm::vec2(1920, 1080),
				glm::vec2(1920, 1200), glm::vec2(2560, 1080) };
			std::vector<std::string> names { Wui::Tr("panel.ui_designer.game.design_size", "Design size") };
			for (size_t i = 1; i < sizes.size(); ++i) names.push_back(Number(sizes[i].x) + " × " + Number(sizes[i].y));
			int selected = int(std::find(sizes.begin(), sizes.end(), m_PreviewPixels) - sizes.begin());
			if (selected == int(sizes.size())) names.push_back(Wui::Tr("panel.ui_designer.game.custom", "Custom"));
			if (combo("device.resolution", Wui::Tr("panel.ui_designer.game.resolution", "Resolution"), names, selected,
				Wui::Tr("panel.ui_designer.game.device_tip", "Preview only. Does not resize the authored design.")) &&
				selected >= 0 && size_t(selected) < sizes.size())
			{
				m_PreviewPixels = sizes[selected];
				m_CanvasZoom = 1;
				m_CanvasPan = { 0, 0 };
			}
			auto pixels = PreviewResolution();
			const auto dimensionTip = Wui::Tr("panel.ui_designer.game.size_tip", "Physical pixels, 240–16384. Defaults to the design resolution.");
			if (number("device.width", Wui::Tr("panel.ui_designer.game.width", "Width"), dimensionTip, pixels.x, " px", 240, 16384, 0))
				m_PreviewPixels = pixels;
			if (number("device.height", Wui::Tr("panel.ui_designer.game.height", "Height"), dimensionTip, pixels.y, " px", 240, 16384, 0))
				m_PreviewPixels = pixels;
			int dpi = m_DeviceDpi == 1.5f ? 2 : m_DeviceDpi == 1.25f ? 1 : 0;
			if (combo("device.dpi", "DPI", { "100%", "125%", "150%" }, dpi,
				Wui::Tr("panel.ui_designer.game.dpi_tip", "Runtime display scaling. Default 100%.")))
				m_DeviceDpi = 1.0f + 0.25f * std::clamp(dpi, 0, 2);
			toggle("device.guides", Wui::Tr("panel.ui_designer.game.guides", "Safe guides"),
				Wui::Tr("panel.ui_designer.game.guides_tip", "Show the playable rectangle without changing the layout."), m_ShowSafeArea);
			toggle("device.hits", Wui::Tr("panel.ui_designer.game.hits", "Click areas"),
				Wui::Tr("panel.ui_designer.game.hits_tip", "Green shows enabled, clipped hit areas. Red marks overlapping siblings."), m_ShowClickAreas);
			toggle("device.overflow", Wui::Tr("panel.ui_designer.game.alerts", "Overflow"),
				Wui::Tr("panel.ui_designer.game.alerts_tip", "Check the safe bounds and measured text in the simulated viewport."), m_ShowOverflow);
			bool safe = m_Document.SafeArea.Enabled;
			if (toggle("device.safe", Wui::Tr("panel.ui_designer.game.safe", "Apply insets"),
				Wui::Tr("panel.ui_designer.game.safe_tip", "Store safe insets in this document. Off by default."), safe))
			{
				edit();
				m_Document.SafeArea.Enabled = safe;
			}
			if (safe)
			{
				auto& area = m_Document.SafeArea;
				auto inset = [&](const char* key, const std::string& label, float& dest, float limit)
				{
					float value = dest;
					if (number(key, label, Wui::Tr("panel.ui_designer.game.inset_tip", "Reserved device pixels. Default 0."), value,
						" px", 0, std::max(0.0f, limit - 1), 0)) { edit(); dest = value; }
				};
				inset("safe.left", Wui::Tr("panel.ui_designer.game.left", "Left"), area.Left, pixels.x - area.Right);
				inset("safe.top", Wui::Tr("panel.ui_designer.game.top", "Top"), area.Top, pixels.y - area.Bottom);
				inset("safe.right", Wui::Tr("panel.ui_designer.game.right", "Right"), area.Right, pixels.x - area.Left);
				inset("safe.bottom", Wui::Tr("panel.ui_designer.game.bottom", "Bottom"), area.Bottom, pixels.y - area.Top);
			}
			if (!m_GameDiagnostics.empty()) note(m_GameDiagnostics.front(), theme.Warning);
		}


		if (group("motion", Wui::Tr("panel.ui_designer.game.motion", "States and motion"), m_GameMotionOpen))
		{
			const std::vector<std::string> states {
				Wui::Tr("panel.ui_designer.game.default", "Default"), Wui::Tr("panel.ui_designer.game.hover", "Hover"),
				Wui::Tr("panel.ui_designer.game.pressed", "Pressed"), Wui::Tr("panel.ui_designer.game.focus", "Focus"),
				Wui::Tr("panel.ui_designer.game.disabled", "Disabled"), Wui::Tr("panel.ui_designer.game.pointer", "Test pointer") };
			if (combo("preview.state", Wui::Tr("panel.ui_designer.game.state", "Preview state"), states, m_GamePreviewState,
				Wui::Tr("panel.ui_designer.game.state_tip", "Test pointer runs local hover and press transitions without firing gameplay actions.")))
			{
				m_GamePreviewState = std::clamp(m_GamePreviewState, 0, 5);
				m_GameProbe.Reset();
				CancelDrag();
			}
			toggle("preview.reduced", Wui::Tr("panel.ui_designer.game.preview_reduced", "Low motion"),
				Wui::Tr("panel.ui_designer.game.preview_reduced_tip", "Preview all controls with instant transitions. The document is unchanged."), m_PreviewReducedMotion);
			if (node)
			{
				propToggle("reducedMotion", Wui::Tr("panel.ui_designer.game.reduced", "Instant"),
					Wui::Tr("panel.ui_designer.game.reduced_tip", "Disable transitions for this control in game. Default off."));
				propNumber("durationMs", Wui::Tr("panel.ui_designer.game.duration", "Duration"),
					Wui::Tr("panel.ui_designer.game.duration_tip", "Transition time, 0–2000 ms. Inherits the game theme."), game.AnimFastMs, " ms", 0, 2000, 0);
				int curve = Property(resolved, "curve") == "Linear" ? 0 : 1;
				if (combo("curve", Wui::Tr("panel.ui_designer.game.curve", "Curve"), { "Linear", "EaseInOut" }, curve,
					Wui::Tr("panel.ui_designer.game.curve_tip", "Interpolate at constant speed or ease at both ends. Default EaseInOut."), true))
				{
					edit();
					SetLocal(*node, "curve", curve == 0 ? "Linear" : "EaseInOut");
				}
				if (node->Type == "Button")
				{
					static const std::array<std::string, 5> keys { "default", "hover", "pressed", "focus", "disabled" };
					const int state = std::clamp(m_GamePreviewState == 5 ? 0 : m_GamePreviewState, 0, 4);
					const auto& suffix = keys[state];
					const std::array<Wui::WuiColor, 5> bg { game.ButtonBg, game.ButtonHover, game.ActiveBg, game.ButtonBg, game.ContentBg };
					const std::array<Wui::WuiColor, 5> edge { game.Border, game.BorderStrong, game.Accent, game.FocusRing, game.Border };
					const std::array<Wui::WuiColor, 5> text { game.Text, game.TextBright, game.TextBright, game.Text, game.TextDisabled };
					auto tint = [&](const std::string& name, const std::string& label, Wui::WuiColor color)
					{
						const auto key = name + "." + suffix;
						const auto value = Property(resolved, key, Property(resolved, name));
						if (!value.empty()) Wui::ParseComponentColor(value, color);
						const auto box = property(key, label, Wui::FormatComponentColor(color), key + "  " +
							Wui::Tr("panel.ui_designer.game.inherit", "Remove this override and inherit the theme or default"), true);
						glm::vec4 rgba { color.R, color.G, color.B, color.A };
						if (Wui::ColorField(ctx, id(key), box, rgba, theme))
						{
							edit();
							SetLocal(*node, key, Wui::FormatComponentColor({ rgba.r, rgba.g, rgba.b, rgba.a }));
						}
					};
					tint("bg", Wui::Tr("panel.ui_designer.game.fill", "Background"), bg[state]);
					tint("border", Wui::Tr("panel.ui_designer.game.border", "Border"), edge[state]);
					tint("text", Wui::Tr("panel.ui_designer.game.text", "Text"), text[state]);
				}
			}
		}

		if (node && CanSkin(node->Type) && group("assets", Wui::Tr("panel.ui_designer.game.skin", "Skin and icon"), m_GameSkinOpen))
		{
			const bool image = node->Type == "Image";
			const auto asset = image ? Property(resolved, "texture", Property(resolved, "atlas")) : Property(resolved, "skin");
			const auto sprite = Property(resolved, "sprite");
			const auto imageId = owner + ":" + asset + ":" + sprite;
			if (m_GameAssetOwner != imageId)
			{
				m_GameAssetOwner = imageId;
				m_GameAssetInput = asset;
			}
			if (textField("skin.path", Wui::Tr("panel.ui_designer.game.image", "Image or atlas"), m_GameAssetInput,
				Wui::Tr("panel.ui_designer.game.image_tip", "Project path to an image, .wtex or .watlas. Enter to apply.")))
				SetGameAsset(*node, m_GameAssetInput);
			const auto box = row();
			if (Wui::ButtonEx(ctx, id("skin.drop"), box, Wui::Tr("panel.ui_designer.game.drop", "Drop an image or atlas here"), theme,
				true, false, Wui::Tr("panel.ui_designer.game.drop_tip", "Drag from Content Browser onto this row or the control in the canvas.")))
				SetGameAsset(*node, m_GameAssetInput);
			GameAssetTarget(ctx, host, node->Id, Intersection(box, rect), "ui-style");
			if (image)
			{
				const std::vector<std::string> icons { "heart", "shield", "bag", "star" };
				int icon = -1;
				if (!node->FindProp("texture") && !node->FindProp("atlas"))
				{
					const auto match = std::find(icons.begin(), icons.end(), sprite);
					if (match != icons.end()) icon = static_cast<int>(match - icons.begin());
				}
				auto options = icons;
				options.insert(options.begin(), Wui::Tr("panel.ui_designer.game.custom", "Custom"));
				++icon;
				if (combo("icon", Wui::Tr("panel.ui_designer.game.icon", "Theme icon"), options, icon,
					Wui::Tr("panel.ui_designer.game.icon_tip", "Use the active theme's atlas. Changing theme will also update this icon.")) &&
					icon > 0 && size_t(icon) <= icons.size())
				{
					edit();
					for (const char* key : { "texture", "atlas", "textureId" }) ClearLocal(*node, key);
					SetLocal(*node, "sprite", icons[icon - 1]);
				}
			}
			const auto atlas = IsAtlas(asset) ? TextureAtlas::GetOrLoad(asset) : nullptr;
			const auto* sub = atlas ? atlas->FindSubTexture(sprite) : nullptr;
			if (atlas && atlas->GetSubTextureCount() > 0)
			{
				std::vector<std::string> names;
				int selected = 0;
				for (const auto& item : atlas->GetAllSubTextures())
				{
					if (item.Name == sprite) selected = static_cast<int>(names.size());
					names.push_back(item.Name);
				}
				if (combo("sprite", Wui::Tr("panel.ui_designer.game.sprite", "Atlas sprite"), names, selected,
					Wui::Tr("panel.ui_designer.game.sprite_tip", "Use a named sub-image from this texture atlas.")) &&
					selected >= 0 && size_t(selected) < names.size())
				{
					edit();
					SetLocal(*node, "sprite", names[selected]);
				}
			}
			if (button("skin.reset", Wui::Tr("panel.ui_designer.game.reset_skin", "Restore inherited artwork"),
				Wui::Tr("panel.ui_designer.game.reset_skin_tip", "Remove local texture, atlas, sprite and nine-slice overrides.")))
			{
				edit();
				for (const char* key : { "skin", "texture", "atlas", "sprite", "textureId", "sliceLeft", "sliceTop",
					"sliceRight", "sliceBottom", "sourceLeft", "sourceTop", "sourceRight", "sourceBottom" }) ClearLocal(*node, key);
				m_GameAssetOwner.clear();
			}
			if (group("slice", Wui::Tr("panel.ui_designer.game.borders", "Nine-slice"), m_GameSliceOpen))
			{
				const std::string edges[] = { "Left", "Top", "Right", "Bottom" };
				const std::string labels[] = { Wui::Tr("panel.ui_designer.game.left", "Left"), Wui::Tr("panel.ui_designer.game.top", "Top"),
					Wui::Tr("panel.ui_designer.game.right", "Right"), Wui::Tr("panel.ui_designer.game.bottom", "Bottom") };
				const glm::vec4 defaults = sub ? glm::vec4(sub->Border.x, sub->Border.z, sub->Border.y, sub->Border.w) : glm::vec4(0.0f);
				for (int i = 0; i < 4; ++i)
				{
					const auto key = "slice" + edges[i];
					propNumber(key, Wui::Tr("panel.ui_designer.game.destination", "Design ") + labels[i],
						Wui::Tr("panel.ui_designer.game.dest_tip", "Target border in design units. Default from the atlas."),
						defaults[i], " du", 0, 4096, 0);
					const float sourceDefault = sub ? defaults[i] : AsNumber(Property(resolved, key), 0);
					const float max = sub ? (i % 2 ? sub->PixelRect.w : sub->PixelRect.z) : 16384.0f;
					const float opposite = AsNumber(Property(resolved, "source" + edges[(i + 2) % 4]), defaults[(i + 2) % 4]);
					propNumber("source" + edges[i], Wui::Tr("panel.ui_designer.game.source", "Source ") + labels[i],
						Wui::Tr("panel.ui_designer.game.source_tip", "Cut in source pixels. Defaults to the atlas border or design inset."),
						sourceDefault, " px", 0, std::max(0.0f, max - opposite), 0);
				}
			}
		}


		if (node && group("layout", Wui::Tr("panel.ui_designer.game.layout", "Layout and sample data"), m_GameLayoutOpen))
		{
			const auto basis = Property(resolved, "basis");
			int mode = basis.empty() ? 0 : basis == "content" ? 1 : 2;
			const auto* instance = m_Screen.Find(node->Id);
			if (combo("basis.mode", Wui::Tr("panel.ui_designer.game.basis", "Basis"),
				{ Wui::Tr("panel.ui_designer.game.auto", "Automatic"), Wui::Tr("panel.ui_designer.game.content", "Content"),
					Wui::Tr("panel.ui_designer.game.fixed", "Fixed") }, mode,
				Wui::Tr("panel.ui_designer.game.basis_tip", "Initial main-axis size in Row, Column or Flex. Automatic shares space.")))
			{
				edit();
				if (!mode) ClearLocal(*node, "basis");
				else if (mode == 1) SetLocal(*node, "basis", "content");
				else
				{
					const auto* parent = instance && instance->Parent >= 0 ? m_Screen.Nodes()[instance->Parent].Source : nullptr;
					const bool horizontal = parent && (parent->Layout.Kind == UI::UiLayoutKind::Row ||
						(parent->Layout.Kind == UI::UiLayoutKind::Flex && parent->Layout.RowMajor));
					const float extent = instance ? (horizontal ? instance->Rect.W : instance->Rect.H) : node->Anchor.Size.y;
					SetLocal(*node, "basis", Number(std::clamp(extent, 0.0f, 16384.0f)));
				}
			}
			if (mode == 2)
				propNumber("basis", Wui::Tr("panel.ui_designer.game.fixed_size", "Fixed size"),
					Wui::Tr("panel.ui_designer.game.fixed_tip", "Main-axis design units before remaining space is distributed."),
					0, " du", 0, 16384, 0);
			propNumber("grow", Wui::Tr("panel.ui_designer.game.grow", "Grow"),
				Wui::Tr("panel.ui_designer.game.grow_tip", "Share of remaining space. Defaults to 1 for automatic, 0 for fixed/content."),
				basis.empty() ? 1.0f : 0.0f, "×", 0, 32, 2);
			propToggle("allowOverlap", Wui::Tr("panel.ui_designer.game.overlap", "Allow overlap"),
				Wui::Tr("panel.ui_designer.game.overlap_tip", "Ignore intentional overlap with sibling hit areas. Default off."));
			if (node->Type == "Label")
				propToggle("wrap", Wui::Tr("panel.ui_designer.game.wrap", "Wrap text"),
					Wui::Tr("panel.ui_designer.game.wrap_tip", "Wrap text at this control's width. Default off."));
			if (node->Type == "Button" || node->Type == "Label" || node->Type == "ProgressBar" || node->Type == "Slider")
			{
				bool use = m_GameSampleActive && m_GameSampleId == node->Id;
				if (toggle("sample.active", Wui::Tr("panel.ui_designer.game.sample", "Sample data"),
					Wui::Tr("panel.ui_designer.game.sample_tip", "Preview text or values without writing to the document."), use))
				{
					m_GameSampleActive = use;
					m_GameSampleId = node->Id;
					m_GameSampleText = Property(node, node->Type == "Label" ? "text" : "label");
					m_GameSampleValue = AsNumber(Property(node, "value"), 0.65f);
					m_ScreenDirty = true;
				}
				if (use && (node->Type == "Label" || node->Type == "Button"))
				{
					const auto old = m_GameSampleText;
					textField("sample.text", Wui::Tr("panel.ui_designer.game.text", "Text"), m_GameSampleText,
						Wui::Tr("panel.ui_designer.game.sample_text", "Try a longer label"));
					if (old != m_GameSampleText) m_ScreenDirty = true;
				}
				else if (use)
				{
					const float low = AsNumber(Property(node, "min"), 0);
					const float high = std::max(low, AsNumber(Property(node, "max"), 1));
					if (number("sample.value", Wui::Tr("panel.ui_designer.game.value", "Value"),
						Wui::Tr("panel.ui_designer.game.sample_tip", "Preview text or values without writing to the document."),
						m_GameSampleValue, "", low, high, 2)) m_ScreenDirty = true;
				}
			}
		}
		if (!node) note(Wui::Tr("panel.ui_designer.game.select", "Select a control for local overrides."), theme.TextMuted);
		m_GameToolsHeight = std::max(rect.H, y - rect.Y + m_GameToolsScroll + 8);
		Wui::EndScrollArea(ctx);
	}
}
