#include <functional>
#pragma once

#include "World/Core/Export.h"
#include "World/Level/AI/EQS/EQSTypes.h"
#include "World/Level/AI/EQS/EQSContext.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>

namespace World::EQS
{
	class WLD_API IEQSTest
	{
	public:
		virtual ~IEQSTest() = default;
		virtual std::string GetName() const = 0;

		std::shared_ptr<IEQSContext> Context;
		TestPurpose Purpose { TestPurpose::FilterAndScore };
		ScoringCurve Curve { ScoringCurve::Linear };
		float Weight { 1.0f };
		float FilterMin { 0.0f };
		float FilterMax { 1000.0f };
		float IdealValue { 8.0f };
		float GaussianSigma { 1.25f };

		float NormalizeScore(float rawValue) const;
		virtual void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) = 0;
	};

	class WLD_API EQSTestRegistry
	{
	public:
		static EQSTestRegistry& Get();
		void Register(const std::string& name, std::shared_ptr<IEQSTest> test);
		std::shared_ptr<IEQSTest> Find(const std::string& name) const;

		template<typename T, typename... Args>
		void RegisterTest(const std::string& name, Args&&... args)
		{
			Register(name, std::make_shared<T>(std::forward<Args>(args)...));
		}

	private:
		EQSTestRegistry();
		std::unordered_map<std::string, std::shared_ptr<IEQSTest>> m_Tests;
	};

	// 1. EQSTest_Distance
	class WLD_API EQSTest_Distance : public IEQSTest
	{
	public:
		bool Use2DDistance { true };
		EQSTest_Distance();
		std::string GetName() const override { return "Test_Distance"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Trace : public IEQSTest
	{
	public:
		bool InvertOcclusion { false };
		EQSTest_Trace();
		std::string GetName() const override { return "Test_Trace"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Dot : public IEQSTest
	{
	public:
		bool PeakAtPerpendicular { true };
		EQSTest_Dot();
		std::string GetName() const override { return "Test_Dot"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Overlap : public IEQSTest
	{
	public:
		float ExpandRadius { 0.15f };
		EQSTest_Overlap();
		std::string GetName() const override { return "Test_Overlap"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Height : public IEQSTest
	{
	public:
		EQSTest_Height();
		std::string GetName() const override { return "Test_Height"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_WallProximity : public IEQSTest
	{
	public:
		bool RequireOcclusion { true };
		EQSTest_WallProximity();
		std::string GetName() const override { return "Test_WallProximity"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_FriendlyPenalty : public IEQSTest
	{
	public:
		float AvoidanceRadius { 3.0f };
		EQSTest_FriendlyPenalty();
		std::string GetName() const override { return "Test_FriendlyPenalty"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_CoverReservation : public IEQSTest
	{
	public:
		float ReservationRadius { 1.5f };
		EQSTest_CoverReservation();
		std::string GetName() const override { return "Test_CoverReservation"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Scripted : public IEQSTest
	{
	public:
		std::string ScriptPath;
		std::function<std::pair<float, bool>(const glm::vec3& candPos, const EQSQueryContext& ctx)> CustomEvaluator;

		EQSTest_Scripted();
		explicit EQSTest_Scripted(const std::string& scriptPath);
		explicit EQSTest_Scripted(std::function<std::pair<float, bool>(const glm::vec3&, const EQSQueryContext&)> evaluator);

		std::string GetName() const override { return "Test_Scripted"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_Pathfinding : public IEQSTest
	{
	public:
		float MaxPathLength { 50.0f };
		bool RequireReachable { true };
		EQSTest_Pathfinding();
		std::string GetName() const override { return "Test_Pathfinding"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};

	class WLD_API EQSTest_FieldOfView : public IEQSTest
	{
	public:
		float FovAngleDegrees { 90.0f };
		bool InvertFOV { true };
		EQSTest_FieldOfView();
		std::string GetName() const override { return "Test_FieldOfView"; }
		void RunTest(const EQSQueryContext& ctx, std::vector<EQSCandidateItem>& inOutItems) override;
	};
}
