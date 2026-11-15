#pragma once

#include "World/Core/Export.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace World::Ai
{
	class CommandRegistry;
}

namespace World::Agent
{
	enum class WorkflowStage : uint8_t
	{
		Concept = 0,
		Feasibility,
		Prototype,
		VerticalSlice,
		Production,
		Beta,
		Launch,
		LiveOps,
		StageCount
	};

	WLD_API const char* WorkflowStageToString(WorkflowStage stage);
	WLD_API WorkflowStage StringToWorkflowStage(const std::string& str);

	enum class RoleRuntimeState : uint8_t
	{
		Active = 0,
		Dormant,
		Disabled
	};

	WLD_API const char* RoleRuntimeStateToString(RoleRuntimeState state);
	WLD_API RoleRuntimeState StringToRoleRuntimeState(const std::string& str);

	struct WLD_API SessionContext
	{
		std::string token;
		std::string roleId;
		std::string currentTaskId;
		std::string projectRoot;
		WorkflowStage activeStage = WorkflowStage::Concept;
		std::chrono::system_clock::time_point startTime;

		std::string ToJson() const;
	};

	struct WLD_API GateEvaluationResult
	{
		bool pass = true;
		uint32_t stage = 0;
		std::vector<std::string> blockers;
		std::vector<std::string> warnings;
		std::vector<std::string> satisfiedRequirements;

		std::string ToJson() const;
	};

	struct WLD_API EngineChangeRequest
	{
		std::string id;
		std::string title;
		std::string problem;
		std::string repro;
		std::string proposedApi;
		std::string workaround;
		bool blocking = false;

		std::string ToYaml() const;
		std::string ToJson() const;
	};

	class WLD_API IWorkflowPolicy
	{
	public:
		virtual ~IWorkflowPolicy() = default;

		virtual std::string GetPolicyName() const = 0;
		virtual bool CanRoleExecuteCommand(const std::string& roleId, WorkflowStage stage, const std::string& cmd) = 0;
		virtual bool CanRoleWritePath(const std::string& roleId, WorkflowStage stage, const std::string& relPath) = 0;
		virtual GateEvaluationResult EvaluateGate(WorkflowStage stage, const std::string& projectRoot) = 0;
		virtual std::vector<std::string> GetActiveRolesForStage(WorkflowStage stage) = 0;
	};

	class WLD_API MinimalWorkflowPolicy : public IWorkflowPolicy
	{
	public:
		std::string GetPolicyName() const override { return "MinimalFallbackPolicy"; }
		bool CanRoleExecuteCommand(const std::string& roleId, WorkflowStage stage, const std::string& cmd) override;
		bool CanRoleWritePath(const std::string& roleId, WorkflowStage stage, const std::string& relPath) override;
		GateEvaluationResult EvaluateGate(WorkflowStage stage, const std::string& projectRoot) override;
		std::vector<std::string> GetActiveRolesForStage(WorkflowStage stage) override;
	};

	class WLD_API WeAgentCore
	{
	public:
		static WeAgentCore& Get();

		WeAgentCore();
		~WeAgentCore() = default;

		void SetPolicy(std::shared_ptr<IWorkflowPolicy> policy);
		std::shared_ptr<IWorkflowPolicy> GetPolicy() const;
		void ResetToMinimalPolicy();

		void SetProjectRoot(const std::string& root);
		const std::string& GetProjectRoot() const { return m_ProjectRoot; }

		bool SaveState(const std::string& projectRoot = "") const;
		bool LoadState(const std::string& projectRoot = "");
		void AppendJournal(const std::string& sessionToken, const std::string& roleId, const std::string& action, const std::string& details, const std::string& projectRoot = "") const;
		void AppendDecision(const std::string& actor, const std::string& decisionTitle, const std::string& rationale, const std::string& projectRoot = "") const;

		std::string OpenSession(const std::string& roleId, const std::string& taskId = "", const std::string& projectRoot = "");
		bool CloseSession(const std::string& token);
		const SessionContext* GetSession(const std::string& token) const;
		std::vector<SessionContext> ListSessions() const;
		void SetActiveSessionToken(const std::string& token);
		std::string GetActiveSessionToken() const;

		void SetRoleState(const std::string& roleId, RoleRuntimeState state, const std::string& reason = "", const std::string& projectRoot = "");
		RoleRuntimeState GetRoleState(const std::string& roleId) const;
		std::map<std::string, RoleRuntimeState> GetAllRoleStates() const;
		std::string GenerateRoleActivationPlan(const std::string& genreArchetype, const std::string& projectRoot = "");

		WorkflowStage GetCurrentStage() const { return m_CurrentStage; }
		void SetCurrentStageDirect(WorkflowStage stage);
		bool AdvanceStage(const std::string& sessionToken, std::string& outError);
		bool RollbackToStage(const std::string& sessionToken, WorkflowStage targetStage, std::string& outError);

		GateEvaluationResult CheckGate(WorkflowStage stage, const std::string& projectRoot = "") const;
		void OverrideGateBlocker(const std::string& blockerPattern, const std::string& rationale, const std::string& projectRoot = "");
		bool IsBlockerOverridden(const std::string& blockerText) const;
		std::vector<std::string> GetOverriddenBlockers() const;

		std::string RequestEngineChange(const EngineChangeRequest& req, const std::string& projectRoot = "");
		std::vector<EngineChangeRequest> ListEngineRequests(const std::string& projectRoot = "") const;

		void ResetAll();

		static void RegisterCommands(World::Ai::CommandRegistry& reg);

	private:
		mutable std::recursive_mutex m_Mutex;
		std::string m_ProjectRoot;
		std::shared_ptr<IWorkflowPolicy> m_Policy;
		WorkflowStage m_CurrentStage = WorkflowStage::Concept;
		std::map<std::string, SessionContext> m_Sessions;
		std::string m_ActiveSessionToken;
		std::map<std::string, RoleRuntimeState> m_RoleStates;
		std::vector<std::string> m_OverriddenBlockers;
		uint64_t m_SessionCounter = 0;
		uint64_t m_RequestCounter = 0;
	};
}

