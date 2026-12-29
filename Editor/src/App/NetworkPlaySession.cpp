#include "wldpch.h"
#include "App/NetworkPlaySession.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <map>
#include <optional>
#include <string_view>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Clock = std::chrono::steady_clock;
		using Json = Wui::JsonValue;
		constexpr auto kGracePeriod = std::chrono::seconds(5);
		constexpr auto kStartupTimeout = std::chrono::seconds(120);
		constexpr std::array<const char*, 3> kPathPolicies { "direct", "prefer", "relay" };
		constexpr std::array<const char*, 3> kEmulationPresets { "off", "typical", "poor" };

		struct CloseWinHandle
		{
			void operator()(HANDLE handle) const { CloseHandle(handle); }
		};
		using OwnedHandle = std::unique_ptr<void, CloseWinHandle>;

		// The runtime replaces this file while it is being polled. Never lock its writer
		// out, and retain the previous valid snapshot if a write is still in progress.
		std::string ReadBytes(const fs::path& path, DWORD limit)
		{
			HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
				FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (raw == INVALID_HANDLE_VALUE)
				return {};
			OwnedHandle file(raw);
			LARGE_INTEGER size {};
			if (GetFileType(raw) != FILE_TYPE_DISK || !GetFileSizeEx(raw, &size)
				|| size.QuadPart <= 0 || size.QuadPart > limit)
				return {};
			std::string text(static_cast<size_t>(size.QuadPart), '\0');
			DWORD read = 0;
			if (!ReadFile(raw, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) || read != text.size())
				return {};
			return text;
		}

		std::optional<Json> ReadObject(const fs::path& path)
		{
			auto text = ReadBytes(path, 65536);
			if (text.empty()) return {};
			std::string error;
			auto value = Json::Parse(text, &error);
			if (!value || value->type != Json::Type::Object)
				return {};
			return value;
		}

		int Integer(const Json& obj, const char* key, int fallback)
		{
			const auto* field = obj.Find(key);
			const double value = field ? field->AsNumber(-1) : -1;
			return value >= 0 && value <= INT32_MAX && std::floor(value) == value
				? static_cast<int>(value) : fallback;
		}

		uint64_t Counter(const Json& obj, const char* key)
		{
			const auto* field = obj.Find(key);
			const double value = field ? field->AsNumber() : 0;
			return value >= 0 && value < static_cast<double>(UINT64_MAX) ? static_cast<uint64_t>(value) : 0;
		}

		std::string Text(const Json& obj, const char* key)
		{
			const auto* field = obj.Find(key);
			return field ? field->AsString() : std::string();
		}

		std::string SessionFailure(const Json& status)
		{
			const auto code = Text(status, "errorCode");
			const auto raw = Text(status, "error");
			if (code.empty() || code == "none") return raw;
			if (code == "version_mismatch") return Wui::Tr("panel.network.failure.version", "Project or network rules differ. Rebuild both roles with compatible rules.");
			if (code == "room_full") return Wui::Tr("panel.network.failure.full", "No seat is available. Retry after a player leaves or their reservation expires.");
			if (code == "resume_expired") return Wui::Tr("panel.network.failure.expired", "The reserved seat expired. Join again as a new player.");
			if (code == "kicked") return Wui::Tr("panel.network.failure.kicked", "The host removed this player.");
			if (code == "server_draining") return Wui::Tr("panel.network.failure.draining", "The server is shutting down. Choose another server.");
			if (code == "access_denied") return Wui::Tr("panel.network.failure.denied", "Admission denied. Check room membership or obtain a new ticket.");
			if (code == "unreachable") return Wui::Tr("panel.network.failure.unreachable", "Host unreachable. Check the address and connection path before retrying.");
			if (code == "timeout") return Wui::Tr("panel.network.failure.timeout", "The connection timed out. Check the host and try again.");
			if (code == "disconnected") return Wui::Tr("panel.network.failure.disconnected", "Connection lost. Retry when the host is reachable.");
			if (code == "service_unavailable") return Wui::Tr("panel.network.failure.unavailable", "The server is unavailable. Retry later.");
			if (code == "service_rejected") return Wui::Tr("panel.network.failure.rejected", "The lobby service rejected the request. Check the room and account.");
			if (code == "listen_failed") return Wui::Tr("panel.network.failure.listen", "Cannot listen on this port. Select a free port.");
			if (code == "queue_full") return Wui::Tr("panel.network.failure.queue", "The network queue is full. Reduce the message rate and reconnect.");
			if (code == "level_mismatch") return Wui::Tr("panel.network.failure.level", "Could not load the network level. Check both content packages.");
			if (code == "configuration") return Wui::Tr("panel.network.failure.config", "Check the network settings.") + " " + raw;
			return raw;
		}

		template<typename Choice, size_t N>
		Choice ReadChoice(const Json& obj, const char* key, const std::array<const char*, N>& names)
		{
			const auto name = Text(obj, key);
			const auto found = std::find(names.begin(), names.end(), name);
			return found == names.end() ? Choice{} : static_cast<Choice>(found - names.begin());
		}

		bool RelayConfigured()
		{
			// Children inherit the process environment. Never copy credentials into
			// the command line, the settings document or a diagnostic message.
			for (const char* key : { "WE_TURN_HOST", "WE_TURN_USER", "WE_TURN_PASSWORD" })
			{
				const char* value = std::getenv(key);
				if (!value || !*value) return false;
			}
			const char* value = std::getenv("WE_TURN_PORT");
			if (!value || !*value) return false;
			const std::string_view port(value);
			unsigned number = 0;
			const auto end = port.data() + port.size();
			const auto parsed = std::from_chars(port.data(), end, number);
			return parsed.ec == std::errc{} && parsed.ptr == end && number > 0 && number <= 65535;
		}

		// Read the fixed, redacted v1 schema without recursion or conversion of
		// identifiers through double. Only optional pose vectors allow real numbers.
		struct TraceReader
		{
			std::string_view Input;

			void Space()
			{
				while (!Input.empty() && (Input.front() == ' ' || Input.front() == '\t' || Input.front() == '\r'))
					Input.remove_prefix(1);
			}
			bool Take(char c)
			{
				Space();
				if (Input.empty() || Input.front() != c) return false;
				Input.remove_prefix(1);
				return true;
			}
			bool Token(std::string_view& value)
			{
				if (!Take('"')) return false;
				const size_t end = Input.find('"');
				if (end > 32) return false;
				value = Input.substr(0, end);
				Input.remove_prefix(end + 1);
				return value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == value.npos;
			}
			template<typename T>
			bool Number(T& value)
			{
				Space();
				if (Input.empty()) return false;
				auto parsed = std::from_chars(Input.data(), Input.data() + Input.size(), value);
				const auto size = static_cast<size_t>(parsed.ptr - Input.data());
				if (parsed.ec != std::errc() || (size > 1 && Input.front() == '0')) return false;
				Input.remove_prefix(size);
				return true;
			}
			bool ObjectId(uint64_t& value)
			{
				std::string_view digits;
				if (!Token(digits)) return false;
				TraceReader uuid{ digits };
				return uuid.Number(value) && uuid.Input.empty();
			}
			bool Real(float& value)
			{
				Space();
				// from_chars also accepts non-JSON forms such as .5, 1. and inf.
				// Bound the token before conversion, including the exponent.
				const auto token = Input.substr(0, 33);
				const size_t length = token.find_first_not_of("-+0123456789.eE");
				const auto text = token.substr(0, length);
				if (text.empty() || text.size() > 32) return false;
				const auto digits = text.substr(text.front() == '-' ? 1 : 0);
				const auto digit = [](char c) { return c >= '0' && c <= '9'; };
				if (digits.empty() || !digit(digits.front())
					|| (digits.size() > 1 && digits.front() == '0' && digit(digits[1]))) return false;
				const auto point = digits.find('.');
				if (point != digits.npos && (point + 1 == digits.size() || !digit(digits[point + 1]))) return false;
				const auto end = text.data() + text.size();
				const auto parsed = std::from_chars(text.data(), end, value, std::chars_format::general);
				if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)) return false;
				Input.remove_prefix(text.size());
				return true;
			}
			template<size_t N>
			bool Vector(std::array<float, N>& values)
			{
				if (!Take('[')) return false;
				for (size_t i = 0; i < N; ++i)
					if ((i && !Take(',')) || !Real(values[i])) return false;
				return Take(']');
			}
			bool Flag(bool& value)
			{
				Space();
				if (Input.substr(0, 4) == "true") { Input.remove_prefix(4); value = true; return true; }
				if (Input.substr(0, 5) == "false") { Input.remove_prefix(5); value = false; return true; }
				return false;
			}
			template<class F>
			bool Object(size_t required, F field, std::initializer_list<std::string_view> optional = {})
			{
				std::array<std::string_view, 40> keys;
				if (!Take('{')) return false;
				size_t seen = 0;
				for (size_t i = 0; i < keys.size(); ++i)
				{
					if ((i && !Take(',')) || !Token(keys[i]) || !Take(':')) return false;
					for (size_t j = 0; j < i; ++j)
						if (keys[i] == keys[j]) return false;
					if (!field(keys[i])) return false;
					if (std::find(optional.begin(), optional.end(), keys[i]) == optional.end()) ++seen;
					if (Take('}')) return seen == required;
				}
				return false;
			}
			template<class F>
			bool Array(size_t limit, F item)
			{
				if (!Take('[')) return false;
				if (Take(']')) return true;
				do { if (limit-- == 0 || !item()) return false; } while (Take(','));
				return Take(']');
			}
			bool Bucket(NetworkPlaySession::Traffic& b)
			{
				return Object(8, [&](std::string_view key)
				{
					if (key == "peer") return Number(b.Peer);
					if (key == "id") return Number(b.Id);
					if (key == "object") return ObjectId(b.Object);
					if (key == "in") return Number(b.In);
					if (key == "out") return Number(b.Out);
					if (key == "baseline") return Number(b.Baseline);
					if (key == "delta") return Number(b.Delta);
					if (key == "resync") return Number(b.Resync);
					return false;
				});
			}
			bool Pose(NetworkPlaySession::Pose& pose)
			{
				if (!Object(4, [&](std::string_view key)
				{
					if (key == "object") return ObjectId(pose.Object) && pose.Object != 0;
					if (key == "p") return Vector(pose.Position);
					if (key == "q") return Vector(pose.Rotation);
					if (key == "s") return Vector(pose.Scale);
					return false;
				})) return false;
				double lengthSquared = 0;
				for (float v : pose.Rotation) lengthSquared += static_cast<double>(v) * v;
				return std::abs(lengthSquared - 1.0) <= 0.01; // Same tolerance as NetReplication.
			}
			bool Frame(NetworkPlaySession::TraceFrame& f, std::string_view role)
			{
				uint32_t n = 0;
				bool flag = false, hasTruncation = false, hasDeferred = false;
				std::string_view token, state, route;
				const bool valid = Object(22, [&](std::string_view key)
				{
					if (key == "version") return Number(n) && n == 1;
					if (key == "wireVersion") return Number(f.WireVersion.emplace());
					if (key == "elapsedMs") return Number(f.ElapsedMs);
					if (key == "role") return Token(token) && token == role;
					if (key == "state") return Token(state) && (state == "waiting"
						|| state == "connecting" || state == "playing" || state == "failed" || state == "offline");
					if (key == "route") return Token(route) && (route == "direct"
						|| route == "relay" || route == "unknown");
					if (key == "error") return Token(token) && token.empty();
					if (key == "players") return Number(f.Players) && f.Players <= NetworkPlaySession::MaxPlayers;
					if (key == "ready") return Number(f.Ready);
					if (key == "local") return Number(f.Local);
					if (key == "port") return Number(n) && n <= 65535;
					if (key == "sent") return Number(f.Sent);
					if (key == "received") return Number(f.Received);
					if (key == "rtt") return Number(f.Rtt);
					if (key == "scene") return Number(f.Scene);
					if (key == "tick") return Number(f.Tick);
					if (key == "dropped") return Number(f.Dropped);
					if (key == "queued") return Number(f.Queued);
					if (key == "rejected") return Number(f.Rejected);
					if (key == "throttled") return Number(f.Throttled);
					if (key == "poseTick") return Number(f.PoseTick.emplace());
					if (key == "lease") return Token(token);
					if (key == "draining") return Flag(flag);
					if (key == "signaling") return Token(token) && (token == "direct" || token == "room");
					if (key == "roomReady") return Flag(flag);
					if (key == "fixedP95Us") return Number(f.FixedP95Us);
					if (key == "fixedP99Us") return Number(f.FixedP99Us);
					if (key == "fixedSamples") return Number(f.FixedSamples);
					if (key == "corrections") return Number(f.Corrections);
					if (key == "peakCorrectionMm") return Number(f.PeakCorrectionMm);
					if (key == "replicationBudget")
					{
						auto& budget = f.ReplicationBudget.emplace();
						return Number(budget) && (!budget || (budget >= NetworkPlaySession::MinReplicationBudget
							&& budget <= NetworkPlaySession::MaxReplicationBudget));
					}
					if (key == "replicationDeferred")
					{
						hasDeferred = true;
						return Number(f.ReplicationDeferred);
					}
					if (key == "posesTruncated")
					{
						hasTruncation = true;
						return Flag(f.PosesTruncated);
					}
					if (key == "poses")
					{
						f.HasPoses = true;
						return role != "client" && Array(NetworkPlaySession::MaxRecordedPoses, [&]
						{
							NetworkPlaySession::Pose pose;
							if (!Pose(pose)) return false;
							if (std::any_of(f.Poses.begin(), f.Poses.end(), [&](const auto& p)
								{ return p.Object == pose.Object; })) return false;
							f.Poses.push_back(pose);
							return true;
						});
					}
					if (key == "truncated") return Flag(f.Truncated);
					if (key == "members") return Array(NetworkPlaySession::MaxPlayers, [&]
					{
						return Object(2, [&](std::string_view k)
						{
							return k == "player" ? Number(n) : k == "ready" && Flag(flag);
						});
					});
					if (key == "traffic") return Array(128, [&] { return Bucket(f.Buckets.emplace_back()); });
					return false;
				}, { "wireVersion", "error", "signaling", "roomReady", "fixedP95Us", "fixedP99Us", "fixedSamples",
					"corrections", "peakCorrectionMm", "replicationBudget", "replicationDeferred", "poses", "posesTruncated", "poseTick", "throttled" });
				Space();
				if (!valid || !Input.empty() || f.Ready > f.Players || f.HasPoses != hasTruncation
					|| f.ReplicationBudget.has_value() != hasDeferred || (f.PoseTick && (!f.HasPoses || *f.PoseTick > f.Tick))) return false;
				f.State = state;
				f.Route = route;
				return true;
			}
		};

		using Frames = std::vector<NetworkPlaySession::TraceFrame>;
		Frames ReadTrace(const fs::path& root, const std::string& run, const std::string& source)
		{
			const auto file = root / "local" / "network-play" / run / (source + ".jsonl");
			std::error_code ec;
			const auto relative = fs::relative(file, root, ec);
			if (ec || relative != file.lexically_relative(root)) return {};
			const auto data = ReadBytes(file, 16 * 1024 * 1024);
			std::string_view remaining(data);
			if (remaining.substr(0, 3) == "\xEF\xBB\xBF") remaining.remove_prefix(3);
			const auto role = source.substr(0, source.find('-'));
			Frames frames;
			while (!remaining.empty())
			{
				const auto end = remaining.find('\n');
				const auto line = remaining.substr(0, end);
				if (line.empty() || line.size() > 65536 || frames.size() >= 65536) return {};
				const auto last = frames.empty() ? 0 : frames.back().ElapsedMs;
				if (!TraceReader{ line }.Frame(frames.emplace_back(), role) || frames.back().ElapsedMs < last)
					return {};
				if (end == remaining.npos) break;
				remaining.remove_prefix(end + 1);
			}
			return frames;
		}

		// Match the dedicated server's level contract. Both sides must use the
		// same saved entry and protocol path, even if the document changes later.
		std::string ResolveScene(const fs::path& root, const std::string& document)
		{
			const auto manifestPath = root / "project.we.yaml";
			Asset::ProjectManifest manifest;
			std::string error;
			if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error)) return {};
			const auto content = manifest.ResolveContentRoot(manifestPath);
			for (const auto& logical : { document, manifest.StartScene })
			{
				if (logical.find_first_of("\":") != std::string::npos || logical.find('\0') != std::string::npos)
					continue;
				try
				{
					const auto path = fs::u8path(logical);
					std::error_code ec;
					if (path.parent_path() == "scenes" && path.extension() == ".wlevel"
						&& fs::is_regular_file(content / path, ec) && fs::relative(content / path, content, ec) == path && !ec)
						return path.generic_u8string();
				}
				catch (const std::system_error&) {} // Ignore invalid file names.
			}
			return {};
		}

		void SetField(Json& object, const char* key, Json value)
		{
			for (auto& item : object.Object)
				if (item.first == key)
				{
					item.second = std::move(value);
					return;
				}
			object.Object.emplace_back(key, std::move(value));
		}

		std::wstring UniqueSuffix()
		{
			return std::to_wstring(GetCurrentProcessId()) + L"-"
				+ std::to_wstring(Clock::now().time_since_epoch().count());
		}

		bool WriteSettings(const fs::path& path, const std::string& text)
		{
			std::error_code ec;
			fs::create_directories(path.parent_path(), ec);
			if (ec)
				return false;
			const fs::path temp = path.wstring() + L"." + UniqueSuffix() + L".tmp";
			HANDLE raw = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (raw == INVALID_HANDLE_VALUE)
				return false;
			DWORD written = 0;
			const bool complete = WriteFile(raw, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)
				&& written == text.size() && FlushFileBuffers(raw);
			CloseHandle(raw);
			if (complete && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				return true;
			DeleteFileW(temp.c_str());
			return false;
		}

		std::string WindowsFailure(const std::string& operation, DWORD code)
		{
			return operation + " (Win32 " + std::to_string(code) + ")";
		}
	}

	struct NetworkPlaySession::Impl
	{
		struct Child
		{
			struct Meter { uint64_t Bytes = 0, Rate = 0; bool Applied = false; };
			std::map<uint64_t, Meter> Objects;
			uint64_t SampleMs = 0;
			Clock::time_point ReceivedAt {};
			bool Partial = false;
			void Sample(const Json& status, Clock::time_point now)
			{
				const auto ms = Counter(status, "elapsedMs");
				const auto* traffic = status.Find("traffic");
				if (!traffic || traffic->type != Json::Type::Array || ms == SampleMs) return;
				std::map<uint64_t, Meter> next;
				for (const auto& bucket : traffic->Array)
				{
					const auto* applied = bucket.Find("applied");
					if (!applied || applied->type != Json::Type::Bool) continue;
					const auto uuid = Text(bucket, "object");
					uint64_t object = 0;
					const auto end = uuid.data() + uuid.size();
					const auto parsed = std::from_chars(uuid.data(), end, object);
					if (parsed.ec != std::errc() || parsed.ptr != end || !object) continue;
					auto& meter = next[object];
					meter.Applied |= applied->AsBool();
					meter.Bytes += Counter(bucket, "in");
				}
				if (ms > SampleMs && SampleMs)
					for (auto& [id, meter] : next)
					{
						auto prev = Objects.find(id);
						const auto old = prev == Objects.end() ? 0 : prev->second.Bytes;
						if (meter.Bytes >= old) meter.Rate = (meter.Bytes - old) * 1000 / (ms - SampleMs);
					}
				const auto* truncated = status.Find("truncated");
				Partial = !truncated || truncated->AsBool(true);
				Objects = std::move(next);
				SampleMs = ms;
				ReceivedAt = now;
			}
			OwnedHandle Process;
			fs::path Status;
			fs::path Stop;
			Clock::time_point Launched;
		};
		OwnedHandle Job;
		std::vector<Child> Children;
		fs::path Root, Config, Directory, Runtime, Server;
		Json Document;
		Clock::time_point NextPoll, SaveAt, StopDeadline;
		std::future<Frames> TraceRead;
		fs::path PendingRun;
		bool Dirty = false;
		bool PreserveConfig = false;
		std::string PreviewDocument, PreviewPath;
		fs::path PreviewRoot;
		std::chrono::steady_clock::time_point PreviewChecked {};
	};

	NetworkPlaySession::NetworkPlaySession() : m_Impl(std::make_unique<Impl>()) {}
	NetworkPlaySession::~NetworkPlaySession() { Shutdown(); }

	std::optional<NetworkPlaySession::LiveReplication> NetworkPlaySession::InspectReplication(
		const std::string& document, uint64_t object) const
	{
		// This document describes the initial saved level. Never associate
		// recycled UUIDs in another level with the editor's selection.
		if (m_Phase != Phase::Running || document != m_ScenePath || !object ||
			m_Peers.empty() || m_Peers.front().Scene != 1) return {};
		LiveReplication result;
		const auto now = Clock::now();
		for (size_t i = 1; i < m_Peers.size(); ++i)
		{
			const auto& peer = m_Peers[i];
			const auto& child = m_Impl->Children[i];
			if (!peer.Local || peer.Scene != 1 || now - child.ReceivedAt > std::chrono::seconds(1))
			{
				result.Partial = true;
				continue;
			}
			result.Partial |= child.Partial;
			auto found = child.Objects.find(object);
			if (found == child.Objects.end()) continue;
			const auto& meter = found->second;
			if (meter.Applied) result.Players.push_back(uint32_t(peer.Local));
			result.Bytes += meter.Bytes;
			result.BytesPerSecond += meter.Rate;
		}
		std::sort(result.Players.begin(), result.Players.end());
		return result;
	}

	void NetworkPlaySession::Options::Normalize()
	{
		if (static_cast<size_t>(Path) >= kPathPolicies.size()) Path = PathPolicy::DirectOnly;
		if (static_cast<size_t>(Emulation) >= kEmulationPresets.size()) Emulation = EmulationPreset::Off;
		Port = std::clamp(Port, 1, 65535);
		Capacity = std::clamp(Capacity, 2, MaxPlayers);
		Clients = std::clamp(Clients, 1, MaxClients());
		if (!RecordTrace) RecordPoses = false;
		ReplicationBudget = ReplicationBudget <= 0 ? 0
			: std::clamp(ReplicationBudget, MinReplicationBudget, MaxReplicationBudget);
	}

	const NetworkPlaySession::Options& NetworkPlaySession::Settings()
	{
		auto& impl = *m_Impl;
		if (!impl.Config.empty() && (m_Phase != Phase::Idle || impl.Root == Paths::ProjectDir()))
			return m_Options;
		if (impl.Dirty) SaveSettings();
		m_Options = {};
		m_SettingsWarning.clear();
		m_Error.clear();
		m_Trace = {};
		impl.Document = {};
		impl.PreserveConfig = false;
		impl.Root = Paths::ProjectDir().lexically_normal();
		impl.Config = impl.Root / "local" / "network-play.json";
		impl.Document.type = Json::Type::Object;
		std::error_code ec;
		if (!fs::exists(impl.Config, ec) && !ec)
			return m_Options;
		auto obj = ReadObject(impl.Config);
		if (!obj || Integer(*obj, "version", -1) != 1)
		{
			impl.PreserveConfig = true;
			m_SettingsWarning = Wui::Tr("panel.network.invalid_config",
				"Could not read local/network-play.json. Changes apply only to this editor session.");
			return m_Options;
		}
		impl.Document = std::move(*obj);
		const auto& data = impl.Document;
		m_Options.Port = Integer(data, "port", m_Options.Port);
		m_Options.Capacity = Integer(data, "capacity", m_Options.Capacity);
		m_Options.Clients = Integer(data, "clients", m_Options.Clients);
		m_Options.ReplicationBudget = Integer(data, "replicationBudget", 0);
		m_Options.Path = ReadChoice<PathPolicy>(data, "pathPolicy", kPathPolicies);
		m_Options.Emulation = ReadChoice<EmulationPreset>(data, "emulation", kEmulationPresets);
		if (const auto* value = data.Find("dedicated"))
			m_Options.Dedicated = value->AsBool(m_Options.Dedicated);
		if (const auto* value = data.Find("autoReady"))
			m_Options.AutoReady = value->AsBool(m_Options.AutoReady);
		if (const auto* value = data.Find("recordTrace"))
			m_Options.RecordTrace = value->AsBool();
		SetTraceRun(Text(data, "lastTrace"));
		m_Options.Normalize();
		return m_Options;
	}

	void NetworkPlaySession::Configure(Options options)
	{
		if (m_Phase != Phase::Idle)
			return;
		Settings();
		options.Normalize();
		if (options.Path != m_Options.Path) m_Error.clear();
		m_Options = options;
		m_Impl->Dirty = true;
		m_Impl->SaveAt = Clock::now() + std::chrono::milliseconds(350);
	}

	void NetworkPlaySession::SaveSettings()
	{
		auto& impl = *m_Impl;
		impl.Dirty = false;
		if (impl.PreserveConfig || impl.Root.empty())
			return;
		SetField(impl.Document, "version", Json::MakeNumber(1));
		SetField(impl.Document, "port", Json::MakeNumber(m_Options.Port));
		SetField(impl.Document, "capacity", Json::MakeNumber(m_Options.Capacity));
		SetField(impl.Document, "clients", Json::MakeNumber(m_Options.Clients));
		SetField(impl.Document, "replicationBudget", Json::MakeNumber(m_Options.ReplicationBudget));
		SetField(impl.Document, "pathPolicy", Json::MakeString(kPathPolicies[static_cast<size_t>(m_Options.Path)]));
		SetField(impl.Document, "emulation", Json::MakeString(kEmulationPresets[static_cast<size_t>(m_Options.Emulation)]));
		SetField(impl.Document, "dedicated", Json::MakeBool(m_Options.Dedicated));
		SetField(impl.Document, "autoReady", Json::MakeBool(m_Options.AutoReady));
		SetField(impl.Document, "recordTrace", Json::MakeBool(m_Options.RecordTrace));
		SetField(impl.Document, "lastTrace", Json::MakeString(m_Trace.Run));
		if (WriteSettings(impl.Config, impl.Document.Dump()))
			m_SettingsWarning.clear();
		else
			m_SettingsWarning = Wui::Tr("panel.network.save_failed",
				"Could not save local/network-play.json. Check the project folder permissions.");
	}

	void NetworkPlaySession::SetTraceRun(const std::string& run)
	{
		// Only an editor-generated directory name may come from local settings.
		// Role filenames are enumerated from the launcher contract, never from JSON.
		const auto dash = run.find('-');
		if (run.size() > 32 || dash == run.npos || dash == 0 || dash + 1 >= run.size()
			|| run.find_last_of('-') != dash || run.find_first_not_of("0123456789-") != run.npos)
			return;
		m_Trace = {};
		m_Trace.Run = run;
		const auto directory = m_Impl->Config.parent_path() / "network-play" / run;
		const auto add = [&](const std::string& source)
		{
			std::error_code ec;
			if (fs::is_regular_file(directory / (source + ".jsonl"), ec)) m_Trace.Sources.push_back(source);
		};
		add("host");
		add("server");
		for (int i = 1; i <= MaxPlayers; ++i) add("client-" + std::to_string(i));
	}

	void NetworkPlaySession::LoadTrace(int source)
	{
		auto& impl = *m_Impl;
		if (m_Phase != Phase::Idle || impl.TraceRead.valid() || source < 0 || source >= static_cast<int>(m_Trace.Sources.size()))
			return;
		m_Trace.Selected = source;
		m_Trace.Frames.clear();
		m_Trace.HasPoses = false;
		m_Trace.Error.clear();
		impl.PendingRun = impl.Root / m_Trace.Run;
		try
		{
			impl.TraceRead = std::async(std::launch::async, ReadTrace, impl.Root, m_Trace.Run, m_Trace.Sources[source]);
			m_Trace.Loading = true;
		}
		catch (const std::system_error&)
		{
			m_Trace.Error = Wui::Tr("panel.network.trace.busy", "Cannot start the trace reader. Try again.");
		}
	}

	std::string NetworkPlaySession::PreviewScene(const std::string& currentDocument)
	{
		auto& impl = *m_Impl;
		const auto now = std::chrono::steady_clock::now();
		if (impl.PreviewRoot != Paths::ProjectDir() || impl.PreviewDocument != currentDocument
			|| now - impl.PreviewChecked > std::chrono::milliseconds(500))
		{
			impl.PreviewChecked = now;
			impl.PreviewRoot = Paths::ProjectDir();
			impl.PreviewDocument = currentDocument;
			impl.PreviewPath = ResolveScene(impl.PreviewRoot, currentDocument);
		}
		return impl.PreviewPath;
	}

	void NetworkPlaySession::Start(const std::string& currentDocument, const std::string& expectedScene)
	{
		if (m_Phase != Phase::Idle)
			return;
		Settings();
		m_Error.clear();
		auto& impl = *m_Impl;
		std::error_code ec;
		if (impl.Root.empty() || !fs::is_regular_file(impl.Root / "project.we.yaml", ec))
		{
			m_Error = Wui::Tr("panel.network.no_project", "Open a project with a project.we.yaml manifest first.");
			return;
		}
		m_ScenePath = ResolveScene(impl.Root, currentDocument);
		if (!expectedScene.empty() && m_ScenePath != expectedScene)
		{
			impl.PreviewChecked = {};
			m_Error = Wui::GetLanguage().rfind("zh", 0) == 0 ? "关卡已变化，请核对后重新启动。" : "The saved level changed. Review the new path before starting.";
			return;
		}
		if (m_ScenePath.empty())
		{
			m_Error = Wui::Tr("panel.network.no_scene", "Save a level under scenes/ or set a valid project startup level.");
			return;
		}
		SaveSettings();
		if (m_Options.Path != PathPolicy::DirectOnly && !RelayConfigured())
		{
			m_Error = Wui::Tr("panel.network.turn_required",
				"TURN settings are missing or invalid. Set WE_TURN_HOST, WE_TURN_PORT (1-65535), WE_TURN_USER and WE_TURN_PASSWORD before opening the editor, or select Direct only.");
			return;
		}

		// Resolve siblings of the running Editor, including custom CMake build trees.
		std::wstring executable(32768, L'\0');
		const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
		if (!length || length >= executable.size())
		{
			m_Error = Wui::Tr("panel.network.editor_path", "Could not locate the running Editor.");
			return;
		}
		executable.resize(length);
		const fs::path bin = fs::path(executable).parent_path();
		const fs::path build = bin.parent_path().parent_path();
		impl.Runtime = build / "Runtime" / bin.filename() / "Runtime.exe";
		impl.Server = build / "Server" / bin.filename() / "WorldServer.exe";
		const auto available = [&](const fs::path& target)
		{
			if (fs::is_regular_file(target, ec))
				return true;
			m_Error = Wui::Tr("panel.network.missing", "Build the missing executable for this configuration")
				+ "  " + target.u8string();
			return false;
		};
		if (!available(impl.Runtime) || (m_Options.Dedicated && !available(impl.Server)))
			return;

		impl.Job.reset(CreateJobObjectW(nullptr, nullptr));
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!impl.Job || !SetInformationJobObject(impl.Job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
		{
			const DWORD code = GetLastError();
			m_Error = WindowsFailure(Wui::Tr("panel.network.job_failed", "Cannot supervise child processes."), code);
			impl.Job.reset();
			return;
		}
		const auto parent = impl.Config.parent_path() / "network-play";
		fs::create_directories(parent, ec);
		const auto run = parent / UniqueSuffix();
		if (ec || !fs::create_directory(run, ec))
		{
			m_Error = Wui::Tr("panel.network.folder_failed", "Cannot create the session folder.") + "  " + run.u8string();
			impl.Job.reset();
			return;
		}
		impl.Directory = run;
		impl.NextPoll = {};
		m_Phase = Phase::Starting;
		if (!LaunchPeer())
			Finish();
	}

	bool NetworkPlaySession::LaunchPeer()
	{
		auto& impl = *m_Impl;
		const size_t index = impl.Children.size();
		const bool authority = index == 0;
		const bool server = authority && m_Options.Dedicated;
		const auto& exe = server ? impl.Server : impl.Runtime;
		Impl::Child child;
		child.Status = impl.Directory / (std::to_wstring(index) + L".json");
		child.Stop = impl.Directory / (std::to_wstring(index) + L".stop");
		std::wstring command = L"\"" + exe.wstring() + L"\" --project \"" + impl.Root.wstring() + L"\"";
		const auto port = std::to_wstring(m_Options.Port);
		if (authority)
			command += L" --net-host " + port + L" --net-bind 127.0.0.1 --net-max " + std::to_wstring(m_Options.Capacity);
		else
			command += L" --net-join 127.0.0.1 " + port;
		if (m_Options.AutoReady)
			command += L" --net-ready";
		if (m_Options.Path == PathPolicy::PreferDirect)
			command += L" --net-prefer-direct";
		else if (m_Options.Path == PathPolicy::RelayOnly)
			command += L" --net-relay";
		if (m_Options.Emulation == EmulationPreset::Typical)
			command += L" --net-emulate typical";
		else if (m_Options.Emulation == EmulationPreset::Poor)
			command += L" --net-emulate poor";
		command += L" --net-scene \"" + fs::u8path(m_ScenePath).generic_wstring() + L"\"";
		if (m_Options.RecordTrace)
		{
			const std::wstring name = authority ? (server ? L"server" : L"host") : L"client-" + std::to_wstring(index);
			command += L" --net-trace \"" + (impl.Directory / (name + L".jsonl")).wstring() + L"\"";
			if (authority && m_Options.RecordPoses) command += L" --net-record-poses";
		}
		if (authority && m_Options.ReplicationBudget)
			command += L" --net-budget " + std::to_wstring(m_Options.ReplicationBudget);
		command += L" --net-status \"" + child.Status.wstring() + L"\" --net-stop \"" + child.Stop.wstring() + L"\"";

		// Bind the suspended process before it can run. CREATE_NO_WINDOW suppresses
		// console windows only. GLFW inherits WLD_WINDOW_HIDDEN from the parent.
		STARTUPINFOW startup {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process {};
		if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
			nullptr, impl.Root.c_str(), &startup, &process))
		{
			const DWORD code = GetLastError();
			m_Error = WindowsFailure(Wui::Tr("panel.network.launch_failed", "Could not start") + " " + exe.u8string(), code);
			return false;
		}
		OwnedHandle thread(process.hThread);
		child.Process.reset(process.hProcess);
		if (!AssignProcessToJobObject(impl.Job.get(), child.Process.get()) || ResumeThread(thread.get()) == DWORD(-1))
		{
			const DWORD code = GetLastError();
			TerminateProcess(child.Process.get(), 1);
			m_Error = WindowsFailure(Wui::Tr("panel.network.job_failed", "Cannot supervise child processes."), code);
			return false;
		}
		child.Launched = Clock::now();
		Peer peer;
		peer.Pid = process.dwProcessId;
		peer.Role = authority ? (server ? "server" : "host") : "client";
		impl.Children.push_back(std::move(child));
		m_Peers.push_back(std::move(peer));
		return true;
	}

	void NetworkPlaySession::Stop()
	{
		if (m_Phase == Phase::Idle || m_Phase == Phase::Stopping)
			return;
		m_Phase = Phase::Stopping;
		m_Impl->StopDeadline = Clock::now() + kGracePeriod;
		for (const auto& child : m_Impl->Children)
		{
			HANDLE signal = CreateFileW(child.Stop.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
				CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (signal != INVALID_HANDLE_VALUE)
				CloseHandle(signal);
		}
	}

	void NetworkPlaySession::Tick()
	{
		auto& impl = *m_Impl;
		const auto now = Clock::now();
		if (impl.TraceRead.valid() && impl.TraceRead.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			Frames frames;
			try { frames = impl.TraceRead.get(); }
			catch (const std::exception&) {} // Do not surface file contents or system paths.
			if (impl.PendingRun == impl.Root / m_Trace.Run)
			{
				m_Trace.Loading = false;
				m_Trace.Frames = std::move(frames);
				m_Trace.HasPoses = std::any_of(m_Trace.Frames.begin(), m_Trace.Frames.end(),
					[](const auto& frame) { return frame.HasPoses; });
				if (m_Trace.Frames.empty())
					m_Trace.Error = Wui::Tr("panel.network.trace.invalid",
						"Cannot load this recording. Use a complete v1 trace of at most 16 MiB.");
			}
		}
		if (impl.Dirty && now >= impl.SaveAt)
			SaveSettings();
		if (m_Phase == Phase::Idle || now < impl.NextPoll)
			return;
		impl.NextPoll = now + std::chrono::milliseconds(150);
		if (m_Phase == Phase::Stopping)
		{
			const bool allExited = std::all_of(impl.Children.begin(), impl.Children.end(), [](const Impl::Child& child)
			{
				return WaitForSingleObject(child.Process.get(), 0) == WAIT_OBJECT_0;
			});
			if (allExited || now >= impl.StopDeadline)
				Finish();
			return;
		}

		bool connected = true;
		for (size_t index = 0; index < impl.Children.size(); ++index)
		{
			auto& child = impl.Children[index];
			auto& peer = m_Peers[index];
			const bool exited = WaitForSingleObject(child.Process.get(), 0) == WAIT_OBJECT_0;
			if (const auto status = ReadObject(child.Status))
			{
				const auto state = Text(*status, "state");
				if (!state.empty() && (Text(*status, "role") == peer.Role || state == "failed" || state == "offline"))
				{
					peer.State = state;
					peer.Error = SessionFailure(*status);
					peer.Route = Text(*status, "route");
					peer.Players = Integer(*status, "players", 0);
					peer.Ready = Integer(*status, "ready", 0);
					peer.Local = Integer(*status, "local", 0);
					peer.Sent = Counter(*status, "sent");
					peer.Received = Counter(*status, "received");
					peer.Scene = Counter(*status, "scene");
					if (index && peer.Scene == 1) child.Sample(*status, now);
					peer.ReplicationBudget = Integer(*status, "replicationBudget", 0);
					peer.ReplicationDeferred = Counter(*status, "replicationDeferred");
					if (const auto* rtt = status->Find("rtt"))
						peer.Rtt = rtt->AsNumber();
				}
			}
			const bool joined = peer.State == "waiting" || peer.State == "playing";
			connected = connected && joined;
			if (peer.State == "failed" || peer.State == "offline")
				m_Error = peer.Error.empty() ? Wui::Tr("panel.network.disconnected", "Disconnected.") : peer.Error;
			else if (exited)
			{
				DWORD code = 0;
				GetExitCodeProcess(child.Process.get(), &code);
				m_Error = Wui::Tr("panel.network.exited", "Process exited unexpectedly with code") + " " + std::to_string(code);
			}
			else if (!joined && now - child.Launched > kStartupTimeout)
				m_Error = Wui::Tr("panel.network.timeout", "Timed out waiting for the player or server to join.");
			if (!m_Error.empty())
			{
				m_Error = "PID " + std::to_string(peer.Pid) + "  " + m_Error;
				Stop();
				return;
			}
		}

		// Stagger player launches, and never join before a real authority reports ready.
		if (m_Peers.front().State != "waiting" && m_Peers.front().State != "playing")
			return;
		if (impl.Children.size() <= static_cast<size_t>(m_Options.Clients))
		{
			m_Phase = Phase::Connecting;
			if (!LaunchPeer())
				Stop();
		}
		else
			m_Phase = connected ? Phase::Running : Phase::Connecting;
	}

	void NetworkPlaySession::Finish()
	{
		auto& impl = *m_Impl;
		// Only this run belongs to the job. Closing it also covers a stalled renderer
		// and unexpected editor termination without searching for processes by name.
		HANDLE active[MaxPlayers + 1] {};
		DWORD count = 0;
		for (const auto& child : impl.Children)
			if (WaitForSingleObject(child.Process.get(), 0) != WAIT_OBJECT_0)
				active[count++] = child.Process.get();
		impl.Job.reset();
		if (count)
		{
			WaitForMultipleObjects(count, active, TRUE, 1000);
			if (m_Error.empty())
				m_Error = Wui::Tr("panel.network.forced", "Some processes did not exit in time and were closed forcibly.");
		}
		std::error_code ec;
		for (const auto& child : impl.Children)
		{
			fs::remove(child.Status, ec);
			fs::remove(child.Status.wstring() + L".tmp", ec);
			fs::remove(child.Stop, ec);
		}
		if (m_Options.RecordTrace && !impl.Children.empty())
		{
			SetTraceRun(impl.Directory.filename().u8string());
			SaveSettings();
		}
		if (!impl.Directory.empty())
			fs::remove(impl.Directory, ec); // Never recursively delete unrecognized files.
		impl.Directory.clear();
		m_Options.RecordPoses = false;
		impl.Children.clear();
		m_Peers.clear();
		m_Phase = Phase::Idle;
	}

	void NetworkPlaySession::Shutdown()
	{
		if (m_Impl->Dirty)
			SaveSettings();
		if (m_Phase == Phase::Idle)
			return;
		Stop();
		for (const auto& child : m_Impl->Children)
		{
			const auto remaining = m_Impl->StopDeadline - Clock::now();
			if (remaining <= Clock::duration::zero())
				break;
			WaitForSingleObject(child.Process.get(),
				static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count()));
		}
		Finish();
	}
}
