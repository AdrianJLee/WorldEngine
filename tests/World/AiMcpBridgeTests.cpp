#include "World/Ai/CommandRegistry.h"
#include "World/WUI/WuiJson.h"

#include "../../Launcher/WeMcp/src/McpServer.h"
#include "../../Launcher/WeMcp/src/McpProtocol.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(expr) \
	do { \
		if (!(expr)) { \
			std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
			std::exit(1); \
		} \
	} while (false)

int main()
{
	using namespace World::Mcp;
	using namespace World::Wui;

	std::printf("Running WorldAiMcpBridgeTests...\n");

	McpServer server;

	{
		const std::string initReq = "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"initialize\",\"params\":{}}";
		const std::string initResp = server.HandleMessage(initReq);
		CHECK(!initResp.empty());

		auto json = JsonValue::Parse(initResp, nullptr);
		CHECK(json.has_value());
		const auto* res = json->Find("result");
		CHECK(res != nullptr);
		const auto* serverInfo = res->Find("serverInfo");
		CHECK(serverInfo != nullptr);
		CHECK(serverInfo->Find("name")->AsString() == "worldengine-mcp");

		const auto* caps = res->Find("capabilities");
		CHECK(caps != nullptr);
		const auto* toolsCap = caps->Find("tools");
		CHECK(toolsCap != nullptr);
		CHECK(toolsCap->Find("listChanged")->AsBool() == true);

		const auto* resCap = caps->Find("resources");
		CHECK(resCap != nullptr);
		CHECK(resCap->Find("listChanged")->AsBool() == true);
	}

	{
		server.SetCurrentRole("");
		const std::string listReq = "{\"jsonrpc\":\"2.0\",\"id\":\"2\",\"method\":\"tools/list\",\"params\":{}}";
		const std::string listResp = server.HandleMessage(listReq);
		auto json = JsonValue::Parse(listResp, nullptr);
		CHECK(json.has_value());
		const auto* tools = json->Find("result")->Find("tools");
		CHECK(tools != nullptr && tools->type == JsonValue::Type::Array);

		bool foundSessionOpen = false;
		bool foundPlaytestRun = false;
		for (const auto& t : tools->Array)
		{
			const std::string name = t.Find("name")->AsString();
			if (name == "session.open") foundSessionOpen = true;
			if (name == "playtest.run") foundPlaytestRun = true;
		}
		CHECK(foundSessionOpen);
		CHECK(!foundPlaytestRun);
	}

	{
		const std::string callReq = "{\"jsonrpc\":\"2.0\",\"id\":\"3\",\"method\":\"tools/call\",\"params\":{\"name\":\"session.open\",\"arguments\":{\"role\":\"qa\",\"task\":\"TEST-QA\"}}}";
		bool notifyChanged = false;
		const std::string callResp = server.HandleMessage(callReq, &notifyChanged);
		CHECK(!callResp.empty());
		CHECK(notifyChanged == true);
		CHECK(server.GetCurrentRole() == "qa");

		auto json = JsonValue::Parse(callResp, nullptr);
		CHECK(json.has_value());
		const auto* res = json->Find("result");
		CHECK(res != nullptr);
		const auto* isErr = res->Find("isError");
		CHECK(isErr && !isErr->AsBool());
	}

	{
		const std::string listReq = "{\"jsonrpc\":\"2.0\",\"id\":\"4\",\"method\":\"tools/list\",\"params\":{}}";
		const std::string listResp = server.HandleMessage(listReq);
		auto json = JsonValue::Parse(listResp, nullptr);
		CHECK(json.has_value());
		const auto* tools = json->Find("result")->Find("tools");
		CHECK(tools != nullptr);

		bool foundPlaytest = false;
		bool foundProjectValidate = false;
		bool foundChangesetBegin = false;
		for (const auto& t : tools->Array)
		{
			const std::string name = t.Find("name")->AsString();
			if (name == "playtest.run") foundPlaytest = true;
			if (name == "project.validate") foundProjectValidate = true;
			if (name == "changeset.begin") foundChangesetBegin = true;
		}
		CHECK(foundPlaytest);
		CHECK(foundProjectValidate);
		CHECK(!foundChangesetBegin);
	}

	{
		const std::string pingReq = "{\"jsonrpc\":\"2.0\",\"id\":\"5\",\"method\":\"ping\",\"params\":{}}";
		const std::string pingResp = server.HandleMessage(pingReq);
		auto json = JsonValue::Parse(pingResp, nullptr);
		CHECK(json.has_value());
		CHECK(json->Find("result") != nullptr);
	}

	{
		const std::string intIdReq = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
		const std::string intIdResp = server.HandleMessage(intIdReq);
		auto json = JsonValue::Parse(intIdResp, nullptr);
		CHECK(json.has_value());
		const auto* idNode = json->Find("id");
		CHECK(idNode != nullptr && idNode->type == JsonValue::Type::Number);
		CHECK(static_cast<int>(idNode->AsNumber()) == 1);
	}

	{
		server.SetCurrentRole("producer");
		const std::string listReq = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\",\"params\":{}}";
		const std::string listResp = server.HandleMessage(listReq);
		auto json = JsonValue::Parse(listResp, nullptr);
		CHECK(json.has_value());
		const auto* tools = json->Find("result")->Find("tools");
		CHECK(tools != nullptr && !tools->Array.empty());
		bool foundAssetImport = false;
		for (const auto& t : tools->Array)
		{
			const auto* schema = t.Find("inputSchema");
			CHECK(schema != nullptr && schema->type == JsonValue::Type::Object);
			const auto* typeField = schema->Find("type");
			CHECK(typeField != nullptr && typeField->AsString() == "object");
			CHECK(schema->Find("properties") != nullptr);
			if (t.Find("name")->AsString() == "asset.import")
				foundAssetImport = true;
		}
		CHECK(foundAssetImport);
	}

	{
		const std::string resListReq = "{\"jsonrpc\":\"2.0\",\"id\":\"res_list_1\",\"method\":\"resources/list\",\"params\":{}}";
		const std::string resListResp = server.HandleMessage(resListReq);
		auto json = JsonValue::Parse(resListResp, nullptr);
		CHECK(json.has_value());
		const auto* resArr = json->Find("result")->Find("resources");
		CHECK(resArr != nullptr && resArr->type == JsonValue::Type::Array);

		bool foundProj = false;
		bool foundSchemas = false;
		bool foundStubs = false;
		bool foundGroups = false;
		for (const auto& item : resArr->Array)
		{
			const std::string uri = item.Find("uri")->AsString();
			if (uri == "worldengine://project/info") foundProj = true;
			if (uri == "worldengine://schemas") foundSchemas = true;
			if (uri == "worldengine://api/stubs") foundStubs = true;
			if (uri == "worldengine://tool-groups") foundGroups = true;
		}
		CHECK(foundProj && foundSchemas && foundStubs && foundGroups);
	}

	{
		const std::string readReq = "{\"jsonrpc\":\"2.0\",\"id\":\"res_read_1\",\"method\":\"resources/read\",\"params\":{\"uri\":\"worldengine://project/info\"}}";
		const std::string readResp = server.HandleMessage(readReq);
		auto json = JsonValue::Parse(readResp, nullptr);
		CHECK(json.has_value());
		const auto* contents = json->Find("result")->Find("contents");
		CHECK(contents != nullptr && !contents->Array.empty());
		const std::string text = contents->Array[0].Find("text")->AsString();
		CHECK(text.find("engineVersion") != std::string::npos);

		const std::string readGrpReq = "{\"jsonrpc\":\"2.0\",\"id\":\"res_read_2\",\"method\":\"resources/read\",\"params\":{\"uri\":\"worldengine://tool-groups\"}}";
		const std::string readGrpResp = server.HandleMessage(readGrpReq);
		auto grpJson = JsonValue::Parse(readGrpResp, nullptr);
		CHECK(grpJson.has_value());
		const auto* grpContents = grpJson->Find("result")->Find("contents");
		CHECK(grpContents != nullptr && !grpContents->Array.empty());
		const std::string grpText = grpContents->Array[0].Find("text")->AsString();
		CHECK(grpText.find("core") != std::string::npos);

		const std::string readErrReq = "{\"jsonrpc\":\"2.0\",\"id\":\"res_read_err\",\"method\":\"resources/read\",\"params\":{\"uri\":\"worldengine://invalid\"}}";
		const std::string readErrResp = server.HandleMessage(readErrReq);
		auto errJson = JsonValue::Parse(readErrResp, nullptr);
		CHECK(errJson.has_value());
		CHECK(errJson->Find("error") != nullptr);
	}

	{
		server.SetCurrentRole("producer");
		server.ResetToolGroups();

		{
			const std::string listReq = "{\"jsonrpc\":\"2.0\",\"id\":\"grp_list_1\",\"method\":\"tools/list\",\"params\":{}}";
			const std::string listResp = server.HandleMessage(listReq);
			auto json = JsonValue::Parse(listResp, nullptr);
			CHECK(json.has_value());
			const auto* tools = json->Find("result")->Find("tools");
			bool foundVfx = false;
			for (const auto& t : tools->Array)
			{
				if (t.Find("name")->AsString() == "vfx.list") foundVfx = true;
			}
			CHECK(!foundVfx);
		}

		{
			bool notify = false;
			const std::string actReq = "{\"jsonrpc\":\"2.0\",\"id\":\"act_1\",\"method\":\"tools/call\",\"params\":{\"name\":\"manage_tools\",\"arguments\":{\"action\":\"activate\",\"group\":\"vfx\"}}}";
			const std::string actResp = server.HandleMessage(actReq, &notify);
			CHECK(notify == true);
			auto json = JsonValue::Parse(actResp, nullptr);
			CHECK(json.has_value());
			CHECK(!json->Find("result")->Find("isError")->AsBool());
		}

		{
			const std::string listReq = "{\"jsonrpc\":\"2.0\",\"id\":\"grp_list_2\",\"method\":\"tools/list\",\"params\":{}}";
			const std::string listResp = server.HandleMessage(listReq);
			auto json = JsonValue::Parse(listResp, nullptr);
			CHECK(json.has_value());
			const auto* tools = json->Find("result")->Find("tools");
			bool foundVfx = false;
			for (const auto& t : tools->Array)
			{
				if (t.Find("name")->AsString() == "vfx.list") foundVfx = true;
			}
			CHECK(foundVfx);
		}

		{
			bool notify = false;
			const std::string deactCoreReq = "{\"jsonrpc\":\"2.0\",\"id\":\"act_err\",\"method\":\"tools/call\",\"params\":{\"name\":\"manage_tools\",\"arguments\":{\"action\":\"deactivate\",\"group\":\"core\"}}}";
			const std::string deactCoreResp = server.HandleMessage(deactCoreReq, &notify);
			auto json = JsonValue::Parse(deactCoreResp, nullptr);
			CHECK(json.has_value());
			CHECK(json->Find("result")->Find("isError")->AsBool());
		}
	}

	{
		server.SetCurrentRole("producer");
		const std::string batchReq = R"raw({
			"jsonrpc": "2.0",
			"id": "batch_1",
			"method": "tools/call",
			"params": {
				"name": "batch_execute",
				"arguments": {
					"commands": [
						{ "tool": "project.validate", "params": {} },
						{ "tool": "schema.list", "params": {} }
					],
					"fail_fast": false
				}
			}
		})raw";

		bool notify = false;
		const std::string batchResp = server.HandleMessage(batchReq, &notify);
		CHECK(!batchResp.empty());

		auto json = JsonValue::Parse(batchResp, nullptr);
		CHECK(json.has_value());
		const auto* res = json->Find("result");
		CHECK(res != nullptr);
		CHECK(!res->Find("isError")->AsBool());

		const auto* contentArr = res->Find("content");
		CHECK(contentArr && !contentArr->Array.empty());
		const std::string payload = contentArr->Array[0].Find("text")->AsString();

		auto batchData = JsonValue::Parse(payload, nullptr);
		CHECK(batchData.has_value());
		CHECK(batchData->Find("total")->AsNumber() == 2);
		CHECK(batchData->Find("executed")->AsNumber() == 2);
		CHECK(batchData->Find("succeeded")->AsNumber() == 2);
		CHECK(batchData->Find("failed")->AsNumber() == 0);
	}

	{
		server.SetCurrentRole("producer");
		const std::string nestedReq = R"raw({
			"jsonrpc": "2.0",
			"id": "batch_nested",
			"method": "tools/call",
			"params": {
				"name": "batch_execute",
				"arguments": {
					"commands": [
						{ "tool": "batch_execute", "params": {} }
					]
				}
			}
		})raw";

		const std::string nestedResp = server.HandleMessage(nestedReq);
		auto json = JsonValue::Parse(nestedResp, nullptr);
		CHECK(json.has_value());
		const auto* contentArr = json->Find("result")->Find("content");
		CHECK(contentArr && !contentArr->Array.empty());
		const std::string text = contentArr->Array[0].Find("text")->AsString();
		CHECK(text.find("Nested batch_execute is not permitted") != std::string::npos);
	}

	std::printf("WorldAiMcpBridgeTests PASSED.\n"); fflush(stdout);
	std::quick_exit(0);
	return 0;
}
