// This file is included from MaterialEditorPanel_Preview.cpp in namespace World.
namespace
{
	std::filesystem::file_time_type PreviewWriteTime(const std::filesystem::path& path)
	{
		std::error_code ec;
		return std::filesystem::last_write_time(path, ec);
	}

	std::vector<std::filesystem::file_time_type> PreviewWriteTimes(
		const std::vector<std::filesystem::path>& paths)
	{
		std::vector<std::filesystem::file_time_type> result;
		for (const auto& path : paths)
			result.push_back(PreviewWriteTime(path));
		return result;
	}
}

void MaterialEditorPanel::SetPreviewModel(const std::string& path, bool reloading)
{
	auto& model = m_PreviewModel;
	const auto root = ContentRootPath();
	if (!reloading && model.Path == path && model.Root == root && model.Error.empty())
		return;
	PreviewModel next;
	next.Path = path;
	next.Root = root;
	next.Reloading = reloading;
	if (reloading)
	{
		next.WasWhole = model.MeshAsset ? model.Slot == -1 : model.WasWhole;
		if (!model.MeshAsset)
		{
			next.Reloading = model.Reloading;
			next.PreviousSlot = model.PreviousSlot;
		}
		if (model.MeshAsset && model.Slot >= 0 && static_cast<size_t>(model.Slot) < model.Materials.size())
		{
			const auto& slots = model.MeshAsset->GetMaterialSlots();
			const auto& old = slots[static_cast<size_t>(model.Slot)];
			if (!old.empty() && std::count(slots.begin(), slots.end(), old) == 1)
				next.PreviousSlot = old;
		}
	}
	// BuildFromWModel produced a private snapshot, not a library cache entry.
	// Retire its upload after the in-flight draws that still reference it.
	Renderer3D::PurgeMeshGpu(model.MeshAsset.get());
	model = std::move(next);
	++m_ModelRequest;
	m_PreviewDirty = true;
	m_CurrentView.SubmitFailed = m_BaseView.SubmitFailed = false;
	m_CurrentView.Orbiting = m_BaseView.Orbiting = false;
	if (!reloading)
		m_OptionsScroll = 0.0f;
	InvalidatePreviewComparison(true);
	if (model.Path.empty())
		FramePreview();
}

void MaterialEditorPanel::BuildPreviewParts()
{
	auto& model = m_PreviewModel;
	const auto& mesh = *model.MeshAsset;
	const auto& nodes = mesh.GetNodes();
	const auto& ranges = mesh.GetMeshes();
	const auto& submeshes = mesh.GetSubmeshes();
	const auto* source = mesh.GetSkinSourceData();
	const auto& slots = mesh.GetMaterialSlots();
	model.Materials.resize(slots.size());
	model.Revisions.resize(slots.size());
	model.Versions.resize(slots.size());
	for (size_t i = 0; i < slots.size(); ++i)
		if (!slots[i].empty())
			model.Materials[i] = MaterialLibrary::Get().Load(slots[i]);

	// Resolve parent-first even when the serialized nodes are not topologically sorted.
	std::vector<glm::mat4> world(nodes.size(), glm::mat4(1.0f));
	std::vector<uint8_t> marks(nodes.size());
	std::vector<size_t> chain;
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		size_t cursor = i;
		while (cursor < nodes.size() && marks[cursor] == 0)
		{
			marks[cursor] = 1;
			chain.push_back(cursor);
			cursor = static_cast<size_t>(nodes[cursor].Parent);
		}
		if (cursor < nodes.size() && marks[cursor] == 1)
		{
			model.Error = Wui::Tr("panel.material.preview.cyclic", "Cyclic model hierarchy");
			model.MeshAsset.reset();
			return;
		}
		while (!chain.empty())
		{
			const size_t index = chain.back();
			chain.pop_back();
			const auto& n = nodes[index];
			const size_t parent = static_cast<size_t>(n.Parent);
			const glm::mat4 local = glm::translate(glm::mat4(1.0f), n.Translation)
				* glm::mat4_cast(n.Rotation) * glm::scale(glm::mat4(1.0f), n.Scale);
			world[index] = parent < nodes.size() ? world[parent] * local : local;
			marks[index] = 2;
		}
	}

	const auto addPart = [&](uint32_t sub, size_t range, int32_t node)
	{
		PreviewPart part;
		part.Node = node;
		part.Submesh = sub;
		if (node >= 0)
			part.Transform = world[static_cast<size_t>(node)];
		if (source && range < source->Meshes.size())
			part.Skin = source->Meshes[range].SkinIndex;
		const bool whole = sub == UINT32_MAX;
		if (!whole)
			part.Slot = submeshes[sub].MaterialSlot;
		const auto& bounds = whole ? mesh.GetBounds() : submeshes[sub].Bounds;
		const auto center = glm::vec3(part.Transform * glm::vec4(bounds.GetCenter(), 1.0f));
		const auto half = bounds.GetExtents();
		const glm::vec3 extent = glm::abs(glm::vec3(part.Transform[0])) * half.x
			+ glm::abs(glm::vec3(part.Transform[1])) * half.y + glm::abs(glm::vec3(part.Transform[2])) * half.z;
		if (model.Parts.empty())
			model.Bounds = { center - extent, center + extent };
		else
		{
			model.Bounds.Min = glm::min(model.Bounds.Min, center - extent);
			model.Bounds.Max = glm::max(model.Bounds.Max, center + extent);
		}
		model.Parts.push_back(part);
	};
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		const size_t index = static_cast<size_t>(nodes[i].MeshIndex);
		if (index >= ranges.size()) continue;
		const auto& range = ranges[index];
		for (size_t n = 0; n < range.SubmeshCount && range.FirstSubmesh + n < submeshes.size(); ++n)
			addPart(static_cast<uint32_t>(range.FirstSubmesh + n), index, static_cast<int32_t>(i));
	}
	if (model.Parts.empty())
	{
		for (size_t i = 0; i < submeshes.size(); ++i)
		{
			size_t index = 0;
			while (index < ranges.size() && !(i >= ranges[index].FirstSubmesh
				&& i - ranges[index].FirstSubmesh < ranges[index].SubmeshCount))
				++index;
			addPart(static_cast<uint32_t>(i), index, -1);
		}
		if (submeshes.empty()) addPart(UINT32_MAX, 0, -1);
	}
	const float radius = model.Bounds.GetRadius();
	if (!std::isfinite(radius) || radius <= 0.0f)
	{
		model.Error = Wui::Tr("panel.material.preview.empty", "No model geometry to frame");
		model.MeshAsset.reset();
		return;
	}
	const auto used = [&](size_t index)
	{
		return std::any_of(model.Parts.begin(), model.Parts.end(),
			[index](const PreviewPart& part) { return static_cast<size_t>(part.Slot) == index; });
	};
	if (model.Reloading && !model.WasWhole)
	{
		// Do not silently paint a different part after a reimport.
		model.Slot = -2;
		const auto it = std::find(slots.begin(), slots.end(), model.PreviousSlot);
		if (!model.PreviousSlot.empty() && it != slots.end()
			&& std::count(slots.begin(), slots.end(), *it) == 1 && used(it - slots.begin()))
			model.Slot = static_cast<int>(it - slots.begin());
	}
	else if (!model.Reloading && IsLocalMaterial()
		&& Editor::AssetSearch::LogicalPath(m_LocalTarget.ModelPath) == model.Path)
	{
		const auto slot = m_LocalTarget.Slot;
		model.Slot = slot < 0 ? -1 : (static_cast<size_t>(slot) < slots.size()
			&& slots == m_LocalTarget.Slots && used(static_cast<size_t>(slot)) ? slot : -2);
	}
	else if (!model.Reloading)
	{
		for (size_t i = 0; i < slots.size(); ++i)
		{
			if (!used(i)) continue;
			if (model.Slot == -1) model.Slot = static_cast<int>(i);
			if (!m_Path.empty() && MaterialLibrary::NormalizePath(slots[i]) == MaterialLibrary::NormalizePath(m_Path))
			{
				model.Slot = static_cast<int>(i);
				break;
			}
		}
	}
	if (source) model.Palettes.resize(source->Skins.size());
	FramePreview();
	m_PreviewDirty = true;
}

void MaterialEditorPanel::UpdatePreviewModel()
{
	if (!m_ModelRequest && IsLocalMaterial() && !m_LocalTarget.ModelPath.empty())
		SetPreviewModel(Editor::AssetSearch::LogicalPath(m_LocalTarget.ModelPath));
	auto& model = m_PreviewModel;
	const double now = ShaderWallClockSeconds();
	const auto root = ContentRootPath();
	if (!model.Path.empty() && model.Root != root)
		SetPreviewModel(model.Path);
	if (m_ModelLoad.valid() && m_ModelLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		auto loaded = m_ModelLoad.get();
		if (loaded.Request == m_ModelRequest && loaded.Root == root)
		{
			// A reimport may complete while an earlier copy is parsing. Don't
			// publish that copy, even transiently, or map its stale slot IDs.
			if (PreviewWriteTime(Editor::AssetSearch::DiskPath(model.Path)) != model.LastWrite)
				SetPreviewModel(model.Path, true);
			else
			{
				model.MeshAsset = std::move(loaded.MeshAsset);
				model.Error = std::move(loaded.Error);
				if (model.MeshAsset) BuildPreviewParts();
				else if (model.Error.empty())
					model.Error = Wui::Tr("panel.material.preview.model_error", "Could not load model");
			}
		}
	}
	if (model.Path.empty()) return;
	if (!m_ModelLoad.valid() && now >= model.NextCheck)
	{
		const auto disk = Editor::AssetSearch::DiskPath(model.Path);
		const auto stamp = PreviewWriteTime(disk);
		if (model.NextCheck > 0.0 && stamp != model.LastWrite)
			SetPreviewModel(model.Path, true);
		model.NextCheck = now + 0.75;
		model.LastWrite = stamp;
		if (!model.MeshAsset && model.Error.empty())
		{
			// Load an isolated mesh snapshot. A model editor can have uncommitted
			// slot edits in its cache, and must not receive this view's material.
			auto checked = model.Path;
			if (!Editor::AssetSearch::Normalize(checked, true) || checked != model.Path)
			{
				model.Error = Wui::Tr("panel.material.preview.model_error", "Could not load model");
				return;
			}
			m_ModelLoad = std::async(std::launch::async, [root, disk, path = model.Path, request = m_ModelRequest]
			{
				PreviewModelLoad result;
				result.Request = request;
				result.Root = root;
				try
				{
					Asset::WModelData data;
					std::string bytes;
					if (AssetDraftIO::Read(disk, bytes) && Asset::WModelIO::Parse(
						reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), data, &result.Error))
						result.MeshAsset = Mesh::BuildFromWModel(std::move(data), path, &result.Error);
				}
				catch (const std::exception& e) { result.Error = e.what(); }
				return result;
			});
		}
	}
	if (!model.MeshAsset) return;
	for (size_t i = 0; i < model.Materials.size(); ++i)
	{
		const auto& mat = model.Materials[i];
		if (!mat) continue;
		const auto version = MaterialSurfaceRuntime::PublishedVersion(mat->SurfaceKey());
		if (model.Revisions[i] != mat->GetRevision() || model.Versions[i] != version)
		{
			model.Revisions[i] = mat->GetRevision();
			model.Versions[i] = version;
			m_PreviewDirty = true;
		}
	}
	const auto* data = model.MeshAsset->GetSkinSourceData();
	if (!data || model.Clip < 0 || static_cast<size_t>(model.Clip) >= data->Animations.size()) return;
	const auto& animation = data->Animations[static_cast<size_t>(model.Clip)];
	const float time = AnimationSystem::AdvanceTime(0.0f, static_cast<float>(now - model.ClipStart),
		1.0f, true, true, animation.Duration);
	for (size_t i = 0; i < model.Palettes.size(); ++i)
	{
		if (i == 0)
			model.Palettes[i] = AnimationSystem::ComputePaletteAndNodeWorld(*data, 0, animation, time, model.NodeTransforms);
		else
			model.Palettes[i] = AnimationSystem::ComputePalette(*data, static_cast<uint32_t>(i), animation, time);
	}
	m_PreviewDirty = true;
}

bool MaterialEditorPanel::SubmitPreviewModel(const Ref<Material>& material, uint32_t slotBase,
	const glm::vec3& eye, const PreviewFrame& frame)
{
	const auto& model = m_PreviewModel;
	const auto& mesh = model.MeshAsset;
	const auto& weights = mesh->GetDefaultMorphWeights();
	const glm::mat4 centered = glm::translate(glm::mat4(1.0f), -model.Bounds.GetCenter());
	const bool skinned = mesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned;
	static const std::vector<glm::mat4> bindPose(Renderer3D::MaxBonePalette, glm::mat4(1.0f));
	struct Draw
	{
		const PreviewPart* Part;
		Ref<Material> MaterialAsset;
		glm::mat4 Transform;
		float Depth;
		bool PreviewSlot;
	};
	std::vector<Draw> draws;
	draws.reserve(model.Parts.size());
	const auto forward = -glm::normalize(eye);
	bool translucent = false;
	for (const auto& part : model.Parts)
	{
		const auto node = static_cast<size_t>(part.Node);
		const auto index = static_cast<size_t>(part.Slot);
		const bool previewSlot = model.Slot == -1 || (model.Slot >= 0 && model.Slot == part.Slot);
		const auto selected = previewSlot ? material
			: (index < model.Materials.size() ? model.Materials[index] : Ref<Material>());
		const glm::mat4 transform = centered * (node < model.NodeTransforms.size()
			? model.NodeTransforms[node] : part.Transform);
		float depth = std::numeric_limits<float>::infinity();
		if (selected && IsTranslucentBlendMode(selected->GetDesc().BlendMode))
		{
			translucent = true;
			const glm::vec3 center = part.Submesh == UINT32_MAX ? mesh->GetBounds().GetCenter()
				: mesh->GetSubmeshes()[part.Submesh].Bounds.GetCenter();
			depth = glm::dot(glm::vec3(transform * glm::vec4(center, 1.0f)) - eye, forward);
		}
		draws.push_back({ &part, selected, transform, depth, previewSlot });
	}
	// Opaque and masked surfaces write depth first. Draw translucent parts
	// back to front using the camera of this side of the comparison.
	if (translucent)
		std::stable_sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) { return a.Depth > b.Depth; });
	bool complete = true;
	Rhi::Handle<Rhi::DescriptorSet> bound;
	for (size_t i = 0; i < draws.size(); ++i)
	{
		// Two slots can share a Material instance. Selection follows the
		// submesh slot, never pointer equality or the sorted draw index.
		const auto& globals = draws[i].PreviewSlot || m_PreviewDisplay == PreviewDisplay::Lit
			? frame.Set : frame.LitSet;
		if (bound != globals)
		{
			frame.Commands->BindDescriptorSet(globals, 0);
			bound = globals;
		}
		const auto& part = *draws[i].Part;
		const auto& selected = draws[i].MaterialAsset;
		const auto& transform = draws[i].Transform;
		const uint32_t draw = slotBase + static_cast<uint32_t>(i);
		if (!weights.empty())
			Renderer3D::SetNextDrawOptions(0, weights.data(), static_cast<uint32_t>(weights.size()));
		uint32_t result;
		if (skinned)
		{
			const auto skin = static_cast<size_t>(part.Skin);
			const auto& palette = skin < model.Palettes.size() && !model.Palettes[skin].empty()
				? model.Palettes[skin] : bindPose;
			result = Renderer3D::SubmitSkinnedAtSlot(draw, mesh, part.Submesh, selected, transform,
				palette.data(), static_cast<uint32_t>(palette.size()), -1);
		}
		else if (part.Submesh == UINT32_MAX)
			result = Renderer3D::SubmitAtSlot(draw, mesh, selected, transform, -1);
		else
			result = Renderer3D::SubmitSubmeshAtSlot(draw, mesh, part.Submesh, selected, transform, -1);
		if (result == UINT32_MAX)
		{
			Renderer3D::ClearNextDrawOptions();
			complete = false;
		}
	}
	return complete;
}

void MaterialEditorPanel::PumpPreviewSurfaces()
{
	if (m_ShaderMode || !Renderer::GetDevice())
		return;
	const auto now = ShaderWallClockSeconds();
	const auto root = ContentRootPath();
	const auto backend = ShaderBackendIsVulkan() ? SurfaceShaderBackend::VulkanSpirV : SurfaceShaderBackend::OpenGLSpirV;
	std::vector<std::string> keys;
	const auto collect = [&](const Ref<Material>& material)
	{
		if (!material || material->ShaderPath().empty() || !material->SurfaceKeyOverride().empty()) return;
		const auto key = material->SurfaceKey();
		if (!key.empty() && std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
	};
	collect(PreviewMaterial());
	if (m_ComparePreview) collect(IsLocalMaterial() ? LocalBaseMaterial() : SavedMaterial());
	for (const auto& material : m_PreviewModel.Materials) collect(material);

	// Each panel queues at most one external compiler invocation at a time.
	// Only publish a result for a still-referenced, unchanged on-disk shader.
	bool busy = false;
	for (auto it = m_PreviewSurfaces.begin(); it != m_PreviewSurfaces.end();)
	{
		auto& job = it->second;
		const auto& key = it->first;
		const bool live = std::find(keys.begin(), keys.end(), key) != keys.end();
		if (job.Job.valid())
		{
			if (job.Job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			{
				SurfaceCompileResult result;
				try { result = job.Job.get(); }
				catch (const std::exception& e) { result.RawToolOutput = e.what(); }
				std::string current;
				if (live && job.Checked && job.Root == root && job.Backend == backend
					&& AssetDraftIO::Read(job.Dependencies.front(), current) && current == job.Source
					&& PreviewWriteTimes(job.Dependencies) == job.Timestamps)
				{
					if (result.Success)
					{
						const auto install = MaterialSurfaceRuntime::Install(key, result.Artifact);
						job.Error = install.Success ? std::string() : install.Error;
					}
					else
					{
						job.Error = result.Diagnostics.empty() ? result.RawToolOutput : result.Diagnostics.front().Message;
						if (job.Error.empty()) job.Error = Wui::Tr("panel.material.shader.compile.failed", "Compile failed");
					}
					m_PreviewDirty = true;
				}
				else job.Checked = false;
			}
			else busy = true;
		}
		if (!live && !job.Job.valid()) it = m_PreviewSurfaces.erase(it);
		else ++it;
	}
	for (const auto& key : keys)
	{
		auto& job = m_PreviewSurfaces[key];
		if (job.Job.valid()) continue;
		if (job.Checked && job.Root == root && job.Backend == backend && now < job.CheckAfter)
			continue;
		job.CheckAfter = now + kShaderDiskPollSeconds;
		const auto logical = std::filesystem::u8path(key);
		if (logical.empty() || logical.has_root_path() || logical != logical.lexically_normal()
			|| *logical.begin() == "..")
		{
			job.Error = Wui::Tr("panel.material.preview.invalid_path", "Invalid surface shader path");
			continue;
		}
		const auto disk = Editor::AssetSearch::DiskPath(key);
		std::string source;
		if (!AssetDraftIO::Read(disk, source) || source.empty())
		{
			job.Error = Wui::Tr("panel.material.preview.missing_shader", "Shader source unavailable");
			job.Checked = true;
			job.Root = root;
			job.Backend = backend;
			job.Source.clear();
			continue;
		}
		const auto includes = key.rfind("engine/", 0) == 0
			? SurfaceIncludeRoots(Paths::EngineContentRoot(), key.substr(7)) : SurfaceIncludeRoots(root, key);
		if (job.Checked && job.Root == root && job.Backend == backend && job.Source == source
			&& PreviewWriteTimes(job.Dependencies) == job.Timestamps)
		{
			if (!job.Error.empty())
			{
				auto paths = MaterialSurfaceCompiler::ResolveDependencies(source, includes);
				paths.insert(paths.begin(), disk);
				if (paths == job.Dependencies) continue;
			}
			else if (MaterialSurfaceRuntime::HasPipeline(key)) continue;
		}
		if (busy)
		{
			job.Checked = false;
			continue;
		}
		job.Root = root;
		job.Backend = backend;
		job.Checked = true;
		job.Source = source;
		job.Error.clear();
		job.Dependencies = MaterialSurfaceCompiler::ResolveDependencies(source, includes);
		job.Dependencies.insert(job.Dependencies.begin(), disk);
		job.Timestamps = PreviewWriteTimes(job.Dependencies);
		job.Job = std::async(std::launch::async, [source, key, backend, includes]
		{
			return MaterialSurfaceCompiler::CompileSurface(source, key, backend, includes);
		});
		busy = true;
	}
}

void MaterialEditorPanel::DrawPreviewSource(Wui::WuiContext& ctx, const Wui::WuiRect& row, const Wui::WuiTheme& theme)
{
	const auto generation = Editor::AssetSearch::Current().Generation;
	// During a cold scan the only entry is the primitive at index zero.
	// Publish the first real results to an already open search. Once there
	// are model rows, freeze their order until the popup has closed.
	if (m_ModelChoices.empty() || (m_ModelChoicesGeneration != generation
		&& (m_ModelChoices.size() == 1 || !ctx.IsPopupOpen(Wui::HashId("material.preview.source")))))
	{
		m_ModelChoices.assign(1, std::string());
		for (const auto& path : Editor::AssetCatalog::PathsFor(EditorAssetKind::Model))
			if (!AssetThumbnailCache::IsLodAssetPath(path))
				m_ModelChoices.push_back(path);
		m_ModelChoicesGeneration = generation;
	}
	const auto& model = m_PreviewModel;
	const auto primitive = m_PreviewMesh == PreviewMesh::Plane ? Wui::Tr("material.mesh.plane", "Plane")
		: m_PreviewMesh == PreviewMesh::Cube ? Wui::Tr("material.mesh.cube", "Cube")
		: Wui::Tr("material.mesh.sphere", "Sphere");
	m_ModelChoices.front() = model.Path.empty() ? primitive : Wui::Tr("panel.material.preview.primitives", "Primitives");
	const auto selectedModel = std::find(m_ModelChoices.begin() + 1, m_ModelChoices.end(), model.Path);
	int index = model.Path.empty() ? 0 : (selectedModel == m_ModelChoices.end() ? -1
		: static_cast<int>(selectedModel - m_ModelChoices.begin()));
	const auto display = model.Path.empty() ? m_ModelChoices.front() : std::filesystem::u8path(model.Path).stem().u8string();
	const auto compare = Wui::Tr("panel.material.preview.compare", "Compare");
	const float buttonW = std::min(row.W * 0.45f, theme.ControlHeight);
	const float sourceWidth = std::max(0.f, row.W - buttonW - theme.PadSmall);
	const Wui::WuiRect source { row.X, row.Y, sourceWidth, row.H };
	const Wui::WuiRect button { row.X + row.W - buttonW, row.Y, buttonW, row.H };
	const auto sourceId = Wui::HashId("material.preview.source");
	if (Wui::SearchableCombo(ctx, sourceId, source,
		Wui::Tr("panel.material.preview.source", "Preview model"), m_ModelChoices, index, theme, display)
		&& index >= 0 && static_cast<size_t>(index) < m_ModelChoices.size())
		SetPreviewModel(index == 0 ? std::string() : m_ModelChoices[static_cast<size_t>(index)]);
	if (!ctx.IsPopupOpen(sourceId))
		Wui::Tooltip(ctx, source, model.Path.empty() ? Wui::Tr("panel.material.preview.source_hint",
			"Choose a primitive or search project models. This does not change any asset.") : model.Path);
	const bool available = IsLocalMaterial() ? static_cast<bool>(LocalBaseMaterial()) : static_cast<bool>(SavedMaterial());
	if (Wui::ToolbarCommand(ctx, Wui::HashId("material.preview.compare"), button, "compare", compare,
		compare + "\n" + (available ? Wui::Tr("panel.material.preview.compare_hint",
			"Compare the saved or base material with the current edit.") :
			Wui::Tr("panel.material.preview.no_base", "No saved version to compare.")), theme, available, m_ComparePreview))
		m_ComparePreview = !m_ComparePreview;
	if (!available) m_ComparePreview = false;
	if (!m_ComparePreview)
	{
		m_BaseActive = false;
		if (m_BaseView.Gpu.Device || m_BaseView.TextureId)
			ReleaseGpuResources(m_BaseView, true);
	}
}

void MaterialEditorPanel::DrawPreviewSlots(Wui::WuiContext& ctx, const Wui::WuiRect& row, const Wui::WuiTheme& theme)
{
	auto& model = m_PreviewModel;
	if (!model.MeshAsset) return;
	const auto& slots = model.MeshAsset->GetMaterialSlots();
	const std::string all = Wui::Tr("panel.material.preview.whole", "Entire model");
	std::vector<std::string> options { all };
	std::vector<int> indices { -1 };
	int selected = model.Slot == -1 ? 0 : -1;
	for (size_t i = 0; i < slots.size(); ++i)
	{
		if (std::none_of(model.Parts.begin(), model.Parts.end(),
			[i](const PreviewPart& p) { return static_cast<size_t>(p.Slot) == i; })) continue;
		if (model.Slot == static_cast<int>(i)) selected = static_cast<int>(options.size());
		options.push_back(std::to_string(i + 1) + "  " + (slots[i].empty()
			? Wui::Tr("panel.material.preview.empty_slot", "Unassigned")
			: std::filesystem::u8path(slots[i]).stem().u8string()));
		indices.push_back(static_cast<int>(i));
	}
	const auto hint = Wui::Tr("panel.material.preview.rebind", "Model changed. Choose a slot again.");
	const auto slotId = Wui::HashId("material.preview.slot");
	if (Wui::Combo(ctx, slotId, row,
		Wui::Tr("panel.material.preview.slot", "Material slot"), options, selected, theme,
		selected < 0 ? hint : std::string()) && selected >= 0 && static_cast<size_t>(selected) < indices.size())
	{
		model.Slot = indices[static_cast<size_t>(selected)];
		m_PreviewDirty = true;
	}
	if (!ctx.IsPopupOpen(slotId))
		Wui::Tooltip(ctx, row, model.Slot == -1 ? all : model.Slot >= 0 && static_cast<size_t>(model.Slot) < slots.size()
			? slots[static_cast<size_t>(model.Slot)] : hint);
	const auto* data = model.MeshAsset->GetSkinSourceData();
	if (!data || data->Skins.empty() || data->Animations.empty()) return;
	std::vector<std::string> clips { Wui::Tr("panel.material.preview.bind", "Bind pose") };
	for (const auto& anim : data->Animations)
		clips.push_back(std::to_string(clips.size()) + "  " + anim.Name);
	const Wui::WuiRect clipRect { row.X, row.Y + row.H + theme.PadSmall, row.W, row.H };
	int clip = model.Clip + 1;
	if (Wui::Combo(ctx, Wui::HashId("material.preview.clip"), clipRect,
		Wui::Tr("panel.material.preview.animation", "Preview animation"), clips, clip, theme))
	{
		model.Clip = clip - 1;
		model.ClipStart = ShaderWallClockSeconds();
		model.NodeTransforms.clear();
		for (auto& palette : model.Palettes) palette.clear();
		m_PreviewDirty = true;
	}
}
