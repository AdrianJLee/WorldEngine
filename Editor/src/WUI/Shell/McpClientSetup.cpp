#if defined(_WIN32)
#  include <winsock2.h>
#  include <ws2tcpip.h>
#endif

#include "wldpch.h"
#include "WUI/Shell/McpClientSetup.h"

#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifndef WLD_REPO_ROOT
#  define WLD_REPO_ROOT "."
#endif

namespace World::Editor
{
    namespace fs = std::filesystem;

    namespace
    {
        fs::path EnvDirectory(const char* name)
        {
            const char* value = std::getenv(name);
            if (!value || !*value)
                return {};
            return fs::u8path(value);
        }

        bool PathExists(const fs::path& path)
        {
            if (path.empty())
                return false;
            std::error_code ec;
            return fs::exists(path, ec);
        }

        bool DirectoryHasPrefix(const fs::path& directory, const std::string& prefix)
        {
            std::error_code ec;
            if (!fs::is_directory(directory, ec))
                return false;
            for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
            {
                const std::string name = it->path().filename().u8string();
                if (name.rfind(prefix, 0) == 0)
                    return true;
            }
            return false;
        }

        std::string ReadTextFile(const fs::path& path)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return {};
            std::ostringstream buffer;
            buffer << in.rdbuf();
            std::string text = buffer.str();
            if (text.size() >= 3 &&
                static_cast<unsigned char>(text[0]) == 0xEF &&
                static_cast<unsigned char>(text[1]) == 0xBB &&
                static_cast<unsigned char>(text[2]) == 0xBF)
            {
                text.erase(0, 3);
            }
            return text;
        }

        bool JsonHasServer(const fs::path& path, const std::string& serverName)
        {
            const std::string text = ReadTextFile(path);
            if (text.empty())
                return false;

            std::string error;
            const auto parsed = Wui::JsonValue::Parse(text, &error);
            if (!parsed)
                return false;

            const Wui::JsonValue* servers = parsed->Find("mcpServers");
            if (!servers || servers->type != Wui::JsonValue::Type::Object)
                return false;
            return servers->Find(serverName) != nullptr;
        }

        bool TomlHasServer(const fs::path& path, const std::string& serverName)
        {
            const std::string text = ReadTextFile(path);
            if (text.empty())
                return false;
            return text.find("[mcp_servers." + serverName + "]") != std::string::npos;
        }

        struct ClientSpec
        {
            const char* Id;
            const char* Label;
            bool Toml = false;
            std::vector<fs::path> ConfigPaths;
            std::vector<fs::path> InstallProbes;
        };

        std::vector<fs::path> CursorProbes(const fs::path& projectDir, const fs::path& profile)
        {
            std::vector<fs::path> probes = {
                projectDir / ".cursor",
                profile / ".cursor",
                EnvDirectory("LOCALAPPDATA") / "Programs" / "Cursor" / "Cursor.exe"
            };
            return probes;
        }

        bool AnyExists(const std::vector<fs::path>& paths)
        {
            return std::any_of(paths.begin(), paths.end(), [](const fs::path& p) { return PathExists(p); });
        }

        std::vector<ClientSpec> BuildCatalog(const fs::path& projectDir)
        {
            const fs::path profile = EnvDirectory("USERPROFILE");
            const fs::path roaming = EnvDirectory("APPDATA");
            const fs::path local = EnvDirectory("LOCALAPPDATA");

            std::vector<ClientSpec> catalog;

            ClientSpec cursor;
            cursor.Id = "cursor";
            cursor.Label = "Cursor";
            cursor.ConfigPaths = {
                projectDir / ".cursor" / "mcp.json",
                profile / ".cursor" / "mcp.json"
            };
            cursor.InstallProbes = CursorProbes(projectDir, profile);
            catalog.push_back(std::move(cursor));

            ClientSpec claude;
            claude.Id = "claude";
            claude.Label = "Claude Desktop";
            claude.ConfigPaths = { roaming / "Claude" / "claude_desktop_config.json" };
            claude.InstallProbes = {
                roaming / "Claude",
                local / "AnthropicClaude"
            };
            catalog.push_back(std::move(claude));

            ClientSpec codex;
            codex.Id = "codex";
            codex.Label = "Codex";
            codex.Toml = true;
            codex.ConfigPaths = { profile / ".codex" / "config.toml" };
            codex.InstallProbes = {
                profile / ".codex" / "config.toml",
                profile / ".codex"
            };
            catalog.push_back(std::move(codex));

            ClientSpec windsurf;
            windsurf.Id = "windsurf";
            windsurf.Label = "Windsurf";
            windsurf.ConfigPaths = { profile / ".codeium" / "windsurf" / "mcp_config.json" };
            windsurf.InstallProbes = {
                profile / ".codeium" / "windsurf",
                local / "Programs" / "Windsurf"
            };
            catalog.push_back(std::move(windsurf));

            ClientSpec cline;
            cline.Id = "cline";
            cline.Label = "VS Code (Cline)";
            cline.ConfigPaths = {
                roaming / "Code" / "User" / "globalStorage" / "saoudrizwan.claude-dev" / "settings" / "cline_mcp_settings.json"
            };
            cline.InstallProbes = {
                roaming / "Code" / "User" / "globalStorage" / "saoudrizwan.claude-dev"
            };
            catalog.push_back(std::move(cline));

            return catalog;
        }

#if defined(_WIN32)
        bool ProbeLoopback(int port, int timeoutMs)
        {
            static bool winsockReady = false;
            if (!winsockReady)
            {
                WSADATA data {};
                if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
                    return false;
                winsockReady = true;
            }

            SOCKET socketHandle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (socketHandle == INVALID_SOCKET)
                return false;

            u_long nonBlocking = 1;
            ioctlsocket(socketHandle, FIONBIO, &nonBlocking);

            sockaddr_in address {};
            address.sin_family = AF_INET;
            address.sin_port = htons(static_cast<unsigned short>(port));
            inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);

            bool online = false;
            if (connect(socketHandle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0)
            {
                online = true;
            }
            else if (WSAGetLastError() == WSAEWOULDBLOCK)
            {
                fd_set writable;
                fd_set errors;
                FD_ZERO(&writable);
                FD_ZERO(&errors);
                FD_SET(socketHandle, &writable);
                FD_SET(socketHandle, &errors);

                timeval timeout {};
                timeout.tv_sec = timeoutMs / 1000;
                timeout.tv_usec = (timeoutMs % 1000) * 1000;

                const int selected = select(0, nullptr, &writable, &errors, &timeout);
                if (selected > 0 && FD_ISSET(socketHandle, &writable) && !FD_ISSET(socketHandle, &errors))
                {
                    int socketError = 0;
                    int length = sizeof(socketError);
                    if (getsockopt(socketHandle, SOL_SOCKET, SO_ERROR,
                        reinterpret_cast<char*>(&socketError), &length) == 0 && socketError == 0)
                    {
                        online = true;
                    }
                }
            }

            closesocket(socketHandle);
            return online;
        }
#endif
    }

    fs::path FindMcpSetupScript()
    {
        std::vector<fs::path> candidates;
        const fs::path engineContent = World::Paths::EngineContentRoot();
        candidates.push_back(fs::path(WLD_REPO_ROOT) / "Launcher" / "WeMcp" / "setup-mcp.ps1");
        if (!engineContent.empty())
            candidates.push_back(engineContent.parent_path().parent_path() / "Launcher" / "WeMcp" / "setup-mcp.ps1");
        candidates.push_back(World::Paths::ProjectDir() / "Launcher" / "WeMcp" / "setup-mcp.ps1");

        std::error_code ec;
        fs::path cursor = fs::current_path(ec);
        for (int depth = 0; depth < 6 && !cursor.empty(); ++depth)
        {
            candidates.push_back(cursor / "Launcher" / "WeMcp" / "setup-mcp.ps1");
            if (!cursor.has_parent_path() || cursor == cursor.parent_path())
                break;
            cursor = cursor.parent_path();
        }

        for (const fs::path& candidate : candidates)
        {
            if (PathExists(candidate))
                return candidate;
        }
        return {};
    }

    fs::path McpLogDirectory()
    {
        return World::Paths::ProjectDir() / ".we" / "ai";
    }

    std::vector<McpClientStatus> EnumerateMcpClients()
    {
        std::vector<McpClientStatus> result;
        const fs::path projectDir = World::Paths::ProjectDir();
        const fs::path profile = EnvDirectory("USERPROFILE");
        const fs::path extensionRoot = profile / ".vscode" / "extensions";

        for (const ClientSpec& spec : BuildCatalog(projectDir))
        {
            McpClientStatus status;
            status.Id = spec.Id;
            status.Label = spec.Label;
            status.ConfigPaths = spec.ConfigPaths;
            status.Toml = spec.Toml;
            status.Installed = AnyExists(spec.InstallProbes);

            if (std::string(spec.Id) == "cline" && !status.Installed)
                status.Installed = DirectoryHasPrefix(extensionRoot, "saoudrizwan.claude-dev-");

            for (const fs::path& configPath : spec.ConfigPaths)
            {
                const bool configured = spec.Toml
                    ? TomlHasServer(configPath, "worldengine")
                    : JsonHasServer(configPath, "worldengine");
                if (configured)
                {
                    status.Configured = true;
                    break;
                }
            }

            result.push_back(std::move(status));
        }
        return result;
    }

    bool McpControlChannelOnline(int port)
    {
        if (port <= 0 || port > 65535)
            return false;

#if defined(_WIN32)
        using Clock = std::chrono::steady_clock;
        static int cachedPort = -1;
        static bool cachedOnline = false;
        static Clock::time_point cachedAt {};

        const Clock::time_point now = Clock::now();
        if (cachedPort == port && now - cachedAt < std::chrono::seconds(2))
            return cachedOnline;

        cachedPort = port;
        cachedOnline = ProbeLoopback(port, 80);
        cachedAt = now;
        return cachedOnline;
#else
        (void)port;
        return false;
#endif
    }
}
