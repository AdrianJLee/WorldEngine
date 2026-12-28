#include "wldpch.h"
#include "AiControl/UiArtJobs.h"

namespace World
{
	void UiArtJobs::RegisterCommands(const Register& add)
	{
		using Effect = Ai::CommandEffect;
		const auto history = R"({"type":"object","properties":{"path":{"type":"string"},"revision":{"type":"string"},"documentKey":{"type":"string"},"save":{"type":"boolean"}},"required":["path","revision","documentKey"]})";
		add("ui.authoring.undo", "Undo one shared UI draft edit at the current snapshot revision. Saving is opt-in.", Effect::Write, history);
		add("ui.authoring.redo", "Redo one shared UI draft edit at the current snapshot revision. Saving is opt-in.", Effect::Write, history);
		add("ui.authoring.propose", "Merge an edited .wui layout against the snapshot revision. Uses the same undo and conflict handling as the designer. Optional save.",
			Effect::Write, R"({"type":"object","properties":{"path":{"type":"string"},"revision":{"type":"string"},"documentKey":{"type":"string"},"content":{"type":"string"},"save":{"type":"boolean"}},"required":["path","revision","documentKey","content"]})");
		add("ui.authoring.snapshot", "Read the shared UI draft and stable selection. Layout paths are relative to assets/.",
			Effect::Read, R"({"type":"object","properties":{"path":{"type":"string"},"nodeKeys":{"type":"array","items":{"type":"string"}}}})");
		add("ui.art.status", "Inspect the status of an external UI image submission.",
			Effect::Read, R"({"type":"object","properties":{"jobId":{"type":"string"}}})");
		add("ui.authoring.save", "Save a reviewed draft only if its document key and revision still match.",
			Effect::Write, R"({"type":"object","properties":{"path":{"type":"string"},"revision":{"type":"string"},"documentKey":{"type":"string"}},"required":["path","revision","documentKey"]})");
		add("ui.art.request", "Reserve an external PNG or JPEG delivery for the selection or page background. No network requests.",
			Effect::Write, R"({"type":"object","properties":{"path":{"type":"string"},"scope":{"type":"string","enum":["selection","page"]},"provider":{"type":"string","enum":["external"]},"nodeKeys":{"type":"array","items":{"type":"string"}},"requestId":{"type":"string"},"timeoutMs":{"type":"integer","minimum":100,"maximum":1800000},"revision":{"type":"string"},"documentKey":{"type":"string"}},"required":["scope"]})");
		add("ui.art.submit", "Submit a PNG/JPEG under project assets for an external job. Optional sprites are named atlas regions in pixels.",
			Effect::Write, R"({"type":"object","properties":{"jobId":{"type":"string"},"image":{"type":"string"},"sprites":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"x":{"type":"integer"},"y":{"type":"integer"},"width":{"type":"integer"},"height":{"type":"integer"}},"required":["name","x","y","width","height"]}}},"required":["jobId","image"]})");
		add("ui.art.preview", "Inspect the original targets, candidate, image metadata and preview path without changing the source.",
			Effect::Read, R"({"type":"object","properties":{"jobId":{"type":"string"}},"required":["jobId"]})");
		add("ui.art.apply", "Merge the preview into its original UI session. Save separately with ui.authoring.save. Conflicts require a designer choice.",
			Effect::Write, R"({"type":"object","properties":{"jobId":{"type":"string"}},"required":["jobId"]})");
		add("ui.art.cancel", "Cancel a pending candidate. An applied or pending-merge proposal is never reverted implicitly.",
			Effect::Write, R"({"type":"object","properties":{"jobId":{"type":"string"}},"required":["jobId"]})");
	}
}
