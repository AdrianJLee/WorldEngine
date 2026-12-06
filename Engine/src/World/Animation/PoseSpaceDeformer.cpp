#include "wldpch.h"
#include "World/Animation/PoseSpaceDeformer.h"

#include "World/Core/StringPool.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace World
{
	namespace
	{
		glm::quat SafeNormalizeQuat(const glm::quat& q)
		{
			const float len = glm::length(q);
			if (!std::isfinite(len) || len <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q / len;
		}

		glm::quat ExtractRotation(const glm::mat4& m)
		{
			glm::mat3 r(m);
			for (int c = 0; c < 3; ++c)
			{
				const float len = glm::length(r[c]);
				if (len > 1e-8f)
					r[c] /= len;
			}
			return SafeNormalizeQuat(glm::quat_cast(r));
		}

		std::filesystem::path ResolvePsdPath(const std::string& logical)
		{
			std::string norm = logical;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			std::filesystem::path p(norm);
			std::error_code ec;
			if (std::filesystem::exists(p, ec))
				return p;
			if (norm.rfind("engine/content/", 0) == 0 && !Paths::EngineContentRoot().empty())
			{
				const auto eng = Paths::EngineContentRoot() / norm.substr(15);
				if (std::filesystem::exists(eng, ec))
					return eng;
			}
			if (norm.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty())
			{
				const auto eng = Paths::EngineContentRoot() / norm.substr(7);
				if (std::filesystem::exists(eng, ec))
					return eng;
			}
			if (!Paths::AssetRoot().empty())
			{
				const auto asset = Paths::AssetRoot() / p;
				if (std::filesystem::exists(asset, ec))
					return asset;
			}
			if (!Paths::ProjectDir().empty())
			{
				const auto proj = Paths::ProjectDir() / p;
				if (std::filesystem::exists(proj, ec))
					return proj;
			}
			return (!Paths::AssetRoot().empty() && !p.is_absolute()) ? (Paths::AssetRoot() / p) : p;
		}

		bool SolveLinearSystemDouble(size_t n, size_t rhsCols, std::vector<double>& a, const std::vector<double>& b, std::vector<double>& x)
		{
			if (n == 0 || rhsCols == 0)
				return false;
			std::vector<double> aug(n * (n + rhsCols), 0.0);
			const size_t stride = n + rhsCols;
			for (size_t r = 0; r < n; ++r)
			{
				for (size_t c = 0; c < n; ++c)
					aug[r * stride + c] = a[r * n + c];
				for (size_t k = 0; k < rhsCols; ++k)
					aug[r * stride + n + k] = b[r * rhsCols + k];
			}

			for (size_t col = 0; col < n; ++col)
			{
				size_t pivot = col;
				double maxAbs = std::abs(aug[col * stride + col]);
				for (size_t r = col + 1; r < n; ++r)
				{
					const double v = std::abs(aug[r * stride + col]);
					if (v > maxAbs)
					{
						maxAbs = v;
						pivot = r;
					}
				}
				if (maxAbs < 1e-12)
					return false;
				if (pivot != col)
				{
					for (size_t c = col; c < stride; ++c)
						std::swap(aug[col * stride + c], aug[pivot * stride + c]);
				}
				const double invDiag = 1.0 / aug[col * stride + col];
				for (size_t c = col; c < stride; ++c)
					aug[col * stride + c] *= invDiag;

				for (size_t r = 0; r < n; ++r)
				{
					if (r == col)
						continue;
					const double factor = aug[r * stride + col];
					if (std::abs(factor) < 1e-16)
						continue;
					for (size_t c = col; c < stride; ++c)
						aug[r * stride + c] -= factor * aug[col * stride + c];
				}
			}

			x.assign(n * rhsCols, 0.0);
			for (size_t r = 0; r < n; ++r)
				for (size_t k = 0; k < rhsCols; ++k)
					x[r * rhsCols + k] = aug[r * stride + n + k];
			return true;
		}

		struct PsdCacheKey
		{
			std::string ResolvedPath;
			uint8_t KernelType = 0;
			uint32_t SigmaMilliDeg = 35000u;

			bool operator==(const PsdCacheKey& other) const
			{
				return KernelType == other.KernelType
					&& SigmaMilliDeg == other.SigmaMilliDeg
					&& ResolvedPath == other.ResolvedPath;
			}
		};

		struct PsdCacheKeyHash
		{
			size_t operator()(const PsdCacheKey& key) const noexcept
			{
				size_t h = std::hash<std::string>{}(key.ResolvedPath);
				h ^= std::hash<uint8_t>{}(key.KernelType) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<uint32_t>{}(key.SigmaMilliDeg) + 0x9e3779b9u + (h << 6) + (h >> 2);
				return h;
			}
		};

		struct CachedPsdEntry
		{
			PoseSpaceDeformerData Data;
			PoseSpaceDeformerSolver Solver;
			std::filesystem::file_time_type LastWriteTime {};
			std::chrono::steady_clock::time_point LastStatCheck {};
			bool HasTimestamp = false;
			bool Valid = false;
		};

		std::unordered_map<std::string, std::string>& ResolvedPsdPathCache()
		{
			static std::unordered_map<std::string, std::string> s_PathCache;
			return s_PathCache;
		}

		struct PsdEntityState
		{
			std::vector<float> SmoothedSlots;
		};

		std::unordered_map<PsdCacheKey, CachedPsdEntry, PsdCacheKeyHash>& PsdCache()
		{
			static std::unordered_map<PsdCacheKey, CachedPsdEntry, PsdCacheKeyHash> s_Cache;
			return s_Cache;
		}

		std::unordered_map<uint32_t, PsdEntityState>& EntityStates()
		{
			static std::unordered_map<uint32_t, PsdEntityState> s_States;
			return s_States;
		}

		std::unordered_set<std::string>& WarnedPsdKeys()
		{
			static std::unordered_set<std::string> s_Warned;
			return s_Warned;
		}

		void WarnOncePsd(const std::string& key, const std::string& message)
		{
			if (WarnedPsdKeys().insert(key).second)
				WLD_CORE_WARN("{0}", message);
		}

		int32_t FindNodeByName(const Asset::WModelData& model, const std::string& name)
		{
			if (name.empty())
				return -1;
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (model.Nodes[i].Name == name)
					return static_cast<int32_t>(i);
			}
			auto toLower = [](const std::string& s)
			{
				std::string r = s;
				for (char& c : r)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return r;
			};
			const std::string needle = toLower(name);
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (toLower(model.Nodes[i].Name) == needle)
					return static_cast<int32_t>(i);
			}
			return -1;
		}

		glm::quat ExtractNodeLocalRotation(const Asset::WModelData& model, const std::vector<glm::mat4>* boneModelMats, int32_t nodeIdx)
		{
			if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= model.Nodes.size())
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			if (!boneModelMats || static_cast<size_t>(nodeIdx) >= boneModelMats->size())
				return SafeNormalizeQuat(model.Nodes[static_cast<size_t>(nodeIdx)].Rotation);

			const glm::mat4& worldMat = (*boneModelMats)[static_cast<size_t>(nodeIdx)];
			const int32_t parentIdx = model.Nodes[static_cast<size_t>(nodeIdx)].Parent;
			if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < boneModelMats->size())
			{
				const glm::quat parentRot = ExtractRotation((*boneModelMats)[static_cast<size_t>(parentIdx)]);
				const glm::quat childRot = ExtractRotation(worldMat);
				return SafeNormalizeQuat(glm::inverse(parentRot) * childRot);
			}
			return ExtractRotation(worldMat);
		}
	}

	std::string PoseSpaceDeformerIO::SerializeToString(const PoseSpaceDeformerData& data)
	{
		YAML::Emitter out;
		out << YAML::BeginMap;
		out << YAML::Key << "FormatVersion" << YAML::Value << 1;
		const AssetId id = data.Identity.IsValid() ? data.Identity : GenerateAssetId();
		out << YAML::Key << "AssetId" << YAML::Value << FormatAssetId(id);
		out << YAML::Key << "Name" << YAML::Value << data.Name;
		out << YAML::Key << "SkeletonPath" << YAML::Value << data.SkeletonPath;
		out << YAML::Key << "Kernel" << YAML::Value << (data.Kernel == RbfKernelKind::ThinPlate ? "ThinPlate" : "Gaussian");
		out << YAML::Key << "SigmaDeg" << YAML::Value << data.SigmaDeg;
		out << YAML::Key << "Regularization" << YAML::Value << data.Regularization;

		out << YAML::Key << "DriverBones" << YAML::Value << YAML::BeginSeq;
		for (const auto& b : data.DriverBones)
			out << b;
		out << YAML::EndSeq;

		out << YAML::Key << "TargetMorphNames" << YAML::Value << YAML::BeginSeq;
		for (const auto& m : data.TargetMorphNames)
			out << m;
		out << YAML::EndSeq;

		out << YAML::Key << "TargetMorphSlots" << YAML::Value << YAML::Flow << YAML::BeginSeq;
		for (uint8_t s : data.TargetMorphSlots)
			out << static_cast<int>(s);
		out << YAML::EndSeq;

		out << YAML::Key << "Samples" << YAML::Value << YAML::BeginSeq;
		for (const auto& sample : data.Samples)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "Name" << YAML::Value << sample.Name;
			out << YAML::Key << "DriverLocalRotations" << YAML::Value << YAML::BeginSeq;
			for (const glm::quat& q : sample.DriverLocalRotations)
			{
				out << YAML::Flow << YAML::BeginSeq << q.w << q.x << q.y << q.z << YAML::EndSeq;
			}
			out << YAML::EndSeq;
			out << YAML::Key << "MorphWeights" << YAML::Value << YAML::Flow << YAML::BeginSeq;
			for (float w : sample.MorphWeights)
				out << w;
			out << YAML::EndSeq;
			out << YAML::EndMap;
		}
		out << YAML::EndSeq;
		out << YAML::EndMap;
		return std::string(out.c_str()) + "\n";
	}

	bool PoseSpaceDeformerIO::ParseFromString(const std::string& text, PoseSpaceDeformerData& out, std::string* error)
	{
		try
		{
			const YAML::Node root = YAML::Load(text);
			if (!root || !root.IsMap())
			{
				if (error) *error = "Invalid .wpsd YAML root";
				return false;
			}
			out = PoseSpaceDeformerData{};
			if (const auto idNode = root["AssetId"])
			{
				const std::string rawStr = idNode.as<std::string>("");
				if (!rawStr.empty() && !ParseAssetId(rawStr, &out.Identity))
					out.Identity = AssetId{ std::strtoull(rawStr.c_str(), nullptr, 0) };
			}
			if (!out.Identity.IsValid())
				out.Identity = GenerateAssetId();

			if (const auto n = root["Name"]) out.Name = n.as<std::string>(out.Name);
			if (const auto s = root["SkeletonPath"]) out.SkeletonPath = s.as<std::string>(out.SkeletonPath);
			if (const auto k = root["Kernel"])
			{
				const std::string ks = k.as<std::string>("Gaussian");
				out.Kernel = (ks == "ThinPlate" || ks == "1") ? RbfKernelKind::ThinPlate : RbfKernelKind::Gaussian;
			}
			if (const auto sig = root["SigmaDeg"]) out.SigmaDeg = std::clamp(sig.as<float>(35.0f), 1.0f, 180.0f);
			if (const auto reg = root["Regularization"]) out.Regularization = std::clamp(reg.as<float>(1e-4f), 0.0f, 0.1f);

			if (const auto dbs = root["DriverBones"]; dbs && dbs.IsSequence())
			{
				for (const auto& item : dbs)
					out.DriverBones.push_back(item.as<std::string>(""));
			}
			if (const auto tmn = root["TargetMorphNames"]; tmn && tmn.IsSequence())
			{
				for (const auto& item : tmn)
					out.TargetMorphNames.push_back(item.as<std::string>(""));
			}
			if (const auto tms = root["TargetMorphSlots"]; tms && tms.IsSequence())
			{
				for (const auto& item : tms)
					out.TargetMorphSlots.push_back(static_cast<uint8_t>(std::clamp(item.as<int>(0), 0, 63)));
			}
			if (const auto samples = root["Samples"]; samples && samples.IsSequence())
			{
				for (const auto& sn : samples)
				{
					PsdPoseSample samp;
					if (const auto nm = sn["Name"]) samp.Name = nm.as<std::string>("");
					if (const auto rots = sn["DriverLocalRotations"]; rots && rots.IsSequence())
					{
						for (const auto& rn : rots)
						{
							if (rn.IsSequence() && rn.size() == 4)
							{
								samp.DriverLocalRotations.push_back(SafeNormalizeQuat(glm::quat(
									rn[0].as<float>(1.0f), rn[1].as<float>(0.0f),
									rn[2].as<float>(0.0f), rn[3].as<float>(0.0f))));
							}
						}
					}
					if (const auto ws = sn["MorphWeights"]; ws && ws.IsSequence())
					{
						for (const auto& wn : ws)
							samp.MorphWeights.push_back(wn.as<float>(0.0f));
					}
					out.Samples.push_back(std::move(samp));
				}
			}
			return true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}

	bool PoseSpaceDeformerIO::ReadFile(const std::string& path, PoseSpaceDeformerData& out, std::string* error)
	{
		const std::filesystem::path phys = ResolvePsdPath(path);
		std::ifstream in(phys, std::ios::binary);
		if (!in.is_open())
		{
			if (error) *error = "Cannot open .wpsd file: " + phys.string();
			return false;
		}
		std::ostringstream ss;
		ss << in.rdbuf();
		return ParseFromString(ss.str(), out, error);
	}

	bool PoseSpaceDeformerIO::WriteFile(const std::string& path, const PoseSpaceDeformerData& data, std::string* error)
	{
		const std::filesystem::path phys = ResolvePsdPath(path);
		std::error_code ec;
		if (phys.has_parent_path())
			std::filesystem::create_directories(phys.parent_path(), ec);
		std::ofstream out(phys, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
		{
			if (error) *error = "Cannot write .wpsd file: " + phys.string();
			return false;
		}
		const std::string text = SerializeToString(data);
		out.write(text.data(), static_cast<std::streamsize>(text.size()));
		return static_cast<bool>(out);
	}

	float PoseSpaceDeformerSolver::GeodesicAngleDeg(const glm::quat& a, const glm::quat& b)
	{
		const glm::quat na = SafeNormalizeQuat(a);
		const glm::quat nb = SafeNormalizeQuat(b);
		const float absDot = std::clamp(std::abs(glm::dot(na, nb)), 0.0f, 1.0f);
		return glm::degrees(2.0f * std::acos(absDot));
	}

	float PoseSpaceDeformerSolver::KernelValue(float distDeg) const
	{
		const float sigma = std::max(m_Data.SigmaDeg, 1.0f);
		const float u = distDeg / sigma;
		if (m_Data.Kernel == RbfKernelKind::ThinPlate)
		{
			// Smooth positive-definite inverse-multiquadric / rational biharmonic decay:
			// strictly bounded in (0, 1], C-infinity smooth, zero polynomial overshoot.
			return 1.0f / std::sqrt(1.0f + u * u);
		}
		return std::exp(-0.5f * u * u);
	}

	bool PoseSpaceDeformerSolver::Build(const PoseSpaceDeformerData& data)
	{
		m_Built = false;
		m_Data = data;
		m_SolvedWeights.clear();
		m_OutputCount = 0;

		const size_t n = m_Data.Samples.size();
		if (n == 0)
			return false;

		size_t outDim = std::max(m_Data.TargetMorphNames.size(), m_Data.TargetMorphSlots.size());
		for (const auto& s : m_Data.Samples)
			outDim = std::max(outDim, s.MorphWeights.size());
		if (outDim == 0)
			return false;
		m_OutputCount = outDim;

		const size_t driverCount = std::max<size_t>(1, m_Data.DriverBones.size());
		auto poseDistance = [&](const std::vector<glm::quat>& qa, const std::vector<glm::quat>& qb) -> float
		{
			const size_t count = std::max({ size_t(1), std::min(qa.size(), qb.size()), driverCount });
			const size_t usable = std::min(qa.size(), qb.size());
			if (usable == 0)
				return 0.0f;
			double sumSq = 0.0;
			for (size_t i = 0; i < usable; ++i)
			{
				const double ang = static_cast<double>(GeodesicAngleDeg(qa[i], qb[i]));
				sumSq += ang * ang;
			}
			(void)count;
			return static_cast<float>(std::sqrt(sumSq / static_cast<double>(usable)));
		};

		// Exact interpolation at sample poses uses tiny Tikhonov nugget (<= 1e-7) first,
		// retrying with user regularization only if duplicate sample poses make Phi singular.
		const double primaryReg = std::min(static_cast<double>(std::max(0.0f, m_Data.Regularization)), 1e-7);
		const double fallbackReg = std::max(static_cast<double>(m_Data.Regularization), 1e-5);

		std::vector<double> rhs(n * outDim, 0.0);
		for (size_t i = 0; i < n; ++i)
		{
			for (size_t k = 0; k < outDim; ++k)
			{
				rhs[i * outDim + k] = (k < m_Data.Samples[i].MorphWeights.size())
					? static_cast<double>(m_Data.Samples[i].MorphWeights[k])
					: 0.0;
			}
		}

		auto tryBuildWithReg = [&](double lambda, std::vector<double>& solvedOut) -> bool
		{
			std::vector<double> phi(n * n, 0.0);
			for (size_t i = 0; i < n; ++i)
			{
				for (size_t j = 0; j < n; ++j)
				{
					const float dist = (i == j) ? 0.0f
						: poseDistance(m_Data.Samples[i].DriverLocalRotations, m_Data.Samples[j].DriverLocalRotations);
					phi[i * n + j] = static_cast<double>(KernelValue(dist));
				}
				phi[i * n + i] += lambda;
			}
			return SolveLinearSystemDouble(n, outDim, phi, rhs, solvedOut);
		};

		std::vector<double> solvedDouble;
		if (!tryBuildWithReg(primaryReg, solvedDouble))
		{
			if (!tryBuildWithReg(fallbackReg, solvedDouble))
				return false;
		}

		m_SolvedWeights.resize(solvedDouble.size());
		for (size_t i = 0; i < solvedDouble.size(); ++i)
			m_SolvedWeights[i] = static_cast<float>(solvedDouble[i]);

		m_Built = true;
		return true;
	}

	void PoseSpaceDeformerSolver::Evaluate(const std::vector<glm::quat>& currentDriverRotations, std::vector<float>& outMorphWeights) const
	{
		outMorphWeights.assign(m_OutputCount, 0.0f);
		if (!m_Built || m_OutputCount == 0 || m_Data.Samples.empty())
			return;

		const size_t n = m_Data.Samples.size();
		for (size_t i = 0; i < n; ++i)
		{
			const auto& sampleRots = m_Data.Samples[i].DriverLocalRotations;
			const size_t usable = std::min(currentDriverRotations.size(), sampleRots.size());
			float dist = 0.0f;
			if (usable > 0)
			{
				double sumSq = 0.0;
				for (size_t d = 0; d < usable; ++d)
				{
					const double ang = static_cast<double>(GeodesicAngleDeg(currentDriverRotations[d], sampleRots[d]));
					sumSq += ang * ang;
				}
				dist = static_cast<float>(std::sqrt(sumSq / static_cast<double>(usable)));
			}
			const float phi = KernelValue(dist);
			for (size_t k = 0; k < m_OutputCount; ++k)
				outMorphWeights[k] += phi * m_SolvedWeights[i * m_OutputCount + k];
		}

		for (float& w : outMorphWeights)
		{
			if (!std::isfinite(w))
				w = 0.0f;
			else
				w = std::clamp(w, 0.0f, 2.0f);
		}
	}

	void PoseSpaceDeformerSystem::Update(Scene& scene, float deltaSeconds)
	{
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);

		for (const entt::entity entity : registry.view<PoseSpaceDeformerComponent>())
		{
			auto& psd = const_cast<PoseSpaceDeformerComponent&>(registry.get<PoseSpaceDeformerComponent>(entity));
			if (psd.Enabled == 0)
			{
				psd.MaxCorrectiveWeight = 0.0f;
				psd.ActivePoseCount = 0;
				EntityStates().erase(static_cast<uint32_t>(entity));
				continue;
			}
			const bool editorPoseOverride = AnimationSystem::HasEditorPoseOverride(entity);
			if (const auto* uro = registry.try_get<AnimOptimizationComponent>(entity);
				uro && uro->Enabled != 0 && uro->SecondaryActive == 0 && !editorPoseOverride)
			{
				continue;
			}

			Ref<Mesh> mesh;
			const Asset::WModelData* modelPtr = nullptr;
			if (const auto* sk = registry.try_get<SkinnedMeshRendererComponent>(entity); sk && sk->Mesh.HasPath())
			{
				std::string err;
				mesh = Mesh::LoadWModel(sk->Mesh.Path, &err);
				if (mesh)
					modelPtr = mesh->GetSkinSourceData();
			}
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity); mr && mr->Mesh.HasPath())
			{
				std::string err;
				mesh = Mesh::LoadWModel(mr->Mesh.Path, &err);
				if (mesh)
					modelPtr = mesh->GetSkinSourceData();
			}

			const std::vector<glm::mat4>* boneMats = AnimationSystem::GetBoneModelMatrices(entity);
			const float globalWeight = std::clamp(psd.Weight, 0.0f, 2.0f);
			float peakWeight = 0.0f;
			const uint32_t morphCount = mesh
				? std::min(mesh->GetMorphTargetCount(), Asset::WModelIO::kMaxMorphTargets)
				: 0u;

			std::vector<std::pair<uint32_t, float>> slotTargets;
			if (psd.PsdAsset.HasPath())
			{
				const std::string logicalPath(StringPool::Get().PathOf(psd.PsdAsset.Path));
				auto& pathCache = ResolvedPsdPathCache();
				auto pathIt = pathCache.find(logicalPath);
				std::filesystem::path physPath;
				std::string resolvedKeyPath;
				if (pathIt != pathCache.end())
				{
					resolvedKeyPath = pathIt->second;
					physPath = resolvedKeyPath;
				}
				else
				{
					physPath = ResolvePsdPath(logicalPath);
					resolvedKeyPath = physPath.lexically_normal().generic_string();
					pathCache.emplace(logicalPath, resolvedKeyPath);
				}
				const uint8_t desiredKernelType = (psd.KernelType == 1) ? 1u : 0u;
				const float clampedSigma = std::isfinite(psd.KernelSigmaDeg)
					? std::clamp(psd.KernelSigmaDeg, 5.0f, 180.0f)
					: 35.0f;
				const uint32_t sigmaMilli = static_cast<uint32_t>(std::lround(clampedSigma * 1000.0f));
				const PsdCacheKey cacheKey { resolvedKeyPath, desiredKernelType, sigmaMilli };

				auto& cache = PsdCache();
				auto it = cache.find(cacheKey);
				const auto now = std::chrono::steady_clock::now();
				bool needsReload = (it == cache.end());
				std::filesystem::file_time_type diskMtime {};
				bool hasMtime = false;
				if (needsReload || (now - it->second.LastStatCheck) >= std::chrono::milliseconds(250))
				{
					std::error_code mtimeEc;
					const bool fileExists = std::filesystem::is_regular_file(physPath, mtimeEc);
					if (fileExists && !mtimeEc)
					{
						diskMtime = std::filesystem::last_write_time(physPath, mtimeEc);
						hasMtime = !mtimeEc;
					}
					if (it != cache.end())
					{
						it->second.LastStatCheck = now;
						if (hasMtime && (!it->second.HasTimestamp || it->second.LastWriteTime != diskMtime))
							needsReload = true;
					}
				}
				if (needsReload)
				{
					CachedPsdEntry entry;
					std::string err;
					if (PoseSpaceDeformerIO::ReadFile(physPath.string(), entry.Data, &err))
					{
						entry.Data.SigmaDeg = clampedSigma;
						entry.Data.Kernel = (desiredKernelType == 1u) ? RbfKernelKind::ThinPlate : RbfKernelKind::Gaussian;
						entry.Valid = entry.Solver.Build(entry.Data);
					}
					else
					{
						WarnOncePsd("psd-read:" + resolvedKeyPath,
							"PoseSpaceDeformer: failed to read '" + resolvedKeyPath + "': " + err);
					}
					entry.LastWriteTime = diskMtime;
					entry.LastStatCheck = now;
					entry.HasTimestamp = hasMtime;
					if (it == cache.end())
						it = cache.emplace(cacheKey, std::move(entry)).first;
					else
						it->second = std::move(entry);
				}

				if (it->second.Valid && modelPtr)
				{
					const auto& psdData = it->second.Data;
					psd.ActivePoseCount = static_cast<uint8_t>(std::min<size_t>(255u, psdData.Samples.size()));
					std::vector<glm::quat> curRots;
					curRots.reserve(psdData.DriverBones.size());
					for (const std::string& bName : psdData.DriverBones)
					{
						const int32_t nodeIdx = FindNodeByName(*modelPtr, bName);
						curRots.push_back(ExtractNodeLocalRotation(*modelPtr, boneMats, nodeIdx));
					}
					std::vector<float> evalWeights;
					it->second.Solver.Evaluate(curRots, evalWeights);
					for (size_t k = 0; k < evalWeights.size(); ++k)
					{
						const std::string targetName = (k < psdData.TargetMorphNames.size())
							? psdData.TargetMorphNames[k]
							: std::string();
						if (!targetName.empty())
						{
							const int32_t foundIdx = mesh ? mesh->FindMorphTargetIndex(targetName) : -1;
							if (foundIdx < 0 || static_cast<uint32_t>(foundIdx) >= morphCount)
							{
								WarnOncePsd("psd-morph-name:" + resolvedKeyPath + ":" + targetName,
									"PoseSpaceDeformer: target morph '" + targetName + "' not found on mesh (count="
										+ std::to_string(morphCount) + "), skipping");
								continue;
							}
							slotTargets.push_back({ static_cast<uint32_t>(foundIdx), evalWeights[k] * globalWeight });
						}
						else
						{
							const uint32_t fallbackSlot = (k < psdData.TargetMorphSlots.size())
								? static_cast<uint32_t>(psdData.TargetMorphSlots[k])
								: static_cast<uint32_t>(k);
							if (fallbackSlot >= morphCount)
							{
								WarnOncePsd("psd-morph-slot:" + resolvedKeyPath + ":" + std::to_string(fallbackSlot),
									"PoseSpaceDeformer: fallback morph slot " + std::to_string(fallbackSlot)
										+ " out of range (count=" + std::to_string(morphCount) + "), skipping");
								continue;
							}
							slotTargets.push_back({ fallbackSlot, evalWeights[k] * globalWeight });
						}
					}
				}
				else if (!it->second.Valid)
				{
					psd.ActivePoseCount = 0;
				}
			}
			else if (modelPtr)
			{
				// Procedural joint-swing RBF fallback only when no .wpsd asset is assigned
				psd.ActivePoseCount = 2;
				const float sigma = std::clamp(psd.KernelSigmaDeg, 5.0f, 180.0f);
				auto evalProceduralDriver = [&](NameId boneId, const char* fallbackBoneName, uint8_t morphSlot)
				{
					const uint32_t slotIdx = static_cast<uint32_t>(morphSlot);
					if (slotIdx >= morphCount)
					{
						WarnOncePsd("psd-proc-slot:" + std::to_string(static_cast<uint32_t>(entity)) + ":" + std::to_string(slotIdx),
							"PoseSpaceDeformer: procedural morph slot " + std::to_string(slotIdx)
								+ " out of range (count=" + std::to_string(morphCount) + "), skipping");
						return;
					}
					std::string bName = boneId.IsValid() ? StringPool::Get().NameOf(boneId) : std::string();
					int32_t nodeIdx = FindNodeByName(*modelPtr, bName);
					if (nodeIdx < 0 && fallbackBoneName)
						nodeIdx = FindNodeByName(*modelPtr, fallbackBoneName);
					if (nodeIdx < 0)
						return;
					const glm::quat bindRot = SafeNormalizeQuat(modelPtr->Nodes[static_cast<size_t>(nodeIdx)].Rotation);
					const glm::quat curRot = ExtractNodeLocalRotation(*modelPtr, boneMats, nodeIdx);
					const float swingDeg = PoseSpaceDeformerSolver::GeodesicAngleDeg(curRot, bindRot);
					// Smooth RBF activation peaking near 90 deg swing
					const float distFromPeak = std::max(0.0f, 90.0f - swingDeg);
					const float u = distFromPeak / sigma;
					const float rawW = (psd.KernelType == 1)
						? (1.0f / std::sqrt(1.0f + u * u))
						: std::exp(-0.5f * u * u);
					const float restGate = std::clamp(swingDeg / std::max(sigma * 0.5f, 5.0f), 0.0f, 1.0f);
					slotTargets.push_back({ slotIdx, rawW * restGate * globalWeight });
				};
				evalProceduralDriver(psd.DriverBone0, "UpperArm.L", psd.TargetMorphSlot0);
				evalProceduralDriver(psd.DriverBone1, "UpperArm.R", psd.TargetMorphSlot1);
			}

			if (!slotTargets.empty())
			{
				auto& state = EntityStates()[static_cast<uint32_t>(entity)];
				const float alpha = (psd.SmoothSpeed > 0.0f && dt > 0.0f)
					? (1.0f - std::exp(-psd.SmoothSpeed * dt))
					: 1.0f;

				for (const auto& [targetIdx, targetW] : slotTargets)
				{
					if (targetIdx >= morphCount || targetIdx >= Asset::WModelIO::kMaxMorphTargets)
						continue;
					if (state.SmoothedSlots.size() <= targetIdx)
						state.SmoothedSlots.resize(targetIdx + 1u, 0.0f);
					const float prev = state.SmoothedSlots[targetIdx];
					const float cur = prev + (targetW - prev) * alpha;
					state.SmoothedSlots[targetIdx] = cur;
					peakWeight = std::max(peakWeight, cur);
					const float baseW = AnimationSystem::GetBaseMorphWeight(entity, targetIdx);
					AnimationSystem::SetMorphWeight(entity, targetIdx, baseW + cur);
				}
			}

			psd.MaxCorrectiveWeight = peakWeight;
		}
	}

	void PoseSpaceDeformerSystem::ClearCache()
	{
		PsdCache().clear();
		ResolvedPsdPathCache().clear();
		EntityStates().clear();
		WarnedPsdKeys().clear();
	}
}
