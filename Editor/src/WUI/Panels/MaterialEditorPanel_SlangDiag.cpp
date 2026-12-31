#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


std::string MaterialEditorPanel::ShaderDiagnosticCode(const std::string& message){
		const size_t open = message.find("[E");
		if (open == std::string::npos)
			return {};
		const size_t close = message.find(']', open + 1);
		if (close == std::string::npos || close < open + 3)
			return {};
		const std::string code = message.substr(open + 1, close - open - 1);
		for (const char character : code)
			if (!std::isalnum(static_cast<unsigned char>(character)))
				return {};
		return code;
	}


MaterialEditorPanel::ShaderDiagnosticClass MaterialEditorPanel::ClassifyShaderDiagnostic( const ShaderDiagnostic& diagnostic){
		const std::string code = ShaderDiagnosticCode(diagnostic.Message);
		const bool mentionsSampler = diagnostic.Message.find("SamplerState") != std::string::npos
			|| diagnostic.Message.find("SamplerComparisonState") != std::string::npos;
		if (code == "E30019" || code == "E39999")
			return mentionsSampler ? ShaderDiagnosticClass::Sampler : ShaderDiagnosticClass::Truncation;
		if (code == "E20002")
			return ShaderDiagnosticClass::Syntax;
		if (code == "E41009" || code == "E41010")
			return ShaderDiagnosticClass::MissingReturn;
		if (code == "E38000")
			return ShaderDiagnosticClass::Entry;
		if (code == "E31000" || code == "E39029")
			return ShaderDiagnosticClass::Sampler;
		return ShaderDiagnosticClass::Other;
	}


std::string MaterialEditorPanel::ShaderDiagnosticHelp(const ShaderDiagnostic& diagnostic){
		switch (ClassifyShaderDiagnostic(diagnostic))
		{
			case ShaderDiagnosticClass::Truncation:
				return Wui::Tr("panel.material.shader.diag.help.truncation",
					"Strict types: Slang has no implicit width conversion, so a float4 assigned/returned "
					"as float3 is an error. Fix: truncate explicitly -- `v.xyz` / `v.rgb` -- or "
					"construct the target type.");
			case ShaderDiagnosticClass::Syntax:
				return Wui::Tr("panel.material.shader.diag.help.syntax",
					"Syntax error: the compiler could not parse this line (missing/extra `;` `{` `}` "
					"`(` `)`, or a stray token at the caret). Fix: check the caret position and the "
					"brace/paren balance around it.");
			case ShaderDiagnosticClass::MissingReturn:
				return Wui::Tr("panel.material.shader.diag.help.missing_return",
					"Non-void function must return a value on every path. Fix: end it with "
					"`return <value>;` (every field of `Surface` is optional, the function itself is not).");
			case ShaderDiagnosticClass::Sampler:
				return Wui::Tr("panel.material.shader.diag.help.sampler",
					"Combined-sampler misuse: a texture parameter becomes `Sampler2D` and is sampled as "
					"`Tex.Sample(uv)` -- there is no separate sampler argument, and the old "
					"`register(...)` / `[[vk::combinedImageSampler]]` are not supported. Fix: drop the "
					"sampler argument and use explicit `[[vk::binding(N, S)]]`.");
			case ShaderDiagnosticClass::Entry:
				return Wui::Tr("panel.material.shader.diag.help.entry",
					"Missing entry point: the wrapper could not find the expected entry function (e.g. "
					"`PSMain`). Fix: keep the file's `Evaluate()` signature fixed and do not rename or "
					"remove engine-provided entry points / functions.");
			case ShaderDiagnosticClass::Other:
			default:
				return {};
		}
	}


void MaterialEditorPanel::RecordShaderDiskStamp(const std::string& text){
		(void)text;
		m_ShaderDiskStampValid = false;
		m_ShaderDiskSize = 0;
		if (m_ShaderPath.empty())
			return;
		const std::filesystem::path diskPath = ContentRootPath() / m_ShaderPath;
		std::error_code stampError;
		const std::filesystem::file_time_type writeTime =
			std::filesystem::last_write_time(diskPath, stampError);
		if (stampError)
			return;
		const uintmax_t size = std::filesystem::file_size(diskPath, stampError);
		if (stampError)
			return;
		m_ShaderDiskWriteTime = writeTime;
		m_ShaderDiskSize = size;
		m_ShaderDiskStampValid = true;
	}


void MaterialEditorPanel::DispatchShaderCompile(const std::string& source){
		ShaderCompileRequest request;
		request.Serial = ++m_ShaderCompileSerial;
		request.Source = source;
		request.Target = ShaderBackendIsVulkan()
			? SurfaceShaderBackend::VulkanSpirV : SurfaceShaderBackend::OpenGLSpirV;
		request.PermutationKey = m_ShaderPath;
		request.IncludeRoots = SurfaceIncludeRoots(ContentRootPath(), m_ShaderPath);
		{
			std::lock_guard<std::mutex> lock(m_ShaderCompileMutex);
			m_ShaderCompileRequest = std::move(request);
			m_ShaderCompileRequestPending = true;
			m_ShaderCompileResultReady = false;
		}
		m_ShaderCompileInFlight = true;
		m_ShaderCompileDispatchedTime = ShaderWallClockSeconds();
		m_ShaderCompileCv.notify_one();
		WLD_CORE_INFO("[material-ui] shader compile dispatch #{0} ({1} bytes) key='{2}'",
			m_ShaderCompileSerial, source.size(), m_ShaderPath);
	}


void MaterialEditorPanel::ShaderCompileWorkerLoop(){
		for (;;)
		{
			ShaderCompileRequest request;
			{
				std::unique_lock<std::mutex> lock(m_ShaderCompileMutex);
				m_ShaderCompileCv.wait(lock, [this]
				{
					return m_ShaderCompileThreadStop || m_ShaderCompileRequestPending;
				});
				if (m_ShaderCompileThreadStop)
					return;
				request = std::move(m_ShaderCompileRequest);
				m_ShaderCompileRequestPending = false;
			}
			const SurfaceCompileResult result =
				MaterialSurfaceCompiler::CompileSurface(request.Source, request.PermutationKey,
					request.Target, request.IncludeRoots);
			ShaderCompileOutcome outcome;
			outcome.Serial = request.Serial;
			outcome.Success = result.Success;
			outcome.CacheHit = result.CacheHit;
			outcome.Source = request.Source;
			outcome.Artifact = result.Artifact;
			outcome.RawToolOutput = result.RawToolOutput;
			outcome.ElapsedMs = result.ElapsedMilliseconds;
			outcome.Diagnostics.reserve(result.Diagnostics.size());
			for (const SurfaceDiagnostic& diagnostic : result.Diagnostics)
			{
				ShaderDiagnostic entry;
				entry.Severity = diagnostic.Severity;
				entry.Message = diagnostic.Message;
				entry.InUserSource = diagnostic.InUserSource;
				entry.Line = static_cast<int>(diagnostic.InUserSource ? diagnostic.UserLine : diagnostic.Line);
				entry.Column = static_cast<int>(diagnostic.InUserSource
					? diagnostic.UserColumn : diagnostic.Column);
				outcome.Diagnostics.push_back(std::move(entry));
			}
			{
				std::lock_guard<std::mutex> lock(m_ShaderCompileMutex);
				if (m_ShaderCompileThreadStop)
					return;
				m_ShaderCompileOutcome = std::move(outcome);
				m_ShaderCompileResultReady = true;
			}
		}
	}


void MaterialEditorPanel::PumpShaderCompile(double now){
		if (!m_ShaderMode)
			return;
		const uint64_t revision = m_ShaderBuffer.Revision();
		if (revision != m_ShaderSeenRevision)
		{
			m_ShaderSeenRevision = revision;
			if (!m_ShaderIsLibrary)
			{
				m_ShaderEditTime = now;
				m_ShaderLastEditTime = now;
			}
		}
		ShaderCompileOutcome outcome;
		bool haveOutcome = false;
		{
			std::lock_guard<std::mutex> lock(m_ShaderCompileMutex);
			if (m_ShaderCompileResultReady)
			{
				outcome = std::move(m_ShaderCompileOutcome);
				m_ShaderCompileResultReady = false;
				haveOutcome = true;
			}
		}
		if (haveOutcome)
		{
			m_ShaderCompileInFlight = false;
			if (outcome.Serial != m_ShaderCompileSerial || m_ShaderRequestedRevision != revision
				|| outcome.Source != m_ShaderBuffer.Text())
			{
				WLD_CORE_INFO("[material-ui] shader compile #{0} dropped (source changed)", outcome.Serial);
			}
			else
			{
				ApplyShaderCompileOutcome(outcome);
			}
		}
		if (m_ShaderIsLibrary)
			return;
		if (m_ShaderCompileInFlight)
			return;
		const bool sourceStale = revision != m_ShaderRequestedRevision;
		const bool debounceElapsed = m_ShaderEditTime > 0.0
			&& (now - m_ShaderEditTime) >= kShaderCompileDebounceSeconds;
		if (m_ShaderForceCompile || (sourceStale && debounceElapsed))
		{
			m_ShaderForceCompile = false;
			m_ShaderEditTime = 0.0;
			m_ShaderRequestedRevision = revision;
			DispatchShaderCompile(m_ShaderBuffer.Text());
		}
	}


bool MaterialEditorPanel::PreviewParamTableMatchesMaterial() const{
		if (!m_Material)
			return true;
		const std::vector<MaterialParamDecl>& table = m_Material->Params();
		for (const MaterialParamDecl& decl : m_ShaderParams)
		{
			const MaterialParamDecl* known = FindParamDecl(table, decl.Name);
			if (known == nullptr || known->Type != decl.Type)
				return false;
		}
		return true;
	}


void MaterialEditorPanel::ResetFocusAfterPanelBlankClick(Wui::WuiContext& ctx, const Wui::WuiRect& panelRect, Wui::WuiId focusAtFrameStart){
		if (focusAtFrameStart == 0 || ctx.Focus() != focusAtFrameStart)
			return;
		if (!ctx.HitTestRaw(panelRect, ctx.Input().MousePos))
			return;
		for (const Wui::WuiRect& rect : m_FocusOwningRects)
			if (ctx.HitTestRaw(rect, ctx.Input().MousePos))
				return;
		ctx.SetFocus(0);
	}


void MaterialEditorPanel::ApplyShaderCompileOutcome(const ShaderCompileOutcome& outcome){
		m_ShaderDiagnostics = outcome.Diagnostics;
		m_ShaderDiagnosticFirst = 0;
		m_ShaderCompileFailed = !outcome.Success;
		if (!outcome.Success)
		{
			std::string firstError;
			for (const ShaderDiagnostic& diagnostic : outcome.Diagnostics)
			{
				if (diagnostic.Severity != "error")
					continue;
				firstError = FormatShaderDiagnostic(diagnostic);
				if (m_ShaderParseError.empty() && diagnostic.InUserSource && diagnostic.Line > 0)
					m_ShaderErrorLine = diagnostic.Line;
				break;
			}
			if (firstError.empty())
			{
				firstError = outcome.Diagnostics.empty()
					? (outcome.RawToolOutput.empty()
						? Wui::Tr("panel.material.shader.compile.no_diagnostics",
							"the compiler returned no diagnostics")
						: outcome.RawToolOutput)
					: FormatShaderDiagnostic(outcome.Diagnostics.front());
			}
			m_ShaderCompileStatus = Wui::Tr("panel.material.shader.compile.failed", "Compile failed")
				+ Wui::Tr("panel.material.shader.compile.failed_hint", " — first error: ") + firstError
				+ Wui::Tr("panel.material.shader.compile.keeps_last",
					"  (the preview and the scene keep the last working pipeline)");
			WLD_CORE_WARN("[material-ui] shader compile failed key='{0}': {1}", m_ShaderPath, firstError);
			return;
		}
		if (m_ShaderParseError.empty())
			m_ShaderErrorLine = 0;
		m_ShaderLastArtifact = outcome.Artifact;
		m_ShaderLastArtifactSource = outcome.Source;
		std::string current;
		const bool savedContents = !m_ShaderDiskChangedNotice && outcome.Source == m_ShaderDiskText
			&& AssetDraftIO::Read(ContentRootPath() / m_ShaderPath, current) && current == outcome.Source;
		const std::string key = savedContents ? ShaderPathKey() : ShaderPreviewKey();
		std::string summary = Wui::Tr("panel.material.shader.compile.ok", "Compiled: ")
			+ std::to_string(outcome.Artifact.ByteSize())
			+ Wui::Tr("panel.material.shader.compile.bytes", " bytes of SPIR-V")
			+ Wui::Tr("panel.material.shader.compile.ok_elapsed", " in ")
			+ FormatShaderMilliseconds(outcome.ElapsedMs)
			+ Wui::Tr("panel.material.shader.compile.ok_key", " ms -> key ") + key;
		if (outcome.CacheHit)
			summary += Wui::Tr("panel.material.shader.compile.cached", " (cache hit)");
		if (key.empty())
		{
			m_ShaderCompileStatus = summary + Wui::Tr("panel.material.shader.compile.no_key",
				" — no Install: the shader has no logical path yet");
			return;
		}
		static const bool previewLayoutGuardDisabled = []
		{
			const char* value = std::getenv("WLD_MATERIAL_PREVIEW_LAYOUT_GUARD");
			return value != nullptr && *value != '\0' && std::string(value) == "0";
		}();
		if (!savedContents && !previewLayoutGuardDisabled && !PreviewParamTableMatchesMaterial())
		{
			m_ShaderCompileStatus = summary + Wui::Tr("panel.material.shader.params.layout_pending",
				" — the parameter set changed (added / renamed / retyped): the preview keeps the last "
				"working pipeline and the new parameters appear after Save (Ctrl+S).");
			WLD_CORE_INFO("[material-ui] preview install skipped (in-memory parameter table differs "
				"from the material's) key='{0}'", key);
			return;
		}
		const MaterialSurfaceRuntime::InstallResult install =
			MaterialSurfaceRuntime::Install(key, outcome.Artifact);
		if (install.Success)
		{
			if (m_Material)
				m_Material->SetSurfaceKeyOverride(key);
			m_ShaderInstalledKey = key;
			m_ShaderInstalledVersion = MaterialSurfaceRuntime::PublishedVersion(key);
			m_ShaderCompileStatus = summary
				+ Wui::Tr("panel.material.shader.compile.ok_version", " (published v")
				+ std::to_string(m_ShaderInstalledVersion) + ")";
			WLD_CORE_INFO("[material-ui] shader pipeline installed key='{0}' variants={1} v{2} ({3} ms)",
				key, install.Pipelines, m_ShaderInstalledVersion, outcome.ElapsedMs);
		}
		else
		{
			m_ShaderCompileStatus = summary + Wui::Tr("panel.material.shader.compile.not_published",
				" — the pipeline was not published: ")
				+ (install.Error.empty()
					? Wui::Tr("panel.material.shader.compile.unknown_reason", "unknown reason") : install.Error)
				+ Wui::Tr("panel.material.shader.compile.keeps_last",
					"  (the preview and the scene keep the last working pipeline)");
			WLD_CORE_WARN("[material-ui] shader pipeline not published key='{0}': {1}", key, install.Error);
		}
	}


std::string MaterialEditorPanel::ShaderCompileStatusLine() const{
		std::string status;
		const bool debouncePending = !m_ShaderIsLibrary && m_ShaderEditTime > 0.0
			&& m_ShaderBuffer.Revision() != m_ShaderRequestedRevision;
		const bool unsettled = ShaderDiagnosticsUnsettled();
		if (m_ShaderCompileInFlight)
		{
			const double elapsed = (ShaderWallClockSeconds() - m_ShaderCompileDispatchedTime) * 1000.0;
			status = Wui::Tr("panel.material.shader.compile.running", "Compiling… (background thread, ")
				+ FormatShaderMilliseconds(elapsed) + " ms)";
		}
		else if (debouncePending)
		{
			status = Wui::Tr("panel.material.shader.compile.debounce",
				"Compiling… (waiting for the 350 ms debounce)");
		}
		else if (unsettled && m_ShaderCompileFailed)
		{
			status = Wui::Tr("panel.material.shader.compile.checking",
				"Checking… (errors appear when you pause typing)");
		}
		else if (!m_ShaderCompileStatus.empty())
		{
			status = m_ShaderCompileStatus;
		}
		if (m_ShaderDiskChangedNotice)
		{
			if (!status.empty())
				status += "   |   ";
			status += Wui::Tr("panel.material.shader.disk.changed",
				"The .slang changed on disk while this buffer had unsaved edits — nothing was "
				"overwritten (Revert to load the file).");
		}
		return status;
	}


bool MaterialEditorPanel::ShaderDiagnosticsUnsettled() const{
		const double now = ShaderWallClockSeconds();
		if (m_ShaderLastEditTime > 0.0 && (now - m_ShaderLastEditTime) < kShaderDiagnosticsSettleSeconds)
			return true;
		int braces = 0;
		int parens = 0;
		int brackets = 0;
		bool inString = false;
		bool inLineComment = false;
		bool inBlockComment = false;
		const std::string& text = m_ShaderBuffer.Text();
		for (size_t index = 0; index < text.size(); ++index)
		{
			const char c = text[index];
			const char next = index + 1 < text.size() ? text[index + 1] : '\0';
			if (inLineComment)
			{
				if (c == '\n')
					inLineComment = false;
				continue;
			}
			if (inBlockComment)
			{
				if (c == '*' && next == '/')
				{
					inBlockComment = false;
					++index;
				}
				continue;
			}
			if (inString)
			{
				if (c == '\\')
				{
					++index;
					continue;
				}
				if (c == '"')
					inString = false;
				continue;
			}
			if (c == '/' && next == '/')
			{
				inLineComment = true;
				++index;
				continue;
			}
			if (c == '/' && next == '*')
			{
				inBlockComment = true;
				++index;
				continue;
			}
			if (c == '"')
			{
				inString = true;
				continue;
			}
			if (c == '{')
				++braces;
			else if (c == '}')
				--braces;
			else if (c == '(')
				++parens;
			else if (c == ')')
				--parens;
			else if (c == '[')
				++brackets;
			else if (c == ']')
				--brackets;
		}
		return braces != 0 || parens != 0 || brackets != 0 || inString || inBlockComment;
	}


void MaterialEditorPanel::PollShaderDiskChange(double now){
		if (!m_ShaderMode || m_ShaderPath.empty())
			return;
		if (now - m_ShaderDiskPollTime < kShaderDiskPollSeconds)
			return;
		m_ShaderDiskPollTime = now;
		const std::filesystem::path diskPath = ContentRootPath() / m_ShaderPath;
		std::error_code statError;
		const std::filesystem::file_time_type writeTime =
			std::filesystem::last_write_time(diskPath, statError);
		if (statError)
		{
			m_ShaderDiskChangedNotice = m_ShaderBuffer.Dirty();
			return;
		}
		const uintmax_t size = std::filesystem::file_size(diskPath, statError);
		if (statError)
			return;
		if (m_ShaderDiskStampValid && writeTime == m_ShaderDiskWriteTime && size == m_ShaderDiskSize)
			return;
		std::string text;
		if (!AssetDraftIO::Read(diskPath, text))
			return;
		if (text == m_ShaderDiskText)
		{
			m_ShaderDiskChangedNotice = false;
			m_ShaderDiskWriteTime = writeTime;
			m_ShaderDiskSize = size;
			m_ShaderDiskStampValid = true;
			return;
		}
		if (m_ShaderBuffer.Dirty())
		{
			if (!m_ShaderDiskChangedNotice)
				WLD_CORE_INFO("[material-ui] shader '{0}' changed on disk; unsaved edits kept", m_ShaderPath);
			m_ShaderDiskChangedNotice = true;
			m_ShaderDiskWriteTime = writeTime;
			m_ShaderDiskSize = size;
			m_ShaderDiskStampValid = true;
			return;
		}
		m_ShaderBuffer.SetText(text);
		m_ShaderHighlight.Clear();
		RefreshShaderParams();
		m_ShaderDiskText = text;
		RecordShaderDiskStamp(text);
		m_ShaderDiskChangedNotice = false;
		m_ShaderSeenRevision = m_ShaderBuffer.Revision();
		m_ShaderRequestedRevision = ~0ull;
		m_ShaderForceCompile = true;
		m_ShaderStatus = Wui::Tr("panel.material.shader.status.reloaded",
			"Reloaded the changed .slang from disk: ") + m_ShaderPath;
		m_ShaderStatusIsError = false;
		WLD_CORE_INFO("[material-ui] shader '{0}' reloaded from disk (hot reload)", m_ShaderPath);
	}


float MaterialEditorPanel::DrawShaderDiagnostics(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		if (m_ShaderDiagnostics.empty() || rect.H <= 0.0f)
			return 0.0f;
		const Wui::WuiTheme& theme = host.Theme();
		const float rowHeight = 20.0f;
		const int count = static_cast<int>(m_ShaderDiagnostics.size());
		const int available = static_cast<int>(rect.H / rowHeight);
		if (available <= 0) return 0.0f;
		const bool header = count > 4 && available > 1;
		const int rows = std::min(count, available - int(header));
		float used = 0.0f;
		if (header)
		{
			const float nav = std::min(32.0f, rect.W * 0.2f);
			const auto caption = m_ShaderDiagnosticExpanded
				? Wui::Tr("panel.material.shader.diagnostic.collapse", "Collapse diagnostics")
				: Wui::Tr("panel.material.shader.diagnostic.expand", "Expand diagnostics");
			const std::string range = std::to_string(m_ShaderDiagnosticFirst + 1) + "-"
				+ std::to_string(std::min(count, m_ShaderDiagnosticFirst + rows)) + "/" + std::to_string(count);
			if (Wui::ButtonEx(ctx, Wui::HashId("material.shader.diagnostic.expand"),
				{ rect.X, rect.Y, rect.W - 2 * nav, rowHeight }, caption + " " + range,
				theme, true, false, caption))
				m_ShaderDiagnosticExpanded = !m_ShaderDiagnosticExpanded;
			if (Wui::ButtonEx(ctx, Wui::HashId("material.shader.diagnostic.prev"),
				{ rect.X + rect.W - 2 * nav, rect.Y, nav, rowHeight }, "<", theme,
				m_ShaderDiagnosticFirst > 0, false, range))
				m_ShaderDiagnosticFirst -= rows;
			if (Wui::ButtonEx(ctx, Wui::HashId("material.shader.diagnostic.next"),
				{ rect.X + rect.W - nav, rect.Y, nav, rowHeight }, ">", theme,
				m_ShaderDiagnosticFirst + rows < count, false, range))
				m_ShaderDiagnosticFirst += rows;
			used += rowHeight;
		}
		if (ctx.IsHovered(rect) && ctx.Input().Wheel != 0.0f)
			m_ShaderDiagnosticFirst += ctx.Input().Wheel < 0.0f ? 1 : -1;
		m_ShaderDiagnosticFirst = std::clamp(m_ShaderDiagnosticFirst, 0, count - rows);
		for (int index = m_ShaderDiagnosticFirst; index < m_ShaderDiagnosticFirst + rows; ++index)
		{
			const ShaderDiagnostic& diagnostic = m_ShaderDiagnostics[static_cast<size_t>(index)];
			const Wui::WuiRect rowRect { rect.X, rect.Y + used, std::max(40.0f, rect.W), rowHeight };
			const bool hovered = ctx.IsHovered(rowRect);
			const bool canJump = diagnostic.InUserSource && diagnostic.Line > 0
				&& diagnostic.Line <= m_ShaderBuffer.LineCount();
			Wui::HoverRow(ctx, rowRect, hovered, false, theme, 2.0f);
			const bool isError = diagnostic.Severity != "warning";
			const std::string text = FormatShaderDiagnostic(diagnostic);
			const std::string help = ShaderDiagnosticHelp(diagnostic);
			Wui::Label(ctx, { rowRect.X + 4.0f, rowRect.Y + 1.0f },
				EllipsizeToWidth(ctx, text, std::max(40.0f, rowRect.W - 8.0f), 11.0f),
				isError ? theme.Danger : theme.TextMuted, 11.0f);
			if (hovered && canJump)
				ctx.SetCursor(Wui::WuiCursor::Hand);
			if (hovered && !help.empty())
				Wui::Tooltip(ctx, rowRect, text + "\n" + help);
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId(("material.shader.diagnostic." + std::to_string(index)).c_str());
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "button";
				node.Label = Wui::Tr("panel.material.shader.diagnostic.label", "Diagnostic ")
					+ std::to_string(index + 1);
				node.Value = text;
				std::string tooltip = canJump
					? text + "\n" + Wui::Tr("panel.material.shader.diagnostic.hint",
						"Move the caret to this source line and column.")
					: text;
				if (!help.empty())
					tooltip += "\n" + help;
				node.Tooltip = tooltip;
				node.Rect = rowRect;
				node.Enabled = true;
				node.Interactive = canJump;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
			}
			if (PanelTargets::Existing(ctx, PanelTargets::Id("material.shader.diagnostic." + std::to_string(index)),
				rowRect, "button", theme, canJump, PanelTargets::Id(m_Path + "/" + text)).Activated)
			{
				const std::pair<size_t, size_t> range = m_ShaderBuffer.LineRange(diagnostic.Line - 1);
				size_t caret = range.first;
				for (int column = 1; column < diagnostic.Column && caret < range.second; ++column)
					caret = m_ShaderBuffer.NextCodepointBoundary(m_ShaderBuffer.Text(), caret);
				m_ShaderBuffer.SetCaret(caret);
				ctx.SetFocus(Wui::HashId("material.shader.code"));
				m_ShaderStatus = Wui::Tr("panel.material.shader.diagnostic.jumped", "Caret moved to line ")
					+ std::to_string(diagnostic.Line) + ":" + std::to_string(std::max(1, diagnostic.Column))
					+ Wui::Tr("panel.material.shader.diagnostic.jumped.unit", "");
				m_ShaderStatusIsError = false;
			}
			used += rowHeight;
		}

		return used;
	}


void MaterialEditorPanel::RefreshShaderParams(){
		// Reloading or editing annotations replaces the target of a held drag.
		m_ShaderPendingParamName.clear();
		m_ShaderPendingParamValue.clear();
		m_ShaderParams.clear();
		m_ShaderParseError.clear();
		m_ShaderErrorLine = 0;
		std::vector<MaterialParamDecl> parsed;
		std::string error;
		if (!ParseMaterialParams(m_ShaderBuffer.Text(), &parsed, &error))
		{
			m_ShaderParseError = error.empty()
				? Wui::Tr("panel.material.shader.parse_error.fallback",
					"the parameter annotations could not be parsed") : error;
			const size_t colon = m_ShaderParseError.find(':');
			if (colon != std::string::npos && colon > 0)
			{
				const std::string lineText = m_ShaderParseError.substr(0, colon);
				char* end = nullptr;
				const long value = std::strtol(lineText.c_str(), &end, 10);
				if (end != nullptr && *end == '\0' && value > 0)
					m_ShaderErrorLine = static_cast<int>(value);
			}
			return;
		}
		m_ShaderParams = std::move(parsed);
		m_ShaderParamTextBuffers.clear();
		m_TextureChoiceNote.clear();
		if (m_Material && !m_ShaderPath.empty() && !m_ShaderIsLibrary)
		{
			m_Material->SetShaderPath(m_ShaderPath);
			MaterialLibrary::Get().RefreshParams(*m_Material);
		}
		ApplyShaderDefaultsToPreview();
	}


void MaterialEditorPanel::ApplyShaderDefaultsToPreview(){
		if (!m_Material || m_ShaderParams.empty())
			return;
		MaterialDesc desc = m_Material->GetDesc();
		for (const MaterialParamDecl& decl : m_ShaderParams)
		{
			const std::string key = ToLowerAscii(decl.Name);
			if (decl.Type == ParamType::Color
				&& (key == "basecolor" || key == "base_color" || key == "albedocolor"))
			{
				float rgba[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				if (ParseParamFloatComponents(decl.Default, ParamType::Color, rgba, 4))
					desc.BaseColor = glm::vec4 { rgba[0], rgba[1], rgba[2], rgba[3] };
			}
			else if (decl.Type == ParamType::Float && key == "metallic")
			{
				float value = 0.0f;
				if (ParseParamFloat(decl.Default, &value))
					desc.Metallic = value;
			}
			else if (decl.Type == ParamType::Float && key == "roughness")
			{
				float value = 0.0f;
				if (ParseParamFloat(decl.Default, &value))
					desc.Roughness = value;
			}
			else if (decl.Type == ParamType::Vec3 && (key == "emissive" || key == "emission"))
			{
				float rgb[3] = { 0.0f, 0.0f, 0.0f };
				if (ParseParamFloatComponents(decl.Default, ParamType::Vec3, rgb, 3))
					desc.Emissive = glm::vec3 { rgb[0], rgb[1], rgb[2] };
			}
			else if (decl.Type == ParamType::Texture2D && key == "albedo")
				desc.AlbedoTexture = decl.Default;
			else if (decl.Type == ParamType::Texture2D && key == "normal")
				desc.NormalTexture = decl.Default;
			else if (decl.Type == ParamType::Bool && key == "doublesided")
			{
				bool value = false;
				if (ParseParamBool(decl.Default, &value))
					desc.DoubleSided = value;
			}
		}
		m_Material->SetDesc(desc);
		for (const MaterialParamDecl& decl : m_ShaderParams)
			m_Material->SetParamOverride(decl.Name, decl.Default);
	}


void MaterialEditorPanel::ApplyShaderParamLivePreview(const MaterialParamDecl& decl, const std::string& valueText){
		if (!m_Material || valueText.empty())
			return;
		std::string normalized = valueText;
		if (!NormalizeParamValue(decl.Type, normalized, &normalized, nullptr))
			return;
		m_Material->SetParamOverride(decl.Name, normalized);
	}


bool MaterialEditorPanel::WriteShaderParamDefault(MaterialParamDecl decl, const std::string& valueText){
		std::string normalized = valueText;
		std::string error;
		if (decl.Type == ParamType::Texture2D)
		{
			std::string path;
			if (!NormalizeParamValue(ParamType::Texture2D, normalized, &path, &error))
			{
				m_ShaderStatus = Wui::Tr("panel.material.shader.status.value_invalid",
					"Value rejected: ") + (error.empty() ? valueText : error);
				m_ShaderStatusIsError = true;
				return false;
			}
			normalized = "\"" + path + "\"";
		}
		else if (!NormalizeParamValue(decl.Type, normalized, &normalized, &error))
		{
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.value_invalid",
				"Value rejected: ") + (error.empty() ? valueText : error);
			m_ShaderStatusIsError = true;
			return false;
		}
		const std::string text = m_ShaderBuffer.Text();
		std::vector<std::pair<size_t, size_t>> lines;
		{
			size_t start = 0;
			while (start <= text.size())
			{
				size_t end = text.find('\n', start);
				if (end == std::string::npos)
					end = text.size();
				lines.push_back({ start, end });
				if (end == text.size())
					break;
				start = end + 1;
			}
		}
		for (const std::pair<size_t, size_t>& line : lines)
		{
			const std::string lineText = text.substr(line.first, line.second - line.first);
			const size_t marker = lineText.find("//!");
			if (marker == std::string::npos)
				continue;
			std::string_view view(lineText);
			view.remove_prefix(marker + 3);
			auto skipSpaces = [](std::string_view& v)
			{
				while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r'))
					v.remove_prefix(1);
			};
			auto takeToken = [](std::string_view& v)
			{
				size_t length = 0;
				while (length < v.size() && v[length] != ' ' && v[length] != '\t' && v[length] != '\r')
					++length;
				std::string token(v.substr(0, length));
				v.remove_prefix(length);
				return token;
			};
			skipSpaces(view);
			if (takeToken(view) != "param")
				continue;
			skipSpaces(view);
			(void)takeToken(view);   // <type>
			skipSpaces(view);
			if (takeToken(view) != decl.Name)
				continue;
			skipSpaces(view);
			if (view.empty() || view.front() != '=')
				continue;
			view.remove_prefix(1);
			skipSpaces(view);
			const size_t valueOffsetInView = lineText.size() - (marker + 3) - view.size();
			size_t valueLength = 0;
			bool inQuotes = false;
			while (valueLength < view.size())
			{
				const char c = view[valueLength];
				if (c == '"')
					inQuotes = !inQuotes;
				if ((!inQuotes && c == '[') || c == '\r' || c == '\n')
					break;
				if (c == ' ' && !inQuotes)
				{
					const std::string_view rest = view.substr(valueLength + 1);
					if (rest.rfind("unit(", 0) == 0 || rest.rfind("group(", 0) == 0
						|| rest.rfind("label(", 0) == 0 || rest.rfind("doc(", 0) == 0
						|| rest.rfind("//", 0) == 0)
						break;
				}
				++valueLength;
			}
			while (valueLength > 0 && (view[valueLength - 1] == ' ' || view[valueLength - 1] == '\t'))
				--valueLength;
			const size_t replaceStart = line.first + marker + 3 + valueOffsetInView;
			const size_t replaceLength = valueLength;
			const std::string updated = text.substr(0, replaceStart) + normalized
				+ text.substr(replaceStart + replaceLength);
			// Validate the proposed rewrite before adding a single entry to the editor undo stack.
			std::vector<MaterialParamDecl> check;
			std::string checkError;
			const MaterialParamDecl* found = nullptr;
			if (ParseMaterialParams(updated, &check, &checkError))
				found = FindParamDecl(check, decl.Name);
			bool valueMatches = false;
			if (found != nullptr)
			{
				valueMatches = found->Default == normalized;
				if (!valueMatches)
				{
					std::string written;
					std::string readBack;
					if (NormalizeParamValue(decl.Type, normalized, &written, nullptr)
						&& NormalizeParamValue(decl.Type, found->Default, &readBack, nullptr))
						valueMatches = written == readBack;
				}
			}
			if (!valueMatches)
			{
				m_ShaderStatus = Wui::Tr("panel.material.shader.status.write_back_failed",
					"Could not write the default back into the annotation")
					+ (checkError.empty() ? std::string() : (": " + checkError));
				m_ShaderStatusIsError = true;
				return false;
			}
			m_ShaderBuffer.ReplaceAll(updated);
			RefreshShaderParams();
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.default_changed",
				"Default updated in the annotation: ") + decl.Name + " = " + normalized
				+ Wui::Tr("panel.material.shader.status.default_changed.hint",
					" (press Save / Ctrl+S to write the file)");
			m_ShaderStatusIsError = false;
			return true;
		}
		m_ShaderStatus = Wui::Tr("panel.material.shader.status.annotation_not_found",
			"Cannot find the annotation line for parameter '") + decl.Name
			+ Wui::Tr("panel.material.shader.status.annotation_not_found.hint",
				"' — edit the file text directly, then save.");
		m_ShaderStatusIsError = true;
		return false;
	}


void MaterialEditorPanel::SaveShaderCopy(PanelHost& host){
		const auto original = std::filesystem::path(m_ShaderPath);
		const auto base = original.stem().u8string() + "_draft";
		std::error_code ec;
		for (int index = 1; ; ++index)
		{
			const auto name = base + (index == 1 ? "" : "_" + std::to_string(index)) + ".slang";
			const auto logical = original.parent_path() / std::filesystem::u8path(name);
			const auto file = ContentRootPath() / logical;
			if (std::filesystem::exists(file, ec)) continue;
			std::string error;
			if (ec || !AssetDraftIO::Write(file, m_ShaderBuffer.Text(), error, nullptr, true))
			{
				m_ShaderStatus = ec ? ec.message() : error;
				m_ShaderStatusIsError = true;
				return;
			}
			host.RefreshAssetCatalog(logical.generic_string());
			m_ShaderStatus = Wui::Tr("panel.material.status.saved_as", "Saved as ") + logical.generic_string();
			m_ShaderStatusIsError = false;
			host.Notify(m_ShaderStatus);
			return;
		}
	}


void MaterialEditorPanel::SaveShaderDocument(bool overwrite){
		if (m_ShaderPath.empty())
		{
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.no_path", "No shader path");
			m_ShaderStatusIsError = true;
			return;
		}
		const auto target = ContentRootPath() / m_ShaderPath;
		std::string current, error;
		const bool readable = AssetDraftIO::Read(target, current);
		if (!overwrite && (!readable || current != m_ShaderDiskText))
		{
			m_ShaderDiskChangedNotice = true;
			m_ShaderStatus = Wui::Tr("panel.material.shader.disk.changed",
				"The .slang changed on disk. Nothing was overwritten. Revert to load the file.");
			m_ShaderStatusIsError = true;
			return;
		}
		if (!AssetDraftIO::Write(target, m_ShaderBuffer.Text(), error, readable ? &current : nullptr, !readable))
		{
			m_ShaderStatus = error;
			m_ShaderStatusIsError = true;
			return;
		}
		m_ShaderBuffer.MarkSaved();
		RefreshShaderParams();
		m_ShaderDiskText = m_ShaderBuffer.Text();
		RecordShaderDiskStamp(m_ShaderDiskText);
		m_ShaderDiskChangedNotice = false;
		bool promoted = false;
		bool publishFailed = false;
		std::string publishNote;
		if (!m_ShaderLastArtifactSource.empty() && m_ShaderLastArtifactSource == m_ShaderBuffer.Text())
		{
			const std::string key = ShaderPathKey();
			const MaterialSurfaceRuntime::InstallResult install =
				MaterialSurfaceRuntime::Install(key, m_ShaderLastArtifact);
			if (install.Success)
			{
				if (m_Material)
					m_Material->SetSurfaceKeyOverride(key);
				m_ShaderInstalledKey = key;
				m_ShaderInstalledVersion = MaterialSurfaceRuntime::PublishedVersion(key);
				promoted = true;
				WLD_CORE_INFO("[material-ui] shader saved + promoted to key '{0}' v{1}",
					key, m_ShaderInstalledVersion);
			}
			else
			{
				publishFailed = true;
				publishNote = Wui::Tr("panel.material.shader.status.saved_not_published",
					"Saved, but the pipeline was not published: ")
					+ (install.Error.empty()
						? Wui::Tr("panel.material.shader.compile.unknown_reason", "unknown reason")
						: install.Error);
			}
		}
		if (promoted)
		{
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.saved_live", "Saved and live: ")
				+ m_ShaderPath;
			m_ShaderStatusIsError = false;
		}
		else
		{
			const std::string reason = m_ShaderIsLibrary
				? Wui::Tr("panel.material.shader.library.status_saved",
					"material function library — not compiled or baked on its own; materials pick it up "
					"through #include")
				: (publishFailed
					? publishNote
					: (m_ShaderCompileFailed
						? Wui::Tr("panel.material.shader.status.saved_errors",
							"the shader has errors — the scene keeps the last good pipeline")
						: Wui::Tr("panel.material.shader.status.saved_compiling",
							"compiling — the scene keeps the last good pipeline until it succeeds")));
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.saved", "Saved ") + m_ShaderPath
				+ " (" + reason + ")";
			m_ShaderStatusIsError = publishFailed;
		}
		WLD_CORE_INFO("[material-ui] saved shader '{0}' ({1} bytes)", m_ShaderPath, m_ShaderBuffer.Text().size());
	}


void MaterialEditorPanel::ApplyShaderFormat(){
		const std::size_t beforeBytes = m_ShaderBuffer.Text().size();
		const std::string formatted = FormatSlangSource(m_ShaderBuffer.Text());
		if (m_ShaderBuffer.ReplaceAll(formatted))
		{
			m_ShaderStatus = Wui::Tr("panel.script.status.formatted",
				"Formatted (4-space indent + trailing whitespace removed)");
			m_ShaderStatusIsError = false;
			WLD_CORE_INFO("[material-ui] formatted shader '{0}' ({1} -> {2} bytes)",
				m_ShaderPath, beforeBytes, m_ShaderBuffer.Text().size());
		}
		else
		{
			m_ShaderStatus = Wui::Tr("panel.script.status.format_unchanged", "No formatting changes");
			m_ShaderStatusIsError = false;
		}
	}


bool MaterialEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt){
		if (!ctrl || alt || HasPanelModal()) return false;
		const bool editingText = Wui::WuiTextFocus::Get().BlocksShortcuts();
		if (editingText) return false;
		if (keyCode == KeyCodes::Z || keyCode == KeyCodes::Y)
			return HandleDocumentHistory(shift || keyCode == KeyCodes::Y);
		if (IsLocalMaterial() || !m_ShaderMode)
		{
			if (keyCode != KeyCodes::S || shift || (!m_Material && !IsLocalMaterial())) return false;
			m_PendingMaterialSave = true;
			return true;
		}
		if (keyCode == KeyCodes::S)
		{
			m_PendingShaderSave = true;
			return true;
		}
		if (keyCode == KeyCodes::R && !shift)
		{
			m_PendingShaderRevert = true;
			return true;
		}
		if (keyCode == KeyCodes::F && shift)
		{
			m_PendingShaderFormat = true;
			return true;
		}
		return false;
	}

}
