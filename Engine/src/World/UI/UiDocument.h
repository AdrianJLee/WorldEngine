#pragma once

//
//

#include "World/Core/Export.h"
#include "World/UI/UiTypes.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace World::UI
{
	inline constexpr int kUiDocumentFormatVersion = 1;
	inline constexpr int kUiDocumentIdentityVersion = 2;
	inline constexpr const char* kUiDocumentExtension = ".wui";

	struct UiProp
	{
		std::string Name;
		std::string Value;
	};

	struct UiBindingDecl
	{
		std::string Target;
		std::string Source;
	};

	struct UiCommandDecl
	{
		std::string Event;
		std::string Command;
	};

	struct WLD_API UiNode
	{
		std::string Id;
		std::string Type;
		std::vector<UiProp> Props;
		UiAnchor Anchor;
		UiLayoutSpec Layout;
		UiWorldAnchor World;
		std::vector<UiBindingDecl> Bind;
		std::vector<UiCommandDecl> On;
		std::vector<UiNode> Children;
		bool IdWasGenerated = false;
		std::string NodeKey;
		std::string DisplayName;

		const UiProp* FindProp(std::string_view name) const;
	};

	struct UiStyleDef
	{
		std::string Id;
		std::vector<UiProp> Props;
	};

	struct UiParamDecl
	{
		std::string Name;
		std::string Type;
		std::string Default;
	};

	struct WLD_API UiDocument
	{
		int FormatVersion = kUiDocumentFormatVersion;
		std::string Screen;
		UiDesign Design;
		UiSafeArea SafeArea;
		std::string Theme;
		std::vector<UiParamDecl> Parameters;
		std::vector<UiStyleDef> Styles;
		std::vector<UiStyleDef> Tokens;
		std::vector<UiNode> Nodes;
		std::string DocumentKey;

		void ApplyTokenOverrides(const std::map<std::string, std::string>& values);

		void ForEachNode(const std::function<void(UiNode&, const std::string& parentPath)>& fn);
		void ForEachNode(const std::function<void(const UiNode&, const std::string& parentPath)>& fn) const;
		const UiNode* FindNode(std::string_view id) const;
		std::size_t NodeCount() const;
	};

	struct UiValidationIssue
	{
		std::string Path;
		std::string Message;
	};

	// Explicit upgrade only. Loading and saving legacy documents preserves v1.
	WLD_API void EnsureUiDocumentIdentity(UiDocument& doc);
	WLD_API std::string NewUiKey();
	WLD_API bool ValidateUiDocument(const UiDocument& doc, std::vector<UiValidationIssue>* issues);

	WLD_API bool UiDocumentsEquivalent(const UiDocument& a, const UiDocument& b);

	//
	WLD_API const std::string* FindUiToken(const UiDocument& doc, std::string_view tokenId,
		std::string_view propName);
	WLD_API UiTokenResult ResolveUiToken(const UiDocument& doc, std::string_view propName,
		std::string_view value);
	WLD_API bool ValidateUiTokens(const UiDocument& doc, std::vector<UiValidationIssue>* issues);

	// Written means that publication succeeded. The caller must independently
	// read the destination before clearing the editor's dirty state.
	enum class UiWriteResult { NotWritten, Written, NeedsReview };

	class WLD_API UiDocumentIO
	{
	public:
		static bool Parse(std::string_view text, UiDocument& out, std::string* error = nullptr);
		static bool LoadFile(const std::filesystem::path& path, UiDocument& out, std::string* error = nullptr);
		static std::string Serialize(const UiDocument& doc);
		// A null expected source means create-only. Otherwise the exact on-disk
		// bytes, including comments and line endings, must still match.
		static bool WriteSource(const std::filesystem::path& path, const std::string& text,
			const std::string* expected, std::string* error = nullptr);
		static UiWriteResult WriteSourceChecked(const std::filesystem::path& path, const std::string& text,
			const std::string* expected, std::string* error = nullptr, std::filesystem::path* recovery = nullptr);
		static bool SaveFile(const std::filesystem::path& path, const UiDocument& doc, std::string* error = nullptr);
	};
}
