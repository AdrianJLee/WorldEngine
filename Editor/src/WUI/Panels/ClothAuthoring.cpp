#include "WUI/Panels/ClothAuthoring.h"

#include "WUI/Common/EditorAssetCatalog.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/AssetId.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <list>
#include <queue>

namespace World::ClothAuthoring
{
	namespace
	{
		namespace fs = std::filesystem;
		namespace IO = Asset::ClothAssetIO;
		std::list<Workspace> s_Workspaces;

		void AddClothSettings(Entity owner, const ClothComponent& cloth)
		{
			// Conversion can reuse an entity with existing physics settings.
			if (!owner.HasComponent<ClothInteractionComponent>())
			{
				auto& interaction = owner.AddComponent<ClothInteractionComponent>();
				IO::ApplyPreset(interaction, cloth.Preset);
				interaction.TwoWay = cloth.Shape == 5;
				interaction.Tearing = cloth.Shape == 0;
				interaction.Cutting = 1;
			}
			if (!owner.HasComponent<ClothDamageComponent>())
				owner.AddComponent<ClothDamageComponent>();
		}

		std::string PathOf(const AssetRef& ref)
		{
			return ref.HasPath() ? std::string(StringPool::Get().PathOf(ref.Path)) : std::string();
		}

		bool SameFabric(const Fabric& a, const Fabric& b)
		{
			const auto& x = a.Fabric;
			const auto& y = b.Fabric;
			if (a.Id != b.Id || a.Version != b.Version || a.Shape != b.Shape || a.Preset != b.Preset ||
				a.Model != b.Model || a.Material != b.Material || a.AnchorBone != b.AnchorBone ||
				a.SourceMeshIndex != b.SourceMeshIndex || a.TargetSubmesh != b.TargetSubmesh || a.Indices != b.Indices ||
				a.Vertices.size() != b.Vertices.size() || a.Colliders.size() != b.Colliders.size() ||
				x.Density != y.Density || x.WarpCompliance != y.WarpCompliance ||
				x.WeftCompliance != y.WeftCompliance || x.ShearCompliance != y.ShearCompliance ||
				x.BendCompliance != y.BendCompliance || x.Damping != y.Damping ||
				x.Friction != y.Friction || x.Thickness != y.Thickness ||
				x.TearStrain != y.TearStrain || x.AirDrag != y.AirDrag)
				return false;
			for (size_t i = 0; i < a.Vertices.size(); ++i)
			{
				const auto& u = a.Vertices[i];
				const auto& v = b.Vertices[i];
				if (u.Position != v.Position || u.UV != v.UV || u.ModelVertex != v.ModelVertex ||
					u.Weights.Pin != v.Weights.Pin || u.Weights.MaxDistance != v.Weights.MaxDistance ||
					u.Weights.Stiffness != v.Weights.Stiffness || u.Weights.Thickness != v.Weights.Thickness ||
					u.Weights.Strength != v.Weights.Strength)
					return false;
			}
			for (size_t i = 0; i < a.Colliders.size(); ++i)
			{
				const auto& u = a.Colliders[i];
				const auto& v = b.Colliders[i];
				if (u.StartBone != v.StartBone || u.EndBone != v.EndBone || u.Radius != v.Radius)
					return false;
			}
			return true;
		}

		bool SameBinding(const ClothComponent& a, const ClothComponent& b)
		{
			if (a.Fabric.Path != b.Fabric.Path || a.Fabric.Identity != b.Fabric.Identity) return false;
			if (a.Fabric.HasPath()) return true;
			return a.Shape == b.Shape && a.TargetSubmesh == b.TargetSubmesh && a.Width == b.Width &&
				a.Length == b.Length && a.Columns == b.Columns && a.Rows == b.Rows;
		}

		std::string SourceChanged()
		{
			return Wui::Tr("panel.properties.fabric.source_changed", "The source mesh changed. Save the working copy under a new name or discard it.");
		}

		std::string SaveConflict()
		{
			return Wui::Tr("panel.properties.fabric.save_conflict",
				"The shared cloth changed. Save as a new file to keep your edits, or discard them to reload.");
		}

		bool CheckSourceMesh(Entity owner, Fabric& asset, std::string& error)
		{
			if (asset.Shape != 6) return true;
			// A garment can follow a different character. Only an owner renderer
			// supplies a source mesh selection; the rig target never does.
			AssetRef modelRef {};
			int32_t selected = asset.SourceMeshIndex;
			if (owner.IsValid() && owner.HasComponent<SkinnedMeshRendererComponent>())
			{
				const auto& renderer = owner.GetComponent<SkinnedMeshRendererComponent>();
				modelRef = renderer.Mesh;
				selected = renderer.MeshIndex;
			}
			else if (owner.IsValid() && owner.HasComponent<MeshRendererComponent>())
			{
				const auto& renderer = owner.GetComponent<MeshRendererComponent>();
				modelRef = renderer.Mesh;
				selected = renderer.MeshIndex;
			}
			Asset::WModelData model;
			// MatchesModel only accepts an unspecified legacy index on a single
			// mesh (including a WModel with one implicit, unpartitioned range).
			const int32_t index = modelRef.HasPath() ? selected : std::max(0, asset.SourceMeshIndex);
			if (!asset.Model.empty() && (!modelRef.HasPath() || modelRef.Path == StringPool::Get().InternPath(asset.Model)) &&
				Asset::WModelIO::ReadFile(asset.Model, model, &error) && IO::MatchesModel(asset, model, index, &error))
			{
				asset.SourceMeshIndex = index;
				return true;
			}
			error = Wui::Tr("panel.properties.fabric.model_changed",
				"The source model or selected mesh no longer matches this cloth. Restore the source or discard the edits and reload.");
			return false;
		}

		struct FileChange
		{
			fs::path Path;
			std::string Logical;
			Draft Before, After;

			// Never erase or overwrite a file changed externally since the last edit.
			bool Apply(PanelHost& host, bool forward, std::string& error, bool saving = false) const
			{
				const Draft& prior = forward ? Before : After;
				const Draft& next = forward ? After : Before;
				std::error_code ec;
				const auto unchanged = [&]()
				{
					Fabric disk;
					const bool exists = fs::exists(Path, ec);
					if (!ec && exists == bool(prior) && (!prior ||
						(IO::ReadFile(Path.u8string(), disk, &error) && SameFabric(*prior, disk)))) return true;
					error = saving && prior ? SaveConflict() :
						Wui::Tr("panel.properties.fabric.conflict", "File changed or already exists. Choose a new path.");
					return false;
				};
				if (next)
				{
					fs::create_directories(Path.parent_path(), ec);
					if (ec) { error = ec.message(); return false; }
					auto temp = Path;
					temp += "." + std::to_string(GenerateAssetId().Value) + ".tmp";
					Fabric reloaded;
					if (!IO::WriteFile(temp.u8string(), *next, &error) ||
						!IO::ReadFile(temp.u8string(), reloaded, &error) || !SameFabric(*next, reloaded))
					{
						fs::remove(temp, ec);
						if (error.empty()) error = Wui::Tr("panel.properties.fabric.reload", "Saved cloth failed the reload check.");
						return false;
					}
					// Validate immediately before replacement, after the potentially expensive round trip.
					if (!unchanged()) { fs::remove(temp, ec); return false; }
					fs::rename(temp, Path, ec);
					if (ec)
					{
						error = ec.message();
						fs::remove(temp, ec);
						return false;
					}
				}
				else
				{
					if (!unchanged()) return false;
					if (!fs::remove(Path, ec)) { error = ec.message(); return false; }
				}
				ClothSystem::InvalidateAsset(Logical);
				Editor::AssetCatalog::InvalidateAll();
				host.RefreshAssetCatalog(Logical);
				return true;
			}
		};

		bool EngineMount(const fs::path& relative)
		{
			if (relative.empty()) return false;
			auto mount = (*relative.begin()).generic_u8string();
			std::transform(mount.begin(), mount.end(), mount.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return mount == "engine";
		}

		bool ResolveProjectPath(const fs::path& path, FileChange& file, std::string& error)
		{
			std::error_code ec;
			const auto root = fs::weakly_canonical(Paths::AssetRoot(), ec);
			if (!ec && !root.empty())
			{
				const auto full = fs::weakly_canonical(path, ec);
				const auto relative = full.lexically_relative(root);
				if (!ec && !relative.empty() && !relative.is_absolute() && *relative.begin() != ".." &&
					!EngineMount(relative) && LowerExtension(full) == ".wcloth" &&
					!full.stem().empty() && relative.generic_u8string().find(':') == std::string::npos)
				{
					file.Path = full;
					file.Logical = relative.generic_u8string();
					return true;
				}
			}
			error = Wui::Tr("panel.properties.fabric.bad_path", "Choose a .wcloth path inside the project asset folder.");
			return false;
		}

		template<class T>
		void Restore(Entity owner, const std::optional<T>& value)
		{
			if (value)
			{
				if (owner.HasComponent<T>()) owner.GetComponent<T>() = *value;
				else owner.AddComponent<T>(*value);
			}
			else if (owner.HasComponent<T>()) owner.RemoveComponent<T>();
		}

		Origin CaptureOrigin(Entity owner, const Snapshot& before)
		{
			const auto& cloth = *before.Cloth;
			Draft original;
			if (cloth.Fabric.HasPath())
			{
				// Use what the artist actually saw. Disk may already be newer than this frame.
				auto source = std::make_shared<Fabric>();
				if (ClothSystem::GetAsset(*owner.GetScene(), owner, *source) ||
					IO::ReadFile(PathOf(cloth.Fabric), *source))
					original = std::move(source);
			}
			return std::make_shared<DraftOrigin>(DraftOrigin { std::move(original), cloth, before.Interaction });
		}

		bool SetWorkingCopy(Workspace& work, Draft asset, Origin base, bool allowInactive)
		{
			const auto owner = work.Owner;
			auto& scene = *owner.GetScene();
			const auto* frame = ClothSystem::GetFrame(scene, owner);
			if (!asset)
				ClothSystem::ClearPreviewAsset(scene, owner);
			else if ((!allowInactive || frame) && !ClothSystem::SetPreviewAsset(scene, owner, *asset))
			{
				work.Error = Wui::Tr("panel.properties.fabric.preview_failed", "Invalid cloth preview. Check the mesh and joint names.");
				return false;
			}
			work.Preview = std::move(asset);
			work.Base = std::move(base);
			work.PreviewTopology = frame ? frame->TopologyRevision : 0;
			work.Error.clear();
			return true;
		}

		class Edit final : public IEditorCommand
		{
		public:
			Edit(PanelHost& host, Entity owner, const Snapshot& before, std::string label, FileChange file = {})
				: Host(host), SceneRef(host.GetActiveScene()), Before(before), Label(std::move(label)), File(std::move(file))
			{
				if (owner.IsValid())
				{
					Id = static_cast<uint64_t>(owner.GetComponent<UUIDComponent>().ID);
					After = std::make_shared<Snapshot>(Capture(owner));
				}
			}
			void Execute() override { Apply(true); }
			void Undo() override { Apply(false); }
			std::string_view GetName() const override { return Label; }
			std::shared_ptr<Snapshot> After;
		private:
			void Apply(bool forward)
			{
				const auto scene = SceneRef.lock();
				if (Id && (!scene || scene != Host.GetActiveScene() || scene->IsActive())) return;
				Entity owner = Id ? scene->GetEntityByUUID(Id) : Entity {};
				if (Id && !owner.IsValid()) return;
				if (!File.Path.empty())
				{
					// CommandHistory moves the entry even when a conflicting write
					// was refused. The opposite action must then be a no-op.
					if (forward == FileApplied) return;
					std::string error;
					if (!File.Apply(Host, forward, error)) { Host.Notify(error); return; }
					FileApplied = forward;
				}
				if (!Id) return;
				const Snapshot& state = forward ? *After : Before;
				Workspace& work = For(owner);
				work.DragEnd.reset();
				if (!state.Damage) Restore(owner, state.Damage);
				if (!state.Interaction) Restore(owner, state.Interaction);
				Restore(owner, state.Cloth);
				if (state.Interaction) Restore(owner, state.Interaction);
				if (state.Damage) Restore(owner, state.Damage);
				if (state.Cloth)
				{
					if (state.Preview != work.Preview || state.Base != work.Base)
						SetWorkingCopy(work, state.Preview, state.Base, true);
				}
				else work = Workspace { owner };
				Host.MarkDocumentDirty();
			}
			PanelHost& Host;
			std::weak_ptr<Scene> SceneRef;
			uint64_t Id = 0;
			Snapshot Before;
			std::string Label;
			FileChange File;
			bool FileApplied = true;
		};
	}

	Workspace& For(Entity owner)
	{
		for (auto& state : s_Workspaces)
			if (state.Owner == owner) return state;
		s_Workspaces.emplace_back();
		s_Workspaces.back().Owner = owner;
		return s_Workspaces.back();
	}

	void Erase(Entity owner)
	{
		s_Workspaces.remove_if([owner](const Workspace& w) { return w.Owner == owner; });
	}

	void SetTool(Workspace& work, Tool mode)
	{
		const bool brush = mode == Tool::Paint || mode == Tool::Smooth;
		if (!brush || (work.Mode != Tool::Paint && work.Mode != Tool::Smooth))
			work.AutoWeights = brush;
		work.Mode = mode;
		if (!brush) ClothSystem::SetWeightPreview(*work.Owner.GetScene(), work.Owner, false);
	}

	void SyncWeightPreview(Entity active)
	{
		static Entity previous;
		if (previous != active)
		{
			if (previous.IsValid()) ClothSystem::SetWeightPreview(*previous.GetScene(), previous, false);
			previous = active;
		}
		if (!active.IsValid()) return;
		const auto& work = For(active);
		auto& scene = *active.GetScene();
		const auto* frame = ClothSystem::GetFrame(scene, active);
		if (!frame) return;
		if (frame->WeightPreview != work.AutoWeights)
			ClothSystem::SetWeightPreview(scene, active, work.AutoWeights);
		if ((work.AutoWeights || active.GetComponent<ClothComponent>().DebugView == 6) && frame->WeightChannel != work.Channel)
			ClothSystem::SetWeightChannel(scene, active, static_cast<uint8_t>(work.Channel));
	}

	void SyncPreviews(const Ref<Scene>& scene)
	{
		s_Workspaces.remove_if([](const Workspace& w) {
			return !w.Owner.IsValid() || (!w.Owner.HasComponent<ClothComponent>() &&
				!w.Owner.HasComponent<ClothInteractionComponent>() && !w.Owner.HasComponent<ClothDamageComponent>());
		});
		if (!scene || scene->IsActive()) { SyncWeightPreview({}); return; }
		for (auto& w : s_Workspaces)
		{
			if (!w.Preview || w.Owner.GetScene() != scene.get() || !w.Owner.HasComponent<ClothComponent>()) continue;
			const auto* frame = ClothSystem::GetFrame(*scene, w.Owner);
			if (!frame || frame->TopologyRevision == w.PreviewTopology) continue;
			w.PreviewTopology = frame->TopologyRevision;
			// A new instance may have replaced the preview after undoing Save As or re-enabling cloth.
			const auto* source = ClothSystem::PeekAsset(*scene, w.Owner);
			if (!source) continue;
			if (!w.Base || !SameBinding(w.Base->Cloth, w.Owner.GetComponent<ClothComponent>()) ||
				(w.Base->Cloth.Fabric.HasPath() && source->Id != w.Preview->Id) ||
				source->Shape != w.Preview->Shape || source->Model != w.Preview->Model ||
				source->SourceMeshIndex != w.Preview->SourceMeshIndex || source->TargetSubmesh != w.Preview->TargetSubmesh ||
				source->Indices != w.Preview->Indices || source->Vertices.size() != w.Preview->Vertices.size() ||
				!std::equal(source->Vertices.begin(), source->Vertices.end(), w.Preview->Vertices.begin(),
					[](const auto& a, const auto& b) { return a.ModelVertex == b.ModelVertex && a.Position == b.Position && a.UV == b.UV; }))
			{
				w.Error = SourceChanged();
				continue;
			}
			if (!SameFabric(*source, *w.Preview)) SetWorkingCopy(w, w.Preview, w.Base, false);
		}
	}

	Snapshot Capture(Entity owner)
	{
		Snapshot result;
		if (owner.HasComponent<ClothComponent>()) result.Cloth = owner.GetComponent<ClothComponent>();
		if (owner.HasComponent<ClothInteractionComponent>()) result.Interaction = owner.GetComponent<ClothInteractionComponent>();
		if (owner.HasComponent<ClothDamageComponent>()) result.Damage = owner.GetComponent<ClothDamageComponent>();
		const auto& work = For(owner);
		result.Preview = work.Preview;
		result.Base = work.Base;
		return result;
	}

	void Commit(PanelHost& host, Entity owner, const Snapshot& before, const std::string& label,
		const std::string& dragField)
	{
		auto& work = For(owner);
		if (!dragField.empty() && work.DragField == dragField)
		{
			if (auto end = work.DragEnd.lock())
			{
				*end = Capture(owner);
				host.MarkDocumentDirty();
				return;
			}
		}
		auto edit = std::make_unique<Edit>(host, owner, before, label);
		work.DragField = dragField;
		work.DragEnd = edit->After;
		host.PushCommand(std::move(edit));
		host.MarkDocumentDirty();
	}

	bool ApplyDraft(Entity owner, Draft asset)
	{
		auto& work = For(owner);
		if (!asset) return SetWorkingCopy(work, {}, {}, true);
		const auto* current = ClothSystem::PeekAsset(*owner.GetScene(), owner);
		if ((work.Base && !SameBinding(work.Base->Cloth, owner.GetComponent<ClothComponent>())) ||
			(work.Preview && work.Preview != asset && (!current || !SameFabric(*current, *work.Preview))))
		{
			work.Error = SourceChanged();
			return false;
		}
		const auto base = work.Base ? work.Base : CaptureOrigin(owner, Capture(owner));
		return SetWorkingCopy(work, std::move(asset), base, false);
	}

	void BeginOverride(Entity owner, const Snapshot& before)
	{
		auto& work = For(owner);
		if (work.Base || !before.Cloth || !before.Cloth->Fabric.HasPath()) return;
		const auto base = CaptureOrigin(owner, before);
		// Material edits alone can overwrite the same file as another entity's paint.
		// Pin the original mesh even when no brush or joint control has been used.
		SetWorkingCopy(work, base->Original, base, true);
	}

	bool CreateAsset(PanelHost& host, const std::filesystem::path& path, std::string* error)
	{
		FileChange file;
		std::string message;
		auto generated = std::make_shared<Fabric>();
		if (!ResolveProjectPath(path, file, message) || !IO::Generate(ClothComponent {}, *generated, &message))
		{
			if (error) *error = message;
			return false;
		}
		file.After = generated;
		if (!file.Apply(host, true, message))
		{
			if (error) *error = message;
			return false;
		}
		host.PushCommand(std::make_unique<Edit>(host, Entity {}, Snapshot {},
			Wui::Tr("panel.properties.fabric.create", "Create cloth asset"), std::move(file)));
		return true;
	}

	bool WritableSource(const std::string& logical)
	{
		const auto relative = fs::u8path(logical);
		if (relative.empty() || relative.has_root_path() || EngineMount(relative) ||
			std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end()) return false;
		std::error_code ec;
		const auto status = fs::status(Paths::AssetRoot() / relative, ec);
		return !ec && fs::is_regular_file(status) && (status.permissions() & fs::perms::owner_write) != fs::perms::none;
	}

	Draft SaveDocument(PanelHost& host, std::string& logical, Draft draft, Draft expected, std::string& error)
	{
		error.clear();
		FileChange file;
		const auto relative = fs::u8path(logical);
		if (host.IsReadOnlyMode() || (expected && !WritableSource(logical)))
		{
			error = Wui::Tr("panel.cloth.read_only", "This source is read-only. Save a project copy in Edit mode.");
			return {};
		}
		if (!draft || relative.empty() || relative.has_root_path() ||
			std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end())
		{
			error = Wui::Tr("panel.properties.fabric.bad_path", "Choose a .wcloth path inside the project asset folder.");
			return {};
		}
		if (!ResolveProjectPath(Paths::AssetRoot() / relative, file, error)) return {};
		if (expected && draft->Id != expected->Id) { error = SaveConflict(); return {}; }
		auto asset = std::make_shared<Fabric>(*draft);
		if (!CheckSourceMesh({}, *asset, error)) return {};
		if (!expected) asset->Id = GenerateAssetId().Value;
		file.Before = std::move(expected);
		file.After = asset;
		if (!file.Apply(host, true, error, true)) return {};
		Fabric disk;
		if (!IO::ReadFile(file.Path.u8string(), disk, &error) || !SameFabric(*asset, disk))
		{
			if (error.empty()) error = Wui::Tr("panel.properties.fabric.reload", "Saved cloth failed the reload check.");
			return {};
		}
		logical = file.Logical;
		return asset;
	}

	bool Save(PanelHost& host, Entity owner, const std::string& logical, bool copy)
	{
		auto& work = For(owner);
		auto& component = owner.GetComponent<ClothComponent>();
		const auto before = Capture(owner);
		FileChange file;
		work.Error.clear();
		const auto relative = fs::u8path(logical);
		if (relative.has_root_path() || std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end())
		{
			work.Error = Wui::Tr("panel.properties.fabric.bad_path", "Choose a .wcloth path inside the project asset folder.");
			return false;
		}
		if (!ResolveProjectPath(Paths::AssetRoot() / relative, file, work.Error)) return false;
		auto asset = std::make_shared<Fabric>();
		if (work.Preview) *asset = *work.Preview;
		else if (!ClothSystem::GetAsset(*owner.GetScene(), owner, *asset))
		{
			work.Error = Wui::Tr("panel.properties.fabric.no_mesh", "No editable mesh. Enable cloth and check the source.");
			return false;
		}
		if (copy) asset->Id = GenerateAssetId().Value;
		else
		{
			// No draft means the currently loaded mesh itself is the baseline. In
			// particular, do not take a fresh disk snapshot and trust a matching ID.
			file.Before = work.Base ? work.Base->Original : std::make_shared<Fabric>(*asset);
			if (!file.Before || (work.Base && !SameBinding(work.Base->Cloth, component)) ||
				PathOf(component.Fabric) != logical || asset->Id != file.Before->Id ||
				(component.Fabric.Identity.IsValid() && component.Fabric.Identity.Value != asset->Id))
			{
				work.Error = SaveConflict();
				return false;
			}
		}
		if (!CheckSourceMesh(owner, *asset, work.Error)) return false;
		if (component.Material.HasPath()) asset->Material = PathOf(component.Material);
		if (before.Interaction && before.Interaction->OverrideMaterial)
		{
			asset->Fabric = IO::MaterialOf(*before.Interaction);
			asset->Preset = component.Preset;
		}
		file.After = std::move(asset);
		if (!file.Apply(host, true, work.Error, true)) return false;
		component.Fabric = AssetRef::FromPath(file.Logical);
		component.Fabric.Identity = AssetId{file.After->Id};
		// These overrides now live in the file. Continuing to override it here
		// would bake stale values back over the next artist's material changes.
		if (component.Material.HasPath()) component.Material = {};
		if (before.Interaction && before.Interaction->OverrideMaterial)
			owner.GetComponent<ClothInteractionComponent>().OverrideMaterial = 0;
		ApplyDraft(owner, nullptr);
		ClothSystem::Reset(*owner.GetScene(), owner);
		work.DragEnd.reset();
		host.PushCommand(std::make_unique<Edit>(host, owner, before,
			Wui::Tr("panel.properties.fabric.save_cmd", "Save cloth"), std::move(file)));
		host.MarkDocumentDirty();
		host.Notify(Wui::Tr("panel.properties.fabric.saved", "Saved cloth") + "  " + logical);
		return true;
	}

	std::vector<std::string> ShapeNames()
	{
		return { Wui::Tr("panel.hierarchy.cloth.curtain", "Curtain"), Wui::Tr("panel.hierarchy.cloth.flag", "Flag"),
			Wui::Tr("panel.hierarchy.cloth.cape", "Cape"), Wui::Tr("panel.hierarchy.cloth.skirt", "Skirt"),
			Wui::Tr("panel.hierarchy.cloth.table", "Tablecloth"), Wui::Tr("panel.hierarchy.cloth.net", "Cargo net"),
			Wui::Tr("panel.hierarchy.cloth.custom", "Custom mesh"), Wui::Tr("panel.hierarchy.cloth.scarf", "Scarf") };
	}

	bool CanConvert(Entity entity)
	{
		return entity.IsValid() && entity.HasComponent<TransformComponent>() && !entity.HasComponent<ClothComponent>() &&
			((entity.HasComponent<MeshRendererComponent>() && entity.GetComponent<MeshRendererComponent>().Mesh.HasPath()) ||
			 (entity.HasComponent<SkinnedMeshRendererComponent>() && entity.GetComponent<SkinnedMeshRendererComponent>().Mesh.HasPath()));
	}

	void Place(PanelHost& host, const std::string& logical)
	{
		const auto scene = host.GetActiveScene();
		if (!scene) return;
		const auto& registry = static_cast<const Scene&>(*scene).GetRegistry();
		const auto path = StringPool::Get().InternPath(logical);
		for (auto entity : registry.view<ClothComponent>())
		{
			const auto& component = registry.get<ClothComponent>(entity);
			if (component.Fabric.Path == path && scene->IsEntityInActiveDataLayers(entity))
			{
				host.SetSelectedEntity(Entity(scene.get(),entity));
				return;
			}
		}
		if (scene->IsActive() || host.IsReadOnlyMode())
		{
			host.Notify(Wui::Tr("notice.asset.cloth_edit_mode", "Open cloth in an editable scene to place an instance."));
			return;
		}
		Fabric asset;
		std::string error;
		if (!IO::ReadFile(logical,asset,&error)) { host.Notify(error); return; }
		const auto camera = host.GetGizmoCamera();
		const float distance = camera.Distance > 0.1f && camera.Distance < 50.f ? 0.5f*camera.Distance : 3.f;
		const auto center = camera.Position + distance*camera.Forward;
		auto lo = asset.Vertices.front().Position, hi = lo;
		for (const auto& v : asset.Vertices)
		{
			lo = glm::min(lo,v.Position);
			hi = glm::max(hi,v.Position);
		}
		const bool wearable = asset.Shape == 2 || asset.Shape == 3 || asset.Shape == 7 || !asset.AnchorBone.empty();
		Entity selected = host.GetSelectedEntity();
		const uint64_t target = wearable && selected.IsValid() && selected.GetScene() == scene.get() &&
			selected.HasComponent<SkinnedMeshRendererComponent>() && selected.HasComponent<UUIDComponent>()
			? static_cast<uint64_t>(selected.GetComponent<UUIDComponent>().ID) : 0;
		const auto origin = target ? glm::vec3(0) : center - 0.5f*(lo+hi);
		const auto name = std::filesystem::u8path(logical).stem().u8string();
		scene->DeferStructuralChange([&host, path, name, origin, target, shape=asset.Shape, preset=asset.Preset,
			identity=asset.Id, submesh=asset.TargetSubmesh, extent=hi-lo](Scene& s)
		{
			Entity owner = Entity::CreateEntity(&s,name);
			owner.AddComponent<TransformComponent>().SetLocation(origin);
			auto& cloth = owner.AddComponent<ClothComponent>();
			cloth.Fabric.Path = path;
			cloth.Fabric.Identity = AssetId{identity};
			cloth.TargetEntityUuid = target;
			cloth.Shape = shape;
			cloth.Preset = preset;
			cloth.TargetSubmesh = submesh;
			cloth.Width = std::clamp(extent.x,0.05f,100.f);
			cloth.Length = std::clamp(std::max(extent.y,extent.z),0.05f,100.f);
			AddClothSettings(owner, cloth);
			host.SetSelectedEntity(owner);
			host.PushCommand(std::make_unique<EntityCreateCommand>(owner,Wui::Tr("notice.asset.place_cloth","Place cloth")));
			host.MarkDocumentDirty();
		});
	}

	bool Paint(Stroke& stroke, const ClothHit& hit, bool smooth)
	{
		Entity owner = stroke.Owner;
		auto& work = For(owner);
		Scene& scene = *owner.GetScene();
		const auto* frame = ClothSystem::GetFrame(scene, owner);
		if (!frame || hit.Triangle >= frame->Indices.size() / 3) return false;
		if (!stroke.Working)
		{
			stroke.Before = Capture(owner);
			auto asset = std::make_shared<Fabric>();
			if (!ClothSystem::GetAsset(scene, owner, *asset)) return false;
			if (asset->Indices != frame->Indices || asset->Vertices.size() != frame->Positions.size())
			{
				work.Error = Wui::Tr("panel.properties.fabric.reset_first", "Reset the cut or torn mesh before painting.");
				return false;
			}
			stroke.Neighbors.resize(asset->Vertices.size());
			for (size_t i = 0; i < asset->Indices.size(); i += 3)
			{
				for (size_t k = 0; k < 3; ++k)
				{
					const auto a = asset->Indices[i + k], b = asset->Indices[i + (k + 1) % 3];
					if (a >= stroke.Neighbors.size() || b >= stroke.Neighbors.size()) return false;
					stroke.Neighbors[a].push_back(b);
					stroke.Neighbors[b].push_back(a);
				}
			}
			for (auto& list : stroke.Neighbors)
			{
				std::sort(list.begin(), list.end());
				list.erase(std::unique(list.begin(), list.end()), list.end());
			}
			stroke.Working = std::move(asset);
		}
		auto& vertices = stroke.Working->Vertices;
		const auto& points = frame->Positions;
		if (points.size() != vertices.size() || frame->Indices.size() != stroke.Working->Indices.size()) return false;
		if (!stroke.PaintMask.empty() && stroke.PaintMask.size() != vertices.size()) return false;

		// Distance along the surface prevents painting a second fold directly behind the first.
		using Entry = std::pair<float, uint32_t>;
		std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
		std::vector<float> distance(points.size(), work.Radius);
		const auto enqueue = [&](uint32_t i, float d)
		{
			if (d < distance[i]) { distance[i] = d; queue.emplace(d, i); }
		};
		for (size_t k = 0; k < 3; ++k)
		{
			const uint32_t i = frame->Indices[static_cast<size_t>(hit.Triangle) * 3 + k];
			if (i >= points.size()) return false;
			enqueue(i, glm::distance(points[i], hit.Point));
		}
		if (queue.empty() && hit.Vertex < points.size()) enqueue(hit.Vertex, 0.0f);
		constexpr float ClothWeights::* channels[] = { &ClothWeights::Pin, &ClothWeights::MaxDistance,
			&ClothWeights::Stiffness, &ClothWeights::Thickness, &ClothWeights::Strength };
		const auto member = channels[work.Channel];
		std::vector<std::pair<uint32_t, float>> changes;
		while (!queue.empty())
		{
			const auto [d, i] = queue.top();
			queue.pop();
			if (d > distance[i]) continue;
			const auto& neighbors = stroke.Neighbors[i];
			float sum = 0;
			for (const auto j : neighbors)
			{
				enqueue(j, d + glm::distance(points[i], points[j]));
				sum += vertices[j].Weights.*member;
			}
			// Propagate the brush footprint across the actual surface, but
			// never write to a protected vertex, including for smoothing.
			if (!stroke.PaintMask.empty() && !stroke.PaintMask[i]) continue;
			const float target = smooth && !neighbors.empty() ? sum / static_cast<float>(neighbors.size()) : work.Values[work.Channel];
			const float t = 1.0f - d / work.Radius;
			const float previous = vertices[i].Weights.*member;
			const float lo = work.Channel >= 3 ? 0.01f : 0.0f;
			const float hi = work.Channel == 0 ? 1.0f : work.Channel == 1 ? 100.0f : 4.0f;
			const float next = std::clamp(glm::mix(previous, target, work.Strength * t * t * (3.0f - 2.0f * t)), lo, hi);
			if (next != previous) changes.emplace_back(i, next);
		}
		if (changes.empty()) return false;
		// Jacobi update: every neighbor average above samples the same pre-dab state.
		for (const auto& [i, value] : changes)
		{
			auto& weights = vertices[i].Weights;
			if (work.Channel == 0 && weights.Pin >= 0.999f && value < 0.999f && weights.MaxDistance == 0)
				weights.MaxDistance = ClothWeights {}.MaxDistance;
			weights.*member = value;
		}
		if (!ApplyDraft(owner, stroke.Working)) return false;
		stroke.Changed = true;
		return true;
	}

	void EndStroke(PanelHost& host, Stroke& stroke)
	{
		if (stroke.Owner.IsValid() && stroke.Owner.HasComponent<ClothComponent>())
		{
			if (stroke.Mode == Tool::Grab)
				ClothSystem::Release(*stroke.Owner.GetScene(), stroke.Owner);
			if (stroke.Changed && stroke.Owner.GetScene() == host.GetActiveScene().get())
				Commit(host, stroke.Owner, stroke.Before, Wui::Tr("panel.properties.fabric.paint", "Paint cloth weights"));
		}
		stroke = {};
	}

	void Create(PanelHost& host, const glm::vec3& spawn, uint8_t shape, const std::string& name)
	{
		const auto scene = host.GetActiveScene();
		if (!scene || scene->IsActive() || host.IsReadOnlyMode()) return;
		Entity selected = host.GetSelectedEntity();
		if (selected.IsValid() && selected.GetScene() != scene.get()) selected = {};
		if (shape == 6 && !CanConvert(selected)) return;
		const bool garment = shape == 2 || shape == 3 || shape == 7;
		const bool bound = garment && selected.IsValid() && selected.HasComponent<SkinnedMeshRendererComponent>()
			&& selected.HasComponent<UUIDComponent>();
		const uint64_t target = bound ? static_cast<uint64_t>(selected.GetComponent<UUIDComponent>().ID) : 0;
		scene->DeferStructuralChange([&host, selected, spawn, target, shape, name](Scene& s)
		{
			const bool convert = shape == 6;
			if (convert && !CanConvert(selected)) return;
			Entity owner = convert ? selected : Entity::CreateEntity(&s, name);
			const auto before = convert ? Capture(owner) : Snapshot {};
			if (!convert) owner.AddComponent<TransformComponent>().SetLocation(target ? glm::vec3(0.0f) : spawn);
			auto& cloth = owner.AddComponent<ClothComponent>();
			cloth.Shape = shape;
			cloth.TargetEntityUuid = target;
			switch (shape)
			{
			case 1: cloth.Preset = 1; cloth.Length = 1.0f; break;
			case 2: cloth.Width = 0.60f; cloth.Length = 1.0f; break;
			case 3: cloth.Width = 0.98f; cloth.Length = 0.75f; cloth.Preset = 1; break;
			case 4: cloth.Width = 2.4f; cloth.Length = 1.8f; cloth.Preset = 1; break;
			case 5: cloth.Width = 2.0f; cloth.Length = 2.0f; cloth.Preset = 5; break;
			case 7: cloth.Width = 0.18f; cloth.Length = 0.8f; cloth.Columns = 11; cloth.Preset = 0; break;
			default: break;
			}
			AddClothSettings(owner, cloth);
			host.SetSelectedEntity(owner);
			if (convert) Commit(host, owner, before, name);
			else host.PushCommand(std::make_unique<EntityCreateCommand>(owner, name));
			host.MarkDocumentDirty();
		});
	}
}
