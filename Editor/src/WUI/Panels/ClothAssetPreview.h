#pragma once

#include "WUI/Panels/ClothAuthoring.h"

#include <memory>

namespace World
{
	// One private simulation and render target per open cloth document. No
	// PanelHost reference: neither selection nor the level undo stack is needed.
	class ClothAssetPreview final
	{
	public:
		ClothAssetPreview();
		~ClothAssetPreview();
		ClothAssetPreview(const ClothAssetPreview&) = delete;
		ClothAssetPreview& operator=(const ClothAssetPreview&) = delete;

		bool Load(ClothAuthoring::Draft draft, bool fit = false, const std::string& logical = {});
		Entity Owner() const;
		const ClothFrame* Frame() const;
		const std::optional<ClothQualitySettings>& QualityOverride() const;
		void SetQualityOverride(const std::optional<ClothQualitySettings>& quality);
		ClothAuthoring::Workspace& Tools();
		bool SetModel(const std::string& logical);
		const std::string& Model() const;
		const std::string& Error() const;
		void SetPlaying(bool playing);
		bool Playing() const;
		void Step();
		void Reset();
		void Fit();
		bool IsLive() const;
		bool CanEditPattern() const;
		void SetSelection(const std::vector<uint8_t>& selected, uint32_t hover, bool enableSelect, bool maskBrush);
		uint32_t HoveredVertex() const;
		uint32_t TakePickedVertex();
		float TimelineHeight(const Wui::WuiTheme& theme, float width) const;
		void DrawTimeline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);

		// A non-null result is one finished brush stroke, already applied to
		// this preview. Simulated deformation, grabs and cuts never produce one.
		ClothAuthoring::Draft Render(Wui::WuiContext& ctx, const Wui::WuiRect& rect, bool interactive = true);
		ClothAuthoring::Draft FinishStroke();

	private:
		struct State;
		std::unique_ptr<State> m_State;
	};
}
