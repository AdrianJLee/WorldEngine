#pragma once

namespace World::AnimGraphSampling
{
	// Internal to WorldRuntime. Explicit graph reloads also invalidate the
	// clip and skeleton data used by graph evaluation on each sampling thread.
	void Invalidate();
}
