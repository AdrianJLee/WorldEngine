#include "wldpch.h"
#include "World/Asset/ClothAsset.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/Application.h"
#include "World/Core/AssetId.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <unordered_map>

namespace World::Asset::ClothAssetIO
{
	namespace
	{
		constexpr uint32_t MaxVertices = 262144;
		constexpr uint32_t MaxIndices = MaxVertices * 8;
		constexpr uint32_t MaxCapsules = 256;
		constexpr size_t MaxBytes = 96u * 1024u * 1024u;
		constexpr float Pi = 3.14159265358979323846f;

		bool Fail(std::string* error, const std::string& reason)
		{
			if (error) *error = reason;
			return false;
		}

		bool ValidName(const std::string& name)
		{
			return name.size() <= 1024 && name.find_first_of("\r\n\0", 0, 3) == std::string::npos;
		}

		bool ValidReference(const std::string& path)
		{
			if (path.empty()) return true;
			if (!ValidName(path) || path[0] == '/' || path[0] == '\\' || path.find(':') != std::string::npos)
				return false;
			try
			{
				for (const auto& part : std::filesystem::u8path(path))
					if (part == "..") return false;
			}
			catch (const std::filesystem::filesystem_error&) { return false; }
			return true;
		}

		bool InRange(float x, float lo, float hi)
		{
			return std::isfinite(x) && lo <= x && x <= hi;
		}

		bool Finite(const glm::vec3& p)
		{
			return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
		}

		bool ValidFabric(const ClothMaterial& m)
		{
			return InRange(m.Density, 0.01f, 5.f) && InRange(m.WarpCompliance, 0, 0.01f)
				&& InRange(m.WeftCompliance, 0, 0.01f) && InRange(m.ShearCompliance, 0, 0.1f)
				&& InRange(m.BendCompliance, 0, 1) && InRange(m.Damping, 0, 30)
				&& InRange(m.Friction, 0, 2) && InRange(m.Thickness, 0.0001f, 0.1f)
				&& InRange(m.TearStrain, 0.01f, 5) && InRange(m.AirDrag, 0, 5);
		}

		void AssignPatches(ClothAsset& asset, uint32_t cols, uint32_t rows, bool closed)
		{
			const uint32_t edges = closed ? cols : cols - 1;
			asset.Indices.reserve(size_t(edges) * (rows - 1) * 6);
			for (uint32_t y = 0; y + 1 < rows; ++y)
			{
				for (uint32_t x = 0; x < edges; ++x)
				{
					const uint32_t a = y * cols + x, b = y * cols + (x + 1) % cols;
					const uint32_t c = a + cols, d = b + cols;
					if ((x + y) & 1u)
						asset.Indices.insert(asset.Indices.end(), {a,c,d,a,d,b});
					else
						asset.Indices.insert(asset.Indices.end(), {a,c,b,b,c,d});
				}
			}
		}
	}

	ClothMaterial Preset(uint8_t index)
	{
		// Silk, cotton, linen, denim, leather, canvas. These are editable starting points.
		static constexpr ClothMaterial kDefaults[] = {
			{0.060f, 6e-7f, 9e-7f, 1.5e-4f, 0.035f, 0.85f, 0.24f, 0.0012f, 0.28f, 0.82f},
			{0.155f, 3e-7f, 6e-7f, 8.0e-5f, 0.012f, 1.25f, 0.50f, 0.0020f, 0.38f, 1.05f},
			{0.335f, 1.4e-7f, 2.6e-7f, 1.15e-4f, 0.045f, 1.85f, 0.39f, 0.0024f, 0.32f, 1.18f},
			{0.420f, 8e-8f, 1e-7f, 1.6e-5f, 0.0015f, 2.1f, 0.60f, 0.0038f, 0.57f, 1.15f},
			{0.780f, 2e-7f, 2e-7f, 1.1e-5f, 0.0004f, 2.8f, 0.55f, 0.0045f, 0.68f, 0.94f},
			{0.520f, 3e-8f, 5e-8f, 0.8e-5f, 0.0008f, 2.4f, 0.68f, 0.0040f, 0.80f, 1.27f}
		};
		return kDefaults[index < 6 ? index : 2];
	}

	void ApplyPreset(ClothInteractionComponent& c, uint8_t preset)
	{
		const ClothMaterial m = Preset(preset);
		c.Density = m.Density;
		c.WarpCompliance = m.WarpCompliance;
		c.WeftCompliance = m.WeftCompliance;
		c.ShearCompliance = m.ShearCompliance;
		c.BendCompliance = m.BendCompliance;
		c.Damping = m.Damping;
		c.Friction = m.Friction;
		c.Thickness = m.Thickness;
		c.TearStrain = m.TearStrain;
		c.AirDrag = m.AirDrag;
	}

	ClothMaterial MaterialOf(const ClothInteractionComponent& c)
	{
		return {c.Density,c.WarpCompliance,c.WeftCompliance,c.ShearCompliance,c.BendCompliance,
			c.Damping,c.Friction,c.Thickness,c.TearStrain,c.AirDrag};
	}

	bool Validate(const ClothAsset& a, std::string* error)
	{
		if (error) error->clear();
		if (!a.Id || a.Version != 1 || a.Shape > 7 || a.Preset > 5 || a.TargetSubmesh < -1 || a.SourceMeshIndex < -1)
			return Fail(error, "Invalid cloth identity, version, shape, preset or submesh.");
		if (!ValidReference(a.Model) || !ValidReference(a.Material) || !ValidName(a.AnchorBone))
			return Fail(error, "Use content-relative references and single-line bone names.");
		if (a.Colliders.size() > MaxCapsules || !ValidFabric(a.Fabric))
			return Fail(error, "Invalid cloth physical parameters or capsule count.");
		for (const auto& cap : a.Colliders)
			if (cap.StartBone.empty() || cap.EndBone.empty() || !ValidName(cap.StartBone)
				|| !ValidName(cap.EndBone) || !InRange(cap.Radius, 0.001f, 10.0f))
				return Fail(error, "Invalid skeletal cloth collider.");
		if (a.Vertices.size() < 3 || a.Vertices.size() > MaxVertices || a.Indices.size() < 3
			|| a.Indices.size() > MaxIndices || a.Indices.size() % 3)
			return Fail(error, "Cloth requires a bounded triangle mesh.");
		for (const auto& vertex : a.Vertices)
		{
			const auto& w = vertex.Weights;
			if (!Finite(vertex.Position) || !std::isfinite(vertex.UV.x) || !std::isfinite(vertex.UV.y)
				|| !InRange(w.Pin,0,1) || !InRange(w.MaxDistance,0,100) || !InRange(w.Stiffness,0,4)
				|| !InRange(w.Thickness,0.01f,4) || !InRange(w.Strength,0.01f,4))
				return Fail(error, "Invalid cloth vertex or weight map value.");
		}
		std::vector<uint8_t> used(a.Vertices.size(), 0);
		std::unordered_map<uint64_t,uint8_t> edgeCounts;
		edgeCounts.reserve(a.Indices.size());
		for (size_t i = 0; i < a.Indices.size(); i += 3)
		{
			for (size_t k = 0; k < 3; ++k)
			{
				const auto x = a.Indices[i+k], y = a.Indices[i+(k+1)%3];
				if (x >= used.size() || y >= used.size()) return Fail(error,"Cloth vertex index out of range.");
				used[x] = 1;
				const auto edge = (uint64_t(std::min(x,y)) << 32u) | std::max(x,y);
				if (++edgeCounts[edge] > 2) return Fail(error,"Non-manifold cloth edge.");
			}
			const auto& p = a.Vertices[a.Indices[i]].Position;
			const auto cross = glm::cross(a.Vertices[a.Indices[i+1]].Position - p, a.Vertices[a.Indices[i+2]].Position - p);
			if (!Finite(cross) || glm::dot(cross,cross) < 1.e-20f)
				return Fail(error, "Zero-area or unbounded cloth triangle.");
		}
		if (std::find(used.begin(),used.end(),0) != used.end()) return Fail(error, "Cloth contains isolated vertices.");
		return true;
	}

	bool Generate(const ClothComponent& c, ClothAsset& out, std::string* error)
	{
		if (c.Shape == 6 || c.Shape > 7 || c.Preset > 5 || c.Columns < 3 || c.Columns > 128
			|| c.Rows < 3 || c.Rows > 128 || !InRange(c.Width,0.05f,100) || !InRange(c.Length,0.05f,100))
			return Fail(error, "Use a valid grid preset and dimensions or provide a model for custom cloth.");
		ClothAsset a;
		a.Id = GenerateAssetId().Value;
		a.Shape = c.Shape;
		a.Preset = c.Preset;
		a.Fabric = Preset(c.Preset);
		const uint32_t cols = c.Columns, rows = c.Rows;
		const bool skirt = c.Shape == 3;
		a.Vertices.reserve(cols * rows);
		for (uint32_t y = 0; y < rows; ++y)
		{
			const float v = float(y) / float(rows-1);
			for (uint32_t x = 0; x < cols; ++x)
			{
				const float u = float(x) / float(skirt ? cols : cols-1);
				ClothVertex p;
				p.UV = {u,v};
				p.Position = {(u-0.5f) * c.Width, -v * c.Length, 0.0f};
				bool pin = y == 0;
				switch (c.Shape)
				{
				case 0: // Curtain with shallow pleats and a rail.
					p.Position.z = 0.018f * c.Width * std::sin(12.f * Pi * u);
					break;
				case 1: // Flag hoist aligned with the local origin.
					p.Position.x = c.Width * u;
					p.Position.z = 0.02f * c.Width * u * std::sin(3.0f * Pi * u + Pi * v);
					pin = x == 0;
					break;
				case 2: // Back of the shoulder yoke in chest space.
					p.Position.x *= 1.0f + 0.4f * v;
					p.Position.y += 0.16f;
					p.Position.z = -0.13f - 0.065f * std::sin(Pi*u) - 0.10f * v;
					break;
				case 3: // Welded, flared tube. Width is the waist circumference.
				{
					const float angle = 2.f * Pi * u;
					const float radius = c.Width / (2.f * Pi) * (1.f + 0.95f*v + 0.055f*v*std::cos(angle*10.f));
					p.Position = {radius * std::sin(angle), 0.08f - v * c.Length, 0.89f * radius * std::cos(angle)};
					break;
				}
				case 4: // Unpinned tablecloth.
				case 5: // Load-bearing sheet suspended at its four corners.
					p.Position.z = (v-0.5f) * c.Length;
					p.Position.y = c.Shape == 5 ? -0.04f * c.Length * std::sin(Pi*u)*std::sin(Pi*v) : 0.0f;
					pin = c.Shape == 5 && (x==0 || x+1==cols) && (y==0 || y+1==rows);
					break;
				case 7:
					p.Position += glm::vec3(0.12f,0.0f,-0.14f - v*0.08f);
					break;
				}
				p.Weights.Pin = pin ? 1.f : 0.f;
				p.Weights.MaxDistance = std::min(100.0f, std::max(10.0f,2.f * (c.Width + c.Length)));
				a.Vertices.push_back(p);
			}
		}
		AssignPatches(a,cols,rows,skirt);
		if (!Validate(a,error)) return false;
		out = std::move(a);
		return true;
	}

	namespace
	{
		// Submesh numbers are global to a WModel. A renderer selects one MeshRange,
		// which can contain discontiguous ranges in the shared index buffer.
		template<class Visitor>
		bool VisitIndices(const WModelData& model, int32_t mesh, int32_t submesh, Visitor visit, std::string* error)
		{
			if (mesh < 0 || (model.Meshes.empty() ? mesh != 0 : size_t(mesh) >= model.Meshes.size()))
				return Fail(error, "The selected source mesh is missing.");
			size_t first = 0, count = model.Submeshes.size();
			if (!model.Meshes.empty())
			{
				const auto& range = model.Meshes[mesh];
				first = range.FirstSubmesh;
				count = range.SubmeshCount;
				if (!count || first > model.Submeshes.size() || count > model.Submeshes.size()-first)
					return Fail(error, "Invalid cloth source mesh range.");
			}
			if (submesh < -1 || (submesh >= 0 && (size_t(submesh) < first || size_t(submesh) >= first + count)))
				return Fail(error, "Select a cloth submesh belonging to the active mesh.");
			if (submesh >= 0) { first = size_t(submesh); count = 1; }
			size_t total = 0;
			auto part = [&](size_t start, size_t length)
			{
				if (length < 3 || length % 3 || length > MaxIndices - total ||
					start > model.Indices.size() || length > model.Indices.size()-start)
					return Fail(error, "Invalid cloth model triangle range.");
				for (size_t i = start; i < start + length; ++i)
				{
					const uint32_t index = model.Indices[i];
					if (index >= model.Vertices.size()) return Fail(error, "Invalid cloth model index.");
					if (!visit(total++,index)) return false;
				}
				return true;
			};
			if (!count) return part(0,model.Indices.size());
			for (size_t i = first; i < first + count; ++i)
				if (!part(model.Submeshes[i].IndexOffset,model.Submeshes[i].IndexCount)) return false;
			return true;
		}
	}

	bool MatchesModel(const ClothAsset& a, const WModelData& model, int32_t meshIndex, std::string* error)
	{
		if (error) error->clear();
		if (a.Shape != 6 || (a.SourceMeshIndex < 0 && model.Meshes.size() > 1) ||
			(a.SourceMeshIndex >= 0 && a.SourceMeshIndex != meshIndex))
			return Fail(error,"Cloth and renderer select different source meshes. Rebind the garment.");
		size_t checked = 0;
		if (!VisitIndices(model,meshIndex,a.TargetSubmesh,[&](size_t k,uint32_t index) {
			if (k >= a.Indices.size() || a.Indices[k] >= a.Vertices.size())
				return Fail(error,"Invalid cloth-to-source triangle mapping.");
			const auto& v = a.Vertices[a.Indices[k]];
			const auto& src = model.Vertices[index];
			if (v.ModelVertex != index || v.Position != src.Position || v.UV != src.TexCoord)
				return Fail(error,"Cloth source vertices changed. Rebind the garment before painting.");
			++checked;
			return true;
		},error)) return false;
		return checked == a.Indices.size() || Fail(error,"Cloth source topology changed.");
	}

	bool FromModel(const WModelData& model, int32_t submesh, ClothAsset& out, std::string* error, int32_t meshIndex)
	{
		ClothAsset a;
		a.Id = GenerateAssetId().Value;
		a.Shape = 6;
		a.TargetSubmesh = submesh;
		a.SourceMeshIndex = meshIndex;
		if (submesh >= 0 && size_t(submesh)<model.Submeshes.size())
		{
			const int32_t slot = model.Submeshes[submesh].MaterialSlot;
			if (slot >= 0 && size_t(slot) < model.MaterialSlots.size())
			{
				const auto& path = model.MaterialSlots[slot];
				if (ValidReference(path) && std::filesystem::u8path(path).extension() == ".wmat")
					a.Material = path;
			}
		}
		std::unordered_map<uint32_t,uint32_t> remap;
		glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
		if (!VisitIndices(model,meshIndex,submesh,[&](size_t, uint32_t index) {
			const auto entry = remap.emplace(index, uint32_t(a.Vertices.size()));
			if (entry.second)
			{
				if (a.Vertices.size() >= MaxVertices) return Fail(error, "Select a lower resolution simulation mesh.");
				const auto& src = model.Vertices[index];
				lo = glm::min(lo, src.Position);
				hi = glm::max(hi, src.Position);
				a.Vertices.push_back({src.Position,src.TexCoord,{},index});
			}
			a.Indices.push_back(entry.first->second);
			return true;
		},error)) return false;
		// Pin the top edge. Flat horizontal meshes use a single edge, never the entire sheet.
		const int axis = hi.y-lo.y > 1.e-5f ? 1 : (hi.z-lo.z > hi.x-lo.x ? 2 : 0);
		const float limit = hi[axis] - (hi[axis]-lo[axis])*0.03f;
		for (auto& p : a.Vertices)
			p.Weights.Pin = p.Position[axis] >= limit ? 1.0f : 0.0f;
		if (!Validate(a,error)) return false;
		out = std::move(a);
		return true;
	}

	bool ReadFile(const std::string& path, ClothAsset& asset, std::string* error)
	{
		std::vector<uint8_t> bytes;
		// The raw content reader resolves mounted packages, engine paths, project paths and absolute files.
		if (!WModelIO::ReadRawBytes(path, bytes, error)) return false;
		if (ReadBytes(bytes, asset, error)) return true;
		if (error) *error = path + ": " + *error;
		return false;
	}

	bool ReadBytes(const std::vector<uint8_t>& bytes, ClothAsset& asset, std::string* error)
	{
		if (bytes.empty() || bytes.size() > MaxBytes) return Fail(error,"Invalid cloth file size.");
		std::istringstream in(std::string(bytes.begin(),bytes.end()));
		in.imbue(std::locale::classic());
		auto key = [&](const char* expected) { std::string word; return bool(in >> word) && word == expected; };
		ClothAsset a;
		std::string idString;
		AssetId identity;
		uint32_t shape, preset, count;
		if (!key("FormatVersion:") || !(in >> a.Version) || a.Version != 1 ||
			!key("AssetId:") || !(in >> idString) || !ParseAssetId(idString,&identity) || !identity.IsValid() ||
			!key("Shape:") || !(in >> shape) || shape > 7 || !key("Preset:") || !(in >> preset) || preset > 5 ||
			!key("Model:") || !(in >> std::quoted(a.Model)) || !key("Submesh:") || !(in >> a.TargetSubmesh))
			return Fail(error,"Invalid .wcloth v1 header.");
		std::string next;
		if (!(in >> next)) return Fail(error,"Missing cloth material.");
		if (next == "MeshIndex:" && !(in >> a.SourceMeshIndex >> next))
			return Fail(error,"Invalid source mesh index.");
		if (next != "Material:" || !(in >> std::quoted(a.Material)) || !key("Anchor:") || !(in >> std::quoted(a.AnchorBone)))
			return Fail(error,"Invalid .wcloth v1 header.");
		a.Id = identity.Value;
		a.Shape = uint8_t(shape);
		a.Preset = uint8_t(preset);
		auto& f = a.Fabric;
		if (!key("Fabric:") || !(in >> f.Density >> f.WarpCompliance >> f.WeftCompliance >> f.ShearCompliance
			>> f.BendCompliance >> f.Damping >> f.Friction >> f.Thickness >> f.TearStrain >> f.AirDrag))
			return Fail(error,"Invalid cloth material record.");
		if (!key("Capsules:") || !(in >> count) || count > MaxCapsules)
			return Fail(error,"Invalid cloth capsule count.");
		a.Colliders.resize(count);
		for (auto& cap : a.Colliders)
			if (!(in >> std::quoted(cap.StartBone) >> std::quoted(cap.EndBone) >> cap.Radius))
				return Fail(error,"Invalid cloth capsule record.");
		if (!key("Vertices:") || !(in >> count) || count > MaxVertices || count > bytes.size()/20u)
			return Fail(error,"Invalid cloth vertex count.");
		a.Vertices.resize(count);
		for (ClothVertex& v : a.Vertices)
		{
			auto& w = v.Weights;
			if (!(in >> v.Position.x >> v.Position.y >> v.Position.z >> v.UV.x >> v.UV.y >> w.Pin
				>> w.MaxDistance >> w.Stiffness >> w.Thickness >> w.Strength >> v.ModelVertex))
				return Fail(error,"Invalid or truncated cloth vertex data.");
		}
		if (!key("Triangles:") || !(in >> count) || count > MaxIndices/3 || count > bytes.size()/6u)
			return Fail(error,"Invalid cloth triangle count.");
		a.Indices.resize(size_t(count)*3);
		for (uint32_t& index : a.Indices)
			if (!(in >> index)) return Fail(error,"Truncated cloth triangle data.");
		in >> std::ws;
		if (!in.eof()) return Fail(error,"Unexpected data after cloth triangles.");
		if (!Validate(a,error)) return false;
		asset = std::move(a);
		return true;
	}

	bool WriteFile(const std::string& path, const ClothAsset& a, std::string* error)
	{
		if (!Validate(a,error)) return false;
		if (path.empty()) return Fail(error,"A cloth output path is required.");
		const auto target = std::filesystem::u8path(path);
		std::error_code ec;
		if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
		if (ec) return Fail(error,ec.message());
		auto temp = target;
		temp += ".tmp." + FormatAssetId(GenerateAssetId());
		std::ofstream out(temp,std::ios::binary|std::ios::trunc);
		if (!out) return Fail(error,"Cannot open temporary cloth asset for writing: " + path);
		out.imbue(std::locale::classic());
		out << std::setprecision(std::numeric_limits<float>::max_digits10);
		out << "FormatVersion: " << a.Version << "\nAssetId: " << FormatAssetId(AssetId{a.Id})
			<< "\nShape: " << unsigned(a.Shape) << "\nPreset: " << unsigned(a.Preset)
			<< "\nModel: " << std::quoted(a.Model) << "\nSubmesh: " << a.TargetSubmesh;
		if (a.SourceMeshIndex >= 0) out << "\nMeshIndex: " << a.SourceMeshIndex;
		out << "\nMaterial: " << std::quoted(a.Material) << "\nAnchor: " << std::quoted(a.AnchorBone);
		const auto& f = a.Fabric;
		out << "\nFabric: " << f.Density << ' ' << f.WarpCompliance << ' ' << f.WeftCompliance << ' '
			<< f.ShearCompliance << ' ' << f.BendCompliance << ' ' << f.Damping << ' ' << f.Friction << ' '
			<< f.Thickness << ' ' << f.TearStrain << ' ' << f.AirDrag;
		out << "\nCapsules: " << a.Colliders.size() << '\n';
		for (const auto& cap : a.Colliders)
			out << std::quoted(cap.StartBone) << ' ' << std::quoted(cap.EndBone) << ' ' << cap.Radius << '\n';
		out << "Vertices: " << a.Vertices.size() << '\n';
		for (const auto& p : a.Vertices)
		{
			const auto& w = p.Weights;
			out << p.Position.x << ' ' << p.Position.y << ' ' << p.Position.z << ' ' << p.UV.x << ' ' << p.UV.y
				<< ' ' << w.Pin << ' ' << w.MaxDistance << ' ' << w.Stiffness << ' ' << w.Thickness << ' '
				<< w.Strength << ' ' << p.ModelVertex << '\n';
		}
		out << "Triangles: " << a.Indices.size()/3 << '\n';
		for (size_t i = 0; i < a.Indices.size(); i += 3)
			out << a.Indices[i] << ' ' << a.Indices[i+1] << ' ' << a.Indices[i+2] << '\n';
		out.close();
		if (out) std::filesystem::rename(temp,target,ec);
		if (!out || ec)
		{
			std::error_code ignored;
			std::filesystem::remove(temp,ignored);
			return Fail(error, "Cannot commit cloth asset " + path + ": " + (ec ? ec.message() : "short write"));
		}
		return true;
	}
}
