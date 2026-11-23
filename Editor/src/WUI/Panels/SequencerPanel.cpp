#include "wldpch.h"
#include "WUI/Panels/SequencerPanel.h"

#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Command/CommandHistory.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace World
{
	
	static inline Wui::WuiId SeqId(const char* pfx, size_t a = 0, size_t b = 0, size_t c = 0)
	{
		char buf[128] = {};
		std::snprintf(buf, sizeof(buf), "%s.%zu.%zu.%zu", pfx, a, b, c);
		return Wui::HashId(buf);
	}

	std::string SequencerPanel::s_PendingOpenPath;

	void SequencerPanel::RequestOpenAsset(const std::string& path)
	{
		s_PendingOpenPath = path;
	}

	void SequencerPanel::LoadAsset(const std::string& path)
	{
		if (path.empty())
			return;

		std::string logical = path;
		std::replace(logical.begin(), logical.end(), '\\', '/');

		std::filesystem::path p(logical);
		std::filesystem::path phys = p;
		if (!std::filesystem::exists(phys))
		{
			if (logical.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty())
				phys = Paths::EngineContentRoot() / logical.substr(7);
			else if (!Paths::AssetRoot().empty() && std::filesystem::exists(Paths::AssetRoot() / p))
				phys = Paths::AssetRoot() / p;
			else if (!Paths::ProjectDir().empty() && std::filesystem::exists(Paths::ProjectDir() / p))
				phys = Paths::ProjectDir() / p;
		}

		std::string err;
		if (!SequenceIO::ReadFile(phys.string(), m_Sequence, &err))
		{
			m_StatusFeedback = "Failed to load sequence: " + (err.empty() ? "unknown error" : err);
			return;
		}

		m_LoadedPath = logical;
		m_CurrentTime = 0.0f;
		m_Playing = false;
		m_Dirty = false;
		m_PanelTitle = "Sequencer - " + (m_Sequence.Name.empty() ? p.stem().string() : m_Sequence.Name);
		m_StatusFeedback = "Loaded sequence: " + m_LoadedPath + " (" + std::to_string(m_Sequence.TotalTrackCount()) + " tracks)";
	}

	void SequencerPanel::NewSequence(PanelHost& host)
	{
		const std::filesystem::path root = Paths::AssetRoot();
		if (root.empty())
		{
			m_StatusFeedback = "No active project asset root to create sequence.";
			return;
		}
		const std::filesystem::path seqDir = root / "sequences";
		std::error_code ec;
		std::filesystem::create_directories(seqDir, ec);
		std::filesystem::path target = seqDir / "new_sequence.wseq";
		for (int idx = 1; std::filesystem::exists(target, ec); ++idx)
			target = seqDir / ("new_sequence_" + std::to_string(idx) + ".wseq");

		SequenceAssetData fresh;
		fresh.Identity = GenerateAssetId();
		fresh.Name = target.stem().string();
		fresh.Duration = 5.0f;
		fresh.FrameRate = 30.0f;
		fresh.Loop = true;

		std::string err;
		if (!SequenceIO::WriteFile(target.string(), fresh, &err))
		{
			m_StatusFeedback = "Failed to create sequence: " + (err.empty() ? "file error" : err);
			return;
		}
		const std::string logical = std::filesystem::relative(target, root, ec).generic_string();
		LoadAsset(logical.empty() ? target.generic_string() : logical);
		host.Notify("Created Level Sequence: " + m_LoadedPath);
	}

	void SequencerPanel::OpenSequencePicker(PanelHost& host)
	{
		host.OpenAssetPicker("Open Level Sequence (.wseq)", AssetCategory::Sequence,
			[this](const std::string& picked)
			{
				if (!picked.empty())
					LoadAsset(picked);
			});
	}

	void SequencerPanel::SaveAsset()
	{
		if (m_LoadedPath.empty())
		{
			const std::filesystem::path root = Paths::AssetRoot();
			if (root.empty())
			{
				m_StatusFeedback = "No active project asset root to save sequence.";
				return;
			}
			const std::filesystem::path seqDir = root / "sequences";
			std::error_code ec;
			std::filesystem::create_directories(seqDir, ec);
			std::string baseName = m_Sequence.Name.empty() ? "new_sequence" : m_Sequence.Name;
			for (char& ch : baseName)
				if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) ch = '_';
			std::filesystem::path target = seqDir / (baseName + ".wseq");
			for (int idx = 1; std::filesystem::exists(target, ec); ++idx)
				target = seqDir / (baseName + "_" + std::to_string(idx) + ".wseq");
			if (!m_Sequence.Identity.IsValid())
				m_Sequence.Identity = GenerateAssetId();
			if (m_Sequence.Name.empty())
				m_Sequence.Name = target.stem().string();
			const std::string rel = std::filesystem::relative(target, root, ec).generic_string();
			m_LoadedPath = rel.empty() ? target.generic_string() : rel;
			m_PanelTitle = "Sequencer - " + m_Sequence.Name;
		}

		std::filesystem::path phys(m_LoadedPath);
		if (!phys.is_absolute() && !Paths::AssetRoot().empty())
			phys = Paths::AssetRoot() / phys;

		std::error_code dirEc;
		if (phys.has_parent_path())
			std::filesystem::create_directories(phys.parent_path(), dirEc);

		std::string err;
		if (!SequenceIO::WriteFile(phys.string(), m_Sequence, &err))
		{
			m_StatusFeedback = "Failed to save sequence: " + (err.empty() ? "file error" : err);
			return;
		}

		m_Dirty = false;
		SequencerSystem::ClearCache();
		m_StatusFeedback = "Saved sequence to disk: " + m_LoadedPath;
	}

	void SequencerPanel::EvaluateScene(PanelHost& host, float prevTime, float currTime, bool isPlaying)
	{
		if (const Ref<Scene> scene = host.GetActiveScene())
		{
			SequencerSystem::EvaluateAtTime(*scene, m_Sequence, prevTime, currTime, isPlaying);
		}
	}

	void SequencerPanel::BindToSceneEntity(PanelHost& host)
	{
		if (m_LoadedPath.empty())
		{
			SaveAsset();
			if (m_LoadedPath.empty()) return;
		}

		Entity sel = host.GetSelectedEntity();
		const Ref<Scene> scene = host.GetActiveScene();
		if (!sel.IsValid() || !scene)
		{
			m_StatusFeedback = "Please select an entity in the Hierarchy to bind this sequence.";
			return;
		}

		const std::string entName = sel.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(sel.GetComponent<TagComponent>().Tag)
			: "Entity";

		scene->DeferStructuralChange([this, sel](Scene& s)
		{
			Entity ent = sel;
			if (!ent.HasComponent<SequencerComponent>())
				ent.AddComponent<SequencerComponent>();

			auto& comp = ent.GetComponent<SequencerComponent>();
			comp.SequenceAsset = AssetRef::FromPath(m_LoadedPath);
			comp.Duration = m_Sequence.Duration;
			comp.ActiveTrackCount = m_Sequence.TotalTrackCount();
			comp.Playing = m_Playing ? 1 : 0;
			comp.Loop = m_Sequence.Loop ? 1 : 0;
			comp.PlaybackSpeed = m_PlaybackSpeed;
			comp.CurrentTime = m_CurrentTime;
			comp.Loaded = 1;
		});

		host.MarkDocumentDirty();
		m_StatusFeedback = "Bound sequence to selected entity: " + entName;
	}

	void SequencerPanel::SpawnPlayerInScene(PanelHost& host)
	{
		if (m_LoadedPath.empty())
		{
			SaveAsset();
			if (m_LoadedPath.empty()) return;
		}

		const Ref<Scene> scene = host.GetActiveScene();
		if (!scene)
		{
			m_StatusFeedback = "No active scene to spawn player.";
			return;
		}

		Entity spawned;
		const std::string name = m_Sequence.Name.empty() ? "Level Sequencer" : (m_Sequence.Name + " Player");
		if (scene->DeferStructuralChange([this, &spawned, name](Scene& s)
		{
			spawned = Entity::CreateEntity(&s, name);
			spawned.AddComponent<TransformComponent>();
			auto& comp = spawned.AddComponent<SequencerComponent>();
			comp.SequenceAsset = AssetRef::FromPath(m_LoadedPath);
			comp.Duration = m_Sequence.Duration;
			comp.ActiveTrackCount = m_Sequence.TotalTrackCount();
			comp.Playing = 1;
			comp.Loop = 1;
			comp.PlaybackSpeed = m_PlaybackSpeed;
			comp.CurrentTime = 0.0f;
			comp.Loaded = 1;
		}) && spawned.IsValid())
		{
			host.SetSelectedEntity(spawned);
			host.PushCommand(std::make_unique<EntityCreateCommand>(spawned, "Spawn Sequencer Player"));
			host.MarkDocumentDirty();
			m_StatusFeedback = "Spawned sequencer entity in scene: " + name;
		}
	}

	void SequencerPanel::AddTransformTrack(const std::string& entityName, PanelHost& host)
	{
		SeqTransformTrack tr;
		tr.TargetEntityName = entityName.empty() ? "Entity" : entityName;
		glm::vec3 loc(0.0f);
		glm::vec3 rot(0.0f);
		glm::vec3 scl(1.0f);
		Entity sel = host.GetSelectedEntity();
		if (sel.IsValid() && sel.HasComponent<TransformComponent>())
		{
			const auto& tc = sel.GetComponent<TransformComponent>();
			loc = tc.Location;
			rot = glm::degrees(glm::eulerAngles(tc.Rotation));
			scl = tc.Scale;
			if (entityName.empty() && sel.HasComponent<TagComponent>())
				tr.TargetEntityName = StringPool::Get().NameOf(sel.GetComponent<TagComponent>().Tag);
		}
		tr.Keys.push_back({ m_CurrentTime, loc, rot, scl });
		m_Sequence.TransformTracks.push_back(std::move(tr));
		m_Dirty = true;
		m_StatusFeedback = "Added Transform track for: " + m_Sequence.TransformTracks.back().TargetEntityName;
	}

	void SequencerPanel::AddMorphTrack(const std::string& entityName, uint32_t slot)
	{
		SeqMorphTrack mr;
		mr.TargetEntityName = entityName.empty() ? "Mannequin" : entityName;
		mr.ChannelSlot = slot;
		mr.Keys.push_back({ m_CurrentTime, 1.0f });
		m_Sequence.MorphTracks.push_back(std::move(mr));
		m_Dirty = true;
		m_StatusFeedback = "Added Morph track on slot " + std::to_string(slot);
	}

	void SequencerPanel::AddClipSpan(const std::string& entityName, const std::string& clipPath, float start, float end)
	{
		SeqAnimClipSpan cl;
		cl.TargetEntityName = entityName.empty() ? "Mannequin" : entityName;
		cl.ClipPath = clipPath.empty() ? "engine/animation/mannequin_idle.wclip" : clipPath;
		cl.StartTime = start;
		cl.EndTime = end > start ? end : (start + 1.5f);
		cl.PlaybackSpeed = 1.0f;
		m_Sequence.AnimationSpans.push_back(std::move(cl));
		m_Dirty = true;
		m_StatusFeedback = "Added Animation Clip span: " + cl.ClipPath;
	}

	void SequencerPanel::AddCameraTrack(const std::string& entityName, float fov)
	{
		SeqCameraTrack cm;
		cm.TargetEntityName = entityName.empty() ? "Showcase Camera" : entityName;
		cm.Keys.push_back({ m_CurrentTime, fov });
		m_Sequence.CameraTracks.push_back(std::move(cm));
		m_Dirty = true;
		m_StatusFeedback = "Added Camera FOV track for: " + cm.TargetEntityName;
	}

	void SequencerPanel::AddLightTrack(const std::string& entityName, float intensity, const glm::vec3& color)
	{
		SeqLightTrack lt;
		lt.TargetEntityName = entityName.empty() ? "Key Light" : entityName;
		lt.Keys.push_back({ m_CurrentTime, intensity, color });
		m_Sequence.LightTracks.push_back(std::move(lt));
		m_Dirty = true;
		m_StatusFeedback = "Added Light track for: " + lt.TargetEntityName;
	}

	void SequencerPanel::AddEventCue(float time, const std::string& name, const std::string& payload)
	{
		SeqEventKey ev;
		ev.Time = time;
		ev.EventName = name.empty() ? "PlaySound" : name;
		ev.Payload = payload;
		m_Sequence.Events.push_back(std::move(ev));
		m_Dirty = true;
		m_StatusFeedback = "Added Event Cue: " + ev.EventName;
	}

	bool SequencerPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)shift; (void)alt;
		if (keyCode == 32) // Space: Toggle Play/Pause
		{
			m_Playing = !m_Playing;
			return true;
		}
		if (ctrl && keyCode == 83) // Ctrl+S: Save
		{
			SaveAsset();
			return true;
		}
		return false;
	}

	void SequencerPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);

		if (!s_PendingOpenPath.empty())
		{
			const std::string pending = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(pending);
		}

		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		float y = rect.Y + pad;

		// -------------------------------------------------------------------------
		// 1. Header & Sequence Properties Toolbar
		// -------------------------------------------------------------------------
		const float hdrH = 74.0f;
		const Wui::WuiRect hdrRect { rect.X + pad, y, std::max(120.0f, rect.W - pad * 2.0f), hdrH };
		Wui::PanelBackground(ctx, hdrRect, theme.PanelHeader, 4.0f);

		// Line 1: Title, Path, Bind, Spawn, Save
		float hx = hdrRect.X + 8.0f;
		float hy = hdrRect.Y + 6.0f;
		Wui::PanelBackground(ctx, { hx, hy, 130.0f, rowH }, theme.Accent, 3.0f);
		Wui::Label(ctx, { hx + 10.0f, hy + (rowH - 12.0f) * 0.5f }, "[SEQ] SEQUENCER", { 1.0f, 1.0f, 1.0f, 1.0f }, theme.FontSizeSmall);
		hx += 130.0f + gap;

		const float newW = 54.0f;
		const float openW = 58.0f;
		const float bindW = 72.0f;
		const float spawnW = 88.0f;
		const float saveW = 68.0f;
		const float rightClusterW = newW + openW + bindW + spawnW + saveW + gap * 5.0f;
		float rbtnX = std::max(hx + 80.0f, hdrRect.X + hdrRect.W - rightClusterW);

		const std::string pathLabel = m_LoadedPath.empty() ? "(未保存序列 - 点击 New/Open 或直接编辑后 Save)" : m_LoadedPath;
		const float availPathW = std::max(40.0f, rbtnX - hx - gap);
		{
			Wui::ClipScope pathClip(ctx, { hx, hy, availPathW, rowH });
			Wui::Label(ctx, { hx, hy + (rowH - 12.0f) * 0.5f }, pathLabel, m_LoadedPath.empty() ? theme.TextMuted : theme.Text, theme.FontSizeSmall);
		}

		if (Wui::Button(ctx, Wui::HashId("seq.btn.new"), { rbtnX, hy, newW, rowH }, "New", theme))
			NewSequence(host);
		Wui::Tooltip(ctx, { rbtnX, hy, newW, rowH }, "在 assets/sequences/ 下新建一个 .wseq 关卡序列资产并打开");

		rbtnX += newW + gap;
		if (Wui::Button(ctx, Wui::HashId("seq.btn.open"), { rbtnX, hy, openW, rowH }, "Open…", theme))
			OpenSequencePicker(host);
		Wui::Tooltip(ctx, { rbtnX, hy, openW, rowH }, "打开资产选择器加载已有 .wseq 关卡序列资产");

		rbtnX += openW + gap;
		if (Wui::Button(ctx, Wui::HashId("seq.btn.bind"), { rbtnX, hy, bindW, rowH }, "Bind Sel", theme))
			BindToSceneEntity(host);
		Wui::Tooltip(ctx, { rbtnX, hy, bindW, rowH }, "将当前序列绑定到场景中选中的实体 (若未保存将自动落盘 .wseq)");

		rbtnX += bindW + gap;
		if (Wui::Button(ctx, Wui::HashId("seq.btn.spawn"), { rbtnX, hy, spawnW, rowH }, "Spawn Player", theme))
			SpawnPlayerInScene(host);
		Wui::Tooltip(ctx, { rbtnX, hy, spawnW, rowH }, "在当前场景新建一个关卡序列播放器实体 (若未保存将自动落盘 .wseq)");

		rbtnX += spawnW + gap;
		const bool canSave = m_Dirty || m_LoadedPath.empty();
		const char* saveLbl = m_LoadedPath.empty() ? "Save As" : (m_Dirty ? "Save*" : "Saved");
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.save"), { rbtnX, hy, saveW, rowH }, saveLbl, theme, true, canSave, "保存序列修改到 .wseq 文件 (Ctrl+S)；新建序列时自动落盘到 sequences/"))
			SaveAsset();

		// Line 2: Sequence Properties (Name, Duration, FrameRate, Loop, + Add Track)
		hy += rowH + 6.0f;
		hx = hdrRect.X + 8.0f;

		Wui::Label(ctx, { hx, hy + (rowH - 12.0f) * 0.5f }, "Name:", theme.TextMuted, theme.FontSizeSmall);
		hx += 44.0f;
		if (Wui::TextField(ctx, Wui::HashId("seq.prop.name"), { hx, hy, 130.0f, rowH }, m_Sequence.Name, theme))
			m_Dirty = true;
		hx += 130.0f + gap * 2.0f;

		Wui::Label(ctx, { hx, hy + (rowH - 12.0f) * 0.5f }, "Duration (s):", theme.TextMuted, theme.FontSizeSmall);
		hx += 78.0f;
		float dur = m_Sequence.Duration;
		if (Wui::DragFloat(ctx, Wui::HashId("seq.prop.dur"), { hx, hy, 64.0f, rowH }, dur, 0.1f, 0.1f, 3600.0f, theme))
		{
			m_Sequence.Duration = std::max(0.1f, dur);
			m_Dirty = true;
		}
		hx += 64.0f + gap * 2.0f;

		Wui::Label(ctx, { hx, hy + (rowH - 12.0f) * 0.5f }, "FPS:", theme.TextMuted, theme.FontSizeSmall);
		hx += 34.0f;
		std::vector<std::string> fpsOpts { "24 FPS", "30 FPS", "60 FPS", "120 FPS" };
		int fpsIdx = 1;
		if (std::abs(m_Sequence.FrameRate - 24.0f) < 1.0f) fpsIdx = 0;
		else if (std::abs(m_Sequence.FrameRate - 60.0f) < 1.0f) fpsIdx = 2;
		else if (std::abs(m_Sequence.FrameRate - 120.0f) < 1.0f) fpsIdx = 3;
		if (Wui::Combo(ctx, Wui::HashId("seq.prop.fps"), { hx, hy, 84.0f, rowH }, "FPS", fpsOpts, fpsIdx, theme))
		{
			float rates[] = { 24.0f, 30.0f, 60.0f, 120.0f };
			m_Sequence.FrameRate = rates[fpsIdx];
			m_Dirty = true;
		}
		hx += 84.0f + gap * 2.0f;

		if (Wui::Checkbox(ctx, Wui::HashId("seq.prop.loop"), { hx, hy, 70.0f, rowH }, "Loop", m_Sequence.Loop, theme))
			m_Dirty = true;
		hx += 70.0f + gap * 3.0f;

		// + Add Track Button & Dropdown
		const float addTrkW = 110.0f;
		if (Wui::Button(ctx, Wui::HashId("seq.btn.addtrack"), { hx, hy, addTrkW, rowH }, "+ Add Track", theme))
			m_AddTrackPopupOpen = !m_AddTrackPopupOpen;
		Wui::Tooltip(ctx, { hx, hy, addTrkW, rowH }, "为时序动画添加新的通道轨道 (Transform, Morph, Animation, Camera, Light, Event)");

		// Add Track Popup Menu
		if (m_AddTrackPopupOpen)
		{
			const float menuW = 190.0f;
			const float menuH = 150.0f;
			const Wui::WuiRect menuRect { hx, hy + rowH + 2.0f, menuW, menuH };
			ctx.PushOverlay();
			Wui::PanelBackground(ctx, menuRect, theme.CardBg, 4.0f);
			ctx.RegisterOverlayRect(menuRect);

			float my = menuRect.Y + 4.0f;
			const float mw = menuW - 8.0f;

			std::string selName = "";
			Entity curSel = host.GetSelectedEntity();
			if (curSel.IsValid() && curSel.HasComponent<TagComponent>())
				selName = StringPool::Get().NameOf(curSel.GetComponent<TagComponent>().Tag);

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.tr"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Transform Track", true, theme))
			{
				AddTransformTrack(selName, host);
				m_AddTrackPopupOpen = false;
			}
			my += 24.0f;

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.mr"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Morph Target Track", true, theme))
			{
				AddMorphTrack(selName.empty() ? "Mannequin" : selName, 0);
				m_AddTrackPopupOpen = false;
			}
			my += 24.0f;

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.cl"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Animation Clip Span", true, theme))
			{
				AddClipSpan(selName.empty() ? "Mannequin" : selName, "engine/animation/mannequin_idle.wclip", 0.0f, 1.5f);
				m_AddTrackPopupOpen = false;
			}
			my += 24.0f;

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.cm"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Camera FOV Track", true, theme))
			{
				AddCameraTrack(selName.empty() ? "Showcase Camera" : selName, 45.0f);
				m_AddTrackPopupOpen = false;
			}
			my += 24.0f;

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.lt"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Light Track", true, theme))
			{
				AddLightTrack(selName.empty() ? "Key Light" : selName, 15.0f, glm::vec3(1.0f));
				m_AddTrackPopupOpen = false;
			}
			my += 24.0f;

			if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.ev"), { menuRect.X + 4.0f, my, mw, 22.0f }, "+ Event Cue", true, theme))
			{
				AddEventCue(m_CurrentTime, "TriggerAudio", "footstep");
				m_AddTrackPopupOpen = false;
			}

			ctx.PopOverlay();
			if (ctx.Input().MouseClicked[0] && !ctx.HitTestRaw(menuRect, ctx.Input().MousePos))
				m_AddTrackPopupOpen = false;
		}

		y += hdrH + gap;

		// -------------------------------------------------------------------------
		// 2. Transport & Interactive Scrub Timeline
		// -------------------------------------------------------------------------
		const float transH = 68.0f;
		const Wui::WuiRect transRect { rect.X + pad, y, std::max(120.0f, rect.W - pad * 2.0f), transH };
		Wui::PanelBackground(ctx, transRect, theme.CardBg, 4.0f);

		float ty = transRect.Y + 6.0f;
		const float tbtnW = 68.0f;
		float tx = transRect.X + 8.0f;

		// Play / Pause
		if (Wui::Button(ctx, Wui::HashId("seq.trans.play"), { tx, ty, tbtnW, rowH }, m_Playing ? "Pause" : "Play", theme))
			m_Playing = !m_Playing;

		tx += tbtnW + gap;
		// Stop / Rewind
		if (Wui::Button(ctx, Wui::HashId("seq.trans.stop"), { tx, ty, tbtnW, rowH }, "Stop", theme))
		{
			m_Playing = false;
			const float prev = m_CurrentTime;
			m_CurrentTime = 0.0f;
			EvaluateScene(host, prev, m_CurrentTime, false);
		}

		tx += tbtnW + gap;
		// Step Backward (1 frame)
		const float frameStep = 1.0f / std::max(1.0f, m_Sequence.FrameRate);
		if (Wui::Button(ctx, Wui::HashId("seq.trans.stepb"), { tx, ty, 32.0f, rowH }, "<|", theme))
		{
			const float prev = m_CurrentTime;
			m_CurrentTime = std::max(0.0f, m_CurrentTime - frameStep);
			EvaluateScene(host, prev, m_CurrentTime, false);
		}
		tx += 32.0f + gap;

		// Step Forward (1 frame)
		if (Wui::Button(ctx, Wui::HashId("seq.trans.stepf"), { tx, ty, 32.0f, rowH }, "|>", theme))
		{
			const float prev = m_CurrentTime;
			m_CurrentTime = std::min(m_Sequence.Duration, m_CurrentTime + frameStep);
			EvaluateScene(host, prev, m_CurrentTime, false);
		}
		tx += 32.0f + gap * 2.0f;

		// Playback Speed Combo
		std::vector<std::string> speedOpts { "0.5x", "1.0x", "1.5x", "2.0x" };
		int spdIdx = 1;
		if (std::abs(m_PlaybackSpeed - 0.5f) < 0.1f) spdIdx = 0;
		else if (std::abs(m_PlaybackSpeed - 1.5f) < 0.1f) spdIdx = 2;
		else if (std::abs(m_PlaybackSpeed - 2.0f) < 0.1f) spdIdx = 3;
		if (Wui::Combo(ctx, Wui::HashId("seq.trans.speed"), { tx, ty, 74.0f, rowH }, "Speed", speedOpts, spdIdx, theme))
		{
			float spds[] = { 0.5f, 1.0f, 1.5f, 2.0f };
			m_PlaybackSpeed = spds[spdIdx];
		}
		tx += 74.0f + gap * 3.0f;

		// Time and Frame Readout
		const float maxT = std::max(0.1f, m_Sequence.Duration);
		const uint32_t currFrame = static_cast<uint32_t>(m_CurrentTime * std::max(1.0f, m_Sequence.FrameRate));
		const uint32_t totalFrames = static_cast<uint32_t>(maxT * std::max(1.0f, m_Sequence.FrameRate));
		char timeBuf[128] = {};
		std::snprintf(timeBuf, sizeof(timeBuf), "Time: %05.2fs / %05.2fs  |  Frame: %u / %u",
			m_CurrentTime, maxT, currFrame, totalFrames);
		Wui::Label(ctx, { tx, ty + 4.0f }, timeBuf, theme.Accent, theme.FontSizeSmall);

		// Advancing Playhead when playing
		if (m_Playing)
		{
			const float dt = 1.0f / 60.0f;
			const float prev = m_CurrentTime;
			float next = m_CurrentTime + dt * std::max(0.0f, m_PlaybackSpeed);
			if (next >= maxT)
			{
				if (m_Sequence.Loop)
					next = std::fmod(next, maxT);
				else
				{
					next = maxT;
					m_Playing = false;
				}
			}
			m_CurrentTime = next;
			EvaluateScene(host, prev, m_CurrentTime, true);
		}

		ty += rowH + 6.0f;
		// Scrub bar
		const float scrubW = transRect.W - 16.0f;
		float scrubT = m_CurrentTime;
		Wui::DragBarFloat(ctx, Wui::HashId("seq.scrub.bar"), { transRect.X + 8.0f, ty, scrubW, rowH }, scrubT, 0.0f, maxT, theme);
		if (std::fabs(scrubT - m_CurrentTime) > 1e-4f)
		{
			const float prev = m_CurrentTime;
			m_CurrentTime = scrubT;
			EvaluateScene(host, prev, m_CurrentTime, m_Playing);
		}

		y += transH + gap;

		// -------------------------------------------------------------------------
		// 3. Scrollable Tracks Outline & Detailed Keyframe Table
		// -------------------------------------------------------------------------
		const float tracksH = std::max(100.0f, rect.H - (y - rect.Y) - 28.0f);
		const Wui::WuiRect trkViewport { rect.X + pad, y, std::max(120.0f, rect.W - pad * 2.0f), tracksH };
		Wui::PanelBackground(ctx, trkViewport, theme.CardBg, 4.0f);

		// Calculate total content height for scrolling
		float totalContentH = 30.0f;
		totalContentH += 26.0f;
		if (m_ExpandTransforms)
			for (const auto& tr : m_Sequence.TransformTracks)
				totalContentH += 26.0f + static_cast<float>(tr.Keys.size()) * 48.0f;

		totalContentH += 26.0f;
		if (m_ExpandMorphs)
			for (const auto& mr : m_Sequence.MorphTracks)
				totalContentH += 26.0f + static_cast<float>(mr.Keys.size()) * 26.0f;

		totalContentH += 26.0f;
		if (m_ExpandClips)
			totalContentH += static_cast<float>(m_Sequence.AnimationSpans.size()) * 28.0f;

		totalContentH += 26.0f;
		if (m_ExpandCameras)
			for (const auto& cm : m_Sequence.CameraTracks)
				totalContentH += 26.0f + static_cast<float>(cm.Keys.size()) * 26.0f;

		totalContentH += 26.0f;
		if (m_ExpandLights)
			for (const auto& lt : m_Sequence.LightTracks)
				totalContentH += 26.0f + static_cast<float>(lt.Keys.size()) * 28.0f;

		totalContentH += 26.0f;
		if (m_ExpandEvents)
			totalContentH += static_cast<float>(m_Sequence.Events.size()) * 26.0f;

		Wui::BeginScrollArea(ctx, trkViewport, totalContentH, m_ScrollY, theme);

		float curY = trkViewport.Y + 6.0f;
		const float itemW = trkViewport.W - 20.0f;

		char summaryBuf[192] = {};
		std::snprintf(summaryBuf, sizeof(summaryBuf),
			"Tracks (%u Total): %zu Transform, %zu Morph, %zu Animation, %zu Camera, %zu Light, %zu Events",
			m_Sequence.TotalTrackCount(),
			m_Sequence.TransformTracks.size(),
			m_Sequence.MorphTracks.size(),
			m_Sequence.AnimationSpans.size(),
			m_Sequence.CameraTracks.size(),
			m_Sequence.LightTracks.size(),
			m_Sequence.Events.size());
		Wui::Label(ctx, { trkViewport.X + 10.0f, curY + 2.0f }, summaryBuf, theme.TextMuted, theme.FontSizeCaption);
		curY += rowH;

		// A. Transform Tracks
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.tr"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandTransforms ? "-" : "+", theme))
				m_ExpandTransforms = !m_ExpandTransforms;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Transform Tracks (%zu)", m_Sequence.TransformTracks.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Success, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandTransforms)
			{
				for (size_t ti = 0; ti < m_Sequence.TransformTracks.size(); ++ti)
				{
					auto& tr = m_Sequence.TransformTracks[ti];
					const Wui::WuiRect trHead { trkViewport.X + 16.0f, curY, itemW - 16.0f, rowH };
					Wui::PanelBackground(ctx, trHead, theme.ContentBg, 2.0f);

					Wui::Label(ctx, { trHead.X + 6.0f, trHead.Y + 4.0f }, "Target:", theme.TextMuted, theme.FontSizeSmall);
					if (Wui::TextField(ctx, SeqId("seq.tr.name", ti), { trHead.X + 54.0f, trHead.Y + 2.0f, 130.0f, rowH - 4.0f }, tr.TargetEntityName, theme))
						m_Dirty = true;

					float trBtnX = trHead.X + trHead.W - 170.0f;
					if (Wui::Button(ctx, SeqId("seq.tr.addk", ti), { trBtnX, trHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "+ Key @ T", theme))
					{
						glm::vec3 loc(0.0f);
						glm::vec3 rot(0.0f);
						glm::vec3 scl(1.0f);
						if (!tr.Keys.empty())
						{
							loc = tr.Keys.back().Location;
							rot = tr.Keys.back().RotationEulerDeg;
							scl = tr.Keys.back().Scale;
						}
						Entity sel = host.GetSelectedEntity();
						if (sel.IsValid() && sel.HasComponent<TransformComponent>())
						{
							loc = sel.GetComponent<TransformComponent>().Location;
							rot = glm::degrees(glm::eulerAngles(sel.GetComponent<TransformComponent>().Rotation));
							scl = sel.GetComponent<TransformComponent>().Scale;
						}
						tr.Keys.push_back({ m_CurrentTime, loc, rot, scl });
						std::sort(tr.Keys.begin(), tr.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
						m_Dirty = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}
					Wui::Tooltip(ctx, { trBtnX, trHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "在当前播放头时间为该实体添加一个关键帧 (若场景已选中则抓取变换)");

					trBtnX += 84.0f;
					if (Wui::Button(ctx, SeqId("seq.tr.del", ti), { trBtnX, trHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "Del Track", theme))
					{
						m_Sequence.TransformTracks.erase(m_Sequence.TransformTracks.begin() + ti);
						m_Dirty = true;
						--ti;
						curY += rowH + 2.0f;
						continue;
					}

					curY += rowH + 2.0f;

					for (size_t ki = 0; ki < tr.Keys.size(); ++ki)
					{
						auto& k = tr.Keys[ki];
						const Wui::WuiRect keyBox { trkViewport.X + 24.0f, curY, itemW - 24.0f, 44.0f };
						Wui::PanelBackground(ctx, keyBox, theme.HoverBg, 2.0f);

						char kLbl[32] = {};
						std::snprintf(kLbl, sizeof(kLbl), "K#%zu T:", ki + 1);
						Wui::Label(ctx, { keyBox.X + 4.0f, keyBox.Y + 4.0f }, kLbl, theme.Accent, theme.FontSizeCaption);
						float tVal = k.Time;
						if (Wui::DragFloat(ctx, SeqId("seq.tr.kt", ti, ki),
							{ keyBox.X + 46.0f, keyBox.Y + 2.0f, 54.0f, 20.0f }, tVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
						{
							k.Time = std::clamp(tVal, 0.0f, m_Sequence.Duration);
							m_Dirty = true;
						}

						Wui::Label(ctx, { keyBox.X + 106.0f, keyBox.Y + 4.0f }, "Pos:", theme.TextMuted, theme.FontSizeCaption);
						glm::vec3 posVal = k.Location;
						if (Wui::Vec3Field(ctx, SeqId("seq.tr.kp", ti, ki),
							{ keyBox.X + 134.0f, keyBox.Y + 2.0f, 170.0f, 20.0f }, posVal, 0.05f, -1000.0f, 1000.0f, theme, 2))
						{
							k.Location = posVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						Wui::Label(ctx, { keyBox.X + 310.0f, keyBox.Y + 4.0f }, "Rot:", theme.TextMuted, theme.FontSizeCaption);
						glm::vec3 rotVal = k.RotationEulerDeg;
						if (Wui::Vec3Field(ctx, SeqId("seq.tr.kr", ti, ki),
							{ keyBox.X + 338.0f, keyBox.Y + 2.0f, 170.0f, 20.0f }, rotVal, 0.5f, -360.0f, 360.0f, theme, 1))
						{
							k.RotationEulerDeg = rotVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						Wui::Label(ctx, { keyBox.X + 514.0f, keyBox.Y + 4.0f }, "Scl:", theme.TextMuted, theme.FontSizeCaption);
						glm::vec3 sclVal = k.Scale;
						if (Wui::Vec3Field(ctx, SeqId("seq.tr.ks", ti, ki),
							{ keyBox.X + 540.0f, keyBox.Y + 2.0f, 150.0f, 20.0f }, sclVal, 0.02f, 0.001f, 100.0f, theme, 2))
						{
							k.Scale = sclVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						float delX = keyBox.X + keyBox.W - 120.0f;
						if (Wui::Button(ctx, SeqId("seq.tr.kcap", ti, ki),
							{ delX, keyBox.Y + 2.0f, 76.0f, 20.0f }, "Capture Sel", theme))
						{
							Entity sel = host.GetSelectedEntity();
							if (sel.IsValid() && sel.HasComponent<TransformComponent>())
							{
								k.Location = sel.GetComponent<TransformComponent>().Location;
								k.RotationEulerDeg = glm::degrees(glm::eulerAngles(sel.GetComponent<TransformComponent>().Rotation));
								k.Scale = sel.GetComponent<TransformComponent>().Scale;
								m_Dirty = true;
								EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
							}
						}

						delX += 80.0f;
						if (Wui::Button(ctx, SeqId("seq.tr.kdel", ti, ki),
							{ delX, keyBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
						{
							tr.Keys.erase(tr.Keys.begin() + ki);
							m_Dirty = true;
							--ki;
							curY += 46.0f;
							continue;
						}

						curY += 46.0f;
					}
				}
			}
		}

		// B. Morph Tracks
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.mr"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandMorphs ? "-" : "+", theme))
				m_ExpandMorphs = !m_ExpandMorphs;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Morph Tracks (%zu)", m_Sequence.MorphTracks.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Info, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandMorphs)
			{
				for (size_t mi = 0; mi < m_Sequence.MorphTracks.size(); ++mi)
				{
					auto& mr = m_Sequence.MorphTracks[mi];
					const Wui::WuiRect mrHead { trkViewport.X + 16.0f, curY, itemW - 16.0f, rowH };
					Wui::PanelBackground(ctx, mrHead, theme.ContentBg, 2.0f);

					Wui::Label(ctx, { mrHead.X + 6.0f, mrHead.Y + 4.0f }, "Target:", theme.TextMuted, theme.FontSizeSmall);
					if (Wui::TextField(ctx, SeqId("seq.mr.name", mi), { mrHead.X + 54.0f, mrHead.Y + 2.0f, 130.0f, rowH - 4.0f }, mr.TargetEntityName, theme))
						m_Dirty = true;

					Wui::Label(ctx, { mrHead.X + 192.0f, mrHead.Y + 4.0f }, "Slot:", theme.TextMuted, theme.FontSizeSmall);
					int64_t slotVal = mr.ChannelSlot;
					if (Wui::DragInt(ctx, SeqId("seq.mr.slot", mi), { mrHead.X + 226.0f, mrHead.Y + 2.0f, 44.0f, rowH - 4.0f }, slotVal, 0, 7, theme))
					{
						mr.ChannelSlot = static_cast<uint32_t>(std::clamp<int64_t>(slotVal, 0, 7));
						m_Dirty = true;
					}

					float mrBtnX = mrHead.X + mrHead.W - 170.0f;
					if (Wui::Button(ctx, SeqId("seq.mr.addk", mi), { mrBtnX, mrHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "+ Key @ T", theme))
					{
						mr.Keys.push_back({ m_CurrentTime, 1.0f });
						std::sort(mr.Keys.begin(), mr.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
						m_Dirty = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}

					mrBtnX += 84.0f;
					if (Wui::Button(ctx, SeqId("seq.mr.del", mi), { mrBtnX, mrHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "Del Track", theme))
					{
						m_Sequence.MorphTracks.erase(m_Sequence.MorphTracks.begin() + mi);
						m_Dirty = true;
						--mi;
						curY += rowH + 2.0f;
						continue;
					}

					curY += rowH + 2.0f;

					for (size_t ki = 0; ki < mr.Keys.size(); ++ki)
					{
						auto& k = mr.Keys[ki];
						const Wui::WuiRect keyBox { trkViewport.X + 24.0f, curY, itemW - 24.0f, 24.0f };
						Wui::PanelBackground(ctx, keyBox, theme.HoverBg, 2.0f);

						char kLbl[32] = {};
						std::snprintf(kLbl, sizeof(kLbl), "K#%zu T:", ki + 1);
						Wui::Label(ctx, { keyBox.X + 4.0f, keyBox.Y + 4.0f }, kLbl, theme.Accent, theme.FontSizeCaption);
						float tVal = k.Time;
						if (Wui::DragFloat(ctx, SeqId("seq.mr.kt", mi, ki),
							{ keyBox.X + 46.0f, keyBox.Y + 2.0f, 54.0f, 20.0f }, tVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
						{
							k.Time = std::clamp(tVal, 0.0f, m_Sequence.Duration);
							m_Dirty = true;
						}

						Wui::Label(ctx, { keyBox.X + 110.0f, keyBox.Y + 4.0f }, "Weight:", theme.TextMuted, theme.FontSizeCaption);
						float wVal = k.Weight;
						Wui::DragBarFloat(ctx, SeqId("seq.mr.kw", mi, ki),
							{ keyBox.X + 158.0f, keyBox.Y + 2.0f, 160.0f, 20.0f }, wVal, 0.0f, 1.0f, theme);
						if (std::abs(wVal - k.Weight) > 1e-3f)
						{
							k.Weight = wVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						float delX = keyBox.X + keyBox.W - 44.0f;
						if (Wui::Button(ctx, SeqId("seq.mr.kdel", mi, ki),
							{ delX, keyBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
						{
							mr.Keys.erase(mr.Keys.begin() + ki);
							m_Dirty = true;
							--ki;
							curY += 26.0f;
							continue;
						}

						curY += 26.0f;
					}
				}
			}
		}

		// C. Animation Clip Spans
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.cl"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandClips ? "-" : "+", theme))
				m_ExpandClips = !m_ExpandClips;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Animation Spans (%zu)", m_Sequence.AnimationSpans.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Accent, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandClips)
			{
				for (size_t ci = 0; ci < m_Sequence.AnimationSpans.size(); ++ci)
				{
					auto& cl = m_Sequence.AnimationSpans[ci];
					const Wui::WuiRect clBox { trkViewport.X + 16.0f, curY, itemW - 16.0f, 26.0f };
					Wui::PanelBackground(ctx, clBox, theme.ContentBg, 2.0f);

					Wui::Label(ctx, { clBox.X + 4.0f, clBox.Y + 4.0f }, "Target:", theme.TextMuted, theme.FontSizeCaption);
					if (Wui::TextField(ctx, SeqId("seq.cl.tgt", ci), { clBox.X + 48.0f, clBox.Y + 2.0f, 100.0f, 20.0f }, cl.TargetEntityName, theme))
						m_Dirty = true;

					Wui::Label(ctx, { clBox.X + 154.0f, clBox.Y + 4.0f }, "Clip:", theme.TextMuted, theme.FontSizeCaption);
					if (Wui::TextField(ctx, SeqId("seq.cl.path", ci), { clBox.X + 184.0f, clBox.Y + 2.0f, 220.0f, 20.0f }, cl.ClipPath, theme))
						m_Dirty = true;

					Wui::Label(ctx, { clBox.X + 412.0f, clBox.Y + 4.0f }, "Start:", theme.TextMuted, theme.FontSizeCaption);
					float sVal = cl.StartTime;
					if (Wui::DragFloat(ctx, SeqId("seq.cl.s", ci), { clBox.X + 446.0f, clBox.Y + 2.0f, 50.0f, 20.0f }, sVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
					{
						cl.StartTime = sVal;
						m_Dirty = true;
					}

					Wui::Label(ctx, { clBox.X + 502.0f, clBox.Y + 4.0f }, "End:", theme.TextMuted, theme.FontSizeCaption);
					float eVal = cl.EndTime;
					if (Wui::DragFloat(ctx, SeqId("seq.cl.e", ci), { clBox.X + 530.0f, clBox.Y + 2.0f, 50.0f, 20.0f }, eVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
					{
						cl.EndTime = eVal;
						m_Dirty = true;
					}

					Wui::Label(ctx, { clBox.X + 586.0f, clBox.Y + 4.0f }, "Speed:", theme.TextMuted, theme.FontSizeCaption);
					float spd = cl.PlaybackSpeed;
					if (Wui::DragFloat(ctx, SeqId("seq.cl.spd", ci), { clBox.X + 626.0f, clBox.Y + 2.0f, 44.0f, 20.0f }, spd, 0.05f, 0.1f, 10.0f, theme))
					{
						cl.PlaybackSpeed = spd;
						m_Dirty = true;
					}

					float delX = clBox.X + clBox.W - 44.0f;
					if (Wui::Button(ctx, SeqId("seq.cl.del", ci), { delX, clBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
					{
						m_Sequence.AnimationSpans.erase(m_Sequence.AnimationSpans.begin() + ci);
						m_Dirty = true;
						--ci;
						curY += 28.0f;
						continue;
					}

					curY += 28.0f;
				}
			}
		}

		// D. Camera Tracks
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.cm"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandCameras ? "-" : "+", theme))
				m_ExpandCameras = !m_ExpandCameras;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Camera Tracks (%zu)", m_Sequence.CameraTracks.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Warning, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandCameras)
			{
				for (size_t ci = 0; ci < m_Sequence.CameraTracks.size(); ++ci)
				{
					auto& cm = m_Sequence.CameraTracks[ci];
					const Wui::WuiRect cmHead { trkViewport.X + 16.0f, curY, itemW - 16.0f, rowH };
					Wui::PanelBackground(ctx, cmHead, theme.ContentBg, 2.0f);

					Wui::Label(ctx, { cmHead.X + 6.0f, cmHead.Y + 4.0f }, "Target:", theme.TextMuted, theme.FontSizeSmall);
					if (Wui::TextField(ctx, SeqId("seq.cm.name", ci), { cmHead.X + 54.0f, cmHead.Y + 2.0f, 150.0f, rowH - 4.0f }, cm.TargetEntityName, theme))
						m_Dirty = true;

					float cmBtnX = cmHead.X + cmHead.W - 170.0f;
					if (Wui::Button(ctx, SeqId("seq.cm.addk", ci), { cmBtnX, cmHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "+ Key @ T", theme))
					{
						cm.Keys.push_back({ m_CurrentTime, 45.0f });
						std::sort(cm.Keys.begin(), cm.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
						m_Dirty = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}

					cmBtnX += 84.0f;
					if (Wui::Button(ctx, SeqId("seq.cm.del", ci), { cmBtnX, cmHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "Del Track", theme))
					{
						m_Sequence.CameraTracks.erase(m_Sequence.CameraTracks.begin() + ci);
						m_Dirty = true;
						--ci;
						curY += rowH + 2.0f;
						continue;
					}

					curY += rowH + 2.0f;

					for (size_t ki = 0; ki < cm.Keys.size(); ++ki)
					{
						auto& k = cm.Keys[ki];
						const Wui::WuiRect keyBox { trkViewport.X + 24.0f, curY, itemW - 24.0f, 24.0f };
						Wui::PanelBackground(ctx, keyBox, theme.HoverBg, 2.0f);

						char kLbl[32] = {};
						std::snprintf(kLbl, sizeof(kLbl), "K#%zu T:", ki + 1);
						Wui::Label(ctx, { keyBox.X + 4.0f, keyBox.Y + 4.0f }, kLbl, theme.Accent, theme.FontSizeCaption);
						float tVal = k.Time;
						if (Wui::DragFloat(ctx, SeqId("seq.cm.kt", ci, ki),
							{ keyBox.X + 46.0f, keyBox.Y + 2.0f, 54.0f, 20.0f }, tVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
						{
							k.Time = std::clamp(tVal, 0.0f, m_Sequence.Duration);
							m_Dirty = true;
						}

						Wui::Label(ctx, { keyBox.X + 110.0f, keyBox.Y + 4.0f }, "FOV (deg):", theme.TextMuted, theme.FontSizeCaption);
						float fovVal = k.FovDeg;
						if (Wui::DragFloat(ctx, SeqId("seq.cm.kfov", ci, ki),
							{ keyBox.X + 180.0f, keyBox.Y + 2.0f, 60.0f, 20.0f }, fovVal, 0.5f, 10.0f, 140.0f, theme))
						{
							k.FovDeg = fovVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						float delX = keyBox.X + keyBox.W - 44.0f;
						if (Wui::Button(ctx, SeqId("seq.cm.kdel", ci, ki),
							{ delX, keyBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
						{
							cm.Keys.erase(cm.Keys.begin() + ki);
							m_Dirty = true;
							--ki;
							curY += 26.0f;
							continue;
						}

						curY += 26.0f;
					}
				}
			}
		}

		// E. Light Tracks
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.lt"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandLights ? "-" : "+", theme))
				m_ExpandLights = !m_ExpandLights;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Light Tracks (%zu)", m_Sequence.LightTracks.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Warning, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandLights)
			{
				for (size_t li = 0; li < m_Sequence.LightTracks.size(); ++li)
				{
					auto& lt = m_Sequence.LightTracks[li];
					const Wui::WuiRect ltHead { trkViewport.X + 16.0f, curY, itemW - 16.0f, rowH };
					Wui::PanelBackground(ctx, ltHead, theme.ContentBg, 2.0f);

					Wui::Label(ctx, { ltHead.X + 6.0f, ltHead.Y + 4.0f }, "Target:", theme.TextMuted, theme.FontSizeSmall);
					if (Wui::TextField(ctx, SeqId("seq.lt.name", li), { ltHead.X + 54.0f, ltHead.Y + 2.0f, 150.0f, rowH - 4.0f }, lt.TargetEntityName, theme))
						m_Dirty = true;

					float ltBtnX = ltHead.X + ltHead.W - 170.0f;
					if (Wui::Button(ctx, SeqId("seq.lt.addk", li), { ltBtnX, ltHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "+ Key @ T", theme))
					{
						lt.Keys.push_back({ m_CurrentTime, 10.0f, glm::vec3(1.0f) });
						std::sort(lt.Keys.begin(), lt.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
						m_Dirty = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}

					ltBtnX += 84.0f;
					if (Wui::Button(ctx, SeqId("seq.lt.del", li), { ltBtnX, ltHead.Y + 2.0f, 80.0f, rowH - 4.0f }, "Del Track", theme))
					{
						m_Sequence.LightTracks.erase(m_Sequence.LightTracks.begin() + li);
						m_Dirty = true;
						--li;
						curY += rowH + 2.0f;
						continue;
					}

					curY += rowH + 2.0f;

					for (size_t ki = 0; ki < lt.Keys.size(); ++ki)
					{
						auto& k = lt.Keys[ki];
						const Wui::WuiRect keyBox { trkViewport.X + 24.0f, curY, itemW - 24.0f, 26.0f };
						Wui::PanelBackground(ctx, keyBox, theme.HoverBg, 2.0f);

						char kLbl[32] = {};
						std::snprintf(kLbl, sizeof(kLbl), "K#%zu T:", ki + 1);
						Wui::Label(ctx, { keyBox.X + 4.0f, keyBox.Y + 4.0f }, kLbl, theme.Accent, theme.FontSizeCaption);
						float tVal = k.Time;
						if (Wui::DragFloat(ctx, SeqId("seq.lt.kt", li, ki),
							{ keyBox.X + 46.0f, keyBox.Y + 2.0f, 54.0f, 20.0f }, tVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
						{
							k.Time = std::clamp(tVal, 0.0f, m_Sequence.Duration);
							m_Dirty = true;
						}

						Wui::Label(ctx, { keyBox.X + 108.0f, keyBox.Y + 4.0f }, "Intensity:", theme.TextMuted, theme.FontSizeCaption);
						float intVal = k.Intensity;
						if (Wui::DragFloat(ctx, SeqId("seq.lt.kint", li, ki),
							{ keyBox.X + 168.0f, keyBox.Y + 2.0f, 54.0f, 20.0f }, intVal, 0.2f, 0.0f, 1000.0f, theme))
						{
							k.Intensity = intVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						Wui::Label(ctx, { keyBox.X + 230.0f, keyBox.Y + 4.0f }, "Color:", theme.TextMuted, theme.FontSizeCaption);
						glm::vec3 colVal = k.Color;
						if (Wui::Vec3Field(ctx, SeqId("seq.lt.kcol", li, ki),
							{ keyBox.X + 270.0f, keyBox.Y + 2.0f, 160.0f, 20.0f }, colVal, 0.02f, 0.0f, 1.0f, theme, 2))
						{
							k.Color = colVal;
							m_Dirty = true;
							EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
						}

						float delX = keyBox.X + keyBox.W - 44.0f;
						if (Wui::Button(ctx, SeqId("seq.lt.kdel", li, ki),
							{ delX, keyBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
						{
							lt.Keys.erase(lt.Keys.begin() + ki);
							m_Dirty = true;
							--ki;
							curY += 28.0f;
							continue;
						}

						curY += 28.0f;
					}
				}
			}
		}

		// F. Animation Events & Cue Points
		{
			const Wui::WuiRect rowBox { trkViewport.X + 8.0f, curY, itemW, rowH };
			Wui::PanelBackground(ctx, rowBox, theme.PanelHeader, 2.0f);
			if (Wui::Button(ctx, Wui::HashId("seq.exp.ev"), { rowBox.X + 4.0f, rowBox.Y + 2.0f, 20.0f, rowH - 4.0f }, m_ExpandEvents ? "-" : "+", theme))
				m_ExpandEvents = !m_ExpandEvents;
			char hbuf[128] = {};
			std::snprintf(hbuf, sizeof(hbuf), "Animation Events (%zu)", m_Sequence.Events.size());
			Wui::Label(ctx, { rowBox.X + 30.0f, rowBox.Y + 4.0f }, hbuf, theme.Danger, theme.FontSizeSmall);
			curY += rowH + 2.0f;

			if (m_ExpandEvents)
			{
				for (size_t ei = 0; ei < m_Sequence.Events.size(); ++ei)
				{
					auto& ev = m_Sequence.Events[ei];
					const Wui::WuiRect evBox { trkViewport.X + 16.0f, curY, itemW - 16.0f, 24.0f };
					Wui::PanelBackground(ctx, evBox, theme.HoverBg, 2.0f);

					Wui::Label(ctx, { evBox.X + 4.0f, evBox.Y + 4.0f }, "Time:", theme.TextMuted, theme.FontSizeCaption);
					float tVal = ev.Time;
					if (Wui::DragFloat(ctx, SeqId("seq.ev.t", ei), { evBox.X + 40.0f, evBox.Y + 2.0f, 54.0f, 20.0f }, tVal, 0.05f, 0.0f, m_Sequence.Duration, theme))
					{
						ev.Time = std::clamp(tVal, 0.0f, m_Sequence.Duration);
						m_Dirty = true;
					}

					Wui::Label(ctx, { evBox.X + 104.0f, evBox.Y + 4.0f }, "Event:", theme.TextMuted, theme.FontSizeCaption);
					if (Wui::TextField(ctx, SeqId("seq.ev.name", ei), { evBox.X + 148.0f, evBox.Y + 2.0f, 160.0f, 20.0f }, ev.EventName, theme))
						m_Dirty = true;

					Wui::Label(ctx, { evBox.X + 316.0f, evBox.Y + 4.0f }, "Payload:", theme.TextMuted, theme.FontSizeCaption);
					if (Wui::TextField(ctx, SeqId("seq.ev.load", ei), { evBox.X + 372.0f, evBox.Y + 2.0f, 220.0f, 20.0f }, ev.Payload, theme))
						m_Dirty = true;

					float delX = evBox.X + evBox.W - 44.0f;
					if (Wui::Button(ctx, SeqId("seq.ev.del", ei), { delX, evBox.Y + 2.0f, 36.0f, 20.0f }, "Del", theme))
					{
						m_Sequence.Events.erase(m_Sequence.Events.begin() + ei);
						m_Dirty = true;
						--ei;
						curY += 26.0f;
						continue;
					}

					curY += 26.0f;
				}
			}
		}

		Wui::EndScrollArea(ctx);

		y += tracksH + 4.0f;

		// -------------------------------------------------------------------------
		// 4. Status Bar
		// -------------------------------------------------------------------------
		if (!m_StatusFeedback.empty())
		{
			Wui::Label(ctx, { rect.X + pad, y }, m_StatusFeedback, theme.Accent, theme.FontSizeCaption);
		}
	}
}
