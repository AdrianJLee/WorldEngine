#pragma once

//

#include "World/Core/Export.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	inline constexpr const char* kUiCurveLinear = "Linear";
	inline constexpr const char* kUiCurveEaseInOut = "EaseInOut";

	using UiCurveFn = float (*)(float t);

	class WLD_API UiAnimator
	{
	public:
		static bool RegisterCurve(std::string_view name, UiCurveFn fn);
		static UiCurveFn FindCurve(std::string_view name);

		bool RegisterNode(std::string_view nodeId);
		bool HasNode(std::string_view nodeId) const;

		bool Tween(std::string_view nodeId, std::string_view property,
			float from, float to, float duration,
			std::string_view curve = kUiCurveLinear, std::string* error = nullptr);

		bool DefineState(std::string_view nodeId, std::string_view state, std::string_view property,
			float target, float duration,
			std::string_view curve = kUiCurveLinear, std::string* error = nullptr);
		bool SetState(std::string_view nodeId, std::string_view state, std::string* error = nullptr);
		std::string_view State(std::string_view nodeId) const;

		void Update(float dtSeconds);

		bool Current(std::string_view nodeId, std::string_view property, float& out, std::string* error = nullptr) const;
		bool CurrentText(std::string_view nodeId, std::string_view property, std::string& out, std::string* error = nullptr) const;
		bool IsAnimating(std::string_view nodeId, std::string_view property) const;

		std::size_t NodeCount() const { return m_Nodes.size(); }
		void Clear();

	private:
		struct Track
		{
			std::string Property;
			float From = 0.0f;
			float To = 0.0f;
			float Duration = 0.0f;
			float Elapsed = 0.0f;
			float Value = 0.0f;
			UiCurveFn Curve = nullptr;
			std::string CurveName;
			bool Active = false;
		};
		struct StateTarget
		{
			std::string State;
			std::string Property;
			float Target = 0.0f;
			float Duration = 0.0f;
			UiCurveFn Curve = nullptr;
			std::string CurveName;
		};
		struct Node
		{
			std::string Id;
			std::string State;
			std::vector<Track> Tracks;
			std::vector<StateTarget> StateTargets;
		};

		Node* FindNodeMut(std::string_view nodeId);
		const Node* FindNode(std::string_view nodeId) const;
		static Track* FindTrack(Node& node, std::string_view property);
		static const Track* FindTrack(const Node& node, std::string_view property);

		std::vector<Node> m_Nodes;
	};
}
