#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Shell/EditorShell.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


float MaterialEditorPanel::DrawShaderDocument(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		if (m_PendingShaderRevert)
		{
			m_PendingShaderRevert = false;
			LoadShaderFromDisk();
		}
		if (m_PendingShaderSave)
		{
			m_PendingShaderSave = false;
			if (!host.IsReadOnlyMode()) SaveShaderDocument();
		}
		if (!m_PendingShaderFormat && ctx.Focus() == Wui::HashId("material.shader.code")
			&& ctx.Input().Ctrl && ctx.Input().Shift && ctx.WasKeyTriggered(KeyCodes::F))
			m_PendingShaderFormat = true;
		if (m_PendingShaderFormat)
		{
			m_PendingShaderFormat = false;
			ApplyShaderFormat();
		}
		if (m_ShaderCompileScheduled)
		{
			m_ShaderCompileScheduled = false;
			m_ShaderForceCompile = true;
		}
		const double now = ShaderWallClockSeconds();
		PumpShaderCompile(now);
		PollShaderDiskChange(now);
		const float headerHeight = DrawShaderHeader(ctx, { rect.X, rect.Y, rect.W, kHeaderBaseHeight }, host);
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const Wui::WuiRect body { rect.X, rect.Y + headerHeight, rect.W,
			std::max(0.0f, rect.H - headerHeight) };
		const float previewMinHeight = kPreviewImageMinSide + 2.0f * pad + 2.0f * theme.ControlHeight;
		if (body.W < kShaderThreeColumnMinWidth && body.H < previewMinHeight + kParamsMinHeight + 100.0f + 3.0f * pad + gap)
		{
			int& page = m_ShaderNarrowPage;
			const float width = std::max(0.0f, body.W - 2.0f * pad);
			const std::vector<std::string> tabs { Wui::Tr("panel.material.shader.tab.code", "Code"),
				Wui::Tr("panel.material.tab.parameters", "Parameters"), Wui::Tr("panel.material.preview", "Preview") };
			if (Wui::TabBar(ctx, Wui::HashId("material.shader.narrow.tabs"),
				{ body.X + pad, body.Y + gap, width, theme.ControlHeight }, tabs, page, theme) && page != 2)
				ClosePreviewTools(ctx);
			const Wui::WuiRect view { body.X + pad, body.Y + theme.ControlHeight + 2.0f * gap, width,
				std::max(0.0f, body.H - theme.ControlHeight - 2.0f * gap - pad) };
			if (page == 0) DrawShaderCode(ctx, view, host);
			else if (page == 1) DrawShaderParams(ctx, view, host);
			else DrawPreview(ctx, view, host);
		}
		else if (body.W >= kShaderThreeColumnMinWidth)
		{
			const float usable = body.W - 2.0f * pad - 2.0f * gap;
			float previewW = m_ShaderPreviewWidth > 0.0f
				? m_ShaderPreviewWidth : body.W * 0.28f;
			previewW = std::clamp(previewW, kShaderPreviewMinWidth,
				std::max(kShaderPreviewMinWidth, usable - kShaderCodeMinWidth - kShaderParamsMinWidth));
			float codeW = m_ShaderCodeColumnWidth > 0.0f
				? m_ShaderCodeColumnWidth : usable * kShaderDefaultCodeRatio;
			codeW = std::clamp(codeW, kShaderCodeMinWidth,
				std::max(kShaderCodeMinWidth, usable - previewW - kShaderParamsMinWidth));
			const float paramsW = std::max(kShaderParamsMinWidth, usable - previewW - codeW);

			const float rowY = body.Y + gap;
			const float rowH = std::max(0.0f, body.H - gap - pad);
			const float previewX = body.X + pad;
			const float previewAxis = previewX + previewW + gap * 0.5f;
			const float codeX = previewX + previewW + gap;
			const float codeAxis = codeX + codeW + gap * 0.5f;
			const float paramsX = codeX + codeW + gap;
			const Wui::WuiId previewSplitId = Wui::HashId("material.shader.splitter.preview");
			const Wui::WuiId codeSplitId = Wui::HashId("material.shader.splitter.code");
			const Wui::WuiRect previewBand { previewAxis - 3.0f, rowY, 6.0f, rowH };
			const Wui::WuiRect codeBand { codeAxis - 3.0f, rowY, 6.0f, rowH };
			NoteFocusOwningRect(previewBand);
			NoteFocusOwningRect(codeBand);
			const float defaultPreviewW = std::clamp(body.W * 0.28f, kShaderPreviewMinWidth,
				std::max(kShaderPreviewMinWidth, usable - kShaderCodeMinWidth - kShaderParamsMinWidth));
			const float defaultCodeW = std::clamp(usable * kShaderDefaultCodeRatio, kShaderCodeMinWidth,
				std::max(kShaderCodeMinWidth, usable - defaultPreviewW - kShaderParamsMinWidth));
			bool resetPreview = false, resetCode = false;
			const bool movedPreview = Wui::Splitter(ctx, previewSplitId, { previewAxis, rowY, 1.0f, rowH },
				true, previewW, kShaderPreviewMinWidth, std::max(kShaderPreviewMinWidth,
					usable - kShaderCodeMinWidth - kShaderParamsMinWidth), theme, false, &resetPreview);
			if (resetPreview) previewW = defaultPreviewW;
			if (movedPreview || resetPreview) m_ShaderPreviewWidth = previewW;
			const bool movedCode = Wui::Splitter(ctx, codeSplitId, { codeAxis, rowY, 1.0f, rowH },
				true, codeW, kShaderCodeMinWidth, std::max(kShaderCodeMinWidth,
					usable - previewW - kShaderParamsMinWidth), theme, false, &resetCode);
			if (resetCode) codeW = defaultCodeW;
			if (movedCode || resetCode) m_ShaderCodeColumnWidth = codeW;
			Wui::Tooltip(ctx, previewBand, Wui::Tr("panel.material.shader.splitter.preview.tooltip",
				"Drag to resize the preview; double-click to restore the default split."));
			Wui::Tooltip(ctx, codeBand, Wui::Tr("panel.material.shader.splitter.code.tooltip",
				"Drag to resize the code column; double-click to restore the default split."));

			DrawPreview(ctx, { previewX, rowY, previewW, rowH }, host);
			DrawShaderCode(ctx, { codeX, rowY, codeW, rowH }, host);
			DrawShaderParams(ctx, { paramsX, rowY, std::max(kShaderParamsMinWidth, paramsW), rowH }, host);
		}
		else
		{
			const float width = std::max(80.0f, body.W - 2.0f * pad);
			const float cardMax = std::max(previewMinHeight, body.H * 0.34f);
			const Wui::WuiRect previewZone { body.X + pad, body.Y + gap, width, cardMax };
			const float previewUsed = DrawPreview(ctx, previewZone, host);
			const float remaining = std::max(200.0f, body.H - gap - previewUsed - 2.0f * pad);
			const float codeHeight = std::max(100.0f, remaining - kParamsMinHeight - pad);
			DrawShaderCode(ctx, { body.X + pad, previewZone.Y + previewUsed + pad, width, codeHeight }, host);
			DrawShaderParams(ctx, { body.X + pad, previewZone.Y + previewUsed + pad + codeHeight + pad,
				width, std::max(kParamsMinHeight, remaining - codeHeight - pad) }, host);
		}
		return body.H;
	}


float MaterialEditorPanel::DrawShaderHeader(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		const float gap = theme.PadSmall;
		const float x = rect.X;
		const float y = rect.Y + gap;
		const float buttonH = theme.ControlHeight;
		const bool dirty = m_ShaderBuffer.Dirty();
		const bool readOnly = host.IsReadOnlyMode();

		struct ShaderAction
		{
			const char* Id = "";
			std::string Label;
			std::string Doc;
			bool Enabled = true;
			bool Primary = false;
		};
		std::vector<ShaderAction> actions {
			{ "material.shader.save", Wui::Tr("panel.material.shader.save", "Save"),
				Wui::Tr("panel.material.shader.save.tooltip",
					"Save (Ctrl+S): write the source back to the .slang on disk (temporary file + atomic "
					"replace). The parameter annotations in the file are the single source of truth. "
					"Saving also publishes the compiled pipeline for the scene: unsaved edits only "
					"change this panel's preview."),
				!readOnly, true },
			{ "material.shader.revert", Wui::Tr("panel.material.shader.revert", "Revert"),
				Wui::Tr("panel.material.shader.revert.tooltip",
					"Revert (Ctrl+R): drop unsaved edits and read the .slang from disk again."),
				true, false },
			{ "material.shader.compile", Wui::Tr("panel.material.shader.compile_now", "Compile now"),
				m_ShaderIsLibrary
					? Wui::Tr("panel.material.shader.compile_now.tooltip.library",
						"Material function libraries are not compiled on their own: there is no Evaluate "
						"entry, so only the materials that include the library are compiled and baked.")
					: Wui::Tr("panel.material.shader.compile_now.tooltip",
						"Compile now (skip the 350 ms debounce). Live edits are compiled automatically on a "
						"worker thread; use this button to compile immediately, or to retry after a failure. "
						"The preview follows the newest successful compile; the scene only switches after Save."),
				!m_ShaderIsLibrary, false },
			{ "material.shader.format", Wui::Tr("panel.material.shader.format", "Format"),
				Wui::Tr("panel.material.shader.format.tooltip",
					"Format (Ctrl+Shift+F): whitespace only — trailing whitespace removed, tabs → 4 spaces, "
					"braces drive a 4-space indent, runs of 3+ blank lines collapse to one, one trailing "
					"newline, `//!` gets a space. Identifiers and expressions are untouched. The formatted "
					"text goes into the edit buffer (Ctrl+Z undoes it); Save writes it back to disk."),
				!readOnly, false },
			{ "material.shader.reveal", Wui::Tr("panel.material.shader.reveal", "Reveal"),
				Wui::Tr("panel.material.shader.reveal.tooltip",
					"Reveal: select the .slang in Windows Explorer."),
				true, false },
		};
		if (m_ShaderDiskChangedNotice)
		{
			const auto warning = Wui::Tr("panel.material.shader.disk.changed",
				"The .slang changed on disk. Nothing was overwritten. Revert to load the file.");
			actions.push_back({ "material.shader.save_copy",
				Wui::Tr("panel.material.shader.save_copy", "Save a copy"), warning, !readOnly, false });
			actions.push_back({ "material.shader.overwrite",
				Wui::Tr("panel.material.saveas.overwrite", "Overwrite"), warning, !readOnly, false });
		}
		float actionX = x;
		float actionY = y;
		float actionsHeight = buttonH;
		for (const ShaderAction& action : actions)
		{
			const float measured = std::ceil(ctx.MeasureTextWidth(action.Label, theme.FontSizeTitle)) + 2.0f * theme.Pad;
			const float width = std::min(std::max(kActionMinWidth, measured), rect.W);
			if (actionX > x && actionX + width > x + rect.W)
			{
				actionX = x;
				actionY += buttonH + gap;
			}
			const Wui::WuiRect actionRect { actionX, actionY, width, buttonH };
			const std::string actionId = action.Id;
			if (ActionButton(ctx, Wui::HashId(action.Id), actionRect, action.Label, action.Doc,
				action.Enabled, action.Primary, theme))
			{
				if (actionId == "material.shader.save")
					SaveShaderDocument();
				else if (actionId == "material.shader.save_copy")
					SaveShaderCopy(host);
				else if (actionId == "material.shader.overwrite")
					SaveShaderDocument(true);
				else if (actionId == "material.shader.revert")
					LoadShaderFromDisk();
				else if (actionId == "material.shader.compile")
					m_ShaderCompileScheduled = true;
				else if (actionId == "material.shader.format")
					ApplyShaderFormat();
				else if (actionId == "material.shader.reveal")
				{
					const std::filesystem::path disk = ContentRootPath() / m_ShaderPath;
					std::error_code existsError;
					if (!std::filesystem::exists(disk, existsError))
					{
						m_ShaderStatus = Wui::Tr("panel.material.shader.status.reveal_missing",
							"Reveal failed: the .slang is not on disk yet (save it first)");
						m_ShaderStatusIsError = true;
					}
#ifdef _WIN32
					else
					{
						const std::wstring parameters = L"/select,\""
							+ std::filesystem::absolute(disk).wstring() + L"\"";
						const HINSTANCE revealResult = ShellExecuteW(nullptr, L"open", L"explorer.exe",
							parameters.c_str(), nullptr, SW_SHOWNORMAL);
						if (reinterpret_cast<intptr_t>(revealResult) <= 32)
						{
							m_ShaderStatus = Wui::Tr("panel.material.shader.status.reveal_failed",
								"Reveal failed");
							m_ShaderStatusIsError = true;
						}
						else
						{
							m_ShaderStatus = Wui::Tr("panel.material.shader.status.revealed",
								"Revealed in Explorer: ") + m_ShaderPath;
							m_ShaderStatusIsError = false;
						}
					}
#else
					else
					{
						m_ShaderStatus = Wui::Tr("panel.material.shader.status.reveal_unsupported",
							"Reveal is only implemented on Windows");
						m_ShaderStatusIsError = true;
					}
#endif
				}
			}
			actionsHeight = (actionY - y) + buttonH;
			actionX += actionRect.W + gap;
		}

		const std::string marker = dirty ? "*" : "";
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.dirty");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.dirty.label", "Unsaved changes");
			node.Value = dirty ? "dirty" : "clean";
			node.Tooltip = Wui::Tr("panel.material.shader.dirty.tooltip",
				"* = the editor buffer differs from the .slang on disk. Unsaved edits are compiled and "
				"shown in this panel's preview only; the scene switches after Save.");
			node.Rect = { x, y + actionsHeight + 4.0f, 24.0f, 14.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		const float titleY = y + actionsHeight + gap;
		const float textWidth = std::max(0.0f, rect.W - 2.0f * gap);
		const std::string title = std::filesystem::u8path(m_ShaderPath).filename().u8string() + marker;
		Wui::LiteralLabel(ctx, { x + gap, titleY, textWidth, theme.FontSizeBody }, title, theme.Text, theme.FontSizeBody);
		Wui::LiteralLabel(ctx, { x + gap, titleY + theme.FontSizeBody + gap, textWidth, theme.FontSizeCaption },
			m_ShaderPath, theme.TextMuted, theme.FontSizeCaption);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.title");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.title", "Material Shader");
			node.Value = m_ShaderPath + (dirty
				? Wui::Tr("panel.material.shader.unsaved", " (unsaved)")
				: Wui::Tr("panel.material.shader.saved", " (saved)"));
			node.Tooltip = Wui::Tr("panel.material.shader.title.tooltip",
				"Logical path of this .slang (relative to the content root). The material editor opens "
				"shaders in code form: preview | code | declared parameters.");
			node.Rect = { x, titleY - 2.0f, std::max(40.0f, rect.W - 8.0f),
				theme.FontSizeBody + theme.FontSizeCaption + 2.0f * gap };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		const float headerHeight = (titleY - rect.Y) + theme.FontSizeBody + theme.FontSizeCaption + 2.0f * gap;
		return headerHeight;
	}


void MaterialEditorPanel::DumpShaderTokens(const char* path){
		const char* only = std::getenv("WLD_SLANG_TOKEN_DUMP_SHADER");
		if (only != nullptr && *only != '\0')
		{
			const std::size_t suffix = std::strlen(only);
			if (m_ShaderPath.size() < suffix
				|| m_ShaderPath.compare(m_ShaderPath.size() - suffix, suffix, only) != 0)
				return;
		}
		static std::vector<std::string> written;
		for (const std::string& done : written)
			if (done == m_ShaderPath)
				return;
		std::ofstream out(path, std::ios::binary);
		if (!out)
		{
			WLD_CORE_WARN("[matintel2] Failed to write token dump: {0}", path);
			return;
		}
		written.push_back(m_ShaderPath);
		out << "FILE " << m_ShaderPath << "\n";
		SlangHighlightSymbols symbols;
		symbols.FileNames = &m_ShaderCompletion.DeclaredNames();
		SlangHighlightState state;
		std::vector<Wui::WuiCodeToken> tokens;
		for (int line = 0; line < m_ShaderBuffer.LineCount(); ++line)
		{
			const std::pair<size_t, size_t> range = m_ShaderBuffer.LineRange(line);
			const std::string_view text(m_ShaderBuffer.Text().data() + range.first,
				range.second - range.first);
			if (SlangAnnotations::IsAnnotationLine(text))
				SlangAnnotations::HighlightLineWithAnnotations(text, state, tokens, &symbols);
			else
				SlangHighlighter::HighlightLine(text, state, tokens, &symbols);
			out << "LINE " << line << ' ' << text.size();
			for (const Wui::WuiCodeToken& token : tokens)
			{
				out << ' ' << token.StartByte << '-' << token.EndByte << ':'
					<< SlangTokens::KindName(token.Kind);
			}
			out << "\n";
		}
		WLD_CORE_INFO("[matintel2] token dump written: {0} ({1} lines, shader '{2}')",
			path, m_ShaderBuffer.LineCount(), m_ShaderPath);
	}

namespace MaterialEditorPanelDetail
{
std::string FormatShaderSwatchHex(const glm::vec4& rgba){
			const auto channel = [](float value)
			{
				return static_cast<unsigned>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
			};
			char buffer[16] = {};
			if (rgba.a >= 0.999f)
				std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X",
					channel(rgba.r), channel(rgba.g), channel(rgba.b));
			else
				std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X",
					channel(rgba.r), channel(rgba.g), channel(rgba.b), channel(rgba.a));
			return buffer;
		}

}

void MaterialEditorPanel::RefreshShaderColorSwatches(){
		const uint64_t revision = m_ShaderBuffer.Revision();
		if (m_ShaderColorSwatchRevision == revision)
			return;
		m_ShaderColorSwatchRevision = revision;
		m_ShaderColorSwatches.clear();
		const std::string& text = m_ShaderBuffer.Text();
		for (int line = 0; line < m_ShaderBuffer.LineCount(); ++line)
		{
			const std::pair<size_t, size_t> range = m_ShaderBuffer.LineRange(line);
			const std::string_view lineView(text.data() + range.first, range.second - range.first);
			SlangAnnotations::ParamDecl decl;
			if (!SlangAnnotations::ParseParamDecl(lineView, decl))
				continue;
			ParamType type = ParamType::Float;
			if (!ParseParamTypeName(decl.Type, &type) || type != ParamType::Color)
				continue;
			float rgba[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			if (!ParseParamFloatComponents(decl.Default, ParamType::Color, rgba, 4))
				continue;
			ShaderColorSwatch swatch;
			swatch.Line = line;
			swatch.Name = decl.Name;
			swatch.Rgba = glm::vec4 { rgba[0], rgba[1], rgba[2], rgba[3] };
			swatch.Hex = FormatShaderSwatchHex(swatch.Rgba);
			m_ShaderColorSwatches.push_back(std::move(swatch));
		}
	}


void MaterialEditorPanel::DrawShaderColorSwatch(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const ShaderColorSwatch& swatch, const Wui::WuiRect& lineRect, float textEndX){
		constexpr float kSwatchSize = 12.0f;
		constexpr float kSwatchGap = 6.0f;
		constexpr float kSwatchRadius = 3.0f;
		constexpr float kCheckerCell = 4.0f;
		const float maxX = lineRect.X + lineRect.W - 2.0f - kSwatchSize;
		const float x = std::min(textEndX + kSwatchGap, maxX);
		if (x < lineRect.X)
			return;
		const Wui::WuiRect rect { x, lineRect.Y + std::max(0.0f, (lineRect.H - kSwatchSize) * 0.5f),
			kSwatchSize, kSwatchSize };
		Wui::PanelBackground(ctx, rect, theme.ButtonBg, kSwatchRadius);
		const int cells = static_cast<int>(std::ceil(kSwatchSize / kCheckerCell));
		for (int cellX = 0; cellX < cells; ++cellX)
			for (int cellY = 0; cellY < cells; ++cellY)
			{
				if (((cellX + cellY) & 1) == 0)
					continue;
				const Wui::WuiRect cell { rect.X + kCheckerCell * static_cast<float>(cellX),
					rect.Y + kCheckerCell * static_cast<float>(cellY),
					std::min(kCheckerCell, rect.X + rect.W - (rect.X + kCheckerCell * cellX)),
					std::min(kCheckerCell, rect.Y + rect.H - (rect.Y + kCheckerCell * cellY)) };
				if (cell.W <= 0.0f || cell.H <= 0.0f)
					continue;
				Wui::PanelBackground(ctx, cell, theme.ButtonHover, 0.0f);
			}
		Wui::PanelBackground(ctx, rect, Wui::WuiColor { std::clamp(swatch.Rgba.r, 0.0f, 1.0f),
			std::clamp(swatch.Rgba.g, 0.0f, 1.0f), std::clamp(swatch.Rgba.b, 0.0f, 1.0f),
			std::clamp(swatch.Rgba.a, 0.0f, 1.0f) }, kSwatchRadius);
		Wui::HighlightOutline(ctx, rect, theme.Border, kSwatchRadius, 1.0f);
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId(("material.shader.swatch." + swatch.Name).c_str());
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "color-swatch";
		node.Label = swatch.Name;
		node.Value = swatch.Hex;
		node.Tooltip = Wui::Tr("panel.material.shader.swatch.tooltip",
			"Color of the //! param Color annotation on this line: ") + swatch.Hex;
		node.Rect = rect;
		node.Enabled = true;
		node.Interactive = false;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);
	}


void MaterialEditorPanel::EnsureShaderIndex(){
		if (m_ShaderCompletionRevision == m_ShaderBuffer.Revision())
			return;
		m_ShaderCompletionRevision = m_ShaderBuffer.Revision();
		m_ShaderCompletion.SetFileSource(m_ShaderBuffer.Text());
	}


void MaterialEditorPanel::DrawShaderCode(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.ContentBg, theme.Radius);
		const float wantedStrip = m_ShaderDiagnostics.empty() ? 0.0f
			: (static_cast<float>(std::min<int>(static_cast<int>(m_ShaderDiagnostics.size()),
				m_ShaderDiagnosticExpanded ? 12 : 4)) * 20.0f
				+ (m_ShaderDiagnostics.size() > 4 ? 20.0f : 0.0f));
		const float stripHeight = std::min(wantedStrip, std::max(0.0f, rect.H - 12.0f - 40.0f));
		const Wui::WuiRect editorRect { rect.X + 6.0f, rect.Y + 6.0f,
			std::max(40.0f, rect.W - 12.0f), std::max(40.0f, rect.H - 12.0f - stripHeight) };
		const bool readOnly = host.IsReadOnlyMode();
		const float fontSize = std::max(10.0f, std::min(32.0f,
			Editor::EditorPreferences::Get().Data().ScriptFontSize));
		Wui::WuiAccessNode editorNode;
		editorNode.Id = Wui::HashId("material.shader.code");
		editorNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		editorNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		editorNode.Kind = "editor";
		editorNode.Label = Wui::Tr("panel.material.shader.code", "shader code");
		editorNode.Value = m_ShaderPath;
		editorNode.Rect = editorRect;
		editorNode.Enabled = !readOnly;
		editorNode.Interactive = true;
		Wui::WuiAccessibility::Get().Register(editorNode);
		NoteFocusOwningRect(editorRect);

		EnsureShaderIndex();
		m_ShaderHighlight.Update(m_ShaderBuffer, m_ShaderCompletion.DeclaredNames());
		if (const char* tokenDump = std::getenv("WLD_SLANG_TOKEN_DUMP"))
			DumpShaderTokens(tokenDump);
		Wui::WuiCodeEditorOptions options;
		options.UiZoom = m_ShaderZoom;
		options.FontSize = fontSize;
		options.LineHeight = std::round(fontSize * (20.0f / 14.0f));
		const bool diagnosticsUnsettled = ShaderDiagnosticsUnsettled();
		options.ErrorLine = (!diagnosticsUnsettled && m_ShaderErrorLine > 0) ? m_ShaderErrorLine - 1 : -1;
		options.ReadOnly = readOnly;
		options.Highlight = [this](std::string_view text, std::vector<Wui::WuiCodeToken>& out)
		{
			if (const std::vector<Wui::WuiCodeToken>* cached = m_ShaderHighlight.Find(text))
			{
				out = *cached;
				return;
			}
			m_ShaderHighlight.Update(m_ShaderBuffer, m_ShaderCompletion.DeclaredNames());
			if (const std::vector<Wui::WuiCodeToken>* refreshed = m_ShaderHighlight.Find(text))
			{
				out = *refreshed;
				return;
			}
			SlangHighlightSymbols symbols;
			symbols.FileNames = &m_ShaderCompletion.DeclaredNames();
			SlangHighlightState state;
			if (SlangAnnotations::IsAnnotationLine(text))
				SlangAnnotations::HighlightLineWithAnnotations(text, state, out, &symbols);
			else
				SlangHighlighter::HighlightLine(text, state, out, &symbols);
		};
		options.CompletionIdPrefix = "material.suggest";
		options.Completion = [this](std::string_view linePrefix,
			std::vector<World::LuauCompletionItem>& out)
		{
			EnsureShaderIndex();
			const int caretLine = m_ShaderBuffer.LineOfOffset(m_ShaderBuffer.Caret());
			m_ShaderCompletion.QueryAt(linePrefix, caretLine, 50, out);
		};
		options.Hover = [this](std::string_view linePrefix, std::string_view word,
			World::LuauCompletionItem& out)
		{
			EnsureShaderIndex();
			return m_ShaderCompletion.Describe(linePrefix, word, out);
		};
		options.GetClipboard = [](std::string& out)
		{
			if (!Application::HasInstance())
				return false;
			out = Application::Get().GetWindow().GetClipboardText();
			return !out.empty();
		};
		options.SetClipboard = [](std::string_view text)
		{
			if (!Application::HasInstance())
				return false;
			Application::Get().GetWindow().SetClipboardText(std::string(text));
			return true;
		};
		RefreshShaderColorSwatches();
		options.LineDecorator = [this, &theme](Wui::WuiContext& decoratorCtx, int line,
			const Wui::WuiRect& lineRect, float textEndX)
		{
			for (const ShaderColorSwatch& swatch : m_ShaderColorSwatches)
				if (swatch.Line == line)
				{
					DrawShaderColorSwatch(decoratorCtx, theme, swatch, lineRect, textEndX);
					break;
				}
		};
		const Wui::WuiCodeEditorResult result =
			Wui::CodeEditor(ctx, Wui::HashId("material.shader.code"), editorRect, m_ShaderBuffer, options);
		editorNode.Focused = ctx.Focus() == Wui::HashId("material.shader.code");
		Wui::WuiAccessibility::Get().Register(editorNode);
		if (result.SaveRequested)
			m_PendingShaderSave = true;
		if (std::fabs(result.UiZoom - m_ShaderZoom) > 1e-6f)
			m_ShaderZoom = result.UiZoom;
		if (result.ZoomChanged)
			m_ShaderZoomIndicatorUntil = ShaderWallClockSeconds() + 2.0;
		if (result.Changed)
		{
			static const std::string kMarker = "//!";
			if (m_ShaderBuffer.Text().find(kMarker) != std::string::npos)
				RefreshShaderParams();
		}
		if (stripHeight > 0.0f)
		{
			const Wui::WuiRect strip { editorRect.X, editorRect.Y + editorRect.H + 2.0f,
				editorRect.W, stripHeight };
			if (diagnosticsUnsettled)
				Wui::Label(ctx, { strip.X + 4.0f, strip.Y + 2.0f },
					Wui::Tr("panel.material.shader.diagnostic.settling",
						"Checking… (errors appear when you pause typing)"),
					theme.TextMuted, 11.0f);
			else
				DrawShaderDiagnostics(ctx, strip, host);
		}
	}


float MaterialEditorPanel::ShaderTextureInlineControlWidth(float columnWidth, float labelWidthIn) const{
		return Wui::SplitResetField({ 0, 0, ShaderParamRowWidth(columnWidth) - labelWidthIn - 8.0f, 0 }).Field.W;
	}


float MaterialEditorPanel::ShaderTextureStackedControlWidth(float columnWidth) const{
		return Wui::SplitResetField({ 0, 0, ShaderParamRowWidth(columnWidth), 0 }).Field.W;
	}


MaterialEditorPanel::TextureRowLayout MaterialEditorPanel::TextureRowLayoutFor( const Wui::WuiTheme& theme, float inlineControlWidth, float stackedControlWidth, bool withError) const{
		constexpr float baseRowHeight = 26.0f;
		(void)stackedControlWidth;
		TextureRowLayout layout;
		if (inlineControlWidth < kTexturePickerMinWidth)
			layout.StackLabel = true;
		float height = layout.StackLabel
			? kTextureLabelLineHeight + kTextureControlLineHeight + kTextureWarningGap
			: std::max(baseRowHeight, kTextureControlLineHeight);
		if (withError)
			height += kTextureWarningGap + theme.FontSizeCaption + kTextureWarningGap;
		layout.Height = height;
		return layout;
	}


bool MaterialEditorPanel::DrawShaderParamControl(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme, const MaterialParamDecl& decl, const Wui::WuiRect& controlRect, const std::string& current, std::string* outText){
		const Wui::WuiId id = Wui::HashId(("material.shader.params." + decl.Name).c_str());
		switch (decl.Type)
		{
			case ParamType::Float:
			{
				float value = decl.Min;
				if (!ParseParamFloat(current, &value))
					value = decl.Min;
				// Merely displaying an inherited value must not round it into a local override.
				const float before = value;
				Wui::WuiNumberStyle style;
				style.Unit = decl.Unit.c_str();
				style.Decimals = 3;
				style.ValueWidth = std::min(controlRect.W, (m_ShaderMode ? 56.f : 64.f) + ctx.MeasureTextWidth(decl.Unit, theme.FontSizeSmall));
				if (!Wui::DragBarFloat(ctx, id, controlRect, value, decl.Min, decl.Max, theme, style) || value == before)
					return false;
				const float rounded = std::clamp(std::round(value * 1000.0f) / 1000.0f, decl.Min, decl.Max);
				if (rounded == before)
					return false;
				const std::string text = FormatParamFloatText(rounded);
				if (text != current)
				{
					*outText = text;
					return true;
				}
				return false;
			}
			case ParamType::Int:
			{
				int value = static_cast<int>(decl.Min);
				if (!ParseParamInt(current, &value))
					value = static_cast<int>(decl.Min);
				const int minValue = static_cast<int>(decl.Min);
				const int maxValue = std::max(minValue, static_cast<int>(decl.Max));
				const int before = value;
				bool changed;
				if (static_cast<int64_t>(maxValue) - minValue <= 16)
					changed = Wui::StepperInt(ctx, id, controlRect, value, minValue, maxValue, theme);
				else
				{
					int64_t wide = value;
					changed = Wui::NumberFieldInt(ctx, id, controlRect, wide, minValue, maxValue, theme);
					value = static_cast<int>(wide);
				}
				if (!changed || value == before)
					return false;
				*outText = std::to_string(value);
				return true;
			}
			case ParamType::Bool:
			{
				bool value = false;
				ParseParamBool(current, &value);
				if (m_ShaderMode
					? Wui::Checkbox(ctx, id, controlRect, decl.Label.empty() ? decl.Name : decl.Label, value, theme)
					: Wui::CheckboxMixed(ctx, id, controlRect, decl.Label, value, false, theme))
				{
					*outText = value ? "true" : "false";
					return true;
				}
				return false;
			}
			case ParamType::Color:
			{
				glm::vec4 color { 1.0f, 1.0f, 1.0f, 1.0f };
				float rgba[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				if (ParseParamFloatComponents(current, ParamType::Color, rgba, 4))
					color = glm::vec4 { rgba[0], rgba[1], rgba[2], rgba[3] };
				const bool changed = Wui::ColorField(ctx, id, controlRect, color, theme);
				if (ctx.IsPopupOpen(id)) m_FieldPopup = id;
				if (changed)
				{
					const glm::vec4 quantized = QuantizeMaterialValue(color);
					*outText = FormatParamFloatText(quantized.x) + ", " + FormatParamFloatText(quantized.y)
						+ ", " + FormatParamFloatText(quantized.z) + ", " + FormatParamFloatText(quantized.w);
					return true;
				}
				return false;
			}
			case ParamType::Vec2:
			case ParamType::Vec3:
			case ParamType::Vec4:
			{
				const float vectorMin = -8.0f;
				const float vectorMax = 8.0f;
				if (decl.Type == ParamType::Vec2)
				{
					glm::vec2 value { 0.0f };
					float xy[2] = { 0.0f, 0.0f };
					if (ParseParamFloatComponents(current, ParamType::Vec2, xy, 2))
						value = glm::vec2 { xy[0], xy[1] };
					if (Wui::Vec2Field(ctx, id, controlRect, value, 0.01f, vectorMin, vectorMax, theme, 0))
					{
						*outText = FormatParamFloatText(value.x) + ", " + FormatParamFloatText(value.y);
						return true;
					}
					return false;
				}
				if (decl.Type == ParamType::Vec4)
				{
					glm::vec4 value { 0.0f };
					float xyzw[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					if (ParseParamFloatComponents(current, ParamType::Vec4, xyzw, 4))
						value = glm::vec4 { xyzw[0], xyzw[1], xyzw[2], xyzw[3] };
					if (Wui::Vec4Field(ctx, id, controlRect, value, 0.01f, vectorMin, vectorMax, theme, 0))
					{
						*outText = FormatParamFloatText(value.x) + ", " + FormatParamFloatText(value.y)
							+ ", " + FormatParamFloatText(value.z) + ", " + FormatParamFloatText(value.w);
						return true;
					}
					return false;
				}
				if (decl.Type == ParamType::Vec3)
				{
					glm::vec3 value { 0.0f };
					float rgb[3] = { 0.0f, 0.0f, 0.0f };
					if (ParseParamFloatComponents(current, ParamType::Vec3, rgb, 3))
						value = glm::vec3 { rgb[0], rgb[1], rgb[2] };
					if (Wui::Vec3Field(ctx, id, controlRect, value, 0.01f, vectorMin, vectorMax, theme, 0))
					{
						*outText = FormatParamFloatText(value.x) + ", " + FormatParamFloatText(value.y)
							+ ", " + FormatParamFloatText(value.z);
						return true;
					}
					return false;
				}
				return false;
			}
			case ParamType::Texture2D:
			default:
			{
				const std::string label = decl.Label.empty() ? decl.Name : decl.Label;
				const std::string inlineWarning = Editor::TextureInlineWarning(current);
				const float width = std::max(40.0f, controlRect.W);
				if (DrawTextureReference(ctx, host, id, controlRect, label,
					ShaderParamRowTooltip(decl, Editor::TextureRefDoc(current)), current, *outText))
					return true;
				if (!inlineWarning.empty())
				{
					const float warningY = controlRect.Y + kTextureControlLineHeight + kTextureWarningGap;
					const Wui::WuiRect warningRect { controlRect.X, warningY, width,
						theme.FontSizeCaption + 2.0f };
					Wui::Label(ctx, { warningRect.X + 2.0f, warningRect.Y },
						EllipsizeToWidth(ctx, inlineWarning, warningRect.W - 4.0f, theme.FontSizeCaption),
						theme.Warning, theme.FontSizeCaption);
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId(("material.shader.params." + decl.Name + ".warning").c_str());
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "text";
					node.Label = label + Wui::Tr("panel.material.texture.warn.label", " — texture warning");
					node.Value = inlineWarning;
					node.Tooltip = Editor::TextureRefDoc(current);
					node.Rect = warningRect;
					node.Enabled = true;
					node.Interactive = false;
					node.Visible = true;
					Wui::WuiAccessibility::Get().Register(node);
				}
				return false;
			}
		}
	}


float MaterialEditorPanel::DrawShaderParams(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		float y = rect.Y;
		const std::string title = m_ShaderIsLibrary
			? Wui::Tr("panel.material.shader.library.title", "Material Function Library")
			: Wui::Tr("panel.material.shader.params", "Shader Parameters");
		Wui::LiteralLabel(ctx, { rect.X, y, rect.W, 20.0f }, title, theme.Text, theme.FontSizeBody);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.params.header");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "group";
			node.Label = title;
			if (m_ShaderIsLibrary)
			{
				node.Value = Wui::Tr("panel.material.shader.library.params_hidden",
					"library file — //! param lines are not shown here");
				node.Tooltip = Wui::Tr("panel.material.shader.library.tooltip",
					"A material function library has no Evaluate entry, is never compiled or baked on its "
					"own, and is used by materials through #include. Its functions are pure: resources "
					"(Sampler2D) and values come from the material as parameters.");
			}
			else
			{
				node.Value = std::to_string(m_ShaderParams.size())
					+ Wui::Tr("panel.material.shader.params.declared", " declared parameters");
				node.Tooltip = Wui::Tr("panel.material.shader.params.tooltip",
					"Parameters declared by the //! param annotations in this file. Editing a value here "
					"rewrites the annotation default (the file stays the single source of truth).");
			}
			node.Rect = { rect.X, y, std::max(40.0f, rect.W), 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		y += 22.0f;
		if (!m_ShaderParseError.empty() && !m_ShaderIsLibrary)
		{
			const std::string error = Wui::Tr("panel.material.shader.parse_error", "Annotation error: ") + m_ShaderParseError;
			Wui::LiteralLabel(ctx, { rect.X, y, rect.W, 20.0f }, error, theme.Danger, theme.FontSizeSmall);
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.parse_error");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.parse_error.label", "Parameter annotation error");
			node.Value = m_ShaderParseError;
			node.Tooltip = Wui::Tr("panel.material.shader.parse_error.tooltip",
				"The //! param annotations could not be parsed; the readable reason carries line:column. "
				"Fix the text in the code column — nothing is written to disk until you save.");
			node.Rect = { rect.X, y - 2.0f, std::max(40.0f, rect.W), 18.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			y += 20.0f;
		}
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.params.count");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.params.count.label", "Declared parameters");
			node.Value = m_ShaderIsLibrary
				? Wui::Tr("panel.material.shader.library.params_hidden",
					"library file — //! param lines are not shown here")
				: std::to_string(m_ShaderParams.size());
			node.Tooltip = title;
			node.Rect = { rect.X, y, std::max(40.0f, rect.W), 14.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		y += 18.0f;

		if (m_ShaderIsLibrary)
		{
			const std::string notice = Wui::Tr("panel.material.shader.library.notice",
				"Material function library: no Evaluate entry — it is not baked on its own; materials "
				"use it through #include. You can still edit and save it here.");
			const float noticeWidth = std::max(0.0f, rect.W - theme.PadSmall);
			const float noticeTop = y;
			const float noticeHeight = std::max(0.0f, rect.Y + rect.H - y - 38.0f);
			const Wui::WuiRect noticeRect { rect.X, y, noticeWidth, noticeHeight };
			if (Wui::MeasureWrappedTextHeight(notice, noticeWidth, theme.FontSizeSmall) <= noticeHeight)
				y += Wui::LabelWrapped(ctx, { rect.X, y }, notice, noticeWidth, theme.TextMuted, theme.FontSizeSmall, theme);
			else
			{
				Wui::LiteralLabel(ctx, noticeRect, notice, theme.TextMuted, theme.FontSizeSmall);
				y += noticeHeight;
			}
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.library.notice");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = title;
			node.Value = notice;
			node.Tooltip = Wui::Tr("panel.material.shader.library.tooltip",
				"A material function library has no Evaluate entry, is never compiled or baked on its "
				"own, and is used by materials through #include. Its functions are pure: resources "
				"(Sampler2D) and values come from the material as parameters.");
			node.Rect = { rect.X, noticeTop - 2.0f, noticeWidth, std::max(18.0f, y - noticeTop) };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			y += 6.0f;
		}

		const Wui::WuiRect content { rect.X, y, rect.W, std::max(20.0f, rect.Y + rect.H - y - 38.0f) };
		static const std::vector<MaterialParamDecl> kNoShaderParams;
		const std::vector<MaterialParamDecl>& paramRows =
			m_ShaderIsLibrary ? kNoShaderParams : m_ShaderParams;
		const std::string defaultGroupLabel =
			Wui::Tr("panel.material.shader.params.group.default", "Parameters");
		std::vector<std::string> groups;
		for (const MaterialParamDecl& decl : paramRows)
		{
			const std::string group = decl.Group.empty() ? defaultGroupLabel : decl.Group;
			if (std::find(groups.begin(), groups.end(), group) == groups.end())
				groups.push_back(group);
		}
		const float contentHeight = static_cast<float>(groups.size()) * 20.0f
			+ [&]
			{
				float rows = 0.0f;
				for (const MaterialParamDecl& decl : paramRows)
				{
					if (decl.Type == ParamType::Texture2D)
					{
						const float labelWidthIn = std::min(140.0f, std::max(70.0f, content.W * 0.34f));
						const bool withError = !Editor::TextureInlineWarning(decl.Default).empty();
						rows += TextureRowLayoutFor(theme,
							std::max(60.0f, content.W - labelWidthIn - 16.0f),
							std::max(40.0f, content.W), withError).Height;
						continue;
					}
					rows += ShaderParamRowHeight(decl.Type, 26.0f);
				}
				return rows;
			}() + 4.0f;
		Wui::BeginScrollArea(ctx, content, contentHeight, m_ScrollY, theme);
		float cursor = content.Y + 2.0f - m_ScrollY;
		std::string currentGroup;
		bool groupOpen = true;
		bool textureCommitted = false;
		for (const MaterialParamDecl& decl : paramRows)
		{
			const std::string group = decl.Group.empty()
				? defaultGroupLabel : decl.Group;
			if (group != currentGroup)
			{
				currentGroup = group;
				auto found = m_ShaderGroupOpen.find(group);
				if (found == m_ShaderGroupOpen.end())
					found = m_ShaderGroupOpen.emplace(group, true).first;
				groupOpen = found->second;
				const Wui::WuiRect headerRect { content.X, cursor, std::max(40.0f, content.W), 20.0f };
				const bool hovered = ctx.IsHovered(headerRect);
				Wui::HoverRow(ctx, headerRect, hovered, false, theme, 4.0f);
				Wui::LiteralLabel(ctx, { headerRect.X + theme.PadSmall, cursor, headerRect.W - 2.0f * theme.PadSmall, headerRect.H },
					(groupOpen ? "v " : "> ") + group, theme.TextMuted, theme.FontSizeSmall);
				if (hovered)
					ctx.SetCursor(Wui::WuiCursor::Hand);
				if (PanelTargets::Action(ctx, "material.shader.group." + group + "/" + decl.Name,
					headerRect, group, theme, true, PanelTargets::Id(m_Path), "section").Activated)
					groupOpen = found->second = !found->second;
				Wui::Tooltip(ctx, headerRect, Wui::Tr("panel.material.shader.params.group.tooltip",
					"Group name written in the annotation: group(\"…\"). Click to expand or collapse."));
				cursor += 20.0f;
				if (!groupOpen)
					continue;
			}
			if (!groupOpen)
				continue;
			const std::string label = decl.Label.empty() ? decl.Name : decl.Label;
			const float labelWidthIn = std::min(140.0f, std::max(70.0f, content.W * 0.34f));
			const std::string rowRawValue = decl.Default;
			const std::string rowWarning = decl.Type == ParamType::Texture2D
				? Editor::TextureInlineWarning(rowRawValue) : std::string();
			const TextureRowLayout layout = decl.Type == ParamType::Texture2D
				? TextureRowLayoutFor(theme, std::max(60.0f, content.W - labelWidthIn - 16.0f),
					std::max(40.0f, content.W), !rowWarning.empty())
				: TextureRowLayout { false, ShaderParamRowHeight(decl.Type, 26.0f) };
			const float rowHeight = layout.Height;
			const Wui::WuiRect rowRect { content.X, cursor, std::max(40.0f, content.W), rowHeight };
			const float labelWidth = layout.StackLabel ? std::max(40.0f, content.W - 8.0f) : labelWidthIn;
			const float controlX = layout.StackLabel ? content.X : content.X + labelWidth + 8.0f;
			const float controlHeight = decl.Type == ParamType::Texture2D
				? 20.0f : std::max(22.0f, rowHeight - 4.0f);
			const Wui::WuiRect controlRect { controlX, cursor + (layout.StackLabel ? 18.0f : 0.0f),
				layout.StackLabel ? std::max(40.0f, content.W)
					: std::max(60.0f, content.W - labelWidth - 16.0f), controlHeight };
			NoteFocusOwningRect(controlRect);
			Wui::Label(ctx, { content.X, layout.StackLabel ? cursor : cursor + 4.0f },
				EllipsizeToWidth(ctx, label, labelWidth, 12.0f), theme.Text, 12.0f);
			std::string rowValue = decl.Default;
			if (ctx.Input().MouseDown[0] && m_ShaderPendingParamName == decl.Name
				&& !m_ShaderPendingParamValue.empty())
				rowValue = m_ShaderPendingParamValue;
			std::string valueText = rowValue;
			if (DrawShaderParamControl(ctx, host, theme, decl, controlRect, rowValue, &valueText))
			{
				if (m_ShaderPendingParamName != decl.Name || m_ShaderPendingParamValue != valueText)
				{
					m_ShaderPendingRevision = m_ShaderBuffer.Revision();
					m_ShaderPendingParamName = decl.Name;
					m_ShaderPendingParamValue = valueText;
				}
				if (decl.Type == ParamType::Texture2D)
					textureCommitted = true;
				else if (ctx.Input().MouseDown[0])
					ApplyShaderParamLivePreview(decl, valueText);
			}
			std::string doc = Wui::Tr("panel.material.shader.param.type", "Type: ")
				+ ParamTypeName(decl.Type);
			if (decl.Type == ParamType::Float || decl.Type == ParamType::Int)
				doc += "\n" + Wui::Tr("panel.material.shader.param.range", "Range: ")
					+ FormatParamFloatText(decl.Min) + " .. " + FormatParamFloatText(decl.Max);
			if (!decl.Unit.empty())
				doc += "\n" + Wui::Tr("panel.material.shader.param.unit", "Unit: ") + decl.Unit;
			doc += "\n" + Wui::Tr("panel.material.shader.param.default", "Default (from the annotation): ")
				+ decl.Default;
			if (decl.Type == ParamType::Texture2D)
			{
				const std::string textureDoc = Editor::TextureRefDoc(decl.Default);
				if (!textureDoc.empty())
					doc += "\n" + textureDoc;
			}
			const std::string rowDoc = ShaderParamRowTooltip(decl, doc);
			Wui::Tooltip(ctx, rowRect, rowDoc);
			RegisterShaderParamDocNode(decl, label, rowRect);
			if (decl.Type == ParamType::Texture2D && !decl.Default.empty())
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId(("material.param." + decl.Name + ".path").c_str());
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "text";
				node.Label = label + Wui::Tr("panel.material.texture.ref.path_label", " — path");
				node.Value = decl.Default;
				node.Tooltip = Editor::TextureRefDoc(decl.Default);
				node.Rect = { content.X, cursor + rowHeight - 2.0f, std::max(20.0f, content.W), 2.0f };
				node.Enabled = true;
				node.Interactive = false;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
			}
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId(("material.param." + decl.Name + ".source").c_str());
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "text";
				node.Label = label + Wui::Tr("panel.material.shader.param.source.label", " — source");
				node.Value = "shader-default";
				node.Tooltip = rowDoc;
				node.Rect = { content.X, cursor, 2.0f, rowHeight };
				node.Enabled = true;
				node.Interactive = false;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
			}
			cursor += rowHeight;
		}
		Wui::EndScrollArea(ctx);
		if (contentHeight > content.H + 1.0f)
		{
			const float maxScroll = std::max(0.0f, contentHeight - content.H);
			const float trackHeight = std::max(24.0f, content.H - 8.0f);
			const float thumbHeight = std::max(24.0f, trackHeight * (content.H / contentHeight));
			const float offset = maxScroll > 0.0f ? (m_ScrollY / maxScroll) * (trackHeight - thumbHeight) : 0.0f;
			const Wui::WuiRect track { content.X + content.W - 3.0f, content.Y + 4.0f, 2.0f, trackHeight };
			Wui::PanelBackground(ctx, track, theme.TrackBg, 1.0f);
			Wui::PanelBackground(ctx, { track.X, track.Y + offset, 2.0f, thumbHeight },
				theme.Selection, 1.0f);
		}
		// The public numeric controls own their gestures. Coalesce a held
		// edit into one source rewrite, including a release outside the row.
		if (!m_ShaderPendingParamName.empty() && (textureCommitted || !ctx.Input().MouseDown[0]))
		{
			const std::string pendingName = m_ShaderPendingParamName;
			std::string pendingValue = m_ShaderPendingParamValue;
			m_ShaderPendingParamName.clear();
			m_ShaderPendingParamValue.clear();
			const MaterialParamDecl* pendingDecl = FindParamDecl(m_ShaderParams, pendingName);
			// Texture choices were already validated and (for source images) imported on commit.
			const std::string importNote = std::move(m_TextureChoiceNote);
			m_TextureChoiceNote.clear();
			const bool written = m_ShaderPendingRevision == m_ShaderBuffer.Revision() && pendingDecl != nullptr
				&& WriteShaderParamDefault(*pendingDecl, pendingValue);
			if (written && !importNote.empty())
				m_ShaderStatus = importNote;
			if (!written)
				ApplyShaderDefaultsToPreview();
		}
		if (paramRows.empty() && m_ShaderParseError.empty() && !m_ShaderIsLibrary)
		{
			const auto message = Wui::Tr("panel.material.shader.params.none",
				"This shader declares no parameters yet — add //! param lines in the code column.");
			if (Wui::MeasureWrappedTextHeight(message, content.W, theme.FontSizeSmall) <= content.H)
				Wui::LabelWrapped(ctx, { content.X, content.Y }, message, content.W, theme.TextMuted, theme.FontSizeSmall, theme);
			else
				Wui::LiteralLabel(ctx, content, message, theme.TextMuted, theme.FontSizeSmall);
		}
		const float statusY = rect.Y + rect.H - 18.0f;
		const float compileStatusY = statusY - 14.0f;
		const std::string compileStatus = ShaderCompileStatusLine();
		if (!compileStatus.empty())
		{
			Wui::Label(ctx, { rect.X + 2.0f, compileStatusY },
				EllipsizeToWidth(ctx, compileStatus, std::max(40.0f, rect.W - 4.0f), 11.0f),
				m_ShaderCompileFailed ? theme.Danger : theme.TextMuted, 11.0f);
		}
		{
			const std::string firstHelp = m_ShaderDiagnostics.empty()
				? std::string() : ShaderDiagnosticHelp(m_ShaderDiagnostics.front());
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.compile.status");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.compile.status.label", "Shader compile status");
			node.Value = compileStatus;
			node.Tooltip = firstHelp.empty() ? compileStatus : (compileStatus + "\n" + firstHelp);
			node.Rect = { rect.X, compileStatusY - 2.0f, rect.W, 14.0f };
			Wui::Tooltip(ctx, node.Rect, node.Tooltip);
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		std::string status = m_ShaderStatus;
		{
			const int zoomPercent = static_cast<int>(std::lround(m_ShaderZoom * 100.0f));
			if (zoomPercent != 100 || ShaderWallClockSeconds() < m_ShaderZoomIndicatorUntil)
				status += "   " + Wui::TrFormat("panel.material.shader.zoom", "Font {percent}%",
					{ { "percent", std::to_string(zoomPercent) } });
		}
		Wui::Label(ctx, { rect.X + 2.0f, statusY },
			EllipsizeToWidth(ctx, status, std::max(40.0f, rect.W - 4.0f), 11.0f),
			m_ShaderStatusIsError ? theme.Danger : theme.TextMuted, 11.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.status");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.status.label", "Status");
			node.Value = status;
			node.Tooltip = status;
			node.Rect = { rect.X, statusY - 2.0f, rect.W, 16.0f };
			Wui::Tooltip(ctx, node.Rect, status);
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		if (!m_ShaderDiagnostics.empty())
		{
			const std::string firstDiagnostic = FormatShaderDiagnostic(m_ShaderDiagnostics.front());
			const std::string firstDiagnosticHelp = ShaderDiagnosticHelp(m_ShaderDiagnostics.front());
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.diagnostics");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.diagnostics", "Compiler diagnostics");
			node.Value = firstDiagnostic;
			node.Tooltip = firstDiagnosticHelp.empty()
				? firstDiagnostic : (firstDiagnostic + "\n" + firstDiagnosticHelp);
			node.Rect = { rect.X, compileStatusY - 16.0f, std::max(40.0f, rect.W - 4.0f), 14.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		return y - rect.Y;
	}


void MaterialEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		m_HistoryReadOnly = host.IsReadOnlyMode();
		if (IsLocalMaterial() && m_LocalTarget.Valid(host))
			ctx.SetEditBinding(EditorShell::SceneEditKey(m_LocalTarget.Object.GetScene()),
				m_LocalTarget.ObjectId, Wui::HashId(m_LocalTarget.Key().c_str()));
		else if (!m_ShaderMode)
			ctx.SetEditBinding(Wui::HashId(m_PanelId.c_str()), Wui::HashId(m_Path.c_str()));
		PollReferencesScan();
		if (std::getenv("WLD_TRACE_3D"))
		{
			static int tracedPanel = 0;
			if (tracedPanel < 16)
			{
				tracedPanel++;
				WLD_CORE_INFO("[material-ui] panel OnRender panel='{0}' rect=({1},{2},{3},{4}) material={5}",
					m_PanelId, rect.X, rect.Y, rect.W, rect.H, static_cast<int>(m_Material ? 1 : 0));
			}
		}
		const Wui::WuiTheme& theme = host.Theme();
		// Declare panel chrome first. Later fields, scrollbars and children
		// own their own gestures and cannot trigger a blank-space dismissal.
		const auto blank = ctx.RouteDragTarget(Wui::HashId("material.blank"), rect, "background",
			true, Wui::HashId(m_Path.c_str()));
		const Wui::WuiId focusAtFrameStart = blank.Pressed ? ctx.Focus() : 0;
		m_FocusOwningRects.clear();
		if (blank.Pressed && !focusAtFrameStart)
		{
			// Numeric previews have a different edit binding from this document.
			// A routed background press must also release that nested focus.
			for (const auto* side : { "base", "current", "linked" })
			{
				const auto priorBinding = ctx.SetEditBinding(Wui::WuiContext::TransientEditDocument,
					PanelTargets::Id(m_PanelId + "/preview/" + side));
				if (ctx.Focus()) ctx.SetFocus(0);
				ctx.SetEditBinding(priorBinding);
			}
		}

		// Persist follows the panel across mounts. Never reuse a popup anchor
		// or a captured drag after a move, DPI change or external resize.
		struct Placement { Wui::WuiRect Bounds; uint64_t Mount; float Scale; };
		auto& prior = ctx.Persist<Placement>(Wui::HashId("material.workspace.placement"), {});
		const float scale = Wui::UiScale();
		if (prior.Mount && (prior.Mount != ctx.Mount() || prior.Scale != scale
			|| prior.Bounds.X != rect.X || prior.Bounds.Y != rect.Y || prior.Bounds.W != rect.W || prior.Bounds.H != rect.H))
		{
			if (prior.Mount != ctx.Mount()) m_FieldPopup = 0; // The old mount retired its own fields.
			CloseDocumentMenus(ctx, m_PanelId);
			RetireMaterialControls(ctx, true);
		}
		prior = { rect, ctx.Mount(), scale };
		// A resize, tab switch or shader reload can unmount the control that normally
		// dismisses its own popup. Only dismiss a popup previously drawn by this panel.
		struct FieldPopupFrame
		{
			Wui::WuiContext& Context;
			Wui::WuiId Previous;
			Wui::WuiId& Mounted;
			~FieldPopupFrame()
			{
				if (Previous && Previous != Mounted && Context.IsPopupOpen(Previous))
					Context.ClosePopup(Previous);
			}
		} fieldPopup { ctx, m_FieldPopup, m_FieldPopup };
		m_FieldPopup = 0;

		if (IsLocalMaterial())
		{
			DrawLocalMaterial(ctx, rect, host);
			ResetFocusAfterPanelBlankClick(ctx, rect, focusAtFrameStart);
			return;
		}
		if (m_ShaderMode)
		{
			if (!m_ShaderPendingParamName.empty() && (PanelTargets::PointerCancelled(ctx)
				|| m_ShaderPendingRevision != m_ShaderBuffer.Revision()))
			{
				m_ShaderPendingParamName.clear();
				m_ShaderPendingParamValue.clear();
				ApplyShaderDefaultsToPreview();
			}
			DrawShaderDocument(ctx, rect, host);
			ResetFocusAfterPanelBlankClick(ctx, rect, focusAtFrameStart);
			return;
		}
		const bool panelModal = HasPanelModal();
		if (panelModal)
			Wui::BeginModalInputBlock(ctx);
		if (!m_Material)
		{
			CloseDocumentMenus(ctx, m_PanelId);
			RetireMaterialControls(ctx, false);
			const std::string message = m_LoadError.empty()
				? Wui::Tr("panel.material.none_open",
					"No material open: double-click a .wmat file in the Content Browser")
				: Wui::Tr("panel.material.status.load_failed", "Load failed: ") + m_LoadError;
			Wui::Label(ctx, { rect.X + 10.0f, rect.Y + 10.0f },
				EllipsizeToWidth(ctx, message, std::max(40.0f, rect.W - 20.0f), 13.0f),
				m_LoadError.empty() ? theme.TextMuted : theme.Danger, 13.0f);
			if (!m_LoadError.empty())
			{
				const Wui::WuiRect errorRect { rect.X + 8.0f, rect.Y + 6.0f,
					std::max(40.0f, rect.W - 16.0f), 24.0f };
				RegisterReadOnlyNode(Wui::HashId("material.load_error"),
					Wui::Tr("panel.material.load_error", "Load error"), m_LoadError, errorRect, message);
				Wui::Tooltip(ctx, errorRect, message);
			}
			if (panelModal)
				Wui::EndModalInputBlock(ctx);
			ResetFocusAfterPanelBlankClick(ctx, rect, focusAtFrameStart);
			return;
		}
		RecordMaterialChange(ctx.Input().MouseDown[0]);
		SyncAssetParents();
		if (m_PendingMaterialSave)
		{
			m_PendingMaterialSave = false;
			SaveCurrent(host);
		}
		const float headerHeight = DrawHeader(ctx, { rect.X, rect.Y, rect.W, kHeaderBaseHeight }, host);
		DrawMaterialBody(ctx, { rect.X, rect.Y + headerHeight, rect.W,
			std::max(0.0f, rect.H - headerHeight) }, host);
		if (panelModal)
		{
			Wui::EndModalInputBlock(ctx);
			DrawSaveAsModal(ctx, host);
			DrawTemplateModal(ctx, host);
			DrawReloadModal(ctx, host);
		}
		RecordMaterialChange(ctx.Input().MouseDown[0]);
		ResetFocusAfterPanelBlankClick(ctx, rect, focusAtFrameStart);
	}


void MaterialEditorPanel::RetireMaterialControls(Wui::WuiContext& ctx, bool cancelPointer)
{
	if (m_FieldPopup)
	{
		ctx.ClosePopup(m_FieldPopup);
		m_FieldPopup = 0;
	}
	ClosePreviewTools(ctx);
	CloseLevelMenu(ctx);
	m_Orbiting = m_CurrentView.Orbiting = m_BaseView.Orbiting = false;
	if (cancelPointer && m_ShaderMode && !m_ShaderPendingParamName.empty())
	{
		m_ShaderPendingParamName.clear();
		m_ShaderPendingParamValue.clear();
		ApplyShaderDefaultsToPreview();
	}
	if (cancelPointer && ctx.KeyboardPanel() == ctx.BindingScope())
	{
		ctx.ConsumePointerClick(0);
		ctx.ConsumePointerClick(1);
		ctx.Input().Wheel = 0.0f;
	}
}

void MaterialEditorPanel::DrawMaterialBody(Wui::WuiContext& ctx, const Wui::WuiRect& body, PanelHost& host)
{
	// Validation and references describe the document, including while a
	// different inspector page is mounted.
	const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	if (m_ValidationPath != m_Path || m_ValidationRevision != m_Material->GetRevision()
		|| m_FieldLocale != Wui::LocalizationGeneration() || (!m_Orbiting && now - m_ValidationTime > 1.0))
		RefreshValidation(now);
	if (!IsLocalMaterial() && !m_Orbiting && (m_RefsPath != m_Path || now - m_RefsTime > kRefsTtlSeconds))
		RefreshReferences(now, false);
	if (m_Validation.empty()) m_FieldIssuesOpen = false;
	PumpPreviewSurfaces();

	const auto& theme = host.Theme();
	const float pad = theme.Pad, gap = theme.PadSmall, control = theme.ControlHeight;
	const Wui::WuiRect row { body.X + pad, body.Y + gap, body.W - 2.0f * pad, body.H - gap - pad };
	if (row.W <= 0.0f || row.H < control)
	{
		RetireMaterialControls(ctx, false);
		return;
	}

	// The host has already removed the document header and converted to logical
	// pixels. Reserve the scroll rail even when the current page does not need it.
	const bool floating = ctx.WindowKey().rfind("float:", 0) == 0;
	const float columnsWidth = row.W - pad;
	const float scrollRail = pad;
	const float tabRow = control + gap;
	// A usable stack has a toolbar, a 192 px image at the default theme size,
	// an inspector tab bar and six form rows. Neither page contents nor camera
	// aspect participate in the layout decision.
	const float minPreview = tabRow + 2.0f * pad + 8.0f * control;
	const float minInspector = tabRow + 6.0f * (control + pad);
	constexpr int columns = 0, stacked = 1, single = 2;
	constexpr float recovery = 16.0f;
	const int previous = m_MaterialLayout;
	const bool fitsColumns = columnsWidth - scrollRail >= kMaterialSplitMinWidth + (previous > columns ? recovery : 0.0f);
	const bool fitsStack = row.H >= minPreview + pad + minInspector + (previous == single ? recovery : 0.0f);
	m_MaterialLayout = fitsColumns ? columns : fitsStack ? stacked : single;
	if (previous >= 0 && previous != m_MaterialLayout)
	{
		RetireMaterialControls(ctx, true);
		if (m_MaterialLayout == single)
		{
			m_PreviewInlineSettings = m_MaterialInspectorPage == 1;
			if (m_PreviewInlineSettings || (m_LevelPreview && !floating)) m_MaterialNarrowPage = 1;
		}
		else if (previous == single)
		{
			m_MaterialInspectorPage = m_MaterialNarrowPage == 1 && m_PreviewInlineSettings ? 1 : 0;
			m_PreviewInlineSettings = false;
		}
	}

	const auto properties = Wui::Tr("panel.material.tab.properties", "Material properties");
	const auto tabs = [&](const char* key, const Wui::WuiRect& bar, const std::string& other, int& page)
	{
		const auto id = Wui::HashId(key);
		NoteFocusOwningRect(bar);
		const bool changed = Wui::TabBar(ctx, id, bar, { properties, other }, page, theme);
		// Keep TabBar's focus and selected value, including its child focus.
		auto& access = Wui::WuiAccessibility::Get();
		if (const auto* original = access.Find(id))
		{
			auto named = *original;
			named.Label = properties + " / " + other;
			access.Register(named);
		}
		return changed;
	};

	if (m_MaterialLayout == single)
	{
		// A floating preview may still be visible in the main viewport. Its
		// stop command must remain reachable even on the properties page.
		const auto* shell = floating && m_LevelPreview ? dynamic_cast<EditorShell*>(&host) : nullptr;
		const float stopWidth = control + gap;
		const bool keepScene = shell && shell->IsViewportRendered() && row.W >= 3.0f * stopWidth;
		const Wui::WuiRect bar { row.X, row.Y, row.W - (keepScene ? stopWidth + gap : 0.0f), control };
		if (tabs("material.narrow.tabs", bar, Wui::Tr("panel.material.preview", "Preview"), m_MaterialNarrowPage))
		{
			RetireMaterialControls(ctx, false);
			if (m_MaterialNarrowPage == 0) m_PreviewInlineSettings = false;
		}
		const Wui::WuiRect view { row.X, row.Y + tabRow, row.W, row.H - tabRow };
		if (m_MaterialNarrowPage == 1 && view.H >= control)
		{
			DrawPreview(ctx, view, host);
			return;
		}
		CloseLevelMenu(ctx);
		m_Orbiting = m_CurrentView.Orbiting = m_BaseView.Orbiting = false;
		if (keepScene)
			DrawScenePreviewToggle(ctx, { row.X + row.W - stopWidth, row.Y, stopWidth, control }, host);
		if (view.H >= control)
		{
			const Wui::ClipScope clip(ctx, view);
			DrawParameters(ctx, view, host);
		}
		return;
	}

	Wui::WuiRect preview, inspector;
	if (m_MaterialLayout == columns)
	{
		// Both panes, the splitter hit target and its accessibility value use the same
		// frame's width. Only explicit gestures change the preference for the next frame.
		float& preferred = floating ? m_FloatingParamsWidth : m_DockedParamsWidth;
		const float defaultWidth = floating ? kFloatingParamsWidth : kDockedParamsWidth;
		const float maximum = std::min(kSplitterMaxParamsWidth, columnsWidth - kSplitterMinPreviewWidth);
		const float paramsWidth = std::clamp(preferred > 0.0f ? preferred : defaultWidth, kSplitterMinParamsWidth, maximum);
		const float previewWidth = columnsWidth - paramsWidth;
		const float splitX = row.X + previewWidth + pad * 0.5f;
		constexpr float hitWidth = 6.0f; // Wui::Splitter's centered hit band.
		const Wui::WuiRect band { splitX - hitWidth * 0.5f, row.Y, hitWidth, row.H };
		const auto splitterId = Wui::HashId("material.splitter");
		NoteFocusOwningRect(band);
		float nextWidth = paramsWidth;
		bool reset = false;
		const bool changed = Wui::Splitter(ctx, splitterId, band, true, nextWidth,
			kSplitterMinParamsWidth, maximum, theme, true, &reset);
		if (reset) preferred = 0.0f;
		else if (changed) preferred = nextWidth;

		const auto tip = Wui::Tr("panel.material.splitter.tooltip",
			"Drag or use the left and right arrow keys to resize the parameters (320–480 px). "
			"The preview keeps at least 280 px. Double-click to reset to 416 px when docked or "
			"352 px when floating. Each window remembers its own width.");
		Wui::Tooltip(ctx, band, tip);
		Wui::DrawFocusRing(ctx, band, splitterId, theme);
		AnnotateNode(ctx, splitterId, Wui::Tr("panel.material.splitter", "Preview / Parameters"), tip);
		preview = { row.X, row.Y, previewWidth, row.H };
		inspector = { row.X + previewWidth + pad, row.Y, paramsWidth, row.H };
	}
	else
	{
		const float previewHeight = std::clamp(std::floor((row.H - pad) * 0.5f), minPreview, row.H - pad - minInspector);
		preview = { row.X, row.Y, row.W, previewHeight };
		inspector = { row.X, row.Y + previewHeight + pad, row.W, row.H - previewHeight - pad };
	}

	// Preview tools can request the settings page. Resolve that request before
	// painting the tab bar so both it and its visible content agree this frame.
	const int pageBeforeTools = m_MaterialInspectorPage;
	const bool editingBeforeTools = ctx.IsTextInputActive();
	DrawPreview(ctx, preview, host);
	if (!editingBeforeTools && ctx.IsTextInputActive()) m_MaterialNarrowPage = 1;
	const Wui::WuiRect bar { inspector.X, inspector.Y, inspector.W, control };
	const auto settings = Wui::Tr("panel.material.tab.preview_settings", "Preview settings");
	if (tabs("material.inspector.tabs", bar, settings, m_MaterialInspectorPage) || pageBeforeTools != m_MaterialInspectorPage)
	{
		RetireMaterialControls(ctx, false);
		m_MaterialNarrowPage = m_MaterialInspectorPage;
	}
	const Wui::WuiRect page { inspector.X, inspector.Y + tabRow, inspector.W, inspector.H - tabRow };
	if (page.H < control) return;
	const Wui::ClipScope clip(ctx, page);
	if (m_MaterialInspectorPage == 1)
		DrawPreviewSettings(ctx, page, host);
	else
	{
		const bool editingBeforeFields = ctx.IsTextInputActive();
		DrawParameters(ctx, page, host);
		if (!editingBeforeFields && ctx.IsTextInputActive()) m_MaterialNarrowPage = 0;
	}
}
}
