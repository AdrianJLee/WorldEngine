// Included in ClothAssetEditorPanel.cpp. All indices in this class address the
// immutable rest mesh. A UV seam may give one index two screen positions.
namespace
{
	struct ClothPattern
	{
		enum class View { Auto, Scene, Split, Pattern };
		enum class Operation { None, Fill, Smooth, Ramp };
		enum class Drag { None, Pan, Box, Ramp };
		enum class Combine { Replace, Add, Toggle, Remove };

		static constexpr float ClothWeights::* Members[] = {
			&ClothWeights::Pin, &ClothWeights::MaxDistance, &ClothWeights::Stiffness,
			&ClothWeights::Thickness, &ClothWeights::Strength
		};

		View Layout = View::Auto;
		bool Select3D = false, Wire = true, RampArmed = false, MaskBrush = true;
		std::array<float, 5> RampStart { 0.f, 0.f, 0.f, 0.01f, 0.01f };
		std::vector<uint8_t> Mask;
		size_t Count = 0;
		uint32_t Hover = UINT32_MAX;
		Operation Apply = Operation::None;

		// Geometry and neighborhoods survive all document edits. Reload builds
		// a new pattern, even when the file on disk has kept its old UUID.
		std::vector<glm::vec2> Points;
		std::vector<uint8_t> Wrapped;
		float Period = 0;
		// Contiguous buckets avoid a full rest mesh scan on every pointer move.
		static constexpr int Grid = 64;
		std::array<uint32_t, Grid * Grid + 1> Offsets {};
		std::vector<uint32_t> Candidates;
		std::vector<std::vector<uint32_t>> Adjacent;
		std::vector<uint8_t> Boundary;
		glm::vec2 Center { .5f, .5f }, Start {}, Pointer {}, Last {}, From {}, To {};
		float Zoom = 1;
		Drag Gesture = Drag::None;
		Combine Modifier = Combine::Replace;
		uint64_t LastFrame = 0;
		bool Dense = false, Degenerate = false;

		Rhi::Handle<Rhi::Texture> Texture;
		uint64_t TextureId = 0;
		uint32_t TextureGeneration = 0;
		bool Dirty = true;
		int Channel = -1;
		std::weak_ptr<const Fabric> Displayed;
		std::vector<float> Values;

		ClothPattern()
		{
			Renderer::RegisterDeviceReleaseHook(this, [this] { Release(false); });
		}
		~ClothPattern()
		{
			Renderer::UnregisterDeviceReleaseHook(this);
			Release(true);
		}
		ClothPattern(const ClothPattern&) = delete;
		ClothPattern& operator=(const ClothPattern&) = delete;

		void Release(bool defer)
		{
			auto& registry = Wui::WuiTextureRegistry::Get();
			if (TextureId && TextureGeneration == registry.Generation()) registry.Update(TextureId, {});
			TextureId = 0;
			if (Texture && defer) Renderer::QueueRelease([old = Texture] {});
			Texture = {};
			Dirty = true;
		}

		void Prepare(const Fabric& mesh)
		{
			if (!Points.empty()) return;
			const auto count = mesh.Vertices.size();
			Mask.resize(count);
			Points.resize(count);
			Wrapped.resize(count);
			glm::dvec2 lo(mesh.Vertices.front().UV), hi(lo);
			for (const auto& vertex : mesh.Vertices)
			{
				lo = glm::min(lo, glm::dvec2(vertex.UV));
				hi = glm::max(hi, glm::dvec2(vertex.UV));
			}
			if (mesh.Shape == 3)
			{
				// Only the generated periodic skirt is welded across U. Imported
				// meshes may have legitimate long edges or multiple UV tiles.
				for (size_t k = 0; k < mesh.Indices.size(); k += 3)
				{
					const auto* tri = &mesh.Indices[k];
					for (int j = 0; j < 3; ++j)
					{
						const auto a = tri[j], b = tri[(j + 1) % 3];
						const float u = mesh.Vertices[a].UV.x, v = mesh.Vertices[b].UV.x;
						if (std::abs(u - v) > .5f) Wrapped[u < v ? a : b] = 1;
					}
				}
				for (size_t i = 0; i < count; ++i)
					if (Wrapped[i]) hi.x = std::max(hi.x, double(mesh.Vertices[i].UV.x) + 1.);
			}
			const auto span = hi - lo;
			const double size = std::max(span.x, span.y);
			Degenerate = size <= 1.e-12;
			const double scale = Degenerate ? 0. : .96 / size;
			Period = mesh.Shape == 3 && size > .5 ? static_cast<float>(scale) : 0.f;
			for (size_t i = 0; i < count; ++i)
				Points[i] = glm::vec2((glm::dvec2(mesh.Vertices[i].UV) - lo - span * .5) * scale + .5);
			if (Degenerate) return;
			for (uint32_t i = 0; i < count; ++i)
				Locations(i, [&](glm::vec2 p) { ++Offsets[Bin(p.y) * Grid + Bin(p.x) + 1]; });
			for (size_t i = 1; i < Offsets.size(); ++i) Offsets[i] += Offsets[i - 1];
			Candidates.resize(Offsets.back());
			auto cursor = Offsets;
			for (uint32_t i = 0; i < count; ++i)
				Locations(i, [&](glm::vec2 p) { Candidates[cursor[Bin(p.y) * Grid + Bin(p.x)]++] = i; });
		}

		static int Bin(float coordinate)
		{
			return std::min(Grid - 1, int(std::clamp(coordinate, 0.f, 1.f) * Grid));
		}

		uint32_t Nearest(glm::vec2 uv, float radius) const
		{
			uint32_t result = UINT32_MAX;
			float best = radius * radius;
			if (uv.x < -radius || uv.y < -radius || uv.x > 1.f + radius || uv.y > 1.f + radius)
				return result;
			const int x0 = Bin(uv.x - radius), x1 = Bin(uv.x + radius);
			const int y0 = Bin(uv.y - radius), y1 = Bin(uv.y + radius);
			for (int y = y0; y <= y1; ++y)
			{
				const auto end = Offsets[y * Grid + x1 + 1];
				for (auto k = Offsets[y * Grid + x0]; k < end; ++k)
				{
					const uint32_t i = Candidates[k];
					Locations(i, [&](glm::vec2 p)
					{
						const auto delta = p - uv;
						const float dist = glm::dot(delta, delta);
						if (dist < best) { best = dist; result = i; }
					});
				}
			}
			return result;
		}

		template<class Visit>
		void Locations(uint32_t index, Visit visit) const
		{
			visit(Points[index]);
			if (Wrapped[index]) visit(Points[index] + glm::vec2(Period, 0.f));
		}

		void Neighbors(const Fabric& mesh)
		{
			if (!Adjacent.empty()) return;
			Adjacent.resize(Points.size());
			Boundary.resize(Points.size());
			for (size_t k = 0; k < mesh.Indices.size(); k += 3)
			{
				const auto* tri = &mesh.Indices[k];
				for (int j = 0; j < 3; ++j)
				{
					const auto a = tri[j], b = tri[(j + 1) % 3];
					Adjacent[a].push_back(b);
					Adjacent[b].push_back(a);
				}
			}
			for (size_t i = 0; i < Adjacent.size(); ++i)
			{
				auto& ring = Adjacent[i];
				std::sort(ring.begin(), ring.end());
				size_t unique = 0;
				for (size_t j = 0; j < ring.size();)
				{
					size_t end = j + 1;
					while (end < ring.size() && ring[j] == ring[end]) ++end;
					if (end == j + 1) Boundary[i] = 1;
					ring[unique++] = ring[j];
					j = end;
				}
				ring.resize(unique);
			}
		}

		void SelectionChanged()
		{
			Count = std::count(Mask.begin(), Mask.end(), uint8_t(1));
			if (!Count) RampArmed = false;
			Dirty = true;
		}

		static Combine How(const Wui::WuiInputState& input)
		{
			return input.Alt ? Combine::Remove : input.Ctrl ? Combine::Toggle
				: input.Shift ? Combine::Add : Combine::Replace;
		}

		void Set(uint32_t i, Combine op)
		{
			Mask[i] = op == Combine::Toggle ? !Mask[i] : op != Combine::Remove;
		}

		void Pick(uint32_t index, Combine op)
		{
			if (op == Combine::Replace) std::fill(Mask.begin(), Mask.end(), 0);
			if (index < Mask.size()) Set(index, op);
			SelectionChanged();
		}

		void Extend(const Fabric& mesh, bool shrink, bool linked)
		{
			Neighbors(mesh);
			if (linked)
			{
				std::vector<uint32_t> queue;
				for (uint32_t i = 0; i < Mask.size(); ++i) if (Mask[i]) queue.push_back(i);
				for (size_t k = 0; k < queue.size(); ++k)
					for (auto j : Adjacent[queue[k]])
						if (!Mask[j]) { Mask[j] = 1; queue.push_back(j); }
			}
			else
			{
				const auto before = Mask;
				for (size_t i = 0; i < Mask.size(); ++i)
				{
					if (!before[i]) continue;
					if (shrink && Boundary[i]) Mask[i] = 0;
					for (auto j : Adjacent[i])
					{
						if (!shrink) Mask[j] = 1;
						else if (!before[j]) Mask[i] = 0;
					}
				}
			}
			SelectionChanged();
		}

		Draft Edit(const Fabric& mesh, const ClothAuthoring::Workspace& work)
		{
			const auto operation = std::exchange(Apply, Operation::None);
			if (!Count || operation == Operation::None || Mask.size() != mesh.Vertices.size()) return {};
			if (operation == Operation::Smooth) Neighbors(mesh);
			const int c = work.Channel;
			const auto member = Members[c];
			const float target = work.Values[c];
			const glm::vec2 axis = To - From;
			const float length2 = glm::dot(axis, axis);
			auto result = std::make_shared<Fabric>(mesh);
			bool changed = false;
			for (uint32_t i = 0; i < Mask.size(); ++i)
			{
				if (!Mask[i]) continue;
				auto& weights = result->Vertices[i].Weights;
				float value = target;
				if (operation == Operation::Smooth)
				{
					if (Adjacent[i].empty()) continue;
					double sum = 0.;
					for (auto j : Adjacent[i]) sum += mesh.Vertices[j].Weights.*member;
					value = glm::mix(weights.*member, float(sum / Adjacent[i].size()), work.Strength);
				}
				if (operation == Operation::Ramp)
				{
					if (!(length2 > 0.f)) return {};
					glm::vec2 point = Points[i];
					// A welded index receives one value, sampled on the image
					// nearest the centre of the user's ramp.
					const float mid = (From.x + To.x) * .5f;
					if (Wrapped[i] && std::abs(point.x + Period - mid) < std::abs(point.x - mid))
						point.x += Period;
					const float t = std::clamp(glm::dot(point - From, axis) / length2, 0.f, 1.f);
					value = glm::mix(RampStart[c], target, t);
				}
				value = std::clamp(value, c >= 3 ? .01f : 0.f, c == 0 ? 1.f : c == 1 ? 100.f : 4.f);
				if (!std::isfinite(value) || weights.*member == value) continue;
				if (c == 0 && weights.Pin >= .999f && value < .999f && weights.MaxDistance == 0.f)
					weights.MaxDistance = ClothWeights {}.MaxDistance;
				weights.*member = value;
				changed = true;
			}
			return changed ? Draft(result) : Draft {};
		}

		static Rect Canvas(Rect area, const Wui::WuiTheme& theme)
		{
			// Keep the readout and legend outside the draggable image, even
			// when a zoomed-in vertex is at the very edge of the viewport.
			if (area.H >= 6 * theme.ControlHeight)
			{
				const float bar = theme.ControlHeight + theme.PadSmall;
				area.Y += bar;
				area.H -= 2 * bar;
			}
			return area;
		}
		float Scale(Rect view) const { return Zoom * std::max(1.f, std::min(view.W, view.H)); }
		glm::vec2 Display(Rect view, glm::vec2 uv) const
		{
			return glm::vec2(view.X + view.W * .5f, view.Y + view.H * .5f) + (uv - Center) * Scale(view);
		}
		glm::vec2 Uv(Rect view, glm::vec2 position) const
		{
			return Center + (position - glm::vec2(view.X + view.W * .5f, view.Y + view.H * .5f)) / Scale(view);
		}

		void Fit()
		{
			Zoom = 1.f;
			Center = { .5f, .5f };
			Gesture = Drag::None;
		}

		void Interact(Context& ctx, const Rect& view, const Wui::WuiTheme& t, bool enabled, bool canSelect);
		void Raster(const Draft& mesh, int channel, const Wui::WuiTheme& theme);
		void DrawMap(Context& ctx, Rect view, const Wui::WuiTheme& theme, uint32_t hot);
		void Draw(Context& ctx, Rect view, const Wui::WuiTheme& theme, const Draft& mesh, int channel,
			uint32_t picked3D, bool canSelect);
		float Controls(Context& ctx, Rect row, const Wui::WuiTheme& theme, const Fabric& mesh, bool enabled, bool keyboard);
	};

#include "WUI/Panels/ClothAssetEditorPanel_PatternCanvas.inl"
}
