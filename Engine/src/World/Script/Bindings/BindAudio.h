#pragma once

#include "World/Core/Export.h"
#include <glm/vec3.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	struct AiStimulusRecord
	{
		glm::vec3 position { 0.0f };
		float radius { 0.0f };
		float loudness { 0.0f };
		std::string tag;
		double timestamp { 0.0 };
	};

	WLD_API bool RegisterAudioBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* AudioServiceBindings(std::size_t* count);

	WLD_API std::vector<AiStimulusRecord> GetRecentAiStimuli();
	WLD_API void ClearRecentAiStimuli();

	WLD_API void SetAudioParameter(const std::string& name, float value);
	WLD_API float GetAudioParameter(const std::string& name);
	WLD_API void SetVoiceAudioParameter(uint32_t voiceHandle, const std::string& name, float value);
	WLD_API float GetVoiceAudioParameter(uint32_t voiceHandle, const std::string& name);
	WLD_API void ClearAudioParameters();
}
