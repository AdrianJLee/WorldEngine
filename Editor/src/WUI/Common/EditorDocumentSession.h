#pragma once

#include "WUI/Common/EditorPanel.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace World
{
	namespace Editor { struct AssetOpenTarget; }
	bool ResolveEditorDocumentTarget(const std::string& input, Editor::AssetOpenTarget& target, std::string& error);

	// The shell owns the canonical panel for the lifetime of all its views.
	// Only that panel participates in document draft collection and recovery.
	bool SupportsEditorDocumentView(EditorPanel& panel);
	std::unique_ptr<EditorPanel> CreateEditorDocumentView(EditorPanel& original, const std::string& viewId);
	std::string EditorDocumentAssetPath(EditorPanel& panel);
	bool RestoreEditorDocumentAsset(EditorPanel& canonical, const std::string& path);
	// Follow one confirmed project file move. Changes the live document's
	// identity only. The shell owns registry keys and view routing.
	bool RelocateEditorDocumentAsset(EditorPanel& canonical, const std::string& from, const std::string& to);
	// A single-file tab can have older documents parked behind it. Promote the
	// requested one to a new owner without serializing away its undo history.
	// nullopt means this owner has no parked copy. A failed transfer must not
	// fall back to a second editable copy loaded from disk.
	std::optional<bool> RestoreParkedEditorDocument(EditorPanel& from, EditorPanel& to, const std::string& path);

	// View-local fields are deliberately excluded from the shared file snapshot.
	// The owning WuiContext handles numeric fields separately by binding scope.
	size_t PendingEditorViewFields(EditorPanel& panel);
	void DiscardEditorViewFields(EditorPanel& panel);
}
