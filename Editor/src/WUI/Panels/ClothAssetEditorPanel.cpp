#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/ClothAssetEditorPanel.h"
#include "WUI/Panels/ClothAssetPreview.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/Core/KeyCodes.h"
#include "World/Renderer/Renderer.h"
#include "World/Utils/Paths.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <utility>

namespace World
{
	namespace
	{
		using ClothAuthoring::AssetTab;
		using ClothAuthoring::Draft;
		using ClothAuthoring::Fabric;
		using ClothAuthoring::Tool;
		using Rect = Wui::WuiRect;
		using Context = Wui::WuiContext;
		namespace fs = std::filesystem;

		std::string ClothText(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.cloth.") + key, fallback);
		}

		void Caption(Context& ctx, const Rect& r, const std::string& text, Wui::WuiColor color,
			float size, const char* id)
		{
			if (r.W <= 0 || r.H <= 0) return;
			const auto display = Wui::EllipsizeMiddleToWidth(ctx, text, r.W, size);
			Wui::Label(ctx, { r.X, r.Y + (r.H - size) * 0.5f }, display, color, size);
			if (text != display) Wui::Tooltip(ctx, r, text);
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(id);
			node.Panel = ctx.PanelId();
			node.Window = ctx.WindowKey();
			node.Label = node.Value = text;
			node.Kind = "text";
			node.Rect = r;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		// Buttons share the same visible and keyboard order. Flex the cell width
		// rather than letting translated labels overlap in a detached window.
		struct Buttons
		{
			Context& Ctx;
			const Wui::WuiTheme& Theme;
			Rect Cell;

			Buttons(Context& ctx, const Wui::WuiTheme& theme, Rect row, int count)
				: Ctx(ctx), Theme(theme), Cell(row)
			{
				Cell.W = std::max(0.f, (row.W - (count - 1) * theme.PadSmall) / count);
			}

			bool Add(const char* id, const std::string& label, const std::string& tip,
				bool enabled = true, bool primary = false)
			{
				const auto text = Wui::EllipsizeMiddleToWidth(Ctx, label, std::max(0.f, Cell.W - Theme.Pad * 2), Theme.FontSizeTitle);
				const bool clicked = Wui::ButtonEx(Ctx, Wui::HashId(id), Cell, text, Theme, enabled, primary,
					text == label ? tip : label + "\n" + tip);
				Cell.X += Cell.W + Theme.PadSmall;
				return clicked && enabled;
			}
		};
	}

#include "WUI/Panels/ClothAssetEditorPanel_Pattern.inl"

	struct ClothAssetEditorPanel::Document
	{
		enum class Prompt { None, SaveAs, Reload, Close };
		std::string Logical, PanelId, Title, Destination, Error, DragField;
		uint32_t TitleGeneration = 0;
		Draft Current, Saved;
		// Quality-only actions have no asset revision. Undoing one must not
		// reload the mesh, repair a cut or change the document's dirty state.
		struct Revision
		{
			Draft Asset;
			std::optional<ClothQualitySettings> Quality;
		};
		std::deque<Revision> Undo, Redo;
		std::unique_ptr<ClothAssetPreview> Preview;
		std::unique_ptr<ClothPattern> Pattern;
		Draft PreviewDraft;
		Completion Pending;
		std::function<void()> Resume;
		Prompt Dialog = Prompt::None;
		AssetTab Tab = AssetTab::Fabric;
		float Scroll = 0, ContentHeight = 0;
		bool Attempted = false, Writable = false, StartTyping = false, Editing = false;
		bool CompactFields = false, ReloadPending = false;
		std::chrono::steady_clock::time_point NextCheck {};
		fs::file_time_type Stamp {};
		bool ChangedOnDisk = false;

		bool Dirty() const { return Current != Saved; }

		struct Browse
		{
			std::string Open;
			std::optional<std::string> Model;
			bool Help = false;
		};
		Browse DrawBrowser(Context& ctx, Rect row, PanelHost& host, bool editable);

		void SourceStatus(bool baseline)
		{
			const auto now = std::chrono::steady_clock::now();
			if (!baseline && now < NextCheck) return;
			NextCheck = now + std::chrono::seconds(1);
			Writable = ClothAuthoring::WritableSource(Logical);
			std::error_code ec;
			const auto source = Logical.rfind("engine/", 0) == 0
				? Paths::EngineContentRoot() / fs::u8path(Logical.substr(7))
				: Paths::AssetRoot() / fs::u8path(Logical);
			const auto time = fs::last_write_time(source, ec);
			const auto value = ec ? fs::file_time_type {} : time;
			if (baseline) Stamp = value;
			ChangedOnDisk = Stamp != value;
		}

		void Read()
		{
			Attempted = true;
			auto file = std::make_shared<Fabric>();
			Error.clear();
			const auto relative = fs::u8path(Logical);
			if (relative.has_root_path() || relative.empty() ||
				std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end())
			{
				Error = Wui::Tr("panel.properties.fabric.bad_path", "Choose a .wcloth path inside the project asset folder.");
				return;
			}
			if (!Asset::ClothAssetIO::ReadFile(Logical, *file, &Error))
			{
				if (Error.empty()) Error = ClothText("read_failed", "Could not read this cloth asset.");
				return;
			}
			// Do not drop a working copy if an external reload fails.
			Current = Saved = std::move(file);
			Undo.clear();
			Redo.clear();
			DragField.clear();
			SourceStatus(true);
			// Only construct a fresh stage after a successful reload. An old
			// simulation may contain cuts even if the on-disk mesh is unchanged.
			Preview = std::make_unique<ClothAssetPreview>();
			Pattern = std::make_unique<ClothPattern>();
			Pattern->Prepare(*Current);
			SelectTab(AssetTab::Fabric);
			Preview->Load(Current, true, Logical);
			PreviewDraft = Current;
		}

		void Remember(const std::string& drag, bool qualityOnly)
		{
			if (drag.empty() || DragField != drag || Undo.empty() || (!qualityOnly && Current == Saved))
			{
				Undo.push_back({ qualityOnly ? Draft {} : Current, Preview->QualityOverride() });
				const size_t bytes = Current->Vertices.size() * sizeof(Asset::ClothVertex)
					+ Current->Indices.size() * sizeof(uint32_t);
				const size_t limit = std::clamp<size_t>((64u << 20) / std::max<size_t>(1, bytes), 1, 128);
				while (Undo.size() > limit) Undo.pop_front();
			}
			DragField = drag;
			Redo.clear();
		}

		void Commit(Draft next, const std::string& drag = {}, bool fromStroke = false)
		{
			if (!next || next == Current) return;
			Error.clear();
			if (!fromStroke && !Asset::ClothAssetIO::Validate(*next, &Error)) return;
			Remember(drag, false);
			Current = std::move(next);
			if (!fromStroke) Preview->Load(Current, false, Logical);
			PreviewDraft = Current;
		}

		void MoveHistory(bool forward)
		{
			auto& from = forward ? Redo : Undo;
			if (from.empty()) return;
			const Revision revision = from.back();
			(forward ? Undo : Redo).push_back({ revision.Asset ? Current : Draft {}, Preview->QualityOverride() });
			from.pop_back();
			DragField.clear();
			if (!revision.Asset)
			{
				Preview->SetQualityOverride(revision.Quality);
				return;
			}
			Current = revision.Asset;
			Error.clear();
			Preview->Load(Current, false, Logical);
			PreviewDraft = Current;
		}

		void FinishStroke()
		{
			if (Preview)
				if (auto stroke = Preview->FinishStroke()) Commit(std::move(stroke), {}, true);
		}

		bool Save(PanelHost& host, bool copy)
		{
			std::string path = copy ? Destination : Logical;
			auto written = ClothAuthoring::SaveDocument(host, path, Current, copy ? Draft {} : Saved, Error);
			if (!written) return false;
			DragField.clear();
			if (copy)
			{
				// The file has passed an independent reload. Switch documents at
				// the next frame boundary without rebinding any level instance.
				Current = Saved;
				Pending = { true, Resume, Resume ? std::string() : path };
			}
			else
			{
				Current = Saved = std::move(written);
				SourceStatus(true);
			}
			host.Notify(Wui::Tr("panel.properties.fabric.saved", "Saved cloth") + "  " + path);
			return true;
		}

		void BeginCopy()
		{
			const auto source = fs::u8path(Logical);
			const auto folder = Logical.rfind("engine/", 0) == 0 ? fs::path("cloth") : source.parent_path();
			Destination = (folder / fs::u8path(source.stem().u8string() + "_copy.wcloth")).generic_u8string();
			StartTyping = true;
			Error.clear();
			Dialog = Prompt::SaveAs;
		}

		void SelectTab(AssetTab tab)
		{
			if (tab != Tab) Scroll = ContentHeight = 0;
			Tab = tab;
		}

		void DrawPrompt(Context& ctx, Rect area, PanelHost& host);
		void Draw(Context& ctx, Rect area, PanelHost& host);
	};

	ClothAssetEditorPanel::ClothAssetEditorPanel(const std::string& logical)
		: m_Document(std::make_unique<Document>())
	{
		auto& doc = *m_Document;
		doc.Logical = logical;
		doc.PanelId = "cloth:" + logical;
		Title();
	}

	ClothAssetEditorPanel::~ClothAssetEditorPanel() = default;
	std::string ClothAssetEditorPanel::DocumentAssetPath() const { return m_Document->Logical; }
	bool ClothAssetEditorPanel::RelocateDocument(const std::string& path)
	{
		auto& doc = *m_Document;
		if (doc.Destination == doc.Logical) doc.Destination = path;
		doc.Logical = path;
		doc.PanelId = "cloth:" + path;
		doc.Title.clear();
		doc.NextCheck = {};
		// Keep the existing baseline, paint history and simulated cuts.
		doc.SourceStatus(false);
		return true;
	}
	const char* ClothAssetEditorPanel::Id() const { return m_Document->PanelId.c_str(); }
	const char* ClothAssetEditorPanel::Title() const
	{
		auto& doc = *m_Document;
		const auto generation = Wui::LocalizationGeneration();
		if (doc.Title.empty() || doc.TitleGeneration != generation)
		{
			doc.TitleGeneration = generation;
			doc.Title = ClothText("title", "Cloth") + "  " + fs::u8path(doc.Logical).filename().u8string();
		}
		return doc.Title.c_str();
	}
	bool ClothAssetEditorPanel::HasUnsavedChanges() const { return m_Document->Dirty(); }

	void ClothAssetEditorPanel::RequestClose(const std::function<void()>& resume)
	{
		m_Document->FinishStroke();
		if (m_Document->Dirty())
		{
			m_Document->Resume = resume;
			m_Document->Dialog = Document::Prompt::Close;
		}
	}

	ClothAssetEditorPanel::Completion ClothAssetEditorPanel::TakeCompletion()
	{
		if (m_Document->Pending.Close)
		{
			m_Document->Resume = {};
			m_Document->Dialog = Document::Prompt::None;
		}
		return std::exchange(m_Document->Pending, Completion {});
	}

	void ClothAssetEditorPanel::ReleaseIfClean()
	{
		if (!m_Document->Attempted || m_Document->Dirty()) return;
		Document reset;
		reset.Logical = m_Document->Logical;
		reset.PanelId = m_Document->PanelId;
		reset.Title = m_Document->Title;
		*m_Document = std::move(reset);
	}

	bool ClothAssetEditorPanel::OnShortcut(uint32_t, bool, bool, bool)
	{
		// The page consumes its own WUI key edges, including in detached hosts.
		// Suppress the layer's level command map and keypad camera bindings.
		return true;
	}

	void ClothAssetEditorPanel::OnRender(Context& ctx, const Rect& area, PanelHost& host)
	{
		auto& doc = *m_Document;
		if (!doc.Attempted || doc.ReloadPending)
		{
			doc.ReloadPending = false;
			doc.Read();
		}
		if (doc.Current)
		{
			doc.SourceStatus(false);
			if (doc.PreviewDraft != doc.Current)
			{
				const bool initial = !doc.Preview;
				if (initial) doc.Preview = std::make_unique<ClothAssetPreview>();
				if (!doc.Pattern) doc.Pattern = std::make_unique<ClothPattern>();
				doc.Pattern->Prepare(*doc.Current);
				doc.Preview->Load(doc.Current, initial, doc.Logical);
				doc.PreviewDraft = doc.Current;
			}
		}
		if (doc.Dialog == Document::Prompt::None) doc.Draw(ctx, area, host);
		else doc.DrawPrompt(ctx, area, host);
		doc.Editing = ctx.IsTextInputActive();
	}

#include "WUI/Panels/ClothAssetEditorPanel_View.inl"
}

namespace World
{
	void ClothAssetEditorPanel::BindDocumentView(EditorViewState& view)
	{
		auto& doc = *m_Document;
		view.Copy(doc.Tab, doc.Scroll, doc.ContentHeight);
		view.Fresh(doc.DragField, doc.Preview, doc.Pattern, doc.PreviewDraft, doc.Editing, doc.CompactFields);
	}
}
