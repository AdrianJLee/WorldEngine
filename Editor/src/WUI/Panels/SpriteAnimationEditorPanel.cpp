#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/SpriteAssetSafety.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "WUI/Panels/SpriteEditorLayout.h"
#include "WUI/Panels/SpriteAnimationEditorPanel.h"
#include "World/Scene/Components.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Core/Log.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Core/StringPool.h"

#include <filesystem>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cmath>

namespace World
{
	const char* SpriteAnimationEditorPanel::Title() const
	{
		const auto generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			m_TitleGeneration = generation;
			m_PanelTitle = Wui::Tr("panel.animation_prefix", "Animation: ") + std::filesystem::u8path(m_LogicalPath).filename().generic_u8string();
		}
		return m_PanelTitle.c_str();
	}

	SpriteAnimationEditorPanel::SpriteAnimationEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "anim:" + m_LogicalPath;
		Reload();
	}

	std::filesystem::path SpriteAnimationEditorPanel::ResolvePhysicalPath() const
	{
		return SpriteFiles::Resolve(m_LogicalPath);
	}

	void SpriteAnimationEditorPanel::EnsureAnimationAtlasLoaded(std::shared_ptr<TextureAtlas> validated)
	{
		const std::string path = m_Animation ? m_Animation->GetAtlasPath() : std::string();
		m_EditAtlasPath = path;
		if (!validated && path == m_LoadedAtlasPath)
			return;

		m_LoadedAtlasPath = path;
		m_Atlas = validated ? std::move(validated) : (path.empty() ? nullptr : TextureAtlas::LoadFromFile(path));
		m_UiTextureId = 0;
		m_GpuTexture.reset();
		if (m_Atlas && !m_Atlas->GetTexturePath().empty())
		{
			std::string texPath = m_Atlas->GetTexturePath();
			if (texPath.rfind("assets/", 0) == 0 || texPath.rfind("assets\\", 0) == 0)
				texPath = texPath.substr(7);
			PathId pid = StringPool::Get().InternPath(texPath);
			auto gpu = TextureLibrary::Get().Get(pid, true);
			if (gpu)
			{
				m_GpuTexture = gpu;
				m_UiTextureId = Wui::WuiTextureRegistry::Get().Register(gpu);
			}
		}
	}

	bool SpriteAnimationEditorPanel::Reload(std::string* message)
	{
		try
		{
			const auto file = std::filesystem::canonical(ResolvePhysicalPath());
			auto source = SpriteFiles::ReadSource(file);
			auto candidate = std::make_shared<SpriteAnimation>();
			if (!candidate->DeserializeYaml(source))
				throw std::runtime_error(SpriteFiles::Text("资产无效，原文件受保护。", "Invalid asset. Original protected."));
			m_OriginalFile = file;
			m_OriginalBytes = std::move(source);
			m_Animation = std::move(candidate);
		}
		catch (const std::exception& error)
		{
			m_StatusFeedback = std::string(error.what()) + " · " + m_LogicalPath;
			if (message) *message = m_StatusFeedback;
			return false;
		}
		ResetAfterLoad();
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.loaded", "Loaded {count} frames", { { "count", std::to_string(m_Animation->GetFrameCount()) } });
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void SpriteAnimationEditorPanel::ResetAfterLoad()
	{
		m_AssetHistory.Clear();
		m_Atlas.reset();
		m_LoadedAtlasPath.clear();
		m_UiTextureId = 0;
		m_GpuTexture.reset();

		m_EditAtlasPath = m_Animation->GetAtlasPath();
		m_FrameRate = m_Animation->GetFrameRate();
		m_LoopMode = m_Animation->GetLoopMode();
		m_SelectedFrameIndex = m_Animation->GetFrameCount() > 0 ? 0 : -1;
		m_ActiveSampledFrame = 0;
		m_PlayheadTime = 0.0f;
		m_IsPlaying = false;
		SyncFromSelectedFrame();
		m_ConfirmImport = false;
		m_ChooseVersion = false;
	}

	void SpriteAnimationEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (!m_Dirty || !m_Animation) return;
		out.push_back({m_LogicalPath, m_LogicalPath, m_Revision,
			[this](std::string& message) { return Save(&message); },
			[this] { Reload(); },
			[this] { return AssetDraftIO::Pack({m_OriginalBytes, m_Animation->SerializeYaml()}); }});
	}

	bool SpriteAnimationEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		std::string baseline, draft;
		auto candidate = std::make_shared<SpriteAnimation>();
		if (key != m_LogicalPath || m_Dirty || !m_Animation
			|| !AssetDraftIO::Unpack(bytes, {&baseline, &draft}) || baseline.empty()
			|| !candidate->DeserializeYaml(draft))
		{
			error = SpriteFiles::Text("无法恢复草稿 ", "Cannot restore draft ") + key;
			return false;
		}
		const bool conflict = m_OriginalBytes != baseline;
		m_OriginalBytes = std::move(baseline);
		m_Animation = std::move(candidate);
		ResetAfterLoad();
		MarkEdited();
		m_StatusFeedback = conflict ? SpriteFiles::Changed() : SpriteFiles::Text("已恢复草稿", "Draft restored");
		return true;
	}

	bool SpriteAnimationEditorPanel::Save(std::string* message)
	{
		CommitToSelectedFrame();
		if (!m_Animation)
		{
			m_StatusFeedback = Wui::Tr("panel.sprite_tools.anim.no_data", "No animation data available to save");
			if (message) *message = m_StatusFeedback;
			return false;
		}

		m_Animation->SetAtlasPath(m_EditAtlasPath);
		// SetFrameRate rewrites every frame's duration. The FPS control already
		// applies it explicitly, so a reference-only save must not call it.
		m_Animation->SetLoopMode(m_LoopMode);

		if (!SpriteFiles::Save(*m_Animation, ResolvePhysicalPath(), m_OriginalFile, m_OriginalBytes, m_StatusFeedback))
		{
			if (message) *message = m_StatusFeedback;
			return false;
		}

		SpriteAnimation::ClearCache();
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.saved", "Saved animation {path}", { { "path", m_LogicalPath } });
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void SpriteAnimationEditorPanel::Play()
	{
		m_IsPlaying = true;
	}

	void SpriteAnimationEditorPanel::Stop()
	{
		m_IsPlaying = false;
	}

	void SpriteAnimationEditorPanel::Reset()
	{
		m_IsPlaying = false;
		m_PlayheadTime = 0.0f;
		m_ActiveSampledFrame = 0;
		if (m_Animation && m_Animation->GetFrameCount() > 0)
			m_SelectedFrameIndex = 0;
		SyncFromSelectedFrame();
	}

	void SpriteAnimationEditorPanel::NextFrame()
	{
		if (!m_Animation || m_Animation->GetFrameCount() == 0) return;
		CommitToSelectedFrame();
		m_SelectedFrameIndex = (m_SelectedFrameIndex + 1) % static_cast<int>(m_Animation->GetFrameCount());
		m_ActiveSampledFrame = static_cast<uint32_t>(m_SelectedFrameIndex);
		SyncFromSelectedFrame();
	}

	void SpriteAnimationEditorPanel::PrevFrame()
	{
		if (!m_Animation || m_Animation->GetFrameCount() == 0) return;
		CommitToSelectedFrame();
		m_SelectedFrameIndex--;
		if (m_SelectedFrameIndex < 0)
			m_SelectedFrameIndex = static_cast<int>(m_Animation->GetFrameCount()) - 1;
		m_ActiveSampledFrame = static_cast<uint32_t>(m_SelectedFrameIndex);
		SyncFromSelectedFrame();
	}

	void SpriteAnimationEditorPanel::SyncFromSelectedFrame()
	{
		if (!m_Animation || m_SelectedFrameIndex < 0 ||
			m_SelectedFrameIndex >= static_cast<int>(m_Animation->GetFrameCount()))
		{
			m_EditFrameSub.clear();
			m_EditFrameDuration = 0.0833f;
			m_EditFrameEvent.clear();
			return;
		}

		const auto* frame = m_Animation->GetFrame(static_cast<size_t>(m_SelectedFrameIndex));
		if (!frame) return;

		m_EditFrameSub = frame->NameString;
		m_EditFrameDuration = frame->Duration;
		m_EditFrameEvent = frame->EventTag;
	}

	void SpriteAnimationEditorPanel::CommitToSelectedFrame()
	{
		if (!m_Animation || m_SelectedFrameIndex < 0 ||
			m_SelectedFrameIndex >= static_cast<int>(m_Animation->GetFrameCount()))
			return;

		std::vector<SpriteAnimationFrame> frames = m_Animation->GetAllFrames();
		if (static_cast<size_t>(m_SelectedFrameIndex) >= frames.size())
			return;

		frames[static_cast<size_t>(m_SelectedFrameIndex)] = SpriteAnimationFrame(
			m_EditFrameSub,
			m_EditFrameDuration > 0.0f ? m_EditFrameDuration : 0.0833f,
			m_EditFrameEvent
		);

		m_Animation->ClearFrames();
		for (const auto& frame : frames)
			m_Animation->AddFrame(frame);
	}

	void SpriteAnimationEditorPanel::AddFrame(const std::string& subTexture, float duration, const std::string& eventTag)
	{
		if (!m_Animation)
			m_Animation = std::make_shared<SpriteAnimation>("new_anim", m_FrameRate, m_LoopMode);

		m_AssetHistory.Clear();
		CommitToSelectedFrame();
		m_Animation->AddFrame(SpriteAnimationFrame(subTexture, duration, eventTag));
		m_SelectedFrameIndex = static_cast<int>(m_Animation->GetFrameCount()) - 1;
		m_ActiveSampledFrame = static_cast<uint32_t>(m_SelectedFrameIndex);
		SyncFromSelectedFrame();
		MarkEdited();
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.added", "Added frame {name}", { { "name", subTexture } });
	}

	bool SpriteAnimationEditorPanel::DeleteFrame(size_t index)
	{
		if (!m_Animation || index >= m_Animation->GetFrameCount())
			return false;

		m_AssetHistory.Clear();
		std::vector<SpriteAnimationFrame> frames = m_Animation->GetAllFrames();
		frames.erase(frames.begin() + static_cast<std::ptrdiff_t>(index));

		m_Animation->ClearFrames();
		for (const auto& frame : frames)
			m_Animation->AddFrame(frame);

		if (m_Animation->GetFrameCount() == 0)
		{
			m_SelectedFrameIndex = -1;
			m_ActiveSampledFrame = 0;
		}
		else if (m_SelectedFrameIndex >= static_cast<int>(m_Animation->GetFrameCount()))
		{
			m_SelectedFrameIndex = static_cast<int>(m_Animation->GetFrameCount()) - 1;
			m_ActiveSampledFrame = static_cast<uint32_t>(m_SelectedFrameIndex);
		}

		SyncFromSelectedFrame();
		MarkEdited();
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.deleted", "Deleted frame #{index}", { { "index", std::to_string(index + 1) } });
		return true;
	}

	void SpriteAnimationEditorPanel::ImportAllAtlasSlices()
	{
		EnsureAnimationAtlasLoaded();
		if (!m_Atlas || m_Atlas->GetSubTextureCount() == 0)
		{
			m_StatusFeedback = Wui::Tr("panel.sprite_tools.empty_atlas", "Link an atlas with at least one sprite.");
			return;
		}
		if (!m_Animation)
			m_Animation = std::make_shared<SpriteAnimation>("new_anim", m_FrameRate, m_LoopMode);

		CommitToSelectedFrame();
		struct ImportState { SpriteAnimation Clip; int Selected; uint32_t Sample; float Time; bool Playing; };
		const auto capture = [&] { return ImportState{*m_Animation, m_SelectedFrameIndex,
			m_ActiveSampledFrame, m_PlayheadTime, m_IsPlaying}; };
		const auto before = capture();
		m_PlayheadTime = 0;
		m_IsPlaying = false;
		m_Animation->ClearFrames();
		const float dur = m_FrameRate > 0.0f ? (1.0f / m_FrameRate) : 0.0833f;
		for (const auto& sub : m_Atlas->GetAllSubTextures())
		{
			m_Animation->AddFrame(SpriteAnimationFrame(sub.Name, dur));
		}
		m_SelectedFrameIndex = m_Animation->GetFrameCount() > 0 ? 0 : -1;
		m_ActiveSampledFrame = 0;
		SyncFromSelectedFrame();
		MarkEdited();
		m_AssetHistory.Push(SpriteFiles::Text("替换全部帧", "Replace all frames"), before, capture(),
			[this](const ImportState& expected, const ImportState& replacement)
			{
				if (!m_Animation || m_Animation->SerializeYaml() != expected.Clip.SerializeYaml()) return false;
				*m_Animation = replacement.Clip;
				m_SelectedFrameIndex = replacement.Selected;
				m_ActiveSampledFrame = replacement.Sample;
				m_PlayheadTime = replacement.Time;
				m_IsPlaying = replacement.Playing;
				SyncFromSelectedFrame();
				SpriteAnimation baseline;
				++m_Revision;
				m_Dirty = !baseline.DeserializeYaml(m_OriginalBytes) || baseline.SerializeYaml() != m_Animation->SerializeYaml();
				m_StatusFeedback = SpriteFiles::Text("帧及事件已恢复", "Frames and events restored");
				return true;
			});
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.imported", "Imported {count} frames from the atlas", { { "count", std::to_string(m_Animation->GetFrameCount()) } });
	}

	void SpriteAnimationEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		if (!m_Animation)
		{
			Wui::LiteralLabel(ctx, {rect.X + 8, rect.Y + 8, rect.W - 16, 24}, m_StatusFeedback, theme.Danger, theme.FontSizeBody);
			if (Wui::Button(ctx, Wui::HashId("anim.retry"), {rect.X + 8, rect.Y + 40, 96, 24},
				SpriteFiles::Text("重试", "Retry"), theme)) Reload();
			return;
		}
		if (m_ViewRevision != m_Revision)
		{
			m_ViewRevision = m_Revision;
			if (m_SelectedFrameIndex >= static_cast<int>(m_Animation->GetFrameCount()))
				m_SelectedFrameIndex = static_cast<int>(m_Animation->GetFrameCount()) - 1;
			SyncFromSelectedFrame();
		}
		if (m_ConfirmImport)
		{
			const auto& frames = m_Animation->GetAllFrames();
			const auto events = std::count_if(frames.begin(), frames.end(), [](const auto& f) { return !f.EventTag.empty(); });
			const auto summary = SpriteFiles::Text("替换帧数 ", "Replace frames ") + std::to_string(frames.size())
				+ " → " + std::to_string(m_Atlas ? m_Atlas->GetSubTextureCount() : 0)
				+ SpriteFiles::Text(" · 删除事件 ", " · Events removed ") + std::to_string(events);
			const Wui::WuiRect info {rect.X + 8, rect.Y + 8, rect.W - 16, 24};
			SpriteFiles::Readout(ctx, "anim.import.summary", info, summary, theme.Warning, theme.FontSizeBody);
			Wui::Tooltip(ctx, info, summary);
			Editor::AdaptiveToolbar bar(ctx, {rect.X + 8, rect.Y + 40, rect.W - 16, 0});
			const auto cancel = SpriteFiles::Text("取消", "Cancel");
			const auto replace = SpriteFiles::Text("替换全部帧", "Replace all frames");
			if (Wui::Button(ctx, Wui::HashId("anim.import.cancel"), bar.Button(cancel), cancel, theme))
				m_ConfirmImport = false;
			if (Wui::Button(ctx, Wui::HashId("anim.import.replace"), bar.Button(replace), replace, theme))
			{
				m_ConfirmImport = false;
				ImportAllAtlasSlices();
			}
			return;
		}

		EnsureAnimationAtlasLoaded();
		if (m_Animation && m_SelectedFrameIndex >= 0)
			if (const auto* current = m_Animation->GetFrame(static_cast<size_t>(m_SelectedFrameIndex)))
				m_EditFrameSub = current->NameString;

		// Frame timing & Playback sampling
		const auto now = std::chrono::steady_clock::now();
		float dt = 0.016f;
		if (m_LastFrameTime.time_since_epoch().count() != 0)
		{
			dt = std::chrono::duration<float>(now - m_LastFrameTime).count();
			if (dt <= 0.0f || dt > 0.1f) dt = 0.016f;
		}
		m_LastFrameTime = now;

		if (m_IsPlaying && m_Animation && m_Animation->GetFrameCount() > 0)
		{
			m_PlayheadTime += dt;
			bool finished = false;
			m_ActiveSampledFrame = m_Animation->SampleFrame(m_PlayheadTime, &finished);
			if (finished && m_LoopMode == AnimationLoopMode::Once)
			{
				m_IsPlaying = false;
			}
		}
		else if (!m_IsPlaying && m_SelectedFrameIndex >= 0 && m_Animation &&
			static_cast<size_t>(m_SelectedFrameIndex) < m_Animation->GetFrameCount())
		{
			m_ActiveSampledFrame = static_cast<uint32_t>(m_SelectedFrameIndex);
		}

		if (rect.W < 80 || rect.H < 40) return;
		const auto place = Wui::Tr("asset.atlas.place", "Place in Current Scene");
		const auto save = Wui::Tr("panel.sprite_tools.anim.save", "Save Animation");
		const SpriteEditor::Header header(ctx, rect, theme, m_LogicalPath, place, save);
		bool placeRequested = false;
		if (!m_ChooseVersion && Wui::ButtonEx(ctx, Wui::HashId("anim.btn.instantiate"), header.Place, place, theme,
			!host.IsReadOnlyMode(), false, Wui::Tr("panel.sprite_tools.anim.place_tip", "Create an animated sprite in the current scene")))
		{
			m_ChooseVersion = m_Dirty;
			placeRequested = !m_Dirty;
		}
		if (m_ChooseVersion)
		{
			const auto choice = SpriteFiles::ChooseVersion(ctx, {rect.X, header.Bottom, rect.W, rect.H}, theme,
				"anim.version", place + " · " + m_LogicalPath);
			if (choice == SpriteFiles::Choice::None) return;
			m_ChooseVersion = false;
			if (choice == SpriteFiles::Choice::Cancel || host.IsReadOnlyMode()) return;
			if (choice == SpriteFiles::Choice::Save && !Save()) { host.Notify(m_StatusFeedback); return; }
			placeRequested = true;
		}
		if (placeRequested)
		{
			SpriteAnimation saved;
			try
			{
				if (std::filesystem::canonical(ResolvePhysicalPath()) != m_OriginalFile
					|| !saved.DeserializeYaml(SpriteFiles::ReadSource(m_OriginalFile))) throw std::runtime_error(SpriteFiles::Changed());
				SpriteAnimation::ClearCache();
			}
			catch (const std::exception& e) { host.Notify(e.what()); return; }
			if (auto scene = host.GetActiveScene())
			{
				const std::string entName = (!saved.GetName().empty())
					? saved.GetName()
					: std::filesystem::u8path(m_LogicalPath).stem().u8string();
				Entity ent = Entity::CreateEntity(scene.get(), entName);
				ent.AddComponent<TransformComponent>();
				auto& sc = ent.AddComponent<SpriteComponent>();
				if (!saved.GetAtlasPath().empty())
					sc.Texture.Path = StringPool::Get().InternPath(saved.GetAtlasPath());
				if (saved.GetFrameCount() > 0)
					sc.SubTextureName = StringPool::Get().InternName(saved.GetAllFrames()[0].NameString);
				auto& sac = ent.AddComponent<SpriteAnimatorComponent>();
				sac.Animation.Path = StringPool::Get().InternPath(m_LogicalPath);
				sac.LoopMode = static_cast<uint8_t>(saved.GetLoopMode());
				sac.Playing = true;
				host.SetSelectedEntity(ent);
				host.MarkDocumentDirty();
				m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.anim.placed", "Placed animated sprite {name}", { { "name", entName } });
			}
			else
			{
				m_StatusFeedback = Wui::Tr("panel.sprite_tools.no_scene", "Open a scene before placing an entity.");
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.save"), header.Save, save + (m_Dirty ? " *" : ""), theme,
			true, false, Wui::Tr("panel.sprite_tools.anim.save_tip", "Save the animation (.wanim)")))
		{
			Save();
		}

		const auto play = Wui::Tr("panel.sprite_tools.anim.play", "Play");
		const auto pause = Wui::Tr("panel.sprite_tools.anim.pause", "Pause");
		const auto reset = Wui::Tr("panel.sprite_tools.anim.reset", "Reset");
		const auto prev = Wui::Tr("panel.sprite_tools.anim.prev", "Previous frame");
		const auto next = Wui::Tr("panel.sprite_tools.anim.next", "Next frame");
		const auto fps = Wui::Tr("panel.sprite_tools.anim.fps", "FPS");
		const auto loop = Wui::Tr("panel.sprite_tools.anim.loop", "Loop");
		const auto once = Wui::Tr("panel.sprite_tools.anim.once", "Once");
		const auto pingPong = Wui::Tr("panel.sprite_tools.anim.pingpong", "Ping-pong");

		Editor::AdaptiveToolbar controls(ctx, { rect.X + 8, header.Bottom + 8, rect.W - 16, 0 });
		const auto btnPlay = controls.Take(std::max(Editor::ToolbarButtonWidth(ctx, play), Editor::ToolbarButtonWidth(ctx, pause)));
		const auto btnReset = controls.Button(reset);
		const auto btnPrev = controls.Button(prev);
		const auto btnNext = controls.Button(next);
		const auto fpsGroup = controls.Take(ctx.MeasureTextWidth(fps, theme.FontSizeCaption) + 80);
		const auto btnLoop = controls.Take(std::max({ Editor::ToolbarButtonWidth(ctx, loop),
			Editor::ToolbarButtonWidth(ctx, once), Editor::ToolbarButtonWidth(ctx, pingPong) }));
		const auto undo = SpriteFiles::Text("撤销", "Undo");
		const auto redo = SpriteFiles::Text("重做", "Redo");
		const auto undoRect = controls.Button(undo);
		const auto redoRect = controls.Button(redo);
		const auto progress = controls.Take(208);
		const auto ctrlBar = controls.Bounds();
		Wui::PanelBackground(ctx, ctrlBar, theme.ContentBg, 4);
		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.play"), btnPlay, m_IsPlaying ? pause : play, theme,
			true, m_IsPlaying, Wui::Tr("panel.sprite_tools.anim.play_tip", "Play or pause the animation")))
			m_IsPlaying = !m_IsPlaying;
		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.reset"), btnReset, reset, theme, true, false,
			Wui::Tr("panel.sprite_tools.anim.reset_tip", "Reset playback to the first frame")))
			Reset();
		if (Wui::Button(ctx, Wui::HashId("anim.btn.prev_frame"), btnPrev, prev, theme))
			PrevFrame();
		if (Wui::Button(ctx, Wui::HashId("anim.btn.next_frame"), btnNext, next, theme))
			NextFrame();

		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.undo"), undoRect, undo, theme,
			CanDocumentHistory(false), false, undo + " (Ctrl+Z)")) HandleDocumentHistory(false);
		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.redo"), redoRect, redo, theme,
			CanDocumentHistory(true), false, redo + " (Ctrl+Y)")) HandleDocumentHistory(true);

		const float labelWidth = std::max(0.0f, fpsGroup.W - 72);
		Wui::LiteralLabel(ctx, { fpsGroup.X, fpsGroup.Y, labelWidth, 24 }, fps, theme.TextMuted, theme.FontSizeCaption);
		const Wui::WuiRect fpsRect { fpsGroup.X + labelWidth, fpsGroup.Y, fpsGroup.W - labelWidth, 24 };
		Wui::Tooltip(ctx, fpsRect, Wui::Tr("panel.sprite_tools.anim.fps_tip", "Playback frame rate (1–60 FPS)"));
		float oldFps = m_FrameRate;
		if (Wui::DragFloat(ctx, Wui::HashId("anim.field.fps"), fpsRect, m_FrameRate, 0.5f, 1.0f, 60.0f, theme))
		{
			if (m_FrameRate != oldFps && m_Animation)
			{
				m_Animation->SetFrameRate(m_FrameRate);
				MarkEdited();
				SyncFromSelectedFrame();
			}
		}

		const auto& loopStr = m_LoopMode == AnimationLoopMode::Loop ? loop
			: m_LoopMode == AnimationLoopMode::Once ? once : pingPong;
		Wui::Tooltip(ctx, btnLoop, Wui::Tr("panel.sprite_tools.anim.loop_tip", "Switch between loop, once and ping-pong playback"));
		if (Wui::Button(ctx, Wui::HashId("anim.btn.loop_mode"), btnLoop, loopStr, theme))
		{
			if (m_LoopMode == AnimationLoopMode::Loop) m_LoopMode = AnimationLoopMode::Once;
			else if (m_LoopMode == AnimationLoopMode::Once) m_LoopMode = AnimationLoopMode::PingPong;
			else m_LoopMode = AnimationLoopMode::Loop;
			if (m_Animation) m_Animation->SetLoopMode(m_LoopMode);
			MarkEdited();
		}

		const auto state = m_IsPlaying ? Wui::Tr("panel.sprite_tools.anim.playing", "Playing") : Wui::Tr("panel.sprite_tools.anim.paused", "Paused");
		std::ostringstream ss;
		const auto count = m_Animation ? m_Animation->GetFrameCount() : 0;
		ss << state << "  " << std::fixed << std::setprecision(2) << m_PlayheadTime << " s   "
			<< (count ? m_ActiveSampledFrame + 1 : 0) << "/" << count;
		Wui::LiteralLabel(ctx, progress, ss.str(), m_IsPlaying ? theme.Accent : theme.TextMuted, theme.FontSizeCaption);

		const float bodyY = ctrlBar.Y + ctrlBar.H + 8;
		if (bodyY + 8 >= rect.Y + rect.H) return;
		SpriteEditor::Columns columns(ctx, { rect.X + 8, bodyY, rect.W - 16, rect.Y + rect.H - bodyY - 8 },
			theme, m_PanelId, 320, 232, 284, 232, 280, m_BodyScroll);
		const auto& leftCol = columns.Left;
		Wui::PanelBackground(ctx, leftCol, theme.ContentBg, 4.0f);

		float alY = leftCol.Y + 8.0f;
		Wui::Label(ctx, { leftCol.X + 10.0f, alY }, Wui::Tr("panel.sprite_tools.anim.binding", "Atlas binding"), theme.Text, 12.0f);
		alY += 22.0f;

		const std::string atlasLabel = Wui::Tr("panel.sprite_animation.atlas", "Linked atlas");
		const float atlasLabelW = std::min(ctx.MeasureTextWidth(atlasLabel, theme.FontSizeCaption) + 8.0f, leftCol.W * 0.40f);
		Wui::LabelWithTerm(ctx, { leftCol.X + 8.0f, alY + 4.0f }, atlasLabel, "", theme.TextMuted,
			theme.FontSizeCaption, theme, atlasLabelW - 4.0f);
		const Wui::WuiRect atlasRect { leftCol.X + 8.0f + atlasLabelW, alY, leftCol.W - 16.0f - atlasLabelW, 24.0f };
		std::shared_ptr<TextureAtlas> validated;
		Editor::AssetFieldOptions atlasOptions;
		atlasOptions.Extensions = ".watlas";
		atlasOptions.Owner = ctx.PanelId() + "/atlas";
		atlasOptions.Enabled = m_Animation != nullptr;
		atlasOptions.Tooltip = Wui::Tr("panel.sprite_animation.atlas.tip", "The atlas must contain every sprite used by the animation.");
		atlasOptions.ValidateCommit = [this, &validated](const std::string& path)
		{
			if (path.empty())
				return true;
			validated = TextureAtlas::LoadFromFile(path);
			if (validated && m_Animation)
			{
				const auto& frames = m_Animation->GetAllFrames();
				if (std::all_of(frames.begin(), frames.end(), [&](const auto& frame) {
					return validated->FindSubTexture(frame.NameString) != nullptr;
				}))
					return true;
			}
			m_StatusFeedback = Wui::Tr("panel.sprite_animation.atlas.invalid", "Cannot read the atlas or one or more frames are missing.");
			return false;
		};
		std::string atlasPath = m_EditAtlasPath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(atlasOptions.Owner.c_str()), atlasRect, atlasLabel, atlasPath, atlasOptions, host))
		{
			m_AssetHistory.Push(atlasLabel, m_EditAtlasPath, atlasPath,
				[this](const std::string& expected, const std::string& replacement)
				{
					if (!m_Animation || m_Animation->GetAtlasPath() != expected)
						return false;
					m_Animation->SetAtlasPath(replacement);
					EnsureAnimationAtlasLoaded();
					MarkEdited();
					return true;
				});
			m_Animation->SetAtlasPath(atlasPath);
			EnsureAnimationAtlasLoaded(std::move(validated));
			MarkEdited();
			m_StatusFeedback.clear();
		}
		alY += 26.0f;

		// One-click import all slices from atlas button
		const Wui::WuiRect btnImportAll { leftCol.X + 6.0f, alY, leftCol.W - 12.0f, 22.0f };
		Wui::Tooltip(ctx, btnImportAll, Wui::Tr("panel.sprite_tools.anim.import_tip", "Import every atlas slice as a frame"));
		const auto importLabel = m_Animation->GetFrameCount() > 0 ? SpriteFiles::Text("替换全部帧…", "Replace all frames…")
			: Wui::Tr("panel.sprite_tools.anim.import", "Import all frames");
		if (Wui::ButtonEx(ctx, Wui::HashId("anim.btn.import_all"), btnImportAll, importLabel, theme,
			m_Atlas && m_Atlas->GetSubTextureCount() > 0, false, importLabel))
		{
			if (m_Animation->GetFrameCount()) m_ConfirmImport = true;
			else ImportAllAtlasSlices();
		}
		alY += 28.0f;

		// Frames Summary
		size_t fCount = m_Animation ? m_Animation->GetFrameCount() : 0;
		float totalDur = m_Animation ? m_Animation->GetTotalDuration() : 0.0f;
		std::ostringstream durInfo;
		durInfo << std::fixed << std::setprecision(3) << totalDur;
		Wui::LiteralLabel(ctx, { leftCol.X + 8, alY, leftCol.W - 16, 20 },
			Wui::TrFormat("panel.sprite_tools.anim.duration", "{seconds} s · {count} frames", { { "seconds", durInfo.str() }, { "count", std::to_string(fCount) } }), theme.TextMuted, theme.FontSizeCaption);
		alY += 20.0f;

		// Frame Toolbar: Add Frame, Delete Frame
		const float fBtnHalfW = (leftCol.W - 20.0f) * 0.5f;

		const Wui::WuiRect btnAddF { leftCol.X + 6.0f, alY, fBtnHalfW, 22.0f };
		const bool canAddFrame = m_Atlas && m_Atlas->GetSubTextureCount() > 0;
		if (Wui::ActionButton(ctx, Wui::HashId("anim.btn.add_frame"), btnAddF, Wui::Tr("panel.sprite_tools.anim.add", "Add frame"), theme, canAddFrame,
			Wui::Tr("panel.sprite_animation.add.tip", "Add a frame from the linked atlas. Link a nonempty atlas first."), false))
		{
			const std::string defSub = m_Atlas->FindSubTexture(m_EditFrameSub)
				? m_EditFrameSub : m_Atlas->GetAllSubTextures().front().Name;
			float dur = m_FrameRate > 0.0f ? (1.0f / m_FrameRate) : 0.0833f;
			AddFrame(defSub, dur, "");
		}

		const Wui::WuiRect btnDelF { leftCol.X + 10.0f + fBtnHalfW, alY, fBtnHalfW, 22.0f };
		Wui::Tooltip(ctx, btnDelF, Wui::Tr("panel.sprite_tools.anim.delete_tip", "Delete the selected frame"));
		if (Wui::Button(ctx, Wui::HashId("anim.btn.del_frame"), btnDelF, Wui::Tr("panel.sprite_tools.anim.delete", "Delete frame"), theme))
		{
			if (m_SelectedFrameIndex >= 0)
				DeleteFrame(static_cast<size_t>(m_SelectedFrameIndex));
		}
		alY += 26.0f;

		// Frame List Box with ScrollArea
		float fListH = leftCol.H - (alY - leftCol.Y) - 6.0f;
		const Wui::WuiRect fListRect { leftCol.X + 6.0f, alY, leftCol.W - 12.0f, fListH };
		Wui::PanelBackground(ctx, fListRect, theme.PanelBg, 2.0f);

		if (m_Animation)
		{
			const auto& allFrames = m_Animation->GetAllFrames();
			const float totalH = static_cast<float>(allFrames.size()) * 26.0f + 6.0f;
			if (totalH > fListRect.H) columns.ReserveWheel(fListRect);
			Wui::BeginScrollArea(ctx, fListRect, totalH, m_ListScrollY, theme, Wui::HashId("anim.scroll.list"));
			float itemY = fListRect.Y - m_ListScrollY + 3.0f;
			for (size_t i = 0; i < allFrames.size(); ++i)
			{
				const Wui::WuiRect itemRect { fListRect.X + 4.0f, itemY, fListRect.W - 8.0f, 22.0f };
				bool isSelected = (static_cast<int>(i) == m_SelectedFrameIndex);
				bool isPlayingNow = (m_IsPlaying && i == m_ActiveSampledFrame);

				std::ostringstream rowLabel;
				if (isPlayingNow) rowLabel << state << " ";
				rowLabel << "#" << (i + 1) << " " << allFrames[i].NameString
						 << " (" << std::fixed << std::setprecision(2) << allFrames[i].Duration << "s)";
				if (!allFrames[i].EventTag.empty())
					rowLabel << " [" << allFrames[i].EventTag << "]";

				const std::string fBtnId = "anim.item." + std::to_string(i);
				if (Wui::ButtonEx(ctx, Wui::HashId(fBtnId.c_str()), itemRect, rowLabel.str(), theme, true, isSelected, rowLabel.str()))
				{
					CommitToSelectedFrame();
					m_SelectedFrameIndex = static_cast<int>(i);
					m_ActiveSampledFrame = static_cast<uint32_t>(i);
					SyncFromSelectedFrame();
				}
				itemY += 26.0f;
			}
			Wui::EndScrollArea(ctx);
		}

		// 4. Right Column: Top Live Flipbook Canvas + Bottom Frame Inspector
		const auto& rightCol = columns.Right;
		const float canvasH = std::max(112.0f, std::min(rightCol.H - 160, rightCol.H * 0.62f));
		const Wui::WuiRect canvasBox { rightCol.X, rightCol.Y, rightCol.W, canvasH };
		Wui::PanelBackground(ctx, canvasBox, theme.ContentBg, 4.0f);

		std::string frameInfo = Wui::Tr("panel.sprite_tools.anim.no_frames", "No frames");
		if (m_Animation && m_ActiveSampledFrame < m_Animation->GetFrameCount())
		{
			const auto* f = m_Animation->GetFrame(m_ActiveSampledFrame);
			if (f) frameInfo = "#" + std::to_string(m_ActiveSampledFrame + 1) + " " + f->NameString;
		}
		std::string canvasTitle = Wui::Tr("panel.sprite_tools.anim.preview", "Animation preview") + " · " + frameInfo;
		Wui::LiteralLabel(ctx, { canvasBox.X + 12, canvasBox.Y + 4, canvasBox.W - 24, 20 }, canvasTitle, m_IsPlaying ? theme.Accent : theme.Text, theme.FontSizeCaption);

		const Wui::WuiRect innerCanvas { canvasBox.X + 8.0f, canvasBox.Y + 28.0f, canvasBox.W - 16.0f, canvasBox.H - 36.0f };
		Wui::DrawPanelSurface(ctx, innerCanvas, theme);

		if (m_Animation && m_ActiveSampledFrame < m_Animation->GetFrameCount())
		{
			const auto* f = m_Animation->GetFrame(m_ActiveSampledFrame);
			const SubTexture2D* sub = (f && m_Atlas) ? m_Atlas->FindSubTexture(f->NameString) : nullptr;
			if (sub)
			{
				const float sliceW = sub->PixelRect.z > 0.0f ? sub->PixelRect.z : 32.0f;
				const float sliceH = sub->PixelRect.w > 0.0f ? sub->PixelRect.w : 32.0f;

				const float maxDrawW = innerCanvas.W - 24.0f;
				const float maxDrawH = innerCanvas.H - 40.0f;
				float scale = std::min(maxDrawW / sliceW, maxDrawH / sliceH);
				if (scale > 1.0f) scale = std::floor(scale);
				scale = std::max(scale, 0.0f);

				const float drawW = sliceW * scale;
				const float drawH = sliceH * scale;
				const Wui::WuiRect imgRect {
					innerCanvas.X + (innerCanvas.W - drawW) * 0.5f,
					innerCanvas.Y + (innerCanvas.H - 16 - drawH) * 0.5f,
					drawW,
					drawH
				};

				if (m_UiTextureId != 0 && m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
				{
					const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
					const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
					const float u0 = sub->PixelRect.x * invW;
					const float v0 = sub->PixelRect.y * invH;
					const float uW = sliceW * invW;
					const float vH = sliceH * invH;

					Wui::Image(ctx, imgRect, m_UiTextureId, { u0, v0, uW, vH }, theme);
				}

				// Pivot Crosshair (cyan cross)
				const float pvScreenX = imgRect.X + sub->Pivot.x * imgRect.W;
				const float pvScreenY = imgRect.Y + (1.0f - sub->Pivot.y) * imgRect.H;
				const Wui::WuiColor pvCol { 0.15f, 0.95f, 0.95f, 1.0f };
				Wui::LineSegment(ctx, { pvScreenX - 8.0f, pvScreenY }, { pvScreenX + 8.0f, pvScreenY }, pvCol, 1.5f);
				Wui::LineSegment(ctx, { pvScreenX, pvScreenY - 8.0f }, { pvScreenX, pvScreenY + 8.0f }, pvCol, 1.5f);

				// HUD Badge
				std::ostringstream hudStr;
				hudStr << state << " · " << f->NameString << " (" << static_cast<int>(sliceW)
					   << "x" << static_cast<int>(sliceH) << " px) · " << std::fixed << std::setprecision(3) << f->Duration << "s";
				if (!f->EventTag.empty())
					hudStr << " · " << Wui::Tr("panel.sprite_tools.anim.event", "Event") << " [" << f->EventTag << "]";
				Wui::LiteralLabel(ctx, { innerCanvas.X + 8, innerCanvas.Y + innerCanvas.H - 20, innerCanvas.W - 16, 20 }, hudStr.str(), theme.TextMuted, theme.FontSizeCaption);
			}
		}

		// Bottom Half: Selected Frame Inspector
		{
			const Wui::WuiRect inspBox { rightCol.X, rightCol.Y + canvasH + 8, rightCol.W, rightCol.H - canvasH - 8 };
			Wui::PanelBackground(ctx, inspBox, theme.ContentBg, 4.0f);

			Wui::Label(ctx, { inspBox.X + 12.0f, inspBox.Y + 8.0f }, Wui::Tr("panel.sprite_tools.anim.inspect", "Frame properties"), theme.Text, 12.5f);

			float fieldY = inspBox.Y + 28.0f;
			if (m_SelectedFrameIndex >= 0 && m_Animation &&
				m_SelectedFrameIndex < static_cast<int>(m_Animation->GetFrameCount()))
			{
				bool fieldsChanged = false;

				const float labelW = std::min(112.0f, inspBox.W * 0.36f);
				const float fieldX = inspBox.X + 12 + labelW;
				const float fieldW = std::clamp(inspBox.W - labelW - 24, 0.0f, 320.0f);
				const std::string spriteLabel = Wui::Tr("panel.sprite_animation.sprite", "Frame sprite");
				Wui::LabelWithTerm(ctx, { inspBox.X + 12.0f, fieldY + 4.0f }, spriteLabel, "", theme.TextMuted,
					theme.FontSizeCaption, theme, labelW - 4);
				const Wui::WuiRect subRect { fieldX, fieldY, fieldW, 24.0f };
				Editor::AssetFieldOptions spriteOptions;
				spriteOptions.Extensions = ".watlas";
				spriteOptions.BoundAtlas = m_EditAtlasPath;
				std::replace(spriteOptions.BoundAtlas.begin(), spriteOptions.BoundAtlas.end(), '\\', '/');
				if (spriteOptions.BoundAtlas.rfind("assets/", 0) == 0)
					spriteOptions.BoundAtlas.erase(0, 7);
				spriteOptions.AllowClear = false;
				spriteOptions.Enabled = m_Atlas && m_Atlas->GetSubTextureCount() != 0;
				spriteOptions.ValidateCommit = [this](const std::string& name)
				{
					return m_Atlas && m_Atlas->FindSubTexture(name) != nullptr;
				};
				const auto index = static_cast<size_t>(m_SelectedFrameIndex);
				spriteOptions.Owner = ctx.PanelId() + "/frame/" + std::to_string(index) + "/" + m_EditAtlasPath;
				const std::string before = m_EditFrameSub;
				std::string picked = before;
				if (Editor::AssetReferenceField(ctx, Wui::HashId(spriteOptions.Owner.c_str()), subRect, spriteLabel,
					picked, spriteOptions, host) && m_Atlas && m_Atlas->FindSubTexture(picked))
				{
					m_AssetHistory.Push(spriteLabel, before, picked, [this, index](const std::string& expected, const std::string& replacement)
					{
						const auto* current = m_Animation ? m_Animation->GetFrame(index) : nullptr;
						if (!current || current->NameString != expected)
							return false;
						auto frames = m_Animation->GetAllFrames();
						frames[index] = SpriteAnimationFrame(replacement, current->Duration, current->EventTag);
						m_Animation->ClearFrames();
						for (const auto& frame : frames)
							m_Animation->AddFrame(frame);
						SyncFromSelectedFrame();
						MarkEdited();
						return true;
					});
					m_EditFrameSub = std::move(picked);
					fieldsChanged = true;
				}
				fieldY += 28.0f;

				// Duration (s) input
				Wui::LiteralLabel(ctx, { inspBox.X + 12, fieldY, labelW - 4, 24 }, Wui::Tr("panel.sprite_tools.anim.seconds", "Duration (s)"), theme.TextMuted, theme.FontSizeCaption);
				const Wui::WuiRect durRect { fieldX, fieldY, std::min(96.0f, fieldW), 22.0f };
				if (Wui::DragFloat(ctx, Wui::HashId("anim.field.dur"), durRect, m_EditFrameDuration, 0.01f, 0.01f, 10.0f, theme))
				{
					fieldsChanged = true;
				}
				fieldY += 26.0f;

				// Event Tag input
				Wui::LiteralLabel(ctx, { inspBox.X + 12, fieldY, labelW - 4, 24 }, Wui::Tr("panel.sprite_tools.anim.event_tag", "Event tag"), theme.TextMuted, theme.FontSizeCaption);
				const Wui::WuiRect evtRect { fieldX, fieldY, fieldW, 22.0f };
				std::string oldEvt = m_EditFrameEvent;
				if (Wui::TextField(ctx, Wui::HashId("anim.field.evt"), evtRect, m_EditFrameEvent, theme) || m_EditFrameEvent != oldEvt)
				{
					fieldsChanged = true;
				}

				if (fieldsChanged)
				{
					MarkEdited();
					CommitToSelectedFrame();
				}
			}
			else
			{
				Wui::LiteralLabel(ctx, { inspBox.X + 12, fieldY, inspBox.W - 24, 24 }, Wui::Tr("panel.sprite_tools.anim.select", "Select a frame to edit it."), theme.TextMuted, theme.FontSizeCaption);
			}

			// Status Feedback Bar
			const Wui::WuiRect statusRect { inspBox.X + 12.0f, inspBox.Y + inspBox.H - 22.0f, inspBox.W - 24.0f, 18.0f };
			Wui::LiteralLabel(ctx, statusRect, m_StatusFeedback, theme.TextMuted, theme.FontSizeCaption);
		}
	}
}

namespace World
{
	void SpriteAnimationEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_BodyScroll, m_IsPlaying, m_PlayheadTime, m_SelectedFrameIndex, m_ActiveSampledFrame,
			m_EditFrameSub, m_EditFrameDuration, m_EditFrameEvent, m_ListScrollY);
		view.Fresh(m_ChooseVersion, m_ConfirmImport, m_ViewRevision);
		view.Init(m_LastFrameTime, std::chrono::steady_clock::now());
	}
}
