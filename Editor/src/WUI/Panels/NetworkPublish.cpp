#include "wldpch.h"
#include "WUI/Panels/NetworkPublish.h"

#include "World/Utils/Paths.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Sha256.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/WUI/WuiLocalization.h"
#include <algorithm>
#include <array>
#include <vector>
#include "World/WUI/WuiJson.h"

#include <chrono>
#include <bcrypt.h>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>

#pragma comment(lib, "bcrypt.lib")

namespace World
{
	// Owned by a single asynchronous job at a time. Re-read small files outright.
	// A large archive may be many GB, so only reuse a digest with the same file
	// identity and filesystem change time (independent of user-set last-write time).
	struct NetworkPublishScan
	{
		struct LargeFile
		{
			std::array<uint64_t, 5> Revision {};
			std::string Digest;
		};
		std::unordered_map<std::filesystem::path, LargeFile> LargeFiles;
		BCRYPT_ALG_HANDLE Algorithm = nullptr;
		bool Presentation = false;

		~NetworkPublishScan() { if (Algorithm) BCryptCloseAlgorithmProvider(Algorithm, 0); }
	};

	namespace
	{
		namespace fs = std::filesystem;
		using Error = NetworkPublish::Error;
		using Result = NetworkPublish::Result;
		using Json = Wui::JsonValue;
		struct CloseHandleDeleter { void operator()(HANDLE h) const { CloseHandle(h); } };
		using Handle = std::unique_ptr<void, CloseHandleDeleter>;

		fs::path EditorBin()
		{
			std::wstring path(32768, L'\0');
			const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
			if (!n || n >= path.size()) return {};
			path.resize(n);
			return fs::path(path).parent_path();
		}

		bool InProject(const fs::path& path, const fs::path& project)
		{
			auto it = path.begin();
			for (const auto& part : project)
			{
				if (it == path.end() || CompareStringOrdinal(it->c_str(), -1, part.c_str(), -1, TRUE) != CSTR_EQUAL)
					return false;
				++it;
			}
			return true;
		}

		// The selected project is data, never a source of tools, binaries or a working directory.
		bool TrustedFile(const fs::path& path, const fs::path& project)
		{
			std::error_code ec;
			if (!path.is_absolute() || !fs::is_regular_file(path, ec)) return false;
			const auto resolved = fs::canonical(path, ec);
			return !ec && !InProject(resolved, project) && !InProject(path, project);
		}

		bool PlainDirectory(const fs::path& path)
		{
			const DWORD attributes = GetFileAttributesW(path.c_str());
			return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
				&& !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
		}

		// Supply only OS paths. Do not forward PATH, Python hooks, TURN credentials
		// or any of the editor's WLD_* switches into a publishing process.
		std::wstring Environment(const fs::path& project)
		{
			wchar_t windows[MAX_PATH + 1] {}, temp[MAX_PATH + 1] {};
			const auto nw = GetWindowsDirectoryW(windows, MAX_PATH + 1);
			const auto nt = GetTempPathW(MAX_PATH + 1, temp);
			if (!nw || nw > MAX_PATH || !nt || nt > MAX_PATH) return {};
			const auto root = fs::canonical(windows);
			const auto scratch = fs::canonical(temp);
			if (InProject(root, project) || InProject(scratch, project)) return {};
			std::wstring block;
			const auto add = [&](const wchar_t* name, const fs::path& path)
			{
				block += name;
				block += path.native();
				block.push_back(L'\0');
			};
			add(L"PATH=", root / "System32");
			add(L"SystemRoot=", root);
			add(L"TEMP=", scratch);
			add(L"TMP=", scratch);
			add(L"WINDIR=", root);
			return block; // std::wstring::data() supplies the second terminating NUL.
		}

		// All arguments are fixed tokens or full Windows file names (no embedded
		// quotes, no trailing separators). No shell, PATH lookup or inherited handles.
		std::wstring Quote(const fs::path& path) { return L"\"" + path.native() + L"\""; }

		Error Run(const fs::path& python, const fs::path& script, const fs::path& project,
			const std::wstring& options, Error rejected, const std::atomic_bool& stop)
		{
			if (stop.load()) return Error::Launch;
			Handle job(CreateJobObjectW(nullptr, nullptr));
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
			limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
				return Error::Launch;
			auto env = Environment(project);
			if (env.empty()) return Error::Launch;
			auto command = Quote(python) + L" -I -S -B -X utf8 " + Quote(script) + L" --project " + Quote(project) + options;
			STARTUPINFOW startup {};
			startup.cb = sizeof(startup);
			startup.dwFlags = STARTF_USESHOWWINDOW;
			startup.wShowWindow = SW_HIDE;
			PROCESS_INFORMATION process {};
			if (!CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, FALSE,
				CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(),
				script.parent_path().c_str(), &startup, &process))
				return Error::Launch;
			Handle child(process.hProcess), thread(process.hThread);
			if (!AssignProcessToJobObject(job.get(), child.get()) || ResumeThread(thread.get()) == DWORD(-1))
			{
				TerminateProcess(child.get(), 1);
				return Error::Launch;
			}
			while (!stop.load())
			{
				const auto wait = WaitForSingleObject(child.get(), 100);
				if (wait == WAIT_TIMEOUT) continue;
				DWORD code = 0;
				if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(child.get(), &code)) return Error::Launch;
				return code == 0 ? Error::None : rejected;
			}
			return Error::Launch; // Closing the job also stops a nested WorldServer cook.
		}

		std::string FileDigest(NetworkPublishScan& scan, const fs::path& path)
		{
			const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
			if (raw == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open publish file");
			Handle file(raw);
			BY_HANDLE_FILE_INFORMATION fileInfo {};
			if (!GetFileInformationByHandle(raw, &fileInfo)
				|| (fileInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
				throw std::runtime_error("invalid publish file");
			const uint64_t size = (uint64_t(fileInfo.nFileSizeHigh) << 32) | fileInfo.nFileSizeLow;
			FILE_BASIC_INFO basic {};
			NetworkPublishScan::LargeFile version;
			const bool cache = size >= 1024 * 1024 && GetFileInformationByHandleEx(raw, FileBasicInfo, &basic, sizeof(basic))
				&& basic.ChangeTime.QuadPart && (fileInfo.nFileIndexHigh || fileInfo.nFileIndexLow);
			if (cache)
			{
				version.Revision = { fileInfo.dwVolumeSerialNumber,
					(uint64_t(fileInfo.nFileIndexHigh) << 32) | fileInfo.nFileIndexLow, size,
					uint64_t(basic.ChangeTime.QuadPart), uint64_t(basic.LastWriteTime.QuadPart) };
				const auto found = scan.LargeFiles.find(path);
				if (found != scan.LargeFiles.end() && found->second.Revision == version.Revision)
					return found->second.Digest;
			}
			if (!scan.Algorithm && BCryptOpenAlgorithmProvider(&scan.Algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
				throw std::runtime_error("cannot initialize publish digest");
			BCRYPT_HASH_HANDLE hash = nullptr;
			if (BCryptCreateHash(scan.Algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0)
				throw std::runtime_error("cannot create publish digest");
			std::unique_ptr<void, decltype(&BCryptDestroyHash)> release(hash, BCryptDestroyHash);
			std::array<uint8_t, 65536> buffer;
			uint64_t total = 0;
			for (;;)
			{
				DWORD n = 0;
				if (!ReadFile(raw, buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr))
					throw std::runtime_error("cannot read publish file");
				if (!n) break;
				if ((total += n) > size || BCryptHashData(hash, buffer.data(), n, 0) < 0)
					throw std::runtime_error("publish file changed while hashing");
			}
			Crypto::Sha256Digest value;
			if (total != size || BCryptFinishHash(hash, value.Bytes, sizeof(value.Bytes), 0) < 0)
				throw std::runtime_error("incomplete publish digest");
			version.Digest = Crypto::Sha256Hex(value);
			if (cache) scan.LargeFiles[path] = version;
			return version.Digest;
		}

		using FileList = std::vector<std::string>;

		std::string Stamp(FileList& files)
		{
			std::sort(files.begin(), files.end());
			std::string all;
			for (const auto& entry : files)
			{
				all += entry;
				all.push_back('\0');
			}
			return Crypto::Sha256Hex(Crypto::Sha256(reinterpret_cast<const uint8_t*>(all.data()), all.size()));
		}

		// Iterate actual files rather than opening paths supplied by a modifiable
		// inventory. This also invalidates unlisted additions and renamed files.
		template<typename Visit>
		void VisitFiles(const fs::path& root, Visit visit)
		{
			if (!PlainDirectory(root)) throw std::runtime_error("invalid publish directory");
			for (const auto& item : fs::recursive_directory_iterator(root))
			{
				const auto attributes = GetFileAttributesW(item.path().c_str());
				if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
					throw std::runtime_error("unavailable or linked publish input");
				if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) visit(item);
			}
		}

		std::string OutputStamp(NetworkPublishScan& scan, const fs::path& output)
		{
			if (output.filename() == "network.generated.json") return FileDigest(scan, output);
			if (!PlainDirectory(output.parent_path().parent_path()) || !PlainDirectory(output.parent_path()))
				throw std::runtime_error("invalid publish output parent");
			FileList files;
			VisitFiles(output, [&](const fs::directory_entry& item)
			{
				files.push_back(item.path().lexically_relative(output).generic_u8string() + "="
					+ std::to_string(item.file_size()) + "=" + FileDigest(scan, item.path()));
			});
			return Stamp(files);
		}

		NetworkPublish::Inputs Inspect(const fs::path& root, const fs::path& module,
			const std::shared_ptr<NetworkPublishScan>& scan, const fs::path& output)
		{
			NetworkPublish::Inputs info;
			info.Project = root;
			if (root.empty()) return info;
			const auto manifestPath = root / "project.we.yaml";
			Asset::ProjectManifest manifest;
			std::string error;
			if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error)) return info;
			info.Startup = manifest.StartScene;
			const auto server = module.parent_path().parent_path();
			const auto origin = server / "Game.source";
			std::ifstream receipt(origin);
			std::getline(receipt, info.Origin);
			std::error_code ec;
			info.Module = !module.empty() && fs::is_regular_file(module, ec) && !info.Origin.empty();
			const auto protocol = root / "network.protocol.json";
			const auto services = root / "network.services.json";
			const auto generated = root / "network.generated.json";
			info.Services = fs::is_regular_file(services, ec);
			info.Protocol = fs::is_regular_file(protocol, ec);
			info.Generated = fs::is_regular_file(generated, ec);
			const auto generatedTime = fs::last_write_time(generated, ec);
			info.ProtocolOld = info.Generated && info.Protocol && fs::last_write_time(protocol, ec) > generatedTime;
			FileList inputs;
			const auto add = [&](const fs::path& path)
			{
				inputs.push_back(path.generic_u8string() + "=" + FileDigest(*scan, path));
			};
			const auto visit = [&](const fs::directory_entry& item)
			{
				if (scan) add(item.path());
				auto ext = item.path().extension().u8string();
				std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
				if (info.Generated && (ext == ".luau" || ext == ".lua" || ext == ".h" || ext == ".hpp" || ext == ".cpp"
					|| ext == ".cc" || ext == ".cxx" || ext == ".hh" || ext == ".hxx"))
					info.ProtocolOld |= item.last_write_time() > generatedTime;
			};

			// The network cooker requires a project-local assets tree. Never walk
			// the project root (which also contains local/network-publish).
			const auto assets = root / "assets";
			if (fs::exists(root / "src")) VisitFiles(root / "src", visit);
			if (!scan)
			{
				// Idle display only needs the @net annotation timestamps.
				if (PlainDirectory(assets) && fs::exists(assets / "scripts")) VisitFiles(assets / "scripts", visit);
				return info;
			}
			VisitFiles(assets, visit);
			const auto bin = EditorBin();
			const auto runtime = bin.parent_path().parent_path() / "Runtime" / bin.filename();
			for (const auto& path : { manifestPath, module, origin, protocol, services, generated, server / "Game.requested",
				server / "WorldServer.exe", server / "WorldRuntime.dll" })
				if (fs::exists(path)) add(path);
			const auto repo = fs::u8path(WLD_REPO_ROOT);
			const auto pluginBin = fs::path(WLD_OUTPUT_DIR) / "bin" / WLD_BUILD_TYPE / "plugins" / WLD_BUILD_TYPE;
			const auto addTree = [&](const fs::path& folder)
			{
				if (fs::exists(folder)) VisitFiles(folder, [&](const fs::directory_entry& item) { add(item.path()); });
			};
			for (const auto& path : { root / "plugins", root / pluginBin, repo / "plugins", repo / pluginBin }) addTree(path);
			// PackageRole also ships the pinned notices. Only client and listen-host
			// cooks consume the engine presentation assets and distribution shaders.
			for (const auto* name : { "tools/network/CompileProtocol.py", "tools/network/PackageRole.py",
				"vendor/NetworkDependencies.md", "third_party/libdatachannel/LICENSE",
				"third_party/libdatachannel/deps/libjuice/LICENSE", "third_party/libdatachannel/deps/usrsctp/LICENSE.md",
				"third_party/libdatachannel/deps/plog/LICENSE", "third_party/mbedtls/LICENSE", "third_party/mbedtls/framework/LICENSE" })
				if (fs::exists(repo / name)) add(repo / name);
			if (scan->Presentation)
			{
				for (const auto& path : { runtime / "Runtime.exe", runtime / "WorldRuntime.dll" })
					if (fs::exists(path)) add(path);
				addTree(runtime / "bin/online");
				addTree(fs::path(WLD_WORLD_DIR) / "assets/shaders");
				addTree(fs::path(WLD_WORLD_DIR) / "content");
			}
			info.Stamp = Stamp(inputs);
			if (!output.empty()) info.OutputStamp = OutputStamp(*scan, output);
			return info;
		}

		bool SameFileBytes(const fs::path& left, const fs::path& right)
		{
			if (!fs::is_regular_file(left) || !fs::is_regular_file(right) || fs::file_size(left) != fs::file_size(right)) return false;
			std::ifstream a(left, std::ios::binary), b(right, std::ios::binary);
			std::array<char, 65536> one {}, two {};
			if (!a || !b) return false;
			do
			{
				a.read(one.data(), one.size());
				b.read(two.data(), two.size());
				if (a.gcount() != b.gcount() || !std::equal(one.begin(), one.begin() + a.gcount(), two.begin())) return false;
			} while (a && b);
			return a.eof() && b.eof() && !a.bad() && !b.bad();
		}

		bool ReadInventory(Result& result, const std::string& role, const std::string& module, NetworkPublishScan& scan)
		{
			const auto path = result.Output / "network.files.json";
			if (!PlainDirectory(result.Output) || (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
				return false;
			// The cooker wrote a shallow v1 document. Bound reads and nesting before
			// entering the general recursive JSON reader, even on a modified output.
			const auto length = fs::file_size(path);
			if (!length || length > 32 * 1024 * 1024) return false;
			std::ifstream file(path, std::ios::binary);
			std::string bytes(static_cast<size_t>(length), '\0');
			if (!file.read(bytes.data(), static_cast<std::streamsize>(length))) return false;
			int depth = 0;
			bool quoted = false, escaped = false;
			for (char c : bytes)
			{
				if (escaped) escaped = false;
				else if (quoted && c == '\\') escaped = true;
				else if (c == '"') quoted = !quoted;
				else if (!quoted && (c == '{' || c == '[') && ++depth > 3) return false;
				else if (!quoted && (c == '}' || c == ']') && --depth < 0) return false;
			}
			std::string error;
			const auto data = Json::Parse(bytes, &error);
			if (!data || !data->Find("version") || data->Find("version")->AsNumber() != 1) return false;
			const auto matches = [&](const char* key, const std::string& expected)
			{
				const auto* field = data->Find(key);
				return field && field->AsString() == expected;
			};
			const char* exe = role == "server" ? "WorldServer.exe" : "Runtime.exe";
			if (!matches("role", role) || !matches("module", module) || !matches("executable", exe)) return false;
			const auto* files = data->Find("files");
			const auto* archive = data->Find("archive");
			if (!files || !archive || files->type != Json::Type::Object || archive->type != Json::Type::Object) return false;
			for (const char* name : { exe, "bin/Game.dll", "WorldRuntime.dll", "network.wpak", "network.role" })
				if (!files->Find(name) || !fs::is_regular_file(result.Output / name)) return false;
			for (const char* name : { "network.role", "scripts/network.index", "network/levels.index", "network/protocol.index" })
				if (!archive->Find(name)) return false;
			if (fs::exists(result.Output / (role == "server" ? "Runtime.exe" : "WorldServer.exe"))) return false;
			std::ifstream marker(result.Output / "network.role");
			std::string actualRole;
			if (!std::getline(marker, actualRole) || actualRole != role) return false;
			FileList expected;
			expected.push_back("network.files.json=" + std::to_string(length) + "="
				+ Crypto::Sha256Hex(Crypto::Sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())));
			for (const auto& entry : files->Object)
			{
				const auto* size = entry.second.Find("bytes");
				const auto* digest = entry.second.Find("sha256");
				const auto count = size ? size->AsNumber(-1) : -1;
				if (!digest || digest->AsString().size() != 64 || !std::isfinite(count) || count < 0
					|| count > 9007199254740991.0 || std::floor(count) != count) return false;
				expected.push_back(entry.first + "=" + std::to_string(static_cast<uint64_t>(count)) + "=" + digest->AsString());
			}
			result.OutputStamp = Stamp(expected);
			if (result.OutputStamp != OutputStamp(scan, result.Output)) return false;
			std::error_code ec;
			const auto package = Vfs::PackageProvider::Open(result.Output / "network.wpak", ec);
			if (!package || ec) return false;
			for (const auto& entry : archive->Object)
			{
				const auto* size = entry.second.Find("bytes");
				const auto* digest = entry.second.Find("sha256");
				std::vector<uint8_t> bytes;
				if (!size || !digest || !package->Open(entry.first, bytes, ec) || ec ||
					size->AsNumber(-1) != static_cast<double>(bytes.size()) || digest->AsString() != Crypto::Sha256Hex(bytes)) return false;
			}
			result.Files = files->Object.size();
			result.Entries = archive->Object.size();
			for (const auto& item : archive->Object)
				if (item.first.compare(0, 8, "scripts/") == 0 && item.first != "scripts/network.index") ++result.Scripts;
			return true;
		}

		Result Execute(fs::path root, bool compile, int selection, bool native, const std::atomic_bool& stop,
			NetworkPublishScan& scan)
		{
			std::error_code ec;
			if (root.empty() || !fs::is_regular_file(root / "project.we.yaml", ec)) return { Error::Project };
			root = fs::canonical(root, ec);
			if (ec || root == root.root_path()) return { Error::Project };
			if (root.filename().empty()) root = root.parent_path();
			fs::path python;
#ifdef WLD_PUBLISH_PYTHON
			python = fs::u8path(WLD_PUBLISH_PYTHON);
#endif
			if (!TrustedFile(python, root)) return { Error::Python };
			const auto tools = fs::u8path(WLD_REPO_ROOT) / "tools/network";
			const auto protocol = tools / "CompileProtocol.py";
			const auto publish = tools / "PackageRole.py";
			if (!TrustedFile(protocol, root) || (!compile && !TrustedFile(publish, root))) return { Error::Tool };
			if (compile)
			{
				const auto generated = root / "network.generated.json";
				if (fs::exists(generated) && (GetFileAttributesW(generated.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
					return { Error::Destination };
				Result result { Run(python, protocol, root, {}, Error::Protocol, stop) };
				if (result.Failure == Error::None && fs::is_regular_file(generated)) result.Output = generated;
				return result;
			}

			const auto bin = EditorBin();
			if (bin.empty()) return { Error::Build };
			const auto build = bin.parent_path().parent_path();
			const auto server = build / "Server" / bin.filename() / "WorldServer.exe";
			const auto runtime = build / "Runtime" / bin.filename() / "Runtime.exe";
			const auto origin = server.parent_path() / "Game.source";
			const auto requested = server.parent_path() / "Game.requested";
			if (!TrustedFile(server, root) || !TrustedFile(origin, root)
				|| !TrustedFile(requested, root)
				|| !TrustedFile(server.parent_path() / "bin/Game.dll", root)
				|| !TrustedFile(server.parent_path() / "WorldRuntime.dll", root)
				|| (selection != 2 && (!TrustedFile(runtime, root) || !TrustedFile(runtime.parent_path() / "WorldRuntime.dll", root))))
				return { Error::Build };
			// Give a specific diagnosis for a wrong build. PackageRole still checks
			// provenance and native source timestamps immediately before cooking.
			std::ifstream marker(origin), configured(requested);
			std::string source, expected;
			if (!std::getline(marker, source) || !std::getline(configured, expected) || expected != source || (native
				? source == "skeleton" || !fs::equivalent(fs::u8path(source), root, ec)
				: source != "skeleton")) return { Error::Module };

			const std::string role = selection == 0 ? "client" : selection == 1 ? "host" : "server";
			const std::string module = native ? "native" : "skeleton";
			auto parent = root;
			for (const char* name : { "local", "network-publish" })
			{
				parent /= name;
				fs::create_directory(parent, ec);
				if (ec || !PlainDirectory(parent)) return { Error::Destination };
			}
			const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
			Result result;
			result.Output = parent / (role + "-" + std::to_string(stamp) + "-" + std::to_string(GetCurrentProcessId()));
			if (GetFileAttributesW(result.Output.c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND)
				return { Error::Destination };
			auto options = L" --role " + fs::u8path(role).wstring() + L" --module " + fs::u8path(module).wstring()
				+ L" --server " + Quote(server) + L" --output " + Quote(result.Output);
			if (role != "server") options += L" --runtime " + Quote(runtime);
			result.Failure = Run(python, publish, root, options, Error::Package, stop);
			if (result.Failure == Error::Package)
			{
				// Distinguish stale annotations without relaying arbitrary tool output.
				if (Run(python, protocol, root, L" --check", Error::Protocol, stop) == Error::Protocol)
					return { Error::Protocol };
			}
			if (result.Failure != Error::None) return { result.Failure };
			if (!ReadInventory(result, role, module, scan)
				|| !SameFileBytes(server.parent_path() / "bin/Game.dll", result.Output / "bin/Game.dll")
				|| !SameFileBytes(role == "server" ? server : runtime, result.Output / (role == "server" ? "WorldServer.exe" : "Runtime.exe")))
				return { Error::Inventory };
			return result;
		}
	}

	NetworkPublish::NetworkPublish()
	{
		const auto bin = EditorBin();
		if (!bin.empty()) m_Module = bin.parent_path().parent_path() / "Server" / bin.filename() / "bin/Game.dll";
	}

	NetworkPublish::~NetworkPublish()
	{
		m_Stop = true;
		if (m_Work.valid()) m_Work.wait();
	}

	void NetworkPublish::Submit(bool compile, int role, bool native)
	{
		if (Busy() || role < 0 || role > 2) return;
		m_Project = Paths::ProjectDir();
		m_Phase = compile ? Phase::Compiling : Phase::Publishing;
		m_Result = {};
		m_Stop = false;
		try
		{
			++m_Revision;
			m_Scan = std::make_shared<NetworkPublishScan>();
			m_Scan->Presentation = !compile && role != 2;
			m_Work = std::async(std::launch::async, [this, project = m_Project, module = m_Module, compile, role, native, scan = m_Scan]()
			{
				try
				{
					const auto before = compile ? Inputs{} : Inspect(project, module, scan, {});
					auto result = Execute(project, compile, role, native, m_Stop, *scan);
					if (result.Failure != Error::None) return result;
					if (result.Output.empty()) return Result{ Error::Inventory };
					if (compile)
					{
						const auto after = Inspect(project, module, scan, result.Output);
						result.Stamp = after.Stamp;
						result.OutputStamp = after.OutputStamp;
					}
					else result.Stamp = before.Stamp;
					if (result.Stamp.empty() || result.OutputStamp.empty()) return Result{ Error::Inventory };
					return result;
				}
				catch (const std::exception&) { return Result{ Error::Inventory }; }
			});
		}
		catch (const std::exception&)
		{
			m_Phase = Phase::Failed;
			m_Result.Failure = Error::Launch;
		}
	}

	void NetworkPublish::Poll()
	{
		if (!m_Project.empty() && m_Project != Paths::ProjectDir()) m_Stop = true;
		if (Busy())
		{
			if (m_Work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
			try { m_Result = m_Work.get(); }
			catch (const std::exception&) { m_Result.Failure = Error::Launch; }
			m_NextCheck = {};
			m_Phase = m_Result.Failure != Error::None ? Phase::Failed
				: m_Phase == Phase::Compiling ? Phase::Compiled : Phase::Published;
		}
		if (m_Stop.load() && m_Phase != Phase::Ready) Reset();
		if (m_Inspection.valid() && m_Inspection.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			Inputs info;
			try { info = m_Inspection.get(); }
			catch (const std::exception&)
			{
				if (m_InspectRevision == m_Revision && (m_Phase == Phase::Published || m_Phase == Phase::Compiled))
					m_Phase = Phase::Stale;
			}
			if (m_InspectRevision == m_Revision && info.Project == Paths::ProjectDir())
			{
				m_Inputs = std::move(info);
				if ((m_Phase == Phase::Published || m_Phase == Phase::Compiled) &&
					(m_Result.Stamp != m_Inputs.Stamp || m_Result.OutputStamp != m_Inputs.OutputStamp))
					m_Phase = Phase::Stale;
			}
		}
		const auto now = std::chrono::steady_clock::now();
		if (!m_Inspection.valid() && (now >= m_NextCheck || m_Inputs.Project != Paths::ProjectDir()))
		{
			m_NextCheck = now + std::chrono::seconds(2);
			m_InspectRevision = m_Revision;
			const bool monitor = m_Phase == Phase::Published || m_Phase == Phase::Compiled;
			try { m_Inspection = std::async(std::launch::async, Inspect, Paths::ProjectDir(), m_Module,
				monitor ? m_Scan : nullptr, monitor ? m_Result.Output : fs::path{}); }
			catch (const std::exception&) { if (monitor) m_Phase = Phase::Stale; }
		}
	}

	std::string NetworkPublish::StatusText(bool dirty) const
	{
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto& info = m_Inputs;
		if (info.Project != Paths::ProjectDir()) return zh ? "正在检查发布输入…" : "Checking saved inputs…";
		std::string status = dirty ? (zh ? "规则草稿未保存" : "Unsaved rules")
			: info.Protocol ? (zh ? "规则已保存" : "Rules saved") : (zh ? "无规则文件" : "No rules file");
		status += !info.Generated ? (zh ? " · 未生成协议" : " · No generated protocol")
			: info.ProtocolOld || dirty ? (zh ? " · 协议需复核" : " · Recheck protocol") : (zh ? " · 已有生成协议" : " · Protocol generated");
		status += info.Module ? (zh ? " · 已构建模块 " : " · Built module ") + info.Origin : (zh ? " · 缺少已构建模块" : " · Missing built module");
		return status;
	}

	void NetworkPublish::Reset()
	{
		if (Busy()) return;
		++m_Revision;
		m_Phase = Phase::Ready;
		m_Scan.reset();
		m_Result = {};
	}
}
