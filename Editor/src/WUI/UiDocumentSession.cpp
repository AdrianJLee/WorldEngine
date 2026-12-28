#include "WUI/UiDocumentSession.h"
#include "World/UI/UiNodeRemap.h"

#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiBinding.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace World
{
	namespace
	{
		using namespace UI;
		using Path = std::filesystem::path;
		struct Slot
		{
			std::weak_ptr<UiDocumentSession> Open;
			UiDocumentSession::Ptr Unsaved;
		};
		std::map<Path, Slot>& Sessions()
		{
			static std::map<Path, Slot> sessions;
			return sessions;
		}

		Path Canonical(const Path& path)
		{
			std::error_code ec;
			auto absolute = std::filesystem::weakly_canonical(path, ec);
			if (ec) absolute = path.lexically_normal();
#ifdef _WIN32
			auto native = absolute.native();
			std::transform(native.begin(), native.end(), native.begin(), [](wchar_t ch) { return std::towlower(ch); });
			return Path(native);
#else
			return absolute;
#endif
		}

		bool Fail(std::string* error, const std::string& message)
		{
			if (error) *error = message;
			return false;
		}

		bool Read(const Path& path, std::string& out, std::string* error)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream) return Fail(error, "Cannot read UI source: " + path.string());
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			if (stream.bad()) return Fail(error, "UI source read failed: " + path.string());
			out = buffer.str();
			return true;
		}

		struct Patch
		{
			size_t Start, End;
			std::string Text;
		};

		// yaml-cpp marks the start of each scalar. For edits to existing fields replace
		// only that token, and always verify the complete result through UiDocumentIO.
		bool PatchScalars(const std::string& text, const YAML::Node& raw, const YAML::Node& from,
			const YAML::Node& to, std::vector<Patch>& patches)
		{
			if (!from || !to || from.Type() != to.Type() || from.size() != to.size()) return false;
			if (from.IsMap())
			{
				for (const auto& item : from)
				{
					const auto key = item.first.Scalar();
					if (!PatchScalars(text, raw && raw.IsMap() ? raw[key] : YAML::Node(YAML::NodeType::Undefined),
						item.second, to[key], patches)) return false;
				}
				return true;
			}
			if (from.IsSequence())
			{
				for (size_t i = 0; i < from.size(); ++i)
					if (!PatchScalars(text, raw && raw.IsSequence() && i < raw.size() ? raw[i] : YAML::Node(YAML::NodeType::Undefined),
						from[i], to[i], patches)) return false;
				return true;
			}
			if (!from.IsScalar()) return false;
			if (from.Scalar() == to.Scalar()) return true;
			if (!raw || !raw.IsScalar() || raw.Mark().pos < 0) return false;
			size_t begin = static_cast<size_t>(raw.Mark().pos);
			if (begin >= text.size() || text[begin] == '>' || text[begin] == '|') return false;
			size_t end = begin;
			const char quote = text[begin];
			if (quote == '\'' || quote == '"')
			{
				for (++end; end < text.size(); ++end)
				{
					if (quote == '"' && text[end] == '\\') { ++end; continue; }
					if (text[end] != quote) continue;
					if (quote == '\'' && end + 1 < text.size() && text[end + 1] == quote) { ++end; continue; }
					++end;
					break;
				}
			}
			else if (text.compare(begin, raw.Scalar().size(), raw.Scalar()) == 0)
				end = begin + raw.Scalar().size();
			else
			{
				end = text.find_first_of(",]}\r\n#", begin);
				if (end == std::string::npos) end = text.size();
				while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
			}
			YAML::Emitter replacement;
			replacement << YAML::DoubleQuoted << to.Scalar();
			patches.push_back({ begin, end, replacement.c_str() });
			return end <= text.size() && end > begin;
		}

		std::string WriteYaml(const std::string& source, const UiDocument& original, const UiDocument& edited,
			bool scalarOnly = false)
		{
			if (UiDocumentsEquivalent(original, edited)) return source;
			std::string output = UiDocumentIO::Serialize(edited);
			std::vector<Patch> patches;
			const size_t bom = source.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
			const auto body = source.substr(bom);
			if (PatchScalars(body, YAML::Load(body), YAML::Load(UiDocumentIO::Serialize(original)), YAML::Load(output), patches))
			{
				std::sort(patches.begin(), patches.end(), [](const Patch& a, const Patch& b) { return a.Start > b.Start; });
				auto patched = source;
				size_t end = body.size();
				for (const auto& patch : patches)
				{
					if (scalarOnly && (patch.End > end || body[patch.Start] == '&' || body[patch.Start] == '*' ||
						body[patch.Start] == '!')) throw std::runtime_error("Shared or tagged YAML reference. Use an explicit path before moving.");
					patched.replace(bom + patch.Start, patch.End - patch.Start, patch.Text);
					end = patch.Start;
				}
				UiDocument check;
				if (UiDocumentIO::Parse(patched, check) && UiDocumentsEquivalent(check, edited)) return patched;
			}

			if (scalarOnly) throw std::runtime_error("Cannot safely patch the reference. Use a single explicit scalar or keep a copy at the old path.");
			// On a structural edit there may be no token for the inserted field.
			// Keep original comments, the BOM and newline convention in that case.
			std::string header = source.compare(0, 3, "\xef\xbb\xbf") == 0 ? "\xef\xbb\xbf" : "";
			std::istringstream lines(source.substr(header.size()));
			std::string line;
			while (std::getline(lines, line))
			{
				if (!line.empty() && line.back() == '\r') line.pop_back();
				char quote = 0;
				for (size_t i = 0; i < line.size(); ++i)
				{
					const char ch = line[i];
					if (quote == '"' && ch == '\\') { ++i; continue; }
					if (quote) { if (ch == quote) quote = 0; continue; }
					if (ch == '\'' || ch == '"') { quote = ch; continue; }
					if (ch == '#' && (i == 0 || std::isspace(static_cast<unsigned char>(line[i - 1]))))
					{
						header += line.substr(i) + "\n";
						break;
					}
				}
			}
			output.insert(0, header);
			if (source.find("\r\n") != std::string::npos)
			{
				std::string crlf;
				for (char ch : output) { if (ch == '\n') crlf += '\r'; crlf += ch; }
				output = std::move(crlf);
			}
			return output;
		}
	}

	bool UiDocumentSession::IsLuau(const Path& path)
	{
		std::string name = path.filename().u8string();
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return name.size() >= 8 && name.compare(name.size() - 8, 8, ".ui.luau") == 0;
	}

	bool UiDocumentSession::IsLayout(const Path& path)
	{
		std::string ext = path.extension().u8string();
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return ext == ".wui" || IsLuau(path);
	}

	UiDocumentSession::UiDocumentSession(Path path) : m_Path(std::move(path)), m_Luau(IsLuau(m_Path)) {}

	UiDocumentSession::Ptr UiDocumentSession::Find(const Path& path)
	{
		auto it = Sessions().find(Canonical(path));
		if (it == Sessions().end()) return {};
		auto session = it->second.Open.lock();
		if (!session) Sessions().erase(it);
		return session;
	}

	bool UiDocumentSession::Relocate(const Path& from, const Path& to, const std::function<bool()>& move,
		std::string* error)
	{
		const Path oldRoot = Canonical(from), newRoot = Canonical(to);
		struct Binding { Ptr Session; Path Old, New, File; };
		std::vector<Binding> changes;
		auto& slots = Sessions();
		for (const auto& [file, slot] : slots)
		{
			auto draft = slot.Open.lock();
			if (!draft) continue;
			const auto suffix = file.lexically_relative(oldRoot);
			const auto other = file.lexically_relative(newRoot);
			if (suffix.empty() || *suffix.begin() == "..")
			{
				if (!other.empty() && *other.begin() != "..")
					return Fail(error, "An open draft occupies the destination: " + file.u8string());
				continue;
			}
			if (draft->m_Written || (draft->m_Pending && !draft->m_Pending->Recovery.empty()))
				return Fail(error, "Verify the previous save before moving " + draft->File().u8string());
			std::string current;
			if (!Read(draft->File(), current, error)) return false;
			if (current != draft->m_Disk.Text)
			{
				const auto disk = draft->Parse(current);
				if (!disk.Error.empty() || disk.Document.DocumentKey.empty() ||
					disk.Document.DocumentKey != draft->m_Disk.Document.DocumentKey)
					return Fail(error, "UI source identity changed before the move: " + file.u8string());
			}
			Path destination = to;
			if (suffix != ".")
			{
				// Preserve actual case for display and case-sensitive package paths.
				const auto original = std::filesystem::absolute(draft->File()).lexically_normal();
				auto tail = original.end();
				for (auto part = suffix.begin(); part != suffix.end(); ++part)
				{
					if (tail == original.begin()) return Fail(error, "Cannot safely relocate an aliased layout.");
					--tail;
				}
				for (; tail != original.end(); ++tail) destination /= *tail;
			}
			changes.push_back({ draft, file, Canonical(destination), destination });
		}
		if (!move()) return false;
		for (auto& change : changes)
		{
			auto entry = slots.extract(change.Old);
			slots.erase(change.New); // an expired weak slot only
			entry.key() = std::move(change.New);
			slots.insert(std::move(entry));
			change.Session->m_Path = std::move(change.File);
			++change.Session->m_Revision;
		}
		return true;
	}

	std::vector<UiDocumentSession::Ptr> UiDocumentSession::PendingForProject(const Path& projectRoot)
	{
		std::vector<Ptr> pending;
		if (projectRoot.empty()) return pending;
		const auto root = Canonical(projectRoot);
		for (const auto& [file, slot] : Sessions())
		{
			if (!slot.Unsaved) continue;
			const auto relative = file.lexically_relative(root);
			if (!relative.empty() && !relative.is_absolute() && *relative.begin() != ".." && relative != ".")
				pending.push_back(slot.Unsaved);
		}
		return pending;
	}

	void UiDocumentSession::Retain()
	{
		auto& slot = Sessions()[Canonical(m_Path)];
		slot.Open = shared_from_this();
		slot.Unsaved = Dirty() || HasConflicts() ? shared_from_this() : nullptr;
	}

	UiDocumentSession::State UiDocumentSession::Parse(const std::string& source) const
	{
		State state;
		state.Text = source;
		if (m_Luau) UI::UiLuauDocument::Parse(source, state.Document, &state.Error);
		else UI::UiDocumentIO::Parse(source, state.Document, &state.Error);
		return state;
	}

	bool UiDocumentSession::PrepareReferenceEdit(const Path& path, const std::string& original,
		const std::function<bool(Doc&)>& remap, std::string& changed, std::function<void()>& apply, std::string* error)
	{
		// Work on private snapshots until the disk transaction and readback succeed.
		// Do not call Open/Refresh: those would register a tab or merge a changed
		// external source even if a different file later blocked the move.
		UiDocumentSession parser(path);
		auto disk = parser.Parse(original);
		const auto fail = [&](const std::string& message) { return Fail(error, path.u8string() + ": " + message); };
		if (!disk.Error.empty()) return fail("Cannot inspect this layout. Repair it or keep a copy at the old path. " + disk.Error);
		auto rewrite = [&](State& state) {
			auto next = state.Document;
			if (!remap(next)) return false;
			if (state.Visual || !state.Error.empty())
				throw std::runtime_error("Finish the incomplete UI field, save or discard this draft, then retry.");
			std::string text, why;
			if (parser.m_Luau)
			{
				if (!UI::UiLuauDocument::Rewrite(state.Text, next, text, &why)) throw std::runtime_error(why);
			}
			else text = WriteYaml(state.Text, state.Document, next, true);
			auto parsed = parser.Parse(text);
			if (!parsed.Error.empty() || !UI::UiDocumentsEquivalent(parsed.Document, next))
				throw std::runtime_error("Reference rewrite failed independent layout verification. Original retained.");
			state = std::move(parsed);
			return true;
		};
		try
		{
			const bool diskChanged = rewrite(disk);
			changed = disk.Text;
			auto session = Find(path);
			if (!session) return true;
			auto current = session->m_Current;
			const bool edited = rewrite(current);
			if (!session->Valid())
				return fail("Finish the incomplete UI field, save or discard this draft, then retry.");
			if (!diskChanged && !edited && session->m_Undo.empty() && session->m_Redo.empty() &&
				!session->m_Pending && session->m_Deferred.empty() && !session->m_Written) return true;
			auto undo = session->m_Undo, redo = session->m_Redo;
			bool history = false;
			for (auto* stack : { &undo, &redo })
				for (auto& step : *stack)
					for (auto* state : { &step.Before, &step.After })
						history |= rewrite(*state);
			const auto affected = [&](const State& state) {
				auto copy = state.Document;
				return !state.Error.empty() || remap(copy);
			};
			const auto pendingAffected = [&](const Pending& pending) {
				return affected(pending.Base) || affected(pending.Candidate);
			};
			if (!diskChanged && !edited && !history &&
				(!session->m_Written || !affected(*session->m_Written)) &&
				(!session->m_Pending || !pendingAffected(*session->m_Pending)) &&
				std::none_of(session->m_Deferred.begin(), session->m_Deferred.end(),
					[&](const auto& entry) { return pendingAffected(entry.first); })) return true;
			if (session->m_Pending || !session->m_Deferred.empty() || session->m_Written)
				return fail("Resolve pending edits or verification, then save or discard this draft before moving.");
			if (session->m_Disk.Text != original)
				return fail("An external version is waiting. Refresh and reconcile this layout, then retry.");
			// Relocate extracts this slot only after all callbacks have run. Avoid
			// canonicalizing the old path once its directory has already moved.
			auto& slot = Sessions().at(Canonical(path));
			apply = [session, &slot, disk = std::move(disk), current = std::move(current),
				undo = std::move(undo), redo = std::move(redo)]() mutable {
				session->m_Disk = std::move(disk);
				session->m_Current = std::move(current);
				session->m_Undo = std::move(undo);
				session->m_Redo = std::move(redo);
				++session->m_Revision;
				slot.Unsaved = session->Dirty() ? session : nullptr;
			};
			return true;
		}
		catch (const std::exception& ex) { return fail(ex.what()); }
	}

	UiDocumentSession::Ptr UiDocumentSession::Open(const Path& path, std::string* error)
	{
		if (auto existing = Find(path)) return existing;
		if (!IsLayout(path)) { Fail(error, "Use a .wui or .ui.luau file"); return {}; }
		std::string content;
		if (!Read(path, content, error)) return {};
		Ptr session(new UiDocumentSession(path));
		session->m_Current = session->m_Disk = session->Parse(content);
		session->Retain();
		if (!session->Valid()) Fail(error, session->Diagnostic());
		return session;
	}

	UiDocumentSession::Ptr UiDocumentSession::Create(const Path& path, const Doc& document, std::string* error)
	{
		if (!IsLayout(path) || Find(path))
		{
			Fail(error, "Choose a new .wui or .ui.luau path");
			return {};
		}
		try
		{
			std::error_code ec;
			if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
			if (ec) { Fail(error, ec.message()); return {}; }
			const auto source = IsLuau(path) ? UI::UiLuauDocument::Serialize(document) : UI::UiDocumentIO::Serialize(document);
			return CreateSource(path, document, source, error);
		}
		catch (const std::exception& ex) { Fail(error, ex.what()); return {}; }
	}

	UiDocumentSession::Ptr UiDocumentSession::CreateSource(const Path& path, const Doc& document,
		const std::string& source, std::string* error)
	{
		Ptr created(new UiDocumentSession(path));
		created->m_Current = created->Parse(source);
		if (!created->Valid() || !UI::UiDocumentsEquivalent(created->Document(), document))
		{
			Fail(error, created->Valid() ? "UI source failed semantic round-trip" : created->Diagnostic());
			return {};
		}
		const auto result = UI::UiDocumentIO::WriteSourceChecked(path, source, nullptr, error, &created->m_Recovery);
		if (result == UI::UiWriteResult::NotWritten) return {};
		created->m_SaveState = SaveState::AwaitingVerification;
		created->m_Disk = created->m_Current;
		created->m_Written = created->m_Current;
		created->Retain();
		if (result == UI::UiWriteResult::NeedsReview || !created->VerifyWrite(error)) return {};
		return created;
	}

	bool UiDocumentSession::CopyLayout(const Path& source, const Path& target, std::string* error)
	{
		auto draft = Open(source, error);
		if (!draft || !draft->Refresh(error)) return false;
		if (!draft->Valid() || draft->HasConflicts())
			return Fail(error, "Resolve UI layout errors or conflicts before creating a copy.");
		auto copy = draft->Document();
		if (!UI::RekeyUiDocument(copy, error)) return false;
		State rendered;
		if (!draft->Render(draft->m_Current, copy, rendered, error)) return false;
		return bool(CreateSource(target, copy, rendered.Text, error));
	}

	UiDocumentSession::Doc UiDocumentSession::Starter(bool menu)
	{
		Doc doc;
		doc.Screen = menu ? "Menu" : "HUD";
		doc.Theme = "ui/soft";
		doc.Design.Resolution = { 1920, 1080 };
		doc.Design.ScaleMode = UI::UiScaleMode::Responsive;
		doc.SafeArea.Enabled = true;
		UI::UiNode root;
		root.Id = "root"; root.Type = "Panel";
		root.Anchor.Min = root.Anchor.Max = menu ? glm::vec2(0.5f) : glm::vec2(0.0f);
		root.Anchor.Pivot = root.Anchor.Min;
		root.Anchor.Size = menu ? glm::vec2(400, 224) : glm::vec2(320, 104);
		if (!menu) root.Anchor.Offset = { 24, 24 };
		// A HUD overlays the world. Only the container background is suppressed;
		// actual controls continue to inherit the chosen game theme.
		if (!menu) root.Props = { { "bg", "#00000000" }, { "border", "#00000000" },
			{ "skin", "" }, { "shadowSize", "0" }, { "bevel", "0" } };
		root.Layout.Kind = UI::UiLayoutKind::Column;
		root.Layout.Gap = menu ? 24.0f : 12.0f;
		root.Layout.Padding[0] = root.Layout.Padding[2] = 24;
		root.Layout.Padding[1] = root.Layout.Padding[3] = menu ? 32.0f : 16.0f;
		UI::UiNode title;
		title.Type = "Label"; title.Id = "title";
		title.Props = { { "text", menu ? "Menu" : "Progress" }, { "grow", "1" },
			{ "responsive.minHeight", "20" }, { "wrap", "true" } };
		UI::UiNode control;
		control.Type = menu ? "Button" : "ProgressBar";
		control.Id = menu ? "action" : "progress";
		if (menu) control.Props = { { "label", "Button" } };
		else control.Props = { { "value", "0.5" } };
		control.Props.push_back({ "basis", menu ? "56" : "20" });
		root.Children = { std::move(title), std::move(control) };
		doc.Nodes.push_back(std::move(root));
		UI::EnsureUiDocumentIdentity(doc);
		return doc;
	}

	bool UiDocumentSession::Render(const State& origin, const Doc& document, State& out, std::string* error) const
	{
		try
		{
			std::vector<UI::UiValidationIssue> issues;
			if (!UI::ValidateUiDocument(document, &issues))
				return Fail(error, issues.empty() ? "Invalid layout" : issues[0].Path + ": " + issues[0].Message);
			std::string badBinding;
			document.ForEachNode([&](const UI::UiNode& node, const std::string& path)
			{
				if (node.Bind.empty() || !badBinding.empty()) return;
				for (const auto& binding : node.Bind)
				{
					UI::UiBindingSource source;
					std::string detail;
					if (UI::UiBinding::Parse(binding.Source, source, &detail)) continue;
					const auto* previous = m_Disk.Document.FindNode(node.Id);
					if (previous && std::any_of(previous->Bind.begin(), previous->Bind.end(), [&](const auto& old)
						{ return old.Target == binding.Target && old.Source == binding.Source; })) continue;
					badBinding = path + ".Bind." + binding.Target + ": " + detail;
					break;
				}
			});
			if (!badBinding.empty()) return Fail(error, badBinding);
			std::string text;
			if (m_Luau)
			{
				if (!UI::UiLuauDocument::Rewrite(origin.Text, document, text, error)) return false;
			}
			else
			{
				const auto original = origin.Visual ? Parse(origin.Text).Document : origin.Document;
				text = WriteYaml(origin.Text, original, document);
			}
			State verified = Parse(text);
			if (!verified.Error.empty()) return Fail(error, verified.Error);
			if (!UI::UiDocumentsEquivalent(verified.Document, document))
				return Fail(error, "Source round-trip changed the UI layout, bindings or actions");
			out = std::move(verified);
			return true;
		}
		catch (const std::exception& ex) { return Fail(error, ex.what()); }
	}

	void UiDocumentSession::Commit(State next, const std::string& name, bool record)
	{
		if (record && (m_Current.Text != next.Text || next.Visual || m_Current.Visual))
		{
			m_Undo.push_back({ m_Current, next, name });
			m_Redo.clear();
			size_t bytes = 0;
			for (size_t i = m_Undo.size(); i > 0; --i)
			{
				bytes += m_Undo[i - 1].Before.Text.size() + m_Undo[i - 1].After.Text.size();
				if (m_Undo.size() - i >= 96 || (bytes > 8 * 1024 * 1024 && i < m_Undo.size()))
				{
					m_Undo.erase(m_Undo.begin(), m_Undo.begin() + i);
					break;
				}
			}
		}
		m_Current = std::move(next);
		++m_Revision;
		Retain();
	}

	bool UiDocumentSession::Edit(const Doc& document, const std::string& name, uint64_t expectedRevision, std::string* error)
	{
		if (expectedRevision != Revision()) return Fail(error, "The shared UI draft changed. Review the refreshed document.");
		if (TextInvalid()) return Fail(error, Diagnostic());
		if (UI::UiDocumentsEquivalent(document, Document())) return true;
		State edited;
		std::string detail;
		if (!Render(m_Current, document, edited, &detail))
		{
			// Preserve half-entered bindings and other incomplete fields for repair.
			// Text editing is paused until the visual draft is valid or undone.
			edited = { document, m_Current.Text, detail, true };
		}
		Commit(std::move(edited), name);
		if (!Valid()) return Fail(error, Diagnostic());
		return !m_Pending || Compare({}, error);
	}

	bool UiDocumentSession::EditDelta(const Doc& before, const Doc& after, const std::string& name, std::string* error)
	{
		if (UI::UiDocumentsEquivalent(before, Document()))
			return Edit(after, name, Revision(), error);
		const auto delta = MergeUiDocuments(before, Document(), after);
		if (delta.Complete()) return Edit(delta.Document, name, Revision(), error);

		// A second UI surface touched the very same field during the gesture.
		// Review the local overlap first, then compare the original proposal
		// against the result. Neither set of edits is silently superseded.
		if (m_Pending) m_Deferred.emplace_back(std::move(*m_Pending), std::move(m_ConflictSource));
		m_Pending = Pending { { before, {}, {}, false }, { after, {}, {}, false }, false };
		m_ConflictSource = name;
		return Compare({}, error);
	}

	bool UiDocumentSession::EditSource(const std::string& text, uint64_t expectedRevision, std::string* error)
	{
		if (expectedRevision != Revision()) return Fail(error, "The shared UI draft changed. Review the refreshed source.");
		if (m_Current.Visual) return Fail(error, Diagnostic());
		if (text == m_Current.Text) return true;
		State next = Parse(text);
		if (!next.Error.empty()) next.Document = Document(); // Keep the last valid preview.
		Commit(std::move(next), "Source");
		if (!Valid()) return Fail(error, Diagnostic());
		return !m_Pending || Compare({}, error);
	}

	bool UiDocumentSession::Propose(const Doc& base, const Doc& candidate, std::string* error, ProposalValidator validate)
	{
		if (!Valid()) return Fail(error, Diagnostic());
		if (m_Pending) return Fail(error, "Review the pending changes before applying another proposal");
		if (base.DocumentKey != candidate.DocumentKey || base.FormatVersion != candidate.FormatVersion)
			return Fail(error, "Candidate does not belong to this UI document");
		std::string issue;
		if (validate && !validate(candidate, issue)) return Fail(error, issue);
		m_Pending = Pending { { base, {}, {}, false }, { candidate, {}, {}, false }, false, {}, std::move(validate) };
		m_ConflictSource = "Proposal";
		return Compare({}, error, true);
	}

	bool UiDocumentSession::Compare(const UiMergeChoices& choices, std::string* error, bool initialProposal)
	{
		if (!m_Pending) return true;
		if (!Valid()) return Fail(error, Diagnostic());
		const auto& incoming = *m_Pending;
		auto result = MergeUiDocuments(incoming.Base.Document, Document(), incoming.Candidate.Document, choices);
		auto previousConflicts = std::move(m_Conflicts);
		m_Conflicts = std::move(result.Conflicts);
		const State* origin = &m_Current;
		if (incoming.Disk)
		{
			// Replay visual deltas on the source that has handwritten edits. Two
			// competing non-layout changes require a separate explicit decision.
			State localProjection, diskProjection;
			const bool localCode = !Render(incoming.Base, Document(), localProjection, nullptr) ||
				localProjection.Text != Source();
			const bool diskCode = !Render(incoming.Base, incoming.Candidate.Document, diskProjection, nullptr)
				|| diskProjection.Text != incoming.Candidate.Text;
			if (!localCode) origin = &incoming.Candidate;
			else if (diskCode && Source() != incoming.Candidate.Text)
			{
				const std::string code = "Source (comments, formatting or script)";
				const auto choice = choices.find(code);
				if (choice == choices.end())
					m_Conflicts.push_back({ code, incoming.Base.Text, Source(), incoming.Candidate.Text });
				else if (choice->second == UiMergeChoice::Candidate) origin = &incoming.Candidate;
			}
		}
		auto pending = [&](const std::string& message)
		{
			++m_Revision;
			Retain();
			return Fail(error, message);
		};
		if (!m_Conflicts.empty()) return pending("Resolve the layout conflicts in the UI designer");
		State merged;
		std::string detail;
		if (!result.Error.empty() || !Render(*origin, result.Document, merged, &detail))
		{
			const std::string issue = result.Error.empty() ? detail : result.Error;
			auto selected = choices.find(issue);
			if (selected == choices.end() || selected->second != UiMergeChoice::Current)
			{
				const auto source = [](const State& side)
				{
					return side.Text.empty() ? UI::UiDocumentIO::Serialize(side.Document) : side.Text;
				};
				m_Conflicts.push_back({ issue, source(incoming.Base), Source(), source(incoming.Candidate), true });
				return pending(issue);
			}
			merged = m_Current;
		}
		// Recheck the actual choice, not just the originally submitted layout.
		// A rejected first submission must not leave a phantom proposal. An
		// invalid resolution keeps the previous conflict list for another choice.
		if (incoming.Validate && !incoming.Validate(merged.Document, detail))
		{
			m_Conflicts = std::move(previousConflicts);
			if (initialProposal)
			{
				m_Pending.reset();
				m_ConflictSource.clear();
			}
			return Fail(error, detail);
		}
		const bool external = incoming.Disk;
		bool recordDecision = false;
		if (external && !choices.empty())
		{
			// Undo an explicit choice against the same auto-merged baseline.
			// Reverting the whole comparison would also erase unrelated disk edits.
			UiMergeChoices keep;
			for (const auto& [path, choice] : choices) keep.emplace(path, UiMergeChoice::Current);
			const auto prior = MergeUiDocuments(incoming.Base.Document, Document(), incoming.Candidate.Document, keep);
			State beforeChoice;
			const auto& priorOrigin = keep.count("Source (comments, formatting or script)") ? m_Current : *origin;
			if (prior.Complete() && Render(priorOrigin, prior.Document, beforeChoice, nullptr) &&
				beforeChoice.Text != merged.Text)
			{
				m_Current = std::move(beforeChoice);
				recordDecision = true;
			}
		}
		if (external && incoming.Recovery.empty()) m_Disk = incoming.Candidate;
		m_Pending.reset();
		m_ConflictSource.clear();
		m_Conflicts.clear();
		if (!m_Deferred.empty())
		{
			m_Pending = std::move(m_Deferred.back().first);
			m_ConflictSource = std::move(m_Deferred.back().second);
			m_Deferred.pop_back();
		}
		// Disk changes never become local undo steps. Navigate replays only the
		// original local delta against this new baseline.
		Commit(std::move(merged), "Merge", !external || recordDecision);
		if (!m_Pending) return true;
		if (m_Pending->Disk)
		{
			std::string latest;
			if (!Read(m_Pending->Recovery.empty() ? m_Path : m_Pending->Recovery, latest, error)) return false;
			if (latest != m_Pending->Candidate.Text) return Refresh(error);
		}
		return Compare({}, error);
	}

	bool UiDocumentSession::Resolve(const UiMergeChoices& choices, uint64_t expectedRevision, std::string* error)
	{
		if (!m_Pending || expectedRevision != Revision())
			return Fail(error, "This preview is stale. Review the latest changes.");
		if (m_Pending->Disk)
		{
			std::string latest;
			if (!Read(m_Pending->Recovery.empty() ? m_Path : m_Pending->Recovery, latest, error)) return false;
			if (latest != m_Pending->Candidate.Text)
			{
				Refresh(error);
				return Fail(error, "The file changed during review. Check the updated comparison.");
			}
		}
		return Compare(choices, error);
	}

	bool UiDocumentSession::Refresh(std::string* error)
	{
		if (m_Written) return VerifyWrite(error);
		if (m_Pending && !m_Pending->Recovery.empty())
			return Fail(error, "Review the displaced UI source at " + m_Pending->Recovery.u8string());
		if (m_Pending && !m_Pending->Disk) return Fail(error, "Review the pending UI proposal");
		std::string latest;
		if (!Read(m_Path, latest, error)) return false;
		if (latest == m_Disk.Text)
		{
			if (m_Pending)
			{
				m_Pending.reset(); m_Conflicts.clear(); m_ConflictSource.clear();
				++m_Revision; Retain();
			}
			return true;
		}
		if (m_Pending && m_Pending->Candidate.Text == latest)
			return Fail(error, "Review the pending external changes");
		auto external = Parse(latest);
		if (!external.Error.empty()) return Fail(error, "Invalid external source: " + external.Error);
		if (!m_Disk.Document.DocumentKey.empty() && external.Document.DocumentKey != m_Disk.Document.DocumentKey)
			return Fail(error, "A different UI document now occupies this path. Keep a copy or discard this draft first.");
		if (!Dirty() || latest == Source())
		{
			m_Disk = external;
			m_Pending.reset(); m_Conflicts.clear(); m_ConflictSource.clear();
			Commit(std::move(external), "Reload", false);
			return true;
		}
		if (!Valid() || !m_Disk.Error.empty()) return Fail(error, "Repair the source before merging external edits");
		m_Pending = Pending { m_Disk, std::move(external), true };
		m_ConflictSource = m_Path.filename().string();
		return Compare({}, error);
	}

	bool UiDocumentSession::BeginSave(std::string* error)
	{
		if (m_Written) return Fail(error, "The previous UI write must be verified before saving again.");
		m_SaveState = SaveState::NotWritten;
		if (!Valid()) return Fail(error, Diagnostic());
		if (!Refresh(error)) return false;
		if (HasConflicts()) return Fail(error, "Resolve pending UI conflicts before saving");
		if (!Dirty()) { m_SaveState = SaveState::Verified; return true; }
		const auto result = UI::UiDocumentIO::WriteSourceChecked(m_Path, Source(), &m_Disk.Text, error, &m_Recovery);
		if (result == UI::UiWriteResult::NotWritten) return false;
		m_Written = m_Current;
		m_SaveState = SaveState::AwaitingVerification;
		++m_Revision;
		Retain();
		return result == UI::UiWriteResult::Written;
	}

	bool UiDocumentSession::VerifyWrite(std::string* error)
	{
		if (!m_Written) return m_SaveState == SaveState::Verified;
		const auto pending = [&](const std::string& reason)
		{
			return Fail(error, "UI write pending verification: " + reason +
				(m_Recovery.empty() ? "" : ". Retained file: " + m_Recovery.u8string()));
		};
		std::string text, detail;
		if (!Read(m_Path, text, &detail)) return pending(detail);
		auto verified = Parse(text);
		if (!verified.Error.empty()) return pending(verified.Error);
		if (text != m_Written->Text || !UI::UiDocumentsEquivalent(verified.Document, m_Written->Document))
		{
			if (!m_Recovery.empty() || verified.Document.DocumentKey.empty() ||
				verified.Document.DocumentKey != m_Written->Document.DocumentKey)
				return pending("destination changed; restore the intended source or keep a separate copy");
			// Another writer has published since our commit. Keep the local draft
			// and compare from the previous known baseline, without writing again.
			m_Written.reset();
			m_SaveState = SaveState::NotWritten;
			m_Pending = Pending { m_Disk, std::move(verified), true };
			m_ConflictSource = m_Path.filename().u8string();
			if (!Compare({}, error)) return false;
			return Fail(error, "The source changed after writing. Review the merged draft before saving again.");
		}
		if (!m_Recovery.empty())
		{
			std::string displaced;
			if (!Read(m_Recovery, displaced, &detail)) return pending(detail);
			if (displaced != m_Disk.Text)
			{
				auto other = Parse(displaced);
				if (!other.Error.empty() || other.Document.DocumentKey != m_Disk.Document.DocumentKey)
					return pending("the displaced source needs manual review");
				m_Pending = Pending { m_Disk, std::move(other), true, m_Recovery };
				m_ConflictSource = m_Recovery.filename().u8string();
			}
		}
		m_Disk = std::move(verified);
		m_Written.reset();
		m_SaveState = SaveState::Verified;
		++m_Revision;
		Retain();
		if (m_Pending && !Compare({}, error)) return false;
		if (Dirty()) return Fail(error, "An earlier version was verified. Review the remaining unsaved changes.");
		return true;
	}

	bool UiDocumentSession::Save(std::string* error)
	{
		if (m_Written) return VerifyWrite(error);
		return BeginSave(error) && VerifyWrite(error);
	}

	bool UiDocumentSession::Discard(uint64_t expectedRevision, std::string* error)
	{
		if (expectedRevision != Revision()) return Fail(error, "The UI draft changed during the confirmation.");
		// Discard never writes to the source. A deleted or inaccessible file must
		// not trap the user in the editor. Keep its last known baseline in that case.
		std::string latest;
		if (Read(m_Path, latest, nullptr) && latest != m_Disk.Text) m_Disk = Parse(latest);
		m_Undo.clear();
		m_Redo.clear();
		m_Deferred.clear();
		m_Written.reset();
		m_Recovery.clear();
		m_SaveState = SaveState::NotWritten;
		m_Pending.reset();
		m_Conflicts.clear();
		m_ConflictSource.clear();
		Commit(m_Disk, "Discard", false);
		return true;
	}

	bool UiDocumentSession::Navigate(std::vector<Step>& from, std::vector<Step>& to, bool undo, std::string* error)
	{
		if (from.empty()) return Fail(error, "No more UI history");
		const auto& step = from.back();
		const State& anchor = undo ? step.After : step.Before;
		const State& target = undo ? step.Before : step.After;
		State next;
		if (Source() == anchor.Text && UI::UiDocumentsEquivalent(Document(), anchor.Document)) next = target;
		else
		{
			if (!Valid() || !anchor.Error.empty() || !target.Error.empty())
				return Fail(error, "The draft changed. Cannot safely restore incomplete fields.");
			const auto inverse = MergeUiDocuments(anchor.Document, Document(), target.Document);
			if (!inverse.Complete()) return Fail(error, "A later edit changed a field in this undo step");
			if (UI::UiDocumentsEquivalent(anchor.Document, target.Document) && anchor.Text != target.Text)
				return Fail(error, "The source changed. Cannot safely undo the script edit.");
			if (!Render(m_Current, inverse.Document, next, error)) return false;
		}
		to.push_back(std::move(from.back()));
		from.pop_back();
		Commit(std::move(next), undo ? "Undo" : "Redo", false);
		if (m_Pending && Valid()) return Compare({}, error);
		return true;
	}

	bool UiDocumentSession::Undo(std::string* error) { return Navigate(m_Undo, m_Redo, true, error); }
	bool UiDocumentSession::Redo(std::string* error) { return Navigate(m_Redo, m_Undo, false, error); }
}
