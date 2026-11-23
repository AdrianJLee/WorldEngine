
#include "World/Script/Tooling/LuauCompletion.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using World::LuauCompletionIndex;
	using World::LuauCompletionItem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	std::string StubPath()
	{
		const std::filesystem::path assets(WLD_TEST_ASSETPATH);
		return (assets / "scripts" / "intermediate" / "WorldEngineAPI.luau").string();
	}

	bool HasName(const std::vector<LuauCompletionItem>& items, std::string_view name)
	{
		for (const LuauCompletionItem& item : items)
			if (item.Name == name)
				return true;
		return false;
	}

	const LuauCompletionItem* FindName(const std::vector<LuauCompletionItem>& items,
		std::string_view name)
	{
		for (const LuauCompletionItem& item : items)
			if (item.Name == name)
				return &item;
		return nullptr;
	}

	std::size_t CountKind(const std::vector<LuauCompletionItem>& items,
		LuauCompletionItem::KindType kind)
	{
		std::size_t count = 0;
		for (const LuauCompletionItem& item : items)
			if (item.Kind == kind)
				++count;
		return count;
	}

	bool AllOfKind(const std::vector<LuauCompletionItem>& items, LuauCompletionItem::KindType kind)
	{
		for (const LuauCompletionItem& item : items)
			if (item.Kind != kind)
				return false;
		return true;
	}

	std::string JoinNames(const std::vector<LuauCompletionItem>& items, std::size_t maxItems)
	{
		std::string result;
		for (std::size_t i = 0; i < items.size() && i < maxItems; ++i)
		{
			if (!result.empty())
				result += ", ";
			result += items[i].Name;
		}
		return result;
	}

	char LowerAscii(char c)
	{
		return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
	}

	int CompareIgnoreCase(std::string_view left, std::string_view right)
	{
		const std::size_t shared = left.size() < right.size() ? left.size() : right.size();
		for (std::size_t i = 0; i < shared; ++i)
		{
			const char a = LowerAscii(left[i]);
			const char b = LowerAscii(right[i]);
			if (a != b)
				return (a < b) ? -1 : 1;
		}
		if (left.size() == right.size())
			return 0;
		return (left.size() < right.size()) ? -1 : 1;
	}

	int KindRank(LuauCompletionItem::KindType kind)
	{
		switch (kind)
		{
			case LuauCompletionItem::KindType::Field: return 0;
			case LuauCompletionItem::KindType::Method: return 1;
			case LuauCompletionItem::KindType::Global: return 2;
			case LuauCompletionItem::KindType::Class: return 3;
			case LuauCompletionItem::KindType::Keyword: return 4;
		}
		return 5;
	}

	bool SortedByRules(const std::vector<LuauCompletionItem>& items)
	{
		for (std::size_t i = 1; i < items.size(); ++i)
		{
			const LuauCompletionItem& previous = items[i - 1];
			const LuauCompletionItem& current = items[i];
			const int previousRank = KindRank(previous.Kind);
			const int currentRank = KindRank(current.Kind);
			if (currentRank < previousRank)
				return false;
			if (currentRank == previousRank
				&& CompareIgnoreCase(previous.Name, current.Name) > 0)
				return false;
		}
		return true;
	}

	struct KindTotals
	{
		std::size_t Fields = 0;
		std::size_t Methods = 0;
		std::size_t Globals = 0;
		std::size_t Classes = 0;
		std::size_t Keywords = 0;
		std::size_t Receivers = 0;
	};

	KindTotals Tally(const LuauCompletionIndex& index)
	{
		KindTotals totals;
		std::vector<LuauCompletionItem> top;
		index.Query("", 0, top);
		for (const LuauCompletionItem& item : top)
		{
			switch (item.Kind)
			{
				case LuauCompletionItem::KindType::Field: ++totals.Fields; break;
				case LuauCompletionItem::KindType::Method: ++totals.Methods; break;
				case LuauCompletionItem::KindType::Global: ++totals.Globals; break;
				case LuauCompletionItem::KindType::Class: ++totals.Classes; break;
				case LuauCompletionItem::KindType::Keyword: ++totals.Keywords; break;
			}
		}
		for (const LuauCompletionItem& item : top)
		{
			if (item.Kind != LuauCompletionItem::KindType::Global
				&& item.Kind != LuauCompletionItem::KindType::Class)
				continue;
			std::vector<LuauCompletionItem> members;
			index.Query(item.Name + ".", 0, members);
			const std::size_t fields = CountKind(members, LuauCompletionItem::KindType::Field);
			const std::size_t methods = CountKind(members, LuauCompletionItem::KindType::Method);
			if (fields + methods == 0)
				continue;
			++totals.Receivers;
			totals.Fields += fields;
			totals.Methods += methods;
		}
		return totals;
	}
}

int main()
{
	try
	{
		LuauCompletionIndex index;

		{
			std::vector<LuauCompletionItem> items;
			index.Query("", 0, items);
			CHECK(index.SymbolCount() == 0);
			CHECK(items.empty());
		}

		{
			std::string error = "stale";
			const std::string path = StubPath();
			CHECK(index.LoadStubFile(path, &error));
			CHECK(error.empty());

			const KindTotals totals = Tally(index);
			std::printf("[stub] SymbolCount=%zu | items: globals=%zu classes=%zu keywords=%zu"
				" | members: fields=%zu methods=%zu | receivers=%zu\n",
				index.SymbolCount(), totals.Globals, totals.Classes, totals.Keywords,
				totals.Fields, totals.Methods, totals.Receivers);
			CHECK(index.SymbolCount() >= 200);
			CHECK(totals.Fields >= 60);
			CHECK(totals.Methods >= 70);
			CHECK(totals.Globals >= 30);
			CHECK(totals.Classes >= 10);
			CHECK(totals.Keywords >= 25);

			std::vector<LuauCompletionItem> ui;
			index.Query("ui.", 100, ui);
			CHECK(HasName(ui, "panel") && HasName(ui, "button") && HasName(ui, "text"));
			CHECK(AllOfKind(ui, LuauCompletionItem::KindType::Method));
			std::printf("[stub] ui members: %s\n", JoinNames(ui, 12).c_str());

			const LuauCompletionItem* panel = FindName(ui, "panel");
			CHECK(panel != nullptr);
			CHECK(panel->Doc == "Draw a panel background with a title.");
			CHECK(panel->Type.empty());

			std::vector<LuauCompletionItem> entity;
			index.Query("Entity.", 100, entity);
			CHECK(HasName(entity, "AddComponent") && HasName(entity, "CreateChild"));
			CHECK(AllOfKind(entity, LuauCompletionItem::KindType::Method));
			const LuauCompletionItem* addComponent = FindName(entity, "AddComponent");
			CHECK(addComponent != nullptr);
			CHECK(addComponent->Doc.find("Add a default component") == 0);
			const LuauCompletionItem* getName = FindName(entity, "GetName");
			CHECK(getName != nullptr && getName->Type == "string");
			std::printf("[stub] Entity methods=%zu sample: %s\n",
				entity.size(), JoinNames(entity, 8).c_str());

			std::vector<LuauCompletionItem> worldScript;
			index.Query("WorldScript.", 100, worldScript);
			CHECK(HasName(worldScript, "OnCreate") && HasName(worldScript, "OnUpdate"));
			CHECK(HasName(worldScript, "OnUI") && HasName(worldScript, "OnDestroy"));
			const LuauCompletionItem* onCreate = FindName(worldScript, "OnCreate");
			CHECK(onCreate != nullptr);
			CHECK(onCreate->Kind == LuauCompletionItem::KindType::Field);
			CHECK(onCreate->Type == "fun(self: WorldScript)");
			CHECK(onCreate->Doc == "Called once when the instance starts.");
			std::printf("[stub] WorldScript members: %s\n",
				JoinNames(worldScript, 12).c_str());

			std::vector<LuauCompletionItem> vec2;
			index.Query("vec2.", 100, vec2);
			CHECK(HasName(vec2, "x") && HasName(vec2, "y"));
			const LuauCompletionItem* xField = FindName(vec2, "x");
			CHECK(xField != nullptr);
			CHECK(xField->Kind == LuauCompletionItem::KindType::Field);
			CHECK(xField->Type == "number" && xField->Doc == "Vector coordinate");
			std::printf("[stub] vec2 members: %s\n", JoinNames(vec2, 12).c_str());

			std::vector<LuauCompletionItem> top;
			index.Query("WorldScript", 50, top);
			const LuauCompletionItem* worldScriptItem = FindName(top, "WorldScript");
			CHECK(worldScriptItem != nullptr);
			CHECK(worldScriptItem->Kind == LuauCompletionItem::KindType::Class);
		}

		{
			std::string receiver;
			std::string prefix;
			char separator = '?';

			LuauCompletionIndex::ParseContext("ui.", receiver, separator, prefix);
			CHECK(receiver == "ui" && separator == '.' && prefix.empty());

			LuauCompletionIndex::ParseContext("entity:Get", receiver, separator, prefix);
			CHECK(receiver == "entity" && separator == ':' && prefix == "Get");

			LuauCompletionIndex::ParseContext("local x = en", receiver, separator, prefix);
			CHECK(receiver.empty() && separator == '\0' && prefix == "en");

			LuauCompletionIndex::ParseContext("self.", receiver, separator, prefix);
			CHECK(receiver == "self" && separator == '.' && prefix.empty());

			LuauCompletionIndex::ParseContext("for i = 1, ", receiver, separator, prefix);
			CHECK(receiver.empty() && separator == '\0' && prefix.empty());

			LuauCompletionIndex::ParseContext("    local ui2 = ui . bu", receiver, separator, prefix);
			CHECK(receiver == "ui" && separator == '.' && prefix == "bu");
		}

		{
			std::vector<LuauCompletionItem> items;
			index.Query("---@fie", 20, items);
			CHECK(HasName(items, "field"));
			index.Query("---@", 20, items);
			CHECK(HasName(items, "class") && HasName(items, "field") && HasName(items, "param")
				&& HasName(items, "return") && HasName(items, "type"));
			index.Query("fie", 100, items);
			CHECK(!HasName(items, "field"));
		}

		{
			LuauCompletionItem described;
			CHECK(index.Describe("self:", "OnDestroy", described));
			CHECK(described.Type == "fun(self: WorldScript)");
			CHECK(described.Doc.find("Cleanup callback") != std::string::npos);
			CHECK(index.Describe("ui.", "panel", described));
			CHECK(described.Name == "panel" && !described.Doc.empty());
			LuauCompletionItem missing;
			CHECK(!index.Describe("ui.", "definitely_not_a_symbol", missing));
		}

		{
			std::vector<LuauCompletionItem> items;

			index.Query("ui.", 100, items);
			CHECK(!items.empty());
			CHECK(!HasName(items, "AddComponent"));
			CHECK(CountKind(items, LuauCompletionItem::KindType::Keyword) == 0);
			CHECK(SortedByRules(items));

			index.Query("entity:Get", 100, items);
			CHECK(!items.empty());
			CHECK(AllOfKind(items, LuauCompletionItem::KindType::Method));
			for (const LuauCompletionItem& item : items)
				CHECK(item.Name.compare(0, 3, "Get") == 0);
			CHECK(HasName(items, "GetComponent"));
			std::printf("[query] entity:Get -> %s\n", JoinNames(items, 8).c_str());

			index.Query("uI.pAn", 100, items);
			CHECK(items.size() == 1 && items.front().Name == "panel");
			CHECK(items.front().Type.empty());

			index.Query("fun", 100, items);
			CHECK(HasName(items, "function"));
			CHECK(FindName(items, "function")->Kind == LuauCompletionItem::KindType::Keyword);

			index.Query("local x = en", 100, items);
			CHECK(HasName(items, "Entity") && HasName(items, "end"));

			index.Query("for i = 1, ", 100, items);
			CHECK(!items.empty());
			CHECK(items.front().Name == "AnimGraph");
			CHECK(HasName(items, "App"));
			CHECK(HasName(items, "MotionMatching"));
			CHECK(SortedByRules(items));

			index.Query("ui.anel", 100, items);
			CHECK(items.size() == 1 && items.front().Name == "panel");

			index.Query("ntity", 100, items);
			CHECK(HasName(items, "Entity"));

			index.Query("ui.", 5, items);
			CHECK(items.size() == 5);
			index.Query("ui.", 200, items);
			for (const char* member : { "panel", "text", "button", "checkbox", "slider", "image",
					"list", "grid", "rows", "columns", "onDraw" })
				CHECK(HasName(items, member));

			index.Query("vec2.", 100, items);
			CHECK(items.size() == 4);
			CHECK(items[0].Name == "x" && items[1].Name == "y");
			CHECK(items[2].Name == "length" && items[3].Name == "new");
			CHECK(SortedByRules(items));

			index.Query("nope.", 300, items);
			CHECK(HasName(items, "Entity") && HasName(items, "ui"));
			CHECK(CountKind(items, LuauCompletionItem::KindType::Keyword) == 0);
		}

		{
			LuauCompletionIndex synthetic;
			const std::string stub =
				"---@meta\n"
				"---@class Base\n"
				"---@field A number base field\n"
				"Base = {}\n"
				"---Base method\n"
				"---@return number\n"
				"function Base:Hello() end\n"
				"---@class Derived : Base\n"
				"---@field B number derived field\n"
				"Derived = {}\n"
				"---@param value string ignored\n"
				"---@overload fun(value: number): string\n"
				"---@return string\n"
				"function Derived:World() end\n";
			std::string error = "stale";
			CHECK(synthetic.LoadStub(stub, &error));
			CHECK(error.empty());

			std::vector<LuauCompletionItem> derived;
			synthetic.Query("Derived.", 100, derived);
			CHECK(HasName(derived, "A") && HasName(derived, "B"));
			CHECK(HasName(derived, "Hello") && HasName(derived, "World"));

			const LuauCompletionItem* fieldA = FindName(derived, "A");
			CHECK(fieldA != nullptr);
			CHECK(fieldA->Kind == LuauCompletionItem::KindType::Field);
			CHECK(fieldA->Type == "number" && fieldA->Doc == "base field");
			const LuauCompletionItem* hello = FindName(derived, "Hello");
			CHECK(hello != nullptr);
			CHECK(hello->Kind == LuauCompletionItem::KindType::Method);
			CHECK(hello->Type == "number" && hello->Doc == "Base method");
			const LuauCompletionItem* world = FindName(derived, "World");
			CHECK(world != nullptr && world->Type == "string");

			std::vector<LuauCompletionItem> all;
			synthetic.Query("", 0, all);
			CHECK(!HasName(all, "overload"));
		}

		{
			const std::string source =
				"-- 复制到 scripts 下,并修改类名。\n"
				"---@class ExampleScript : WorldScript\n"
				"---@field Speed number 移动速度\n"
				"local ExampleScript = { Speed = 5.0 }\n"
				"\n"
				"function ExampleScript:OnCreate()\n"
				"    print(\"Created entity\", self.entity:GetID())\n"
				"end\n"
				"\n"
				"---@param dt number 距离上一帧的秒数\n"
				"function ExampleScript:OnUpdate(dt)\n"
				"    local foo = 1\n"
				"end\n"
				"\n"
				"function ExampleScript:OnDestroy() end\n"
				"\n"
				"function bar() end\n"
				"Thing = {}\n"
				"return ExampleScript\n";
			index.SetFileSource(source);

			std::vector<LuauCompletionItem> items;
			index.Query("", 500, items);
			CHECK(HasName(items, "foo"));     // local foo
			CHECK(HasName(items, "bar"));     // function bar
			CHECK(HasName(items, "Thing"));   // Thing = {}
			const LuauCompletionItem* example = FindName(items, "ExampleScript");
			CHECK(example != nullptr);
			CHECK(example->Kind == LuauCompletionItem::KindType::Global);

			index.Query("self.", 100, items);
			CHECK(HasName(items, "Speed"));
			CHECK(HasName(items, "OnUpdate"));
			CHECK(HasName(items, "OnDestroy"));
			const LuauCompletionItem* onDestroy = FindName(items, "OnDestroy");
			CHECK(onDestroy != nullptr);
			CHECK(onDestroy->Type == "fun(self: WorldScript)");
			CHECK(onDestroy->Doc.find("Cleanup callback") != std::string::npos);
			CHECK(HasName(items, "entity"));
			const LuauCompletionItem* speed = FindName(items, "Speed");
			CHECK(speed != nullptr);
			CHECK(speed->Kind == LuauCompletionItem::KindType::Field);
			CHECK(speed->Type == "number" && speed->Doc == "移动速度");

			index.Query("ExampleScript.", 100, items);
			CHECK(HasName(items, "Speed") && HasName(items, "OnCreate"));
			CHECK(HasName(items, "OnDestroy"));

			index.Query("nope.", 500, items);
			CHECK(HasName(items, "foo") && HasName(items, "Entity"));

			index.SetFileSource("");
			index.Query("self.", 100, items);
			CHECK(HasName(items, "OnUpdate") && !HasName(items, "Speed"));
		}

		{
			LuauCompletionIndex malformed;
			std::string error = "stale";
			std::string longLine = "---";
			longLine.append(200000, 'x');
			const std::string text =
				"function Foo:Bar(\n"
				"---@unknown whatever\n"
				"---@class Broken : \n"
				"---@field \n"
				+ longLine + "\n"
				"Broken = {}\n"
				"---@field ok number fine\n";
			CHECK(malformed.LoadStub(text, &error));
			CHECK(error.empty());
			std::vector<LuauCompletionItem> items;
			malformed.Query("Foo.", 50, items);
			CHECK(HasName(items, "Bar"));
			malformed.Query("", 100, items);
			CHECK(HasName(items, "Broken"));

			CHECK(!malformed.LoadStub("   \n\t\n", &error));
			CHECK(!error.empty());

			error = "stale";
			CHECK(!malformed.LoadStubFile("does-not-exist/WorldEngineAPI.luau", &error));
			CHECK(!error.empty());

			malformed.SetFileSource("---@class Weird : \nfunction Weird:Only()\nlocal 9bad\n");
			malformed.Query("Weird.", 50, items);
			CHECK(HasName(items, "Only"));
		}

		{
			index.SetFileSource("");
			CHECK(index.LoadStubFile(StubPath(), nullptr));

			constexpr int kIterations = 1000;
			std::vector<LuauCompletionItem> items;
			std::size_t seen = 0;
			const auto start = std::chrono::steady_clock::now();
			for (int i = 0; i < kIterations; ++i)
			{
				index.Query((i % 2 == 0) ? "ui.b" : "", 12, items);
				seen += items.size();
			}
			const auto elapsed = std::chrono::steady_clock::now() - start;
			const double totalUs = std::chrono::duration<double, std::micro>(elapsed).count();
			std::printf("[perf] %d queries in %.3f ms -> %.2f us/query (returned %zu items)\n",
				kIterations, totalUs / 1000.0, totalUs / kIterations, seen);
			CHECK(seen > 0);
		}

		{
			CHECK(index.LoadStubFile(StubPath(), nullptr));
			index.SetFileSource(
				"---@class PlayerScript : WorldScript\n"
				"---@field Speed number 移动速度\n"
				"---@field Name string 显示名称\n"
				"local PlayerScript = { Speed = 5.0 }\n"
				"function PlayerScript:OnUpdate(dt)\n"
				"    local s = self.Speed\n"
				"end\n");

			std::vector<LuauCompletionItem> items;
			const auto indexOf = [&items](std::string_view name) -> int
			{
				for (std::size_t i = 0; i < items.size(); ++i)
					if (items[i].Name == name)
						return static_cast<int>(i);
				return -1;
			};

			index.Query("---@field Speed ", 0, items);
			CHECK(HasName(items, "number") && HasName(items, "string") && HasName(items, "integer"));
			CHECK(HasName(items, "Entity"));
			CHECK(HasName(items, "WorldScript"));
			CHECK(HasName(items, "PlayerScript"));
			CHECK(items.size() >= 14);
			CHECK(items[0].Name == "number" && items[1].Name == "string" && items[2].Name == "boolean"
				&& items[3].Name == "integer" && items[4].Name == "table" && items[5].Name == "any");
			CHECK(items[0].Kind == LuauCompletionItem::KindType::Keyword);
			CHECK(items[6].Name == "vec2" && items[7].Name == "vec3" && items[8].Name == "vec4"
				&& items[9].Name == "mat3" && items[10].Name == "mat4" && items[11].Name == "quat"
				&& items[12].Name == "Entity" && items[13].Name == "WorldScript");
			CHECK(items[6].Kind == LuauCompletionItem::KindType::Class);
			const LuauCompletionItem* number = FindName(items, "number");
			CHECK(number != nullptr && !number->Doc.empty());
			const LuauCompletionItem* vec3Type = FindName(items, "vec3");
			CHECK(vec3Type != nullptr && !vec3Type->Doc.empty());
			CHECK(indexOf("number") < indexOf("vec3") && indexOf("vec3") < indexOf("PlayerScript"));

			index.Query("---@type ", 0, items);
			CHECK(HasName(items, "number") && HasName(items, "Entity"));
			CHECK(!HasName(items, "Speed"));
			index.Query("---@param dt ", 0, items);
			CHECK(HasName(items, "number") && HasName(items, "boolean"));

			index.Query("---@class Derived : ", 0, items);
			CHECK(HasName(items, "WorldScript") && HasName(items, "Entity"));
			index.Query("---@class Derived : World", 0, items);
			CHECK(HasName(items, "WorldScript") && !HasName(items, "Entity"));

			index.Query("---@field Speed number ", 0, items);
			CHECK(!HasName(items, "never") && !HasName(items, "integer") && !HasName(items, "buffer")
				&& !HasName(items, "vector"));

			index.Query("---@field Speed n", 0, items);
			CHECK(HasName(items, "number") && HasName(items, "never") && !HasName(items, "string"));
			index.Query("---@field Speed ", 2, items);
			CHECK(items.size() == 2 && items[0].Name == "number" && items[1].Name == "string");

			LuauCompletionItem described;
			CHECK(index.Describe("---@field ", "Speed", described));
			CHECK(described.Name == "Speed" && described.Type == "number" && described.Doc == "移动速度");
			CHECK(index.Describe("self.", "Speed", described));
			CHECK(described.Type == "number" && described.Doc == "移动速度");
			CHECK(index.Describe("local v = ", "Name", described));
			CHECK(described.Type == "string" && described.Doc == "显示名称");
			CHECK(index.Describe("---@field ", "number", described));
			CHECK(described.Name == "number" && !described.Doc.empty());
			CHECK(index.Describe("---@field Speed ", "number", described));
			CHECK(described.Name == "number" && !described.Doc.empty());
			LuauCompletionItem missing;
			CHECK(!index.Describe("local v = ", "DefinitelyNotAField", missing));

			index.SetFileSource("---@field Speed number 移动速度\nlocal X = { Speed = 5.0 }\n");
			CHECK(index.Describe("---@field ", "Speed", described));
			CHECK(described.Type == "number" && described.Doc == "移动速度");
			CHECK(index.Describe("self.", "Speed", described));
			CHECK(described.Type == "number" && described.Doc == "移动速度");

			index.SetFileSource("");
			CHECK(!index.Describe("---@field ", "Speed", described));
		}

		{
			CHECK(index.LoadStubFile(StubPath(), nullptr));
			index.SetFileSource("");

			std::vector<LuauCompletionItem> items;
			index.Query("---@field Speed ", 0, items);
			const auto indexOf = [&items](std::string_view name) -> int
			{
				for (std::size_t i = 0; i < items.size(); ++i)
					if (items[i].Name == name)
						return static_cast<int>(i);
				return -1;
			};

			const char* const common[] = { "number", "string", "boolean", "integer", "table", "any" };
			const char* const engine[] = { "vec2", "vec3", "vec4", "mat3", "mat4", "quat", "Entity", "WorldScript" };
			const char* const other[] = { "buffer", "function", "never", "nil", "thread", "unknown", "vector" };
			constexpr std::size_t kCommonCount = 6;
			constexpr std::size_t kEngineCount = 8;
			constexpr std::size_t kOtherCount = 7;
			for (std::size_t i = 0; i < kCommonCount; ++i)
				CHECK(items[i].Name == common[i] && items[i].Kind == LuauCompletionItem::KindType::Keyword);
			for (std::size_t i = 0; i < kEngineCount; ++i)
				CHECK(items[kCommonCount + i].Name == engine[i]
					&& items[kCommonCount + i].Kind == LuauCompletionItem::KindType::Class);
			for (std::size_t i = 0; i < kOtherCount; ++i)
				CHECK(items[kCommonCount + kEngineCount + i].Name == other[i]);
			CHECK(items[kCommonCount + kEngineCount + kOtherCount].Name == "AimIkComponent");

			for (const char* name : engine)
			{
				const int position = indexOf(name);
				CHECK(position >= 0 && position < 14);
				const LuauCompletionItem* item = FindName(items, name);
				CHECK(item != nullptr && !item->Doc.empty());
			}
			std::printf("[type-order] candidates=%zu | before-fix: Entity=23 mat3=29 mat4=30 vec2=46 vec3=47 vec4=48 WorldScript=49"
				" | now: %s\n", items.size(), JoinNames(items, 13).c_str());
		}

		{
			CHECK(index.LoadStubFile(StubPath(), nullptr));
			index.SetFileSource(
				"-- 推断用例:局部变量 / 表构造 / 嵌套表 / 作用域内赋值\n"
				"local a = 1\n"
				"local t = { x = 1.5, s = \"hi\", flag = true, stats = { hp = 10, name = 'boss' } }\n"
				"local empty = someCall()\n"
				"local later\n"
				"local f = function() end\n"
				"local origin = vec3.new(1.0, 2.0, 3.0)\n"
				"a = 2.5\n"
				"later = \"filled\"\n"
				"t.extra = false\n"
				"t.stats.hp = 42\n");

			LuauCompletionItem described;
			CHECK(index.Describe("    print(", "a", described));
			CHECK(described.Name == "a" && described.Type == "number");
			CHECK(index.Describe("    print(t.", "x", described));
			CHECK(described.Name == "x" && described.Type == "number");
			CHECK(index.Describe("    print(t.", "s", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(t.", "flag", described));
			CHECK(described.Type == "boolean");
			CHECK(index.Describe("    print(t.stats.", "hp", described));
			CHECK(described.Name == "hp" && described.Type == "number");
			CHECK(index.Describe("    print(t.stats.", "name", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(t.", "extra", described));
			CHECK(described.Type == "boolean");
			CHECK(index.Describe("    print(", "later", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(", "f", described));
			CHECK(described.Type == "function");
			CHECK(index.Describe("    print(", "origin", described));
			CHECK(described.Type == "vec3");
			LuauCompletionItem missing;
			CHECK(!index.Describe("    print(t.", "missing", missing));
			CHECK(!index.Describe("    print(", "empty", missing) || missing.Type.empty());
			CHECK(!index.Describe("    print(", "definitely_not_defined", missing));
			std::printf("[infer-hover] a=number t.x=number t.s=string t.stats.hp=number origin=vec3\n");
		}

		{
			CHECK(index.LoadStubFile(StubPath(), nullptr));
			index.SetFileSource(
				"local FX = { ExtraInfo = { note = \"hi\", level = 1 }, Num = 2.5 }\n"
				"local fromMember = FX.Num\n"
				"local fromNested = FX.ExtraInfo.note\n"
				"local fromSelf = self.Speed\n"
				"local fromEntity = self.entity:GetComponent(\"TransformComponent\")\n"
				"---@return number\n"
				"local function probeHelper() end\n"
				"local fromCall = Level.Primary()\n"
				"local fromFunc = probeHelper()\n"
				"---@class E1HoverProbe : WorldScript\n"
				"---@field Speed number 移动速度\n"
				"local E1HoverProbe = { Speed = 5.0, ExtraInfo = { note = \"x\", level = 1 } }\n");

			LuauCompletionItem described;
			const auto describeLine = [&index](const char* prefix, const char* word) -> std::string
			{
				LuauCompletionItem item;
				if (!index.Describe(prefix, word, item))
					return "<none>";
				return item.Name + " type='" + item.Type + "' doc='" + item.Doc + "'";
			};
			std::printf("[e1-hover] fromMember=%s\n", describeLine("    print(", "fromMember").c_str());
			std::printf("[e1-hover] fromNested=%s\n", describeLine("    print(", "fromNested").c_str());
			std::printf("[e1-hover] fromSelf=%s\n", describeLine("    print(", "fromSelf").c_str());
			std::printf("[e1-hover] fromEntity=%s\n", describeLine("    print(", "fromEntity").c_str());
			std::printf("[e1-hover] fromCall=%s\n", describeLine("    print(", "fromCall").c_str());
			std::printf("[e1-hover] fromFunc=%s\n", describeLine("    print(", "fromFunc").c_str());
			std::printf("[e1-hover] note=%s\n", describeLine("    print(", "note").c_str());
			std::printf("[e1-hover] level=%s\n", describeLine("    print(", "level").c_str());
			std::printf("[e1-hover] ExtraInfo.note=%s\n",
				describeLine("    print(ExtraInfo.", "note").c_str());
			std::printf("[e1-hover] self.ExtraInfo.level=%s\n",
				describeLine("    print(self.ExtraInfo.", "level").c_str());
			CHECK(index.Describe("    print(", "fromMember", described));
			CHECK(described.Type == "number");
			CHECK(index.Describe("    print(", "fromNested", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(", "fromSelf", described));
			CHECK(described.Type == "number");
			CHECK(index.Describe("    print(", "fromEntity", described));
			CHECK(described.Type == "userdata");
			CHECK(index.Describe("    print(", "fromCall", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(", "fromFunc", described));
			CHECK(described.Type == "number");
			CHECK(index.Describe("    print(", "note", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(", "level", described));
			CHECK(described.Type == "number");
			CHECK(described.Doc.find("level/flow service") == std::string::npos);
			CHECK(index.Describe("    print(ExtraInfo.", "note", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(self.ExtraInfo.", "level", described));
			CHECK(described.Type == "number");
			LuauCompletionItem missing;
			CHECK(!index.Describe("    print(", "definitely_not_defined", missing));
			std::printf("[e1-hover] fromMember=number fromNested=string fromSelf=number "
				"fromEntity=userdata fromCall=string fromFunc=number note=string level=number\n");
		}

		{
			CHECK(index.LoadStubFile(StubPath(), nullptr));
			index.SetFileSource(
				"---@class F1Stats\n"
				"---@field Damage number 攻击力\n"
				"---@class F1Showcase : WorldScript\n"
				"---@field Speed number 移动速度\n"
				"local F1Showcase = {\n"
				"    Speed = 2.0,\n"
				"    ExtraInfo = { note = \"运行期自用\", level = 1 },\n"
				"    Config = { hp = 10, mp = 20 },\n"
				"    InferredStats = {\n"
				"        Level = 3,\n"
				"        Title = \"自动推导\",\n"
				"        Nested = { Deep = 7 },\n"
				"    },\n"
				"}\n"
				"return F1Showcase\n");

			LuauCompletionItem described;
			const auto describe = [&index](const char* prefix, const char* word)
			{
				LuauCompletionItem item;
				if (!index.Describe(prefix, word, item))
					return std::string("<none>");
				return item.Name + " type='" + item.Type + "' doc='" + item.Doc + "'";
			};
			std::printf("[f1-hover] bare Level=%s | self.InferredStats.Level=%s | F1Showcase.chain=%s | "
				"self.InferredStats.Nested.Deep=%s | self.Config.mp=%s | level=%s | note=%s | "
				"self.Speed=%s\n",
				describe("        ", "Level").c_str(),
				describe("    print(self.InferredStats.", "Level").c_str(),
				describe("    print(F1Showcase.InferredStats.", "Level").c_str(),
				describe("    print(self.InferredStats.Nested.", "Deep").c_str(),
				describe("    print(self.Config.", "mp").c_str(),
				describe("    print(", "level").c_str(),
				describe("    print(self.ExtraInfo.", "note").c_str(),
				describe("    print(self.", "Speed").c_str());
			CHECK(index.Describe("        ", "Level", described));
			CHECK(described.Name == "Level" && described.Type == "number");
			CHECK(described.Doc.find("level/flow service") == std::string::npos);
			CHECK(index.Describe("    print(self.InferredStats.", "Level", described));
			CHECK(described.Name == "Level" && described.Type == "number");
			CHECK(described.Doc.find("level/flow service") == std::string::npos);
			CHECK(index.Describe("    print(F1Showcase.InferredStats.", "Level", described));
			CHECK(described.Type == "number");
			CHECK(index.Describe("    print(self.InferredStats.Nested.", "Deep", described));
			CHECK(described.Name == "Deep" && described.Type == "number");
			CHECK(index.Describe("    print(self.Config.", "mp", described));
			CHECK(described.Name == "mp" && described.Type == "number");
			CHECK(index.Describe("    print(", "level", described));
			CHECK(described.Type == "number");
			CHECK(index.Describe("    print(self.ExtraInfo.", "note", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(self.", "Speed", described));
			CHECK(described.Type == "number" && described.Doc == "移动速度");

			index.SetFileSource(
				"local fromCall = Level.Primary()\n"
				"return fromCall\n");
			std::printf("[f1-hover] no-local-source: Level=%s | fromCall=%s | vec3.new=%s\n",
				describe("    print(", "Level").c_str(),
				describe("    print(", "fromCall").c_str(),
				describe("    print(vec3.", "new").c_str());
			CHECK(index.Describe("    print(", "Level", described));
			CHECK(described.Name == "Level");
			CHECK(described.Doc.find("level/flow service") != std::string::npos);
			CHECK(index.Describe("    print(", "fromCall", described));
			CHECK(described.Type == "string");
			CHECK(index.Describe("    print(vec3.", "new", described));
			CHECK(described.Name == "new" && !described.Type.empty());
		}
	}
	catch (const std::exception& exception)
	{
		std::fprintf(stderr, "World.LuauCompletion FAILED: %s\n", exception.what());
		return 1;
	}

	std::printf("World.LuauCompletion: ALL CHECKS PASSED\n");
	return 0;
}
