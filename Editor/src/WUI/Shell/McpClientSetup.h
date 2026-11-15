#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World::Editor
{
    struct McpClientStatus
    {
        std::string Id;
        std::string Label;
        std::vector<std::filesystem::path> ConfigPaths;
        bool Installed = false;
        bool Configured = false;
        bool Toml = false;
    };

    // Locates Launcher/WeMcp/setup-mcp.ps1 in the engine tree or current project.
    std::filesystem::path FindMcpSetupScript();

    // Project-local directory that receives the setup and boot logs.
    std::filesystem::path McpLogDirectory();

    // Enumerates supported AI clients with install and configuration state.
    std::vector<McpClientStatus> EnumerateMcpClients();

    // Probes whether a local AI control channel accepts connections.
    bool McpControlChannelOnline(int port);
}
