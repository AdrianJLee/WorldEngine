#include "EditorShell_Internal.h"
#include "WUI/Common/EditorDraftComparison.h"
#include "WUI/Panels/SettingsPanel.h"
#include "WUI/Common/MaterialSlotEdit.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SceneSerializer.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <system_error>
#include <iomanip>
#include <sstream>
#include <windows.h>

namespace World
{
namespace
{
	namespace fs = std::filesystem;
	using Clock = std::chrono::steady_clock;
	constexpr uint64_t MaxRecordBytes = 512ull * 1024 * 1024;
	constexpr size_t MaxKeyBytes = 32768;

	// Non-security checksum for incomplete or damaged local recovery files.
	uint64_t ContentTag(std::string_view bytes)
	{
		uint64_t value = 14695981039346656037ull;
		for (const unsigned char c : bytes) value = (value ^ c) * 1099511628211ull;
		return value;
	}

	std::string Stamp()
	{
		const auto now = std::time(nullptr);
		std::tm tm {};
		localtime_s(&tm, &now);
		std::ostringstream stream;
		stream << std::put_time(&tm, "%Y-%m-%d %H:%M:%S");
		return stream.str();
	}

	struct AssetCopy
	{
		std::string Panel, Key, Label, Date;
		uint64_t Revision = 0;
		fs::path File;
		bool Discard = false;
		std::string StoredIdentity() const { return Panel + '\n' + Key; }
		std::string Identity() const
		{
			// Promoting a parked document to its own tab must not retire its
			// last good backup before a replacement is durably written.
			constexpr std::string_view prefix = "assetpage:";
			if (Panel.rfind(prefix, 0) == 0)
			{
				const auto end = Panel.find(':', prefix.size());
				if (end != std::string::npos) return Panel.substr(prefix.size(), end - prefix.size()) + '\n' + Key;
			}
			return StoredIdentity();
		}
	};

	// Local format, never included in the game's asset registry. Recovery has no
	// write-back authority: only the original panel may interpret its payload.
	bool ReadCopy(const fs::path& file, AssetCopy& info, std::string* body)
	{
		std::ifstream in(file, std::ios::binary | std::ios::ate);
		const auto size = in.tellg();
		if (size < 0 || static_cast<uint64_t>(size) > MaxRecordBytes + MaxKeyBytes * 4 + 256) return false;
		in.seekg(0);
		uint64_t header[8] {};
		if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x0144464557ull) return false;
		uint64_t total = sizeof(header);
		for (size_t i = 1; i <= 5; ++i)
		{
			if (!header[i] || header[i] > (i == 5 ? MaxRecordBytes : MaxKeyBytes)) return false;
			total += header[i];
		}
		if (total != static_cast<uint64_t>(size)) return false;
		auto read = [&](std::string& value, uint64_t length) {
			value.resize(static_cast<size_t>(length));
			return static_cast<bool>(in.read(value.data(), static_cast<std::streamsize>(length)));
		};
		if (!read(info.Panel, header[1]) || !read(info.Key, header[2]) ||
			!read(info.Label, header[3]) || !read(info.Date, header[4])) return false;
		info.Revision = header[6];
		info.File = file;
		if (info.Panel.find_first_of("\n\r") != std::string::npos || info.Key.find_first_of("\n\r") != std::string::npos ||
			info.Panel.find('\0') != std::string::npos || info.Key.find('\0') != std::string::npos) return false;
		if (!body) return true;
		return read(*body, header[5]) &&
			(ContentTag(*body) ^ ContentTag(info.StoredIdentity()) ^ info.Revision) == header[7];
	}

	bool WriteCopy(const AssetCopy& info, const std::string& body)
	{
		if (body.empty() || body.size() > MaxRecordBytes) return false;
		const auto temp = fs::path(info.File).concat(L".tmp");
		std::ofstream out(temp, std::ios::binary | std::ios::trunc);
		const uint64_t header[] = { 0x0144464557ull, info.Panel.size(), info.Key.size(), info.Label.size(),
			info.Date.size(), body.size(), info.Revision, ContentTag(body) ^ ContentTag(info.StoredIdentity()) ^ info.Revision };
		out.write(reinterpret_cast<const char*>(header), sizeof(header));
		for (const auto* part : { &info.Panel, &info.Key, &info.Label, &info.Date, &body })
			out.write(part->data(), static_cast<std::streamsize>(part->size()));
		out.close();
		AssetCopy check;
		std::string contents;
		if (out && ReadCopy(temp, check, &contents) && contents == body && check.StoredIdentity() == info.StoredIdentity() &&
			MoveFileExW(temp.c_str(), info.File.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
			return true;
		std::error_code ec;
		fs::remove(temp, ec);
		return false;
	}

	struct DraftItem
	{
		AssetCopy Info;
		EditorDraft Actions;
	};

#include "EditorShell_SlotRecovery.inl"
}

struct EditorShell::DraftController
{
	// An exclusive handle is released by the OS on abnormal termination too.
	// This permits multiple editor processes to open the same project.
	struct Lease
	{
		HANDLE Token = INVALID_HANDLE_VALUE;
		explicit Lease(const fs::path& folder)
		{
			Token = CreateFileW((folder / "session.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
				0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		}
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;
		~Lease() { if (Token != INVALID_HANDLE_VALUE) CloseHandle(Token); }
	};
	fs::path Directory;
	std::unique_ptr<Lease> Active;
	std::vector<std::unique_ptr<Lease>> Previous;
	std::vector<AssetCopy> Recoverable, Pending;
	std::map<std::string, AssetCopy> Written;
	std::weak_ptr<Scene> PlacementScene;
	std::string PlacementAsset;
	uint64_t PlacementParent = 0;
	std::function<void()> Resume;
	std::string Error, LastFailure;
	Editor::DraftComparison Comparison;
	float Scroll = 0;
	bool Recovering = false, AskRemove = false, AutoOffer = false;
	size_t Selected = 0;
	Clock::time_point Next {};
	std::future<std::vector<AssetCopy>> Job;
	std::set<std::string> Retired;
	uint64_t Sequence = 0;
	bool Enabled = false;
	LevelSlotRecovery Slots;
	fs::path QueuedSlotCopy;
	std::string ComparedVersion;

	static std::vector<DraftItem> Collect(EditorShell& shell, const std::vector<std::string>& panels = {})
	{
		std::vector<DraftItem> result;
		std::set<std::string> seen;
		for (const auto& pair : shell.m_PanelRegistry)
		{
			if (!pair.second || (!panels.empty() && std::find(panels.begin(), panels.end(), pair.first) == panels.end())) continue;
			std::vector<EditorDraft> drafts;
			pair.second->CollectDrafts(shell, drafts);
			for (auto& draft : drafts)
			{
				if (draft.Key.empty() || !seen.emplace(draft.Key).second) continue;
				AssetCopy info;
				info.Panel = pair.first;
				info.Key = draft.Key;
				info.Label = draft.Label.empty() ? draft.Key : draft.Label;
				info.Revision = draft.Revision;
				result.push_back({std::move(info), std::move(draft)});
			}
		}
		std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.Info.Key < b.Info.Key; });
		return result;
	}

	void Start(const fs::path& root)
	{
		std::error_code ec;
		fs::create_directories(root, ec);
		if (ec) return;
		const auto pid = std::to_string(GetCurrentProcessId());
		Directory = root / ("session-" + pid + "-" + std::to_string(Clock::now().time_since_epoch().count()));
		if (!fs::create_directory(Directory, ec)) return;
		Active = std::make_unique<Lease>(Directory);
		Enabled = Active->Token != INVALID_HANDLE_VALUE;
		if (!Enabled) return;
		for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
		{
			const auto folder = it->path();
			if (folder == Directory || folder.filename().u8string().rfind("session-", 0) != 0 ||
				it->is_symlink(ec) || !it->is_directory(ec)) continue;
			auto lease = std::make_unique<Lease>(folder);
			if (lease->Token == INVALID_HANDLE_VALUE) continue;
			const auto before = Recoverable.size();
			std::error_code scan;
			for (fs::directory_iterator file(folder, scan); !scan && file != end; file.increment(scan))
			{
				if (file->path().extension() != ".wedraft" || file->is_symlink(scan) || !file->is_regular_file(scan)) continue;
				AssetCopy copy;
				if (ReadCopy(file->path(), copy, nullptr)) Recoverable.push_back(std::move(copy));
				else WLD_CORE_WARN("[drafts] Unreadable recovery file retained: {}", file->path().u8string());
			}
			if (Recoverable.size() > before) Previous.emplace_back(std::move(lease));
		}
		std::sort(Recoverable.begin(), Recoverable.end(), [](const auto& a, const auto& b) { return a.Date > b.Date; });
		// Old sessions may have captured the same level through several views.
		// Keep one choice per document; leave older files untouched on disk.
		std::set<std::string> levels;
		Recoverable.erase(std::remove_if(Recoverable.begin(), Recoverable.end(), [&](const auto& item) {
			return item.Panel == SlotPanel && !levels.emplace(AsciiLowerCopy(item.Key)).second;
		}), Recoverable.end());
		AutoOffer = !Recoverable.empty();
	}

	void Retire(const std::string& identity)
	{
		if (Job.valid()) Retired.insert(identity);
		const auto old = Written.find(identity);
		if (old == Written.end()) return;
		std::error_code ec;
		fs::remove(old->second.File, ec);
		if (!ec) Written.erase(old);
	}

	void Poll(EditorShell& shell, bool finish)
	{
		if (!Job.valid() || (!finish && Job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)) return;
		try
		{
			auto batch = Job.get();
			for (auto& record : batch)
			{
				const auto id = record.Identity();
				if (record.Date.empty())
				{
					if (LastFailure != id)
					{
						auto previous = Written.find(id);
						shell.PushNotice(Wui::Tr("notice.draft.failed", "Recovery copy failed. Save your work.") + " " + record.Label +
							(previous == Written.end() ? "" : " · " + previous->second.Date));
						LastFailure = id;
					}
					continue;
				}
				Written[id] = std::move(record);
				if (Retired.count(id)) Retire(id);
				if (LastFailure == id) LastFailure.clear();
			}
		}
		catch (const std::exception& e) { WLD_CORE_ERROR("[drafts] {}", e.what()); shell.PushNotice(Wui::Tr("notice.draft.failed", "Recovery copy failed. Save your work.")); }
		Retired.clear();
	}

	void Update(EditorShell& shell, bool finish)
	{
		Poll(shell, finish);
		if (!Enabled || Job.valid()) return;
		std::set<std::string> live;
		std::vector<std::pair<AssetCopy, std::string>> batch;
		auto drafts = Collect(shell);
		// The level already participates in the unsaved-document guard. Only
		// the recovery writer gets this extra item, never the panel-close list.
		if (!finish)
		{
			auto keepLevelCopy = [&]() {
				for (const auto& [id, item] : Written)
					if (item.Panel == SlotPanel) live.insert(id);
			};
			auto& document = shell.m_Editor.GetDocument();
			if (shell.IsReadOnlyMode() || shell.m_Editor.IsEditingPrefab() || shell.m_Editor.IsLoadingScene()
				|| shell.GetActiveScene() != document.GetScene())
				keepLevelCopy();
			else try
			{
				auto snapshot = Slots.Snapshot(document);
				if (!snapshot.empty())
				{
					DraftItem item;
					item.Info.Panel = SlotPanel;
					item.Info.Key = Slots.Key;
					item.Info.Label = std::string(WorkbenchDraft::Text("Level materials · ", "关卡材质 · "))
						+ document.GetPath().stem().u8string();
					item.Info.Revision = ContentTag(snapshot);
					item.Actions.Snapshot = [data = std::move(snapshot)]() mutable { return std::move(data); };
					drafts.emplace_back(std::move(item));
				}
			}
			catch (const std::exception& e)
			{
				keepLevelCopy();
				WLD_CORE_WARN("[drafts] Level material snapshot failed: {}", e.what());
				if (LastFailure != SlotPanel)
					shell.PushNotice(Wui::Tr("notice.draft.failed", "Recovery copy failed. Save your work."));
				LastFailure = SlotPanel;
			}
		}
		for (auto& item : drafts)
		{
			auto& record = item.Info;
			const auto identity = record.Identity();
			live.insert(identity);
			auto old = Written.find(identity);
			if (old != Written.end() && old->second.Revision == record.Revision) continue;
			if (finish || !item.Actions.Snapshot) continue;
			record.Date = Stamp();
			record.File = old != Written.end() ? old->second.File : Directory / (std::to_string(++Sequence) + ".wedraft");
			std::string snapshot;
			try { snapshot = item.Actions.Snapshot(); }
			catch (const std::exception& e) { WLD_CORE_ERROR("[drafts] {}: {}", record.Label, e.what()); }
			batch.emplace_back(std::move(record), std::move(snapshot));
		}
		std::vector<std::string> stale;
		for (const auto& pair : Written) if (!live.count(pair.first)) stale.push_back(pair.first);
		for (const auto& id : stale) Retire(id);
		if (!batch.empty())
			Job = std::async(std::launch::async, [batch = std::move(batch)]() mutable {
				std::vector<AssetCopy> saved;
				for (auto& pair : batch)
				{
					if (!WriteCopy(pair.first, pair.second)) pair.first.Date.clear();
					saved.push_back(std::move(pair.first));
				}
				return saved;
			});
	}

	bool RestoreLevel(EditorShell& shell, const AssetCopy& copy, const std::string& bytes, bool allowOpen)
	{
		using WorkbenchDraft::Text;
		auto& document = shell.m_Editor.GetDocument();
		try
		{
			if (shell.IsReadOnlyMode() || shell.m_Editor.IsEditingPrefab() || shell.m_Editor.IsLoadingScene())
				Error = Text("Stop play or leave prefab editing first.", "请先停止运行或退出预制体编辑。");
			else if (LevelKey(document) != copy.Key)
			{
				const auto path = RecoveryLevelPath(copy.Key);
				if (!allowOpen || path.empty() || !fs::is_regular_file(path) || document.IsDirty()
					|| shell.PendingFields(EditorShell::SceneEditKey(document.GetScene().get())))
					Error = Text("Open the target level first. The copy was kept.", "请先打开目标关卡，副本已保留。");
				else
				{
					LevelSlotRecovery::Decode(copy, bytes);
					QueuedSlotCopy = copy.File;
					shell.OpenScene(path);
					Recovering = false;
				}
			}
			else
			{
				Slots.Observe(document);
				if (LevelSlotRecovery::Restore(shell, document, copy, bytes, ComparedVersion, Error))
				{
					Poll(shell, true);
					Update(shell, false);
					Poll(shell, true);
					const auto saved = Written.find(copy.Identity());
					if (saved != Written.end() && !Slots.Payload.empty() && saved->second.Revision == ContentTag(Slots.Payload))
						return true;
					Error = Text("Recovered in memory. The previous copy was kept.", "已恢复到内存，原副本仍保留。");
				}
				else if (Error.empty()) Error = Text("Invalid material data. The copy was kept.", "材质数据无效，副本已保留。");
			}
		}
		catch (const std::exception& e)
		{
			WLD_CORE_WARN("[drafts] Recover level materials: {}", e.what());
			Error = Text("Could not recover level materials. The copy was kept.", "无法恢复关卡材质，副本已保留。");
		}
		return false;
	}

	~DraftController()
	{
		if (Job.valid()) Job.wait();
		Active.reset();
		if (!Directory.empty())
		{
			std::error_code ec;
			fs::remove(Directory / "session.lock", ec);
			fs::remove(Directory, ec); // Only removes an empty directory.
		}
	}
};

EditorPanel* EditorShell::FindEditorPanel(const std::string& id) const
{
	auto it = m_PanelRegistry.find(id);
	return it == m_PanelRegistry.end() ? nullptr : it->second.get();
}

bool EditorShell::HasAssetDraft(const std::string& path) const
{
	auto drafts = DraftController::Collect(*const_cast<EditorShell*>(this));
	return std::any_of(drafts.begin(), drafts.end(), [&](const auto& d) {
		return d.Info.Key == path || _stricmp(d.Info.Key.c_str(), path.c_str()) == 0;
	});
}

bool EditorShell::IsSceneDirty() const { return m_Editor.GetDocument().IsDirty(); }
bool EditorShell::SaveOpenScene() { return m_Editor.SaveScene(); }
uint64_t EditorShell::SceneDocumentRevision() const { return m_Editor.GetDocument().Revision(); }

void EditorShell::TickDrafts()
{
	if (m_LauncherMode) return;
	if (!m_DraftController)
	{
		m_DraftController = std::make_shared<DraftController>();
		// WuiLayoutStore already isolates personal and project directories. Include
		// both the layout filename and the project in sandboxed test sessions.
		auto recovery = m_LayoutPath.parent_path() / "recovery" /
			std::to_string(ContentTag(Paths::ProjectDir().lexically_normal().generic_u8string()));
		if (const char* layout = std::getenv("WLD_WUI_LAYOUT_PATH"); layout && *layout)
			recovery = m_WorkspacePresetDir.parent_path() / "recovery" / recovery.filename();
		m_DraftController->Start(recovery);
		if (!m_DraftController->Enabled) PushNotice(Wui::Tr("notice.draft.unavailable", "Local recovery is unavailable. Check folder permissions."));
	}
	auto& state = *m_DraftController;
	auto& document = m_Editor.GetDocument();
	if (state.Enabled && !IsReadOnlyMode() && !m_Editor.IsEditingPrefab() && !m_Editor.IsLoadingScene()
		&& document.GetScene() == GetActiveScene())
	{
		try { state.Slots.Observe(document); }
		catch (const std::exception& e) { WLD_CORE_WARN("[drafts] Level baseline: {}", e.what()); }
	}
	if (!state.QueuedSlotCopy.empty() && m_PendingOpenDocument.empty() && !m_Editor.IsLoadingScene()
		&& !m_Editor.ShowUnsavedModal() && !m_Editor.ShowErrorModal())
	{
		const auto pending = std::exchange(state.QueuedSlotCopy, fs::path{});
		const auto item = std::find_if(state.Recoverable.begin(), state.Recoverable.end(),
			[&](const auto& candidate) { return candidate.File == pending; });
		AssetCopy checked;
		std::string bytes;
		if (item != state.Recoverable.end() && ReadCopy(pending, checked, &bytes)
			&& checked.Identity() == item->Identity() && checked.Revision == item->Revision
			&& state.RestoreLevel(*this, checked, bytes, false))
		{
			std::error_code ec;
			fs::remove(pending, ec);
			if (!ec) state.Recoverable.erase(item);
			PushNotice(WorkbenchDraft::Text("Level materials recovered. Save to keep them.", "关卡材质已恢复，请保存关卡以保留修改。"));
		}
		else if (item != state.Recoverable.end())
		{
			state.Selected = static_cast<size_t>(item - state.Recoverable.begin());
			state.Recovering = true;
			if (state.Error.empty()) state.Error = WorkbenchDraft::Text("The recovery copy is unavailable.", "恢复副本不可用。");
		}
	}
	const auto now = Clock::now();
	if (now >= state.Next)
	{
		state.Update(*this, false);
		state.Next = now + std::chrono::seconds(2);
	}
	if (state.AutoOffer && !m_StartupRestorePending && !RestorePromptVisible() && !m_Editor.ShowUnsavedModal()
		&& !m_Editor.IsLoadingScene() && !m_Editor.ShowErrorModal() && m_PendingOpenDocument.empty()
		&& m_Ctx && !m_Ctx->Modal() && state.Pending.empty()) ReviewRecovery();
}

void EditorShell::FinishDrafts()
{
	if (m_DraftController) m_DraftController->Update(*this, true);
}

bool EditorShell::DraftModalOpen() const
{
	return m_DraftController && (m_DraftController->Recovering || !m_DraftController->Pending.empty()
		|| !m_DraftController->PlacementAsset.empty());
}

bool EditorShell::RequestPrefabPlacement(const std::string& path, uint64_t parentId, std::string* message)
{
	if (DraftModalOpen() || IsReadOnlyMode() || path.empty()) return false;
	if (!HasAssetDraft(path)) return m_Editor.InstantiatePrefabAsset(path, message, parentId);
	if (!m_DraftController || !GetActiveScene()) return false;
	auto& state = *m_DraftController;
	state.PlacementAsset = path;
	state.PlacementParent = parentId;
	state.PlacementScene = GetActiveScene();
	state.Error.clear();
	if (auto* target = WorkspaceNativeWindow(DialogWindow())) target->Focus();
	return true;
}

void EditorShell::ReviewRecovery()
{
	if (!m_DraftController || m_DraftController->Recoverable.empty())
	{
		PushNotice(Wui::Tr("notice.draft.empty", "There are no recovery copies for this project."));
		return;
	}
	auto& state = *m_DraftController;
	if (!state.Pending.empty() || !state.PlacementAsset.empty()) return;
	state.AutoOffer = false;
	state.ComparedVersion.clear();
	state.Error.clear();
	state.Recovering = true;
	state.Comparison = {};
	state.Scroll = 0;
	state.AskRemove = false;
	state.Selected = 0;
}

bool EditorShell::InterceptDrafts(const std::vector<std::string>& panels, const std::function<void()>& resume)
{
	if (DraftModalOpen()) return true;
	if (panels.empty() || std::find(panels.begin(), panels.end(), "settings") != panels.end())
	{
		auto* settings = dynamic_cast<SettingsPanel*>(FindEditorPanel("settings"));
		std::string message;
		if (settings && !settings->FlushBeforeClose(&message))
		{
			PushNotice(message);
			if (m_Ctx) AiActivatePanel("settings", nullptr);
			return true;
		}
	}
	if (!m_DraftController) return false;
	auto& state = *m_DraftController;
	const auto documents = LastDocumentViews(panels);
	if (!panels.empty() && documents.empty()) return false;
	for (auto& item : DraftController::Collect(*this, documents))
	{
		// Closing a secondary view must not discard an active full-mode document.
		auto* prefab = PrefabPanelById(item.Info.Panel);
		if (!panels.empty() && prefab && prefab->IsFullEdit()) continue;
		state.Pending.push_back(std::move(item.Info));
	}
	if (state.Pending.empty()) return false;
	state.Scroll = 0;
	state.Error.clear();
	state.Resume = resume;
	if (auto* target = WorkspaceNativeWindow(DialogWindow())) target->Focus();
	return true;
}


void EditorShell::DrawDraftModal(Wui::WuiContext& ctx)
{
	auto& state = *m_DraftController;
	const bool recovering = state.Recovering;
	const auto dialog = Wui::HashId(recovering ? "draft.recovery" : "draft.close");
	const bool chinese = Wui::GetLanguage().rfind("zh", 0) == 0;
	auto tr = [chinese](const char* zh, const char* en) -> std::string { return chinese ? zh : en; };
	if (!state.PlacementAsset.empty())
	{
		const auto id = Wui::HashId("prefab.place.version");
		ctx.SetModal(id);
		Wui::WuiRect frame;
		bool escape = false;
		if (Wui::BeginModalFrame(ctx, {id, tr("选择放置的预制体版本", "Choose prefab version"),
			{std::min(552.0f, std::max(320.0f, ctx.ViewportSize().x - 24)), 216}}, &frame, &escape, m_Theme))
		{
			const Wui::WuiRect name {frame.X + 16, frame.Y + 44, frame.W - 32, 24};
			Wui::LiteralLabel(ctx, name, Wui::EllipsizeMiddleToWidth(ctx, state.PlacementAsset, name.W, m_Theme.FontSizeBody),
				m_Theme.TextBright, m_Theme.FontSizeBody);
			Wui::Tooltip(ctx, name, state.PlacementAsset);
			Wui::LabelWrapped(ctx, {name.X, name.Y + 32}, state.Error.empty()
				? tr("使用已保存版本会保留当前草稿。", "Using the saved version keeps your draft.") : state.Error,
				name.W, state.Error.empty() ? m_Theme.Text : m_Theme.Warning, m_Theme.FontSizeBody, m_Theme, 3);
			const Wui::ModalButtonDesc choices[] = {
				{tr("保存并放置", "Save and place"), Wui::HashId("prefab.place.save")},
				{tr("使用已保存版本", "Use saved"), Wui::HashId("prefab.place.saved")},
				{tr("取消", "Cancel"), Wui::HashId("prefab.place.cancel")}
			};
			const int choice = Wui::ModalButtons(ctx, frame, choices, 3, m_Theme);
			Wui::EndModalFrame(ctx);
			if (!escape && choice < 0) return;
			if (!escape && (choice == 0 || choice == 1))
			{
				const auto scene = state.PlacementScene.lock();
				if (!scene || scene != GetActiveScene() || IsReadOnlyMode())
				{
					state.Error = tr("放置目标已更改，请取消后重新选择。", "Target changed. Cancel and try again.");
					return;
				}
				if (choice == 0)
				{
					auto* panel = PrefabPanelById("prefab:" + state.PlacementAsset);
					if (!panel || panel->IsFullEdit())
					{
						state.Error = tr("请先返回关卡并检查草稿。", "Return to the level and check the draft.");
						return;
					}
					if (panel->HasUnsavedChanges() && !panel->SaveToDisk(&state.Error)) return;
				}
				if (!m_Editor.InstantiatePrefabAsset(state.PlacementAsset, &state.Error, state.PlacementParent)) return;
			}
		}
		state.PlacementAsset.clear();
		state.PlacementScene.reset();
		state.Error.clear();
		ctx.ClearModal();
		return;
	}
	const auto title = recovering ? tr("恢复未保存的资产", "Recover unsaved assets") :
		tr("关闭前检查未保存的资产", "Review unsaved assets");
	bool escape = false;
	Wui::WuiRect frame;
	ctx.SetModal(dialog);
	const auto size = ctx.ViewportSize();
	const auto width = std::min(640.0f, std::max(320.0f, size.x - 24));
	const auto height = std::min(420.0f, std::max(240.0f, size.y - 32));
	if (!Wui::BeginModalFrame(ctx, {dialog, title, {width, height}}, &frame, &escape, m_Theme))
	{
		state.Pending.clear();
		state.Recovering = false;
		state.Resume = {};
		ctx.ClearModal();
		return;
	}
	auto& list = recovering ? state.Recoverable : state.Pending;
	const auto hint = recovering ? tr("恢复到草稿，不会写入原文件。可从“文件”菜单再次打开。",
		"Recover to a draft. Original files stay unchanged. Reopen from File.") :
		tr("逐项选择保存或放弃。取消将继续编辑。", "Choose Save or Discard for each asset. Cancel to keep editing.");
	const float x = frame.X + 16.0f;
	const float w = frame.W - 32.0f;
	Wui::LiteralLabel(ctx, {x, frame.Y + 40, w, 24}, hint, m_Theme.TextMuted, m_Theme.FontSizeBody);
	const float rowHeight = 48;
	const auto full = static_cast<float>(list.size()) * rowHeight;
	const Wui::WuiRect box {x, frame.Y + 72, w - 16, std::max(48.0f, frame.H - 184)};
	state.Scroll = std::clamp(state.Scroll, 0.0f, std::max(0.0f, full - box.H));
	Wui::BeginScrollArea(ctx, box, full, state.Scroll, m_Theme, Wui::HashId("draft.list"));
	for (size_t i = 0; i < list.size(); ++i)
	{
		const float y = box.Y + i * rowHeight - state.Scroll;
		if (y + rowHeight <= box.Y || y >= box.Y + box.H) continue;
		auto& entry = list[i];
		const auto button = Wui::HashId(("draft.item." + std::to_string(i)).c_str());
		const bool selected = i == state.Selected;
		const auto action = recovering ? (selected ? tr("已选择", "Selected") : tr("选择", "Select")) :
			(entry.Discard ? tr("放弃", "Discard") : tr("保存", "Save"));
		if (Wui::Button(ctx, button, {box.X + box.W - 88, y + 8, 84, 28}, action, m_Theme))
		{
			if (recovering) state.Selected = i;
			else entry.Discard = !entry.Discard;
			state.AskRemove = false;
			state.Error.clear();
			state.Comparison = {};
		}
		if (recovering && Wui::Button(ctx, Wui::HashId(("draft.compare." + std::to_string(i)).c_str()),
			{box.X + box.W - 168, y + 8, 72, 28}, tr("比较", "Compare"), m_Theme))
		{
			state.Selected = i;
			state.AskRemove = false;
			state.Error.clear();
			state.Comparison = {};
			AssetCopy checked;
			std::string bytes;
			try
			{
				if (ReadCopy(entry.File, checked, &bytes) && checked.Identity() == entry.Identity() && checked.Revision == entry.Revision)
					state.Comparison = entry.Panel == SlotPanel
						? LevelSlotRecovery::Compare(entry, bytes, m_Editor.GetDocument().GetScene()->GetContext(), state.ComparedVersion)
						: Editor::CompareRecovery(entry.Key, bytes);
			}
			catch (const std::exception& ex) { WLD_CORE_WARN("[drafts] Compare: {}", ex.what()); }
			if (state.Comparison.Status.empty())
				state.Error = tr("无法比较，副本已保留。", "Cannot compare. The copy was kept.");
		}
		const float available = box.W - (recovering ? 176 : 96);
		const auto name = entry.Label == entry.Key ? entry.Key.substr(entry.Key.find_last_of("/\\") + 1) : entry.Label;
		Wui::LiteralLabel(ctx, {x, y, available, 24}, Wui::EllipsizeMiddleToWidth(ctx, name, available, m_Theme.FontSizeBody),
			recovering && selected ? m_Theme.Accent : m_Theme.TextBright, m_Theme.FontSizeBody);
		const auto subtitle = (recovering ? entry.Date + "  ·  " : "") + entry.Key;
		Wui::LiteralLabel(ctx, {x, y + 22, available, 20}, Wui::EllipsizeMiddleToWidth(ctx, subtitle, available, m_Theme.FontSizeSmall), m_Theme.TextMuted, m_Theme.FontSizeSmall);
		Wui::Tooltip(ctx, {x, y, available, 44}, subtitle);
	}
	Wui::EndScrollArea(ctx);
	if (full > box.H)
		Wui::ScrollBar(ctx, Wui::HashId("draft.list.bar"), {x + w - 12, box.Y, 12, box.H}, full, box.H, state.Scroll, m_Theme);
	if (!state.Error.empty())
		Wui::LabelWrapped(ctx, {x, box.Y + box.H + 4}, state.Error, w, m_Theme.Warning, m_Theme.FontSizeSmall, m_Theme, 3);
	else if (recovering && !state.Comparison.Status.empty())
	{
		const auto& cmp = state.Comparison;
		const Wui::WuiRect status {x, box.Y + box.H + 4, w, 20};
		Wui::LiteralLabel(ctx, status, cmp.Status, cmp.Conflict ? m_Theme.Warning : m_Theme.Text, m_Theme.FontSizeSmall);
		auto line = [&](float offset, const std::string& prefix, const std::string& text, const std::string& summary) {
			if (text.empty()) return;
			const Wui::WuiRect row {x, status.Y + offset, w, 20};
			Wui::LiteralLabel(ctx, row, Wui::EllipsizeMiddleToWidth(ctx, prefix + (summary.empty() ? text : summary), w, m_Theme.FontSizeSmall), m_Theme.Text, m_Theme.FontSizeSmall);
			Wui::Tooltip(ctx, row, text);
		};
		line(20, tr("磁盘  ", "Disk  "), cmp.DiskLine, cmp.DiskSummary);
		line(40, tr("草稿  ", "Draft  "), cmp.DraftLine, cmp.DraftSummary);
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("draft.comparison");
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "status";
		node.Rect = status;
		node.Label = cmp.Status;
		node.Value = cmp.DiskLine + "\n" + cmp.DraftLine;
		node.Interactive = false;
		Wui::WuiAccessibility::Get().Register(node);
	}
	const bool discarding = std::any_of(state.Pending.begin(), state.Pending.end(), [](const auto& d) { return d.Discard; });
	const Wui::ModalButtonDesc recover[] = {
		{tr("恢复所选", "Recover"), Wui::HashId("draft.restore")},
		{state.AskRemove ? tr("确认丢弃", "Confirm") : tr("丢弃副本", "Discard copy"), Wui::HashId("draft.remove")},
		{tr("稍后", "Later"), Wui::HashId("draft.later")}
	};
	const Wui::ModalButtonDesc confirm[] = {
		{discarding ? tr("按选择处理", "Apply choices") : tr("全部保存", "Save all"), Wui::HashId("draft.save")},
		{state.AskRemove ? tr("确认全部放弃", "Confirm discard") : tr("全部放弃", "Discard all"), Wui::HashId("draft.discard")},
		{tr("取消", "Cancel"), Wui::HashId("draft.cancel")}
	};
	const int action = Wui::ModalButtons(ctx, frame, recovering ? recover : confirm, 3, m_Theme);
	Wui::EndModalFrame(ctx);
	if (action == 2 || escape)
	{
		state.Pending.clear();
		state.Resume = {};
		state.Recovering = state.AskRemove = false;
		ctx.ClearModal();
		return;
	}
	if (action < 0 || list.empty()) return;
	if (action == 1 && !state.AskRemove)
	{
		state.AskRemove = true;
		state.Error = recovering ? tr("此操作只删除所选恢复副本。再次点击确认。", "Click again to remove only this copy.") :
			tr("未保存的更改将丢失。再次点击确认。", "Unsaved changes will be lost. Click again to confirm.");
		return;
	}
	state.AskRemove = false;
	state.Error.clear();
	if (recovering)
	{
		auto record = list.at(state.Selected);
		if (action == 0)
		{
			AssetCopy checked;
			std::string data;
			if (!ReadCopy(record.File, checked, &data) || checked.StoredIdentity() != record.StoredIdentity() ||
				checked.Revision != record.Revision)
			{
				state.Error = tr("无法读取此副本或找不到原编辑器。副本已保留。", "Unreadable copy or editor unavailable. The copy was kept.");
				return;
			}
			if (record.Panel == SlotPanel)
			{
				if (!state.RestoreLevel(*this, record, data, true))
				{
					if (!state.QueuedSlotCopy.empty()) ctx.ClearModal();
					return;
				}
			}
			else
			{
				if (HasAssetDraft(record.Key))
				{
					state.Error = tr("已有同名草稿。请先处理当前版本。", "This asset already has a draft. Resolve it first.");
					return;
				}
				bool restored = false;
				try { restored = RestorePanelDraft(record.Panel, record.Key, data, state.Error); }
				catch (const std::exception& exception) { state.Error = exception.what(); }
				if (!restored)
				{
					if (state.Error.empty()) state.Error = tr("无法恢复。请检查原文件与版本。", "Could not recover. Check source and version.");
					return;
				}
				// Keep the last durable copy until the new session takes responsibility.
				state.Poll(*this, true);
				state.Update(*this, false);
				state.Poll(*this, true);
				if (!state.Written.count(record.Identity()))
				{
					state.Error = tr("已载入草稿，原恢复副本仍保留。", "Draft loaded. Previous recovery file retained.");
					AiActivatePanel(record.Panel, nullptr);
					return;
				}
				AiActivatePanel(record.Panel, nullptr);
			}
		}
		std::error_code ec;
		fs::remove(record.File, ec);
		if (ec) { state.Error = record.File.u8string() + " · " + ec.message(); return; }
		list.erase(list.begin() + state.Selected);
		state.Comparison = {};
		state.Selected = 0;
		state.Scroll = 0;
		if (list.empty()) { state.Recovering = false; ctx.ClearModal(); }
		return;
	}

	// Save first. A failed write must not throw away any remaining draft.
	if (action == 1) for (auto& item : list) item.Discard = true;
	std::stable_partition(list.begin(), list.end(), [](const auto& d) { return !d.Discard; });
	while (!list.empty())
	{
		auto& item = list.front();
		auto resolve = [&]() -> EditorDraft {
			for (auto& entry : DraftController::Collect(*this, {item.Panel}))
				if (entry.Info.Key == item.Key) return std::move(entry.Actions);
			return {};
		};
		auto doc = resolve();
		if (!doc.Key.empty())
		{
			if (doc.Revision != item.Revision)
			{
				item.Revision = doc.Revision;
				item.Discard = false;
				state.Error = tr("内容已变化，请重新确认。", "Content changed. Review again.");
				return;
			}
			if (item.Discard)
			{
				// Full editing lends the panel's scene and history to the host.
				// Restore the suspended level before releasing the staged prefab.
				if (auto* prefab = PrefabPanelById(item.Panel); prefab && prefab->IsFullEdit())
				{
					const auto key = SceneEditKey(m_Editor.GetDocument().GetScene().get());
					if ((key && PendingFields(key)) || IsReadOnlyMode())
					{
						state.Error = tr("请先取消关闭，停止运行并处理未完成的输入。",
							"Cancel closing, stop play and resolve unfinished fields first.");
						return;
					}
					m_Editor.ClosePrefab();
					if (prefab->IsFullEdit())
					{
						state.Error = tr("暂时无法返回关卡，已保留预制体草稿。",
							"Could not return to the level. The prefab draft was kept.");
						return;
					}
				}
				if (doc.Discard) doc.Discard();
			}
			else if (!doc.Save || !doc.Save(state.Error))
			{
				if (state.Error.empty()) state.Error = tr("未保存，请取消后检查原稿。", "Not saved. Cancel and review the draft.");
				return;
			}
			if (!resolve().Key.empty())
			{
				state.Error = tr("仍有未处理的更改，已保留草稿。", "Changes are still pending. The draft was kept.");
				return;
			}
		}
		state.Retire(item.Identity());
		list.erase(list.begin());
	}
	auto resume = std::exchange(state.Resume, {});
	ctx.ClearModal();
	if (resume) resume();
}
}
