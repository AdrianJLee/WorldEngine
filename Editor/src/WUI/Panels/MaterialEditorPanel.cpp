#include "WUI/Common/EditorViewState.h"
#include "MaterialEditorPanel_Internal.h"

namespace World
{

using namespace MaterialEditorPanelDetail;

namespace MaterialEditorPanelDetail
{
DocumentCommandRow MeasureDocumentCommands(const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
{
	const float gap = theme.PadSmall, h = theme.ControlHeight;
	const float x = rect.X + gap, y = rect.Y + gap;
	const float width = std::max(0.0f, rect.W - 2.0f * gap);
	// Both document types keep the same five hit targets. Compress their
	// spacing and widths together only if the entire command row cannot fit.
	const float scale = std::min(1.0f, width / (4.0f * (h + gap) + (h - gap) + theme.Pad + 2.0f * gap));
	const float key = (h + gap) * scale;
	DocumentCommandRow row {};
	row.Save = { x, y, key, h };
	row.Options = { x + key, y, (h - gap) * scale, h };
	row.Undo = { row.Options.X + row.Options.W + theme.Pad * scale, y, key, h };
	row.Redo = { row.Undo.X + key + gap * scale, y, key, h };
	row.More = { row.Redo.X + key + gap * scale, y, key, h };
	const float info = row.More.X + key + theme.Pad;
	row.Info = { info, y, std::max(0.0f, x + width - info), h };
	return row;
}

float ShaderParamRowHeight(ParamType type, float rowHeight){
			return type == ParamType::Vec4 ? rowHeight * 2.0f : rowHeight;
		}


std::string ShaderParamRowTooltip(const MaterialParamDecl& decl, const std::string& meta){
			return decl.Doc.empty() ? meta : (decl.Doc + "\n" + meta);
		}


void RegisterShaderParamDocNode(const MaterialParamDecl& decl, const std::string& label, const Wui::WuiRect& rowRect){
			if (decl.Doc.empty())
				return;
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(("material.param." + decl.Name + ".doc").c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = label + Wui::Tr("panel.material.shader.param.doc.label", " — description");
			node.Value = decl.Doc;
			node.Tooltip = decl.Doc;
			node.Rect = { rowRect.X, rowRect.Y, 2.0f, rowRect.H };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}


bool ActionButton(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip, bool enabled, bool primary, const Wui::WuiTheme& theme){
			return Wui::ButtonEx(ctx, id, rect, label, theme, enabled, primary, tooltip);
		}


std::string LowerExtension(const std::string& path){
			const size_t dot = path.find_last_of('.');
			if (dot == std::string::npos)
				return {};
			std::string extension = path.substr(dot);
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return extension;
		}


std::string MaterialBaseName(const std::string& raw){
			std::string name = raw;
			const auto notSpace = [](unsigned char character) { return std::isspace(character) == 0; };
			name.erase(name.begin(), std::find_if(name.begin(), name.end(), notSpace));
			name.erase(std::find_if(name.rbegin(), name.rend(), notSpace).base(), name.end());
			constexpr size_t kSuffixLength = 5;   // ".wmat"
			if (name.size() > kSuffixLength)
			{
				std::string suffix = name.substr(name.size() - kSuffixLength);
				std::transform(suffix.begin(), suffix.end(), suffix.begin(),
					[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
				if (suffix == ".wmat")
					name = name.substr(0, name.size() - kSuffixLength);
			}
			return name;
		}


float QuantizeMaterialValue(float value){
			return std::round(value * kMaterialValueStep) / kMaterialValueStep;
		}


glm::vec4 QuantizeMaterialValue(const glm::vec4& value){
			return { QuantizeMaterialValue(value.x), QuantizeMaterialValue(value.y),
				QuantizeMaterialValue(value.z), QuantizeMaterialValue(value.w) };
		}


glm::vec3 QuantizeMaterialValue(const glm::vec3& value){
			return { QuantizeMaterialValue(value.x), QuantizeMaterialValue(value.y),
				QuantizeMaterialValue(value.z) };
		}


std::string ToLowerAscii(const std::string& text){
			std::string result = text;
			std::transform(result.begin(), result.end(), result.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return result;
		}


std::string EllipsizeToWidth(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize){
			if (text.empty() || width <= 0.0f)
				return {};
			if (ctx.MeasureTextWidth(text, fontSize) <= width)
				return text;
			const std::string dots = "…";
			std::vector<size_t> boundaries;
			for (size_t index = 0; index < text.size(); ++index)
				if ((static_cast<unsigned char>(text[index]) & 0xC0) != 0x80)
					boundaries.push_back(index);
			for (size_t count = boundaries.size(); count > 0; --count)
			{
				const std::string candidate = text.substr(0, boundaries[count - 1]) + dots;
				if (ctx.MeasureTextWidth(candidate, fontSize) <= width)
					return candidate;
			}
			return {};
		}


std::string NewMaterialPathError(const std::string& raw){
			if (raw.empty())
				return Wui::Tr("panel.material.newpath.error.empty", "Path cannot be empty");
			for (const char character : raw)
			{
				if (character == '<' || character == '>' || character == ':'
					|| character == '"' || character == '|' || character == '?' || character == '*')
					return Wui::Tr("panel.material.newpath.error.illegal",
						"Path contains illegal characters (< > : \" | ? *)");
			}
			std::string key = MaterialLibrary::NormalizePath(raw);
			if (key.size() < 5 || key.substr(key.size() - 5) != ".wmat")
				key.append(".wmat");
			std::error_code existsError;
			const std::filesystem::path contentRoot =
				World::Paths::AssetRoot();
			if (std::filesystem::exists(contentRoot / key, existsError))
				return Wui::Tr("panel.material.newpath.error.exists", "A file already exists at this path");
			return {};
		}


std::filesystem::path ContentRootPath(){
			return World::Paths::AssetRoot();
		}


		//
bool IsMaterialLibraryShaderPath(const std::string& logicalPath){
			std::string normalized = MaterialLibrary::NormalizePath(logicalPath);
			std::replace(normalized.begin(), normalized.end(), '\\', '/');
			std::transform(normalized.begin(), normalized.end(), normalized.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			const std::string extension = ".slang";
			if (normalized.size() <= extension.size()
				|| normalized.compare(normalized.size() - extension.size(), extension.size(), extension) != 0)
				return false;
			const std::string marker = "shaders/lib/";
			size_t at = normalized.find(marker);
			while (at != std::string::npos)
			{
				if (at == 0 || normalized[at - 1] == '/')
					return true;
				at = normalized.find(marker, at + 1);
			}
			return false;
		}


std::vector<std::filesystem::path> SurfaceIncludeRoots(const std::filesystem::path& contentRoot, const std::string& shaderLogicalPath){
			std::vector<std::filesystem::path> roots;
			const auto add = [&roots](const std::filesystem::path& candidate)
			{
				if (candidate.empty())
					return;
				std::error_code ec;
				if (!std::filesystem::is_directory(candidate, ec))
					return;
				const std::filesystem::path absolute = std::filesystem::absolute(candidate, ec);
				if (ec || absolute.empty())
					return;
				const std::filesystem::path normalized = absolute.lexically_normal();
				if (std::find(roots.begin(), roots.end(), normalized) == roots.end())
					roots.push_back(normalized);
			};
			const std::filesystem::path shaderFile(shaderLogicalPath);
			add((shaderFile.is_absolute() ? shaderFile : contentRoot / shaderFile).parent_path());
			add(contentRoot / "shaders");
			return roots;
		}


const GroupDesc* FindGroup(const std::string& key){
			for (const GroupDesc& group : kGroups)
				if (key == group.Key)
					return &group;
			return nullptr;
		}


const std::string& GroupLabel(const GroupDesc& group){
			static uint32_t s_Gen = 0;
			static std::string s_Labels[kGroupCount];
			const uint32_t gen = Wui::LocalizationGeneration();
			if (s_Gen != gen)
			{
				for (int i = 0; i < kGroupCount; ++i)
					s_Labels[i] = Wui::Tr(std::string("material.group.") + kGroups[i].Key, kGroups[i].Label);
				s_Gen = gen;
			}
			return s_Labels[group.Index];
		}

const CachedRowSpecText& RowSpecText(int index){
			static uint32_t s_Gen = 0;
			static std::vector<CachedRowSpecText> s_Specs;
			const uint32_t gen = Wui::LocalizationGeneration();
			if (s_Gen != gen || static_cast<int>(s_Specs.size()) != kRowSpecCount)
			{
				s_Specs.resize(kRowSpecCount);
				for (int i = 0; i < kRowSpecCount; ++i)
				{
					const RowSpec& spec = kRowSpecs[i];
					s_Specs[i].Label = Wui::Tr(spec.LabelKey, spec.LabelEn);
					s_Specs[i].Doc = Wui::Tr(spec.DocKey, spec.DocEn);
					const GroupDesc* group = FindGroup(spec.Group);
					s_Specs[i].SearchBase = ToLowerAscii(std::string(spec.Key) + " " + spec.LabelEn + " "
						+ spec.DocEn + " " + s_Specs[i].Label + " " + s_Specs[i].Doc + " "
						+ (group ? group->Key : "") + " " + (group ? GroupLabel(*group) : std::string()));
				}
				s_Gen = gen;
			}
			return s_Specs[index];
		}


std::string ResetIdFor(const std::string& key){
			return "material.prop." + key + ".reset";
		}


RowControl RowControlFor(const std::string& key){
			if (key == "reset_all")
				return RowControl::Button;
			if (key == "base")
				return RowControl::Color;
			if (key == "emissive" || key == "subsurface_color")
				return RowControl::Vec3;
			if (key == "metallic" || key == "roughness" || key == "occ_strength" || key == "alpha_cutoff"
				|| key == "height_scale" || key == "subsurface" || key == "anisotropy" || key == "sheen"
				|| key == "clearcoat" || key == "clearcoat_roughness"
				|| key == "preview.light.intensity"
				|| key == "preview.light.azimuth" || key == "preview.light.elevation")
				return RowControl::DragBar;
			if (key == "blend" || key == "shading_model")
				return RowControl::Combo;
			if (key == "preview.mesh" || key == "preview.bg" || key == "preview.light")
				return RowControl::Segmented;
			if (key == "doublesided" || key == "preview.wireframe" || key == "preview.normals"
				|| key == "preview.uvchecker")
				return RowControl::Checkbox;
			if (key == "albedo" || key == "normal" || key == "mr_tex"
				|| key == "occ_tex" || key == "emissive_tex" || key == "height_tex")
				return RowControl::Asset;
			if (key == "name")
				return RowControl::Text;
			return RowControl::ReadOnly;
		}


bool FieldDiffersFromDefault(const std::string& key, const MaterialDesc& desc, const MaterialDesc& defaults){
			if (key == "base")
				return desc.BaseColor != defaults.BaseColor;
			if (key == "metallic")
				return desc.Metallic != defaults.Metallic;
			if (key == "roughness")
				return desc.Roughness != defaults.Roughness;
			if (key == "emissive")
				return desc.Emissive != defaults.Emissive;
			if (key == "blend")
				return desc.BlendMode != defaults.BlendMode;
			if (key == "doublesided")
				return desc.DoubleSided != defaults.DoubleSided;
			if (key == "albedo")
				return desc.AlbedoTexture != defaults.AlbedoTexture;
			if (key == "normal") return desc.NormalTexture != defaults.NormalTexture;
			if (key == "mr_tex") return desc.MetallicRoughnessTexture != defaults.MetallicRoughnessTexture;
			if (key == "occ_tex") return desc.OcclusionTexture != defaults.OcclusionTexture;
			if (key == "emissive_tex") return desc.EmissiveTexture != defaults.EmissiveTexture;
			if (key == "height_tex") return desc.HeightTexture != defaults.HeightTexture;
			if (key == "occ_strength") return desc.OcclusionStrength != defaults.OcclusionStrength;
			if (key == "alpha_cutoff") return desc.AlphaCutoff != defaults.AlphaCutoff;
			if (key == "height_scale") return desc.HeightScale != defaults.HeightScale;
			if (key == "subsurface") return desc.Subsurface != defaults.Subsurface;
			if (key == "subsurface_color") return desc.SubsurfaceColor != defaults.SubsurfaceColor;
			if (key == "anisotropy") return desc.Anisotropy != defaults.Anisotropy;
			if (key == "sheen") return desc.Sheen != defaults.Sheen;
			if (key == "clearcoat") return desc.ClearCoat != defaults.ClearCoat;
			if (key == "clearcoat_roughness") return desc.ClearCoatRoughness != defaults.ClearCoatRoughness;
			if (key == "shading_model") return desc.ShadingModel != defaults.ShadingModel;
			return false;
		}


std::vector<SourceVertex> ReadStandardVertices(const Mesh& mesh){
			std::vector<SourceVertex> vertices;
			if (mesh.GetVertexLayoutId() != Mesh::kVertexLayoutStandard)
				return vertices;
			const std::vector<uint8_t>& data = mesh.GetDesc().VertexData;
			constexpr size_t stride = 32;
			const size_t count = data.size() / stride;
			vertices.reserve(count);
			for (size_t index = 0; index < count; ++index)
			{
				const float* values = reinterpret_cast<const float*>(data.data() + index * stride);
				SourceVertex vertex;
				vertex.Position = { values[0], values[1], values[2] };
				vertex.Normal = { values[3], values[4], values[5] };
				vertex.Uv = { values[6], values[7] };
				vertices.push_back(vertex);
			}
			return vertices;
		}


glm::vec3 SafeNormalize(const glm::vec3& value, const glm::vec3& fallback ){
			const float length = glm::length(value);
			return length > 1e-6f ? value / length : fallback;
		}


void OrthonormalBasis(const glm::vec3& direction, glm::vec3* u, glm::vec3* v){
			const glm::vec3 axis = std::abs(direction.y) < 0.9f ? glm::vec3 { 0.0f, 1.0f, 0.0f }
				: glm::vec3 { 1.0f, 0.0f, 0.0f };
			*u = SafeNormalize(glm::cross(axis, direction), { 1.0f, 0.0f, 0.0f });
			*v = SafeNormalize(glm::cross(direction, *u), { 0.0f, 0.0f, 1.0f });
		}


Ref<Mesh> BuildWireMesh(const Mesh& source, float thickness, float offset){
			const std::vector<SourceVertex> vertices = ReadStandardVertices(source);
			if (vertices.empty())
				return nullptr;
			const std::vector<uint32_t>& indices = source.GetDesc().Indices;
			MeshBuilder builder;
			for (size_t index = 0; index + 2 < indices.size(); index += 3)
			{
				const SourceVertex& a = vertices[indices[index + 0]];
				const SourceVertex& b = vertices[indices[index + 1]];
				const SourceVertex& c = vertices[indices[index + 2]];
				const SourceVertex* triangle[3] = { &a, &b, &c };
				const glm::vec3 faceNormal = SafeNormalize(glm::cross(b.Position - a.Position,
					c.Position - a.Position));
				for (int edge = 0; edge < 3; ++edge)
				{
					const SourceVertex& start = *triangle[edge];
					const SourceVertex& end = *triangle[(edge + 1) % 3];
					const glm::vec3 edgeDirection = end.Position - start.Position;
					if (glm::length(edgeDirection) < 1e-6f)
						continue;
					const glm::vec3 side = SafeNormalize(glm::cross(SafeNormalize(edgeDirection), faceNormal),
						{ 1.0f, 0.0f, 0.0f }) * (thickness * 0.5f);
					const glm::vec3 normal = SafeNormalize(start.Normal + end.Normal + faceNormal);
					const glm::vec3 startPoint = start.Position + normal * offset;
					const glm::vec3 endPoint = end.Position + normal * offset;
					const uint32_t i0 = builder.Add(startPoint - side, normal, start.Uv);
					const uint32_t i1 = builder.Add(startPoint + side, normal, start.Uv);
					const uint32_t i2 = builder.Add(endPoint + side, normal, end.Uv);
					const uint32_t i3 = builder.Add(endPoint - side, normal, end.Uv);
					builder.Quad(i0, i1, i2, i3);
				}
			}
			return builder.Build("Material.Preview.Wire");
		}


Ref<Mesh> BuildNormalMesh(const Mesh& source, float length, float radius, float offset){
			const std::vector<SourceVertex> vertices = ReadStandardVertices(source);
			if (vertices.empty())
				return nullptr;
			MeshBuilder builder;
			for (const SourceVertex& vertex : vertices)
			{
				const glm::vec3 normal = SafeNormalize(vertex.Normal);
				glm::vec3 u;
				glm::vec3 v;
				OrthonormalBasis(normal, &u, &v);
				const glm::vec3 base = vertex.Position + normal * offset;
				const glm::vec3 tip = base + normal * length;
				glm::vec3 ring[3];
				glm::vec3 tipRing[3];
				for (int corner = 0; corner < 3; ++corner)
				{
					const float angle = static_cast<float>(corner) * (2.0f * kPi / 3.0f);
					const glm::vec3 offsetDir = u * std::cos(angle) + v * std::sin(angle);
					ring[corner] = base + offsetDir * radius;
					tipRing[corner] = tip + offsetDir * radius * 0.15f;
				}
				for (int corner = 0; corner < 3; ++corner)
				{
					const int next = (corner + 1) % 3;
					const uint32_t i0 = builder.Add(ring[corner], normal, vertex.Uv);
					const uint32_t i1 = builder.Add(ring[next], normal, vertex.Uv);
					const uint32_t i2 = builder.Add(tipRing[next], normal, vertex.Uv);
					const uint32_t i3 = builder.Add(tipRing[corner], normal, vertex.Uv);
					builder.Quad(i0, i1, i2, i3);
				}
			}
			return builder.Build("Material.Preview.Normals");
		}


void BuildCheckerMeshes(const Mesh& source, Ref<Mesh>* light, Ref<Mesh>* dark){
			const std::vector<SourceVertex> vertices = ReadStandardVertices(source);
			if (vertices.empty())
				return;
			const std::vector<uint32_t>& indices = source.GetDesc().Indices;
			MeshBuilder lightBuilder;
			MeshBuilder darkBuilder;
			const float stepSize = 1.0f / (kUvCheckerCells * 2.0f);
			for (size_t index = 0; index + 2 < indices.size(); index += 3)
			{
				const SourceVertex& a = vertices[indices[index + 0]];
				const SourceVertex& b = vertices[indices[index + 1]];
				const SourceVertex& c = vertices[indices[index + 2]];
				const glm::vec2 minUv = glm::min(glm::min(a.Uv, b.Uv), c.Uv);
				const glm::vec2 maxUv = glm::max(glm::max(a.Uv, b.Uv), c.Uv);
				const int stepsU = std::clamp(
					static_cast<int>(std::ceil((maxUv.x - minUv.x) / stepSize)), 1, 24);
				const int stepsV = std::clamp(
					static_cast<int>(std::ceil((maxUv.y - minUv.y) / stepSize)), 1, 24);
				const float denominator = (b.Uv.y - c.Uv.y) * (a.Uv.x - c.Uv.x)
					+ (c.Uv.x - b.Uv.x) * (a.Uv.y - c.Uv.y);
				if (std::abs(denominator) < 1e-9f)
					continue;
				const auto barycentric = [&](const glm::vec2& uv, bool* inside, SourceVertex* out)
				{
					const float wA = ((b.Uv.y - c.Uv.y) * (uv.x - c.Uv.x)
						+ (c.Uv.x - b.Uv.x) * (uv.y - c.Uv.y)) / denominator;
					const float wB = ((c.Uv.y - a.Uv.y) * (uv.x - c.Uv.x)
						+ (a.Uv.x - c.Uv.x) * (uv.y - c.Uv.y)) / denominator;
					const float wC = 1.0f - wA - wB;
					if (inside)
						*inside = wA >= -1e-4f && wB >= -1e-4f && wC >= -1e-4f;
					if (!out)
						return;
					out->Position = a.Position * wA + b.Position * wB + c.Position * wC;
					out->Normal = SafeNormalize(a.Normal * wA + b.Normal * wB + c.Normal * wC);
					out->Uv = a.Uv * wA + b.Uv * wB + c.Uv * wC;
				};
				for (int cellV = 0; cellV < stepsV; ++cellV)
				{
					for (int cellU = 0; cellU < stepsU; ++cellU)
					{
						const float u0 = static_cast<float>(cellU) / static_cast<float>(stepsU);
						const float u1 = static_cast<float>(cellU + 1) / static_cast<float>(stepsU);
						const float v0 = static_cast<float>(cellV) / static_cast<float>(stepsV);
						const float v1 = static_cast<float>(cellV + 1) / static_cast<float>(stepsV);
						const glm::vec2 uv[4] = { { u0, v0 }, { u1, v0 }, { u1, v1 }, { u0, v1 } };
						SourceVertex corner[4];
						bool allInside = true;
						for (int index = 0; index < 4; ++index)
						{
							bool inside = false;
							barycentric(uv[index], &inside, &corner[index]);
							allInside = allInside && inside;
						}
						if (!allInside)
							continue;
						const int triangles[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
						for (const int* triangle : triangles)
						{
							const glm::vec2 centroid = (uv[triangle[0]] + uv[triangle[1]] + uv[triangle[2]])
								/ 3.0f;
							const int cellX = static_cast<int>(std::floor(centroid.x * kUvCheckerCells));
							const int cellY = static_cast<int>(std::floor(centroid.y * kUvCheckerCells));
							MeshBuilder& builder = (((cellX + cellY) & 1) == 0) ? lightBuilder : darkBuilder;
							uint32_t ids[3];
							for (int index = 0; index < 3; ++index)
							{
								const SourceVertex& source = corner[triangle[index]];
								ids[index] = builder.Add(source.Position, source.Normal, source.Uv);
							}
							builder.Triangle(ids[0], ids[1], ids[2]);
						}
					}
				}
			}
			if (light)
				*light = lightBuilder.Build("Material.Preview.CheckerLight");
			if (dark)
				*dark = darkBuilder.Build("Material.Preview.CheckerDark");
		}


LightUniforms BuildPreviewLightUniforms(int preset, float intensity, float azimuthDeg, float elevationDeg){
			const float azimuth = glm::radians(azimuthDeg);
			const float elevation = glm::radians(elevationDeg);
			const glm::vec3 toLight { std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
				std::cos(elevation) * std::cos(azimuth) };
			std::vector<DirectionalLightData> directional;
			std::vector<PointLightData> point;
			AmbientLightData ambient;
			if (preset == 0)
			{
				directional.push_back({ glm::vec3 { 1.0f }, intensity, -toLight, false });
				point.push_back({ glm::vec3 { 1.0f }, intensity * 0.35f, { -1.9f, 0.7f, 1.5f }, 9.0f });
				point.push_back({ glm::vec3 { 1.0f }, intensity * 0.45f, { 0.5f, 1.3f, -2.1f }, 9.0f });
				ambient.Intensity = 0.22f;
			}
			else
			{
				directional.push_back({ glm::vec3 { 1.0f }, intensity, -toLight, false });
				ambient.Intensity = 0.12f;
			}
			const bool glDepthConvention = Renderer::GetBackendName() != "vulkan";
			auto uniforms = Renderer3D::BuildLightRig(directional, point, &ambient, glDepthConvention).Uniforms;
			// Project point-light limits apply to levels. The dedicated studio
			// UBO always has space for its fill and rim, even in a zero-light project.
			for (size_t i = uniforms.LightCounts.y; i < point.size(); ++i)
			{
				const auto& src = point[i];
				auto& dst = uniforms.Lights[uniforms.LightCounts.x + i];
				dst.PositionType = glm::vec4(src.Position, 0.f);
				dst.ColorIntensity = glm::vec4(src.Color, src.Intensity);
				dst.DirectionRange = glm::vec4(src.Range, 0.f, 0.f, 0.f);
			}
			uniforms.LightCounts.y = static_cast<uint32_t>(point.size());
			return uniforms;
		}


void AnnotateNode(Wui::WuiContext& ctx, Wui::WuiId id, const std::string& label, const std::string& tooltip){
			if (!Wui::WuiAccessibility::Get().Enabled())
				return;
			const Wui::WuiAccessNode* live = Wui::WuiAccessibility::Get().Find(id);
			Wui::WuiAccessNode node;
			if (live)
				node = *live;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			if (live && !live->Label.empty())
				node.Label = live->Label;
			else
				node.Label = label;
			node.Tooltip = tooltip;
			if (!live)
			{
				node.Kind = "text";
				node.Value = label;
			}
			node.Focused = ctx.Focus() == id;
			Wui::WuiAccessibility::Get().Register(node);
		}


void RegisterReadOnlyNode(Wui::WuiId id, const std::string& label, const std::string& value, const Wui::WuiRect& rect, const std::string& tooltip, const char* kind ){
			if (!Wui::WuiAccessibility::Get().Enabled())
				return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}

}

MaterialEditorPanel::MaterialEditorPanel() : MaterialEditorPanel(std::string()){
	}


MaterialEditorPanel::MaterialEditorPanel(std::string materialPath){
		Renderer::RegisterDeviceReleaseHook(this, [this]
		{
			ReleaseAllPreviews(false);
			ReleaseLevelPreview();
		});
		SetMaterialPathForPanel(materialPath);
		m_ShaderCompileThread = std::thread([this] { ShaderCompileWorkerLoop(); });
	}


const char* MaterialEditorPanel::Title() const{
		const uint32_t generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			const std::string prefix = !m_ShaderMode
				? Wui::Tr("panel.material.window_title", "Material - ")
				: m_ShaderIsLibrary
					? Wui::Tr("panel.material.shader.library.window_title", "Material Function - ")
					: Wui::Tr("panel.material.shader.window_title", "Material Shader - ");
			m_PanelTitle = prefix + (m_TitleStem.empty()
				? Wui::Tr("panel.material.unsaved_new", "(unsaved new material)") : m_TitleStem);
			m_TitleGeneration = generation;
		}
		return m_PanelTitle.c_str();
	}


void MaterialEditorPanel::SetMaterialPathForPanel(const std::string& path){
		const std::string key = path.empty() ? std::string("(unsaved)") : MaterialLibrary::NormalizePath(path);
		m_PanelId = "material:" + key;
		m_NewPathAttempted = false;
		m_TitleStem = path.empty() ? std::string() : std::filesystem::u8path(key).stem().u8string();
		m_PanelTitle.clear();
		m_Search.clear();
		m_ScrollY = 0.0f;
		m_UnfilteredScrollY = 0.0f;
		m_FieldChildExtent = 0.0f;
		m_FieldFilter = 0;
		m_RevealField.clear();
		m_RevealFrames = 0;
		m_SyncNameBuffer = true;
		m_PreviewDirty = true;
	}


MaterialEditorPanel::~MaterialEditorPanel(){
		UnregisterAssetDraft();
		m_ReferenceJob.reset();
		if (m_RefsFuture.valid())
			m_RefsFuture.wait();
		{
			std::lock_guard<std::mutex> lock(m_ShaderCompileMutex);
			m_ShaderCompileThreadStop = true;
		}
		m_ShaderCompileCv.notify_all();
		if (m_ShaderCompileThread.joinable())
			m_ShaderCompileThread.join();
		Renderer::UnregisterDeviceReleaseHook(this);
		ReleaseAllPreviews(true);
		ReleaseLevelPreview();
	}


void MaterialEditorPanel::OpenMaterial(const std::string& path){
		const std::string extension = LowerExtension(std::filesystem::path(path));
		if (extension == ".slang")
		{
			OpenShaderDocument(path);
			return;
		}
		m_ShaderMode = false;
		std::string error;
		auto& library = MaterialLibrary::Get();
		Ref<Material> material = library.Reload(path, &error) ? library.Load(path, &error) : nullptr;
		if (!material)
		{
			const std::string reason = error.empty()
				? Wui::Tr("panel.material.status.load_failed.unknown", "unknown error") : error;
			m_Status = Wui::Tr("panel.material.status.load_failed", "Load failed: ") + reason;
			m_StatusIsError = true;
			if (!m_Material)
			{
				m_Path = MaterialLibrary::NormalizePath(path);
				m_LoadError = reason;
			}
			return;
		}
		m_LoadError.clear();
		m_Status = Wui::Tr("panel.material.status.opened", "Opened ") + path;
		m_StatusIsError = false;
		m_Path = material->GetPath();
		m_MaterialDiskText = material->SourceText() ? *material->SourceText() : std::string();
		m_Material = material->CloneForEditing();
		m_Material->MarkDirty(false);
		SetMaterialHistoryBaseline(true);
		SetMaterialPathForPanel(m_Path);
		m_ValidationRevision = 0;
		m_ValidationPath.clear();
		if (std::getenv("WLD_HEADLESS") == nullptr && std::getenv("WLD_CAPTURE_PREVIEW") == nullptr)
		{
			const MaterialDesc& desc = material->GetDesc();
			auto& texLib = TextureLibrary::Get();
			if (!desc.AlbedoTexture.empty()) texLib.RequestAsync(desc.AlbedoTexture, true);
			if (!desc.NormalTexture.empty()) texLib.RequestAsync(desc.NormalTexture, false);
			if (!desc.MetallicRoughnessTexture.empty()) texLib.RequestAsync(desc.MetallicRoughnessTexture, false);
			if (!desc.OcclusionTexture.empty()) texLib.RequestAsync(desc.OcclusionTexture, false);
			if (!desc.EmissiveTexture.empty()) texLib.RequestAsync(desc.EmissiveTexture, true);
			if (!desc.HeightTexture.empty()) texLib.RequestAsync(desc.HeightTexture, false);
			for (const MaterialParamDecl& decl : material->Params())
			{
				if (IsTextureParamType(decl.Type))
				{
					const std::string val = material->ResolvedParamValue(decl.Name);
					if (!val.empty())
						texLib.RequestAsync(val, true);
				}
			}
		}
		WLD_CORE_INFO("[material-ui] opened material '{0}'", m_Path);
	}


namespace
{
	// Main-thread only. Do not retain a closed panel or expose any editing
	// material through the library or thumbnail cache.
	struct MaterialDraftRegistration
	{
		std::weak_ptr<Material> Draft;
		std::weak_ptr<std::function<void()>> ParentSaved;
		uint64_t Generation;
	};
	std::map<std::string, MaterialDraftRegistration>& OpenAssetDrafts()
	{
		static std::map<std::string, MaterialDraftRegistration> entries;
		return entries;
	}
}

std::string MaterialEditorPanel::DraftAssetKey(const std::string& path){
		return ToLowerAscii((ContentRootPath() / std::filesystem::u8path(
			MaterialLibrary::NormalizePath(path))).lexically_normal().generic_u8string());
}

void MaterialEditorPanel::UnregisterAssetDraft(){
		auto& drafts = OpenAssetDrafts();
		const auto entry = drafts.find(m_RegisteredAsset);
		if (entry != drafts.end() && (entry->second.Draft.expired() || entry->second.Draft.lock() == m_Material))
			drafts.erase(entry);
		m_RegisteredAsset.clear();
		m_ParentSaved.reset();
		m_ParentPreview.reset();
		m_PreviewParentDraft = m_HasParentDraft = false;
		m_ParentPreviewSerial = 0;
		m_PublishedAsset.reset();
}

void MaterialEditorPanel::RegisterAssetDraft(){
		UnregisterAssetDraft();
		if (m_ShaderMode || IsLocalMaterial() || m_Path.empty() || !m_Material) return;
		static uint64_t generation = 0;
		m_RegisteredAsset = DraftAssetKey(m_Path);
		m_ParentSaved = std::make_shared<std::function<void()>>([this]{
			RecordMaterialChange(m_HistoryDrag);
			SyncAssetParents();
		});
		OpenAssetDrafts()[m_RegisteredAsset] = { m_Material, m_ParentSaved, ++generation };
		const auto published = MaterialLibrary::Get().Load(m_Path);
		m_PublishedAsset = published;
		m_PublishedRevision = published ? published->GetRevision() : 0;
		const auto& parent = m_Material->ResolvedParent();
		m_ParentRevision = parent ? parent->GetRevision() : 0;
}

void MaterialEditorPanel::NotifyAssetDescendants(){
		// Hidden tabs must also serve up-to-date values to readback, recovery
		// and Save All. Callbacks are owned by the corresponding panel only.
		for (const auto& [key, entry] : OpenAssetDrafts())
		{
			const auto draft = entry.Draft.lock();
			if (!draft || key == m_RegisteredAsset || key != DraftAssetKey(draft->GetPath())) continue;
			for (auto ancestor = draft->ResolvedParent(); ancestor; ancestor = ancestor->ResolvedParent())
			{
				if (DraftAssetKey(ancestor->GetPath()) != m_RegisteredAsset) continue;
				if (const auto refresh = entry.ParentSaved.lock()) (*refresh)();
				break;
			}
		}
}

bool MaterialEditorPanel::HasRegisteredAsset(const std::string& path) const{
		const auto& drafts = OpenAssetDrafts();
		const auto found = drafts.find(DraftAssetKey(path));
		return found != drafts.end() && !found->second.Draft.expired();
}

void MaterialEditorPanel::SyncAssetParents(){
		if (!m_Material || m_ShaderMode || IsLocalMaterial()) return;
		auto parent = m_Material->ResolvedParent();
		const auto published = m_PublishedAsset.lock();
		if (published && published->ParentPath() == m_Material->ParentPath() && published->ResolvedParent())
			parent = published->ResolvedParent();
		const uint32_t parentRevision = parent ? parent->GetRevision() : 0;
		const uint32_t revision = published ? published->GetRevision() : 0;
		const bool parentChanged = parent != m_Material->ResolvedParent() || m_ParentRevision != parentRevision;
		if (parentChanged || m_PublishedRevision != revision)
		{
			// A rebase is not a user command. Keep history entries sparse, so
			// undoing an edit tomorrow uses tomorrow's saved parent as well.
			const bool dirty = m_Material->IsDirty();
			if (m_Material->Rebase(parent))
			{
				if (m_SavedAsset && m_SavedAsset->Rebase(parent) && parentChanged)
					InvalidatePreviewComparison();
				m_HistoryHead = m_Material->ToDocument();
				m_HistoryText = MaterialIO::SerializeDocument(m_HistoryHead, &m_Material->Params());
				if (m_SavedAsset)
					m_SavedMaterial = MaterialIO::SerializeDocument(m_SavedAsset->ToDocument(), &m_SavedAsset->Params());
				m_Material->MarkDirty(dirty);
				m_SeenMaterialRevision = m_Material->GetRevision();
				m_ValidationRevision = 0;
				m_PreviewDirty = true;
				if (!m_Material->HasOverride(MaterialField::Name)) m_SyncNameBuffer = true;
			}
			m_PublishedRevision = revision;
			m_ParentRevision = parentRevision;
		}

		std::vector<Ref<Material>> chain;
		m_HasParentDraft = false;
		uint64_t stamp = m_Material->GetRevision();
		for (auto layer = parent; layer; layer = layer->ResolvedParent())
		{
			auto input = layer;
			const auto& drafts = OpenAssetDrafts();
			const auto match = drafts.find(DraftAssetKey(layer->GetPath()));
			if (match != drafts.end())
			{
				const auto candidate = match->second.Draft.lock();
				if (candidate && candidate->IsDirty() && candidate->Identity() == layer->Identity()
					&& candidate->ParentPath() == layer->ParentPath())
				{
					m_HasParentDraft = true;
					input = candidate;
					stamp = stamp * 1099511628211ull + match->second.Generation;
				}
			}
			stamp = stamp * 1099511628211ull + input->GetRevision();
			chain.push_back(input);
		}
		if (!m_HasParentDraft) m_PreviewParentDraft = false;
		if (!m_PreviewParentDraft)
		{
			if (m_ParentPreview) m_PreviewDirty = true;
			m_ParentPreview.reset();
			return;
		}
		if (m_ParentPreview && m_ParentPreviewSerial == stamp) return;
		Ref<Material> preview;
		for (auto layer = chain.rbegin(); layer != chain.rend(); ++layer)
		{
			auto next = (*layer)->CloneForEditing();
			if (preview && !next->Rebase(preview)) { m_ParentPreview.reset(); return; }
			preview = std::move(next);
		}
		auto next = m_Material->CloneForEditing();
		m_ParentPreview = next->Rebase(preview) ? next : nullptr;
		m_ParentPreviewSerial = stamp;
		m_PreviewDirty = true;
}

void MaterialEditorPanel::DiscardAssetDocument(){
		if (ReloadMaterialDraft() || !m_SavedAsset) return;
		// Explicit discard during close may use the snapshot. A failed manual
		// reload, in contrast, must leave the live draft and undo stack intact.
		m_Material = m_SavedAsset->CloneForEditing();
		SetMaterialHistoryBaseline(true);
		ClearPendingFieldInput();
		m_ValidationRevision = 0;
		m_PreviewDirty = m_SyncNameBuffer = true;
}

void MaterialEditorPanel::NotePendingFieldInput(){
		if (HasPendingFieldInput())
			m_Status += " · " + Wui::Tr("panel.material.fields.pending",
				"Unfinished input was not saved. Press Enter to commit or Esc to discard it.");
}

namespace
{
	// Compare authored overrides, not resolved parent values or formatted floats.
	// A changed parent/shader is a dependency change and needs explicit review.
	bool MergeMaterialFields(const MaterialDocument& before, const MaterialDocument& disk,
		MaterialDocument& local, bool history = false)
	{
		if (!before.Identity.IsValid() || before.Identity != disk.Identity || before.Identity != local.Identity ||
			before.FormatVersion != disk.FormatVersion || before.ParentPath != disk.ParentPath ||
			before.HasShader != disk.HasShader || (before.HasShader && before.Values.ShaderPath != disk.Values.ShaderPath))
			return false;
		MaterialDocument patch;
		patch.Values = disk.Values;
		for (size_t i = 0; i < kMaterialFieldCount; ++i)
		{
			const auto field = static_cast<MaterialField>(i);
			const auto equal = [field](const MaterialDocument& a, const MaterialDocument& b) {
				if (a.Overridden.Has(field) != b.Overridden.Has(field)) return false;
				if (!a.Overridden.Has(field)) return true;
				MaterialDocument one;
				one.Values = a.Values;
				one.Overridden.Set(field);
				return MaterialIO::MergeDocument(one, &b.Values) == b.Values;
			};
			if (equal(before, disk)) continue;
			if (!equal(before, local))
			{
				if (history || equal(local, disk)) continue;
				return false;
			}
			if (disk.Overridden.Has(field))
			{
				patch.Overridden.Set(field);
				local.Overridden.Set(field);
			}
			else local.Overridden.Clear(field);
		}
		local.Values = MaterialIO::MergeDocument(patch, &local.Values);
		if (before.Params != disk.Params || before.ParamBindings != disk.ParamBindings)
		{
			// Parameter values and their shader/type bindings form one unit.
			if (before.Params == local.Params && before.ParamBindings == local.ParamBindings &&
				before.HasShader == local.HasShader && (!before.HasShader || before.Values.ShaderPath == local.Values.ShaderPath))
			{
				local.Params = disk.Params;
				local.ParamBindings = disk.ParamBindings;
			}
			else if (!history && (local.Params != disk.Params || local.ParamBindings != disk.ParamBindings)) return false;
		}
		return true;
	}
}

void MaterialEditorPanel::SaveAssetDocument(PanelHost& host){
		if (!m_Material || IsLocalMaterial() || m_ShaderMode) return;
		RecordMaterialChange(false);
		SyncAssetParents();
		if (host.IsReadOnlyMode())
		{
			m_StatusIsError = true;
			m_Status = Wui::Tr("panel.material.readonly", "Stop Play or Simulate before saving.");
			return;
		}
		const bool create = m_Path.empty();
		std::string path = create ? m_NewPathBuffer : m_Path;
		if (create)
		{
			m_NewPathAttempted = true;
			const auto invalid = NewMaterialPathError(path);
			if (!invalid.empty())
			{
				m_StatusIsError = true;
				m_Status = invalid;
				return;
			}
			if (LowerExtension(path) != ".wmat") path += ".wmat";
		}
		auto candidate = m_Material->CloneForEditing();
		std::string error;
		std::string observed;
		MaterialDocument baseline, incoming;
		const auto* expected = create ? nullptr : &m_MaterialDiskText;
		if (!create && MaterialIO::ReadFileText(path, observed) && observed != m_MaterialDiskText)
		{
			auto combined = candidate->ToDocument();
			const auto base = MaterialIO::ParseDocument(m_MaterialDiskText, baseline, &error);
			const auto changed = MaterialIO::ParseDocument(observed, incoming, &error);
			if (!base.Success || !changed.Success || !base.Error.empty() || !changed.Error.empty() ||
				!MergeMaterialFields(baseline, incoming, combined) || !candidate->RestoreDocument(combined, &error))
			{
				m_Status = Wui::Tr("panel.material.status.disk_conflict",
					"Material changed on disk. Reload it or save a copy to keep your edits.") + "  " + path;
				m_StatusIsError = true;
				return;
			}
			expected = &observed;
		}
		if (!MaterialLibrary::Get().SaveChecked(candidate, path, expected, &error))
		{
			m_Status = Wui::Tr("panel.material.status.save_failed", "Save failed: ") + error;
			m_StatusIsError = true;
			return;
		}
		if (expected == &observed)
		{
			for (auto& doc : m_UndoMaterial) MergeMaterialFields(baseline, incoming, doc, true);
			for (auto& doc : m_RedoMaterial) MergeMaterialFields(baseline, incoming, doc, true);
		}
		m_Path = candidate->GetPath();
		m_Material = std::move(candidate);
		m_MaterialDiskText = *m_Material->SourceText();
		SetMaterialHistoryBaseline(false);
		NotifyAssetDescendants();
		if (create) SetMaterialPathForPanel(m_Path);
		host.RefreshAssetCatalog(m_Path);
		m_ValidationRevision = 0;
		m_PreviewDirty = true;
		m_Status = Wui::Tr("panel.material.status.saved", "Saved ") + m_Path;
		if (!error.empty()) m_Status += " · " + error;
		NotePendingFieldInput();
		m_StatusIsError = false;
}

void MaterialEditorPanel::SetMaterialHistoryBaseline(bool clear){
		if (clear)
		{
			m_UndoMaterial.clear();
			m_RedoMaterial.clear();
		}
		m_HistoryHead = m_Material->ToDocument();
		m_HistoryText = MaterialIO::SerializeDocument(m_HistoryHead, &m_Material->Params());
		// Replacing a clone alone is not a change of reference. A new saved
		// appearance invalidates only the left view of this document.
		if (m_SavedAsset)
		{
			const bool differentDocument = !m_SavedAsset->GetPath().empty() && m_SavedAsset->GetPath() != m_Material->GetPath();
			if (differentDocument || m_HistoryText != m_SavedMaterial || m_SavedAsset->GetDesc() != m_Material->GetDesc()
				|| m_SavedAsset->Identity() != m_Material->Identity())
				InvalidatePreviewComparison(differentDocument);
		}
		m_SavedAsset = m_Material->CloneForEditing();
		m_SavedAsset->MarkDirty(false);
		RegisterAssetDraft();
		m_SavedMaterial = m_HistoryText;
		m_SeenMaterialRevision = m_Material->GetRevision();
		m_HistoryDrag = false;
		m_Material->MarkDirty(false);
		++m_EditSerial;
	}


void MaterialEditorPanel::RecordMaterialChange(bool mouseDown){
		if (IsLocalMaterial() || m_ShaderMode || !m_Material) return;
		if (m_SeenMaterialRevision != m_Material->GetRevision())
		{
			m_SeenMaterialRevision = m_Material->GetRevision();
			// GPU texture refreshes also advance the material revision. Only authoring
			// data belongs on this document's undo stack.
			auto doc = m_Material->ToDocument();
			auto text = MaterialIO::SerializeDocument(doc, &m_Material->Params());
			if (text != m_HistoryText)
			{
				if (!m_HistoryDrag || m_HistoryDragSerial != m_EditSerial)
				{
					m_UndoMaterial.push_back(std::move(m_HistoryHead));
					if (m_UndoMaterial.size() > 64) m_UndoMaterial.erase(m_UndoMaterial.begin());
				}
				m_RedoMaterial.clear();
				m_HistoryHead = std::move(doc);
				m_HistoryText = std::move(text);
				m_HistoryDrag = mouseDown;
				++m_EditSerial;
				m_HistoryDragSerial = m_EditSerial;
			}
			m_Material->MarkDirty(m_HistoryText != m_SavedMaterial);
		}
		if (!mouseDown) m_HistoryDrag = false;
	}


bool MaterialEditorPanel::CanDocumentHistory(bool redo) const{
		if (IsLocalMaterial()) return LocalHistory(redo, false);
		if (m_HistoryReadOnly || HasPanelModal()) return false;
		if (m_ShaderMode) return redo ? m_ShaderBuffer.CanRedo() : m_ShaderBuffer.CanUndo();
		return m_Material && (redo ? !m_RedoMaterial.empty() : !m_UndoMaterial.empty());
	}


bool MaterialEditorPanel::HandleDocumentHistory(bool redo){
		if (IsLocalMaterial()) return LocalHistory(redo, true);
		RecordMaterialChange(false);
		if (!CanDocumentHistory(redo)) return true;
		if (m_ShaderMode)
		{
			if (redo) m_ShaderBuffer.Redo(); else m_ShaderBuffer.Undo();
			return true;
		}
		auto& source = redo ? m_RedoMaterial : m_UndoMaterial;
		auto& dest = redo ? m_UndoMaterial : m_RedoMaterial;
		std::string error;
		if (!m_Material->RestoreDocument(source.back(), &error))
		{
			m_Status = error;
			m_StatusIsError = true;
			return true;
		}
		dest.push_back(std::move(m_HistoryHead));
		source.pop_back();
		m_HistoryHead = m_Material->ToDocument();
		m_HistoryText = MaterialIO::SerializeDocument(m_HistoryHead, &m_Material->Params());
		m_Material->MarkDirty(m_HistoryText != m_SavedMaterial);
		m_SeenMaterialRevision = m_Material->GetRevision();
		++m_EditSerial;
		m_ValidationRevision = 0;
		m_PreviewDirty = m_SyncNameBuffer = true;
		Editor::InvalidateTextureRefCatalog();
		m_Status.clear();
		m_StatusIsError = false;
		return true;
	}


bool MaterialEditorPanel::ReloadMaterialDraft(){
		std::string error, disk;
		auto& library = MaterialLibrary::Get();
		if (!m_Path.empty() && MaterialIO::ReadFileText(m_Path, disk) && library.Reload(m_Path, &error))
		{
			if (const auto loaded = library.Load(m_Path, &error))
			{
				m_Material = loaded->CloneForEditing();
				SetMaterialHistoryBaseline(true);
				NotifyAssetDescendants();
				m_MaterialDiskText = loaded->SourceText() ? *loaded->SourceText() : std::move(disk);
				ClearPendingFieldInput();
				m_ValidationRevision = 0;
				m_PreviewDirty = m_SyncNameBuffer = true;
				m_Status = Wui::Tr("panel.material.status.reloaded", "Reloaded from disk ") + m_Path;
				m_StatusIsError = false;
				return true;
			}
		}
		m_Status = Wui::Tr("panel.material.status.reload_failed", "Reload failed: ")
			+ (error.empty() ? m_Path : error);
		m_StatusIsError = true;
		return false;
	}


void MaterialEditorPanel::CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out){
		if (IsLocalMaterial()) return;
		RecordMaterialChange(m_HistoryDrag);
		if (m_ShaderMode)
		{
			if (!m_ShaderBuffer.Dirty()) return;
			out.push_back({ m_ShaderPath, m_ShaderPath, m_ShaderBuffer.Revision(),
				[this, &host](std::string& error){
					if (host.IsReadOnlyMode()) { error = m_ShaderPath; return false; }
					SaveShaderDocument();
					if (!m_ShaderBuffer.Dirty()) return true;
					error = m_ShaderStatus;
					return false;
				},
				[this]{ LoadShaderFromDisk(); },
				[this]{ return AssetDraftIO::Pack({ m_ShaderDiskText, m_ShaderBuffer.Text() }); } });
		}
		else if (m_Material && m_Material->IsDirty())
		{
			// The shell guards pending fields in the closing views separately.
			// A document save must not commit, discard or block on another view's input.
			out.push_back({ m_Path, m_Path, m_EditSerial,
				[this, &host](std::string& error){
					if (m_Material->IsDirty()) SaveCurrent(host);
					if (!m_Material->IsDirty()) return true;
					error = m_Status;
					return false;
				},
				[this]{ DiscardAssetDocument(); },
				[this]{ return AssetDraftIO::Pack({ m_MaterialDiskText,
					MaterialIO::SerializeDocument(m_Material->ToDocument(), &m_Material->Params()) }); } });
		}
	}


bool MaterialEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error){
		if (IsLocalMaterial()) return false;
		std::string baseline, draft;
		if (key != (m_ShaderMode ? m_ShaderPath : m_Path)
			|| !AssetDraftIO::Unpack(bytes, { &baseline, &draft }))
		{
			error = Wui::Tr("panel.material.status.load_failed", "Load failed: ") + key;
			return false;
		}
		if (m_ShaderMode)
		{
			m_ShaderDiskChangedNotice = m_ShaderDiskText != baseline;
			m_ShaderDiskText = std::move(baseline);
			m_ShaderBuffer.SetText(m_ShaderDiskText);
			m_ShaderBuffer.ReplaceAll(std::move(draft));
			m_ShaderHighlight.Clear();
			RefreshShaderParams();
			m_ShaderForceCompile = !m_ShaderIsLibrary;
			return true;
		}
		MaterialDocument document;
		if (!MaterialIO::ParseDocument(draft, document, &error).Success) return false;
		if (!m_Material)
		{
			// Recovery must remain available even when the current file was
			// removed or corrupted. It can still be saved as an independent copy.
			MaterialDocument previous;
			auto recovered = MaterialLibrary::Get().CreateDefault();
			if (!MaterialIO::ParseDocument(baseline, previous, &error).Success
				|| !recovered->RestoreDocument(previous, &error)) return false;
			m_Material = std::move(recovered);
			SetMaterialHistoryBaseline(true);
			m_LoadError.clear();
		}
		if (!m_Material->RestoreDocument(document, &error)) return false;
		m_MaterialDiskText = std::move(baseline);
		ClearPendingFieldInput();
		RecordMaterialChange(false);
		m_PreviewDirty = m_SyncNameBuffer = true;
		return true;
	}


bool MaterialEditorPanel::TextureFieldHasIssue(const std::string& key) const{
		for (const ValidationEntry& entry : m_Validation)
			if (entry.Field == key && (entry.Severity == "missing" || entry.Severity == "missing-source"
				|| entry.Severity == "unreferenced"))
				return true;
		return false;
	}


bool MaterialEditorPanel::FieldModified(const std::string& key) const{
		if (!m_Material)
			return false;
		MaterialField field;
		if (FieldForKey(key, &field))
			return m_Material->HasOverride(field);
		static const MaterialDesc defaults;
		return FieldDiffersFromDefault(key, m_Material->GetDesc(), defaults);
	}


float MaterialEditorPanel::DrawHeader(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const auto& theme = host.Theme();
		const float gap = theme.PadSmall;
		const float buttonH = theme.ControlHeight;
		const float x = rect.X + gap;
		const float width = std::max(0.0f, rect.W - 2.0f * gap);
		float y = rect.Y + gap;
		const bool small = width < 480.0f;
		const bool readOnly = host.IsReadOnlyMode();
		Entity selected = host.GetSelectedEntity();
		const bool validTarget = selected.IsValid() && selected.GetScene() == host.GetActiveScene().get()
			&& !selected.GetScene()->IsPendingDestroy(selected)
			&& selected.HasComponent<UUIDComponent>()
			&& (selected.HasComponent<MeshRendererComponent>() != selected.HasComponent<SkinnedMeshRendererComponent>());
		const std::string path = m_Path.empty()
			? Wui::Tr("panel.material.unsaved_new", "(unsaved new material)") : m_Path;
		const bool hasParent = !m_Material->ParentPath().empty();
		const bool missing = m_Material->IsParentMissing();
		const auto parent = hasParent ? m_Material->ParentPath()
			: Wui::Tr("panel.material.parent.engine", "Engine Default");
		const std::string disabled = Wui::Tr("panel.material.readonly", "Stop Play or Simulate before saving.");
		const auto assignTip = readOnly ? disabled : !validTarget
			? Wui::Tr("panel.material.assign.target", "Select an object with one mesh renderer.")
			: Wui::Tr("panel.material.assign.saved_tip", "Apply the saved asset to the selected object. Keep this draft open.");
		const auto previewTip = Wui::Tr("panel.material.parent.preview_tip",
			"Preview unsaved parent edits. Saving, copying and creating variants still use the saved parent.");
		using Action = DocumentAction;
		const Action copy { "material.copy", Wui::Tr("panel.material.copy", "Save a copy"),
			Wui::Tr("panel.material.copy_tip", "Create an independent material with the current appearance and asset references."),
			!readOnly, false, [&]{ m_SaveAsCopy = true; OpenSaveAsModal(ctx, host); }, "copy" };
		const Action variant { "material.saveas", Wui::Tr("panel.material.variant", "Create variant"),
			m_Path.empty() ? Wui::Tr("panel.material.variant.base", "Save the source or create an independent copy first.")
				: Wui::Tr("panel.material.variant_tip", "Inherit from the saved asset and write only the differences."),
			!readOnly && !m_Path.empty() && !missing, false, [&]{ m_SaveAsCopy = false; OpenSaveAsModal(ctx, host); }, "variant" };
		const Action navigation { "material.navigation", Wui::Tr("panel.material.navigation", "Groups"),
			Wui::Tr("panel.material.navigation_tip", "Show or hide parameter group navigation."),
			true, m_AssetNavigationOpen, [&]{
				m_AssetNavigationOpen = !m_AssetNavigationOpen;
				m_MaterialInspectorPage = m_MaterialNarrowPage = 0;
				m_PreviewInlineSettings = false;
			}, "groups" };
		const Action apply { "material.save_apply", Wui::Tr("panel.material.save_apply", "Save and apply"),
			validTarget && !readOnly ? Wui::Tr("panel.material.save_apply_tip", "Save this asset, then assign it to the selected object.") : assignTip,
			!readOnly && validTarget, false, [&]{
				SaveCurrent(host);
				if (m_StatusIsError || m_Material->IsDirty()) return;
				const std::string saved = m_Status;
				if (host.GetSelectedEntity() == selected && host.SceneDocumentRevision() == m_AssignPressedRevision
					&& CheckAssignmentBinding(selected, true))
					AssignToSelection(host);
				else
				{
					m_StatusIsError = true;
					m_Status = Wui::Tr("panel.material.assign.changed", "Selection changed. The asset was not applied.");
				}
				m_Status = saved + " · " + m_Status;
			}, "save" };
		const Action useSaved { "material.assign", Wui::Tr("panel.material.apply_saved", "Use saved version"),
			assignTip, !readOnly && validTarget && !m_Path.empty(), false, [&]{ AssignToSelection(host); }, "apply" };
		const Action openParent { "material.parent.open", Wui::Tr("panel.material.open_parent", "Open parent"),
			parent, hasParent && !missing, false, [&]{ OpenParentMaterial(ctx, host); } };
		const Action preview { "material.parent.preview", Wui::Tr("panel.material.parent.preview", "Parent draft"),
			previewTip, m_HasParentDraft, m_PreviewParentDraft, [&]{
				m_PreviewParentDraft = !m_PreviewParentDraft;
				SyncAssetParents();
			} };
		const auto moreText = Wui::Tr("panel.material.more", "More");
		const auto saveText = Wui::Tr("panel.material.save", "Save");
		const auto saveOptions = Wui::Tr("panel.material.save.options", "Save options");
		const auto undo = Wui::Tr("menu.edit.undo", "Undo");
		const auto redo = Wui::Tr("menu.edit.redo", "Redo");
		const auto scaled = [&](const std::string& text) {
			return std::max(48.f, std::ceil(ctx.MeasureTextWidth(text, theme.FontSizeTitle) / 4.f) * 4.f + 2.f * theme.Pad);
		};
		const auto [save, split, back, forward, moreButton, info] = MeasureDocumentCommands(rect, theme);
		const float keyW = save.W;
		if (Wui::ToolbarCommand(ctx, Wui::HashId("material.save"), save, "save", saveText,
			saveText + " (Ctrl+S)\n" + (readOnly ? disabled : path), theme, !readOnly)) SaveCurrent(host);
		DocumentMenu(ctx, theme, ViewId(), "material.save.menu", split, saveOptions, saveOptions, {copy, variant});
		Wui::ToolbarSeparator(ctx, { split.X + split.W, y, back.X - split.X - split.W, buttonH }, theme);
		if (Wui::ToolbarCommand(ctx, Wui::HashId("material.undo"), back, "undo", undo, undo + " (Ctrl+Z)",
			theme, CanDocumentHistory(false))) HandleDocumentHistory(false);
		if (Wui::ToolbarCommand(ctx, Wui::HashId("material.redo"), forward, "redo", redo, redo + " (Ctrl+Y)",
			theme, CanDocumentHistory(true))) HandleDocumentHistory(true);
		DocumentMenu(ctx, theme, ViewId(), "material.actions", moreButton, moreText,
				moreText + "\n" + Wui::Tr("panel.material.more_tip", "Additional material actions"), {
				navigation,
				{ "material.template", Wui::Tr("panel.material.template", "Template…"),
					Wui::Tr("panel.material.template.tooltip", "Apply a material template to this draft."),
					!readOnly, false, [&]{ OpenTemplateModal(ctx); }, "scene" },
				{ "material.reveal", Wui::Tr("panel.material.reveal", "Reveal"),
					Wui::Tr("panel.material.reveal.tooltip", "Select the saved material in Explorer."),
					!m_Path.empty(), false, [&]{ RevealMaterialOnDisk(); }, "folder" },
				{ "material.revert", Wui::Tr("panel.material.reload", "Reload"),
				Wui::Tr("panel.material.revert.tooltip", "Discard unsaved edits and reload this file from disk."),
				!m_Path.empty(), false, [&]{
					if (m_Material->IsDirty() || HasPendingFieldInput())
					{
						m_ReloadOpen = true;
						m_SaveAsSource = DraftAssetKey(m_Path);
						m_SaveAsSerial = m_EditSerial;
						ctx.SetModal(Wui::HashId("material.reload.modal"));
					}
					else ReloadMaterialDraft();
				}, "reload" }
			}, false, 3);

		const auto& name = m_Material->GetDesc().Name;
		const bool dirty = m_Material->IsDirty();
		const std::string state = dirty ? Wui::Tr("panel.material.dirty", "* Unsaved changes")
			: Wui::Tr("panel.material.clean", "Saved");
		const std::string shared = Wui::Tr("panel.material.shared", "Shared asset") + " · " + path;
		const float stateW = std::min(info.W, std::ceil(ctx.MeasureTextWidth(state, theme.FontSizeSmall)) + gap);
		const Wui::WuiRect stateBox { info.X + info.W - stateW, y, stateW, buttonH };
		const Wui::WuiRect nameBox { info.X, y, std::max(0.f, info.W - stateW - theme.Pad), buttonH };
		if (nameBox.W > theme.Pad)
		{
			Wui::LiteralLabel(ctx, nameBox, name, theme.Text, theme.FontSizeBody);
			Wui::Tooltip(ctx, nameBox, name + "\n" + shared);
		}
		if (stateW > theme.Pad)
		{
			Wui::LiteralLabel(ctx, stateBox, state, dirty ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);
			Wui::Tooltip(ctx, stateBox, state);
		}
		RegisterReadOnlyNode(Wui::HashId("material.name"), Wui::Tr("panel.material.name", "Material name"), name, nameBox, name);
		RegisterReadOnlyNode(Wui::HashId("material.dirty"), Wui::Tr("panel.material.dirty.label", "Unsaved changes"),
			dirty ? "true" : "false", stateBox, state);
		y += buttonH + gap;

		// Keep source and target context separate from the document commands.
		// Bind the target on open. A scene edit or selection change invalidates the menu.
		const auto targetPopup = DocumentPopupId(ViewId(), "material.target");
		float endX = x + width;
		if (ctx.IsPopupOpen(targetPopup) && (!validTarget || selected != m_AssignPressedTarget
			|| host.SceneDocumentRevision() != m_AssignPressedRevision || !CheckAssignmentBinding(selected, true)))
		{
			ctx.ClosePopup(targetPopup);
			m_Status = Wui::Tr("panel.material.assign.changed", "Selection changed. The asset was not applied.");
			m_StatusIsError = true;
		}
		if (validTarget)
		{
			const std::string object = selected.HasComponent<TagComponent>()
				? StringPool::Get().NameOf(selected.GetComponent<TagComponent>().Tag)
				: std::to_string(static_cast<uint64_t>(selected.GetComponent<UUIDComponent>().ID));
			const auto label = Wui::Tr("panel.material.apply_to", "Apply to") + " · " + object;
			const float targetW = std::min(width * (small ? .40f : .34f),
				Wui::DropdownButtonWidth(ctx, label, theme.FontSizeBody, 104.f));
			const Wui::WuiRect box { endX - targetW, y, targetW, buttonH };
			if (!ctx.IsPopupOpen(targetPopup))
			{
				m_AssignPressedTarget = selected;
				m_AssignPressedRevision = host.SceneDocumentRevision();
				CheckAssignmentBinding(selected, false);
			}
			DocumentMenu(ctx, theme, ViewId(), "material.target", box, label, label, {
				apply, useSaved,
				{ "material.assign.undo", Wui::Tr("panel.material.assign.undo", "Undo Assign"),
					Wui::Tr("panel.material.undo_assign_tip", "Undo this assignment while it is the latest scene command."),
					CanUndoAssignment(host), false, [&]{ UndoAssign(host); }, "undo" },
				{ "material.extract", Wui::Tr("panel.material.extract", "Extract from Selection"),
					Wui::Tr("panel.material.extract_tip", "Create a material from the selected object."),
					!readOnly && selected.IsValid(), false, [&]{
						std::string detail;
						m_StatusIsError = !host.OpenNewMaterialWizard(true, &detail);
						m_Status = detail.empty() ? Wui::Tr("panel.material.extract", "Extract from Selection") : detail;
					}, "variant" }
			}, true, 2);
			endX = box.X - theme.Pad;
		}
		const std::string lineage = (missing ? Wui::Tr("panel.material.parent.warning", "Parent missing")
			: m_PreviewParentDraft ? Wui::Tr("panel.material.previewing_parent", "Previewing parent draft")
			: Wui::Tr("panel.material.parent", "Inherits")) + " · " + parent;
		float left = x;
		if (hasParent)
		{
			const float budget = std::max(0.f, endX - left - theme.Pad);
			const auto stem = std::filesystem::u8path(parent).stem().u8string();
			const float trialW = std::min(budget, keyW);
			const float linkW = std::clamp(budget - trialW - gap, 0.f, std::min(192.f, scaled(openParent.Label + " · " + stem)));
			const Wui::WuiRect link { left, y, linkW, buttonH };
			const auto title = openParent.Label + " · " + stem;
			if (ActionButton(ctx, Wui::HashId(openParent.Id), link,
				EllipsizeToWidth(ctx, title, linkW - theme.Pad, theme.FontSizeTitle),
				missing ? m_Material->ParentWarning() : lineage, openParent.Enabled, false, theme)) openParent.Run();
			if (missing) RegisterReadOnlyNode(Wui::HashId("material.parent.warning"),
				Wui::Tr("panel.material.parent.warning", "Parent missing"), lineage, link, m_Material->ParentWarning());
			const Wui::WuiRect trial { left + linkW + gap, y, trialW, buttonH };
			if (Wui::ToolbarCommand(ctx, Wui::HashId(preview.Id), trial, "preview", preview.Label,
				preview.Label + "\n" + preview.Tip, theme, preview.Enabled, preview.Selected)) preview.Run();
			left = trial.X + trial.W + theme.Pad;
		}
		const Wui::WuiRect context { left, y, std::max(0.f, endX - left), buttonH };
		const Wui::WuiRect full { x, y, width, buttonH };
		const auto detail = shared + "\n" + lineage + (m_Status.empty() ? "" : "\n" + m_Status);
		if (context.W > theme.Pad)
		{
			Wui::LiteralLabel(ctx, context, m_Status.empty() ? shared : m_Status,
				m_StatusIsError ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);
			Wui::Tooltip(ctx, context, detail);
		}
		RegisterReadOnlyNode(Wui::HashId("material.path"), Wui::Tr("panel.material.path", "Source path"), path, full, detail);
		RegisterReadOnlyNode(Wui::HashId("material.parent"), Wui::Tr("panel.material.parent", "Inherits"), parent, full, lineage);
		RegisterReadOnlyNode(Wui::HashId("material.status"), Wui::Tr("panel.material.status", "Status"), m_Status, full, m_Status);
		RegisterHeaderDrop(ctx, host, full);
		TakeHeaderDrop(ctx, host);
		y += buttonH + gap;
		if (m_Path.empty())
		{
			const Wui::WuiRect field { x, y, width, buttonH };
			NoteFocusOwningRect(field);
			const auto id = Wui::HashId("material.newpath");
			if (ctx.Focus() == id) ctx.SetTextInputActive(true);
			Wui::TextFieldEx(ctx, id, field, m_NewPathBuffer, theme,
				m_NewPathAttempted || !m_NewPathBuffer.empty() ? NewMaterialPathError(m_NewPathBuffer) : std::string());
			y += buttonH + gap;
		}
		return y - rect.Y;
	}


	//
void MaterialEditorPanel::OpenShaderDocument(const std::string& path){
		UnregisterAssetDraft();
		std::string normalized = path;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (normalized.empty())
			return;
		SetMaterialPathForPanel(normalized);
		m_ShaderMode = true;
		m_ShaderPath = MaterialLibrary::NormalizePath(normalized);
		m_ShaderIsLibrary = IsMaterialLibraryShaderPath(m_ShaderPath);
		m_Path.clear();
		m_LoadError.clear();
		m_ShaderGroupOpen.clear();
		m_ShaderParamTextBuffers.clear();
		m_ShaderPendingParamName.clear();
		m_ShaderPendingParamValue.clear();
		m_ShaderDiagnostics.clear();
		m_ShaderCompileStatus.clear();
		m_ShaderCompileFailed = false;
		m_ShaderInstalledKey.clear();
		m_ShaderInstalledVersion = 0;
		m_ShaderDiskChangedNotice = false;
		m_ShaderDiskStampValid = false;
		m_ShaderDiskText.clear();
		m_ShaderRequestedRevision = ~0ull;
		m_ShaderEditTime = 0.0;
		m_Material = MaterialLibrary::Get().CreateDefault("Shader Preview");
		LoadShaderFromDisk();
	}


void MaterialEditorPanel::LoadShaderFromDisk(){
		std::string source;
		if (m_ShaderPath.empty() || !AssetDraftIO::Read(ContentRootPath() / m_ShaderPath, source))
		{
			m_ShaderStatus = Wui::Tr("panel.material.shader.status.unreadable", "Cannot read: ") + m_ShaderPath;
			m_ShaderStatusIsError = true;
			return;
		}
		++m_ShaderCompileSerial;
		m_ShaderLastArtifactSource.clear();
		m_ShaderCompileStatus.clear();
		m_ShaderCompileFailed = false;
		m_ShaderDiagnostics.clear();
		m_ShaderDiagnosticFirst = 0;
		m_ShaderBuffer.SetText(std::move(source));
		m_ShaderHighlight.Clear();
		RefreshShaderParams();
		m_ShaderDiskText = m_ShaderBuffer.Text();
		RecordShaderDiskStamp(m_ShaderDiskText);
		m_ShaderDiskChangedNotice = false;
		m_ShaderRequestedRevision = ~0ull;
		m_ShaderSeenRevision = m_ShaderBuffer.Revision();
		m_ShaderForceCompile = !m_ShaderIsLibrary;
		m_ShaderStatus = Wui::Tr("panel.material.shader.status.loaded", "Loaded ") + m_ShaderPath;
		m_ShaderStatusIsError = false;
		WLD_CORE_INFO("[material-ui] opened shader '{0}'", m_ShaderPath);
	}

namespace MaterialEditorPanelDetail
{
double ShaderWallClockSeconds(){
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}


std::string FormatShaderMilliseconds(double value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.1f", value > 0.0 ? value : 0.0);
			return std::string(buffer);
		}


bool ShaderBackendIsVulkan(){
			const std::string name = Renderer::GetBackendName();
			std::string lower = name;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c)
			{
				return static_cast<char>(std::tolower(c));
			});
			return lower.find("vulkan") != std::string::npos;
		}

}

std::string MaterialEditorPanel::ShaderPathKey() const{
		return MaterialLibrary::NormalizePath(m_ShaderPath);
	}


std::string MaterialEditorPanel::ShaderPreviewKey() const{
		const std::string base = ShaderPathKey();
		return base.empty() ? std::string() : base + "#preview";
	}


std::string MaterialEditorPanel::FormatShaderDiagnostic(const ShaderDiagnostic& diagnostic){
		std::string text = diagnostic.Severity.empty() ? std::string("error") : diagnostic.Severity;
		text += ": ";
		if (diagnostic.InUserSource && diagnostic.Line > 0)
		{
			char position[64] = {};
			std::snprintf(position, sizeof(position),
				Wui::Tr("panel.material.shader.diagnostic.line", "line %u:%u").c_str(),
				diagnostic.Line, diagnostic.Column);
			text += position;
			text += "  ";
		}
		text += diagnostic.Message;
		return text;
	}

}

namespace World
{
	void MaterialEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Init(m_ViewId, view.Id);
		view.Text(m_ShaderBuffer);
		view.Copy(m_ShaderDiagnosticExpanded, m_ShaderDiagnosticFirst, m_ShaderParamsOpen,
			m_ShaderCodeColumnWidth, m_ShaderZoom, m_ShaderGroupOpen);
		view.Fresh(m_PendingMaterialSave, m_PendingShaderSave, m_PendingShaderRevert,
			m_PendingShaderFormat, m_ShaderZoomIndicatorUntil, m_ShaderParamTextBuffers,
			m_ShaderPendingRevision, m_ShaderPendingParamName, m_ShaderPendingParamValue);
		view.Copy(m_Search, m_ScrollY, m_SectionOpen, m_RefsOpen, m_FieldFilter,
			m_UnfilteredScrollY, m_FieldChildExtent, m_FieldIssuesOpen, m_FieldIssueScroll);
		view.Fresh(m_RevealField, m_RevealFrames, m_NameBuffer, m_NameBaseline, m_SyncNameBuffer,
			m_FieldNamePending, m_FieldNumberPending, m_DiscardFieldDrafts, m_FieldLocale,
			m_FieldJumpGroup, m_FieldPopup, m_FieldMenuKey, m_FieldMenuGroup, m_FieldMenuPanel,
			m_FieldMenuPoint, m_FieldMenuRevision, m_FieldMenuTarget, m_FocusOwningRects,
			m_HistoryDrag, m_HistoryDragSerial, m_TextureChoiceNote, m_NewPathBuffer, m_NewPathAttempted);
		view.Fresh(m_SaveAsOpen, m_SaveAsOpenedFrame, m_SaveAsName, m_SaveAsFolders, m_SaveAsFolderIndex,
			m_SaveAsFailure, m_SaveAsFailureFor, m_SaveAsSource, m_SaveAsSerial, m_SaveAsCopy, m_SaveAsScroll,
			m_TemplateModalOpen, m_TemplateOpenedFrame, m_TemplateIndex, m_TemplateScroll, m_ReloadOpen,
			m_AssetNavigationOpen, m_AssignPressedTarget, m_AssignPressedRevision, m_ExtractOpen,
			m_ExtractName, m_ExtractError, m_ExtractSnapshot, m_ExtractParentBytes, m_ExtractSource,
			m_ExtractParent, m_ExtractRevision, m_ExtractParentRevision);
		view.Init(m_TemplatePreserveAppearance, true);

		// Do not alias a submitted framebuffer or the in-flight model request. Each
		// view owns both sides of its comparison and their texture registrations.
		view.Copy(m_PreviewMesh, m_PreviewBackground, m_PreviewLighting, m_LightIntensity,
			m_LightAzimuth, m_LightElevation, m_ShowWireframe, m_ShowNormals, m_ShowUvChecker,
			m_BaseLight, m_PreviewDisplay, m_MaterialInspectorPage, m_MaterialLayout,
			m_PreviewInlineSettings, m_PreviewLightExpanded, m_PreviewCameraExpanded,
			m_PreviewSingleSide, m_ShaderNarrowPage, m_MaterialNarrowPage, m_ShaderPreviewWidth,
			m_DockedParamsWidth, m_FloatingParamsWidth, m_OptionsScroll, m_ComparePreview, m_LinkViews);
		PreviewView current, base;
		current.Camera = m_CurrentView.Camera;
		base.Camera = m_BaseView.Camera;
		view.Init(m_CurrentView, std::move(current));
		view.Init(m_BaseView, std::move(base));
		view.Copy(m_PreviewModel, m_ModelRequest);
		view.Fresh(m_ModelLoad,
			m_IndependentBase, m_IndependentCurrent, m_ActivePreviewPopup, m_PreviewToolMask,
			m_StudioKeyNavigation, m_StudioPointer, m_ResetReferenceInput, m_ResetLinkedInput,
			m_ResetSubjectInput, m_Orbiting, m_BaseActive, m_PendingPreviewCapture,
			m_PreviewCaptureFrame, m_PreviewCaptureWritten);
		view.Init(m_PreviewDirty, true);
		view.ReleasePreview = [this](bool defer) {
			ReleaseGpuResources(m_CurrentView, defer);
			ReleaseGpuResources(m_BaseView, defer);
			Renderer3D::PurgeMeshGpu(m_PreviewModel.MeshAsset.get());
		};
	}
}
