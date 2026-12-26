#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace World
{
	// Owned by the editor layer. Hiding the panel never detaches the running players.
	class NetworkPlaySession final
	{
	public:
		enum class PathPolicy : uint8_t { DirectOnly, PreferDirect, RelayOnly };
		enum class EmulationPreset : uint8_t { Off, Typical, Poor };

		struct Options
		{
			bool Dedicated = false;
			bool AutoReady = true;
			bool RecordTrace = false;
			PathPolicy Path = PathPolicy::DirectOnly;
			EmulationPreset Emulation = EmulationPreset::Off;
			int Port = 27777;
			int Capacity = 8;
			int Clients = 1;

			int MaxClients() const { return Capacity - (Dedicated ? 0 : 1); }
			void Normalize();
		};

		struct Peer
		{
			uint32_t Pid = 0;
			std::string Role;
			std::string State;
			std::string Route;
			std::string Error;
			int Players = 0;
			int Ready = 0;
			int Local = 0;
			uint64_t Sent = 0;
			uint64_t Received = 0;
			uint64_t Scene = 0;
			double Rtt = 0;
		};

		struct Traffic
		{
			uint64_t Object = 0, In = 0, Out = 0, Baseline = 0, Delta = 0, Resync = 0;
			uint32_t Peer = 0, Id = 0;
		};

		struct TraceFrame
		{
			std::vector<Traffic> Buckets;
			std::string State, Route;
			uint64_t Tick = 0, Sent = 0, Received = 0, Queued = 0, Dropped = 0, Rejected = 0;
			uint64_t FixedP95Us = 0, FixedP99Us = 0, FixedSamples = 0;
			uint64_t Corrections = 0, PeakCorrectionMm = 0;
			uint32_t ElapsedMs = 0, Scene = 0, Rtt = 0, Local = 0, Players = 0, Ready = 0;
			std::optional<uint32_t> WireVersion;
			bool Truncated = false;
		};

		struct Recording
		{
			std::string Run;
			std::vector<std::string> Sources;
			std::vector<TraceFrame> Frames;
			std::string Error;
			int Selected = 0;
			bool Loading = false;
		};

		enum class Phase { Idle, Starting, Connecting, Running, Stopping };
		static constexpr int MaxPlayers = 32;
		NetworkPlaySession();
		~NetworkPlaySession();
		NetworkPlaySession(const NetworkPlaySession&) = delete;
		NetworkPlaySession& operator=(const NetworkPlaySession&) = delete;

		const Options& Settings();
		void Configure(Options options);
		void Start(const std::string& currentDocument);
		void Stop();
		void Tick();
		void Shutdown();
		Phase State() const { return m_Phase; }
		const std::vector<Peer>& Peers() const { return m_Peers; }
		const std::string& Error() const { return m_Error; }
		const std::string& SettingsWarning() const { return m_SettingsWarning; }
		const std::string& ScenePath() const { return m_ScenePath; }
		const Recording& Trace() const { return m_Trace; }
		void LoadTrace(int source);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
		Options m_Options;
		Phase m_Phase = Phase::Idle;
		std::vector<Peer> m_Peers;
		std::string m_Error;
		std::string m_SettingsWarning;
		std::string m_ScenePath;
		Recording m_Trace;

		bool LaunchPeer();
		void SetTraceRun(const std::string& run);
		void SaveSettings();
		void Finish();
	};
}
