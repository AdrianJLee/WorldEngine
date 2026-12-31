// Included in EditorShell_Drafts.cpp's private namespace. The level owns these
// changes. A material panel, temporary preview or Play clone never owns a copy.
constexpr const char* SlotPanel = "level-material-slots";
constexpr const char* SlotComponent = "World::MaterialSlotOverridesComponent";

std::string LevelKey(const EditorDocument& document)
{
	std::string relative;
	return document.IsLevelPackage() && WorkbenchDraft::Within(document.GetPath(), Paths::AssetRoot(), relative)
		? relative : std::string{};
}

fs::path RecoveryLevelPath(const std::string& key)
{
	const auto path = fs::u8path(key);
	if (path.empty() || path.has_root_path() || key.find(':') != std::string::npos ||
		path.extension() != Level::LevelPackage::EntryExtension) return {};
	const auto file = Paths::AssetRoot() / path;
	std::string checked;
	return WorkbenchDraft::Within(file, Paths::AssetRoot(), checked) && checked == key ? file : fs::path{};
}

std::string SlotDocument(Entity entity)
{
	if (!entity.HasComponent<MaterialSlotOverridesComponent>()) return {};
	std::string yaml, error;
	if (!SceneSerializer::SerializeEntityDocumentToYaml(entity, &yaml, &error))
		throw std::runtime_error(error);
	const auto slots = YAML::Load(yaml)["Entities"][0][SlotComponent]["Records"];
	if (!slots.IsSequence()) throw std::runtime_error("Missing material slot schema");
	return slots.size() ? YAML::Dump(slots) : std::string{};
}

// The scene generation is verified by the live Entity. Persist the renderer
// identity as well so reusing a UUID for another mesh cannot retarget a draft.
std::string RendererIdentity(Entity entity)
{
	std::ostringstream out;
	auto append = [&](const auto& mesh) {
		out << mesh.MeshIndex << '/' << mesh.Mesh.Identity.Value << '/'
			<< std::quoted(StringPool::Get().PathOf(mesh.Mesh.Path)) << '/';
	};
	if (entity.HasComponent<MeshRendererComponent>())
	{
		const auto& mesh = entity.GetComponent<MeshRendererComponent>();
		out << "static/" << static_cast<int>(mesh.Primitive) << '/';
		append(mesh);
	}
	if (entity.HasComponent<SkinnedMeshRendererComponent>())
	{
		out << "skinned/";
		append(entity.GetComponent<SkinnedMeshRendererComponent>());
	}
	return out.str();
}

struct SlotRestoreCommand final : IEditorCommand
{
	struct Change
	{
		uint64_t Id;
		std::string Renderer;
		MaterialSlotList Before, After;
	};
	std::weak_ptr<Scene> Owner;
	std::vector<Change> Changes;
	std::string_view GetName() const override { return "Recover level material overrides"; }
	void Execute() override { Apply(true); }
	void Undo() override { Apply(false); }

	bool Apply(bool forward)
	{
		auto scene = Owner.lock();
		if (!scene || scene->IsActive()) return false;
		std::vector<Entity> targets;
		for (const auto& change : Changes)
		{
			auto target = scene->GetEntityByUUID(change.Id);
			if (!target || RendererIdentity(target) != change.Renderer) return false;
			targets.push_back(target);
		}
		for (size_t i = 0; i < targets.size(); ++i)
		{
			if (SetMaterialSlots(targets[i], forward ? Changes[i].After : Changes[i].Before)) continue;
			while (i > 0)
			{
				--i;
				SetMaterialSlots(targets[i], forward ? Changes[i].Before : Changes[i].After);
			}
			return false;
		}
		return !targets.empty();
	}
};

struct LevelSlotRecovery
{
	std::weak_ptr<Scene> Owner;
	std::string Key, Version;
	std::map<uint64_t, std::string> Baseline;
	std::unordered_map<uint64_t, std::string> Renderers;
	uint64_t Revision = 0;
	std::string Payload;

	static std::map<uint64_t, std::string> Capture(Scene& scene)
	{
		std::map<uint64_t, std::string> values;
		const auto& registry = static_cast<const Scene&>(scene).GetRegistry();
		for (auto handle : registry.view<UUIDComponent, MaterialSlotOverridesComponent>())
		{
			const auto uuid = static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID);
			const auto slots = SlotDocument(Entity(&scene, handle));
			if (!slots.empty()) values.emplace(uuid, slots);
		}
		return values;
	}

	void SetBaseline(const EditorDocument& document, Scene& source)
	{
		auto original = Capture(source);
		std::unordered_map<uint64_t, std::string> renderers;
		const auto& registry = static_cast<const Scene&>(source).GetRegistry();
		for (auto handle : registry.view<UUIDComponent>())
		{
			if (!registry.any_of<MeshRendererComponent, SkinnedMeshRendererComponent>(handle)) continue;
			const auto uuid = static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID);
			renderers.emplace(uuid, RendererIdentity(Entity(&source, handle)));
		}
		Owner = document.GetScene();
		Key = LevelKey(document);
		Version = document.BaselineVersion();
		Baseline = std::move(original);
		Renderers = std::move(renderers);
		Revision = 0;
		Payload.clear();
	}

	void Observe(const EditorDocument& document)
	{
		if (!document.IsLevelPackage() || !document.GetScene() || document.IsDirty()) return;
		if (Owner.lock() == document.GetScene() && Version == document.BaselineVersion() && Payload.empty()) return;
		SetBaseline(document, *document.GetScene());
	}

	std::string Snapshot(const EditorDocument& document)
	{
		if (!document.IsLevelPackage() || !document.IsDirty() || !document.GetScene()) return {};
		if (Owner.lock() != document.GetScene() || Version != document.BaselineVersion() || Key != LevelKey(document))
		{
			// A command may have arrived before the first clean UI frame.
			Level::LevelPackage disk;
			std::string error;
			if (!disk.Load(document.GetPath(), &error) || disk.LoadedVersion() != document.BaselineVersion())
				throw std::runtime_error("Cannot establish the saved material slot baseline");
			auto source = disk.Instantiate(document.GetScene()->GetContext());
			if (!source) throw std::runtime_error("Cannot instantiate the saved level");
			SetBaseline(document, *source);
		}
		if (Key.empty() || Version.empty()) return {};
		if (Revision == document.Revision()) return Payload;
		auto current = Capture(*document.GetScene());
		for (const auto& entry : Baseline) current.try_emplace(entry.first);
		YAML::Node changes(YAML::NodeType::Sequence);
		for (const auto& [id, slots] : current)
		{
			const auto original = Baseline.find(id);
			const auto before = original == Baseline.end() ? std::string{} : original->second;
			if (before == slots) continue;
			auto object = document.GetScene()->GetEntityByUUID(id);
			const auto renderer = Renderers.find(id);
			if (!object || renderer == Renderers.end() || RendererIdentity(object) != renderer->second) continue;
			YAML::Node entry;
			entry["Id"] = id;
			entry["Renderer"] = renderer->second;
			entry["Before"] = before;
			entry["After"] = slots;
			changes.push_back(entry);
		}
		YAML::Node root;
		root["Format"] = "WorldEngineLevelSlots1";
		root["Level"] = Key;
		root["Baseline"] = Version;
		root["Changes"] = changes;
		Payload = changes.size() ? YAML::Dump(root) : std::string{};
		Revision = document.Revision();
		return Payload;
	}

	static YAML::Node Decode(const AssetCopy& copy, const std::string& data)
	{
		const auto root = YAML::Load(data);
		if (root["Format"].as<std::string>() != "WorldEngineLevelSlots1" ||
			root["Level"].as<std::string>() != copy.Key || RecoveryLevelPath(copy.Key).empty() ||
			!root["Changes"].IsSequence() || !root["Changes"].size() || root["Baseline"].as<std::string>().empty())
			throw std::runtime_error("Invalid level material recovery copy");
		return root;
	}

	static std::string Summary(const std::string& raw)
	{
		using WorkbenchDraft::Text;
		if (raw.empty()) return Text("Inherited", "沿用原材质");
		const auto slots = YAML::Load(raw);
		std::string result;
		for (const auto& slot : slots)
		{
			const int index = slot["Slot"].as<int>(-1);
			const auto part = fs::u8path(slot["SlotPath"].as<std::string>("")).stem().u8string();
			if (!result.empty()) result += " / ";
			result += index < 0 ? Text("Whole mesh", "整个网格") :
				std::string(Text("Slot ", "槽 ")) + std::to_string(index + 1);
			if (!part.empty()) result += " " + part;
			const auto path = slot["MaterialPath"].as<std::string>("");
			if (!path.empty()) result += " → " + fs::u8path(path).stem().u8string();
			for (const auto& field : slot["Fields"])
			{
				const auto key = field.first.as<std::string>();
				const auto name = key == "Roughness" ? Text("Roughness", "粗糙度") :
					key == "Metallic" ? Text("Metallic", "金属度") :
					key == "BaseColor" ? Text("Base color", "基础色") : key;
				const auto value = field.second.as<std::string>("");
				result += " · " + name + " " + (value.empty() ? Text("Cleared", "已清空") : value);
			}
			for (const auto& param : slot["Params"])
				result += " · " + param.first.as<std::string>() + " " + param.second["Value"].as<std::string>("");
		}
		return result;
	}

	static Editor::DraftComparison Compare(const AssetCopy& copy, const std::string& data,
		WorldContext& context, std::string& compared)
	{
		using WorkbenchDraft::Text;
		compared.clear();
		const auto payload = Decode(copy, data);
		const auto path = RecoveryLevelPath(copy.Key);
		Level::LevelPackage saved;
		std::string error;
		if (!saved.Load(path, &error)) throw std::runtime_error(error);
		auto scene = saved.Instantiate(context);
		if (!scene) throw std::runtime_error("Cannot compare level materials");
		const bool changed = saved.LoadedVersion() != payload["Baseline"].as<std::string>();
		Editor::DraftComparison result;
		for (const auto& change : payload["Changes"])
		{
			const auto id = change["Id"].as<uint64_t>();
			auto target = scene->GetEntityByUUID(id);
			const auto disk = target ? SlotDocument(target) : std::string{};
			const auto label = std::to_string(id) + " · ";
			if (!result.DiskLine.empty()) { result.DiskLine += " | "; result.DraftLine += " | "; }
			const auto draft = change["After"].as<std::string>();
			const std::string name = target && target.HasComponent<TagComponent>() ?
				StringPool::Get().NameOf(target.GetComponent<TagComponent>().Tag) : std::to_string(id);
			if (!result.DiskSummary.empty()) { result.DiskSummary += " | "; result.DraftSummary += " | "; }
			result.DiskSummary += name + " · " + (target ? Summary(disk) : Text("Missing", "目标缺失"));
			result.DraftSummary += name + " · " + Summary(draft);
			result.DiskLine += label + (!target ? Text("Missing", "目标缺失") : disk.empty() ? "[]" : disk);
			result.DraftLine += label + (draft.empty() ? "[]" : draft);
			if (!target || RendererIdentity(target) != change["Renderer"].as<std::string>()
				|| disk != change["Before"].as<std::string>()) result.Conflict = true;
		}
		if (result.Conflict)
			result.Status = Text("Target mesh or slot changed. The copy was kept.", "目标网格或槽已变化，副本已保留。");
		else
		{
			compared = copy.File.generic_u8string() + "\n" + saved.LoadedVersion();
			result.Status = changed ? Text("Level changed. Target slots still match.", "关卡已变化，目标槽仍与保存基线一致。")
				: Text("The saved level still matches.", "关卡与保存基线一致。");
			result.Conflict = changed;
		}
		return result;
	}

	static bool Restore(EditorShell& shell, const EditorDocument& document, const AssetCopy& copy,
		const std::string& data, const std::string& compared, std::string& error)
	{
		using WorkbenchDraft::Text;
		const auto scene = shell.GetActiveScene();
		if (!scene || scene != document.GetScene() || LevelKey(document) != copy.Key || shell.IsReadOnlyMode()
			|| shell.PendingFields(EditorShell::SceneEditKey(scene.get())))
		{
			error = Text("Return to the target level and finish editing first.", "请先回到目标关卡并完成当前输入。");
			return false;
		}
		const auto payload = Decode(copy, data);
		const auto disk = document.DiskVersion();
		if (disk != document.BaselineVersion() || disk == "unreadable" || disk == "missing" ||
			(disk != payload["Baseline"].as<std::string>() && compared != copy.File.generic_u8string() + "\n" + disk))
		{
			error = Text("Level changed. Reload and compare before recovery.", "关卡已变化，请先重载并比较版本。");
			return false;
		}
		auto command = std::make_unique<SlotRestoreCommand>();
		command->Owner = scene;
		Scene staging(scene->GetContext());
		std::set<uint64_t> seen;
		for (const auto& change : payload["Changes"])
		{
			const auto id = change["Id"].as<uint64_t>();
			const auto renderer = change["Renderer"].as<std::string>();
			const auto after = change["After"].as<std::string>();
			auto target = scene->GetEntityByUUID(id);
			if (!target || !seen.emplace(id).second || RendererIdentity(target) != renderer ||
				SlotDocument(target) != change["Before"].as<std::string>())
			{
				error = Text("Target mesh or slot changed. The copy was kept. ", "目标网格或槽已变化，副本已保留。 ") + std::to_string(id);
				return false;
			}
			MaterialSlotList records;
			if (!after.empty())
			{
				// Decode only the allowed component through the engine's real schema.
				// Never merge a full untrusted entity document into the active level.
				YAML::Node entity, wrapper;
				entity["World::UUIDComponent"]["ID"]["m_UUID"] = id;
				entity[SlotComponent]["Records"] = YAML::Load(after);
				wrapper["Entities"].push_back(entity);
				if (SceneSerializer::AppendEntityYaml(staging, YAML::Dump(wrapper), &error) != 1) return false;
				auto decoded = staging.GetEntityByUUID(id);
				if (!decoded || SlotDocument(decoded) != after) return false;
				records = GetMaterialSlots(decoded);
				std::set<const MaterialSlotOverride*> matched;
				for (const bool skinned : {false, true})
				{
					for (const auto& slot : Editor::EnumerateSlots(target, skinned))
					{
						const auto* record = FindMaterialSlot(decoded, skinned, slot.MeshIndex, slot.Slot, slot.ModelPath, slot.Slots);
						if (record && (!record->ModelId.IsValid() || !slot.ModelId.IsValid() || record->ModelId == slot.ModelId))
							matched.insert(record);
					}
				}
				if (matched.size() != records.size())
				{
					error = Text("A material slot is missing or ambiguous. The copy was kept. ",
						"槽已丢失或无法唯一匹配，副本已保留。 ") + std::to_string(id);
					return false;
				}
			}
			command->Changes.push_back({id, renderer, GetMaterialSlots(target), std::move(records)});
		}
		if (!command->Apply(true)) return false;
		shell.PushCommand(std::move(command));
		shell.MarkDocumentDirty();
		return true;
	}
};
