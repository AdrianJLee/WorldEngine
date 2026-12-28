#pragma once

#include "WUI/UiDocumentMerge.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace World
{
	// Editor UI thread only. All authors of one canonical file use this session.
	// A snapshot for asynchronous work is a copy of Document() and Revision().
	class UiDocumentSession final : public std::enable_shared_from_this<UiDocumentSession>
	{
	public:
		using Ptr = std::shared_ptr<UiDocumentSession>;
		using Path = std::filesystem::path;
		using Doc = UI::UiDocument;
		enum class SaveState { NotWritten, AwaitingVerification, Verified };

		static bool IsLuau(const Path& path);
		static bool IsLayout(const Path& path);
		static Ptr Open(const Path& path, std::string* error = nullptr);
		static Ptr Find(const Path& path);
		// Includes drafts whose last panel has closed and proposals without a local edit.
		static std::vector<Ptr> PendingForProject(const Path& projectRoot);
		static Ptr Create(const Path& path, const Doc& document, std::string* error = nullptr);
		static Doc Starter(bool menu);

		const Path& File() const { return m_Path; }
		const Doc& Document() const { return m_Current.Document; }
		const std::string& Source() const { return m_Current.Text; }
		const std::string& Diagnostic() const { return m_Current.Error; }
		uint64_t Revision() const { return m_Revision; }
		bool Valid() const { return m_Current.Error.empty(); }
		bool TextInvalid() const { return !Valid() && !m_Current.Visual; }
		bool Dirty() const { return m_Written.has_value() || m_Current.Text != m_Disk.Text || m_Current.Visual; }
		SaveState LastSaveState() const { return m_SaveState; }
		const Path& RecoveryFile() const { return m_Recovery; }
		bool HasConflicts() const { return m_Pending.has_value(); }
		const std::vector<UiMergeConflict>& Conflicts() const { return m_Conflicts; }
		const std::string& ConflictSource() const { return m_ConflictSource; }

		bool Edit(const Doc& document, const std::string& name, uint64_t expectedRevision, std::string* error = nullptr);
		// A drag or property edit can span a revision change. Rebase only that
		// gesture on the live draft without replacing an incoming proposal.
		bool EditDelta(const Doc& before, const Doc& after, const std::string& name, std::string* error = nullptr);
		bool EditSource(const std::string& text, uint64_t expectedRevision, std::string* error = nullptr);
		using ProposalValidator = std::function<bool(const Doc&, std::string&)>;
		bool Propose(const Doc& base, const Doc& candidate, std::string* error = nullptr,
			ProposalValidator validate = {});
		bool Resolve(const UiMergeChoices& choices, uint64_t expectedRevision, std::string* error = nullptr);
		bool Refresh(std::string* error = nullptr);
		// BeginSave publishes only. VerifyWrite and Save never republish when an
		// earlier commit still needs to be reconciled with the file on disk.
		bool BeginSave(std::string* error = nullptr);
		bool VerifyWrite(std::string* error = nullptr);
		bool Save(std::string* error = nullptr);
		bool Discard(uint64_t expectedRevision, std::string* error = nullptr);

		bool CanUndo() const { return !m_Undo.empty(); }
		bool CanRedo() const { return !m_Redo.empty(); }
		bool Undo(std::string* error = nullptr);
		bool Redo(std::string* error = nullptr);

	private:
		friend class UiAssetOperations;
		friend class UiAssetReferences;
		static bool PrepareReferenceEdit(const Path& file, const std::string& original,
			const std::function<bool(Doc&)>& remap, std::string& changed, std::function<void()>& apply, std::string* error);
		static bool Relocate(const Path& from, const Path& to, const std::function<bool()>& move, std::string* error);
		static bool CopyLayout(const Path& source, const Path& target, std::string* error);
		static Ptr CreateSource(const Path& path, const Doc& document, const std::string& source, std::string* error);
		struct State
		{
			Doc Document;
			std::string Text;
			std::string Error;
			bool Visual = false; // An incomplete inspector row, never serialized.
		};
		struct Step { State Before, After; std::string Name; };
		struct Pending { State Base, Candidate; bool Disk = false; Path Recovery; ProposalValidator Validate; };

		explicit UiDocumentSession(Path path);
		State Parse(const std::string& source) const;
		bool Render(const State& origin, const Doc& document, State& out, std::string* error) const;
		bool Compare(const UiMergeChoices& choices, std::string* error, bool initialProposal = false);
		void Commit(State next, const std::string& name, bool record = true);
		void Retain();
		bool Navigate(std::vector<Step>& from, std::vector<Step>& to, bool undo, std::string* error);

		Path m_Path;
		bool m_Luau = false;
		uint64_t m_Revision = 1;
		State m_Disk, m_Current;
		SaveState m_SaveState = SaveState::Verified;
		std::optional<State> m_Written;
		Path m_Recovery;
		std::vector<Step> m_Undo, m_Redo;
		std::optional<Pending> m_Pending;
		std::vector<std::pair<Pending, std::string>> m_Deferred;
		std::vector<UiMergeConflict> m_Conflicts;
		std::string m_ConflictSource;
	};
}
