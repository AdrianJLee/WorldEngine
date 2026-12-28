#include "WUI/Panels/UiDesignerPanel.h"

#include "WUI/Common/AssetReferenceField.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <utility>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		std::string ComponentProp(const UI::UiNode& node, const std::string& name)
		{
			const auto* value = node.FindProp(name);
			return value ? value->Value : std::string {};
		}

		UI::UiNode* EditableComponentNode(UI::UiDocument& document, const std::string& id)
		{
			UI::UiNode* selected = nullptr;
			document.ForEachNode([&](UI::UiNode& node, const std::string&) { if (node.Id == id) selected = &node; });
			return selected;
		}

		std::string Measurement(float value)
		{
			char text[48] {};
			std::snprintf(text, sizeof(text), "%.7g", static_cast<double>(value));
			return text;
		}

		struct Dependency
		{
			fs::file_time_type Stamp {};
			uint64_t Revision = 0;
			std::weak_ptr<UiDocumentSession> Session;
			bool Exists = false;

			bool Observe(const fs::path& path)
			{
				std::error_code ec;
				const auto stamp = fs::last_write_time(path, ec);
				auto draft = UiDocumentSession::Find(path);
				const auto revision = draft ? draft->Revision() : 0;
				const bool changed = Exists != !ec || Stamp != stamp || draft != Session.lock() || revision != Revision;
				Exists = !ec;
				Stamp = stamp;
				Session = draft;
				Revision = revision;
				return changed;
			}
		};

		bool LoadDraft(const fs::path& root, const std::string& logical, UI::UiDocument& source, std::string* error)
		{
			fs::path relative;
			if (!UI::UiDocumentLogicalPath(root, fs::u8path(logical), relative, error)) return false;
			const auto path = root / relative;
			if (auto draft = UiDocumentSession::Find(path))
			{
				if (!draft->Refresh(error) || !draft->Valid() || draft->HasConflicts())
				{
					if (error && error->empty()) *error = draft->Diagnostic().empty() ?
						Wui::Tr("panel.ui_components.resolve", "Resolve the source draft first.") : draft->Diagnostic();
					return false;
				}
				source = draft->Document();
				return true;
			}
			return UI::UiDocumentIO::LoadFile(path, source, error);
		}
	}

	struct UiDesignerPanel::ComponentState
	{
		struct Selection
		{
			std::string Path, BoundSource, CreatePath, Detail, SlotName;
			bool Open = false;
			std::map<std::string, std::string> Edits, SlotTypes;
		};
		std::map<std::string, Selection> Selections;
		std::map<std::string, Dependency> Dependencies;
		std::map<std::string, UI::UiDocument> Candidates;
		std::string Document, PreviewError;
		std::chrono::steady_clock::time_point NextPoll {};
	};

	bool UiDesignerPanel::ExpandComponentPreview(UI::UiDocument& preview, std::string* error)
	{
		if (!m_Components) m_Components = std::make_shared<ComponentState>();
		auto& state = *m_Components;
		state.Document = LayoutIdentity();
		state.Dependencies.clear();
		state.Candidates.clear();
		state.PreviewError.clear();
		const auto loader = [&](const std::string& path, UI::UiDocument& document, std::string* detail)
		{
			const bool ok = LoadDraft(ContentRoot(), path, document, detail);
			state.Dependencies[path].Observe(ContentRoot() / fs::u8path(path));
			if (ok) state.Candidates.emplace(path, document);
			return ok;
		};
		const bool success = UI::ExpandUiComponents(preview, &state.PreviewError, loader);
		if (!success && error) *error = state.PreviewError;
		return success;
	}

	void UiDesignerPanel::RefreshComponentPreview()
	{
		if (!m_Components || m_Components->Document != LayoutIdentity() || m_Components->Dependencies.empty()) return;
		const auto now = std::chrono::steady_clock::now();
		if (now < m_Components->NextPoll) return;
		m_Components->NextPoll = now + std::chrono::milliseconds(300);
		for (auto& [logical, dependency] : m_Components->Dependencies)
			if (dependency.Observe(ContentRoot() / fs::u8path(logical))) m_ScreenDirty = true;
	}

	void UiDesignerPanel::DrawComponentProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y)
	{
		using Kind = UI::UiComponentKind;
		const auto* node = SelectedNode();
		if (BatchEditActive() || !m_HasDocument) return;
		if (!m_Components) m_Components = std::make_shared<ComponentState>();
		const auto& theme = host.Theme();
		const auto owner = LayoutIdentity() + (node ? (node->NodeKey.empty() ? node->Id : node->NodeKey) : "#page");
		const auto id = [&](const std::string& suffix) { return Wui::HashId(("ui.component." + owner + "." + suffix).c_str()); };
		const auto tr = [](const char* key, const char* fallback) { return Wui::Tr(std::string("panel.ui_components.") + key, fallback); };
		const bool linked = node && UI::IsUiComponentInstance(*node);
		const auto source = linked ? ComponentProp(*node, "componentSource") : std::string {};
		auto [selection, created] = m_Components->Selections.try_emplace(owner);
		auto& state = selection->second;
		if (created)
		{
			if (node)
			{
				state.CreatePath = "ui/components/" + node->Id + ".wui";
				state.SlotName = ComponentProp(*node, "componentSlot");
				if (state.SlotName.empty()) state.SlotName = node->Id;
			}
			state.Open = !node || linked || (!m_Document.Nodes.empty() && m_Document.Nodes.front().FindProp("componentDefinition"));
		}
		if (state.BoundSource != source)
		{
			state.Path = state.BoundSource = source;
			state.Edits.clear();
		}
		const auto row = [&]()
		{
			Wui::WuiRect box { rect.X + 4, y, std::max(8.0f, rect.W - 16), 24 };
			y += 28;
			return box;
		};
		auto note = [&](const std::string& text, const Wui::WuiColor& color)
		{
			if (!text.empty()) y += Wui::LabelWrapped(ctx, { rect.X + 4, y + 4 }, text,
				std::max(8.0f, rect.W - 16), color, theme.FontSizeSmall, theme) + 12;
		};
		auto button = [&](const std::string& key, const std::string& label, const std::string& tip, bool enabled = true)
		{
			return Wui::ButtonEx(ctx, id(key), row(), label, theme, enabled, false, tip);
		};
		const auto field = [&](const std::string& key, const std::string& label, std::string& value)
		{
			const auto fieldId = id(key);
			const Wui::TextFieldA11y a11y { label, label };
			const auto box = row();
			Wui::TextFieldEx(ctx, fieldId, box, value, theme, {}, &a11y);
			if (ctx.Focus() == fieldId) ctx.SetTextInputActive(true);
			Wui::Tooltip(ctx, box, label);
		};
		Wui::PropertyGroupHeaderDesc header;
		header.Label = header.A11yLabel = linked ? tr("instance", "Linked component") : tr("title", "Reusable component");
		header.Open = state.Open;
		if (Wui::PropertyGroupHeader(ctx, id("group"), row(), header, theme).Toggled) state.Open = !state.Open;
		if (!state.Open) return;
		const bool writable = m_Session && m_Session->Valid() && !m_ReadOnly && !m_Session->HasConflicts()
			&& m_SessionRevision == m_Session->Revision() && !m_PendingEditValid;
		if (m_Document.FormatVersion < UI::kUiDocumentIdentityVersion || (node && node->NodeKey.empty()))
		{
			note(tr("upgrade_document", "Upgrade this layout in the Document menu before linking components."), theme.TextMuted);
			return;
		}
		if (!state.Detail.empty()) note(state.Detail, theme.TextBright);
		if (!m_Components->PreviewError.empty() && m_Components->Document == LayoutIdentity())
			note(m_Components->PreviewError, theme.Danger);

		const auto loader = [&](const std::string& path, UI::UiDocument& doc, std::string* error)
		{
			return LoadDraft(ContentRoot(), path, doc, error);
		};
		auto commit = [&](UI::UiDocument candidate, const std::string& name, const std::string& select)
		{
			if (!writable) return false;
			auto preview = candidate;
			if (!UI::ExpandUiComponents(preview, &state.Detail, loader)) return false;
			// The session owns source-preserving rewrites, conflict checks and undo.
			if (!m_Session->Edit(candidate, name, m_SessionRevision, &state.Detail))
			{
				m_Status = state.Detail;
				return false;
			}
			m_Document = std::move(candidate);
			m_SessionRevision = m_Session->Revision();
			m_Dirty = m_Session->Dirty();
			m_ScreenDirty = true;
			m_SelectedId = select;
			m_SelectedIds.clear();
			m_BufferNodeId.clear();
			++m_RowBufferGen;
			state.Detail.clear();
			m_Status = name;
			return true;
		};
		auto validPath = [&](const std::string& path, fs::path& logical)
		{
			try
			{
				if (UI::UiDocumentLogicalPath(ContentRoot(), fs::u8path(path), logical, &state.Detail) &&
					logical.generic_u8string().rfind("engine/", 0) != 0) return true;
			}
			catch (const std::exception& e) { state.Detail = e.what(); return false; }
			state.Detail = tr("bad_path", "Choose a .wui or .ui.luau path under project assets.");
			return false;
		};

		if (linked)
		{
			if (button("open", tr("open", "Open source"), tr("open_tip", "Edit the shared source. This page keeps its draft.")))
			{
				fs::path relative;
				if (UI::UiDocumentLogicalPath(ContentRoot(), fs::u8path(source), relative, &state.Detail))
					RequestOpenPath(relative.generic_u8string());
				return;
			}
			if (button("detach", tr("detach", "Detach as editable copy"),
				tr("detach_tip", "Keep the current values, actions and slot contents. Future source edits will not apply."), writable))
			{
				auto candidate = m_Document;
				if (UI::DetachUiComponent(candidate, node->Id, &state.Detail, loader))
					commit(std::move(candidate), tr("detached", "Detached component"), m_SelectedId);
				return;
			}
		}
		const auto choose = tr("choose", "Choose component source");
		Editor::AssetFieldOptions options;
		options.Owner = owner + ".source";
		options.Extensions = ".wui|.ui.luau";
		options.AllowEngine = false;
		options.AllowClear = !linked;
		options.Enabled = writable;
		options.Tooltip = tr("browse_tip", "Choose a source layout containing a component.");
		options.EmptyLabel = choose;
		options.AcceptPath = [](const std::string& path) {
			return UI::ResolveUiEntry(path, {}).Mode == UI::UiEntryMode::Document;
		};
		if (Editor::AssetReferenceField(ctx, id("path"), row(), choose, state.Path, options, host))
			state.Detail.clear();
		if (linked)
		{
			if (button("locate", tr("locate", "Relink moved source"),
				tr("locate_tip", "The document key, root key and control type must still match."), writable && !state.Path.empty() && state.Path != source))
			{
				fs::path logical;
				if (!validPath(state.Path, logical)) return;
				auto candidate = m_Document;
				auto* target = EditableComponentNode(candidate, node->Id);
				for (auto& prop : target->Props) if (prop.Name == "componentSource") prop.Value = logical.generic_u8string();
				commit(std::move(candidate), tr("relinked", "Relinked component source"), m_SelectedId);
				return;
			}

			const auto found = m_Components->Candidates.find(source);
			std::vector<UI::UiComponentField> fields;
			std::string detail;
			if (found == m_Components->Candidates.end() || !UI::DescribeUiComponent(found->second, fields, &detail))
			{
				note(detail.empty() ? tr("missing", "Source unavailable. The last valid preview and your overrides are preserved.") : detail, theme.Danger);
				return;
			}
			const auto& definition = found->second;
			std::set<std::string> known;
			const auto reset = [&](const std::string& key)
			{
				auto candidate = m_Document;
				if (UI::ResetUiComponentOverride(*EditableComponentNode(candidate, node->Id), key) &&
					commit(std::move(candidate), tr("reset_done", "Restored inheritance"), m_SelectedId))
					state.Edits.erase(key);
			};
			if (fields.empty()) note(tr("none", "No public fields. Open the source to expose properties, actions or slots."), theme.TextMuted);
			for (const auto& item : fields)
			{
				const auto& key = item.Override;
				known.insert(key);
				const auto* local = node->FindProp(key);
				const auto sibling = [&](const char* name) -> const UI::UiComponentField* {
					for (const auto& other : fields)
						if (other.NodeKey == item.NodeKey && other.Kind == Kind::Property && other.Name == name) return &other;
					return nullptr;
				};
				const bool asset = item.Kind == Kind::Property &&
					(item.Name == "atlas" || item.Name == "skin" || item.Name == "texture");
				const auto* companion = asset && item.Name != "texture" ? sibling("sprite") : nullptr;
				if (item.Kind == Kind::Property && item.Name == "sprite" && (sibling("atlas") || sibling("skin")))
					continue; // The paired field below owns both overrides.
				const auto fill = std::find_if(node->Children.begin(), node->Children.end(), [&](const auto& child)
					{ return ComponentProp(child, "componentFill") == key; });
				const bool overridden = local || fill != node->Children.end() || (companion && node->FindProp(companion->Override));
				note(item.Label + "  ·  " + (overridden ? tr("local", "Local") : tr("inherited", "Inherited")), theme.Text);
				if (asset || (item.Kind == Kind::Property && item.Name == "sprite"))
				{
					const auto* original = definition.FindNode(item.NodeId);
					auto value = local ? local->Value : item.DefaultValue;
					Editor::AssetFieldOptions fieldOptions;
					fieldOptions.Owner = owner + "." + key;
					fieldOptions.Enabled = writable;
					fieldOptions.AllowClear = overridden;
					fieldOptions.Tooltip = item.Label;
					std::string sprite;
					if (companion)
					{
						const auto* name = node->FindProp(companion->Override);
						sprite = name ? name->Value : companion->DefaultValue;
						fieldOptions.Sprite = &sprite;
					}
					const auto textureTypes = ".wtex|.png|.jpg|.jpeg|.bmp|.tga";
					if (item.Name == "sprite")
					{
						if (original) fieldOptions.BoundAtlas = ComponentProp(*original, item.NodeType == "Image" ? "atlas" : "skin");
						if (fieldOptions.BoundAtlas.empty())
						{
							auto& themeAtlas = ctx.Persist<std::pair<std::string, std::string>>(id("themeAtlas"), {});
							if (themeAtlas.first != m_Document.Theme)
								themeAtlas = {m_Document.Theme, UI::UiThemeAtlas(m_Document.Theme)};
							fieldOptions.BoundAtlas = themeAtlas.second;
						}
						fieldOptions.Extensions = ".watlas";
						fieldOptions.Enabled = writable && !fieldOptions.BoundAtlas.empty();
					}
					else if (item.Name == "texture") fieldOptions.Extensions = textureTypes;
					else if (companion)
						fieldOptions.Extensions = item.Name == "atlas" ? ".watlas" : std::string(textureTypes) + "|.watlas";
					else
					{
						// A private sprite is fixed by the component author.
						const auto fixed = original ? ComponentProp(*original, "sprite") : std::string();
						fieldOptions.Extensions = fixed.empty() && item.Name == "skin" ? textureTypes : ".watlas";
						if (!fixed.empty()) fieldOptions.ValidateCommit = [fixed](const std::string& path) {
							if (path.empty()) return true;
							const auto atlas = TextureAtlas::GetOrLoad(path);
							return atlas && atlas->FindSubTexture(fixed);
						};
					}
					if (!fieldOptions.Enabled && writable && overridden && button(key + ".reset", tr("reset", "Restore inheritance"),
						tr("reset_tip", "Remove this local override and use the source value again.")))
					{
						reset(key);
						return;
					}
					if (Editor::AssetReferenceField(ctx, id(key), row(), item.Label, value, fieldOptions, host))
					{
						auto candidate = m_Document;
						auto* instance = EditableComponentNode(candidate, node->Id);
						if (value.empty())
						{
							UI::ResetUiComponentOverride(*instance, key);
							if (companion) UI::ResetUiComponentOverride(*instance, companion->Override);
						}
						else if (!UI::SetUiComponentOverride(*instance, definition, key, value, &state.Detail) ||
							(companion && !UI::SetUiComponentOverride(*instance, definition, companion->Override, sprite, &state.Detail))) return;
						commit(std::move(candidate), tr("applied", "Updated component override"), m_SelectedId);
						return;
					}
					continue;
				}
				if (item.Kind == Kind::Slot)
				{
					if (fill != node->Children.end() && button(key + ".edit", tr("edit_slot", "Edit slot content"), tr("edit_slot_tip", "Select the local subtree in the outline.")))
					{
						m_SelectedId = fill->Id;
						m_SelectedIds.clear();
						m_PropertyScroll = 0;
						return;
					}
					auto& slotType = state.SlotTypes[key];
					if (slotType.empty()) slotType = "Label";
					if (!overridden)
					{
						std::vector<std::string> types;
						for (const auto& type : UI::UiNodeRegistry::All()) types.push_back(type.Type);
						const auto it = std::find(types.begin(), types.end(), slotType);
						int choice = it == types.end() ? -1 : static_cast<int>(it - types.begin());
						if (!types.empty() && Wui::SearchableCombo(ctx, id(key + ".type"), row(),
							tr("slot_type", "Slot control type"), types, choice, theme) &&
							choice >= 0 && static_cast<size_t>(choice) < types.size()) slotType = types[choice];
					}
					if (!overridden && button(key + ".fill", tr("fill", "Add local slot content"),
						tr("fill_tip", "Create the selected control here. Edit it or add more children in the outline."),
						writable && UI::UiNodeRegistry::Find(slotType)))
					{
						auto candidate = m_Document;
						UI::UiNode content;
						content.NodeKey = UI::NewUiKey();
						content.Id = "slot_" + content.NodeKey.substr(0, 12);
						content.Type = slotType;
						if (slotType == "Label") content.Props = { { "text", item.Name } };
						else if (slotType == "Button") content.Props = { { "label", item.Name } };
						content.Anchor.Max = { 1, 1 };
						content.Anchor.Pivot = { 0, 0 };
						if (UI::FillUiComponentSlot(*EditableComponentNode(candidate, node->Id), definition, key, content, &state.Detail))
							commit(std::move(candidate), tr("filled", "Added slot content"), content.Id);
						return;
					}
				}
				else
				{
					const auto value = local ? local->Value : item.DefaultValue;
					note(tr("default", "Source value") + "  " + item.DefaultValue, theme.TextMuted);
					std::string edit = state.Edits.count(key) ? state.Edits.at(key) : value;
					const auto* meta = item.Kind == Kind::Property ?
						UI::UiNodeRegistry::FindProperty(item.NodeType, item.Name) : nullptr;
					using Type = Wui::WuiComponentProperty::Kind;
					if (meta && (meta->Type == Type::Float || meta->Type == Type::Int) &&
						meta->Max > meta->Min && !UI::IsUiTokenRef(edit))
					{
						const auto range = Measurement(meta->Min) + " – " + Measurement(meta->Max) + " " + meta->Unit;
						note(range, theme.TextMuted);
						char* end = nullptr;
						auto number = std::strtof(edit.c_str(), &end);
						if (!std::isfinite(number) || end == edit.c_str() || *end) number = meta->DefaultNumber;
						const float step = meta->Step > 0 ? meta->Step : (meta->Type == Type::Int ? 1.0f : 0.01f);
						const auto box = row();
						if (Wui::DragFloat(ctx, id(key), box, number, step, meta->Min, meta->Max, theme))
						{
							const float snapped = std::clamp(std::round(number / step) * step, meta->Min, meta->Max);
							edit = Measurement(meta->Type == Type::Int ? std::round(snapped) : snapped);
						}
						Wui::Tooltip(ctx, box, item.Label + "  " + range + "  " + meta->Doc);
					}
					else if (meta && (meta->Type == Type::Bool || meta->Type == Type::Enum) && !UI::IsUiTokenRef(edit))
					{
						const auto options = meta->Type == Type::Bool ? std::vector<std::string> { "false", "true" } : meta->Options;
						const auto current = meta->Type == Type::Bool ? std::string(UI::IsUiPropertyTruthy(edit) ? "true" : "false") : edit;
						const auto it = std::find(options.begin(), options.end(), current);
						int index = it == options.end() ? -1 : static_cast<int>(it - options.begin());
						if (!options.empty() && Wui::Combo(ctx, id(key), row(), item.Label, options, index, theme) &&
							index >= 0 && static_cast<size_t>(index) < options.size()) edit = options[index];
					}
					else field(key, item.Label, edit);
					if (edit != value) state.Edits[key] = edit;
					else state.Edits.erase(key);
					if (button(key + ".apply", tr("apply", "Apply override"), tr("apply_tip", "Change only this instance."), writable && (edit != value || !overridden)))
					{
						auto candidate = m_Document;
						if (UI::SetUiComponentOverride(*EditableComponentNode(candidate, node->Id), definition, key, edit, &state.Detail) &&
							commit(std::move(candidate), tr("applied", "Updated component override"), m_SelectedId))
							state.Edits.erase(key);
						return;
					}
				}
				if (overridden && button(key + ".reset", tr("reset", "Restore inheritance"),
					tr("reset_tip", "Remove this local override and use the source value again."), writable))
				{
					reset(key);
					return;
				}
			}
			std::set<std::string> stale;
			for (const auto& prop : node->Props)
				if (prop.Name.rfind("componentOverride.", 0) == 0 && !known.count(prop.Name)) stale.insert(prop.Name);
			for (const auto& child : node->Children)
				if (const auto key = ComponentProp(child, "componentFill"); !key.empty() && !known.count(key)) stale.insert(key);
			if (!stale.empty() && button("stale", tr("stale", "Remove outdated overrides on this page"),
				tr("stale_tip", "Remove undeclared fields and slots from all instances of this source on this page. This can be undone."), writable))
			{
				auto candidate = m_Document;
				candidate.ForEachNode([&](UI::UiNode& target, const std::string&)
				{
					if (ComponentProp(target, "componentKey") != definition.DocumentKey ||
						ComponentProp(target, "componentRoot") != definition.Nodes.front().NodeKey) return;
					std::set<std::string> removed;
					for (const auto& prop : target.Props)
						if (prop.Name.rfind("componentOverride.", 0) == 0 && !known.count(prop.Name)) removed.insert(prop.Name);
					for (const auto& child : target.Children)
						if (const auto key = ComponentProp(child, "componentFill"); !key.empty() && !known.count(key)) removed.insert(key);
					for (const auto& key : removed) UI::ResetUiComponentOverride(target, key);
				});
				commit(std::move(candidate), tr("reset_done", "Restored inheritance"), m_SelectedId);
			}
			return;
		}

		if (button("insert", node ? tr("insert", "Insert linked child") : tr("insert_root", "Insert linked root"),
			tr("insert_tip", "Insert a separate instance without replacing existing content."), writable && !state.Path.empty()))
		{
			fs::path logical;
			if (!validPath(state.Path, logical)) return;
			UI::UiDocument definition;
			UI::UiNode instance;
			if (!loader(logical.generic_u8string(), definition, &state.Detail) ||
				!UI::MakeUiComponentInstance(definition, logical.generic_u8string(), instance, &state.Detail)) return;
			auto candidate = m_Document;
			const auto alias = instance.Id;
			if (node) EditableComponentNode(candidate, node->Id)->Children.push_back(std::move(instance));
			else candidate.Nodes.push_back(std::move(instance));
			commit(std::move(candidate), tr("inserted", "Inserted component instance"), alias);
			return;
		}
		if (!node) return;
		// Extraction creates a new file, so its destination is intentionally
		// independent of the existing-asset picker used by insert and relink.
		note(tr("destination", "New component file"), theme.TextMuted);
		field("destination", tr("path_tip", "Use ui/components/Name.wui or ui/components/Name.ui.luau"), state.CreatePath);
		if (button("create", tr("create", "Create source and link this node"),
			tr("create_tip", "Write a new source file. Keep this node's position and identity. Existing files are never replaced."),
			writable && !node->FindProp("componentFill") && !node->FindProp("componentDefinition")))
		{
			fs::path logical;
			if (!validPath(state.CreatePath, logical)) return;
			UI::UiDocument definition;
			UI::UiNode instance;
			if (!UI::MakeUiComponentDefinition(m_Document, *node, definition, &state.Detail) ||
				!UI::MakeUiComponentInstance(definition, logical.generic_u8string(), instance, &state.Detail)) return;
			auto check = definition;
			if (!UI::ExpandUiComponents(check, &state.Detail, loader)) return;
			instance.Id = node->Id;
			instance.NodeKey = node->NodeKey;
			instance.IdWasGenerated = node->IdWasGenerated;
			auto candidate = m_Document;
			*EditableComponentNode(candidate, node->Id) = std::move(instance);
			const auto createdSource = UiDocumentSession::Create(ContentRoot() / logical, definition, &state.Detail);
			if (!createdSource) return;
			host.RefreshAssetCatalog(logical.generic_u8string());
			if (!commit(std::move(candidate), tr("created", "Created component and linked this node"), m_SelectedId))
				state.Detail = tr("source_only", "The source file was created. The page edit needs review.") + " " + state.Detail;
			return;
		}

		note(tr("expose", "Expose only the fields each instance may override."), theme.TextMuted);
		const auto toggle = [&](Kind kind, const std::string& key, const std::string& name, const std::string& label)
		{
			const bool active = node->FindProp(key) != nullptr;
			if (!button("public." + key, (active ? tr("private", "Make private") : tr("public", "Expose")) + "  " + label,
				tr("expose_tip", "Private fields always inherit from the source. A removed public field is reported on existing instances."), writable)) return false;
			auto candidate = m_Document;
			if (UI::SetUiComponentPublic(*EditableComponentNode(candidate, node->Id), kind, name, !active, &state.Detail))
				commit(std::move(candidate), tr("changed", "Updated public component fields"), m_SelectedId);
			return true;
		};
		const auto* type = UI::UiNodeRegistry::Find(node->Type);
		for (const auto& prop : node->Props)
			if (type && !UI::IsUiComponentMetadata(prop.Name) && UI::UiNodeRegistry::DeclaresProperty(*type, prop.Name) &&
				toggle(Kind::Property, "componentPublic.property." + prop.Name, prop.Name, prop.Name)) return;
		for (const auto& command : node->On)
			if (toggle(Kind::Action, "componentPublic.action." + command.Event, command.Event, tr("action", "Action") + " / " + command.Event)) return;
		for (const auto& binding : node->Bind)
			if (toggle(Kind::Binding, "componentPublic.binding." + binding.Target, binding.Target, tr("binding", "Binding") + " / " + binding.Target)) return;
		note(tr("slot_note", "A public slot lets instances replace this node's children."), theme.TextMuted);
		field("slot_name", tr("slot_name", "Slot name"), state.SlotName);
		if (toggle(Kind::Slot, "componentSlot", state.SlotName, tr("slot", "Child slot"))) return;
		if (node->FindProp("componentSlot") && state.SlotName != ComponentProp(*node, "componentSlot") &&
			button("rename_slot", tr("rename", "Rename slot"), tr("rename_tip", "Keep the slot's stable key and existing content."), writable && !state.SlotName.empty()))
		{
			auto candidate = m_Document;
			if (UI::SetUiComponentPublic(*EditableComponentNode(candidate, node->Id), Kind::Slot, state.SlotName, true, &state.Detail))
				commit(std::move(candidate), tr("changed", "Updated public component fields"), m_SelectedId);
		}
	}
}
