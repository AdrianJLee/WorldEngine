#pragma once

#include "World/WUI/WuiContext.h"

namespace World::Wui
{
	// Theme mode: dark (default), light, or system.
	enum class WuiThemeMode : uint8_t
	{
		Dark = 0,
		Light = 1,
		System = 2,
	};

	// Design tokens: theme colors, metrics, and typography constants.
	struct WuiTheme
	{
		// ---- Colors: Neutral ----
		WuiColor WindowBg { 0.059f, 0.067f, 0.082f, 1.0f };      // #0F1115 Window gaps
		WuiColor PanelBg { 0.078f, 0.090f, 0.110f, 1.0f };       // #14171C
		WuiColor PanelHeader { 0.102f, 0.118f, 0.141f, 1.0f };   // #1A1E24
		WuiColor ContentBg { 0.063f, 0.075f, 0.094f, 1.0f };     // #101318 Lists and input boxes
		WuiColor HoverBg { 0.133f, 0.153f, 0.184f, 1.0f };       // #22272F
		WuiColor ActiveBg { 0.165f, 0.188f, 0.220f, 1.0f };      // #2A3038
		WuiColor Border { 0.169f, 0.192f, 0.220f, 1.0f };        // #2B3138
		WuiColor BorderStrong { 0.227f, 0.259f, 0.298f, 1.0f };  // #3A424C
		WuiColor Text { 0.843f, 0.863f, 0.890f, 1.0f };          // #D7DCE3
		WuiColor TextMuted { 0.545f, 0.584f, 0.639f, 1.0f };     // #8B95A3
		WuiColor TextDisabled { 0.353f, 0.384f, 0.427f, 1.0f };  // #5A626D
		// ---- Colors: Semantic ----
		WuiColor Accent { 0.298f, 0.553f, 1.0f, 1.0f };          // #4C8DFF
		WuiColor Success { 0.247f, 0.725f, 0.314f, 1.0f };       // #3FB950
		WuiColor Warning { 0.824f, 0.600f, 0.133f, 1.0f };       // #D29922
		WuiColor Danger { 0.973f, 0.318f, 0.286f, 1.0f };        // #F85149
		WuiColor Selection { 0.298f, 0.553f, 1.0f, 0.22f };      // Accent @22%
		WuiColor FocusRing { 0.298f, 0.553f, 1.0f, 1.0f };
		WuiColor TextBright { 1.0f, 1.0f, 1.0f, 1.0f };          // #FFFFFF Bright text highlight
		WuiColor Info { 0.22f, 0.74f, 0.97f, 1.0f };             // #38BDF8 Info and notifications
		WuiColor AxisX { 0.92f, 0.32f, 0.32f, 1.0f };            // #EB5252 X-axis indicator (red)
		WuiColor AxisY { 0.31f, 0.75f, 0.42f, 1.0f };            // #4FBF6B Y-axis indicator (green)
		WuiColor AxisZ { 0.25f, 0.53f, 0.97f, 1.0f };            // #4087F7 Z-axis indicator (blue)
		WuiColor ModalBackdrop { 0.0f, 0.0f, 0.0f, 0.65f };      // Modal window darkened backdrop
		WuiColor CardBg { 0.102f, 0.118f, 0.145f, 1.0f };        // #1A1E25 Card surfaces
		WuiColor TrackBg { 0.141f, 0.161f, 0.196f, 1.0f };       // #242932 Slider tracks and grooves
		WuiColor Transparent { 0.0f, 0.0f, 0.0f, 0.0f };         // Transparent placeholder
		// ---- Legacy / Compatibility Fields ----
		WuiColor ButtonBg { 0.133f, 0.153f, 0.184f, 1.0f };
		WuiColor ButtonHover { 0.165f, 0.188f, 0.220f, 1.0f };
		// ---- Typography & Layout Metrics ----
		float FontSizeCaption = 11.0f;
		float FontSizeSmall = 12.0f;
		float FontSizeBody = 14.0f;
		float FontSizeTitle = 15.0f;
		float FontSizeHeading = 18.0f;
		float RowHeight = 26.0f;        // Default row height (compact 22 / comfortable 30)
		float ControlHeight = 24.0f;
		float Pad = 8.0f;
		float PadSmall = 4.0f;
		float Radius = 4.0f;
		float AnimFastMs = 120.0f;
		float AnimPanelMs = 180.0f;
	};

	// Active theme and mode. WLD_UI_THEME=dark|light|system overrides default (dark).
	WLD_API const WuiTheme& CurrentTheme();
	// Resolves theme mode to active WuiTheme.
	WLD_API WuiTheme ResolveTheme(WuiThemeMode mode);
	WLD_API void SetThemeMode(WuiThemeMode mode);
	WLD_API WuiThemeMode GetThemeMode();
	// Incremented whenever theme changes; hosts check this to refresh cached themes.
	WLD_API uint32_t ThemeGeneration();
	WLD_API bool IsDarkTheme();

	WLD_API void Panel(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiTheme& theme);
	WLD_API void Label(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const WuiColor& color, float fontSize);
	// 标签列的默认宽度预算(设计单位)。旧调用点(不传 width)按它裁剪,而不是让文字压到
	// 右侧控件上;面板有更精确的列宽时显式传 width。
	// 150 = 现有面板最紧的标签列(SettingsPanel 的控件列在 x+170,标签列到 164)+ 余量。
	inline constexpr float LabelDefaultWidth = 150.0f;
	// P4-UX1 术语对照:主文案后追加英文术语(Caption + 次要色)。用于中文界面下的有歧义条目;
	// 英文界面传空 term 即可。P4-UX5 起显式裁剪,VEC-H5 起**主名优先**:
	// 超出 width(设计单位,= 标签列宽)时按优先级降级 —— ① 主名完整 + 术语吃剩余宽度(超宽先缩略、
	// 放不下就不画术语);② 主名自己都放不下时才缩略主名(EllipsizeToWidth 语义),规格与
	// 调用方无障碍标签无必然关系 —— 只影响本行绘制文本。
	// width 省略时用 LabelDefaultWidth;传 0 = 不做宽度裁剪(仅按自身文本绘制)。
	WLD_API void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term,
		const WuiColor& color, float fontSize, const WuiTheme& theme, float width);
	// 兼容重载:旧调用点(Editor 侧 12 处)语义不变,内部按 LabelDefaultWidth 裁剪。
	WLD_API void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term,
		const WuiColor& color, float fontSize, const WuiTheme& theme);

	// M4-TEX-P7 中间省略(文本进不了可用宽度时的**绘制期**裁剪口径;与编辑器侧
	// MaterialEditorPanel::EllipsizeMiddleToWidth 同款做法,内核侧由 Combo / SearchableCombo 复用这一份):
	//  - 装得下 ⇒ **原样返回**(调用方的绘制命令逐字段不变,不引入新命令);
	//  - 超宽   ⇒ 保留最长的头(目录前缀)+ '…' + 尾部,从"尾部只留 1 个码点"起按需放宽尾部,
	//             按 UTF-8 码点边界切(不会把多字节字符切一半);连一个码点都放不下时返回 "…";
	//  - 只裁"要画的这一条文本":选项字符串、无障碍 value/label、控件返回值都由调用方保持完整,
	//    搜索/读屏/回显读的仍是原串。
	// width <= 0 或空文本 ⇒ 空串(没有可画的空间)。
	WLD_API std::string EllipsizeMiddleToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize);

	// P4-UX4 悬停提示(用户 2026-09-20:"鼠标悬停在一个设置里的选项是不是得有介绍"):
	//  - `Tooltip(ctx, hoverRect, text)`:鼠标在该矩形内时登记文本(后登记覆盖先登记);
	//  - `DrawTooltip(ctx, theme)`:宿主在**画完所有面板之后**调用一次,画到 overlay 层
	//    (不受面板裁剪、永远在最上层);文本支持 '\n' 与按宽度自动换行。
	// 文案约定(见 skill engine-ui-patterns):名称 + 一句用途 + 默认值/范围 + 生效时机 + 禁用原因。
	WLD_API void Tooltip(WuiContext& ctx, const WuiRect& hoverRect, const std::string& text);
	WLD_API void DrawTooltip(WuiContext& ctx, const WuiTheme& theme);
	// P4-UX6 焦点环:id 是当前焦点控件时画"圆角细描边 + 外发光"(颜色基色 = theme.FocusRing)。
	// 控件在**自身绘制末尾**调用;环走 overlay 命令层(与 tooltip 同一机制),因此后画的兄弟控件
	// 不会盖住它。没有焦点时什么都不画。
	// MAT-UI3a(用户 2026-09-25:「这个聚焦选中能否按照人类美学重新设计下」)把口径从"1.5px 不透明
	// 硬描边"改成两笔,两条都取基色并按**低透明度**画(圆角收敛到控件自身的 theme.Radius):
	//   ① 主环  = rect 本身、1.25px、圆角 theme.Radius、alpha × 0.72(清晰但不再是荧光框);
	//   ② 外发光 = rect 外扩 1.5px、2.5px、圆角 theme.Radius + 2.5、alpha × 0.16(只加"氛围",
	//      不改变控件几何,也不动命中/布局)。
	// 可辨识性:主环 alpha ≥ 0.7 且仍是实心细线,键盘焦点在任何主题底色上都读得出来;两条都不改
	// 控件自身的矩形/a11y 节点。ringColor 非空 = 用它当基色(P1.5:per-state 的 border.focus 覆盖)。
	WLD_API void DrawFocusRing(WuiContext& ctx, const WuiRect& rect, WuiId id, const WuiTheme& theme,
		const WuiColor* ringColor = nullptr);

	// ---- WUI-P1.5:Button 的样式结构(库默认 → 实例覆盖)----
	// 每个槽都有"未设置"哨兵(false / <0 / 空 optional):未设置 = 回退到**主题令牌或旧硬编码口径**,
	// 因此不传 style(既有调用点)与传"没覆盖任何槽"的 style 产生的命令流**逐字节相同**。
	// 状态归属:Normal/Hover/Pressed/Focused 由控件按真实输入与焦点判定;Disabled 由调用方声明
	// (与 showcase 既有"主题禁用令牌"路径同源,行为不变)。
	struct WuiButtonStateColors
	{
		std::optional<WuiColor> Bg;      // 填充
		std::optional<WuiColor> Border;  // 描边;Focused 槽的 Border = 焦点环颜色
		std::optional<WuiColor> Text;    // 文字
	};

	struct WuiButtonStyle
	{
		// 槽顺序 = 登记属性名的状态后缀顺序(default/hover/pressed/disabled/focus),
		// 见 WuiComponentRegistry.cpp 的 kButtonStateSuffix。
		enum class State : uint8_t { Normal = 0, Hover = 1, Pressed = 2, Disabled = 3, Focused = 4 };
		static constexpr size_t StateCount = 5;

		float FontSize = -1.0f;    // Style 组;<0 = 旧口径 15(设计单位)
		float PaddingX = -1.0f;    // Style 组;文字左内边距,<0 = 旧口径 8
		bool Bold = false;         // Style 组
		std::array<WuiButtonStateColors, StateCount> Colors {};   // Style 组:5 态 × bg/border/text
		bool Disabled = false;     // Behavior 组:按禁用态绘制(行为开关仍归调用方/ButtonEx)
	};

	// ---- WUI-P1.5a2:两面共用的 style 解析(只有这一份实现)----
	// 保留模式 `Wui::WuiButton`(WuiWidget.h/.cpp)与立即模式 `Wui::Button` 都走
	// `ResolveButtonStyle`:"状态优先级 / 5×3 槽的覆盖判据 / 未设置哨兵(字号<=0、内边距<0、空 optional)
	// / Focused 槽 Border 兼作焦点环颜色"都只写在这里。
	// fallback* = 未覆盖槽该用的**历史口径**,由两面各自传入(立即模式传主题令牌,保留模式传它自己的旧口径)
	// ⇒ 没人覆盖任何槽时,两面的命令流与改动前逐字节相同。
	struct WuiButtonResolvedStyle
	{
		WuiButtonStyle::State State = WuiButtonStyle::State::Normal;
		WuiColor Bg {};                 // 填充
		WuiColor Border {};             // 描边
		WuiColor Text {};               // 文字
		WuiColor FocusRing {};          // 焦点环(Focused 槽的 Border 覆盖优先)
		// "*Covered" = 该槽有显式覆盖。保留模式用它决定"默认态该不该冒出一条描边"
		// (旧口径只在悬停/按下/聚焦时描边,但显式覆盖的 border 必须看得见)。
		bool BgCovered = false;
		bool BorderCovered = false;
		bool TextCovered = false;
		bool FocusRingCovered = false;
		float PaddingX = 8.0f;          // 未覆盖 = 8(旧口径)
		float FontSize = 15.0f;         // 未覆盖 = 15(旧口径)
		bool Bold = false;
	};

	WLD_API WuiButtonResolvedStyle ResolveButtonStyle(const WuiButtonStyle* style, bool disabled, bool pressed,
		bool hovered, bool focused, const WuiColor& fallbackBg, const WuiColor& fallbackBorder,
		const WuiColor& fallbackText, const WuiColor& fallbackFocusRing);

	// style = nullptr(默认)= 既有行为:主题令牌 + 硬编码 8px/15px。
	WLD_API bool Button(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme,
		const WuiButtonStyle* style = nullptr);
	WLD_API bool Toggle(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);
	// P4-UX6 单行标签条:每个标签等分 rect.W,活跃标签 = ActiveBg 填充 + 底部 2px Accent 下划线;
	// 每个标签登记无障碍节点 kind="tab"、value=(active==i),可被 ui.invoke 点击。
	// 返回值 = 本帧选中项是否变化;中键点击某个标签把它的下标写进 *closeRequested(可选),
	// 控件**不自行关闭**(由调用方决定:关面板 / 提示未保存 / 忽略)。
	WLD_API bool TabBar(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& tabs,
		int& active, const WuiTheme& theme, int* closeRequested = nullptr);
	// P4-UX6 分段按钮(用法约定 2–4 项,代码对任意数量都按等分处理,空表直接返回 false):
	// 同一圆角外壳内等分,选中项 ActiveBg + Accent 文本。无障碍节点 kind="segmented"(组,value=下标)
	// + 子项 kind="segmented-option"(value=(selected==i))。返回值 = 选中项是否变化。
	WLD_API bool Segmented(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options,
		int& selected, const WuiTheme& theme);
	// 值驱动的勾选框(供 Inspector 等绑定外部状态):状态写回 value;
	// 返回值 = 本帧是否被点击改值(与 Combo/DragInt/DragFloat 同约定)。
	WLD_API bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, const WuiTheme& theme);
	// 同上,带英文术语对照(中文界面下显示 "垂直同步  Vertical Sync")。
	WLD_API bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::string& term,
		bool& value, const WuiTheme& theme);
	// P4-UX6 多选行的三态勾选:mixed=true 画水平短横(—)而不是勾;点击后按"全部选中"处理
	// (mixed 是按值传入的,本控件内部按 mixed=false、value=true 绘制并返回 true,由调用方把 value
	// 写给它管辖的多个对象)。无障碍节点 value = "mixed" / "true" / "false",kind 与 Checkbox 相同。
	WLD_API bool CheckboxMixed(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		bool& value, bool mixed, const WuiTheme& theme);
	WLD_API void SliderFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme);
	// 数值编辑:点击进入文本输入,按住左右拖动微调;Enter 提交,Escape 取消。
	WLD_API bool DragFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float speed, float min, float max, const WuiTheme& theme);
	WLD_API bool DragInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme);

	// ---- P4-U24:数值控件族(值常显 + 可输入 + 固定占位恢复默认) ----
	// **分类规则(硬口径;面板按字段语义选控件,不要逐字段特判)**:
	//   · DragBarFloat  = 感知型归一化区间(0..1 比例、角度、强度、透明度、平铺系数等
	//                      "用拖动找手感"的值):进度条 + 右侧**固定宽度**数值区(右对齐);
	//                      拖条体 = 按像素比例改值,单击值区 = 文本输入,↑/↓(←/→)= 1% 值域步进。
	//                      MAT-UI3a:值区进入文本编辑后,按**条体**必须立刻开始拖动 —— 先走 Enter
	//                      的同一条提交路径(非法文本仍保留原值 + 红框,退出编辑),再把这帧当条体
	//                      按下处理;不再要求用户先点别处退出编辑(用户原话:「在点击右侧值后左侧
	//                      滑条没法滑动了」)。按值区 / 控件外仍沿用旧口径(值区 = 继续编辑;外部 = 提交)。
	//   · NumberFieldInt = 计数/索引/ID/大范围整数(UV 通道、MeshIndex、材质索引、上限值…):
	//                      数字输入框(可带单位后缀与步进箭头),不做"拖出大整数"的拖动。
	//   · StepperInt    = 小范围整数(1..16 的枚举式数量,如平铺次数、细分级别):[−] 值 [+];
	//                      值区同样可键入。
	//   · DragFloat/DragInt = 既有通用数值字段(自由拖动微调):保留原语义;U24 起同样支持
	//                      ↑/↓ 步进与非法输入的可读反馈。新代码按上面三类选型。
	struct WuiNumberStyle
	{
		const char* Unit = "";     // 单位后缀(° / px / ch / × …);空 = 无单位
		float ValueWidth = 56.0f;  // DragBar 右侧值区固定宽度(设计单位,最小 40)
		int Decimals = 3;          // 显示/编辑小数位;-1 = 自动(去尾零)
		bool Steppers = false;     // NumberField 是否画 [−]/[+] 步进箭头(StepperInt 恒为真)
	};
	WLD_API bool DragBarFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value,
		float min, float max, const WuiTheme& theme, const WuiNumberStyle& style = {});
	WLD_API bool NumberFieldInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value,
		int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style = {});
	WLD_API bool StepperInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int& value, int min, int max,
		const WuiTheme& theme, const WuiNumberStyle& style = {});
	// **固定占位"恢复默认"**:调用方按行高**恒定预留** rect(例如 24×24 命中位;VEC-H7 起可见底板
	//   = 20×20 居中在里面,设计口径的"20×20 图标按钮");偏离默认(modified=true)时高亮可点,
	//   等于默认时同尺寸弱化/禁用 —— 控件自身不读写任何布局,因此"点恢复默认前/后行矩形逐像素相同"。
	//   VEC-H7 四态:default(ButtonBg 底 + Border 描边 + Text 字形,**常态就可见**,不靠 hover)/
	//   hover(ButtonHover 底 + Accent 描边 + Accent 字形)/ pressed(Selection 底 + Accent 描边)/
	//   disabled(PanelBg 底 + Border 描边 + TextDisabled 字形,理由进 tooltip)。字形 = 自画回旋箭头,
	//   弧线 + 箭头随底板等比缩放,线宽 ≥ 1px(1x / 1.25x 缩放都不糊)。
	//   **绘制顺序契约**:调用方必须先画行/容器底色再调本控件(否则行悬停底色会盖掉按钮 —— VEC-H7 的真因)。
	//   返回值 = 本帧被点击或键盘激活(modified=false 恒 false,调用方据此写回默认值)。
	//   无障碍:kind="button"(与行内 `-`/`+`、分组头同一契约)、value="modified"/"default"、
	//   enabled/interactive 跟随 modified、tooltip 进节点 Tooltip(禁用态 = 那条理由)。
	WLD_API bool ResetDefaultButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool modified,
		const WuiTheme& theme, const std::string& label = std::string(),
		const std::string& tooltip = std::string());

	// ---- VEC-H6:"在脚本编辑器里打开"图标按钮(纯图标;按钮文字搬进悬停提示)----
	//
	// 用户口径(2026-09-27):「Lua 脚本组件中的"在编辑器里打开"能不能换成一个图标,然后把文字放到悬浮提示里。
	// 图标你可以想办法绘制。」图标 = **矢量 `</>`**(两段折线尖括号 + 一道斜线),与 ResetDefaultButton
	// 同一套"控件自己画线"的实现 —— 不依赖图标字体里有没有对应字形,也不依赖外部纹理,任何主题/缩放
	// 下都画得出来(与引擎既有 `.wtex` 图标并行:这条是纯绘制路径)。
	//  · 状态:default(ButtonBg)/ hover(ButtonHover + 手型)/ pressed(ActiveBg)/ disabled(PanelBg +
	//    TextDisabled,理由进 tooltip);enabled=false 时节点仍在(Enabled/Interactive=false)但不进
	//    焦点表,与 RowActionButton 的"灰按钮不能没有理由"同一条口径;
	//  · 无障碍:kind="button"、label=语义文案(图标按钮没有可见文字,读屏/脚本靠它)、
	//    value/tooltip=悬停说明;启用态进焦点表,Tab 可达、Enter/Space 激活。
	// 返回值 = 本帧被点击/键盘激活(enabled=false 恒 false)。
	WLD_API bool OpenInEditorButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const WuiTheme& theme,
		bool enabled = true, const std::string& label = std::string(),
		const std::string& tooltip = std::string());

	// ---- VEC-H2:属性面板三件结构库件(属性行 / 折叠分组头 / 集合行 + 集合动作按钮) ----
	//
	// 背景(用户 2026-09-27:「属性这里的 UI 我不是很满意,而且没进控件库」):属性面板的行语义
	// (标签列 + 值列 + 悬停说明 + 行尾复位/删除)此前是面板自己组装的 —— 每行用什么字号、
	// 标签列多宽、动作列在哪、禁用怎么写理由,都散在 PropertiesPanel.cpp 里。这一族把
	// "一行属性长什么样、怎么被点" 收进库,面板只负责:① 决定行数据 ② 把字段控件画进返回的
	// FieldRect ③ 按返回值改自己的状态。
	//
	// Standard property inspector layout standards:
	// 与 worldengine-editor-ui 的令牌和 4px 栅格一致):
	//  · 行高 = kPropertyRowHeight(24,4px 栅格);行尾动作列固定 24 宽、与行同高,位置不随行状态变化
	//    (改前/改后行矩形逐像素相同 —— 与 ResetDefaultButton 的"固定占位"同一约定);
	//  · 标签列宽 = min(140, 行宽 × 0.45)(PropertyRowLabelWidth;同一面板传同一值 ⇒ 竖向对齐),
	//    标签文字自 +8 起画(左 4px 留"已修改"圆点),到字段列前留 4px;
	//  · 标签左对齐、值列右对齐;数字字段的数值由控件自己右对齐;
	//  · 状态齐四态:default / hover(行底 theme.HoverBg)/ focus(控件自己的焦点环)/
	//    disabled(theme.TextDisabled + 理由进 a11y Tooltip 与悬停提示);
	//  · 悬停说明(Tooltip)与无障碍节点的 Tooltip 同源:只靠悬停能看到的信息,脚本/读屏必须也拿得到;
	//  · 无障碍 id 由调用方给(面板的稳定 id 契约不变),节点 kind/value/label/enabled 由调用方声明;
	//  · 行内不再出现手写颜色/字号:全部读调用方传入的 WuiTheme。

	// 属性行(叶子行):标签列 + 值列 + 悬停说明 + 可选行尾"恢复默认"(内容 / 样式 / 行为三组之外无附加结构)。
	struct PropertyRowDesc
	{
		// 显示文案(已本地化;不含英文术语)。空 = 只画值列(纯值行)。
		std::string Label;
	std::string Term;              // 英文术语对照(中文界面用;走 LabelWithTerm 的裁剪口径)
	std::string Tooltip;           // 悬停说明;禁用行这里是禁用理由(第二通道同源)
		// 无障碍节点(节点 id = PropertyRow 的 id 参数;与面板既有 id 契约逐字节一致)。
		const char* A11yKind = "label";
		std::string A11yLabel;         // 空 = 用 Label
		std::string A11yValue;
		bool A11yEnabled = true;       // 节点 Enabled/Interactive(交互字段的标签节点可为 false)
		bool Enabled = true;           // 视觉/交互可用性:false = 弱化 + 不响应 + 提示给理由
		bool Modified = false;         // 行首 4px 强调圆点(该值已偏离默认;只影响观感)
		// 只读行:把值文本画在行内(「标签: 值」),不占字段列。InlineValue=true 时用 InlineValueText。
		bool InlineValue = false;
		std::string InlineValueText;
		float LabelWidth = 0.0f;       // 0 = PropertyRowLabelWidth(row);同一面板传同一值以对齐
		// M50:字段向右的**额外**预留(设计单位)。用途:行的值列里放的是自带尾随控件的库件
		// (如 `WuiTexturePicker` 的「定位」按钮)时,字段必须再让出那一段,否则它会与行尾的 ↺
		// 贴在一起甚至叠上(实测)。预留与 ShowReset 的预留**叠加**,不做"取最大"。
		float TrailingReserve = 0.0f;
		float FieldHeight = 0.0f;      // 0 = kPropertyFieldHeight(20);向量这类多行控件传实际高度
		// ---- VEC-H4:层级与"值不可用" ----
		// LabelIndent = 只挪**标签文字**的缩进(px;嵌套结构每层 12,见 §规则 2)。
		// 行矩形与值列矩形不变 ⇒ 同一面板里所有行的值列仍然竖向对齐(缩进只表达层级,不挪列)。
		// 缩进 > 0 时库件在缩进原点画 1px theme.Border 竖直导线(树导线),让层级不只靠留白。
		float LabelIndent = 0.0f;
		// FieldPlaceholder = 值列里的占位文本(如多选/多值不同的 "—"、空集合的提示)。
		// 非空时库件在值列画它(theme.TextMuted;Enabled=false 时 theme.TextDisabled),
		// 调用方不再为该状态画字段控件。无障碍 value 仍以 A11yValue 为准(契约由调用方声明)。
		std::string FieldPlaceholder;
		// 行尾"恢复默认"(复用 ResetDefaultButton;固定占位,两态同矩形)。VEC-H7 起按钮自己登记
		// 完整的 a11y(kind=button + label/value/enabled/tooltip),行库件不再补登记。
		WuiId ResetId = 0;             // 调用方按自己的 id 契约算(如 HashId(行 id 文本 + ".reset"))
		bool ShowReset = false;
		bool ResetEnabled = false;
		// VEC-H6(2026-09-27 用户口径「恢复原值的功能能否在检测不一致时才展示」):当前值是否偏离该行
		// 脚本声明的默认值。false = **不画 ↺、也不登记节点**(不是禁用态),但 ShowReset 的固定占位
		// 照旧 —— 动作列矩形与 true 时逐像素相同,值与默认一致/不一致不会让行布局跳动。
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
	};

	struct PropertyRowResult
	{
	WuiRect FieldRect {};          // 值列矩形(调用方把字段控件画在这里)
		WuiRect ResetRect {};
		bool ResetClicked = false;
	};

	// 属性行的默认标签列宽(同一面板传同一值 ⇒ 标签列对齐;见文件末尾设计口径)。
	WLD_API float PropertyRowLabelWidth(const WuiRect& row);
	// 属性行的标准行高(24,4px 栅格):面板用它排 y,不再自己写 22。
	WLD_API float PropertyRowHeight();
	// 只算不画:值列/复位列矩形(面板要先知道字段宽度才能决定行高,例如向量行 2×2 要两行)。
	struct PropertyRowLayout
	{
		WuiRect Field {};
		WuiRect Reset {};
		float LabelWidth = 0.0f;
	};
	// M50:`trailingReserve` = 值列里的库件自带尾随控件(如纹理选择器的「定位」)所需的额外宽度;
	// 与 `showReset` 的预留**叠加**。默认 0 = 与引入前逐像素一致。
	WLD_API PropertyRowLayout MeasurePropertyRow(const WuiRect& row, float labelWidth, bool showReset,
		float trailingReserve = 0.0f);
	// 属性行。返回值 = 本帧行尾"恢复默认"是否被点击;值列矩形在 result.FieldRect。
	WLD_API PropertyRowResult PropertyRow(WuiContext& ctx, WuiId id, const WuiRect& row,
		const PropertyRowDesc& desc, const WuiTheme& theme);

	// 折叠分组头(可折叠行):展开标记 + 标签 + 可选行尾动作(复位 / 删除)+ 悬停说明。
	// 交互:整行点击(或焦点上 Enter/Space)切换 open;行尾动作各有自己的命中区(点动作不会折叠)。
	// 无障碍:节点 kind="button"、value="open"/"closed"、label=A11yLabel、focused 跟随焦点,进焦点表。
	struct PropertyGroupHeaderDesc
	{
		std::string Label;
		std::string Term;
		std::string Tooltip;
	std::string Trailing;          // 右侧计数/摘要文本(可选,如 "(3)")
		std::string A11yLabel;
	std::string A11yValue;         // 覆盖 value(默认 "open"/"closed")
		bool Open = false;
		bool Enabled = true;
		bool Modified = false;
		// 标签列宽;0 = 用满"行宽 − 动作列 − 计数文本"(分区头没有值列 —— VEC-H5:
		// 长组件名 + 英文术语对照不能被 140 的属性行上限截掉)。
		float LabelWidth = 0.0f;
		float ToggleWidth = -1.0f;     // 折叠命中区宽;<0 = 整行减去动作列
		float LabelIndent = 0.0f;      // 标签文字缩进(见 PropertyRowDesc::LabelIndent)
		WuiId ResetId = 0;
		bool ShowReset = false;
		bool ResetEnabled = false;
		// VEC-H6:集合里是否**有任一元素/键值/形状**偏离脚本声明的默认(false = 不画 ↺、不登记
		// 节点;占位槽照旧 —— 同 PropertyRowDesc::ResetModified 的布局口径)。
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
		WuiId RemoveId = 0;
		bool ShowRemove = false;
		bool RemoveEnabled = true;
		std::string RemoveLabel;
		std::string RemoveTooltip;
	};

	struct PropertyGroupHeaderResult
	{
		bool Toggled = false;
		bool ResetClicked = false;
		bool RemoveClicked = false;
		WuiRect ResetRect {};
		WuiRect RemoveRect {};
	};

	WLD_API PropertyGroupHeaderResult PropertyGroupHeader(WuiContext& ctx, WuiId id, const WuiRect& row,
		const PropertyGroupHeaderDesc& desc, const WuiTheme& theme);

	// 集合行(数组元素 / 映射键值行):标签列(= 下标 / 键)+ 值列 + 行尾动作(- 删除;可选 + 追加)。
	// ActionsOutside=true 时动作列画在**行矩形右侧的预留槽**里(属性面板集合元素的既有几何;
	// 行矩形由调用方按槽宽收窄),false 时动作列占行内尾部。
	struct CollectionRowDesc
	{
		std::string Label;
		std::string Term;
		std::string Tooltip;
		const char* A11yKind = "label";
		std::string A11yLabel;
		std::string A11yValue;
		bool A11yEnabled = true;
		bool Enabled = true;
		bool Modified = false;
		float LabelWidth = 0.0f;
		float Indent = 0.0f;           // 元素行相对父行的缩进(0 = 与父行同列)
		float LabelIndent = 0.0f;      // 标签文字缩进(与 PropertyRowDesc 同一口径;与 Indent 叠加)
		float FieldHeight = 0.0f;      // 0 = kPropertyFieldHeight(20);向量这类多行控件传实际高度
		// 值列占位文本(与 PropertyRowDesc::FieldPlaceholder 同一语义:多值/值不可用的 "—")。
		std::string FieldPlaceholder;
		bool ActionsOutside = false;
		// 行尾 `↺`(单项复位;元素/键值行同一条库件路径,固定占位、两态同矩形)。
		WuiId ResetId = 0;
		bool ShowReset = false;
		bool ResetEnabled = false;
		// VEC-H6:该元素/键值行是否偏离脚本默认值(false = 不画 ↺、不登记节点;占位槽照旧 —— 同
		// PropertyRowDesc::ResetModified 的布局口径)。
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
		WuiId RemoveId = 0;
		bool ShowRemove = false;
		bool RemoveEnabled = true;
		std::string RemoveTooltip;
		WuiId AddId = 0;
		bool ShowAdd = false;
		bool AddEnabled = true;
		std::string AddTooltip;
	};

	struct CollectionRowResult
	{
		WuiRect FieldRect {};
		WuiRect ResetRect {};
		WuiRect RemoveRect {};
		WuiRect AddRect {};
		bool ResetClicked = false;
		bool RemoveClicked = false;
		bool AddClicked = false;
	};

	WLD_API CollectionRowResult CollectionRow(WuiContext& ctx, WuiId id, const WuiRect& row,
		const CollectionRowDesc& desc, const WuiTheme& theme);

	// 集合动作按钮(行尾 `-` / `+` 的方按钮):与其它库按钮同一套状态与"禁用给理由"口径。
	// 无障碍:kind="button"、label=glyph、value/tooltip=tooltip、enabled 跟随;danger = 破坏性(悬停变红)。
	WLD_API bool CollectionActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& glyph, const std::string& tooltip, bool enabled, const WuiTheme& theme,
		bool danger = true);

	// 集合行"行外动作列"的总宽度(= 动作按钮宽 + 与行的间隙)。面板按它收窄子行矩形,
	// 与 CollectionRow/CollectionActionButton 的落点共用一个事实源(4px 栅格)。
	WLD_API float CollectionActionColumnWidth();

	// 带禁用态 + 理由的紧凑动作按钮(面板实例条 / 脚本按钮的库化入口:文字左对齐、行高按下小字号)。
	// 与 ButtonEx 的差别只在排版:ButtonEx 是"标准按钮"(大字号),ActionButton 是"工具条按钮"。
	WLD_API bool ActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled = true, const std::string& tooltip = std::string(),
		bool danger = false);

	// 文本输入:UTF-8 追加/退格;回车提交返回 true,Escape 失焦。
	// P4-U5a(2026-09-21):无障碍补充信息。**为什么要显式传**:占位提示是各面板自己画的 Label,
	// 读屏/脚本读不到 —— 实测 search 框的节点 label/value 双空(用户口径:两者不能同时为空)。
	// Label = 控件名(如 "Search assets");Placeholder = 空输入时当作 value 的占位文案(与画进框里的同一句)。
	struct TextFieldA11y
	{
		std::string Label;
		std::string Placeholder;
	};
	WLD_API bool TextField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme,
		bool* cancelledOut = nullptr, const TextFieldA11y* a11y = nullptr);
	// P4-UX6 带行内错误的文本字段:error 非空时描边用 theme.Danger,并在控件下方画一行 Caption
	// 字号的 Danger 说明(调用方负责给这一行留高度;文案超宽按省略号裁剪)。
	// 返回值与 TextField 相同(回车提交)。无障碍节点 value 追加 " error=<文本>"。
	WLD_API bool TextFieldEx(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer,
		const WuiTheme& theme, const std::string& error, const TextFieldA11y* a11y = nullptr);
	WLD_API void Image(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv, const WuiTheme& theme);

	// ---- P1c-LIB2:渐变填充 / 禁用态按钮(面板缺件 → 库件) ----

	// 即时渐变填充:**一条** WuiDrawKind::Gradient 命令,矩形逐字段透传(不裁剪、不圆角、不做
	// 任何几何改写 —— 需要裁剪由调用方套 ClipScope)。四个角颜色顺序 = TL → TR → BR → BL,
	// 与 WuiDrawCommand::Corners 的固定顺序一致;把这四项写成面板手写的
	// `{Gradient, rect, Corners={…}}` 就是同一条命令(逐字段等价)。
	WLD_API void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& topLeft, const WuiColor& topRight,
		const WuiColor& bottomRight, const WuiColor& bottomLeft);
	// 双色便捷版:vertical=true(默认)= 上→下,false = 左→右;等价于把 from/to 复制到相应两角。
	WLD_API void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& from, const WuiColor& to,
		bool vertical = true);

	// ---- P1c-LIB3:即时线段原语(屏幕空间"投影线段"四边形 → 库件) ----

	// 即时线段:两个屏幕端点之间的线段 = **一条** WuiDrawKind::Quad 命令(2D 管线逐顶点颜色,
	// 不需要新的绘制类型)。口径与 ViewportPanel::PushProjectedSegment 的末段逐字段相同
	// (所以面板可以原地迁走,像素零差):
	//  · 端点 = 传入的 from/to **原样使用**(不投影、不裁剪、不夹取、不排序)——"这一段在图里
	//    怎么裁、怎么投影"是调用方的事,库件只负责"把两个屏幕点画成一条带";
	//  · 方向 d = to - from;|d| < 0.5 视为退化 —— **不产出任何命令**(与面板同一阈值);
	//  · 法线 n = (-d.y, d.x)/|d|(屏幕坐标 y 向下时的左侧垂线),偏移 = n * (thickness * 0.5);
	//  · 顶点顺序 = { from+偏移, to+偏移, to-偏移, from-偏移 },与 WuiDrawCommand::Vertices 顺序一致;
	//  · thickness 不钳制、不做最小线宽兜底:<=0 时得到零面积四边形(与面板手写同样的退化结果);
	//  · 命令只设 Kind/Color/Vertices,其余字段保持 WuiDrawCommand 默认值(与面板默认构造一致)。
	// 需要裁剪(如视口外不越界)由调用方套 Wui::ClipScope。
	WLD_API void LineSegment(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to, const WuiColor& color,
		float thickness = 1.0f);
	WLD_API void ConvexQuad(WuiContext& ctx, const std::array<glm::vec2, 4>& vertices, const WuiColor& color);

	// 带禁用态 + 理由的按钮(材质/内容浏览器面板里 ActionButton / ModalActionButton 的库化入口)。
	// 与 Button 的差别只在"可选主按钮配色 + 明确的可用性":
	//  · enabled=false:同尺寸弱化绘制(填充 theme.PanelBg、描边 theme.Border、文字 theme.TextDisabled),
	//    不响应点击/键盘;无障碍节点仍登记(**Enabled=false**、Interactive=true),
	//    Value/Tooltip = tooltip —— 灰按钮不能没有理由("为什么不可用"这句话就是 tooltip 参数);
	//  · P1c-LIB3 裁决:enabled=false **不进 Tab 焦点链** —— 不登记进焦点表(同时不画焦点环),
	//    Tab/Shift+Tab 扫不到、程序化 SetFocus 下一帧也会被"消失即失焦"清掉;启用态与 Button 同一条登记路径。
	//  · primary=true(启用态)= Accent 填充 + theme.WindowBg 文字;
	//  · 启用态悬停 = ButtonHover 填充 + Accent 描边 + Hand 光标;tooltip 非空时悬停登记提示;
	//  · 键盘与 Button 同口径:焦点在它上面时 Enter/Space = 激活一次。
	// 返回 true = 本帧被点击/键盘激活(enabled=false 恒 false)。
	// 按钮**文字色调**(2026-10-09,输入映射面板重设计):一行里要能一眼分开
	// "已经存在的值"(键位胶囊、属性字段 —— 填充底 + 常规文字)与"可以点的操作入口"
	// ("+ Key" / "+ Mapping" / "Add" —— 无填充 + 强调色文字)。色调只改文字/填充/描边;
	// 点击、键盘激活、焦点链、无障碍登记与 Default 完全同一条路径(不是另一类控件)。
	enum class ButtonTone : uint8_t
	{
		Default = 0,   // 常规按钮:ButtonBg 填充 + Text 文字(primary = Accent 填充 + WindowBg 文字)
		Action,        // 新增/动作入口:无填充(透出所在行底色)+ Accent 文字,悬停才浮出底色并描边
		Muted          // 次要入口(行内 ×):无填充 + TextMuted 文字,悬停浮出底色、文字转常规
	};

	WLD_API bool ButtonEx(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled = true, bool primary = false,
		const std::string& tooltip = std::string(), ButtonTone tone = ButtonTone::Default);

	// 下拉触发器(P4-UX1:只画当前值,label 只进无障碍节点)。契约(CPPT-5,2026-09-28):
	//  · `selected < 0` = 无选中;`selected >= options.size()`(陈旧下标)同样按无选中处理。
	//    **控件不得越界索引 options**:a11y value 与绘制文本共用一次受保护的当前值计算,
	//    越界 / 空选项时当前值为空串(绘制为空,不崩、不抛)。
	//  · 控件**不改写**调用方的 `selected`,除非用户在新弹层里点选了条目(此时才写回该项下标)。
	//  · 返回值 = 本帧是否因用户选择而改值(true = selected 已写为新下标;越界态本身不改值)。
	//  · `displayText`(M19a,可选):非空时**触发器只画这条文案**(如 Add 入口的固定标题),
	//    空串 = 今天的 options[selected];a11y value / 弹层选项 / 返回值与写回都不受影响。
	WLD_API bool Combo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText = std::string(), bool showAssetIcons = false);
	// 可搜索下拉(资源选择用):点击/输入展开带输入框的弹层,按子串过滤选项,
	// 滚轮滚动结果列表,回车选中第一个匹配项。返回 true 表示本帧选了新值(写入 selected)。
	// M19a:与 Combo 同一条 `displayText` 口径(闭合态触发器的显示文案;空 = 当前项)。
	WLD_API bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText = std::string(), bool showAssetIcons = false);
	WLD_API bool TreeNode(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool leaf, const WuiTheme& theme);

	// Menu and popup widgets
	WLD_API bool BeginMenuBar(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API void EndMenuBar(WuiContext& ctx);
	WLD_API bool BeginMenu(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);
	WLD_API void EndMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme);
	// Draws popup panel background surface (called before items to avoid covering text).
	WLD_API void DrawPanelSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool enabled, const WuiTheme& theme);
	// checked: renders a checkmark indicator before the label.
	WLD_API bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool checked, bool enabled, const WuiTheme& theme);
	WLD_API bool BeginModal(WuiContext& ctx, WuiId id, const std::string& title, const glm::vec2& size, WuiRect* panel, const WuiTheme& theme);
	WLD_API void EndModal(WuiContext& ctx, WuiId id);

	// Scroll area: child items are offset by -scrollY; EndScrollArea restores clipping.
	// P1c-E4:id != 0 时滚动区进焦点表(Tab 可达)并登记 kind="scroll-area" 节点(value="scroll=<y>/<max>",
	// focused 跟随焦点;滚动区自己不是点击目标 → interactive=false,滚轮走 ui.wheel、键盘走下面的键)。
	// 焦点在它上面时 ↑/↓ = ±40px、PageUp/PageDown = ±一屏(0.9×H)、Space = +一屏、Home/End = 两端。
	// ListView/TreeView 这类自带容器节点的调用方传 0(避免同一矩形出现两个停靠点/两个节点)。
	WLD_API bool BeginScrollArea(WuiContext& ctx, const WuiRect& viewport, float contentHeight, float& scrollY,
		const WuiTheme& theme, WuiId id = 0);
	WLD_API void EndScrollArea(WuiContext& ctx);

	// P1c-LIB2:有状态滚动条(轨道 + 可选上下翻页按钮 + 滑块;位置既读得出、也设得进)。
	//  · 口径与 BeginScrollArea 一致:contentHeight / viewportHeight / scrollY 都由调用方持有,
	//    最大滚动量 = max(0, contentHeight − viewportHeight),滑块长度 = clamp(v²/content, 24, 行程);
	//  · 轨道路径:按下滑块 = 抓住拖动;按下轨道空白 = 直接定位(也是脚本可用的"设值"入口);
	//    上下按钮(仅 rect.H ≥ 72 时画,高 24)= 翻一页(0.9 × viewportHeight);
	//  · 焦点在它上面时 ↑/↓ = ±40、PageUp/PageDown = ±0.9 屏、Home/End = 两端(与 BeginScrollArea 同键位);
	//    **不处理滚轮** —— 滚轮归 BeginScrollArea,避免同一次滚轮被算两遍;
	//  · a11y:一个节点,id = 传入 id、kind="scrollbar"、value="scroll=<y>/<max> ratio=<0..1>"
	//    (前缀与 BeginScrollArea 的 value 同口径,脚本按同一套字符串读);还有滚动量时
	//    Enabled/Interactive=true 且进焦点表(Tab 可达),没有滚动量时 Enabled/Interactive=false。
	// 返回 true = 本帧 scrollY 真的变了(调用方据此记操作记录)。
	WLD_API bool ScrollBar(WuiContext& ctx, WuiId id, const WuiRect& rect, float contentHeight, float viewportHeight,
		float& scrollY, const WuiTheme& theme, bool pageButtons = true);

	// 表格单元矩形(按列宽累计)。
	WLD_API WuiRect TableCell(const WuiRect& table, const std::vector<float>& columns, size_t row, size_t column, float rowHeight);

	// ---- P4-UX7 / U2B:表头排序 / 颜色字段 / 分隔条 ----
	// 表头 + 排序:一行常驻表头,列矩形按 TableCell 口径用 columnWidths 累计排布。
	//  绘制:列名左对齐(右侧 14px 留给排序箭头,超宽按省略号裁剪);排序列文字 theme.Text 且右侧
	//  画 ▲(升)/▼(降),其余列 theme.TextMuted;悬停列底色 theme.HoverBg;底部 1px 线用
	//  theme.BorderStrong(与"表头常驻"的表格约定一致)。
	//  交互:点击列 = sortColumn 切到该列;再点同一列 = ascending 取反(换列不重置 ascending);
	//  焦点列上 Enter/Space 等价于点击。
	//  无障碍:每列一个节点 kind="table-header"、label=列名、value="asc"/"desc"/""、interactive=true,
	//  节点 id 由父 id 派生(稳定);脚本 ui.invoke 注入坐标后走与鼠标同一条 ctx.IsClicked 路径。
	//  返回 true = 本次改动了排序状态(sortColumn 或 ascending)。
	WLD_API bool TableHeader(WuiContext& ctx, WuiId id, const WuiRect& table, const std::vector<std::string>& columns,
		const std::vector<float>& columnWidths, int& sortColumn, bool& ascending, const WuiTheme& theme);
	// 颜色字段:折叠态 = rect(建议 22 高) 内左侧 6px 圆角色块(棋盘格底 + 当前色)+ 右侧色值文本。
	//  点击(或焦点上 Enter/Space)用 ctx.OpenPopup/ClosePopup 展开 220×132 弹层:R/G/B/A 四条
	//  SliderFloat(0..1,两位小数)+ 顶部 hex 输入(#RRGGBB / #RRGGBBAA,允许省略 '#' 与大小写;
	//  6 位 = 不透明)。非法输入保持原值,并由 TextFieldEx 标红边 + 行内说明,失焦回到规范值。
	//  无障碍:字段本身 kind="color-field"、value="#RRGGBB"(带 alpha 时 8 位);弹层内的滑杆与
	//  hex 输入各自登记节点(走控件自身的登记,不需要额外节点)。
	//  MAT-UI3a 拖动口径:SV 色板 / 色相条 / alpha 条一旦在**该区域内按下**,就进入"拖动跟随"直到
	//  松手 —— 指针移出该区域(甚至拖到弹层外)仍按当前坐标夹取更新,期间每一帧都写回 rgba;
	//  松手那一帧落最终值。修的是用户报的「选取颜色板左键拖拽不松开,颜色不会变」:旧实现每帧都要
	//  `IsHovered(子区域)`,拖动一离开那个十几像素高的条/板就停更,看起来像"只有松手才变"。
	//  返回 true = 本次通过滑杆或 hex 改动了 rgba。
	WLD_API bool ColorField(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& rgba, const WuiTheme& theme);
	// 分隔条:vertical=true = 竖向条(左右拖动改 value,光标 ResizeEW);false = 横向条(上下拖动,
	//  ResizeNS)。命中带宽固定 6px、居中于传入 rect 的轴线;视觉线默认 1px(theme.Border),
	//  悬停 3px(theme.BorderStrong),拖动中 3px(theme.Accent)。拖动按"按下时的 value + 轴向位移"
	//  累加并 clamp 到 [minValue,maxValue];焦点上按轴向箭头 ±theme.Pad。双击复位由调用方决定。
	//  无障碍:kind="splitter"、value=当前值字符串、interactive=true。
	//  返回 true = 本次改动了 value。
	//  M50:`reverse` —— 被改的尺寸在**条的右侧/下方**时置 true:位移取反(拖右 ⇒ 值变小)。
	//  为什么需要:本控件按"值 += 轴向位移"累加(条左边的面板适用)。右分隔条改的是**右侧**面板的
	//  宽度,不取反就是"往右拖、面板反而变宽、边界往左跑"(用户报的左右拉反向)。
	//  默认 false = 既有调用点逐像素不变。
	WLD_API bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value,
		float minValue, float maxValue, const WuiTheme& theme, bool reverse = false);

	// ---- P4-UX12 / U2C:向量字段 / 空状态 ----
	// 向量字段:三个分量同格(`X [ ]  Y [ ]  Z [ ]`),点进去输入、按住拖动微调(复用 DragFloat 的手感)。
	//  layout 0 = 横排(默认,放得下时用):三个分量按 rect.W 等分,分量之间留 theme.PadSmall;
	//  layout 1 = 竖排(窄面板):每行"标签 + 输入",三行等分 rect.H。
	//  每个分量左侧 12px 画 X/Y/Z 标签(theme.TextMuted + Caption 字号);拖动中的分量用 theme.Accent
	//  高亮(轴标签 + 输入框描边 + 数值文本)。
	//  数值文本与编辑缓冲都是两位小数(同一套文本,避免"看到的数"和"点进去的数"不一致)。
	//  交互:按下即取焦点;水平位移 > 1.5px 进入拖动(值 = 按下瞬间的值 + 位移 × speed,夹在
	//  [minValue,maxValue]);没拖动就松手 = 进入文本编辑(Enter 提交 / Escape 取消 / 点别处提交,
	//  复用 DragFloat 的同一套实现);焦点在整体上且不在编辑态时,Up/Down 按 |speed| 调"当前轴"
	//  (最近一次按下的分量,默认第一个)。minValue >= maxValue = 无界(与 DragFloat 的哨兵约定一致)。
	//  无障碍:整体 kind="vec3-field"、value="x,y,z";三个分量各登记一个 kind="vec3-axis" 子节点
	//  (id = DerivedChildId(id, ".axis.", i)、label="X"/"Y"/"Z"、value = 该分量的字符串化数值、
	//  interactive=true、不是独立焦点项)。返回值 = 本帧 value 是否真的被改动。
	WLD_API bool Vec3Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec3& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	// Vec2/Vec4 同族(与 Vec3Field **同一份实现** VecFieldCore,手感/子节点约定逐条一致):
	//  - 分量左侧 12px 画 X/Y(/Z/W)小标签(与 Vec3Field 同一外观:theme.TextMuted + Caption 字号;
	//    拖动中的分量用 theme.Accent);
	//  - 数值区两位小数、单击进入文本编辑(Enter 提交 / Escape 取消 / 点别处提交);
	//  - 按下取焦点、水平位移 > 1.5px 进入拖动、Up/Down 按 |speed| 步进当前分量。
	//  排布(设计单位;MEMORY-P4:材质参数行 / 属性面板的控件列约 200–300 宽):
	//  - Vec2Field layout 0 = **一行两段**(x y 并排,放得下时用);layout 1 = 两行(窄列);
	//  - Vec4Field layout 0 = **2×2**(第一行 x y / 第二行 z w),理由是四段并排会把每个输入框压到
	//    <45px(标签 12 + 数字两位小数),2×2 在同样的 220 宽里给每个分量 ~105px,读数与拖动手感
	//    与 Vec3Field 一致;layout 1 = 四行(每行"标签 + 输入",窄列用)。
	//  无障碍:整体 kind="vec2-field"/"vec4-field"、value="x,y" / "x,y,z,w";每个分量登记
	//  kind="vec2-axis"/"vec4-axis" 子节点(id = DerivedChildId(id, ".axis.", i)、label="X"/"Y"…)。
	//  返回 true = 本帧 value 是否真的被改动。
	WLD_API bool Vec2Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec2& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	WLD_API bool Vec4Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	// 空状态(列表/面板没有内容时的统一表达):垂直居中依次排 glyph(可空,FontSizeHeading +
	//  theme.TextMuted)→ title(FontSizeTitle + theme.Text)→ hint(可空,FontSizeSmall + theme.TextMuted,
	//  按 rect 宽度自动换行、最多两行、超宽按 EllipsizeToWidth 语义补 '…')→ action 按钮(可空,
	//  居中,宽 = 文案宽 + 24px 内边距)。左右各留 24px 安全边距;内容装不下时从 rect 顶部开始。
	//  视觉克制:**不画**外框/背景块(面板自己已经有背景),只画文字与按钮。
	//  无障碍:一个 kind="empty-state" 节点(label=title、value=hint、interactive=false);有 action 时
	//  按钮由 Button 自己登记(可脚本点击)。返回值 = 用户点了 action 按钮。
	WLD_API bool EmptyState(WuiContext& ctx, const WuiRect& rect, const std::string& glyph, const std::string& title,
		const std::string& hint, const std::string& actionLabel, WuiId actionId, const WuiTheme& theme);

	// Standard window controls (minimize, maximize/restore, close); returns clicked button.
	enum class WindowControl : uint8_t
	{
		None = 0,
		Minimize = 1,
		Maximize = 2,
		Close = 4,
	};
	WLD_API WindowControl WindowControls(WuiContext& ctx, const WuiRect& bar, const WuiTheme& theme, bool maximized = false);
}
