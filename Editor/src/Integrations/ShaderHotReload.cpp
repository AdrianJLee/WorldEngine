#include "Integrations/ShaderHotReload.h"

#include "World/Core/Log.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialSurfaceRuntime.h"
#include "World/Renderer/Renderer.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <utility>

namespace World::Editor
{
	namespace
	{
		bool BackendIsVulkan()
		{
			std::string name = Renderer::GetBackendName();
			std::transform(name.begin(), name.end(), name.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return name.find("vulkan") != std::string::npos;
		}

		bool IsLibraryShaderPath(const std::string& normalized)
		{
			std::string lowered = normalized;
			std::replace(lowered.begin(), lowered.end(), '\\', '/');
			std::transform(lowered.begin(), lowered.end(), lowered.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			const std::string extension = ".slang";
			if (lowered.size() <= extension.size()
				|| lowered.compare(lowered.size() - extension.size(), extension.size(), extension) != 0)
				return false;
			const std::string marker = "shaders/lib/";
			std::size_t at = lowered.find(marker);
			while (at != std::string::npos)
			{
				if (at == 0 || lowered[at - 1] == '/')
					return true;
				at = lowered.find(marker, at + 1);
			}
			return false;
		}

		std::vector<std::filesystem::path> SurfaceIncludeRoots(const std::filesystem::path& contentRoot,
			const std::string& shaderLogicalPath)
		{
			std::vector<std::filesystem::path> roots;
			const auto add = [&roots](const std::filesystem::path& candidate)
			{
				if (candidate.empty())
					return;
				std::error_code error;
				if (!std::filesystem::is_directory(candidate, error))
					return;
				const std::filesystem::path absolute = std::filesystem::absolute(candidate, error);
				if (error || absolute.empty())
					return;
				const std::filesystem::path normalized = absolute.lexically_normal();
				if (std::find(roots.begin(), roots.end(), normalized) == roots.end())
					roots.push_back(normalized);
			};
			const std::filesystem::path shaderFile(shaderLogicalPath);
			add((shaderFile.is_absolute() ? shaderFile : contentRoot / shaderFile).parent_path());
			add(contentRoot / "shaders");
			return roots;
		}

		std::string FirstDiagnosticText(const SurfaceCompileResult& result)
		{
			const SurfaceDiagnostic* chosen = nullptr;
			for (const SurfaceDiagnostic& diagnostic : result.Diagnostics)
			{
				if (diagnostic.Severity == "error")
				{
					chosen = &diagnostic;
					break;
				}
			}
			if (!chosen && !result.Diagnostics.empty())
				chosen = &result.Diagnostics.front();
			if (chosen)
			{
				std::string text = chosen->Severity.empty() ? std::string("error") : chosen->Severity;
				text += ": ";
				if (chosen->InUserSource && chosen->Line > 0)
				{
					char position[64] = {};
					std::snprintf(position, sizeof(position), "line %u:%u  ",
						static_cast<unsigned>(chosen->Line), static_cast<unsigned>(chosen->Column));
					text += position;
				}
				text += chosen->Message;
				return text;
			}
			std::string raw = result.RawToolOutput;
			const std::size_t newline = raw.find_first_of("\r\n");
			if (newline != std::string::npos)
				raw.erase(newline);
			if (!raw.empty())
				return raw;
			return "the compiler returned no diagnostics";
		}
	}

	ShaderHotReload::~ShaderHotReload()
	{
		Shutdown();
	}

	void ShaderHotReload::Enqueue(const std::string& logicalPath)
	{
		const std::string key = MaterialLibrary::NormalizePath(logicalPath);
		if (key.empty())
			return;
		if (IsLibraryShaderPath(key))
		{
			WLD_CORE_INFO("[shader-hot-reload] skipped key='{0}' (material library file, not a surface)", key);
			return;
		}

		CompileRequest request;
		request.LogicalPath = key;
		request.Backend = BackendIsVulkan()
			? SurfaceShaderBackend::VulkanSpirV : SurfaceShaderBackend::OpenGLSpirV;
		request.IncludeRoots = SurfaceIncludeRoots(Paths::AssetRoot(), key);
		{
			std::vector<uint8_t> bytes;
			std::string readError;
			if (!ReadAssetBytes(key, bytes, &readError))
			{
				WLD_CORE_WARN("[shader-hot-reload] compile failed key='{0}': {1}", key,
					readError.empty() ? std::string("cannot read the shader source") : readError);
				return;
			}
			request.Source.assign(bytes.begin(), bytes.end());
		}

		bool superseded = false;
		bool startedWorker = false;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (m_Shutdown)
				return;
			request.Serial = ++m_Serial;
			const auto existing = m_Pending.find(key);
			if (existing != m_Pending.end())
			{
				existing->second = std::move(request);
				superseded = true;
			}
			else
			{
				m_Pending.emplace(key, std::move(request));
				m_PendingOrder.push_back(key);
			}
			if (!m_Worker.joinable())
			{
				m_Worker = std::thread([this] { WorkerLoop(); });
				startedWorker = true;
			}
		}
		if (superseded)
			WLD_CORE_INFO("[shader-hot-reload] merged key='{0}' (supersedes the queued request)", key);
		else
			WLD_CORE_INFO("[shader-hot-reload] queued key='{0}'", key);
		if (startedWorker)
			WLD_CORE_INFO("[shader-hot-reload] compile worker started");
		m_Cv.notify_one();
	}

	void ShaderHotReload::Pump()
	{
		std::vector<CompileOutcome> ready;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			while (!m_ReadyOrder.empty())
			{
				const std::string key = m_ReadyOrder.front();
				m_ReadyOrder.pop_front();
				const auto found = m_Ready.find(key);
				if (found == m_Ready.end())
					continue;
				ready.push_back(std::move(found->second));
				m_Ready.erase(found);
			}
		}
		for (const CompileOutcome& outcome : ready)
		{
			if (!outcome.Success)
			{
				WLD_CORE_WARN("[shader-hot-reload] compile failed key='{0}': {1}",
					outcome.LogicalPath, outcome.Error);
				continue;
			}
			const MaterialSurfaceRuntime::InstallResult install =
				MaterialSurfaceRuntime::Install(outcome.LogicalPath, outcome.Artifact);
			if (!install.Success)
			{
				WLD_CORE_WARN("[shader-hot-reload] install rejected key='{0}': {1}",
					outcome.LogicalPath, install.Error);
				continue;
			}
			const std::size_t version = MaterialSurfaceRuntime::PublishedVersion(outcome.LogicalPath);
			WLD_CORE_INFO("[shader-hot-reload] installed key='{0}' v{1} ({2:.1f} ms)",
				outcome.LogicalPath, version, outcome.ElapsedMilliseconds);
		}
	}

	void ShaderHotReload::Shutdown()
	{
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (m_Shutdown)
				return;
			m_Shutdown = true;
		}
		m_Cv.notify_all();
		if (m_Worker.joinable())
			m_Worker.join();
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Pending.clear();
		m_PendingOrder.clear();
		m_Ready.clear();
		m_ReadyOrder.clear();
	}

	void ShaderHotReload::WorkerLoop()
	{
		for (;;)
		{
			CompileRequest request;
			{
				std::unique_lock<std::mutex> lock(m_Mutex);
				m_Cv.wait(lock, [this] { return m_Shutdown || !m_Pending.empty(); });
				if (m_Shutdown)
					return;
				if (m_PendingOrder.empty())
				{
					m_Pending.clear();
					continue;
				}
				const std::string frontKey = m_PendingOrder.front();
				m_PendingOrder.pop_front();
				const auto found = m_Pending.find(frontKey);
				if (found == m_Pending.end())
					continue;
				request = std::move(found->second);
				m_Pending.erase(found);
			}

			CompileOutcome outcome;
			outcome.Serial = request.Serial;
			outcome.LogicalPath = request.LogicalPath;
			try
			{
				const SurfaceCompileResult result = MaterialSurfaceCompiler::CompileSurface(
					request.Source, request.LogicalPath, request.Backend, request.IncludeRoots);
				outcome.Success = result.Success;
				outcome.Artifact = result.Artifact;
				outcome.ElapsedMilliseconds = result.ElapsedMilliseconds;
				if (!result.Success)
					outcome.Error = FirstDiagnosticText(result);
			}
			catch (const std::exception& exception)
			{
				outcome.Success = false;
				outcome.Error = std::string("compile threw: ") + exception.what();
			}
			catch (...)
			{
				outcome.Success = false;
				outcome.Error = "compile threw an unknown exception";
			}

			bool dropped = false;
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				if (m_Shutdown)
					return;
				if (m_Pending.find(request.LogicalPath) != m_Pending.end())
				{
					dropped = true;
				}
				else
				{
					const std::string& key = request.LogicalPath;
					const auto ready = m_Ready.find(key);
					if (ready == m_Ready.end())
					{
						m_Ready.emplace(key, std::move(outcome));
						m_ReadyOrder.push_back(key);
					}
					else
					{
						ready->second = std::move(outcome);
					}
				}
			}
			if (dropped)
				WLD_CORE_INFO("[shader-hot-reload] dropped key='{0}' (a newer request superseded it)",
					request.LogicalPath);
		}
	}
}
