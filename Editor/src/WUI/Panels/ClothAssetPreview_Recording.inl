// Included in the private namespace of ClothAssetPreview.cpp.
// Frames own their simulation topology, including cut edges, cap UVs, retired
// particles, weights and contacts. No solver or component references escape.
struct Recording
{
	static constexpr size_t LiveIndex = std::numeric_limits<size_t>::max();
	static constexpr size_t MaxFrames = 360;
	static constexpr size_t MaxBytes = 64u << 20;
	struct Sample
	{
		std::shared_ptr<ClothFrame> Frame;
		double Seconds = 0;
		size_t Bytes = 0;
		float Peak = 0.f;
		bool Held = false;
	};
	std::deque<Sample> Frames;
	Sample Reference;
	size_t Bytes = 0, Cursor = LiveIndex;
	double Seconds = 0, Playhead = 0;
	Clock::time_point LastReplay {};
	bool Enabled = true, Playing = false, ShowA = false, Dragging = false, TooLarge = false;

	bool Live() const { return Cursor == LiveIndex && !ShowA; }

	static size_t Footprint(const ClothFrame& f)
	{
		const auto bytes = [](const auto& v) { return v.size() * sizeof(v[0]); };
		return sizeof(Sample) + sizeof(ClothFrame) + bytes(f.Positions) + bytes(f.PrevPositions) +
			bytes(f.Normals) + bytes(f.Tangents) + bytes(f.TexCoords) + bytes(f.Indices) + bytes(f.EdgeDamage) +
			bytes(f.Stress) + bytes(f.Contact) + bytes(f.Weights) + bytes(f.Capsules) + bytes(f.Resting) +
			f.MaterialPath.size() + f.Error.size();
	}

	static float PeakStress(const ClothFrame& frame)
	{
		float peak = 0.f;
		for (float stress : frame.Stress)
			if (std::isfinite(stress)) peak = std::max(peak, std::abs(stress));
		return peak;
	}

	// A pinned frame already in the ring keeps just one allocation. On eviction
	// its bytes stay charged until the user replaces or clears A.
	void Trim(size_t reserve)
	{
		while (!Frames.empty() && (Bytes + reserve > MaxBytes || (reserve && Frames.size() >= MaxFrames)))
		{
			if (Frames.front().Frame != Reference.Frame) Bytes -= Frames.front().Bytes;
			Frames.pop_front();
		}
	}

	void Record(const ClothFrame& f, float dt, bool held, bool force)
	{
		if (!Live() || !Enabled || !f.Error.empty() || f.Positions.empty()) return;
		Seconds += dt;
		if (!Frames.empty())
		{
			const auto& prev = Frames.back();
			const bool topology = prev.Frame->TopologyRevision != f.TopologyRevision;
			if (!topology && !force && prev.Held == held &&
				(prev.Frame->Revision == f.Revision || Seconds - prev.Seconds < 1.0 / 30.0)) return;
			// Paused edits can publish multiple distinct meshes at the same time.
			Seconds = std::max(Seconds, prev.Seconds + 1.0 / 240.0);
		}
		const size_t bytes = Footprint(f);
		TooLarge = bytes + Reference.Bytes > MaxBytes;
		if (TooLarge) return;
		Trim(bytes);
		Frames.push_back({std::make_shared<ClothFrame>(f), Seconds, bytes, PeakStress(f), held});
		Bytes += bytes;
	}

	void Pin(const ClothFrame& frame)
	{
		if (ShowA || frame.Positions.empty() || !frame.Error.empty()) return;
		const size_t bytes = Footprint(frame);
		if (bytes > MaxBytes) { TooLarge = true; return; }
		if (Reference.Frame && std::none_of(Frames.begin(), Frames.end(),
			[&](const Sample& s) { return s.Frame == Reference.Frame; })) Bytes -= Reference.Bytes;
		Reference = {};
		if (Cursor < Frames.size()) Reference = Frames[Cursor];
		else
		{
			// A paused live view can change quality, view LOD and timings
			// without advancing either the simulation or the mesh revision.
			// Pin the displayed sample, not the last recorded physics tick.
			Trim(bytes);
			Reference = {std::make_shared<ClothFrame>(frame), Seconds, bytes, PeakStress(frame)};
			Bytes += bytes;
		}
		TooLarge = false;
	}
};
