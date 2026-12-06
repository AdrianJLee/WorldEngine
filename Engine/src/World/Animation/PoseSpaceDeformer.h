#pragma once

#include "World/Animation/AnimGraph.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/AssetId.h"
#include "World/Core/Export.h"

#include <entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	class Scene;

	enum class RbfKernelKind : uint8_t
	{
		Gaussian = 0,
		ThinPlate = 1,
	};

	struct PsdPoseSample
	{
		std::string Name;
		std::vector<glm::quat> DriverLocalRotations; // one per DriverBones entry
		std::vector<float> MorphWeights;             // one per TargetMorphNames/TargetMorphSlots entry
	};

	struct PoseSpaceDeformerData
	{
		AssetId Identity;
		std::string Name { "PoseSpaceDeformer" };
		std::string SkeletonPath { "engine/models/characters/mannequin.wskeleton" };
		RbfKernelKind Kernel = RbfKernelKind::Gaussian;
		float SigmaDeg = 35.0f;
		float Regularization = 1e-4f;
		std::vector<std::string> DriverBones;
		std::vector<std::string> TargetMorphNames;
		std::vector<uint8_t> TargetMorphSlots;
		std::vector<PsdPoseSample> Samples;
	};

	class WLD_API PoseSpaceDeformerIO
	{
	public:
		static bool ReadFile(const std::string& path, PoseSpaceDeformerData& out, std::string* error = nullptr);
		static bool WriteFile(const std::string& path, const PoseSpaceDeformerData& data, std::string* error = nullptr);
		static std::string SerializeToString(const PoseSpaceDeformerData& data);
		static bool ParseFromString(const std::string& text, PoseSpaceDeformerData& out, std::string* error = nullptr);
	};

	class WLD_API PoseSpaceDeformerSolver
	{
	public:
		bool Build(const PoseSpaceDeformerData& data);
		bool IsBuilt() const { return m_Built; }
		size_t GetSampleCount() const { return m_Data.Samples.size(); }
		size_t GetOutputCount() const { return m_OutputCount; }
		const PoseSpaceDeformerData& GetData() const { return m_Data; }

		void Evaluate(const std::vector<glm::quat>& currentDriverRotations, std::vector<float>& outMorphWeights) const;

		// Geodesic quaternion angular distance in degrees [0..180].
		static float GeodesicAngleDeg(const glm::quat& a, const glm::quat& b);

	private:
		float KernelValue(float distDeg) const;

		PoseSpaceDeformerData m_Data;
		size_t m_OutputCount = 0;
		// Flattened [sampleCount * outputCount] solved linear combination weights W = (Phi + lambda*I)^-1 * Y
		std::vector<float> m_SolvedWeights;
		bool m_Built = false;
	};

	class WLD_API PoseSpaceDeformerSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
		static void ClearCache();
	};
}