#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Panels/SequencerPanel.h"

#include "World/Core/KeyCodes.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Command/CommandHistory.h"
#include <glm/gtc/matrix_inverse.hpp>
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
#include <numeric>

namespace World
{
	namespace
	{
		Wui::WuiId MakeSeqId(const char* prefix, size_t indexA = 0, size_t indexB = 0, size_t indexC = 0)
		{
			char buffer[128] = {};
			std::snprintf(buffer, sizeof(buffer), "%s.%zu.%zu.%zu", prefix, indexA, indexB, indexC);
			return Wui::HashId(buffer);
		}

		Wui::WuiColor WithAlpha(const Wui::WuiColor& color, float alpha)
		{
			return { color.R, color.G, color.B, alpha };
		}

		float Snap4(float value)
		{
			return std::ceil(value / 4.0f) * 4.0f;
		}

		float MeasureButtonWidth(Wui::WuiContext& ctx, const std::string& label, const Wui::WuiTheme& theme, float minWidth = 44.0f, float padding = 18.0f)
		{
			(void)theme;
			const float effectivePadding = std::max(16.0f, padding);
			return std::max(minWidth, Snap4(ctx.MeasureTextWidth(label, 15.0f) + effectivePadding));
		}

		std::string FormatFloat(float value, int decimals = 2)
		{
			char buffer[32] = {};
			if (decimals == 1) std::snprintf(buffer, sizeof(buffer), "%.1f", value);
			else if (decimals == 0) std::snprintf(buffer, sizeof(buffer), "%.0f", value);
			else std::snprintf(buffer, sizeof(buffer), "%.2f", value);
			return buffer;
		}

		float ChooseTickStep(float visibleDuration, float laneWidth)
		{
			const float maxTicks = std::max(2.0f, laneWidth / 60.0f);
			const float rawStep = std::max(0.05f, visibleDuration / maxTicks);
			static constexpr float kSteps[] = { 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f };
			for (float step : kSteps)
				if (step >= rawStep) return step;
			return 60.0f;
		}

		glm::quat SafeNormalizeBoneQuat(const glm::quat& q)
		{
			const float len = glm::length(q);
			if (!std::isfinite(len) || len <= 1e-6f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q / len;
		}

		void DecomposeBoneLocalTRS(const glm::mat4& localMat, glm::vec3& outT, glm::quat& outR, glm::vec3& outS)
		{
			outT = glm::vec3(localMat[3]);
			glm::vec3 c0(localMat[0]), c1(localMat[1]), c2(localMat[2]);
			outS = glm::vec3(glm::length(c0), glm::length(c1), glm::length(c2));
			if (outS.x < 1e-5f) outS.x = 1.0f;
			if (outS.y < 1e-5f) outS.y = 1.0f;
			if (outS.z < 1e-5f) outS.z = 1.0f;
			glm::mat3 rotMat(c0 / outS.x, c1 / outS.y, c2 / outS.z);
			if (glm::determinant(rotMat) < 0.0f)
			{
				outS.x = -outS.x;
				rotMat[0] = -rotMat[0];
			}
			outR = SafeNormalizeBoneQuat(glm::quat_cast(rotMat));
		}

		std::vector<SequencerPanel::PosedBoneCapture> CollectChangedBoneCapturesFromLiveMatrices(
			const entt::registry& registry,
			entt::entity handle,
			const std::vector<SeqBonePoseTrack>& existingTracks,
			const std::string& entName)
		{
			std::vector<SequencerPanel::PosedBoneCapture> captures;
			if (!AnimationSystem::HasEditorPoseOverride(handle))
				return captures;
			const std::vector<glm::mat4>* liveMats = AnimationSystem::GetBoneModelMatrices(handle);
			if (!liveMats || liveMats->empty())
				return captures;
			const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(handle);
			if (!smr || !smr->Mesh.HasPath())
				return captures;
			Ref<Mesh> mesh = Mesh::LoadWModel(smr->Mesh.Path);
			const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
			if (!modelPtr || modelPtr->Nodes.size() != liveMats->size())
				return captures;

			const size_t nodeCount = modelPtr->Nodes.size();
			for (size_t i = 0; i < nodeCount; ++i)
			{
				const auto& node = modelPtr->Nodes[i];
				if (node.Name.empty())
					continue;
				const int32_t parent = node.Parent;
				const glm::mat4 parentWorld = (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != i)
					? (*liveMats)[static_cast<size_t>(parent)] : glm::mat4(1.0f);
				glm::vec3 localT(0.0f);
				glm::quat localR(1.0f, 0.0f, 0.0f, 0.0f);
				glm::vec3 localS(1.0f);
				DecomposeBoneLocalTRS(glm::inverse(parentWorld) * (*liveMats)[i], localT, localR, localS);

				const glm::quat bindR = SafeNormalizeBoneQuat(node.Rotation);
				const bool changed = (glm::length(localT - node.Translation) > 1e-4f)
					|| (glm::length(localS - node.Scale) > 1e-4f)
					|| ((1.0f - std::abs(glm::dot(localR, bindR))) > 1e-5f);
				bool hasExistingTrack = false;
				if (!changed)
				{
					for (const auto& bt : existingTracks)
					{
						if (bt.TargetEntityName == entName && bt.BoneName == node.Name)
						{
							hasExistingTrack = true;
							break;
						}
					}
				}
				if (changed || hasExistingTrack)
					captures.push_back({ node.Name, localT, localR, localS });
			}
			return captures;
		}
	}

	SequencerPanel* SequencerPanel::s_ActiveInstance = nullptr;
	std::string SequencerPanel::s_PendingOpenPath;

	SequencerPanel::SequencerPanel()
	{
		s_ActiveInstance = this;
		m_Sequence.Identity = GenerateAssetId();
		auto& scratch = m_Documents[m_Key];
		scratch.Saved = scratch.Current = SequenceIO::Serialize(m_Sequence);
	}

	SequencerPanel::~SequencerPanel()
	{
		if (s_ActiveInstance == this)
			s_ActiveInstance = nullptr;
	}

	const char* SequencerPanel::Title() const
	{
		m_CachedTitle = Wui::Tr("panel.sequencer", "Sequencer");
		if (!m_Sequence.Name.empty())
			m_CachedTitle += " - " + m_Sequence.Name;
		if (m_Dirty)
			m_CachedTitle += " •";
		return m_CachedTitle.c_str();
	}

	void SequencerPanel::SetStatus(const std::string& message, bool isError, bool isSuccess)
	{
		m_StatusFeedback = message;
		m_StatusIsError = isError;
		m_StatusIsSuccess = isSuccess;
		m_StatusTimestamp = std::chrono::steady_clock::now();
	}

	void SequencerPanel::ResetViewRange()
	{
		m_ViewStart = 0.0f;
		m_ViewEnd = std::max(0.1f, m_Sequence.Duration);
	}

	void SequencerPanel::RequestOpenAsset(const std::string& path)
	{
		s_PendingOpenPath = path;
	}

	void SequencerPanel::Capture(bool dragging)
	{
		auto& doc = m_Documents.at(m_Key);
		doc.Time = m_CurrentTime;
		doc.Start = m_ViewStart;
		doc.End = m_ViewEnd;
		doc.Scroll = m_ScrollY;
		doc.Kind = m_SelectedKind;
		doc.Track = m_SelectedTrackIdx;
		doc.Keyframe = m_SelectedKeyIdx;
		if (m_Changed)
		{
			doc.Record(SequenceIO::Serialize(m_Sequence), dragging);
			m_Dirty = doc.Dirty();
			m_Changed = false;
		}
		if (!dragging) doc.Dragging = false;
	}

	void SequencerPanel::Activate(const std::string& key, SequenceAssetData next)
	{
		const auto& doc = m_Documents.at(key);
		m_Sequence = std::move(next);
		m_Key = key;
		m_LoadedPath = doc.Exists ? key : std::string{};
		m_CurrentTime = std::clamp(doc.Time, 0.0f, std::max(0.1f, m_Sequence.Duration));
		m_Playing = m_HasPlayTick = m_Changed = false;
		m_ScrubbingRuler = m_PanningTimeline = m_DraggingKey = false;
		m_ClipDragMode = ClipDragMode::None;
		m_Dirty = doc.Dirty();
		m_YieldedToComponents = false;
		m_PendingEvaluateOnLoad = true;
		m_SelectedKind = doc.Kind;
		m_SelectedTrackIdx = doc.Track;
		m_SelectedKeyIdx = doc.Keyframe;
		m_ScrollY = doc.Scroll;
		m_ViewStart = doc.Start;
		m_ViewEnd = doc.End;
		if (m_ViewEnd <= m_ViewStart) ResetViewRange();
		EnsureValidSelection();
	}

	void SequencerPanel::LoadAsset(const std::string& path)
	{
		const auto key = path == "@untitled.wseq" ? path : WorkbenchDraft::Normalize(path, ".wseq");
		if (key == m_Key) return;
		auto it = m_Documents.find(key);
		std::string source, err;
		SequenceAssetData next;
		if (key.empty() || (it == m_Documents.end() && !AssetDraftIO::Read(WorkbenchDraft::Physical(key), source))
			|| !SequenceIO::Parse(it == m_Documents.end() ? source : it->second.Current, next, &err))
		{
			SetStatus(Wui::TrFormat("panel.sequencer.status.load_failed", "Failed to load sequence: {error}",
				{ { "error", err.empty() ? path : err } }), true, false);
			return;
		}
		Capture();
		if (it == m_Documents.end())
		{
			if (!next.Identity.IsValid()) next.Identity = GenerateAssetId();
			m_Documents[key].Open(std::move(source), SequenceIO::Serialize(next));
		}
		Activate(key, std::move(next));
		const std::string trackCount = std::to_string(m_Sequence.TotalTrackCount());
		SetStatus(Wui::TrFormat("panel.sequencer.status.loaded", "Loaded {path} ({count} tracks)",
			{ { "path", m_LoadedPath }, { "count", trackCount } }), false, false);
	}

	void SequencerPanel::NewSequence(PanelHost& host)
	{
		const std::filesystem::path root = Paths::AssetRoot();
		if (root.empty())
		{
			SetStatus(Wui::Tr("panel.sequencer.status.no_project", "No active project asset root to create sequence."), true, false);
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
		if (!AssetDraftIO::Write(target, SequenceIO::Serialize(fresh), err, nullptr, true))
		{
			const std::string detail = err.empty() ? Wui::Tr("panel.sequencer.err.file", "file error") : err;
			SetStatus(Wui::TrFormat("panel.sequencer.status.create_failed", "Failed to create sequence: {error}", { { "error", detail } }), true, false);
			return;
		}
		const std::string logical = std::filesystem::relative(target, root, ec).generic_string();
		LoadAsset(logical.empty() ? target.generic_string() : logical);
		host.RefreshAssetCatalog(m_LoadedPath);
		host.Notify(Wui::TrFormat("panel.sequencer.notify.created", "Created level sequence: {path}", { { "path", m_LoadedPath } }));
	}

	void SequencerPanel::OpenSequencePicker(PanelHost& host)
	{
		host.OpenAssetPicker(Wui::Tr("panel.sequencer.picker.open_title", "Open Level Sequence (.wseq)"), AssetCategory::Sequence,
			[this](const std::string& picked)
			{
				if (!picked.empty())
					LoadAsset(picked);
			});
	}

	bool SequencerPanel::SaveDocument(std::string key, std::string& error, bool saveAs)
	{
		auto it = m_Documents.find(key);
		SequenceAssetData parsed;
		if (it == m_Documents.end() || !SequenceIO::Parse(it->second.Current, parsed, &error)) return false;
		auto target = key;
		if (saveAs || !it->second.Exists)
		{
			std::string base = parsed.Name.empty() ? "new_sequence" : parsed.Name;
			for (char& ch : base)
				if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) ch = '_';
			target = "sequences/" + base + ".wseq";
			std::error_code ec;
			for (int i = 1; std::filesystem::exists(WorkbenchDraft::Physical(target), ec) || m_Documents.count(target); ++i)
				target = "sequences/" + base + "_" + std::to_string(i) + ".wseq";
		}
		if (saveAs)
		{
			parsed.Identity = GenerateAssetId();
			SequenceDocument copy;
			copy.Current = SequenceIO::Serialize(parsed);
			if (!copy.Commit(target, error)) return false;
			m_Documents.emplace(target, std::move(copy));
			Activate(target, std::move(parsed));
		}
		else
		{
			if (!it->second.Commit(target, error)) return false;
			if (target != key)
			{
				auto node = m_Documents.extract(it);
				node.key() = target;
				m_Documents.insert(std::move(node));
			}
			if (key == m_Key)
			{
				m_LoadedPath = m_Key = target;
				m_Dirty = false;
			}
		}
		SequencerSystem::ClearCache();
		return true;
	}

	void SequencerPanel::SaveAsset()
	{
		if (m_HostReadOnly) return;
		Capture();
		std::string err;
		if (!SaveDocument(m_Key, err))
		{
			SetStatus(Wui::TrFormat("panel.sequencer.status.save_failed", "Failed to save sequence: {error}", { { "error", err } }), true, false);
			return;
		}
		SetStatus(Wui::TrFormat("panel.sequencer.status.saved", "Saved sequence: {path}", { { "path", m_LoadedPath } }), false, true);
	}

	void SequencerPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (m_Changed) Capture();
		WorkbenchDraft::Collect(m_Documents, out,
			[this](const auto& key, std::string& error) { return SaveDocument(key, error); },
			[this](const auto& key) {
				if (key != m_Key) { m_Documents.erase(key); return; }
				auto& doc = m_Documents.at(key);
				SequenceAssetData next;
				if (!SequenceIO::Parse(doc.Saved, next)) return;
				doc.Current = doc.Saved;
				doc.Undo.clear();
				doc.Redo.clear();
				Activate(key, std::move(next));
			});
	}

	bool SequencerPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		SequenceDocument doc;
		SequenceAssetData next;
		if (key.empty() || !doc.Restore(bytes, error) || !SequenceIO::Parse(doc.Current, next, &error)
			|| (doc.Exists ? WorkbenchDraft::Normalize(key, ".wseq") != key : key != "@untitled.wseq")) return false;
		Capture();
		auto it = m_Documents.find(key);
		if (it != m_Documents.end() && it->second.Dirty()) return false;
		m_Documents[key] = std::move(doc);
		Activate(key, std::move(next));
		return true;
	}

	std::vector<SequencerPanel::LevelSequenceEntry> SequencerPanel::CollectLevelSequences(const Ref<Scene>& scene) const
	{
		std::vector<LevelSequenceEntry> entries;
		if (!scene)
			return entries;

		const entt::registry& registry = static_cast<const Scene&>(*scene).GetRegistry();
		for (const entt::entity entityHandle : registry.view<SequencerComponent>())
		{
			const auto& comp = registry.get<SequencerComponent>(entityHandle);
			if (!comp.SequenceAsset.HasPath())
				continue;
			std::string logicalPath = StringPool::Get().PathOf(comp.SequenceAsset.Path);
			if (logicalPath.empty())
				continue;
			std::replace(logicalPath.begin(), logicalPath.end(), '\\', '/');

			std::string entityName = "Sequencer";
			if (const auto* tagComp = registry.try_get<TagComponent>(entityHandle))
			{
				const std::string resolvedTag = StringPool::Get().NameOf(tagComp->Tag);
				if (!resolvedTag.empty())
					entityName = resolvedTag;
			}

			std::string displayName = std::filesystem::path(logicalPath).stem().string();
			if (logicalPath == m_LoadedPath && !m_Sequence.Name.empty())
				displayName = m_Sequence.Name;
			if (displayName.empty())
				displayName = logicalPath;

			LevelSequenceEntry entry;
			entry.SourceEntity = Entity(scene.get(), entityHandle);
			entry.EntityName = std::move(entityName);
			entry.LogicalPath = std::move(logicalPath);
			entry.DisplayName = std::move(displayName);
			entry.Playing = (comp.Playing != 0);
			entries.push_back(std::move(entry));
		}

		std::sort(entries.begin(), entries.end(), [](const LevelSequenceEntry& lhs, const LevelSequenceEntry& rhs)
		{
			if (lhs.DisplayName != rhs.DisplayName)
				return lhs.DisplayName < rhs.DisplayName;
			if (lhs.EntityName != rhs.EntityName)
				return lhs.EntityName < rhs.EntityName;
			return lhs.LogicalPath < rhs.LogicalPath;
		});
		return entries;
	}

	void SequencerPanel::ReclaimEditControl(PanelHost* host)
	{
		m_YieldedToComponents = false;
		if (host && !host->IsReadOnlyMode())
		{
			if (const Ref<Scene> scene = host->GetActiveScene())
				SequencerSystem::SetEditorControlScene(scene.get(), ShouldControlEditScene());
		}
	}

	void SequencerPanel::EvaluateScene(PanelHost& host, float prevTime, float currTime, bool isPlaying)
	{
		if (host.IsReadOnlyMode())
			return;
		ReclaimEditControl(&host);
		if (const Ref<Scene> scene = host.GetActiveScene())
			SequencerSystem::EvaluateAtTime(*scene, m_Sequence, prevTime, currTime, isPlaying);
	}

	bool SequencerPanel::PrepareApplication(bool useSaved, SequenceAssetData& saved)
	{
		Capture();
		if (!useSaved && (m_LoadedPath.empty() || m_Dirty))
		{
			SaveAsset();
			if (m_LoadedPath.empty() || m_Dirty) return false;
		}
		std::string bytes, error;
		if (m_LoadedPath.empty() || !AssetDraftIO::Read(WorkbenchDraft::Physical(m_LoadedPath), bytes)
			|| !SequenceIO::Parse(bytes, saved, &error))
		{
			SetStatus(WorkbenchDraft::Text("Cannot apply the saved sequence. ", "无法应用已保存序列。") + error, true, false);
			return false;
		}
		return true;
	}

	void SequencerPanel::BindToSceneEntity(PanelHost& host, bool useSaved)
	{
		Entity sel = host.GetSelectedEntity();
		const Ref<Scene> scene = host.GetActiveScene();
		if (!sel.IsValid() || !scene)
		{
			SetStatus(Wui::Tr("panel.sequencer.status.select_entity_bind", "Select an entity in the Hierarchy to bind this sequence."), true, false);
			return;
		}

		SequenceAssetData saved;
		if (!PrepareApplication(useSaved, saved)) return;
		const std::string entName = sel.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(sel.GetComponent<TagComponent>().Tag)
			: std::string("Entity");

		scene->DeferStructuralChange([sel, path = m_LoadedPath, duration = saved.Duration, count = saved.TotalTrackCount(),
			playing = m_Playing, loop = saved.Loop, speed = m_PlaybackSpeed, time = std::min(m_CurrentTime, saved.Duration)](Scene&)
		{
			Entity ent = sel;
			if (!ent.IsValid()) return;
			if (!ent.HasComponent<SequencerComponent>())
				ent.AddComponent<SequencerComponent>();

			auto& comp = ent.GetComponent<SequencerComponent>();
			comp.SequenceAsset = AssetRef::FromPath(path);
			comp.Duration = duration;
			comp.ActiveTrackCount = count;
			comp.Playing = playing ? 1 : 0;
			comp.Loop = loop ? 1 : 0;
			comp.PlaybackSpeed = speed;
			comp.CurrentTime = time;
			comp.Loaded = 1;
		});

		host.MarkDocumentDirty();
		SetStatus(Wui::TrFormat("panel.sequencer.status.bound", "Bound sequence to {entity}", { { "entity", entName } }), false, true);
	}

	void SequencerPanel::SpawnPlayerInScene(PanelHost& host, bool useSaved)
	{
		const Ref<Scene> scene = host.GetActiveScene();
		if (!scene)
		{
			SetStatus(Wui::Tr("panel.sequencer.status.no_scene", "No active scene to spawn a sequence player."), true, false);
			return;
		}

		SequenceAssetData saved;
		if (!PrepareApplication(useSaved, saved)) return;
		auto result = std::make_shared<Entity>();
		const std::string name = saved.Name.empty() ? "Level Sequencer" : (saved.Name + " Player");
		if (scene->DeferStructuralChange([result, name, path = m_LoadedPath, duration = saved.Duration,
			count = saved.TotalTrackCount(), loop = saved.Loop, speed = m_PlaybackSpeed](Scene& targetScene)
		{
			Entity& spawned = *result;
			spawned = Entity::CreateEntity(&targetScene, name);
			spawned.AddComponent<TransformComponent>();
			auto& comp = spawned.AddComponent<SequencerComponent>();
			comp.SequenceAsset = AssetRef::FromPath(path);
			comp.Duration = duration;
			comp.ActiveTrackCount = count;
			comp.Playing = 1;
			comp.Loop = loop ? 1 : 0;
			comp.PlaybackSpeed = speed;
			comp.CurrentTime = 0.0f;
			comp.Loaded = 1;
		}) && result->IsValid())
		{
			Entity spawned = *result;
			host.SetSelectedEntity(spawned);
			host.PushCommand(std::make_unique<EntityCreateCommand>(spawned, "Spawn Sequencer Player"));
			host.MarkDocumentDirty();
			SetStatus(Wui::TrFormat("panel.sequencer.status.spawned", "Spawned sequence player: {entity}", { { "entity", name } }), false, true);
		}
	}

	void SequencerPanel::AddTransformTrack(const std::string& entityName, PanelHost& host)
	{
		SeqTransformTrack tr;
		tr.TargetEntityName = entityName.empty() ? "Entity" : entityName;
		glm::vec3 loc(0.0f), rot(0.0f), scl(1.0f);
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
		const std::string addedName = tr.TargetEntityName;
		m_Sequence.TransformTracks.push_back(std::move(tr));
		m_SelectedKind = TrackKind::Transform;
		m_SelectedTrackIdx = m_Sequence.TransformTracks.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_transform", "Added Transform track for {target}", { { "target", addedName } }), false, false);
	}

	void SequencerPanel::AddMorphTrack(const std::string& entityName, uint32_t slot)
	{
		SeqMorphTrack mr;
		mr.TargetEntityName = entityName.empty() ? "Mannequin" : entityName;
		mr.ChannelSlot = slot;
		mr.Keys.push_back({ m_CurrentTime, 1.0f });
		m_Sequence.MorphTracks.push_back(std::move(mr));
		m_SelectedKind = TrackKind::Morph;
		m_SelectedTrackIdx = m_Sequence.MorphTracks.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		const std::string slotStr = std::to_string(slot);
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_morph", "Added Morph track (slot {slot})", { { "slot", slotStr } }), false, false);
	}

	void SequencerPanel::AddClipSpan(const std::string& entityName, const std::string& clipPath, float start, float end)
	{
		SeqAnimClipSpan cl;
		cl.TargetEntityName = entityName.empty() ? "Mannequin" : entityName;
		cl.ClipPath = clipPath.empty() ? "engine/animation/mannequin_idle.wclip" : clipPath;
		cl.StartTime = start;
		cl.EndTime = end > start ? end : (start + 1.5f);
		cl.PlaybackSpeed = 1.0f;
		const std::string addedPath = cl.ClipPath;
		m_Sequence.AnimationSpans.push_back(std::move(cl));
		m_SelectedKind = TrackKind::ClipSpan;
		m_SelectedTrackIdx = m_Sequence.AnimationSpans.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_clip", "Added Animation Clip span: {path}", { { "path", addedPath } }), false, false);
	}

	void SequencerPanel::AddCameraTrack(const std::string& entityName, float fov)
	{
		SeqCameraTrack cm;
		cm.TargetEntityName = entityName.empty() ? "Showcase Camera" : entityName;
		cm.Keys.push_back({ m_CurrentTime, fov });
		const std::string addedName = cm.TargetEntityName;
		m_Sequence.CameraTracks.push_back(std::move(cm));
		m_SelectedKind = TrackKind::Camera;
		m_SelectedTrackIdx = m_Sequence.CameraTracks.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_camera", "Added Camera FOV track for {target}", { { "target", addedName } }), false, false);
	}

	void SequencerPanel::AddLightTrack(const std::string& entityName, float intensity, const glm::vec3& color)
	{
		SeqLightTrack lt;
		lt.TargetEntityName = entityName.empty() ? "Key Light" : entityName;
		lt.Keys.push_back({ m_CurrentTime, intensity, color });
		const std::string addedName = lt.TargetEntityName;
		m_Sequence.LightTracks.push_back(std::move(lt));
		m_SelectedKind = TrackKind::Light;
		m_SelectedTrackIdx = m_Sequence.LightTracks.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_light", "Added Light track for {target}", { { "target", addedName } }), false, false);
	}

	void SequencerPanel::AddEventCue(float time, const std::string& name, const std::string& payload)
	{
		SeqEventKey ev;
		ev.Time = time;
		ev.EventName = name.empty() ? "PlaySound" : name;
		ev.Payload = payload;
		const std::string addedEvent = ev.EventName;
		m_Sequence.Events.push_back(std::move(ev));
		m_SelectedKind = TrackKind::Event;
		m_SelectedTrackIdx = m_Sequence.Events.size() - 1;
		m_SelectedKeyIdx = 0;
		m_Dirty = m_Changed = true;
		SetStatus(Wui::TrFormat("panel.sequencer.status.added_event", "Added Event cue: {name}", { { "name", addedEvent } }), false, false);
	}

	void SequencerPanel::EnsureValidSelection()
	{
		auto clampKey = [](size_t& keyIdx, size_t count)
		{
			if (count == 0) keyIdx = 0;
			else if (keyIdx >= count) keyIdx = count - 1;
		};

		switch (m_SelectedKind)
		{
		case TrackKind::Transform:
			if (m_SelectedTrackIdx < m_Sequence.TransformTracks.size()) { clampKey(m_SelectedKeyIdx, m_Sequence.TransformTracks[m_SelectedTrackIdx].Keys.size()); return; }
			break;
		case TrackKind::Morph:
			if (m_SelectedTrackIdx < m_Sequence.MorphTracks.size()) { clampKey(m_SelectedKeyIdx, m_Sequence.MorphTracks[m_SelectedTrackIdx].Keys.size()); return; }
			break;
		case TrackKind::ClipSpan:
			if (m_SelectedTrackIdx < m_Sequence.AnimationSpans.size()) return;
			break;
		case TrackKind::Camera:
			if (m_SelectedTrackIdx < m_Sequence.CameraTracks.size()) { clampKey(m_SelectedKeyIdx, m_Sequence.CameraTracks[m_SelectedTrackIdx].Keys.size()); return; }
			break;
		case TrackKind::Light:
			if (m_SelectedTrackIdx < m_Sequence.LightTracks.size()) { clampKey(m_SelectedKeyIdx, m_Sequence.LightTracks[m_SelectedTrackIdx].Keys.size()); return; }
			break;
		case TrackKind::Event:
			if (m_SelectedTrackIdx < m_Sequence.Events.size()) return;
			break;
		case TrackKind::BonePose:
			if (m_SelectedTrackIdx < m_Sequence.BonePoseTracks.size()) { clampKey(m_SelectedKeyIdx, m_Sequence.BonePoseTracks[m_SelectedTrackIdx].Keys.size()); return; }
			break;
		case TrackKind::None:
			break;
		}

		if (!m_Sequence.TransformTracks.empty()) { m_SelectedKind = TrackKind::Transform; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.MorphTracks.empty()) { m_SelectedKind = TrackKind::Morph; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.BonePoseTracks.empty()) { m_SelectedKind = TrackKind::BonePose; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.AnimationSpans.empty()) { m_SelectedKind = TrackKind::ClipSpan; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.CameraTracks.empty()) { m_SelectedKind = TrackKind::Camera; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.LightTracks.empty()) { m_SelectedKind = TrackKind::Light; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else if (!m_Sequence.Events.empty()) { m_SelectedKind = TrackKind::Event; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
		else { m_SelectedKind = TrackKind::None; m_SelectedTrackIdx = 0; m_SelectedKeyIdx = 0; }
	}

	template <typename KeyVector>
	static void SortKeysPreservingIndex(KeyVector& keys, size_t& keyIndex)
	{
		if (keys.size() <= 1 || keyIndex >= keys.size())
			return;
		std::vector<size_t> order(keys.size());
		std::iota(order.begin(), order.end(), 0);
		std::stable_sort(order.begin(), order.end(), [&](size_t leftIdx, size_t rightIdx)
		{
			return keys[leftIdx].Time < keys[rightIdx].Time;
		});
		KeyVector reordered;
		reordered.reserve(keys.size());
		size_t nextSelected = 0;
		for (size_t pos = 0; pos < order.size(); ++pos)
		{
			if (order[pos] == keyIndex)
				nextSelected = pos;
			reordered.push_back(std::move(keys[order[pos]]));
		}
		keys = std::move(reordered);
		keyIndex = nextSelected;
	}

	void SequencerPanel::SortKeysAndFollowSelection(TrackKind kind, size_t trackIndex, size_t& keyIndex)
	{
		switch (kind)
		{
		case TrackKind::Transform:
			if (trackIndex < m_Sequence.TransformTracks.size())
				SortKeysPreservingIndex(m_Sequence.TransformTracks[trackIndex].Keys, keyIndex);
			break;
		case TrackKind::Morph:
			if (trackIndex < m_Sequence.MorphTracks.size())
				SortKeysPreservingIndex(m_Sequence.MorphTracks[trackIndex].Keys, keyIndex);
			break;
		case TrackKind::Camera:
			if (trackIndex < m_Sequence.CameraTracks.size())
				SortKeysPreservingIndex(m_Sequence.CameraTracks[trackIndex].Keys, keyIndex);
			break;
		case TrackKind::Light:
			if (trackIndex < m_Sequence.LightTracks.size())
				SortKeysPreservingIndex(m_Sequence.LightTracks[trackIndex].Keys, keyIndex);
			break;
		case TrackKind::BonePose:
			if (trackIndex < m_Sequence.BonePoseTracks.size())
				SortKeysPreservingIndex(m_Sequence.BonePoseTracks[trackIndex].Keys, keyIndex);
			break;
		default:
			break;
		}
	}

	bool SequencerPanel::DeleteSelectedKeyOrItem(bool allowDeleteWholeTrack)
	{
		switch (m_SelectedKind)
		{
		case TrackKind::Transform:
			if (m_SelectedTrackIdx < m_Sequence.TransformTracks.size())
			{
				auto& track = m_Sequence.TransformTracks[m_SelectedTrackIdx];
				if (!allowDeleteWholeTrack && m_SelectedKeyIdx < track.Keys.size())
				{
					track.Keys.erase(track.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
					if (m_SelectedKeyIdx >= track.Keys.size() && !track.Keys.empty())
						m_SelectedKeyIdx = track.Keys.size() - 1;
					m_Dirty = m_Changed = true;
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
					return true;
				}
				if (allowDeleteWholeTrack)
				{
					m_Sequence.TransformTracks.erase(m_Sequence.TransformTracks.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
					return true;
				}
			}
			break;
		case TrackKind::Morph:
			if (m_SelectedTrackIdx < m_Sequence.MorphTracks.size())
			{
				auto& track = m_Sequence.MorphTracks[m_SelectedTrackIdx];
				if (!allowDeleteWholeTrack && m_SelectedKeyIdx < track.Keys.size())
				{
					track.Keys.erase(track.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
					if (m_SelectedKeyIdx >= track.Keys.size() && !track.Keys.empty())
						m_SelectedKeyIdx = track.Keys.size() - 1;
					m_Dirty = m_Changed = true;
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
					return true;
				}
				if (allowDeleteWholeTrack)
				{
					m_Sequence.MorphTracks.erase(m_Sequence.MorphTracks.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
					return true;
				}
			}
			break;
		case TrackKind::Camera:
			if (m_SelectedTrackIdx < m_Sequence.CameraTracks.size())
			{
				auto& track = m_Sequence.CameraTracks[m_SelectedTrackIdx];
				if (!allowDeleteWholeTrack && m_SelectedKeyIdx < track.Keys.size())
				{
					track.Keys.erase(track.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
					if (m_SelectedKeyIdx >= track.Keys.size() && !track.Keys.empty())
						m_SelectedKeyIdx = track.Keys.size() - 1;
					m_Dirty = m_Changed = true;
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
					return true;
				}
				if (allowDeleteWholeTrack)
				{
					m_Sequence.CameraTracks.erase(m_Sequence.CameraTracks.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
					return true;
				}
			}
			break;
		case TrackKind::Light:
			if (m_SelectedTrackIdx < m_Sequence.LightTracks.size())
			{
				auto& track = m_Sequence.LightTracks[m_SelectedTrackIdx];
				if (!allowDeleteWholeTrack && m_SelectedKeyIdx < track.Keys.size())
				{
					track.Keys.erase(track.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
					if (m_SelectedKeyIdx >= track.Keys.size() && !track.Keys.empty())
						m_SelectedKeyIdx = track.Keys.size() - 1;
					m_Dirty = m_Changed = true;
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
					return true;
				}
				if (allowDeleteWholeTrack)
				{
					m_Sequence.LightTracks.erase(m_Sequence.LightTracks.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
					return true;
				}
			}
			break;
		case TrackKind::ClipSpan:
			if (m_SelectedTrackIdx < m_Sequence.AnimationSpans.size())
			{

				m_Sequence.AnimationSpans.erase(m_Sequence.AnimationSpans.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
				m_Dirty = m_Changed = true;
				EnsureValidSelection();
				SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
				return true;
			}
			break;
		case TrackKind::Event:
			if (m_SelectedTrackIdx < m_Sequence.Events.size())
			{
				m_Sequence.Events.erase(m_Sequence.Events.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
				m_Dirty = m_Changed = true;
				EnsureValidSelection();
				SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
				return true;
			}
			break;
		case TrackKind::BonePose:
			if (m_SelectedTrackIdx < m_Sequence.BonePoseTracks.size())
			{
				auto& track = m_Sequence.BonePoseTracks[m_SelectedTrackIdx];
				if (!allowDeleteWholeTrack && m_SelectedKeyIdx < track.Keys.size())
				{
					track.Keys.erase(track.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
					if (m_SelectedKeyIdx >= track.Keys.size() && !track.Keys.empty())
						m_SelectedKeyIdx = track.Keys.size() - 1;
					m_Dirty = m_Changed = true;
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_key", "Deleted selected keyframe."), false, false);
					return true;
				}
				if (allowDeleteWholeTrack)
				{
					m_Sequence.BonePoseTracks.erase(m_Sequence.BonePoseTracks.begin() + static_cast<std::ptrdiff_t>(m_SelectedTrackIdx));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					SetStatus(Wui::Tr("panel.sequencer.status.deleted_track", "Deleted track."), false, false);
					return true;
				}
			}
			break;
		default:
			break;
		}
		return false;
	}

	bool SequencerPanel::HandleDocumentHistory(bool redo)
	{
		if (m_HostReadOnly) return false;
		Capture();
		auto& doc = m_Documents.at(m_Key);
		auto& history = redo ? doc.Redo : doc.Undo;
		if (history.empty()) return true;
		SequenceAssetData next;
		std::string error;
		if (!SequenceIO::Parse(history.back(), next, &error))
		{
			SetStatus(WorkbenchDraft::Text("Cannot restore sequence: ", "无法恢复序列：") + error, true, false);
			return true;
		}
		doc.Step(redo);
		Activate(m_Key, std::move(next));
		SetStatus(redo ? WorkbenchDraft::Text("Redone.", "已重做。") : WorkbenchDraft::Text("Undone.", "已撤销。"), false, true);
		return true;
	}

	bool SequencerPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (m_HostReadOnly || Wui::WuiTextFocus::Get().BlocksShortcuts())
			return false;
		bool redo = false;
		if (WorkbenchDraft::HistoryKey(keyCode, ctrl, shift, alt, redo))
			return HandleDocumentHistory(redo);
		if (keyCode == KeyCodes::Space)
		{
			m_Playing = !m_Playing;
			m_HasPlayTick = false;
			if (m_Playing)
				m_YieldedToComponents = false;
			return true;
		}
		if (ctrl && keyCode == KeyCodes::S)
		{
			SaveAsset();
			return true;
		}
		if (!ctrl && !alt && (keyCode == KeyCodes::Delete || keyCode == KeyCodes::Backspace))
		{
			return DeleteSelectedKeyOrItem(false);
		}
		return false;
	}

	void SequencerPanel::SetCurrentTime(float time, PanelHost* host)
	{
		if (host && host->IsReadOnlyMode())
			return;
		const float maxT = std::max(0.1f, m_Sequence.Duration);
		const float prev = m_CurrentTime;
		m_CurrentTime = std::clamp(time, 0.0f, maxT);
		if (host)
			EvaluateScene(*host, prev, m_CurrentTime, m_Playing);
	}

	bool SequencerPanel::RecordTransformKeyForEntity(Entity entity, PanelHost* host)
	{
		if (host && host->IsReadOnlyMode())
			return false;
		if (!entity.IsValid() || !entity.HasComponent<TransformComponent>())
			return false;
		ReclaimEditControl(host);

		if (m_Sequence.Duration <= 0.0f)
			m_Sequence.Duration = 5.0f;
		if (m_Sequence.FrameRate <= 0.0f)
			m_Sequence.FrameRate = 30.0f;
		if (!m_Sequence.Identity.IsValid())
			m_Sequence.Identity = GenerateAssetId();

		const auto& tc = entity.GetComponent<TransformComponent>();
		const glm::vec3 loc = tc.Location;
		const glm::vec3 rot = glm::degrees(glm::eulerAngles(tc.Rotation));
		const glm::vec3 scl = tc.Scale;

		std::string entName = entity.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag)
			: std::string("Entity");

		SeqTransformTrack* targetTrack = nullptr;
		size_t targetIdx = 0;
		for (size_t idx = 0; idx < m_Sequence.TransformTracks.size(); ++idx)
		{
			if (m_Sequence.TransformTracks[idx].TargetEntityName == entName)
			{
				targetTrack = &m_Sequence.TransformTracks[idx];
				targetIdx = idx;
				break;
			}
		}

		if (!targetTrack)
		{
			SeqTransformTrack newTr;
			newTr.TargetEntityName = entName;
			m_Sequence.TransformTracks.push_back(std::move(newTr));
			targetTrack = &m_Sequence.TransformTracks.back();
			targetIdx = m_Sequence.TransformTracks.size() - 1;
		}

		bool updated = false;
		for (size_t keyIndex = 0; keyIndex < targetTrack->Keys.size(); ++keyIndex)
		{
			if (std::abs(targetTrack->Keys[keyIndex].Time - m_CurrentTime) < 0.02f)
			{
				targetTrack->Keys[keyIndex].Location = loc;
				targetTrack->Keys[keyIndex].RotationEulerDeg = rot;
				targetTrack->Keys[keyIndex].Scale = scl;
				m_SelectedKeyIdx = keyIndex;
				updated = true;
				break;
			}
		}

		if (!updated)
		{
			targetTrack->Keys.push_back({ m_CurrentTime, loc, rot, scl });
			m_SelectedKeyIdx = targetTrack->Keys.size() - 1;
			SortKeysPreservingIndex(targetTrack->Keys, m_SelectedKeyIdx);
		}

		m_SelectedKind = TrackKind::Transform;
		m_SelectedTrackIdx = targetIdx;
		m_Dirty = m_Changed = true;

		if (host)
		{
			EvaluateScene(*host, m_CurrentTime, m_CurrentTime, m_Playing);
		}

		SetStatus(Wui::TrFormat("panel.sequencer.status.keyed", "Keyed transform for {entity} @ {time}s",
			{ { "entity", entName }, { "time", FormatFloat(m_CurrentTime) } }), false, true);
		return true;
	}

	bool SequencerPanel::RecordPoseKeyForEntity(Entity entity, float timeOpt, PanelHost* host,
		const std::vector<PosedBoneCapture>* posedBones)
	{
		if (host && host->IsReadOnlyMode())
			return false;
		if (!entity.IsValid() || !entity.GetScene())
			return false;

		Scene& scene = *entity.GetScene();
		const entt::entity handle = static_cast<entt::entity>(entity);
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();

		if (!HasLoadedSequence())
		{
			if (const auto* ownSeq = registry.try_get<SequencerComponent>(handle))
			{
				if (ownSeq->SequenceAsset.HasPath())
					LoadAsset(StringPool::Get().PathOf(ownSeq->SequenceAsset.Path));
			}
			if (!HasLoadedSequence())
			{
				for (const entt::entity seqEnt : registry.view<SequencerComponent>())
				{
					const auto& seqComp = registry.get<SequencerComponent>(seqEnt);
					if (seqComp.SequenceAsset.HasPath())
					{
						LoadAsset(StringPool::Get().PathOf(seqComp.SequenceAsset.Path));
						if (HasLoadedSequence())
							break;
					}
				}
			}
		}

		ReclaimEditControl(host);
		if (m_Sequence.Duration <= 0.0f)
			m_Sequence.Duration = 5.0f;
		if (m_Sequence.FrameRate <= 0.0f)
			m_Sequence.FrameRate = 30.0f;
		if (!m_Sequence.Identity.IsValid())
			m_Sequence.Identity = GenerateAssetId();

		const float keyTime = (timeOpt >= 0.0f) ? timeOpt : m_CurrentTime;
		if (keyTime > m_Sequence.Duration)
		{
			m_Sequence.Duration = keyTime + 0.5f;
			m_ViewEnd = std::max(m_ViewEnd, m_Sequence.Duration);
		}
		m_CurrentTime = std::clamp(keyTime, 0.0f, m_Sequence.Duration);

		std::string entName = entity.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag)
			: std::string("Character");
		if (entName.empty())
			entName = "Character";
		if (m_Sequence.Name.empty() || m_Sequence.Name == "Sequence")
			m_Sequence.Name = entName + "_PoseSeq";

		// 1. Key Entity Transform
		if (entity.HasComponent<TransformComponent>())
		{
			const auto& tc = entity.GetComponent<TransformComponent>();
			const glm::vec3 loc = tc.Location;
			const glm::vec3 rot = glm::degrees(glm::eulerAngles(tc.Rotation));
			const glm::vec3 scl = tc.Scale;

			SeqTransformTrack* targetTrack = nullptr;
			size_t targetIdx = 0;
			for (size_t idx = 0; idx < m_Sequence.TransformTracks.size(); ++idx)
			{
				if (m_Sequence.TransformTracks[idx].TargetEntityName == entName)
				{
					targetTrack = &m_Sequence.TransformTracks[idx];
					targetIdx = idx;
					break;
				}
			}
			if (!targetTrack)
			{
				SeqTransformTrack newTr;
				newTr.TargetEntityName = entName;
				m_Sequence.TransformTracks.push_back(std::move(newTr));
				targetTrack = &m_Sequence.TransformTracks.back();
				targetIdx = m_Sequence.TransformTracks.size() - 1;
			}
			bool updated = false;
			for (size_t k = 0; k < targetTrack->Keys.size(); ++k)
			{
				if (std::abs(targetTrack->Keys[k].Time - m_CurrentTime) < 0.02f)
				{
					targetTrack->Keys[k] = { m_CurrentTime, loc, rot, scl };
					m_SelectedKeyIdx = k;
					updated = true;
					break;
				}
			}
			if (!updated)
			{
				targetTrack->Keys.push_back({ m_CurrentTime, loc, rot, scl });
				m_SelectedKeyIdx = targetTrack->Keys.size() - 1;
				SortKeysPreservingIndex(targetTrack->Keys, m_SelectedKeyIdx);
			}
			m_SelectedKind = TrackKind::Transform;
			m_SelectedTrackIdx = targetIdx;
		}

		// 2. Key Active Morph Channels (MorphTargetComponent + PoseSpaceDeformer + Runtime Morph Weights)
		const auto* morphComp = registry.try_get<MorphTargetComponent>(handle);
		const auto* psdComp = registry.try_get<PoseSpaceDeformerComponent>(handle);
		const std::vector<float>* runtimeMorphs = AnimationSystem::GetMorphWeights(handle);
		uint32_t keyedMorphSlots = 0;
		for (uint32_t slot = 0; slot < 8u; ++slot)
		{
			float weight = 0.0f;
			bool relevant = false;
			if (morphComp && morphComp->Enabled != 0)
			{
				weight = morphComp->GetChannelWeight(slot);
				const uint8_t targetIdx = morphComp->GetChannelTargetIndex(slot);
				if (runtimeMorphs && targetIdx < runtimeMorphs->size())
					weight = std::max(weight, (*runtimeMorphs)[targetIdx]);
				if (std::abs(weight) > 1e-4f)
					relevant = true;
			}
			else if (runtimeMorphs && slot < runtimeMorphs->size() && std::abs((*runtimeMorphs)[slot]) > 1e-4f)
			{
				weight = (*runtimeMorphs)[slot];
				relevant = true;
			}
			if (psdComp && psdComp->Enabled != 0 && (slot == psdComp->TargetMorphSlot0 || slot == psdComp->TargetMorphSlot1))
				relevant = true;

			SeqMorphTrack* morphTrack = nullptr;
			for (auto& mr : m_Sequence.MorphTracks)
			{
				if (mr.TargetEntityName == entName && mr.ChannelSlot == slot)
				{
					morphTrack = &mr;
					relevant = true;
					break;
				}
			}
			if (!relevant)
				continue;
			if (!morphTrack)
			{
				SeqMorphTrack newMr;
				newMr.TargetEntityName = entName;
				newMr.ChannelSlot = slot;
				m_Sequence.MorphTracks.push_back(std::move(newMr));
				morphTrack = &m_Sequence.MorphTracks.back();
			}
			bool updatedMorph = false;
			for (auto& mk : morphTrack->Keys)
			{
				if (std::abs(mk.Time - m_CurrentTime) < 0.02f)
				{
					mk.Weight = weight;
					updatedMorph = true;
					break;
				}
			}
			if (!updatedMorph)
			{
				morphTrack->Keys.push_back({ m_CurrentTime, weight });
				size_t dummyIdx = morphTrack->Keys.size() - 1;
				SortKeysPreservingIndex(morphTrack->Keys, dummyIdx);
			}
			++keyedMorphSlots;
		}

		// 3. Key IK Target Snapshot & Animation Clip Span
		std::string ikPayload;
		if (const auto* aim = registry.try_get<AimIkComponent>(handle); aim && aim->Enabled != 0)
		{
			char buf[96] = {};
			std::snprintf(buf, sizeof(buf), "aim=%.3f,%.3f,%.3f;w=%.2f",
				aim->TargetWorldPos.x, aim->TargetWorldPos.y, aim->TargetWorldPos.z, aim->Weight);
			ikPayload += buf;
		}
		if (const auto* fab = registry.try_get<FabrikIkComponent>(handle); fab && fab->Enabled != 0)
		{
			char buf[96] = {};
			std::snprintf(buf, sizeof(buf), "%sfabrik=%.3f,%.3f,%.3f;w=%.2f",
				ikPayload.empty() ? "" : "|",
				fab->TargetWorldPos.x, fab->TargetWorldPos.y, fab->TargetWorldPos.z, fab->Weight);
			ikPayload += buf;
		}
		if (!ikPayload.empty())
		{
			const std::string evName = "PoseIK:" + entName;
			bool updatedEv = false;
			for (auto& ev : m_Sequence.Events)
			{
				if (ev.EventName == evName && std::abs(ev.Time - m_CurrentTime) < 0.02f)
				{
					ev.Payload = ikPayload;
					updatedEv = true;
					break;
				}
			}
			if (!updatedEv)
			{
				m_Sequence.Events.push_back({ m_CurrentTime, evName, ikPayload });
				std::sort(m_Sequence.Events.begin(), m_Sequence.Events.end(),
					[](const SeqEventKey& a, const SeqEventKey& b) { return a.Time < b.Time; });
			}
		}

		if (const auto* animPlayer = registry.try_get<AnimationPlayerComponent>(handle); animPlayer && animPlayer->Clip.HasPath())
		{
			bool hasSpan = false;
			for (const auto& sp : m_Sequence.AnimationSpans)
			{
				if (sp.TargetEntityName == entName)
				{
					hasSpan = true;
					break;
				}
			}
			if (!hasSpan)
			{
				SeqAnimClipSpan sp;
				sp.TargetEntityName = entName;
				sp.ClipPath = StringPool::Get().PathOf(animPlayer->Clip.Path);
				sp.StartTime = 0.0f;
				sp.EndTime = std::max(0.5f, m_Sequence.Duration);
				sp.PlaybackSpeed = animPlayer->PlaybackSpeed;
				m_Sequence.AnimationSpans.push_back(std::move(sp));
			}
		}

		// 4. Key Posed Bone Transforms (SeqBonePoseTrack)
		std::vector<PosedBoneCapture> capturedBones;
		if (posedBones != nullptr)
			capturedBones = *posedBones;
		else
			capturedBones = CollectChangedBoneCapturesFromLiveMatrices(registry, handle, m_Sequence.BonePoseTracks, entName);

		uint32_t keyedBoneCount = 0;
		for (const PosedBoneCapture& cap : capturedBones)
		{
			if (cap.BoneName.empty())
				continue;
			SeqBonePoseTrack* boneTrack = nullptr;
			for (auto& bt : m_Sequence.BonePoseTracks)
			{
				if (bt.TargetEntityName == entName && bt.BoneName == cap.BoneName)
				{
					boneTrack = &bt;
					break;
				}
			}
			if (!boneTrack)
			{
				SeqBonePoseTrack newBt;
				newBt.TargetEntityName = entName;
				newBt.BoneName = cap.BoneName;
				m_Sequence.BonePoseTracks.push_back(std::move(newBt));
				boneTrack = &m_Sequence.BonePoseTracks.back();
			}
			const glm::quat normRot = SafeNormalizeBoneQuat(cap.LocalRotation);
			bool updatedBone = false;
			for (auto& bk : boneTrack->Keys)
			{
				if (std::abs(bk.Time - m_CurrentTime) < 0.02f)
				{
					bk.LocalTranslation = cap.LocalTranslation;
					bk.LocalRotation = normRot;
					bk.LocalScale = cap.LocalScale;
					updatedBone = true;
					break;
				}
			}
			if (!updatedBone)
			{
				boneTrack->Keys.push_back({ m_CurrentTime, cap.LocalTranslation, normRot, cap.LocalScale });
				size_t dummyIdx = boneTrack->Keys.size() - 1;
				SortKeysPreservingIndex(boneTrack->Keys, dummyIdx);
			}
			++keyedBoneCount;
		}

		m_Dirty = m_Changed = true;
		Capture();

		if (host)
		{
			EvaluateScene(*host, m_CurrentTime, m_CurrentTime, m_Playing);
			host->Notify(Wui::TrFormat("panel.sequencer.pose_keyed_notify",
				"Keyed pose for {entity} @ {time}s ({bones} bones, {morphs} morph slots)",
				{
					{ "entity", entName },
					{ "time", FormatFloat(m_CurrentTime) },
					{ "bones", std::to_string(keyedBoneCount) },
					{ "morphs", std::to_string(keyedMorphSlots) }
				}));
		}

		SetStatus(Wui::TrFormat("panel.sequencer.pose_keyed_status",
			"Keyed pose for {entity} @ {time}s ({bones} bones, {morphs} morphs)",
			{
				{ "entity", entName },
				{ "time", FormatFloat(m_CurrentTime) },
				{ "bones", std::to_string(keyedBoneCount) },
				{ "morphs", std::to_string(keyedMorphSlots) }
			}), false, true);
		return true;
	}

	bool SequencerPanel::RecordEntityPoseKeyframe(Scene& scene, entt::entity entityHandle, float timeOpt, PanelHost* host,
		const std::vector<PosedBoneCapture>* posedBones)
	{
		if (entityHandle == entt::null || !static_cast<const Scene&>(scene).GetRegistry().valid(entityHandle))
			return false;
		Entity entity(&scene, entityHandle);
		if (s_ActiveInstance != nullptr)
			return s_ActiveInstance->RecordPoseKeyForEntity(entity, timeOpt, host, posedBones);

		// A temporary panel would destroy the newly recorded draft immediately.
		auto* owner = host ? host->GetSequencerPanel() : nullptr;
		return owner && owner->RecordPoseKeyForEntity(entity, timeOpt, host, posedBones);
	}

	void SequencerPanel::SelectTrackForEntity(const std::string& entityName)
	{
		if (entityName.empty()) return;

		for (size_t idx = 0; idx < m_Sequence.TransformTracks.size(); ++idx)
		{
			if (m_Sequence.TransformTracks[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::Transform;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
		for (size_t idx = 0; idx < m_Sequence.CameraTracks.size(); ++idx)
		{
			if (m_Sequence.CameraTracks[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::Camera;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
		for (size_t idx = 0; idx < m_Sequence.LightTracks.size(); ++idx)
		{
			if (m_Sequence.LightTracks[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::Light;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
		for (size_t idx = 0; idx < m_Sequence.AnimationSpans.size(); ++idx)
		{
			if (m_Sequence.AnimationSpans[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::ClipSpan;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
		for (size_t idx = 0; idx < m_Sequence.MorphTracks.size(); ++idx)
		{
			if (m_Sequence.MorphTracks[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::Morph;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
		for (size_t idx = 0; idx < m_Sequence.BonePoseTracks.size(); ++idx)
		{
			if (m_Sequence.BonePoseTracks[idx].TargetEntityName == entityName)
			{
				m_SelectedKind = TrackKind::BonePose;
				m_SelectedTrackIdx = idx;
				EnsureValidSelection();
				return;
			}
		}
	}

	std::string SequencerPanel::GetSelectedTrackEntityName() const
	{
		switch (m_SelectedKind)
		{
		case TrackKind::Transform:
			if (m_SelectedTrackIdx < m_Sequence.TransformTracks.size())
				return m_Sequence.TransformTracks[m_SelectedTrackIdx].TargetEntityName;
			break;
		case TrackKind::Camera:
			if (m_SelectedTrackIdx < m_Sequence.CameraTracks.size())
				return m_Sequence.CameraTracks[m_SelectedTrackIdx].TargetEntityName;
			break;
		case TrackKind::Light:
			if (m_SelectedTrackIdx < m_Sequence.LightTracks.size())
				return m_Sequence.LightTracks[m_SelectedTrackIdx].TargetEntityName;
			break;
		case TrackKind::ClipSpan:
			if (m_SelectedTrackIdx < m_Sequence.AnimationSpans.size())
				return m_Sequence.AnimationSpans[m_SelectedTrackIdx].TargetEntityName;
			break;
		case TrackKind::Morph:
			if (m_SelectedTrackIdx < m_Sequence.MorphTracks.size())
				return m_Sequence.MorphTracks[m_SelectedTrackIdx].TargetEntityName;
			break;
		case TrackKind::BonePose:
			if (m_SelectedTrackIdx < m_Sequence.BonePoseTracks.size())
				return m_Sequence.BonePoseTracks[m_SelectedTrackIdx].TargetEntityName;
			break;
		default:
			break;
		}
		return {};
	}

	void SequencerPanel::SyncTrackSelectionToScene(PanelHost& host, const std::string& targetName)
	{
		if (targetName.empty()) return;
		if (const Ref<Scene> scene = host.GetActiveScene())
		{
			auto view = scene->GetRegistry().view<TagComponent>();
			for (auto [entHandle, tag] : view.each())
			{
				if (StringPool::Get().NameOf(tag.Tag) == targetName)
				{
					Entity ent(scene.get(), entHandle);
					if (ent.IsValid() && host.GetSelectedEntity() != ent)
					{
						host.SetSelectedEntity(ent);
						m_LastObservedSelectedEntity = ent;
					}
					break;
				}
			}
		}
	}

	void SequencerPanel::OpenEditPopover(Wui::WuiContext& ctx, const glm::vec2& position, TrackKind kind, size_t trackIndex, size_t keyIndex)
	{
		m_SelectedKind = kind;
		m_SelectedTrackIdx = trackIndex;
		m_SelectedKeyIdx = keyIndex;
		m_EditPopoverPos = position;
		ctx.ClosePopup(Wui::HashId("seq.popup.levelseq"));
		ctx.ClosePopup(Wui::HashId("seq.popup.addtrack"));
		ctx.ClosePopup(Wui::HashId("seq.popup.settings"));
		ctx.ClosePopup(Wui::HashId("seq.popup.more"));
		ctx.ClosePopup(Wui::HashId("seq.popup.ctx"));
		ctx.OpenPopup(Wui::HashId("seq.popup.edit"));
	}

	void SequencerPanel::DrawLevelSequencePopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme)
	{
		const Wui::WuiId popupId = Wui::HashId("seq.popup.levelseq");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginAutoPopup(ctx, popupId, { anchorRect.X, anchorRect.Y + anchorRect.H + 3.0f }, 272.0f, &panelRect, theme, 4.0f, 180.0f))
			return;

		const float headerH = 18.0f;
		const float itemH = 22.0f;
		const Wui::WuiRect headerRow = Wui::AutoPopupNextRow(ctx, headerH, 2.0f);
		Wui::Label(ctx, { headerRow.X + 4.0f, headerRow.Y + 2.0f },
			Wui::Tr("panel.sequencer.level_picker.header", "Sequences in Current Level"),
			theme.TextMuted, theme.FontSizeCaption);

		for (const auto& [key, doc] : m_Documents)
		{
			if (!doc.Dirty()) continue;
			const auto label = doc.Exists ? key : std::string(WorkbenchDraft::Text("Untitled sequence", "未命名序列"));
			if (Wui::MenuItem(ctx, Wui::HashId(("seq.drafts." + key).c_str()), Wui::AutoPopupNextRow(ctx, itemH),
				Wui::EllipsizeMiddleToWidth(ctx, label + " *", 240.0f, theme.FontSizeSmall), key == m_Key, true, theme))
			{
				LoadAsset(key);
				ctx.ClosePopup(popupId);
			}
		}
		const std::vector<LevelSequenceEntry> entries = CollectLevelSequences(host.GetActiveScene());
		if (entries.empty())
		{
			Wui::MenuItem(ctx, Wui::HashId("seq.lvl.empty"), Wui::AutoPopupNextRow(ctx, itemH),
				Wui::Tr("panel.sequencer.level_picker.none", "No SequencerComponent in this level"), false, theme);
		}
		else
		{
			for (size_t entryIdx = 0; entryIdx < entries.size(); ++entryIdx)
			{
				const LevelSequenceEntry& entry = entries[entryIdx];
				const bool isCurrent = !m_LoadedPath.empty() && (entry.LogicalPath == m_LoadedPath);
				const std::string rowLabel = entry.DisplayName + " [" + entry.EntityName + "]"
					+ (entry.Playing ? " •" : "");
				const Wui::WuiRect itemRect = Wui::AutoPopupNextRow(ctx, itemH);
				const Wui::WuiId itemWuiId = MakeSeqId("seq.lvl.item", entryIdx);
				if (Wui::MenuItem(ctx, itemWuiId, itemRect,
					Wui::EllipsizeMiddleToWidth(ctx, rowLabel, 240.0f, theme.FontSizeSmall), isCurrent, true, theme))
				{
					LoadAsset(entry.LogicalPath);
					ReclaimEditControl(&host);
					ctx.ClosePopup(popupId);
				}
				const std::string tipText = entry.LogicalPath + " (" + entry.EntityName + ")";
				Wui::Tooltip(ctx, itemRect, tipText);
			}
		}

		Wui::AutoPopupSeparator(ctx, theme, 6.0f);
		if (Wui::MenuItem(ctx, Wui::HashId("seq.lvl.browse"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.level_picker.browse", "Browse Project .wseq…"), true, theme))
		{
			OpenSequencePicker(host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.lvl.new"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.btn.new", "New Sequence"), !m_HostReadOnly, theme))
		{
			NewSequence(host);
			ctx.ClosePopup(popupId);
		}

		if (HasLoadedSequence() && !m_HostReadOnly)
		{
			Wui::AutoPopupSeparator(ctx, theme, 6.0f);
			const std::string controlLbl = m_YieldedToComponents
				? Wui::Tr("panel.sequencer.level_picker.reclaim", "Take Over Scene Playback")
				: Wui::Tr("panel.sequencer.level_picker.yield", "Pause Takeover (Let Components Play)");
			if (Wui::MenuItem(ctx, Wui::HashId("seq.lvl.control"), Wui::AutoPopupNextRow(ctx, itemH), controlLbl, true, theme))
			{
				if (m_YieldedToComponents)
				{
					ReclaimEditControl(&host);
				}
				else
				{
					SetEditorControlYielded(true);
					if (const Ref<Scene> scene = host.GetActiveScene())
						SequencerSystem::SetEditorControlScene(scene.get(), false);
				}
				ctx.ClosePopup(popupId);
			}
		}

		Wui::EndAutoPopup(ctx, popupId, theme, true, &anchorRect);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(popupId);
	}

	void SequencerPanel::DrawAddTrackPopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme)
	{
		if (m_HostReadOnly)
			return;
		const Wui::WuiId popupId = Wui::HashId("seq.popup.addtrack");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginAutoPopup(ctx, popupId, { anchorRect.X, anchorRect.Y + anchorRect.H + 3.0f }, 192.0f, &panelRect, theme, 4.0f, 152.0f))
			return;

		const std::string itTr = Wui::Tr("panel.sequencer.menu.add_transform", "+ Transform Track");
		const std::string itMr = Wui::Tr("panel.sequencer.menu.add_morph", "+ Morph Target Track");
		const std::string itCl = Wui::Tr("panel.sequencer.menu.add_clip", "+ Animation Clip Span");
		const std::string itCm = Wui::Tr("panel.sequencer.menu.add_camera", "+ Camera FOV Track");
		const std::string itLt = Wui::Tr("panel.sequencer.menu.add_light", "+ Light Track");
		const std::string itEv = Wui::Tr("panel.sequencer.menu.add_event", "+ Event Cue");

		std::string selName;
		Entity curSel = host.GetSelectedEntity();
		if (curSel.IsValid() && curSel.HasComponent<TagComponent>())
			selName = StringPool::Get().NameOf(curSel.GetComponent<TagComponent>().Tag);

		const float itemH = 22.0f;
		const float maxT = std::max(0.1f, m_Sequence.Duration);

		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.tr"), Wui::AutoPopupNextRow(ctx, itemH), itTr, true, theme))
		{
			AddTransformTrack(selName, host);
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.mr"), Wui::AutoPopupNextRow(ctx, itemH), itMr, true, theme))
		{
			AddMorphTrack(selName.empty() ? "Mannequin" : selName, 0);
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.cl"), Wui::AutoPopupNextRow(ctx, itemH), itCl, true, theme))
		{
			AddClipSpan(selName.empty() ? "Mannequin" : selName, "engine/animation/mannequin_idle.wclip", 0.0f, std::min(1.5f, maxT));
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.cm"), Wui::AutoPopupNextRow(ctx, itemH), itCm, true, theme))
		{
			AddCameraTrack(selName.empty() ? "Showcase Camera" : selName, 45.0f);
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.lt"), Wui::AutoPopupNextRow(ctx, itemH), itLt, true, theme))
		{
			AddLightTrack(selName.empty() ? "Key Light" : selName, 15.0f, glm::vec3(1.0f));
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.menu.ev"), Wui::AutoPopupNextRow(ctx, itemH), itEv, true, theme))
		{
			AddEventCue(m_CurrentTime, "TriggerAudio", "footstep");
			ReclaimEditControl(&host);
			ctx.ClosePopup(popupId);
		}

		Wui::EndAutoPopup(ctx, popupId, theme, true, &anchorRect);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(popupId);
	}

	void SequencerPanel::DrawSettingsPopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, const Wui::WuiTheme& theme)
	{
		if (m_HostReadOnly)
			return;
		const Wui::WuiId popupId = Wui::HashId("seq.popup.settings");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginAutoPopup(ctx, popupId, { anchorRect.X, anchorRect.Y + anchorRect.H + 3.0f }, 268.0f, &panelRect, theme, 8.0f, 196.0f))
			return;

		const float rowH = 24.0f;
		const float gap = 4.0f;
		const float labelW = 84.0f;

		auto fieldRow = [&](const std::string& label, const std::string& tip) -> Wui::WuiRect
		{
			const Wui::WuiRect row = Wui::AutoPopupNextRow(ctx, rowH, gap);
			const Wui::WuiRect labelRect { row.X, row.Y, labelW, rowH };
			Wui::Label(ctx, { labelRect.X, labelRect.Y + (rowH - theme.FontSizeSmall) * 0.5f },
				Wui::EllipsizeMiddleToWidth(ctx, label, labelW, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
			if (!tip.empty())
				Wui::Tooltip(ctx, labelRect, tip);
			return { row.X + labelW + gap, row.Y, std::max(80.0f, row.W - labelW - gap), rowH };
		};

		{
			const Wui::WuiRect fieldRect = fieldRow(Wui::Tr("panel.sequencer.prop.name", "Name"), "");
			const Wui::WuiId nameId = Wui::HashId("seq.set.name");
			if (Wui::TextField(ctx, nameId, fieldRect, m_Sequence.Name, theme))
				m_Dirty = m_Changed = true;
			if (ctx.Focus() == nameId)
				ctx.SetTextInputActive(true);
		}
		{
			const Wui::WuiRect fieldRect = fieldRow(
				Wui::Tr("panel.sequencer.prop.duration", "Duration (s)"),
				Wui::Tr("panel.sequencer.prop.duration.tip", "Total sequence length in seconds."));
			float durVal = m_Sequence.Duration;
			if (Wui::DragFloat(ctx, Wui::HashId("seq.set.dur"), fieldRect, durVal, 0.1f, 0.1f, 3600.0f, theme))
			{
				const float prevDur = m_Sequence.Duration;
				m_Sequence.Duration = std::max(0.1f, durVal);
				if (std::abs(m_ViewEnd - prevDur) < 0.05f)
					m_ViewEnd = m_Sequence.Duration;
				SequencerTimeline::NormalizeViewRange(m_Sequence.Duration, m_ViewStart, m_ViewEnd);
				m_CurrentTime = std::clamp(m_CurrentTime, 0.0f, m_Sequence.Duration);
				m_Dirty = m_Changed = true;
			}
		}
		{
			const Wui::WuiRect fieldRect = fieldRow(
				Wui::Tr("panel.sequencer.prop.fps", "FPS"),
				Wui::Tr("panel.sequencer.prop.fps.tip", "Reference framerate for frame stepping."));
			float fpsVal = m_Sequence.FrameRate;
			if (Wui::DragFloat(ctx, Wui::HashId("seq.set.fps"), fieldRect, fpsVal, 1.0f, 1.0f, 120.0f, theme))
			{
				m_Sequence.FrameRate = std::clamp(fpsVal, 1.0f, 120.0f);
				m_Dirty = m_Changed = true;
			}
		}
		{
			const Wui::WuiRect fieldRect = fieldRow(
				Wui::Tr("panel.sequencer.trans.speed", "Speed"),
				Wui::Tr("panel.sequencer.trans.speed.tip", "Playback speed multiplier (default 1.0x)."));
			float speedVal = m_PlaybackSpeed;
			if (Wui::DragFloat(ctx, Wui::HashId("seq.set.speed"), fieldRect, speedVal, 0.05f, 0.1f, 4.0f, theme))
				m_PlaybackSpeed = std::clamp(speedVal, 0.1f, 4.0f);
		}
		{
			const Wui::WuiRect row = Wui::AutoPopupNextRow(ctx, rowH, gap);
			bool loopVal = m_Sequence.Loop;
			if (Wui::Checkbox(ctx, Wui::HashId("seq.set.loop"), row,
				Wui::Tr("panel.sequencer.prop.loop", "Loop Playback"), loopVal, theme))
			{
				m_Sequence.Loop = loopVal;
				m_Dirty = m_Changed = true;
			}
		}
		{
			const Wui::WuiRect row = Wui::AutoPopupNextRow(ctx, rowH, 0.0f);
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.set.resetzoom"), row,
				Wui::Tr("panel.sequencer.btn.reset_zoom", "Reset Timeline Zoom (100%)"), theme, true, false,
				Wui::Tr("panel.sequencer.btn.reset_zoom.tip", "Fit the entire sequence duration inside the timeline view.")))
			{
				ResetViewRange();
			}
		}

		Wui::EndAutoPopup(ctx, popupId, theme, true, &anchorRect);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(popupId);
	}

	void SequencerPanel::DrawMorePopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme)
	{
		const Wui::WuiId popupId = Wui::HashId("seq.popup.more");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginAutoPopup(ctx, popupId, { anchorRect.X, anchorRect.Y + anchorRect.H + 3.0f }, 196.0f, &panelRect, theme, 4.0f, 152.0f))
			return;

		const float itemH = 22.0f;
		const bool hasScene = host.GetActiveScene() != nullptr;

		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.undo"), Wui::AutoPopupNextRow(ctx, itemH),
			WorkbenchDraft::Text("Undo (Ctrl+Z)", "撤销 (Ctrl+Z)"), CanDocumentHistory(false), theme))
		{
			HandleDocumentHistory(false);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.redo"), Wui::AutoPopupNextRow(ctx, itemH),
			WorkbenchDraft::Text("Redo (Ctrl+Y)", "重做 (Ctrl+Y)"), CanDocumentHistory(true), theme))
		{
			HandleDocumentHistory(true);
			ctx.ClosePopup(popupId);
		}
		Wui::AutoPopupSeparator(ctx, theme, 6.0f);
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.save"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.menu.save", "Save Sequence (Ctrl+S)"), !m_HostReadOnly, theme))
		{
			SaveAsset();
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.saveas"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.menu.save_as", "Save As…"), !m_HostReadOnly, theme))
		{
			Capture();
			std::string error;
			if (!SaveDocument(m_Key, error, true)) SetStatus(error, true, false);
			else host.RefreshAssetCatalog(m_LoadedPath);
			ctx.ClosePopup(popupId);
		}
		Wui::AutoPopupSeparator(ctx, theme, 6.0f);
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.new"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.btn.new", "New Sequence"), !m_HostReadOnly, theme))
		{
			NewSequence(host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.open"), Wui::AutoPopupNextRow(ctx, itemH),
			Wui::Tr("panel.sequencer.btn.open", "Open Sequence…"), true, theme))
		{
			OpenSequencePicker(host);
			ctx.ClosePopup(popupId);
		}
		Wui::AutoPopupSeparator(ctx, theme, 6.0f);
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.bind"), Wui::AutoPopupNextRow(ctx, itemH),
			m_Dirty ? WorkbenchDraft::Text("Save and bind", "保存并绑定") : Wui::Tr("panel.sequencer.btn.bind", "Bind to Selected Entity"),
			hasScene && !m_HostReadOnly, theme))
		{
			BindToSceneEntity(host);
			ctx.ClosePopup(popupId);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("seq.more.spawn"), Wui::AutoPopupNextRow(ctx, itemH),
			m_Dirty ? WorkbenchDraft::Text("Save and spawn", "保存并放置") : Wui::Tr("panel.sequencer.btn.spawn", "Spawn Sequence Player"),
			hasScene && !m_HostReadOnly, theme))
		{
			SpawnPlayerInScene(host);
			ctx.ClosePopup(popupId);
		}
		if (m_Dirty && !m_LoadedPath.empty() && hasScene && !m_HostReadOnly)
		{
			if (Wui::MenuItem(ctx, Wui::HashId("seq.more.bind_saved"), Wui::AutoPopupNextRow(ctx, itemH),
				WorkbenchDraft::Text("Bind saved version", "绑定已保存版本"), true, theme))
			{
				BindToSceneEntity(host, true);
				ctx.ClosePopup(popupId);
			}
			if (Wui::MenuItem(ctx, Wui::HashId("seq.more.spawn_saved"), Wui::AutoPopupNextRow(ctx, itemH),
				WorkbenchDraft::Text("Spawn saved version", "放置已保存版本"), true, theme))
			{
				SpawnPlayerInScene(host, true);
				ctx.ClosePopup(popupId);
			}
		}
		if (HasLoadedSequence() && hasScene && !m_HostReadOnly)
		{
			Wui::AutoPopupSeparator(ctx, theme, 6.0f);
			const std::string ctrlLbl = m_YieldedToComponents
				? Wui::Tr("panel.sequencer.level_picker.reclaim", "Take Over Scene Playback")
				: Wui::Tr("panel.sequencer.level_picker.yield", "Pause Takeover (Let Components Play)");
			if (Wui::MenuItem(ctx, Wui::HashId("seq.more.control"), Wui::AutoPopupNextRow(ctx, itemH), ctrlLbl, true, theme))
			{
				if (m_YieldedToComponents)
					ReclaimEditControl(&host);
				else
				{
					SetEditorControlYielded(true);
					if (const Ref<Scene> scene = host.GetActiveScene())
						SequencerSystem::SetEditorControlScene(scene.get(), false);
				}
				ctx.ClosePopup(popupId);
			}
		}

		Wui::EndAutoPopup(ctx, popupId, theme, true, &anchorRect);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(popupId);
	}

	void SequencerPanel::DrawEditPopover(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme)
	{
		if (m_HostReadOnly)
			return;
		const Wui::WuiId popupId = Wui::HashId("seq.popup.edit");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginAutoPopup(ctx, popupId, m_EditPopoverPos, 336.0f, &panelRect, theme, 8.0f, 212.0f))
			return;

		EnsureValidSelection();
		if (m_SelectedKind == TrackKind::None)
		{
			Wui::EndAutoPopup(ctx, popupId, theme, true, nullptr);
			ctx.ClosePopup(popupId);
			return;
		}

		const float rowH = 24.0f;
		const float gap = 4.0f;
		const float maxT = std::max(0.1f, m_Sequence.Duration);
		const float labelW = 80.0f;
		Wui::WuiId nestedColorPopupId = 0;
		bool assetPopupActive = false;

		auto drawHeader = [&](const std::string& title)
		{
			const Wui::WuiRect headerRow = Wui::AutoPopupNextRow(ctx, 20.0f, gap);
			Wui::Label(ctx, { headerRow.X, headerRow.Y + 2.0f }, title, theme.Accent, theme.FontSizeSmall);
		};

		auto drawLabelledField = [&](const std::string& label, const std::string& tip = std::string()) -> Wui::WuiRect
		{
			const Wui::WuiRect row = Wui::AutoPopupNextRow(ctx, rowH, gap);
			const Wui::WuiRect labelRect { row.X, row.Y, labelW, rowH };
			Wui::Label(ctx, { labelRect.X, labelRect.Y + (rowH - theme.FontSizeSmall) * 0.5f },
				Wui::EllipsizeMiddleToWidth(ctx, label, labelW, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
			if (!tip.empty())
				Wui::Tooltip(ctx, labelRect, tip);
			return { row.X + labelW + gap, row.Y, std::max(100.0f, row.W - labelW - gap), rowH };
		};

		auto drawTargetField = [&](Wui::WuiId fieldId, std::string& targetName)
		{
			const Wui::WuiRect fieldArea = drawLabelledField(
				Wui::Tr("panel.sequencer.field.target", "Target"),
				Wui::Tr("panel.sequencer.field.target.tip", "Entity tag name bound by this track."));
			const std::string useLbl = Wui::Tr("panel.sequencer.btn.use_selected", "Sel");
			const float useW = MeasureButtonWidth(ctx, useLbl, theme, 52.0f, 18.0f);
			const float textW = std::max(80.0f, fieldArea.W - useW - gap);
			if (Wui::TextField(ctx, fieldId, { fieldArea.X, fieldArea.Y, textW, rowH }, targetName, theme))
				m_Dirty = m_Changed = true;
			if (ctx.Focus() == fieldId)
				ctx.SetTextInputActive(true);

			Entity sel = host.GetSelectedEntity();
			const bool hasSel = sel.IsValid() && sel.HasComponent<TagComponent>();
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.use_sel"), { fieldArea.X + textW + gap, fieldArea.Y, useW, rowH },
				useLbl, theme, hasSel, false,
				hasSel ? Wui::Tr("panel.sequencer.btn.use_selected.tip", "Assign the selected Hierarchy entity name to this track.")
					: Wui::Tr("panel.sequencer.btn.use_selected.disabled", "Select an entity in the Hierarchy first.")))
			{
				targetName = StringPool::Get().NameOf(sel.GetComponent<TagComponent>().Tag);
				m_Dirty = m_Changed = true;
			}
		};

		auto drawKeyNav = [&](size_t keyCount, float keyTime, auto onAddKey, auto onDeleteKey)
		{
			const Wui::WuiRect navRow = Wui::AutoPopupNextRow(ctx, rowH, gap);
			const float stepW = 26.0f;
			const std::string addLbl = Wui::Tr("panel.sequencer.btn.add_key", "+ Key");
			const float addW = MeasureButtonWidth(ctx, addLbl, theme, 56.0f, 18.0f);
			const float jumpW = MeasureButtonWidth(ctx, "->", theme, 34.0f, 16.0f);
			const float delW = 24.0f;
			const float infoW = std::max(48.0f, navRow.W - stepW * 2.0f - addW - jumpW - delW - gap * 5.0f);

			float cursorX = navRow.X;
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.kprev"), { cursorX, navRow.Y, stepW, rowH }, "<", theme,
				keyCount > 1 && m_SelectedKeyIdx > 0, false,
				Wui::Tr("panel.sequencer.btn.prev_key.tip", "Select previous keyframe on this track.")))
				--m_SelectedKeyIdx;
			cursorX += stepW + gap;

			const std::string keyText = keyCount == 0
				? Wui::Tr("panel.sequencer.inspector.no_keys", "No keys")
				: Wui::TrFormat("panel.sequencer.inspector.key_index", "Key {idx}/{total}",
					{ { "idx", std::to_string(m_SelectedKeyIdx + 1) }, { "total", std::to_string(keyCount) } });
			const Wui::WuiRect badgeRect { cursorX, navRow.Y, infoW, rowH };
			Wui::PanelBackground(ctx, badgeRect, theme.ContentBg, theme.Radius);
			const std::string fittedKeyText = Wui::EllipsizeMiddleToWidth(ctx, keyText, std::max(16.0f, infoW - 8.0f), theme.FontSizeSmall);
			const float keyTextW = ctx.MeasureTextWidth(fittedKeyText, theme.FontSizeSmall);
			Wui::Label(ctx, { badgeRect.X + std::max(4.0f, (infoW - keyTextW) * 0.5f), badgeRect.Y + (rowH - theme.FontSizeSmall) * 0.5f },
				fittedKeyText, theme.Text, theme.FontSizeSmall);
			cursorX += infoW + gap;

			if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.knext"), { cursorX, navRow.Y, stepW, rowH }, ">", theme,
				keyCount > 1 && m_SelectedKeyIdx + 1 < keyCount, false,
				Wui::Tr("panel.sequencer.btn.next_key.tip", "Select next keyframe on this track.")))
				++m_SelectedKeyIdx;
			cursorX += stepW + gap;

			if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.kadd"), { cursorX, navRow.Y, addW, rowH }, addLbl, theme, true, false,
				Wui::Tr("panel.sequencer.btn.add_key.tip", "Insert a new keyframe at the current playhead time.")))
				onAddKey();
			cursorX += addW + gap;

			if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.kjump"), { cursorX, navRow.Y, jumpW, rowH }, "->", theme, keyCount > 0, false,
				Wui::Tr("panel.sequencer.btn.jump_key.tip", "Jump playhead to this keyframe time.")))
				SetCurrentTime(keyTime, &host);
			cursorX += jumpW + gap;

			if (Wui::CollectionActionButton(ctx, Wui::HashId("seq.pop.kdel"), { cursorX, navRow.Y, delW, rowH }, "×",
				Wui::Tr("panel.sequencer.btn.delete_key.tip", "Delete this keyframe."), keyCount > 0, theme, true))
				onDeleteKey();
		};

		bool closeAfterAction = false;

		if (m_SelectedKind == TrackKind::Transform && m_SelectedTrackIdx < m_Sequence.TransformTracks.size())
		{
			auto& tr = m_Sequence.TransformTracks[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.transform", "Transform Track"));
			drawTargetField(MakeSeqId("seq.pop.tr.name", m_SelectedTrackIdx), tr.TargetEntityName);

			bool deletedKey = false;
			const float selKeyT = (!tr.Keys.empty() && m_SelectedKeyIdx < tr.Keys.size()) ? tr.Keys[m_SelectedKeyIdx].Time : m_CurrentTime;
			drawKeyNav(tr.Keys.size(), selKeyT,
				[&]()
				{
					glm::vec3 loc(0.0f), rot(0.0f), scl(1.0f);
					if (!tr.Keys.empty())
					{
						loc = tr.Keys.back().Location;
						rot = tr.Keys.back().RotationEulerDeg;
						scl = tr.Keys.back().Scale;
					}
					Entity sel = host.GetSelectedEntity();
					if (sel.IsValid() && sel.HasComponent<TransformComponent>())
					{
						const auto& tc = sel.GetComponent<TransformComponent>();
						loc = tc.Location;
						rot = glm::degrees(glm::eulerAngles(tc.Rotation));
						scl = tc.Scale;
					}
					tr.Keys.push_back({ m_CurrentTime, loc, rot, scl });
					m_SelectedKeyIdx = tr.Keys.size() - 1;
					SortKeysPreservingIndex(tr.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				},
				[&]()
				{
					if (m_SelectedKeyIdx < tr.Keys.size())
					{
						tr.Keys.erase(tr.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
						if (m_SelectedKeyIdx >= tr.Keys.size() && !tr.Keys.empty()) m_SelectedKeyIdx = tr.Keys.size() - 1;
						m_Dirty = m_Changed = true;
						deletedKey = true;
					}
				});

			if (!deletedKey && m_SelectedKeyIdx < tr.Keys.size())
			{
				auto& key = tr.Keys[m_SelectedKeyIdx];
				float timeVal = key.Time;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.tr.t", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
				{
					key.Time = std::clamp(timeVal, 0.0f, maxT);
					SortKeysPreservingIndex(tr.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 posVal = key.Location;
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.tr.p", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.position", "Position (m)")), posVal, 0.05f, -1000.0f, 1000.0f, theme, 0))
				{
					key.Location = posVal;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 rotVal = key.RotationEulerDeg;
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.tr.r", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.rotation", "Rotation (°)")), rotVal, 0.5f, -360.0f, 360.0f, theme, 0))
				{
					key.RotationEulerDeg = rotVal;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 sclVal = key.Scale;
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.tr.s", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.scale", "Scale")), sclVal, 0.02f, 0.001f, 100.0f, theme, 0))
				{
					key.Scale = sclVal;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}

				Entity sel = host.GetSelectedEntity();
				const bool canCapture = sel.IsValid() && sel.HasComponent<TransformComponent>();
				if (Wui::ButtonEx(ctx, Wui::HashId("seq.pop.tr.cap"), Wui::AutoPopupNextRow(ctx, rowH, gap),
					Wui::Tr("panel.sequencer.btn.capture_selected", "Capture Selected Transform"), theme, canCapture, false,
					canCapture ? Wui::Tr("panel.sequencer.btn.capture_selected.tip", "Copy live transform from selected entity into this keyframe.")
						: Wui::Tr("panel.sequencer.btn.capture_selected.disabled", "Select an entity with TransformComponent first.")))
				{
					const auto& tc = sel.GetComponent<TransformComponent>();
					key.Location = tc.Location;
					key.RotationEulerDeg = glm::degrees(glm::eulerAngles(tc.Rotation));
					key.Scale = tc.Scale;
					m_Dirty = m_Changed = true;
				}
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.tr.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_track", "Delete Track"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track and all of its keyframes."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}
		else if (m_SelectedKind == TrackKind::Morph && m_SelectedTrackIdx < m_Sequence.MorphTracks.size())
		{
			auto& mr = m_Sequence.MorphTracks[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.morph", "Morph Target Track"));
			drawTargetField(MakeSeqId("seq.pop.mr.name", m_SelectedTrackIdx), mr.TargetEntityName);

			int64_t slotVal = static_cast<int64_t>(mr.ChannelSlot);
			if (Wui::DragInt(ctx, MakeSeqId("seq.pop.mr.slot", m_SelectedTrackIdx),
				drawLabelledField(Wui::Tr("panel.sequencer.field.morph_slot", "Channel Slot")), slotVal, 0, 7, theme))
			{
				mr.ChannelSlot = static_cast<uint32_t>(std::clamp<int64_t>(slotVal, 0, 7));
				m_Dirty = m_Changed = true;
			}

			bool deletedKey = false;
			const float selKeyT = (!mr.Keys.empty() && m_SelectedKeyIdx < mr.Keys.size()) ? mr.Keys[m_SelectedKeyIdx].Time : m_CurrentTime;
			drawKeyNav(mr.Keys.size(), selKeyT,
				[&]()
				{
					const float prevW = mr.Keys.empty() ? 1.0f : mr.Keys.back().Weight;
					mr.Keys.push_back({ m_CurrentTime, prevW });
					m_SelectedKeyIdx = mr.Keys.size() - 1;
					SortKeysPreservingIndex(mr.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				},
				[&]()
				{
					if (m_SelectedKeyIdx < mr.Keys.size())
					{
						mr.Keys.erase(mr.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
						if (m_SelectedKeyIdx >= mr.Keys.size() && !mr.Keys.empty()) m_SelectedKeyIdx = mr.Keys.size() - 1;
						m_Dirty = m_Changed = true;
						deletedKey = true;
					}
				});

			if (!deletedKey && m_SelectedKeyIdx < mr.Keys.size())
			{
				auto& key = mr.Keys[m_SelectedKeyIdx];
				float timeVal = key.Time;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.mr.t", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
				{
					key.Time = std::clamp(timeVal, 0.0f, maxT);
					SortKeysPreservingIndex(mr.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				float weightVal = key.Weight;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.mr.w", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.weight", "Weight")), weightVal, 0.02f, 0.0f, 1.0f, theme))
				{
					key.Weight = std::clamp(weightVal, 0.0f, 1.0f);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.mr.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_track", "Delete Track"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}

		else if (m_SelectedKind == TrackKind::ClipSpan && m_SelectedTrackIdx < m_Sequence.AnimationSpans.size())
		{
			auto& cl = m_Sequence.AnimationSpans[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.clip", "Animation Clip Span"));
			drawTargetField(MakeSeqId("seq.pop.cl.name", m_SelectedTrackIdx), cl.TargetEntityName);

			{
				const std::string label = Wui::Tr("panel.sequencer.field.clip", "Clip (.wclip)");
				const Wui::WuiRect fieldArea = drawLabelledField(label);
				Editor::AssetFieldOptions options;
				options.Extensions = ".wclip";
				options.Owner = "seq.pop.cl.path/" + m_LoadedPath + "/" + std::to_string(m_SelectedTrackIdx)
					+ "/" + cl.TargetEntityName + "/" + std::to_string(cl.StartTime) + "/" + std::to_string(cl.EndTime);
				const Wui::WuiId clipId = Wui::HashId(options.Owner.c_str());
				const Wui::WuiId childId = Editor::AssetFieldPopupId(clipId);
				assetPopupActive = ctx.IsPopupOpen(childId);
				if (Editor::AssetReferenceField(ctx, clipId, fieldArea, label, cl.ClipPath, options, host))
				{
					m_Dirty = m_Changed = true;
					if (!m_YieldedToComponents)
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				// A dismissal or selection also belongs to the child on its closing frame.
				assetPopupActive = assetPopupActive || ctx.IsPopupOpen(childId);
			}

			float startVal = cl.StartTime;
			if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.cl.s", m_SelectedTrackIdx),
				drawLabelledField(Wui::Tr("panel.sequencer.field.start", "Start (s)")), startVal, 0.05f, 0.0f, maxT, theme))
			{
				SequencerTimeline::ResizeClipSpanStart(cl, startVal, maxT);
				m_Dirty = m_Changed = true;
			}
			float endVal = cl.EndTime;
			if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.cl.e", m_SelectedTrackIdx),
				drawLabelledField(Wui::Tr("panel.sequencer.field.end", "End (s)")), endVal, 0.05f, 0.05f, maxT, theme))
			{
				SequencerTimeline::ResizeClipSpanEnd(cl, endVal, maxT);
				m_Dirty = m_Changed = true;
			}
			float speedVal = cl.PlaybackSpeed;
			if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.cl.spd", m_SelectedTrackIdx),
				drawLabelledField(Wui::Tr("panel.sequencer.field.speed", "Speed (x)")), speedVal, 0.05f, 0.1f, 10.0f, theme))
			{
				cl.PlaybackSpeed = std::clamp(speedVal, 0.1f, 10.0f);
				m_Dirty = m_Changed = true;
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.cl.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_span", "Delete Clip Span"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_span.tip", "Remove this animation clip span."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}
		else if (m_SelectedKind == TrackKind::Camera && m_SelectedTrackIdx < m_Sequence.CameraTracks.size())
		{
			auto& cm = m_Sequence.CameraTracks[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.camera", "Camera FOV Track"));
			drawTargetField(MakeSeqId("seq.pop.cm.name", m_SelectedTrackIdx), cm.TargetEntityName);

			bool deletedKey = false;
			const float selKeyT = (!cm.Keys.empty() && m_SelectedKeyIdx < cm.Keys.size()) ? cm.Keys[m_SelectedKeyIdx].Time : m_CurrentTime;
			drawKeyNav(cm.Keys.size(), selKeyT,
				[&]()
				{
					const float fov = cm.Keys.empty() ? 45.0f : cm.Keys.back().FovDeg;
					cm.Keys.push_back({ m_CurrentTime, fov });
					m_SelectedKeyIdx = cm.Keys.size() - 1;
					SortKeysPreservingIndex(cm.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				},
				[&]()
				{
					if (m_SelectedKeyIdx < cm.Keys.size())
					{
						cm.Keys.erase(cm.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
						if (m_SelectedKeyIdx >= cm.Keys.size() && !cm.Keys.empty()) m_SelectedKeyIdx = cm.Keys.size() - 1;
						m_Dirty = m_Changed = true;
						deletedKey = true;
					}
				});

			if (!deletedKey && m_SelectedKeyIdx < cm.Keys.size())
			{
				auto& key = cm.Keys[m_SelectedKeyIdx];
				float timeVal = key.Time;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.cm.t", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
				{
					key.Time = std::clamp(timeVal, 0.0f, maxT);
					SortKeysPreservingIndex(cm.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				float fovVal = key.FovDeg;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.cm.fov", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.fov", "FOV (°)")), fovVal, 0.5f, 10.0f, 150.0f, theme))
				{
					key.FovDeg = std::clamp(fovVal, 10.0f, 150.0f);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.cm.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_track", "Delete Track"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}
		else if (m_SelectedKind == TrackKind::Light && m_SelectedTrackIdx < m_Sequence.LightTracks.size())
		{
			auto& lt = m_Sequence.LightTracks[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.light", "Light Track"));
			drawTargetField(MakeSeqId("seq.pop.lt.name", m_SelectedTrackIdx), lt.TargetEntityName);

			bool deletedKey = false;
			const float selKeyT = (!lt.Keys.empty() && m_SelectedKeyIdx < lt.Keys.size()) ? lt.Keys[m_SelectedKeyIdx].Time : m_CurrentTime;
			drawKeyNav(lt.Keys.size(), selKeyT,
				[&]()
				{
					const float inten = lt.Keys.empty() ? 15.0f : lt.Keys.back().Intensity;
					const glm::vec3 col = lt.Keys.empty() ? glm::vec3(1.0f) : lt.Keys.back().Color;
					lt.Keys.push_back({ m_CurrentTime, inten, col });
					m_SelectedKeyIdx = lt.Keys.size() - 1;
					SortKeysPreservingIndex(lt.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				},
				[&]()
				{
					if (m_SelectedKeyIdx < lt.Keys.size())
					{
						lt.Keys.erase(lt.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
						if (m_SelectedKeyIdx >= lt.Keys.size() && !lt.Keys.empty()) m_SelectedKeyIdx = lt.Keys.size() - 1;
						m_Dirty = m_Changed = true;
						deletedKey = true;
					}
				});

			if (!deletedKey && m_SelectedKeyIdx < lt.Keys.size())
			{
				auto& key = lt.Keys[m_SelectedKeyIdx];
				float timeVal = key.Time;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.lt.t", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
				{
					key.Time = std::clamp(timeVal, 0.0f, maxT);
					SortKeysPreservingIndex(lt.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				float intVal = key.Intensity;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.lt.int", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.intensity", "Intensity")), intVal, 0.2f, 0.0f, 1000.0f, theme))
				{
					key.Intensity = std::max(0.0f, intVal);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec4 rgba(key.Color, 1.0f);
				nestedColorPopupId = MakeSeqId("seq.pop.lt.col", m_SelectedTrackIdx, m_SelectedKeyIdx);
				if (Wui::ColorField(ctx, nestedColorPopupId,
					drawLabelledField(Wui::Tr("panel.sequencer.field.color", "Color (RGB)")), rgba, theme))
				{
					key.Color = glm::clamp(glm::vec3(rgba), glm::vec3(0.0f), glm::vec3(1.0f));
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.lt.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_track", "Delete Track"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}
		else if (m_SelectedKind == TrackKind::Event && m_SelectedTrackIdx < m_Sequence.Events.size())
		{
			auto& ev = m_Sequence.Events[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.event", "Event Cue"));

			float timeVal = ev.Time;
			if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.ev.t", m_SelectedTrackIdx),
				drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
			{
				ev.Time = std::clamp(timeVal, 0.0f, maxT);
				m_Dirty = m_Changed = true;
			}
			const Wui::WuiId evNameId = MakeSeqId("seq.pop.ev.name", m_SelectedTrackIdx);
			if (Wui::TextField(ctx, evNameId, drawLabelledField(Wui::Tr("panel.sequencer.field.event_name", "Event Name")), ev.EventName, theme))
				m_Dirty = m_Changed = true;
			if (ctx.Focus() == evNameId)
				ctx.SetTextInputActive(true);

			const Wui::WuiId evPayloadId = MakeSeqId("seq.pop.ev.load", m_SelectedTrackIdx);
			if (Wui::TextField(ctx, evPayloadId, drawLabelledField(Wui::Tr("panel.sequencer.field.payload", "Payload")), ev.Payload, theme))
				m_Dirty = m_Changed = true;
			if (ctx.Focus() == evPayloadId)
				ctx.SetTextInputActive(true);

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.ev.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_event", "Delete Event"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_event.tip", "Remove this event cue."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}
		else if (m_SelectedKind == TrackKind::BonePose && m_SelectedTrackIdx < m_Sequence.BonePoseTracks.size())
		{
			auto& bt = m_Sequence.BonePoseTracks[m_SelectedTrackIdx];
			drawHeader(Wui::Tr("panel.sequencer.kind.bone_pose", "Bone Pose Track"));
			drawTargetField(MakeSeqId("seq.pop.bp.name", m_SelectedTrackIdx), bt.TargetEntityName);

			const Wui::WuiId bpBoneId = MakeSeqId("seq.pop.bp.bone", m_SelectedTrackIdx);
			if (Wui::TextField(ctx, bpBoneId,
				drawLabelledField(Wui::Tr("panel.sequencer.field.bone", "Bone"),
					Wui::Tr("panel.sequencer.field.bone.tip", "Skeleton bone name overridden by this track.")),
				bt.BoneName, theme))
			{
				m_Dirty = m_Changed = true;
			}
			if (ctx.Focus() == bpBoneId)
				ctx.SetTextInputActive(true);

			bool deletedKey = false;
			const float selKeyT = (!bt.Keys.empty() && m_SelectedKeyIdx < bt.Keys.size()) ? bt.Keys[m_SelectedKeyIdx].Time : m_CurrentTime;
			drawKeyNav(bt.Keys.size(), selKeyT,
				[&]()
				{
					SeqBonePoseKey nextKey;
					nextKey.Time = m_CurrentTime;
					if (!bt.Keys.empty())
					{
						nextKey.LocalTranslation = bt.Keys.back().LocalTranslation;
						nextKey.LocalRotation = SafeNormalizeBoneQuat(bt.Keys.back().LocalRotation);
						nextKey.LocalScale = bt.Keys.back().LocalScale;
					}
					bt.Keys.push_back(nextKey);
					m_SelectedKeyIdx = bt.Keys.size() - 1;
					SortKeysPreservingIndex(bt.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				},
				[&]()
				{
					if (m_SelectedKeyIdx < bt.Keys.size())
					{
						bt.Keys.erase(bt.Keys.begin() + static_cast<std::ptrdiff_t>(m_SelectedKeyIdx));
						if (m_SelectedKeyIdx >= bt.Keys.size() && !bt.Keys.empty()) m_SelectedKeyIdx = bt.Keys.size() - 1;
						m_Dirty = m_Changed = true;
						deletedKey = true;
					}
				});

			if (!deletedKey && m_SelectedKeyIdx < bt.Keys.size())
			{
				auto& key = bt.Keys[m_SelectedKeyIdx];
				float timeVal = key.Time;
				if (Wui::DragFloat(ctx, MakeSeqId("seq.pop.bp.t", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.time", "Time (s)")), timeVal, 0.05f, 0.0f, maxT, theme))
				{
					key.Time = std::clamp(timeVal, 0.0f, maxT);
					SortKeysPreservingIndex(bt.Keys, m_SelectedKeyIdx);
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 posVal = key.LocalTranslation;
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.bp.p", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.position", "Position (m)")), posVal, 0.01f, -1000.0f, 1000.0f, theme, 0))
				{
					key.LocalTranslation = posVal;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 rotVal = glm::degrees(glm::eulerAngles(SafeNormalizeBoneQuat(key.LocalRotation)));
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.bp.r", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.rotation", "Rotation (°)")), rotVal, 0.5f, -360.0f, 360.0f, theme, 0))
				{
					key.LocalRotation = SafeNormalizeBoneQuat(glm::quat(glm::radians(rotVal)));
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
				glm::vec3 sclVal = key.LocalScale;
				if (Wui::Vec3Field(ctx, MakeSeqId("seq.pop.bp.s", m_SelectedTrackIdx, m_SelectedKeyIdx),
					drawLabelledField(Wui::Tr("panel.sequencer.field.scale", "Scale")), sclVal, 0.02f, 0.001f, 100.0f, theme, 0))
				{
					key.LocalScale = sclVal;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
			}

			if (Wui::ActionButton(ctx, MakeSeqId("seq.pop.bp.del", m_SelectedTrackIdx), Wui::AutoPopupNextRow(ctx, rowH, 0.0f),
				Wui::Tr("panel.sequencer.btn.delete_track", "Delete Track"), theme, true,
				Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track."), true))
			{
				DeleteSelectedKeyOrItem(true);
				closeAfterAction = true;
			}
		}

		const Wui::WuiRect finalRect = Wui::EndAutoPopup(ctx, popupId, theme, false, nullptr);
		const bool nestedOpen = assetPopupActive || (nestedColorPopupId != 0 && ctx.IsPopupOpen(nestedColorPopupId));
		if (closeAfterAction || (!nestedOpen && ctx.WasKeyPressed(KeyCodes::Escape)))
			ctx.ClosePopup(popupId);
		else if (!nestedOpen)
			ctx.ClosePopupsOnOutsideClick({ popupId }, finalRect);
	}

	void SequencerPanel::DrawTimelineContextMenu(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme)
	{
		if (m_HostReadOnly)
			return;
		const Wui::WuiId menuId = Wui::HashId("seq.popup.ctx");
		Wui::WuiRect panelRect {};
		if (!Wui::BeginContextMenu(ctx, menuId, m_ContextMenuPos, 188.0f, m_ContextHasKey ? 6u : 4u, &panelRect, theme))
			return;

		const float itemH = 22.0f;

		if (m_ContextHasKey)
		{
			if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.editkey"), Wui::ContextMenuNextItem(ctx, itemH),
				Wui::Tr("panel.sequencer.ctx.edit_key", "Edit Keyframe…"), theme, true))
			{
				OpenEditPopover(ctx, m_ContextMenuPos, m_ContextKind, m_ContextTrackIdx, m_ContextKeyIdx);
				ctx.ClosePopup(menuId);
			}

			float keyTime = m_CurrentTime;
			if (m_ContextKind == TrackKind::Transform && m_ContextTrackIdx < m_Sequence.TransformTracks.size() && m_ContextKeyIdx < m_Sequence.TransformTracks[m_ContextTrackIdx].Keys.size())
				keyTime = m_Sequence.TransformTracks[m_ContextTrackIdx].Keys[m_ContextKeyIdx].Time;
			else if (m_ContextKind == TrackKind::Morph && m_ContextTrackIdx < m_Sequence.MorphTracks.size() && m_ContextKeyIdx < m_Sequence.MorphTracks[m_ContextTrackIdx].Keys.size())
				keyTime = m_Sequence.MorphTracks[m_ContextTrackIdx].Keys[m_ContextKeyIdx].Time;
			else if (m_ContextKind == TrackKind::Camera && m_ContextTrackIdx < m_Sequence.CameraTracks.size() && m_ContextKeyIdx < m_Sequence.CameraTracks[m_ContextTrackIdx].Keys.size())
				keyTime = m_Sequence.CameraTracks[m_ContextTrackIdx].Keys[m_ContextKeyIdx].Time;
			else if (m_ContextKind == TrackKind::Light && m_ContextTrackIdx < m_Sequence.LightTracks.size() && m_ContextKeyIdx < m_Sequence.LightTracks[m_ContextTrackIdx].Keys.size())
				keyTime = m_Sequence.LightTracks[m_ContextTrackIdx].Keys[m_ContextKeyIdx].Time;
			else if (m_ContextKind == TrackKind::Event && m_ContextTrackIdx < m_Sequence.Events.size())
				keyTime = m_Sequence.Events[m_ContextTrackIdx].Time;
			else if (m_ContextKind == TrackKind::BonePose && m_ContextTrackIdx < m_Sequence.BonePoseTracks.size() && m_ContextKeyIdx < m_Sequence.BonePoseTracks[m_ContextTrackIdx].Keys.size())
				keyTime = m_Sequence.BonePoseTracks[m_ContextTrackIdx].Keys[m_ContextKeyIdx].Time;

			if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.jumpkey"), Wui::ContextMenuNextItem(ctx, itemH),
				Wui::Tr("panel.sequencer.ctx.jump_key", "Jump Playhead Here"), theme, true))
			{
				SetCurrentTime(keyTime, &host);
				ctx.ClosePopup(menuId);
			}
			if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.delkey"), Wui::ContextMenuNextItem(ctx, itemH),
				Wui::Tr("panel.sequencer.ctx.delete_key", "Delete Keyframe (Del)"), theme, true))
			{
				m_SelectedKind = m_ContextKind;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = m_ContextKeyIdx;
				DeleteSelectedKeyOrItem(false);
				ctx.ClosePopup(menuId);
			}
			Wui::ContextMenuSeparator(ctx, Wui::ContextMenuNextItem(ctx, 6.0f), theme);
		}

		if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.edittrk"), Wui::ContextMenuNextItem(ctx, itemH),
			Wui::Tr("panel.sequencer.ctx.edit_track", "Edit Properties…"), theme, m_ContextKind != TrackKind::None))
		{
			OpenEditPopover(ctx, m_ContextMenuPos, m_ContextKind, m_ContextTrackIdx, m_ContextKeyIdx);
			ctx.ClosePopup(menuId);
		}

		const bool canInsertKey = m_ContextKind == TrackKind::Transform || m_ContextKind == TrackKind::Morph
			|| m_ContextKind == TrackKind::Camera || m_ContextKind == TrackKind::Light
			|| m_ContextKind == TrackKind::BonePose;
		if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.addkey"), Wui::ContextMenuNextItem(ctx, itemH),
			Wui::Tr("panel.sequencer.ctx.insert_key", "Insert Key at Playhead"), theme, canInsertKey))
		{
			if (m_ContextKind == TrackKind::Transform && m_ContextTrackIdx < m_Sequence.TransformTracks.size())
			{
				auto& tr = m_Sequence.TransformTracks[m_ContextTrackIdx];
				glm::vec3 loc(0.0f), rot(0.0f), scl(1.0f);
				if (!tr.Keys.empty()) { loc = tr.Keys.back().Location; rot = tr.Keys.back().RotationEulerDeg; scl = tr.Keys.back().Scale; }
				tr.Keys.push_back({ m_CurrentTime, loc, rot, scl });
				m_SelectedKind = TrackKind::Transform;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = tr.Keys.size() - 1;
				SortKeysPreservingIndex(tr.Keys, m_SelectedKeyIdx);
				m_Dirty = m_Changed = true;
			}
			else if (m_ContextKind == TrackKind::Morph && m_ContextTrackIdx < m_Sequence.MorphTracks.size())
			{
				auto& mr = m_Sequence.MorphTracks[m_ContextTrackIdx];
				mr.Keys.push_back({ m_CurrentTime, mr.Keys.empty() ? 1.0f : mr.Keys.back().Weight });
				m_SelectedKind = TrackKind::Morph;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = mr.Keys.size() - 1;
				SortKeysPreservingIndex(mr.Keys, m_SelectedKeyIdx);
				m_Dirty = m_Changed = true;
			}
			else if (m_ContextKind == TrackKind::Camera && m_ContextTrackIdx < m_Sequence.CameraTracks.size())
			{
				auto& cm = m_Sequence.CameraTracks[m_ContextTrackIdx];
				cm.Keys.push_back({ m_CurrentTime, cm.Keys.empty() ? 45.0f : cm.Keys.back().FovDeg });
				m_SelectedKind = TrackKind::Camera;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = cm.Keys.size() - 1;
				SortKeysPreservingIndex(cm.Keys, m_SelectedKeyIdx);
				m_Dirty = m_Changed = true;
			}
			else if (m_ContextKind == TrackKind::Light && m_ContextTrackIdx < m_Sequence.LightTracks.size())
			{
				auto& lt = m_Sequence.LightTracks[m_ContextTrackIdx];
				lt.Keys.push_back({ m_CurrentTime, lt.Keys.empty() ? 15.0f : lt.Keys.back().Intensity, lt.Keys.empty() ? glm::vec3(1.0f) : lt.Keys.back().Color });
				m_SelectedKind = TrackKind::Light;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = lt.Keys.size() - 1;
				SortKeysPreservingIndex(lt.Keys, m_SelectedKeyIdx);
				m_Dirty = m_Changed = true;
			}
			else if (m_ContextKind == TrackKind::BonePose && m_ContextTrackIdx < m_Sequence.BonePoseTracks.size())
			{
				auto& bt = m_Sequence.BonePoseTracks[m_ContextTrackIdx];
				SeqBonePoseKey nextKey;
				nextKey.Time = m_CurrentTime;
				if (!bt.Keys.empty())
				{
					nextKey.LocalTranslation = bt.Keys.back().LocalTranslation;
					nextKey.LocalRotation = SafeNormalizeBoneQuat(bt.Keys.back().LocalRotation);
					nextKey.LocalScale = bt.Keys.back().LocalScale;
				}
				bt.Keys.push_back(nextKey);
				m_SelectedKind = TrackKind::BonePose;
				m_SelectedTrackIdx = m_ContextTrackIdx;
				m_SelectedKeyIdx = bt.Keys.size() - 1;
				SortKeysPreservingIndex(bt.Keys, m_SelectedKeyIdx);
				m_Dirty = m_Changed = true;
			}
			ctx.ClosePopup(menuId);
		}

		if (Wui::ContextMenuItem(ctx, Wui::HashId("seq.ctx.deltrk"), Wui::ContextMenuNextItem(ctx, itemH),
			Wui::Tr("panel.sequencer.ctx.delete_track", "Delete Track"), theme, m_ContextKind != TrackKind::None))
		{
			m_SelectedKind = m_ContextKind;
			m_SelectedTrackIdx = m_ContextTrackIdx;
			DeleteSelectedKeyOrItem(true);
			ctx.ClosePopup(menuId);
		}

		Wui::EndContextMenu(ctx, menuId, panelRect, theme);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(menuId);
	}

	void SequencerPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg, 0.0f);

		const bool isReadOnly = host.IsReadOnlyMode();
		m_HostReadOnly = isReadOnly;

		if ((ctx.PanelId().empty() || ctx.PanelId() == Id()) && !s_PendingOpenPath.empty())
		{
			const std::string pending = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(pending);
		}

		EnsureValidSelection();

		ctx.SetEditBinding(Wui::HashId(m_Key.c_str()), 0);
		Entity curSel = host.GetSelectedEntity();
		if (curSel != m_LastObservedSelectedEntity)
		{
			m_LastObservedSelectedEntity = curSel;
			if (curSel.IsValid() && curSel.HasComponent<TagComponent>())
			{
				const std::string selName = StringPool::Get().NameOf(curSel.GetComponent<TagComponent>().Tag);
				SelectTrackForEntity(selName);
			}
		}

	s_ActiveInstance = this;
		if (!isReadOnly && !ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().BlocksShortcuts()
			&& ctx.IsHovered(rect) && ctx.WasKeyPressed(KeyCodes::K))
		{
			if (curSel.IsValid() && curSel.HasComponent<TransformComponent>())
				RecordPoseKeyForEntity(curSel, -1.0f, &host);
		}

		const float pad = 4.0f;
		const float gap = 4.0f;
		const float btnH = 22.0f;
		const float toolbarH = 28.0f;
		const float innerW = std::max(160.0f, rect.W - pad * 2.0f);
		float cursorY = rect.Y + pad;

		const float maxT = std::max(0.1f, m_Sequence.Duration);
		SequencerTimeline::NormalizeViewRange(maxT, m_ViewStart, m_ViewEnd);

		if (isReadOnly)
		{
			m_Playing = false;
			m_HasPlayTick = false;
			m_PendingEvaluateOnLoad = false;
			m_DraggingKey = false;
			m_ClipDragMode = ClipDragMode::None;
			m_ScrubbingRuler = false;
		}
		else
		{
			if (const Ref<Scene> scene = host.GetActiveScene())
				SequencerSystem::SetEditorControlScene(scene.get(), ShouldControlEditScene());

			if (m_PendingEvaluateOnLoad)
			{
				m_PendingEvaluateOnLoad = false;
				if (HasLoadedSequence() && !m_YieldedToComponents)
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, false);
			}

			if (m_Playing)
			{
				const auto now = std::chrono::steady_clock::now();
				float deltaSec = 1.0f / 60.0f;
				if (m_HasPlayTick)
					deltaSec = std::clamp(std::chrono::duration<float>(now - m_LastPlayTick).count(), 0.0f, 0.05f);
				m_LastPlayTick = now;
				m_HasPlayTick = true;

				const float prev = m_CurrentTime;
				float next = m_CurrentTime + deltaSec * std::max(0.0f, m_PlaybackSpeed);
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
		}

		const Wui::WuiRect toolbarRect { rect.X + pad, cursorY, innerW, toolbarH };
		Wui::PanelBackground(ctx, toolbarRect, theme.PanelHeader, theme.Radius);
		Wui::HighlightOutline(ctx, toolbarRect, theme.Border, theme.Radius, 1.0f);

		const float btnY = toolbarRect.Y + 3.0f;
		const float playBtnW = std::max(
			MeasureButtonWidth(ctx, "▶", theme, 26.0f, 16.0f),
			MeasureButtonWidth(ctx, "||", theme, 26.0f, 16.0f));
		const float stopBtnW = MeasureButtonWidth(ctx, "■", theme, 26.0f, 16.0f);
		const float stepBackBtnW = MeasureButtonWidth(ctx, "<|", theme, 28.0f, 16.0f);
		const float stepFwdBtnW = MeasureButtonWidth(ctx, "|>", theme, 28.0f, 16.0f);
		const float transportGap = 2.0f;
		const float transportW = playBtnW + transportGap + stopBtnW + transportGap + stepBackBtnW + transportGap + stepFwdBtnW;

		const uint32_t currFrame = static_cast<uint32_t>(std::round(m_CurrentTime * std::max(1.0f, m_Sequence.FrameRate)));
		const uint32_t maxFrames = static_cast<uint32_t>(std::ceil(maxT * std::max(1.0f, m_Sequence.FrameRate)));
		const std::string maxTimeStr = FormatFloat(maxT);
		const std::string maxTimeShortStr = FormatFloat(maxT, 1);
		const std::string fullTimeMask(std::max<size_t>(4, maxTimeStr.size()), '8');
		const std::string shortTimeMask(std::max<size_t>(3, maxTimeShortStr.size()), '8');
		const std::string frameMask(std::max<size_t>(2, std::to_string(maxFrames).size()), '8');
		const std::string fullReadoutMask = fullTimeMask + "/" + fullTimeMask + "s · F" + frameMask;
		const std::string shortReadoutMask = shortTimeMask + "/" + shortTimeMask + "s";
		const std::string fullReadout = FormatFloat(m_CurrentTime) + "/" + maxTimeStr + "s · F" + std::to_string(currFrame);
		const std::string shortReadout = FormatFloat(m_CurrentTime, 1) + "/" + maxTimeShortStr + "s";
		const float fullReadoutW = Snap4(ctx.MeasureTextWidth(fullReadoutMask, theme.FontSizeSmall) + 8.0f);
		const float shortReadoutW = Snap4(ctx.MeasureTextWidth(shortReadoutMask, theme.FontSizeSmall) + 6.0f);

		const std::string addTrackFullLbl = Wui::Tr("panel.sequencer.btn.add_track_short", "+ Track");
		const std::string addTrackCompactLbl = Wui::Tr("panel.sequencer.btn.add_track_icon", "+Trk");
		const std::string autoOnLbl = Wui::Tr("panel.sequencer.btn.autokey_on", "● Auto");
		const std::string autoOffLbl = Wui::Tr("panel.sequencer.btn.autokey_off", "○ Auto");
		const std::string autoFullLbl = m_AutoKey ? autoOnLbl : autoOffLbl;
		const std::string autoCompactLbl = m_AutoKey ? "●" : "○";
		const std::string keyLbl = Wui::Tr("panel.sequencer.btn.key_short", "+K");

		const float addTrkFullW = MeasureButtonWidth(ctx, addTrackFullLbl, theme, 58.0f, 18.0f);
		const float addTrkCompactW = MeasureButtonWidth(ctx, addTrackCompactLbl, theme, 44.0f, 16.0f);
		const float autoFullW = std::max(
			MeasureButtonWidth(ctx, autoOnLbl, theme, 58.0f, 18.0f),
			MeasureButtonWidth(ctx, autoOffLbl, theme, 58.0f, 18.0f));
		const float autoCompactW = std::max(
			MeasureButtonWidth(ctx, "●", theme, 28.0f, 16.0f),
			MeasureButtonWidth(ctx, "○", theme, 28.0f, 16.0f));
		const float keyBtnW = MeasureButtonWidth(ctx, keyLbl, theme, 34.0f, 16.0f);

		const float fullTrackActionsW = addTrkFullW + gap + autoFullW + gap + keyBtnW;
		const float compactTrackActionsW = addTrkCompactW + gap + autoCompactW + gap + keyBtnW;

		const std::string settingsLbl = Wui::Tr("panel.sequencer.btn.settings", "Set");
		const std::string saveDirtyLbl = Wui::Tr("panel.sequencer.btn.save_dirty", "Save •");
		const std::string savedLbl = Wui::Tr("panel.sequencer.btn.saved", "Saved");
		const std::string saveLbl = m_Dirty ? saveDirtyLbl : savedLbl;
		const std::string moreLbl = Wui::Tr("panel.sequencer.btn.more", "More ▼");

		const std::string seqPickerBase = !m_LoadedPath.empty()
			? (!m_Sequence.Name.empty() ? m_Sequence.Name : std::filesystem::path(m_LoadedPath).stem().string())
			: (m_Sequence.TotalTrackCount() > 0 && !m_Sequence.Name.empty()
				? m_Sequence.Name
				: Wui::Tr("panel.sequencer.btn.level_seq_empty", "Level Seq"));
		const std::string seqPickerFullLbl = seqPickerBase + " ▼";
		const float seqPickerFullW = std::clamp(MeasureButtonWidth(ctx, seqPickerFullLbl, theme, 92.0f, 18.0f), 92.0f, 188.0f);
		const float seqPickerCompactW = 76.0f;

		const float settingsW = MeasureButtonWidth(ctx, settingsLbl, theme, 42.0f, 18.0f);
		const float saveW = std::max(
			MeasureButtonWidth(ctx, saveDirtyLbl, theme, 52.0f, 18.0f),
			MeasureButtonWidth(ctx, savedLbl, theme, 52.0f, 18.0f));
		const float moreW = MeasureButtonWidth(ctx, moreLbl, theme, 56.0f, 18.0f);
		const float rightClusterW = settingsW + gap + saveW + gap + moreW;

		const SequencerTimeline::ToolbarLayoutPlan layoutPlan = SequencerTimeline::ComputeToolbarLayout(
			toolbarRect.X, toolbarRect.W, 4.0f, gap,
			seqPickerFullW, seqPickerCompactW, transportW,
			fullReadoutW, shortReadoutW, fullTrackActionsW, compactTrackActionsW, rightClusterW, 64.0f);

		Wui::WuiRect seqPickerRect { toolbarRect.X + 4.0f, btnY, seqPickerCompactW, btnH };
		if (layoutPlan.ShowSequencePicker)
		{
			seqPickerRect = { layoutPlan.SequencePickerX, btnY, layoutPlan.SequencePickerW, btnH };
			const Wui::WuiId lvlPopupId = Wui::HashId("seq.popup.levelseq");
			const float arrowSuffixW = ctx.MeasureTextWidth(" ▼", 15.0f);
			const float textBudget = std::max(24.0f, seqPickerRect.W - arrowSuffixW - 18.0f);
			const std::string fittedSeqLbl = Wui::EllipsizeMiddleToWidth(ctx, seqPickerBase, textBudget, 15.0f) + " ▼";
			const std::string seqPickerTip = m_LoadedPath.empty()
				? Wui::Tr("panel.sequencer.btn.level_seq.tip", "Quickly select a sequence from entities in the current level, or browse project .wseq assets.")
				: (m_LoadedPath + "\n" + Wui::Tr("panel.sequencer.btn.level_seq.tip", "Quickly select a sequence from entities in the current level, or browse project .wseq assets."));
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.levelseq"), seqPickerRect, fittedSeqLbl, theme, true,
				ctx.IsPopupOpen(lvlPopupId), seqPickerTip))
			{
				if (ctx.IsPopupOpen(lvlPopupId))
					ctx.ClosePopup(lvlPopupId);
				else
				{
					ctx.ClosePopup(Wui::HashId("seq.popup.addtrack"));
					ctx.ClosePopup(Wui::HashId("seq.popup.settings"));
					ctx.ClosePopup(Wui::HashId("seq.popup.more"));
					ctx.OpenPopup(lvlPopupId);
				}
			}
		}

		float leftX = layoutPlan.TransportX;
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.trans.play"), { leftX, btnY, playBtnW, btnH },
			m_Playing ? "||" : "▶", theme, !isReadOnly, m_Playing,
			isReadOnly
				? Wui::Tr("panel.sequencer.trans.readonly.tip", "Paused in Play/Simulate mode while scene SequencerComponent runs.")
				: Wui::Tr("panel.sequencer.trans.play.tip", "Play or pause sequence preview (Space).")))
		{
			m_Playing = !m_Playing;
			m_HasPlayTick = false;
			if (m_Playing)
				ReclaimEditControl(&host);
		}
		leftX += playBtnW + transportGap;

		if (Wui::ButtonEx(ctx, Wui::HashId("seq.trans.stop"), { leftX, btnY, stopBtnW, btnH },
			"■", theme, !isReadOnly, false,
			Wui::Tr("panel.sequencer.trans.stop.tip", "Stop playback and rewind playhead to 0.00 s.")))
		{
			m_Playing = false;
			m_HasPlayTick = false;
			SetCurrentTime(0.0f, &host);
		}
		leftX += stopBtnW + transportGap;

		const float frameStep = 1.0f / std::max(1.0f, m_Sequence.FrameRate);
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.trans.stepb"), { leftX, btnY, stepBackBtnW, btnH },
			"<|", theme, !isReadOnly, false,
			Wui::Tr("panel.sequencer.trans.stepb.tip", "Step backward by one frame.")))
		{
			m_Playing = false;
			SetCurrentTime(m_CurrentTime - frameStep, &host);
		}
		leftX += stepBackBtnW + transportGap;

		if (Wui::ButtonEx(ctx, Wui::HashId("seq.trans.stepf"), { leftX, btnY, stepFwdBtnW, btnH },
			"|>", theme, !isReadOnly, false,
			Wui::Tr("panel.sequencer.trans.stepf.tip", "Step forward by one frame.")))
		{
			m_Playing = false;
			SetCurrentTime(m_CurrentTime + frameStep, &host);
		}

		if (layoutPlan.ShowFullReadout || layoutPlan.ShowShortReadout)
		{
			const std::string& readoutText = layoutPlan.ShowFullReadout ? fullReadout : shortReadout;
			const Wui::WuiRect readoutRect { layoutPlan.ReadoutX, btnY, layoutPlan.ReadoutW, btnH };
			Wui::Label(ctx, { readoutRect.X + 2.0f, readoutRect.Y + (btnH - theme.FontSizeSmall) * 0.5f },
				readoutText, theme.Text, theme.FontSizeSmall);
			Wui::Tooltip(ctx, readoutRect, Wui::Tr("panel.sequencer.trans.readout.tip", "Current playhead time, sequence duration, and frame."));
		}

		Wui::WuiRect addTrkRect {};
		if (layoutPlan.ShowTrackActions)
		{
			float actionX = layoutPlan.TrackActionsX;
			const float addW = layoutPlan.CompactTrackLabels ? addTrkCompactW : addTrkFullW;
			const float autoW = layoutPlan.CompactTrackLabels ? autoCompactW : autoFullW;
			addTrkRect = { actionX, btnY, addW, btnH };
			const Wui::WuiId addPopupId = Wui::HashId("seq.popup.addtrack");
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.addtrack"), addTrkRect,
				layoutPlan.CompactTrackLabels ? addTrackCompactLbl : addTrackFullLbl,
				theme, !isReadOnly, ctx.IsPopupOpen(addPopupId),
				Wui::Tr("panel.sequencer.btn.add_track.tip", "Add a Transform, Morph, Clip, Camera, Light, or Event track.")))
			{
				if (ctx.IsPopupOpen(addPopupId)) ctx.ClosePopup(addPopupId);
				else
				{
					ctx.ClosePopup(Wui::HashId("seq.popup.levelseq"));
					ctx.ClosePopup(Wui::HashId("seq.popup.settings"));
					ctx.ClosePopup(Wui::HashId("seq.popup.more"));
					ctx.OpenPopup(addPopupId);
				}
			}
			actionX += addW + gap;

			if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.autokey"), { actionX, btnY, autoW, btnH },
				layoutPlan.CompactTrackLabels ? autoCompactLbl : autoFullLbl,
				theme, !isReadOnly, m_AutoKey,
				Wui::Tr("panel.sequencer.btn.autokey.tip", "Auto-Key: moving Gizmo in 3D Viewport records keyframes automatically.")))
			{
				m_AutoKey = !m_AutoKey;
			}
			actionX += autoW + gap;

			const bool canKeyPose = !isReadOnly && curSel.IsValid() && curSel.HasComponent<TransformComponent>();
			if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.keypose"), { actionX, btnY, keyBtnW, btnH }, keyLbl, theme, canKeyPose, false,
				canKeyPose ? Wui::Tr("panel.sequencer.btn.key_selected.tip", "Record selected entity transform keyframe at current playhead (K).")
					: Wui::Tr("panel.sequencer.btn.key_selected.disabled", "Select an entity with TransformComponent first.")))
			{
				RecordPoseKeyForEntity(curSel, -1.0f, &host);
			}
		}

		if (layoutPlan.ShowScrubber)
		{
			float scrubT = m_CurrentTime;
			const Wui::WuiRect scrubRect { layoutPlan.ScrubberX, btnY, layoutPlan.ScrubberW, btnH };
			Wui::DragBarFloat(ctx, Wui::HashId("seq.scrub.bar"), scrubRect, scrubT, 0.0f, maxT, theme);
			Wui::Tooltip(ctx, scrubRect, Wui::Tr("panel.sequencer.trans.scrub.tip", "Drag to scrub sequence playhead in seconds."));
			if (!isReadOnly && std::fabs(scrubT - m_CurrentTime) > 1e-4f)
				SetCurrentTime(scrubT, &host);

			const float spareX = layoutPlan.ScrubberX + layoutPlan.ScrubberW + gap;
			const float spareW = layoutPlan.RightClusterX - gap - spareX;
			if (spareW >= 88.0f)
			{
				std::string pillText;
				Wui::WuiColor pillCol = theme.TextMuted;
				if (!m_StatusFeedback.empty())
				{
					const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_StatusTimestamp).count();
					if (m_StatusIsError || elapsed < 4.5)
					{
						pillText = m_StatusFeedback;
						pillCol = m_StatusIsError ? theme.Danger : (m_StatusIsSuccess ? theme.Success : theme.TextMuted);
					}
				}
				if (pillText.empty() && isReadOnly)
				{
					pillText = Wui::Tr("panel.sequencer.status.runtime_badge", "Runtime (Component Active)");
					pillCol = theme.Warning;
				}
				else if (pillText.empty() && m_YieldedToComponents && HasLoadedSequence())
				{
					pillText = Wui::Tr("panel.sequencer.status.yielded_badge", "Yielded to Component");
					pillCol = theme.Warning;
				}
				if (!pillText.empty())
				{
					const Wui::WuiRect statusPill { spareX, btnY, spareW, btnH };
					Wui::Label(ctx, { spareX + 4.0f, btnY + (btnH - theme.FontSizeCaption) * 0.5f },
						Wui::EllipsizeMiddleToWidth(ctx, pillText, spareW - 8.0f, theme.FontSizeCaption),
						pillCol, theme.FontSizeCaption);
					Wui::Tooltip(ctx, statusPill, pillText);
				}
			}
		}

		float rightX = layoutPlan.RightClusterX;
		const Wui::WuiRect settingsRect { rightX, btnY, settingsW, btnH };
		const Wui::WuiId settingsPopupId = Wui::HashId("seq.popup.settings");
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.settings"), settingsRect, settingsLbl, theme, !isReadOnly, ctx.IsPopupOpen(settingsPopupId),
			Wui::Tr("panel.sequencer.btn.settings.tip", "Sequence settings (Name, Duration, FPS, Speed, Loop, Reset Zoom).")))
		{
			if (ctx.IsPopupOpen(settingsPopupId)) ctx.ClosePopup(settingsPopupId);
			else
			{
				ctx.ClosePopup(Wui::HashId("seq.popup.levelseq"));
				ctx.ClosePopup(Wui::HashId("seq.popup.addtrack"));
				ctx.ClosePopup(Wui::HashId("seq.popup.more"));
				ctx.OpenPopup(settingsPopupId);
			}
		}
		rightX += settingsW + gap;

		const bool canSave = !isReadOnly && (m_Dirty || m_LoadedPath.empty());
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.save"), { rightX, btnY, saveW, btnH }, saveLbl, theme, canSave, false,
			Wui::Tr("panel.sequencer.btn.save.tip", "Save changes to disk (Ctrl+S).")))
		{
			SaveAsset();
		}
		rightX += saveW + gap;

		const Wui::WuiRect moreRect { rightX, btnY, moreW, btnH };
		const Wui::WuiId morePopupId = Wui::HashId("seq.popup.more");
		if (Wui::ButtonEx(ctx, Wui::HashId("seq.btn.more"), moreRect, moreLbl, theme, true, ctx.IsPopupOpen(morePopupId),
			Wui::Tr("panel.sequencer.btn.more.tip", "New, Open, Save As, Bind Selected, and Spawn Player.")))
		{
			if (ctx.IsPopupOpen(morePopupId)) ctx.ClosePopup(morePopupId);
			else
			{
				ctx.ClosePopup(Wui::HashId("seq.popup.levelseq"));
				ctx.ClosePopup(Wui::HashId("seq.popup.addtrack"));
				ctx.ClosePopup(Wui::HashId("seq.popup.settings"));
				ctx.OpenPopup(morePopupId);
			}
		}

		cursorY += toolbarH + pad;

		const float workH = std::max(80.0f, rect.H - (cursorY - rect.Y) - pad);
		const Wui::WuiRect timelineBox { rect.X + pad, cursorY, innerW, workH };
		Wui::PanelBackground(ctx, timelineBox, theme.ContentBg, theme.Radius);
		Wui::HighlightOutline(ctx, timelineBox, theme.Border, theme.Radius, 1.0f);

		const float minOutlinerW = 110.0f;
		const float maxOutlinerW = std::clamp(timelineBox.W * 0.40f, minOutlinerW, 280.0f);
		if (m_OutlinerWidth < minOutlinerW || m_OutlinerWidth > maxOutlinerW)
			m_OutlinerWidth = std::clamp(timelineBox.W * 0.24f, minOutlinerW, std::min(196.0f, maxOutlinerW));
		const float outlinerW = m_OutlinerWidth;

		const float rulerH = 20.0f;
		const float scrollBarReserve = 10.0f;
		const float lanePadL = 6.0f;
		const float lanePadR = 10.0f;
		const float laneX = timelineBox.X + outlinerW + lanePadL;
		const float laneW = std::max(60.0f, timelineBox.W - outlinerW - scrollBarReserve - lanePadL - lanePadR);

		const Wui::WuiRect outHeaderRect { timelineBox.X, timelineBox.Y, outlinerW, rulerH };
		const Wui::WuiRect rulerRect { timelineBox.X + outlinerW, timelineBox.Y, timelineBox.W - outlinerW, rulerH };
		Wui::BarSurface(ctx, { timelineBox.X, timelineBox.Y, timelineBox.W, rulerH }, theme.PanelHeader, theme.Border);

		const std::string tracksHdr = Wui::TrFormat("panel.sequencer.tracks.header", "Tracks ({count})",
			{ { "count", std::to_string(m_Sequence.TotalTrackCount()) } });
		Wui::Label(ctx, { outHeaderRect.X + 6.0f, outHeaderRect.Y + (rulerH - theme.FontSizeCaption) * 0.5f },
			Wui::EllipsizeMiddleToWidth(ctx, tracksHdr, std::max(32.0f, outlinerW - 12.0f), theme.FontSizeCaption),
			theme.Text, theme.FontSizeCaption);

		const float visibleDuration = std::max(0.1f, m_ViewEnd - m_ViewStart);
		const float tickStep = ChooseTickStep(visibleDuration, laneW);
		const float firstTick = std::floor(m_ViewStart / tickStep) * tickStep;
		{
			Wui::ClipScope rulerClip(ctx, rulerRect);
			for (float tickTime = firstTick; tickTime <= m_ViewEnd + tickStep * 0.5f; tickTime += tickStep)
			{
				if (tickTime < m_ViewStart - 1e-4f || tickTime > maxT + 1e-4f)
					continue;
				const float txPos = SequencerTimeline::TimeToLaneX(tickTime, m_ViewStart, m_ViewEnd, laneX, laneW);
				Wui::LineSegment(ctx, { txPos, rulerRect.Y + rulerH - 6.0f }, { txPos, rulerRect.Y + rulerH }, theme.BorderStrong, 1.0f);
				const std::string tLbl = FormatFloat(tickTime, tickStep < 0.25f ? 2 : 1) + "s";
				const float lblW = ctx.MeasureTextWidth(tLbl, theme.FontSizeCaption);
				const float lblX = (txPos + 3.0f + lblW > laneX + laneW + lanePadR - 2.0f) ? (txPos - lblW - 3.0f) : (txPos + 3.0f);
				Wui::Label(ctx, { lblX, rulerRect.Y + 2.0f }, tLbl, theme.TextMuted, theme.FontSizeCaption);
			}
		}

		const Wui::WuiRect scrubLaneHit { laneX, rulerRect.Y, laneW, rulerH };
		const std::string documentKey = m_LoadedPath + "/" + m_Sequence.Name + (isReadOnly ? "/read" : "/edit");
		const auto document = PanelTargets::Id(documentKey);
		const auto ruler = PanelTargets::Drag(ctx, "seq.ruler", rulerRect, "Timeline ruler", document);
		const auto scrub = PanelTargets::Drag(ctx, "seq.scrub", scrubLaneHit, "Playhead", document);
		if (scrub.Pressed) m_ScrubbingRuler = !ctx.Input().Alt && !isReadOnly;
		if (m_ScrubbingRuler && PanelTargets::Tracking(scrub) && !isReadOnly && laneW > 1.0f)
		{
			float scrubbedTime = SequencerTimeline::LaneXToTime(PanelTargets::Position(scrub, ctx).x,
				m_ViewStart, m_ViewEnd, laneX, laneW, maxT);
			if (ctx.Input().Shift)
				scrubbedTime = SequencerTimeline::SnapTimeToFrame(scrubbedTime, m_Sequence.FrameRate, maxT);
			SetCurrentTime(scrubbedTime, &host);
		}
		if (!scrub.Held) m_ScrubbingRuler = false;
		Wui::Tooltip(ctx, scrubLaneHit, Wui::Tr("panel.sequencer.ruler.tip", "Drag to scrub playhead; mouse wheel zooms time view."));

		const Wui::WuiRect rowsRect { timelineBox.X, timelineBox.Y + rulerH, timelineBox.W - scrollBarReserve, std::max(32.0f, timelineBox.H - rulerH) };
		const Wui::WuiRect laneViewport { laneX, rowsRect.Y, laneW, rowsRect.H };

		const bool overRulerZoom = ctx.IsHovered(rulerRect);
		const bool overCtrlZoom = ctx.IsHovered(timelineBox) && ctx.Input().Ctrl;
		if (ctx.Input().Wheel != 0.0f && (overRulerZoom || overCtrlZoom))
		{
			const float anchorTime = SequencerTimeline::LaneXToTime(ctx.Input().MousePos.x, m_ViewStart, m_ViewEnd, laneX, laneW, maxT);
			const float zoomFactor = ctx.Input().Wheel > 0.0f ? 0.85f : 1.18f;
			SequencerTimeline::ZoomViewAtTime(maxT, anchorTime, zoomFactor, m_ViewStart, m_ViewEnd);
		}

		PanelTargets::Input pan, keyDrag, clipDrag;
		auto& originalKey = ctx.Persist<size_t>(PanelTargets::Id("seq.drag.original-key"), 0);
		// Alt is sampled on press. Its release during a drag must not change
		// ownership from pan to retime, resize or track selection.
		auto panInput = [&](const PanelTargets::Input& input, bool middle = false)
		{
			if (input.Pressed && (middle || ctx.Input().Alt))
			{
				m_PanningTimeline = true;
				m_PanStartMouseX = input.PressPosition.x;
				m_PanOrigViewStart = m_ViewStart;
				m_PanOrigViewEnd = m_ViewEnd;
			}
			if (m_PanningTimeline && PanelTargets::Tracking(input))
			{
				pan = input;
				return true;
			}
			return false;
		};
		panInput(ruler);
		panInput(scrub);
		panInput(PanelTargets::Drag(ctx, "seq.lanes", laneViewport, "Timeline", document));
		panInput(PanelTargets::Drag(ctx, "seq.ruler", rulerRect, {}, document, 2), true);
		panInput(PanelTargets::Drag(ctx, "seq.lanes", laneViewport, {}, document, 2), true);

		const float trackRowH = 22.0f;
		const float trackRowGap = 1.0f;
		const float rowStep = trackRowH + trackRowGap;

		if (m_Sequence.TotalTrackCount() == 0)
		{
			const std::vector<LevelSequenceEntry> levelSeqs = CollectLevelSequences(host.GetActiveScene());
			const bool showLevelQuickPick = !levelSeqs.empty() && m_LoadedPath.empty() && !isReadOnly;
			const std::string levelPickLbl = Wui::TrFormat("panel.sequencer.empty.pick_level", "From Level ({count}) ▼",
				{ { "count", std::to_string(levelSeqs.size()) } });
			const float levelPickW = showLevelQuickPick ? MeasureButtonWidth(ctx, levelPickLbl, theme, 96.0f, 16.0f) : 0.0f;

			if (rowsRect.H < 120.0f)
			{
				const std::string emptyHint = Wui::Tr("panel.sequencer.empty.compact", "No tracks yet — click '+ Track' or add from Viewport/Hierarchy.");
				const std::string emptyAddLbl = Wui::Tr("panel.sequencer.btn.add_track_short", "+ Track");
				const float emptyBtnW = MeasureButtonWidth(ctx, emptyAddLbl, theme, 60.0f, 14.0f);
				const float extraBtnW = showLevelQuickPick ? (levelPickW + 6.0f) : 0.0f;
				const float hintW = std::max(0.0f, std::min(rowsRect.W - emptyBtnW - extraBtnW - 24.0f, ctx.MeasureTextWidth(emptyHint, theme.FontSizeSmall)));
				const float groupW = std::max(80.0f, hintW + 8.0f + emptyBtnW + extraBtnW);
				const float startX = rowsRect.X + std::max(6.0f, (rowsRect.W - groupW) * 0.5f);
				const float centerY = rowsRect.Y + std::max(2.0f, (rowsRect.H - btnH) * 0.5f);
				float emptyCursorX = startX;
				if (hintW >= 40.0f)
				{
					Wui::Label(ctx, { emptyCursorX, centerY + (btnH - theme.FontSizeSmall) * 0.5f },
						Wui::EllipsizeMiddleToWidth(ctx, emptyHint, hintW, theme.FontSizeSmall),
						theme.TextMuted, theme.FontSizeSmall);
					emptyCursorX += hintW + 8.0f;
				}
				const Wui::WuiRect emptyBtnRect { emptyCursorX, centerY, emptyBtnW, btnH };
				if (Wui::ButtonEx(ctx, Wui::HashId("seq.empty.add"), emptyBtnRect, emptyAddLbl, theme, !isReadOnly, false,
					Wui::Tr("panel.sequencer.btn.add_track.tip", "Add a track to this sequence.")))
				{
					ctx.OpenPopup(Wui::HashId("seq.popup.addtrack"));
				}
				emptyCursorX += emptyBtnW + 6.0f;
				if (showLevelQuickPick)
				{
					const Wui::WuiRect emptyLvlRect { emptyCursorX, centerY, levelPickW, btnH };
					if (Wui::ButtonEx(ctx, Wui::HashId("seq.empty.levelpick"), emptyLvlRect, levelPickLbl, theme, true, true,
						Wui::Tr("panel.sequencer.empty.pick_level.tip", "Load a sequence attached to an entity in the current level.")))
					{
						ctx.OpenPopup(Wui::HashId("seq.popup.levelseq"));
					}
				}
			}
			else
			{
				const float footerReserve = (showLevelQuickPick && rowsRect.H >= 152.0f) ? 30.0f : 0.0f;
				const Wui::WuiRect emptyBox { rowsRect.X, rowsRect.Y, rowsRect.W, rowsRect.H - footerReserve };
				if (Wui::EmptyState(ctx, emptyBox, "SEQ",
					Wui::Tr("panel.sequencer.empty.title", "No Tracks in Sequence"),
					Wui::Tr("panel.sequencer.empty.hint", "Use '+ Track' above to animate transforms, morphs, skeletal clips, cameras, lights, or events."),
					Wui::Tr("panel.sequencer.btn.add_track_short", "+ Track"),
					Wui::HashId("seq.empty.add"), theme) && !isReadOnly)
				{
					ctx.OpenPopup(Wui::HashId("seq.popup.addtrack"));
				}
				if (footerReserve > 0.0f)
				{
					const Wui::WuiRect emptyLvlRect {
						rowsRect.X + std::max(8.0f, (rowsRect.W - levelPickW) * 0.5f),
						emptyBox.Y + emptyBox.H + 2.0f,
						levelPickW,
						btnH
					};
					if (Wui::ButtonEx(ctx, Wui::HashId("seq.empty.levelpick"), emptyLvlRect, levelPickLbl, theme, true, true,
						Wui::Tr("panel.sequencer.empty.pick_level.tip", "Load a sequence attached to an entity in the current level.")))
					{
						ctx.OpenPopup(Wui::HashId("seq.popup.levelseq"));
					}
				}
			}
		}
		else
		{
			const size_t totalRows = m_Sequence.TransformTracks.size() + m_Sequence.MorphTracks.size()
				+ m_Sequence.BonePoseTracks.size() + m_Sequence.AnimationSpans.size()
				+ m_Sequence.CameraTracks.size() + m_Sequence.LightTracks.size() + m_Sequence.Events.size();
			const float totalContentH = 4.0f + static_cast<float>(totalRows) * rowStep + 4.0f;

			const float savedScrollY = m_ScrollY;
			Wui::BeginScrollArea(ctx, rowsRect, totalContentH, m_ScrollY, theme, Wui::HashId("seq.tracks.scroll"));
			if (overCtrlZoom)
				m_ScrollY = savedScrollY;

			for (float gridTime = firstTick; gridTime <= m_ViewEnd + tickStep * 0.5f; gridTime += tickStep)
			{
				if (gridTime < m_ViewStart - 1e-4f || gridTime > maxT + 1e-4f)
					continue;
				const float gridX = SequencerTimeline::TimeToLaneX(gridTime, m_ViewStart, m_ViewEnd, laneX, laneW);
				Wui::LineSegment(ctx, { gridX, rowsRect.Y }, { gridX, rowsRect.Y + rowsRect.H }, WithAlpha(theme.Border, 0.45f), 1.0f);
			}

			float curY = rowsRect.Y + 2.0f - m_ScrollY;
			size_t rowParity = 0;

			auto drawTrackRowChrome = [&](TrackKind kind, size_t trackIndex, const char* badgeText, const Wui::WuiColor& tagCol,
				const std::string& entityName, const std::string& displayName, bool canAddKey, auto onAddKey, bool& outDeleted) -> Wui::WuiRect
			{
				outDeleted = false;
				const bool isSelected = (m_SelectedKind == kind && m_SelectedTrackIdx == trackIndex);
				const Wui::WuiRect outRect { rowsRect.X + 2.0f, curY, std::max(40.0f, outlinerW - 6.0f), trackRowH };
				const Wui::WuiRect laneRect { laneX, curY, laneW, trackRowH };

				const Wui::WuiColor laneBg = isSelected
					? WithAlpha(theme.Accent, 0.08f)
					: ((rowParity++ % 2 == 0) ? theme.ContentBg : WithAlpha(theme.PanelBg, 0.7f));
				Wui::PanelBackground(ctx, laneRect, laneBg, 0.0f);
				Wui::LineSegment(ctx, { laneRect.X, laneRect.Y + laneRect.H }, { laneRect.X + laneRect.W, laneRect.Y + laneRect.H }, WithAlpha(theme.Border, 0.35f), 1.0f);

				const bool hoveredOut = ctx.IsHovered(outRect);
				const bool hoveredLane = ctx.IsHovered(laneRect);
				Wui::HoverRow(ctx, outRect, hoveredOut, isSelected, theme, 2.0f);
				if (isSelected)
					Wui::LineSegment(ctx, { outRect.X, outRect.Y + 2.0f }, { outRect.X, outRect.Y + outRect.H - 2.0f }, theme.Accent, 2.0f);

				const float tagW = 32.0f;
				Wui::Badge(ctx, { outRect.X + 4.0f, outRect.Y + (trackRowH - 15.0f) * 0.5f, tagW, 15.0f },
					badgeText, WithAlpha(tagCol, 0.18f), tagCol, theme, 9.0f, false, 2.0f);

				const bool showAllActions = hoveredOut || isSelected;
				const float btnSz = 18.0f;
				const float btnsTotalW = (canAddKey ? (btnSz + 2.0f) : 0.0f) + (showAllActions ? (btnSz * 2.0f + 4.0f) : 0.0f) + 2.0f;
				const float nameX = outRect.X + 4.0f + tagW + 5.0f;
				const float nameW = std::max(24.0f, outRect.X + outRect.W - btnsTotalW - nameX - 2.0f);
				Wui::Label(ctx, { nameX, outRect.Y + (trackRowH - theme.FontSizeSmall) * 0.5f },
					Wui::EllipsizeMiddleToWidth(ctx, displayName, nameW, theme.FontSizeSmall),
					isSelected ? theme.TextBright : theme.Text, theme.FontSizeSmall);

				const Wui::WuiRect selHit { outRect.X, outRect.Y, std::max(16.0f, outRect.W - btnsTotalW), outRect.H };
				const auto rowKey = "seq.row." + std::to_string(static_cast<int>(kind)) + "." + std::to_string(trackIndex);
				const auto binding = PanelTargets::Id(documentKey + "/" + entityName + "/" + displayName);
				const auto selectRow = PanelTargets::Action(ctx, rowKey, selHit, displayName, theme, true, binding, "list-item");
				const auto selectLane = PanelTargets::Action(ctx, rowKey + ".lane", laneRect, displayName, theme, true, binding, "track");
				const bool panning = panInput(selectLane);
				if (selectRow.Activated || (!panning && selectLane.Activated))
				{
					m_SelectedKind = kind;
					m_SelectedTrackIdx = trackIndex;
					m_SelectedKeyIdx = 0;
					SyncTrackSelectionToScene(host, entityName);
				}

				const auto rowMenu = PanelTargets::Press(ctx, rowKey, outRect, binding, 1, !isReadOnly);
				const auto laneMenu = PanelTargets::Press(ctx, rowKey + ".lane", laneRect, binding, 1, !isReadOnly);
				if (rowMenu.Pressed || laneMenu.Pressed)
				{
					m_SelectedKind = kind;
					m_SelectedTrackIdx = trackIndex;
					SyncTrackSelectionToScene(host, entityName);
					m_ContextKind = kind;
					m_ContextTrackIdx = trackIndex;
					m_ContextKeyIdx = 0;
					m_ContextHasKey = false;
					m_ContextMenuPos = rowMenu.Pressed ? rowMenu.PressPosition : laneMenu.PressPosition;
					ctx.OpenPopup(Wui::HashId("seq.popup.ctx"));
				}

				float qx = outRect.X + outRect.W - btnsTotalW + 2.0f;
				const float qy = outRect.Y + (trackRowH - btnSz) * 0.5f;
				if (canAddKey && !isReadOnly)
				{
					const Wui::WuiId quickAddId = MakeSeqId("seq.row.addk", static_cast<size_t>(kind), trackIndex);
					if (Wui::CollectionActionButton(ctx, quickAddId, { qx, qy, btnSz, btnSz }, "+",
						Wui::Tr("panel.sequencer.btn.row_add_key.tip", "Add a keyframe at the current playhead time."), true, theme, false))
					{
						m_SelectedKind = kind;
						m_SelectedTrackIdx = trackIndex;
						onAddKey();
					}
					qx += btnSz + 2.0f;
				}

				if (showAllActions && !isReadOnly)
				{
					const Wui::WuiId quickEditId = MakeSeqId("seq.row.edit", static_cast<size_t>(kind), trackIndex);
					if (Wui::CollectionActionButton(ctx, quickEditId, { qx, qy, btnSz, btnSz }, "…",
						Wui::Tr("panel.sequencer.btn.edit_track.tip", "Open compact property editor popover for this track."), true, theme, false))
					{
						OpenEditPopover(ctx, { qx, qy + btnSz + 4.0f }, kind, trackIndex, m_SelectedKeyIdx);
					}
					qx += btnSz + 2.0f;

					const Wui::WuiId quickDelId = MakeSeqId("seq.row.del", static_cast<size_t>(kind), trackIndex);
					if (Wui::CollectionActionButton(ctx, quickDelId, { qx, qy, btnSz, btnSz }, "×",
						Wui::Tr("panel.sequencer.btn.delete_track.tip", "Remove this track and all of its keyframes."), true, theme, true))
					{
						outDeleted = true;
					}
				}
				else if (hoveredLane)
				{
					Wui::Tooltip(ctx, laneRect, displayName);
				}

				return laneRect;
			};

			auto drawKeyMarker = [&](TrackKind kind, size_t trackIndex, size_t keyIndex, size_t keyCount, float timeSec,
				const Wui::WuiRect& laneRect, const Wui::WuiColor& color, const std::string& entityName, const std::string& detailSummary)
			{
				const float centerX = SequencerTimeline::TimeToLaneX(timeSec, m_ViewStart, m_ViewEnd, laneRect.X, laneRect.W);
				const bool draggingTrack = m_DraggingKey && kind == m_DragKeyKind && trackIndex == m_DragKeyTrackIdx;
				if ((!draggingTrack || keyIndex != m_DragKeyIdx) &&
					(centerX < laneRect.X - 8.0f || centerX > laneRect.X + laneRect.W + 8.0f))
					return;

				const float centerY = laneRect.Y + laneRect.H * 0.5f;
				const bool keySel = (m_SelectedKind == kind && m_SelectedTrackIdx == trackIndex && m_SelectedKeyIdx == keyIndex);
				const float size = keySel ? 9.0f : 7.0f;
				const Wui::WuiRect keyRect { centerX - size * 0.5f, centerY - size * 0.5f, size, size };
				const Wui::WuiRect hitRect { centerX - 6.0f, laneRect.Y + 1.0f, 12.0f, laneRect.H - 2.0f };

				Wui::PanelBackground(ctx, keyRect, keySel ? theme.Accent : color, 2.0f);
				if (keySel)
					Wui::HighlightOutline(ctx, { keyRect.X - 2.0f, keyRect.Y - 2.0f, keyRect.W + 4.0f, keyRect.H + 4.0f }, theme.FocusRing, 3.0f, 1.5f);

				// Sorting moves the selected key and shifts intervening slots.
				size_t slot = keyIndex;
				if (draggingTrack)
				{
					if (keyIndex == m_DragKeyIdx) slot = originalKey;
					else if (keyIndex >= originalKey && keyIndex < m_DragKeyIdx) ++slot;
					else if (keyIndex <= originalKey && keyIndex > m_DragKeyIdx) --slot;
				}
				const auto keyId = "seq.key." + std::to_string(static_cast<int>(kind)) + "."
					+ std::to_string(trackIndex) + "." + std::to_string(slot);
				const auto binding = PanelTargets::Id(documentKey + "/" + entityName + "/"
					+ detailSummary + "/" + std::to_string(keyCount));
				const auto input = PanelTargets::Drag(ctx, keyId, hitRect,
					"Key " + std::to_string(keyIndex + 1) + " @ " + FormatFloat(timeSec) + "s", binding);
				const auto keyMenu = PanelTargets::Press(ctx, keyId, hitRect, binding, 1, !isReadOnly);
				const bool panning = panInput(input);
				if (!panning && input.Pressed)
				{
					m_SelectedKind = kind;
					m_SelectedTrackIdx = trackIndex;
					m_SelectedKeyIdx = keyIndex;
					if (!isReadOnly)
					{
						m_DraggingKey = true;
						m_DragKeyKind = kind;
						m_DragKeyTrackIdx = trackIndex;
						m_DragKeyIdx = originalKey = keyIndex;
					}
					SyncTrackSelectionToScene(host, entityName);
				}
				if (!panning && !isReadOnly && PanelTargets::Tracking(input)) keyDrag = input;
				if (!panning && !isReadOnly && input.Pressed && input.DoubleClicked)
				{
					m_DraggingKey = false;
					SetCurrentTime(timeSec, &host);
					OpenEditPopover(ctx, { centerX, hitRect.Y + hitRect.H + 4.0f }, kind, trackIndex, keyIndex);
				}
				if (keyMenu.Pressed)
				{
					m_SelectedKind = kind;
					m_SelectedTrackIdx = trackIndex;
					m_SelectedKeyIdx = keyIndex;
					SyncTrackSelectionToScene(host, entityName);
					m_ContextKind = kind;
					m_ContextTrackIdx = trackIndex;
					m_ContextKeyIdx = keyIndex;
					m_ContextHasKey = true;
					m_ContextMenuPos = keyMenu.PressPosition;
					ctx.OpenPopup(Wui::HashId("seq.popup.ctx"));
				}

				Wui::Tooltip(ctx, hitRect, Wui::TrFormat("panel.sequencer.key.tip_compact",
					"#{idx} @ {time}s{detail} — drag to retime, double-click to edit, right-click for menu",
					{
						{ "idx", std::to_string(keyIndex + 1) },
						{ "time", FormatFloat(timeSec) },
						{ "detail", detailSummary.empty() ? std::string() : (" (" + detailSummary + ")") }
					}));
			};

			for (size_t trackIndex = 0; trackIndex < m_Sequence.TransformTracks.size(); ++trackIndex)
			{
				auto& tr = m_Sequence.TransformTracks[trackIndex];
				bool deleted = false;
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::Transform, trackIndex, "XFM", theme.Success,
					tr.TargetEntityName, tr.TargetEntityName, true,
					[&]()
					{
						glm::vec3 loc(0.0f), rot(0.0f), scl(1.0f);
						if (!tr.Keys.empty()) { loc = tr.Keys.back().Location; rot = tr.Keys.back().RotationEulerDeg; scl = tr.Keys.back().Scale; }
						Entity sel = host.GetSelectedEntity();
						if (sel.IsValid() && sel.HasComponent<TransformComponent>())
						{
							const auto& tc = sel.GetComponent<TransformComponent>();
							loc = tc.Location;
							rot = glm::degrees(glm::eulerAngles(tc.Rotation));
							scl = tc.Scale;
						}
						tr.Keys.push_back({ m_CurrentTime, loc, rot, scl });
						m_SelectedKeyIdx = tr.Keys.size() - 1;
						SortKeysPreservingIndex(tr.Keys, m_SelectedKeyIdx);
						m_Dirty = m_Changed = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}, deleted);
				if (deleted)
				{
					m_Sequence.TransformTracks.erase(m_Sequence.TransformTracks.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					for (size_t keyIndex = 0; keyIndex < tr.Keys.size(); ++keyIndex)
					{
						const auto& key = tr.Keys[keyIndex];
						const std::string detail = FormatFloat(key.Location.x, 1) + "," + FormatFloat(key.Location.y, 1) + "," + FormatFloat(key.Location.z, 1);
						drawKeyMarker(TrackKind::Transform, trackIndex, keyIndex, tr.Keys.size(), key.Time, lane, theme.Success, tr.TargetEntityName, detail);
					}
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.MorphTracks.size(); ++trackIndex)
			{
				auto& mr = m_Sequence.MorphTracks[trackIndex];
				bool deleted = false;
				const std::string display = mr.TargetEntityName + " [" + std::to_string(mr.ChannelSlot) + "]";
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::Morph, trackIndex, "MRP", theme.Info,
					mr.TargetEntityName, display, true,
					[&]()
					{
						mr.Keys.push_back({ m_CurrentTime, mr.Keys.empty() ? 1.0f : mr.Keys.back().Weight });
						m_SelectedKeyIdx = mr.Keys.size() - 1;
						SortKeysPreservingIndex(mr.Keys, m_SelectedKeyIdx);
						m_Dirty = m_Changed = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}, deleted);
				if (deleted)
				{
					m_Sequence.MorphTracks.erase(m_Sequence.MorphTracks.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					for (size_t keyIndex = 0; keyIndex < mr.Keys.size(); ++keyIndex)
					{
						const auto& key = mr.Keys[keyIndex];
						drawKeyMarker(TrackKind::Morph, trackIndex, keyIndex, mr.Keys.size(), key.Time, lane, theme.Info, mr.TargetEntityName, FormatFloat(key.Weight));
					}
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.BonePoseTracks.size(); ++trackIndex)
			{
				auto& bt = m_Sequence.BonePoseTracks[trackIndex];
				bool deleted = false;
				const std::string display = bt.TargetEntityName + " [" + bt.BoneName + "]";
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::BonePose, trackIndex, "BON", theme.Info,
					bt.TargetEntityName, display, true,
					[&]()
					{
						SeqBonePoseKey nextKey;
						nextKey.Time = m_CurrentTime;
						if (!bt.Keys.empty())
						{
							nextKey.LocalTranslation = bt.Keys.back().LocalTranslation;
							nextKey.LocalRotation = SafeNormalizeBoneQuat(bt.Keys.back().LocalRotation);
							nextKey.LocalScale = bt.Keys.back().LocalScale;
						}
						bt.Keys.push_back(nextKey);
						m_SelectedKeyIdx = bt.Keys.size() - 1;
						SortKeysPreservingIndex(bt.Keys, m_SelectedKeyIdx);
						m_Dirty = m_Changed = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}, deleted);
				if (deleted)
				{
					m_Sequence.BonePoseTracks.erase(m_Sequence.BonePoseTracks.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					for (size_t keyIndex = 0; keyIndex < bt.Keys.size(); ++keyIndex)
					{
						const auto& key = bt.Keys[keyIndex];
						const glm::vec3 eulerDeg = glm::degrees(glm::eulerAngles(SafeNormalizeBoneQuat(key.LocalRotation)));
						const std::string detail = bt.BoneName + " " + FormatFloat(eulerDeg.x, 0) + "," + FormatFloat(eulerDeg.y, 0) + "," + FormatFloat(eulerDeg.z, 0);
						drawKeyMarker(TrackKind::BonePose, trackIndex, keyIndex, bt.Keys.size(), key.Time, lane, theme.Info, bt.TargetEntityName, detail);
					}
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.AnimationSpans.size(); ++trackIndex)
			{
				auto& cl = m_Sequence.AnimationSpans[trackIndex];
				bool deleted = false;
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::ClipSpan, trackIndex, "CLP", theme.Accent,
					cl.TargetEntityName, cl.TargetEntityName, false, [] {}, deleted);
				if (deleted)
				{

					m_Sequence.AnimationSpans.erase(m_Sequence.AnimationSpans.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					const float x0 = SequencerTimeline::TimeToLaneX(cl.StartTime, m_ViewStart, m_ViewEnd, lane.X, lane.W);
					const float x1 = SequencerTimeline::TimeToLaneX(cl.EndTime, m_ViewStart, m_ViewEnd, lane.X, lane.W);
					const Wui::WuiRect spanRect { x0, lane.Y + 2.0f, std::max(12.0f, x1 - x0), lane.H - 4.0f };
					const bool spanSel = (m_SelectedKind == TrackKind::ClipSpan && m_SelectedTrackIdx == trackIndex);
					Wui::PanelBackground(ctx, spanRect, WithAlpha(theme.Accent, spanSel ? 0.38f : 0.24f), 3.0f);
					Wui::HighlightOutline(ctx, spanRect, spanSel ? theme.Accent : WithAlpha(theme.Accent, 0.7f), 3.0f, 1.0f);

					const std::string clipName = std::filesystem::path(cl.ClipPath).filename().string();
					if (spanRect.W > 24.0f)
					{
						Wui::ClipScope spanTextClip(ctx, spanRect);
						Wui::Label(ctx, { spanRect.X + 6.0f, spanRect.Y + (spanRect.H - theme.FontSizeCaption) * 0.5f },
							Wui::EllipsizeMiddleToWidth(ctx, clipName, spanRect.W - 12.0f, theme.FontSizeCaption),
							theme.TextBright, theme.FontSizeCaption);
					}

					const float handleW = std::min(6.0f, spanRect.W * 0.25f);
					const Wui::WuiRect leftEdge { spanRect.X - 2.0f, spanRect.Y, handleW + 2.0f, spanRect.H };
					const Wui::WuiRect rightEdge { spanRect.X + spanRect.W - handleW, spanRect.Y, handleW + 2.0f, spanRect.H };
					if (ctx.IsHovered(leftEdge) || ctx.IsHovered(rightEdge))
						ctx.SetCursor(Wui::WuiCursor::ResizeEW);

					const auto spanKey = "seq.span." + std::to_string(trackIndex);
					const auto binding = PanelTargets::Id(documentKey + "/" + cl.TargetEntityName + "/" + cl.ClipPath);
					const auto body = PanelTargets::Drag(ctx, spanKey, spanRect, clipName, binding);
					const auto start = PanelTargets::Drag(ctx, spanKey + ".start", leftEdge, clipName + " start", binding);
					const auto end = PanelTargets::Drag(ctx, spanKey + ".end", rightEdge, clipName + " end", binding);
					const auto& input = start.Pressed || PanelTargets::Tracking(start) ? start
						: end.Pressed || PanelTargets::Tracking(end) ? end : body;
					const auto clipMenu = PanelTargets::Press(ctx, spanKey, spanRect, binding, 1, !isReadOnly);
					const bool panning = panInput(input);
					if (!panning && input.Pressed)
					{
						m_SelectedKind = TrackKind::ClipSpan;
						m_SelectedTrackIdx = trackIndex;
						SyncTrackSelectionToScene(host, cl.TargetEntityName);
						if (!isReadOnly)
						{
							m_DragClipIdx = trackIndex;
							m_ClipDragStartMouseTime = SequencerTimeline::LaneXToTime(input.PressPosition.x, m_ViewStart, m_ViewEnd, laneX, laneW, maxT);
							m_ClipDragOrigStart = cl.StartTime;
							m_ClipDragOrigEnd = cl.EndTime;
							if (start.Pressed) m_ClipDragMode = ClipDragMode::ResizeStart;
							else if (end.Pressed) m_ClipDragMode = ClipDragMode::ResizeEnd;
							else m_ClipDragMode = ClipDragMode::Move;
						}
					}
					if (!panning && !isReadOnly && PanelTargets::Tracking(input)) clipDrag = input;
					if (!panning && !isReadOnly && input.Pressed && input.DoubleClicked)
					{
						m_ClipDragMode = ClipDragMode::None;
						OpenEditPopover(ctx, { spanRect.X, spanRect.Y + spanRect.H + 4.0f }, TrackKind::ClipSpan, trackIndex, 0);
					}
					if (clipMenu.Pressed)
					{
						m_SelectedKind = TrackKind::ClipSpan;
						m_SelectedTrackIdx = trackIndex;
						SyncTrackSelectionToScene(host, cl.TargetEntityName);
						m_ContextKind = TrackKind::ClipSpan;
						m_ContextTrackIdx = trackIndex;
						m_ContextHasKey = false;
						m_ContextMenuPos = clipMenu.PressPosition;
						ctx.OpenPopup(Wui::HashId("seq.popup.ctx"));
					}
					Wui::Tooltip(ctx, spanRect, clipName + " (" + FormatFloat(cl.StartTime) + "s - " + FormatFloat(cl.EndTime) + "s)");
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.CameraTracks.size(); ++trackIndex)
			{
				auto& cm = m_Sequence.CameraTracks[trackIndex];
				bool deleted = false;
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::Camera, trackIndex, "CAM", theme.Warning,
					cm.TargetEntityName, cm.TargetEntityName, true,
					[&]()
					{
						const float fov = cm.Keys.empty() ? 45.0f : cm.Keys.back().FovDeg;
						cm.Keys.push_back({ m_CurrentTime, fov });
						m_SelectedKeyIdx = cm.Keys.size() - 1;
						SortKeysPreservingIndex(cm.Keys, m_SelectedKeyIdx);
						m_Dirty = m_Changed = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}, deleted);
				if (deleted)
				{
					m_Sequence.CameraTracks.erase(m_Sequence.CameraTracks.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					for (size_t keyIndex = 0; keyIndex < cm.Keys.size(); ++keyIndex)
					{
						const auto& key = cm.Keys[keyIndex];
						drawKeyMarker(TrackKind::Camera, trackIndex, keyIndex, cm.Keys.size(), key.Time, lane, theme.Warning, cm.TargetEntityName, FormatFloat(key.FovDeg, 1) + "°");
					}
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.LightTracks.size(); ++trackIndex)
			{
				auto& lt = m_Sequence.LightTracks[trackIndex];
				bool deleted = false;
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::Light, trackIndex, "LGT", theme.Warning,
					lt.TargetEntityName, lt.TargetEntityName, true,
					[&]()
					{
						const float inten = lt.Keys.empty() ? 15.0f : lt.Keys.back().Intensity;
						const glm::vec3 col = lt.Keys.empty() ? glm::vec3(1.0f) : lt.Keys.back().Color;
						lt.Keys.push_back({ m_CurrentTime, inten, col });
						m_SelectedKeyIdx = lt.Keys.size() - 1;
						SortKeysPreservingIndex(lt.Keys, m_SelectedKeyIdx);
						m_Dirty = m_Changed = true;
						EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
					}, deleted);
				if (deleted)
				{
					m_Sequence.LightTracks.erase(m_Sequence.LightTracks.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					for (size_t keyIndex = 0; keyIndex < lt.Keys.size(); ++keyIndex)
					{
						const auto& key = lt.Keys[keyIndex];
						drawKeyMarker(TrackKind::Light, trackIndex, keyIndex, lt.Keys.size(), key.Time, lane, theme.Warning, lt.TargetEntityName, FormatFloat(key.Intensity, 1));
					}
				}
				curY += rowStep;
			}

			for (size_t trackIndex = 0; trackIndex < m_Sequence.Events.size(); ++trackIndex)
			{
				auto& ev = m_Sequence.Events[trackIndex];
				bool deleted = false;
				const Wui::WuiRect lane = drawTrackRowChrome(TrackKind::Event, trackIndex, "EVT", theme.Danger,
					std::string(), ev.EventName, false, [] {}, deleted);
				if (deleted)
				{
					m_Sequence.Events.erase(m_Sequence.Events.begin() + static_cast<std::ptrdiff_t>(trackIndex));
					m_Dirty = m_Changed = true;
					EnsureValidSelection();
					--trackIndex;
					curY += rowStep;
					continue;
				}
				{
					Wui::ClipScope laneClip(ctx, lane);
					drawKeyMarker(TrackKind::Event, trackIndex, 0, m_Sequence.Events.size(), ev.Time, lane, theme.Danger, std::string(), ev.EventName);
				}
				curY += rowStep;
			}

			Wui::EndScrollArea(ctx);

			if (totalContentH > rowsRect.H)
			{
				const Wui::WuiRect sbRect { rowsRect.X + rowsRect.W, rowsRect.Y, scrollBarReserve, rowsRect.H };
				Wui::ScrollBar(ctx, Wui::HashId("seq.tracks.scrollbar"), sbRect, totalContentH, rowsRect.H, m_ScrollY, theme, false);
			}
		}

		if (m_PanningTimeline && PanelTargets::Tracking(pan))
		{
			const float deltaPixels = PanelTargets::Position(pan, ctx).x - m_PanStartMouseX;
			const float origSpan = std::max(0.1f, m_PanOrigViewEnd - m_PanOrigViewStart);
			const float deltaSeconds = -(deltaPixels / std::max(1.0f, laneW)) * origSpan;
			m_ViewStart = m_PanOrigViewStart;
			m_ViewEnd = m_PanOrigViewEnd;
			SequencerTimeline::PanViewByDelta(maxT, deltaSeconds, m_ViewStart, m_ViewEnd);
		}
		if (!pan.Held) m_PanningTimeline = false;

		if (m_DraggingKey)
		{
			if (!PanelTargets::Tracking(keyDrag))
			{
				m_DraggingKey = false;
			}
			else
			{
				float newTime = SequencerTimeline::LaneXToTime(PanelTargets::Position(keyDrag, ctx).x, m_ViewStart, m_ViewEnd, laneX, laneW, maxT);
				if (ctx.Input().Shift)
					newTime = SequencerTimeline::SnapTimeToFrame(newTime, m_Sequence.FrameRate, maxT);

				bool changed = false;
				switch (m_DragKeyKind)
				{
				case TrackKind::Transform:
					if (m_DragKeyTrackIdx < m_Sequence.TransformTracks.size() && m_DragKeyIdx < m_Sequence.TransformTracks[m_DragKeyTrackIdx].Keys.size())
					{
						m_Sequence.TransformTracks[m_DragKeyTrackIdx].Keys[m_DragKeyIdx].Time = newTime;
						SortKeysAndFollowSelection(TrackKind::Transform, m_DragKeyTrackIdx, m_DragKeyIdx);
						changed = true;
					}
					break;
				case TrackKind::Morph:
					if (m_DragKeyTrackIdx < m_Sequence.MorphTracks.size() && m_DragKeyIdx < m_Sequence.MorphTracks[m_DragKeyTrackIdx].Keys.size())
					{
						m_Sequence.MorphTracks[m_DragKeyTrackIdx].Keys[m_DragKeyIdx].Time = newTime;
						SortKeysAndFollowSelection(TrackKind::Morph, m_DragKeyTrackIdx, m_DragKeyIdx);
						changed = true;
					}
					break;
				case TrackKind::Camera:
					if (m_DragKeyTrackIdx < m_Sequence.CameraTracks.size() && m_DragKeyIdx < m_Sequence.CameraTracks[m_DragKeyTrackIdx].Keys.size())
					{
						m_Sequence.CameraTracks[m_DragKeyTrackIdx].Keys[m_DragKeyIdx].Time = newTime;
						SortKeysAndFollowSelection(TrackKind::Camera, m_DragKeyTrackIdx, m_DragKeyIdx);
						changed = true;
					}
					break;
				case TrackKind::Light:
					if (m_DragKeyTrackIdx < m_Sequence.LightTracks.size() && m_DragKeyIdx < m_Sequence.LightTracks[m_DragKeyTrackIdx].Keys.size())
					{
						m_Sequence.LightTracks[m_DragKeyTrackIdx].Keys[m_DragKeyIdx].Time = newTime;
						SortKeysAndFollowSelection(TrackKind::Light, m_DragKeyTrackIdx, m_DragKeyIdx);
						changed = true;
					}
					break;
				case TrackKind::Event:
					if (m_DragKeyTrackIdx < m_Sequence.Events.size())
					{
						m_Sequence.Events[m_DragKeyTrackIdx].Time = newTime;
						changed = true;
					}
					break;
				case TrackKind::BonePose:
					if (m_DragKeyTrackIdx < m_Sequence.BonePoseTracks.size() && m_DragKeyIdx < m_Sequence.BonePoseTracks[m_DragKeyTrackIdx].Keys.size())
					{
						m_Sequence.BonePoseTracks[m_DragKeyTrackIdx].Keys[m_DragKeyIdx].Time = newTime;
						SortKeysAndFollowSelection(TrackKind::BonePose, m_DragKeyTrackIdx, m_DragKeyIdx);
						changed = true;
					}
					break;
				default:
					break;
				}
				if (changed)
				{
					m_SelectedKind = m_DragKeyKind;
					m_SelectedTrackIdx = m_DragKeyTrackIdx;
					m_SelectedKeyIdx = m_DragKeyIdx;
					m_Dirty = m_Changed = true;
					EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
				}
			}
		}

		if (m_ClipDragMode != ClipDragMode::None)
		{
			if (!PanelTargets::Tracking(clipDrag) || m_DragClipIdx >= m_Sequence.AnimationSpans.size())
			{
				m_ClipDragMode = ClipDragMode::None;
			}
			else
			{
				auto& span = m_Sequence.AnimationSpans[m_DragClipIdx];
				float mouseTime = SequencerTimeline::LaneXToTime(PanelTargets::Position(clipDrag, ctx).x, m_ViewStart, m_ViewEnd, laneX, laneW, maxT);
				if (ctx.Input().Shift)
					mouseTime = SequencerTimeline::SnapTimeToFrame(mouseTime, m_Sequence.FrameRate, maxT);
				const float delta = mouseTime - m_ClipDragStartMouseTime;

				if (m_ClipDragMode == ClipDragMode::Move)
				{
					span.StartTime = m_ClipDragOrigStart;
					span.EndTime = m_ClipDragOrigEnd;
					SequencerTimeline::MoveClipSpan(span, delta, maxT);
				}
				else if (m_ClipDragMode == ClipDragMode::ResizeStart)
				{
					span.EndTime = m_ClipDragOrigEnd;
					SequencerTimeline::ResizeClipSpanStart(span, m_ClipDragOrigStart + delta, maxT);
				}
				else if (m_ClipDragMode == ClipDragMode::ResizeEnd)
				{
					span.StartTime = m_ClipDragOrigStart;
					SequencerTimeline::ResizeClipSpanEnd(span, m_ClipDragOrigEnd + delta, maxT);
				}
				m_Dirty = m_Changed = true;
				EvaluateScene(host, m_CurrentTime, m_CurrentTime, m_Playing);
			}
		}

		if (!keyDrag.Held) m_DraggingKey = false;
		if (!clipDrag.Held) m_ClipDragMode = ClipDragMode::None;

		Wui::Splitter(ctx, Wui::HashId("seq.outliner.split"),
			{ timelineBox.X + outlinerW - 2.0f, timelineBox.Y, 4.0f, timelineBox.H },
			true, m_OutlinerWidth, minOutlinerW, maxOutlinerW, theme);

		if (m_CurrentTime >= m_ViewStart - 1e-4f && m_CurrentTime <= m_ViewEnd + 1e-4f)
		{
			const float playheadX = SequencerTimeline::TimeToLaneX(m_CurrentTime, m_ViewStart, m_ViewEnd, laneX, laneW);
			Wui::LineSegment(ctx, { playheadX, timelineBox.Y }, { playheadX, timelineBox.Y + timelineBox.H }, theme.Accent, 1.5f);
			Wui::PanelBackground(ctx, { playheadX - 4.0f, timelineBox.Y + 2.0f, 8.0f, 8.0f }, theme.Accent, 2.0f);
		}

		DrawLevelSequencePopover(ctx, seqPickerRect, host, theme);
		const Wui::WuiRect addAnchor = addTrkRect.W > 0.0f ? addTrkRect : Wui::WuiRect { toolbarRect.X + 4.0f, toolbarRect.Y, 40.0f, toolbarH };
		DrawAddTrackPopover(ctx, addAnchor, host, theme);
		DrawSettingsPopover(ctx, settingsRect, theme);
		DrawMorePopover(ctx, moreRect, host, theme);
		DrawEditPopover(ctx, host, theme);
		DrawTimelineContextMenu(ctx, host, theme);
		Capture(ctx.Input().MouseDown[0]);
	}
}

namespace World
{
	void SequencerPanel::BindDocumentView(EditorViewState& view)
	{
		// Playback drives the same scene and audio transport. Viewport, temporal
		// range, selection and gesture capture are local to each timeline.
		view.Copy(m_ViewStart, m_ViewEnd, m_OutlinerWidth, m_ScrollY, m_SelectedKind,
			m_SelectedTrackIdx, m_SelectedKeyIdx, m_LastObservedSelectedEntity);
		view.Fresh(m_ScrubbingRuler, m_PanningTimeline, m_PanStartMouseX, m_PanOrigViewStart,
			m_PanOrigViewEnd, m_DraggingKey, m_DragKeyKind, m_DragKeyTrackIdx, m_DragKeyIdx,
			m_ClipDragMode, m_DragClipIdx, m_ClipDragStartMouseTime, m_ClipDragOrigStart,
			m_ClipDragOrigEnd, m_EditPopoverPos, m_ContextMenuPos, m_ContextKind, m_ContextTrackIdx,
			m_ContextKeyIdx, m_ContextHasKey);
	}
}
