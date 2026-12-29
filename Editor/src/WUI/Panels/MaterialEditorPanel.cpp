#include "MaterialEditorPanel_Internal.h"

namespace World
{

using namespace MaterialEditorPanelDetail;

namespace MaterialEditorPanelDetail
{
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


float& SessionPreviewColumnWidth(){
			static float width = 0.0f;
			return width;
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


int PreviewTabFor(const std::string& key){
			if (key == std::string("preview.mesh"))
				return 0;
			if (key == std::string("preview.bg"))
				return 1;
			if (key.rfind("preview.light", 0) == 0)
				return 2;
			return 3;   // preview.wireframe / preview.normals / preview.uvchecker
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
			else if (preset == 1)
			{
				directional.push_back({ glm::vec3 { 1.0f }, intensity, -toLight, false });
				ambient.Intensity = 0.12f;
			}
			else
			{
				ambient.Intensity = 0.0f;
			}
			const bool glDepthConvention = Renderer::GetBackendName() != "vulkan";
			return Renderer3D::BuildLightRig(directional, point, &ambient, glDepthConvention).Uniforms;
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
			ReleaseGpuResources();
			m_PreviewTextureId = 0;
			m_UiTextureGeneration = 0;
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
		m_RevealField.clear();
		m_RevealFrames = 0;
		m_SyncNameBuffer = true;
		m_PreviewDirty = true;
	}


MaterialEditorPanel::~MaterialEditorPanel(){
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
		ReleaseGpuResources(/*defer*/ true);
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
		Ref<Material> material = MaterialLibrary::Get().Load(path, &error);
		if (!material)
		{
			const std::string reason = error.empty()
				? Wui::Tr("panel.material.status.load_failed.unknown", "unknown error") : error;
			m_Status = Wui::Tr("panel.material.status.load_failed", "Load failed: ") + reason;
			m_StatusIsError = true;
			if (!m_Material)
				m_LoadError = reason;
			return;
		}
		m_LoadError.clear();
		m_Status = Wui::Tr("panel.material.status.opened", "Opened ") + path;
		m_StatusIsError = false;
		MaterialIO::ReadFileText(material->GetPath(), m_MaterialDiskText);
		m_Material = material->CloneForEditing();
		m_Material->MarkDirty(false);
		SetMaterialHistoryBaseline(true);
		m_Path = material->GetPath();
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


void MaterialEditorPanel::SetMaterialHistoryBaseline(bool clear){
		if (clear)
		{
			m_UndoMaterial.clear();
			m_RedoMaterial.clear();
		}
		m_HistoryHead = m_Material->ToDocument();
		m_SavedMaterial = m_HistoryText = MaterialIO::SerializeDocument(m_HistoryHead, &m_Material->Params());
		m_SeenMaterialRevision = m_Material->GetRevision();
		m_HistoryDrag = false;
		m_Material->MarkDirty(false);
		++m_EditSerial;
	}


void MaterialEditorPanel::RecordMaterialChange(bool mouseDown){
		if (m_ShaderMode || !m_Material) return;
		if (m_SeenMaterialRevision != m_Material->GetRevision())
		{
			m_SeenMaterialRevision = m_Material->GetRevision();
			// GPU texture refreshes also advance the material revision. Only authoring
			// data belongs on this document's undo stack.
			auto doc = m_Material->ToDocument();
			auto text = MaterialIO::SerializeDocument(doc, &m_Material->Params());
			if (text != m_HistoryText)
			{
				if (!m_HistoryDrag)
				{
					m_UndoMaterial.push_back(std::move(m_HistoryHead));
					if (m_UndoMaterial.size() > 64) m_UndoMaterial.erase(m_UndoMaterial.begin());
				}
				m_RedoMaterial.clear();
				m_HistoryHead = std::move(doc);
				m_HistoryText = std::move(text);
				m_HistoryDrag = mouseDown;
				++m_EditSerial;
			}
			m_Material->MarkDirty(m_HistoryText != m_SavedMaterial);
		}
		if (!mouseDown) m_HistoryDrag = false;
	}


bool MaterialEditorPanel::CanDocumentHistory(bool redo) const{
		if (m_HistoryReadOnly || HasPanelModal()) return false;
		if (m_ShaderMode) return redo ? m_ShaderBuffer.CanRedo() : m_ShaderBuffer.CanUndo();
		return m_Material && (redo ? !m_RedoMaterial.empty() : !m_UndoMaterial.empty());
	}


bool MaterialEditorPanel::HandleDocumentHistory(bool redo){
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
				m_MaterialDiskText = std::move(disk);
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
			out.push_back({ m_Path, m_Path, m_EditSerial,
				[this, &host](std::string& error){
					SaveCurrent(host);
					if (!m_Material->IsDirty()) return true;
					error = m_Status;
					return false;
				},
				[this]{ ReloadMaterialDraft(); },
				[this]{ return AssetDraftIO::Pack({ m_MaterialDiskText,
					MaterialIO::SerializeDocument(m_Material->ToDocument(), &m_Material->Params()) }); } });
		}
	}


bool MaterialEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error){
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
		if (!m_Material || !MaterialIO::ParseDocument(draft, document, &error).Success
			|| !m_Material->RestoreDocument(document, &error)) return false;
		m_MaterialDiskText = std::move(baseline);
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
		const Wui::WuiTheme& theme = host.Theme();
		const float gap = theme.PadSmall;
		const float x = rect.X;
		const float y = rect.Y + gap;
		const float buttonH = theme.ControlHeight;
		const float actionGap = theme.PadSmall;
		const bool dirty = m_Material && m_Material->IsDirty();
		const bool readOnly = host.IsReadOnlyMode();

		struct HeaderAction
		{
			const char* Id = "";
			std::string Label;
			std::string Doc;
			bool Enabled = true;
			bool Primary = false;
		};
		const std::string assignBlockedDoc = Wui::Tr("panel.material.assign.blocked",
			"Assign to Selection: unavailable while Play/Simulate runs (the scene is read-only).");
		const std::string assignDoc = readOnly ? assignBlockedDoc
			: Wui::Tr("panel.material.assign.tooltip",
				"Assign to Selection: write this material into the MeshRenderer of the entity selected in "
				"the Scene Hierarchy (the same field the Properties panel edits).");
		const std::string undoDoc = !m_AssignUndoValid
			? Wui::Tr("panel.material.assign.undo.none",
				"Undo Assign: nothing to undo — this panel has not assigned a material yet.")
			: (readOnly ? assignBlockedDoc
				: Wui::Tr("panel.material.assign.undo.tooltip",
					"Undo Assign: write the previous material path back into the entity this panel "
					"assigned just now (one level: only that write)."));
		std::vector<HeaderAction> headerActions {
			{ "material.save", Wui::Tr("panel.material.save", "Save"),
				Wui::Tr("panel.material.save.tooltip",
					"Save: write the current values back to the .wmat on disk."), !readOnly, true },
			{ "material.saveas", Wui::Tr("panel.material.saveas", "Save As…"),
				Wui::Tr("panel.material.saveas.tooltip",
					"Save As…: write a variant (default name <name>_variant) in a folder under the content "
					"root, then keep editing the variant. The source file is never overwritten."), true, false },
			{ "material.undo", Wui::Tr("menu.edit.undo", "Undo"),
				Wui::Tr("menu.edit.undo", "Undo") + " (Ctrl+Z)", CanDocumentHistory(false), false },
			{ "material.redo", Wui::Tr("menu.edit.redo", "Redo"),
				Wui::Tr("menu.edit.redo", "Redo") + " (Ctrl+Y)", CanDocumentHistory(true), false },
			{ "material.assign", dirty ? Wui::Tr("panel.material.apply_saved", "Use saved version")
				: Wui::Tr("panel.material.assign", "Assign to Selection"), assignDoc,
				!readOnly, false },
			{ "material.assign.undo", Wui::Tr("panel.material.assign.undo", "Undo Assign"), undoDoc,
				m_AssignUndoValid && !readOnly, false },
			{ "material.extract", Wui::Tr("panel.material.extract", "Extract from Selection"),
				(!readOnly && host.GetSelectedEntity().IsValid())
					? Wui::Tr("panel.material.extract.tooltip",
						"Extract from Selection: start a new material from the selected entity's current "
						"render setup (its material, or its colour), then assign the result back to it.")
					: (readOnly
						? Wui::Tr("panel.material.extract.blocked_play",
							"Extract from Selection: unavailable while Play/Simulate runs (the scene is read-only).")
						: Wui::Tr("panel.material.extract.blocked_none",
							"Extract from Selection: select an entity in the Scene Hierarchy first.")),
				!readOnly && host.GetSelectedEntity().IsValid(), false },
			{ "material.reveal", Wui::Tr("panel.material.reveal", "Reveal"),
				Wui::Tr("panel.material.reveal.tooltip",
					"Reveal: select the .wmat file in Windows Explorer (needs a saved file)."), true, false },
			{ "material.template", Wui::Tr("panel.material.template", "Template…"),
				Wui::Tr("panel.material.template.tooltip",
					"Apply Template…: initialize this material's shading/blend/BSDF settings from a built-in preset."), true, false },
			{ "material.revert", Wui::Tr("panel.material.revert", "Revert"),
				Wui::Tr("panel.material.revert.tooltip",
					"Revert: drop unsaved edits and read the .wmat from disk again."), true, false },
		};
		if (dirty)
			headerActions.insert(headerActions.begin() + 2, HeaderAction { "material.save_apply",
				Wui::Tr("panel.material.save_apply", "Save and apply"), assignDoc, !readOnly, false });
		float actionX = x;
		float actionY = y;
		float actionsHeight = buttonH;
		for (const HeaderAction& action : headerActions)
		{
			const float measured = std::ceil(ctx.MeasureTextWidth(action.Label, theme.FontSizeTitle)) + 2.0f * theme.Pad;
			const float width = std::min(std::max(kActionMinWidth, measured), rect.W);
			if (actionX > x && actionX + width > x + rect.W)
			{
				actionX = x;
				actionY += buttonH + actionGap;
			}
			const Wui::WuiRect actionRect { actionX, actionY, width, buttonH };
			const std::string actionId = action.Id;
			if (ActionButton(ctx, Wui::HashId(action.Id), actionRect, action.Label, action.Doc,
				action.Enabled, action.Primary, theme))
			{
				if (actionId == "material.save")
					SaveCurrent(host);
				else if (actionId == "material.saveas")
					OpenSaveAsModal(ctx, host);
				else if (actionId == "material.undo" || actionId == "material.redo")
					HandleDocumentHistory(actionId == "material.redo");
				else if (actionId == "material.save_apply")
				{
					SaveCurrent(host);
					if (!m_StatusIsError && !m_Material->IsDirty()) AssignToSelection(host);
				}
				else if (actionId == "material.assign")
					AssignToSelection(host);
				else if (actionId == "material.assign.undo")
					UndoAssign(host);
				else if (actionId == "material.extract")
				{
					std::string message;
					if (host.OpenNewMaterialWizard(true, &message))
					{
						m_Status = Wui::Tr("panel.material.status.extract_opened",
							"Extract from Selection: the new-material wizard is open in the Content Browser "
							"(it will assign the result back to the selected entity)");
						m_StatusIsError = false;
					}
					else
					{
						m_Status = Wui::Tr("panel.material.status.extract_failed",
							"Extract from Selection failed: ")
							+ (message.empty()
								? Wui::Tr("panel.material.status.no_selection", "no selection") : message);
						m_StatusIsError = true;
					}
				}
				else if (actionId == "material.template")
					OpenTemplateModal(ctx);
				else if (actionId == "material.reveal")
					RevealMaterialOnDisk();
				else if (actionId == "material.revert")
					ReloadMaterialDraft();
			}
			actionsHeight = (actionY - y) + buttonH;
			actionX += actionRect.W + actionGap;
		}

		const std::string dirtyText = dirty ? Wui::Tr("panel.material.dirty", "* Unsaved changes")
			: Wui::Tr("panel.material.clean", "Saved");
		const float dirtyWidth = std::min(rect.W, std::ceil(ctx.MeasureTextWidth(dirtyText, theme.FontSizeCaption)));
		const float dirtyX = x + rect.W - dirtyWidth;
		float dirtyY = actionY + (buttonH - theme.FontSizeCaption) * 0.5f;
		if (actionX > dirtyX)
		{
			dirtyY = y + actionsHeight + gap;
			actionsHeight += gap + theme.FontSizeCaption;
		}
		const Wui::WuiRect dirtyRect { dirtyX, dirtyY, dirtyWidth, theme.FontSizeCaption };
		Wui::Label(ctx, { dirtyRect.X, dirtyRect.Y },
			EllipsizeToWidth(ctx, dirtyText, dirtyWidth, theme.FontSizeCaption),
			dirty ? theme.Warning : theme.TextDisabled, theme.FontSizeCaption);
		const std::string dirtyDoc = Wui::Tr("panel.material.dirty.tooltip",
			"Unsaved changes are kept in memory until you press Save; the file on disk is unchanged.");
		Wui::Tooltip(ctx, dirtyRect, dirtyDoc);
		RegisterReadOnlyNode(Wui::HashId("material.dirty"),
			Wui::Tr("panel.material.dirty.label", "Unsaved changes"), dirty ? "true" : "false",
			dirtyRect, dirtyDoc);

		const std::string parentPath = m_Material->ParentPath();
		const bool parentIsEngineDefault = parentPath.empty();
		const bool parentMissing = m_Material->IsParentMissing();
		const std::string parentText = parentIsEngineDefault
			? Wui::Tr("panel.material.parent.engine", "Engine Default") : parentPath;
		const float parentRowY = y + actionsHeight + gap;
		const float parentRowH = theme.ControlHeight;
		const std::string parentDoc = parentIsEngineDefault
			? Wui::Tr("panel.material.parent.engine.tooltip",
				"Inherits: Engine Default. Every field this file does not write comes from the "
				"engine's built-in material.")
			: (parentMissing
				? Wui::Tr("panel.material.parent.missing.tooltip",
					"Inherits: the declared parent could not be read — this material falls back to "
					"the engine default and stays usable.")
				: Wui::Tr("panel.material.parent.file.tooltip",
					"Inherits: every field this file does not write comes from this parent material. "
					"Open Parent Material keeps this draft in its own tab."));
		const std::string openParentLabel = Wui::Tr("panel.material.parent.open",
			"Open Parent Material");
		const float openParentWidth = std::min(std::max(0.0f, rect.W - 60.0f),
			std::ceil(ctx.MeasureTextWidth(openParentLabel, theme.FontSizeTitle)) + 2.0f * theme.Pad);
		const Wui::WuiRect openParentRect { x + rect.W - openParentWidth - 4.0f, parentRowY,
			openParentWidth, parentRowH };
		const bool canOpenParent = !parentIsEngineDefault && !parentMissing
			&& m_Material->ResolvedParent() != nullptr;
		if (!parentIsEngineDefault)
		{
			if (ActionButton(ctx, Wui::HashId("material.parent.open"), openParentRect,
				openParentLabel, parentDoc, canOpenParent, false, theme))
				OpenParentMaterial(ctx, host);
		}
		const float parentBudget = parentIsEngineDefault
			? std::max(40.0f, rect.W - 8.0f)
			: std::max(40.0f, openParentRect.X - x - 8.0f);
		const std::string parentLine = Wui::Tr("material.parent.prefix", "Inherits:") + " "
			+ parentText;
		Wui::Label(ctx, { x, parentRowY + 5.0f },
			EllipsizeToWidth(ctx, parentLine, parentBudget, 12.0f),
			parentMissing ? theme.Danger : theme.TextMuted, 12.0f);
		Wui::Tooltip(ctx, { x, parentRowY, parentBudget, parentRowH }, parentLine + "\n" + parentDoc);
		RegisterReadOnlyNode(Wui::HashId("material.parent"),
			Wui::Tr("panel.material.parent", "Inherits"), parentText,
			{ x, parentRowY, parentBudget, parentRowH }, parentDoc);
		float parentWarningHeight = 0.0f;
		if (parentMissing)
		{
			const std::string warning = Wui::Tr("panel.material.parent.missing",
				"Parent missing — using Engine Default:") + " " + parentPath + " — "
				+ m_Material->ParentWarning();
			const Wui::WuiRect warningRect { x, parentRowY + parentRowH + 2.0f,
				std::max(40.0f, rect.W - 8.0f), kHeaderStatusHeight + 4.0f };
			Wui::Label(ctx, { x, warningRect.Y }, EllipsizeToWidth(ctx, warning, warningRect.W, 11.0f),
				theme.Danger, 11.0f);
			RegisterReadOnlyNode(Wui::HashId("material.parent.warning"),
				Wui::Tr("panel.material.parent.warning", "Parent missing"), warning, warningRect, warning);
			Wui::Tooltip(ctx, warningRect, warning);
			parentWarningHeight = warningRect.H + gap;
		}

		const float lineY = parentRowY + parentRowH + gap + parentWarningHeight;
		const MaterialDesc& desc = m_Material->GetDesc();
		const std::string name = !desc.Name.empty() ? desc.Name : !m_TitleStem.empty()
			? m_TitleStem : Wui::Tr("panel.material.untitled", "Material");
		const float nameWidth = std::max(40.0f,
			std::min(rect.W * 0.5f, ctx.MeasureTextWidth(name, 13.0f)));
		Wui::Label(ctx, { x, lineY }, EllipsizeToWidth(ctx, name, nameWidth, 13.0f), theme.Text, 13.0f);
		const std::string nameDoc = Wui::Tr("panel.material.name.tooltip",
			"Material display name (the .wmat Name field). Asset identity is the file path; rename the file "
			"in the Content Browser to change where it lives.");
		Wui::Tooltip(ctx, { x, lineY, nameWidth, kHeaderTextHeight }, name + "\n" + nameDoc);
		RegisterReadOnlyNode(Wui::HashId("material.name"),
			Wui::Tr("panel.material.name", "Material name"), name,
			{ x, lineY, nameWidth, kHeaderTextHeight }, nameDoc);
		const float pathX = x + nameWidth + 10.0f;
		if (pathX < x + rect.W - 60.0f)
		{
			const float pathWidth = rect.W - (pathX - x) - 6.0f;
			const std::string pathText = m_Path.empty()
				? Wui::Tr("panel.material.unsaved_new", "(unsaved new material)")
				: m_Path;
			Wui::Label(ctx, { pathX, lineY + 2.0f },
				Wui::EllipsizeMiddleToWidth(ctx, pathText, pathWidth, 11.0f), theme.TextMuted, 11.0f);
			const std::string pathDoc = Wui::Tr("panel.material.path.tooltip",
				"Source asset path, relative to the project content root.");
			Wui::Tooltip(ctx, { pathX, lineY, pathWidth, kHeaderTextHeight }, pathText + "\n" + pathDoc);
			RegisterReadOnlyNode(Wui::HashId("material.path"),
				Wui::Tr("panel.material.path", "Source path"), pathText,
				{ pathX, lineY, pathWidth, kHeaderTextHeight }, pathDoc);
		}

		const Wui::WuiRect titleRect { x, lineY, std::max(60.0f, rect.W - 2.0f), kHeaderTextHeight };
		RegisterHeaderDrop(ctx, host, titleRect);
		TakeHeaderDrop(ctx, host);

		float used = (lineY - rect.Y) + kHeaderTextHeight;
		if (m_Path.empty())
		{
			const Wui::WuiRect field { x, rect.Y + used + gap, rect.W - 8.0f, 22.0f };
			NoteFocusOwningRect(field);
			const std::string pathError = NewMaterialPathError(m_NewPathBuffer);
			const std::string shownError = m_NewPathBuffer.empty()
				? (m_NewPathAttempted ? pathError : std::string()) : pathError;
			Wui::TextFieldEx(ctx, Wui::HashId("material.newpath"), field, m_NewPathBuffer, theme, shownError);
			used += gap + 22.0f;
		}
		if (!m_Status.empty())
		{
			const Wui::WuiRect statusRect { x, rect.Y + used + gap,
				std::max(20.0f, rect.W - 8.0f), kHeaderStatusHeight };
			Wui::Label(ctx, { x, statusRect.Y }, EllipsizeToWidth(ctx, m_Status, rect.W - 8.0f, 11.0f),
				m_StatusIsError ? theme.Danger : theme.TextMuted, 11.0f);
			Wui::Tooltip(ctx, statusRect, m_Status);
			RegisterReadOnlyNode(Wui::HashId("material.status"),
				Wui::Tr("panel.material.status", "Status"), m_Status, statusRect,
				Wui::Tr("panel.material.status.tooltip",
					"Result of the most recent material action (open / save / reload / reveal)."));
			used += gap + kHeaderStatusHeight;
		}
		return used;
	}


	//
void MaterialEditorPanel::OpenShaderDocument(const std::string& path){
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
