#include "WidgetGalleryPanel_Internal.h"
#include "World/Core/Utf8.h"

#include <cstdlib>

namespace World
{

using namespace WidgetGalleryPanelDetail;

namespace WidgetGalleryPanelDetail
{

void RegisterWorkbenchNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect, const std::string& label, const std::string& value , bool enabled , bool interactive ){
			if (id == 0)
				return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			Wui::WuiAccessibility::Get().Register(node);
		}


std::string ClipText(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize){
			if (text.empty() || width <= 8.0f)
				return std::string();
			if (ctx.MeasureTextWidth(text, fontSize) <= width)
				return text;
			static const bool legacyClip = std::getenv("WLD_WUI_LEGACY_CLIP") != nullptr;
			std::string out = text;
			while (!out.empty())
			{
				if (legacyClip)
				{
					out.pop_back();
					while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
						out.pop_back();
				}
				else
				{
					World::Utf8::PopBack(out);
				}
				if (ctx.MeasureTextWidth(out + u8"\u2026", fontSize) <= width)
					break;
			}
			return out.empty() ? std::string() : out + u8"\u2026";
		}


float SafeFloat(const std::string& text, float fallback){
			try
			{
				return std::stof(text);
			}
			catch (...)
			{
				return fallback;
			}
		}


std::string FormatFloat(float value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", value);
			return buffer;
		}


std::string ToLowerAscii(std::string_view text){
			std::string out;
			out.reserve(text.size());
			for (const char ch : text)
			{
				const unsigned char byte = static_cast<unsigned char>(ch);
				out.push_back(byte < 0x80 ? static_cast<char>(std::tolower(byte)) : ch);
			}
			return out;
		}


std::string NormalizePropGroup(PropGroupEnum group){
			switch (group)
			{
			case PropGroupEnum::Style: return "Style";
			case PropGroupEnum::Layout: return "Layout";
			case PropGroupEnum::Behavior: return "Behavior";
			case PropGroupEnum::Content: return "Content";
			default: return kPropGroupGeneral;
			}
		}


int PropGroupRank(const std::string& group){
			if (group == "Content") return 0;
			if (group == "Style") return 1;
			if (group == "Layout") return 2;
			if (group == "Behavior") return 3;
			if (group == kPropGroupGeneral) return 9;
			return 5;
		}


std::string PropGroupTitle(const std::string& group){
			if (group == "Content") return Wui::Tr("workbench.props.group.content", "Content");
			if (group == "Style") return Wui::Tr("workbench.props.group.style", "Style");
			if (group == "Layout") return Wui::Tr("workbench.props.group.layout", "Layout");
			if (group == "Behavior") return Wui::Tr("workbench.props.group.behavior", "Behavior");
			if (group == kPropGroupGeneral) return Wui::Tr("workbench.props.group.general", "General");
			return group;
		}


glm::vec4 PropColorToVec4(const Wui::WuiColor& color){
			return { color.R, color.G, color.B, color.A };
		}


Wui::WuiColor PropVec4ToColor(const glm::vec4& rgba){
			return Wui::WuiColor { rgba.r, rgba.g, rgba.b, rgba.a };
		}


int PropPanelMode(){
			static const int mode = [] {
				const char* raw = std::getenv("WLD_WORKBENCH_PROPS");
				return raw == nullptr || *raw == '\0' ? 2 : std::atoi(raw);
			}();
			return mode;
		}


bool PropTimingEnabled(){
			static const bool enabled = std::getenv("WLD_WORKBENCH_TIMING") != nullptr;
			return enabled;
		}


float FontScale(float uiScale){
			return uiScale > 0.0f ? uiScale : 1.0f;
		}


Wui::WuiTheme ScaledFontTheme(const Wui::WuiTheme& theme, float scale){
			if (scale <= 0.0f || std::abs(scale - 1.0f) < 0.001f)
				return theme;
			Wui::WuiTheme out = theme;
			out.FontSizeCaption *= scale;
			out.FontSizeSmall *= scale;
			out.FontSizeBody *= scale;
			out.FontSizeTitle *= scale;
			out.FontSizeHeading *= scale;
			return out;
		}


const std::filesystem::path& WorkbenchDir(){
			static const std::filesystem::path directory =
				std::filesystem::path(std::string(WLD_OUTPUT_DIR)) / "wui-workbench";
			return directory;
		}


void EnsureWorkbenchDir(){
			std::error_code error;
			std::filesystem::create_directories(WorkbenchDir(), error);
		}


std::string JsonEscape(const std::string& text){
			std::string out;
			out.reserve(text.size() + 8);
			for (const char ch : text)
			{
				switch (ch)
				{
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				case '\r': out += "\\r"; break;
				case '\t': out += "\\t"; break;
				default:
					if (static_cast<unsigned char>(ch) < 0x20)
					{
						char buffer[8] = {};
						std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(ch));
						out += buffer;
					}
					else
					{
						out.push_back(ch);
					}
					break;
				}
			}
			return out;
		}


std::string ReadFirstLine(const std::filesystem::path& path){
			std::ifstream file(path, std::ios::binary);
			if (!file)
				return std::string();
			std::string line;
			std::getline(file, line);
			while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
				line.pop_back();
			return line;
		}


std::string ResolveGitCommit(){
			std::error_code error;
			std::filesystem::path candidate(".git");
			if (std::filesystem::is_directory(candidate, error))
			{
			}
			else if (std::filesystem::exists(candidate, error))
			{
				const std::string pointer = ReadFirstLine(candidate);
				const std::string prefix = "gitdir:";
				if (pointer.rfind(prefix, 0) != 0)
					return "unknown";
				std::string target = pointer.substr(prefix.size());
				while (!target.empty() && target.front() == ' ')
					target.erase(target.begin());
				candidate = std::filesystem::path(target);
				if (candidate.is_relative())
					candidate = std::filesystem::path(".git").parent_path() / candidate;
			}
			else
			{
				return "unknown";
			}
			const std::string head = ReadFirstLine(candidate / "HEAD");
			const std::string refPrefix = "ref:";
			if (head.rfind(refPrefix, 0) != 0)
				return head.empty() ? std::string("unknown") : head.substr(0, 12);
			std::string ref = head.substr(refPrefix.size());
			while (!ref.empty() && ref.front() == ' ')
				ref.erase(ref.begin());
			const std::string hash = ReadFirstLine(candidate / ref);
			if (!hash.empty())
				return hash.substr(0, 12);
			std::ifstream packed(candidate / "packed-refs", std::ios::binary);
			std::string line;
			while (std::getline(packed, line))
			{
				const size_t space = line.find(' ');
				if (space == std::string::npos)
					continue;
				if (line.substr(space + 1) == ref)
					return line.substr(0, std::min<size_t>(12, space));
			}
			return "unknown";
		}


std::pair<float, float> SizeNotesToSize(const std::string& notes, const std::string& componentId){
			glm::vec2 preferred { 240.0f, 120.0f };
			const bool byId = !componentId.empty() && Wui::PreferredComponentSize(componentId, preferred);
			if (!byId)
				Wui::ParsePreferredComponentSize(notes, preferred);
			float width = preferred.x;
			float height = preferred.y;
			width = std::clamp(width, kMinCanvasSize, kMaxCanvasSize);
			height = std::clamp(height, 28.0f, kMaxCanvasSize);
			return { width, height };
		}


const char* StatusText(Wui::WuiComponentStatus status){
			switch (status)
			{
			case Wui::WuiComponentStatus::Approved: return "Approved";
			case Wui::WuiComponentStatus::Deprecated: return "Deprecated";
			default: return "Draft";
			}
		}


std::string StatusLabel(Wui::WuiComponentStatus status){
			switch (status)
			{
			case Wui::WuiComponentStatus::Approved:
				return Wui::Tr("workbench.status.approved_badge", "已验收");
			case Wui::WuiComponentStatus::Deprecated:
				return Wui::Tr("workbench.status.deprecated_badge", "已废弃");
			default:
				return Wui::Tr("workbench.status.draft_badge", "草稿");
			}
		}


std::string LocalizeCategory(std::string_view category){
			std::string lower = ToLowerAscii(category);
			if (lower == "controls") return Wui::Tr("workbench.category.controls", "基础控件 (Controls)");
			if (lower == "buttons") return Wui::Tr("workbench.category.buttons", "按钮控件 (Buttons)");
			if (lower == "input") return Wui::Tr("workbench.category.input", "输入与编辑 (Input)");
			if (lower == "layout") return Wui::Tr("workbench.category.layout", "布局与容器 (Layout)");
			if (lower == "navigation") return Wui::Tr("workbench.category.navigation", "导航与标签 (Navigation)");
			if (lower == "feedback") return Wui::Tr("workbench.category.feedback", "反馈与状态 (Feedback)");
			if (lower == "overlays") return Wui::Tr("workbench.category.overlays", "弹窗与浮层 (Overlays)");
			if (lower == "typography") return Wui::Tr("workbench.category.typography", "排版与文本 (Typography)");
			if (lower == "displays") return Wui::Tr("workbench.category.displays", "展示与图表 (Displays)");
			if (lower == "vectors") return Wui::Tr("workbench.category.vectors", "向量与变换 (Vectors)");
			if (lower == "containers") return Wui::Tr("workbench.category.containers", "面板与视图 (Containers)");
			return std::string(category);
		}


std::string LocalizeState(std::string_view state){
			std::string lower = ToLowerAscii(state);
			if (lower == "default") return Wui::Tr("workbench.state.default", "默认");
			if (lower == "hover") return Wui::Tr("workbench.state.hover", "悬停");
			if (lower == "pressed") return Wui::Tr("workbench.state.pressed", "按下");
			if (lower == "focus") return Wui::Tr("workbench.state.focus", "聚焦");
			if (lower == "disabled") return Wui::Tr("workbench.state.disabled", "禁用");
			if (lower == "selected") return Wui::Tr("workbench.state.selected", "选中");
			return std::string(state);
		}


Wui::WuiColor StatusColor(Wui::WuiComponentStatus status, const Wui::WuiTheme& theme){
			switch (status)
			{
			case Wui::WuiComponentStatus::Approved: return theme.Success;
			case Wui::WuiComponentStatus::Deprecated: return theme.Danger;
			default: return theme.Warning;
			}
		}


bool DetectsFullWindowOverlay(const Wui::WuiContext& ctx, size_t from){
			const glm::vec2 viewport = ctx.ViewportSize();
			const float windowArea = std::max(1.0f, viewport.x * viewport.y);
			const std::vector<Wui::WuiDrawCommand>& overlay = ctx.OverlayCommands();
			for (size_t index = from; index < overlay.size(); ++index)
			{
				const Wui::WuiDrawCommand& command = overlay[index];
				if (command.Kind != Wui::WuiDrawKind::Rect)
					continue;
				if (command.Rect.W * command.Rect.H >= windowArea * 0.6f)
					return true;
			}
			return false;
		}

}
}
