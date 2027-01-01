#pragma once

#include "World/WUI/WuiBackend.h"
#include "World/WUI/WuiInputCollector.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/Renderer.h"

#include <glm/glm.hpp>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

struct stbtt_fontinfo;

namespace World::Wui
{
	namespace TextLayout { struct Run; }

	class WLD_API WuiRhiBackend final : public WuiBackend
	{
	public:
		WuiRhiBackend();
		~WuiRhiBackend() override;

		static void FeedKey(uint32_t keyCode, bool down, bool repeat);
		static void FeedChar(uint32_t codepoint);
		static void FeedMouseButton(int button, bool down);
		static void FeedMouseButton(const MouseButtonEvent& event, bool down) { s_Input.OnMouseButton(event, down); }
		static void CancelHeldButtons() { s_Input.CancelHeldButtons(); }
		static void FeedMouseMove(float x, float y);
		static void FeedMouseScroll(float dx, float dy);
		static void ResetMouseState();
		static void PeekMainInput(WuiInputState& out, glm::vec2 viewport, bool focused)
		{
			if (!focused)
				s_Input.Reset();
			s_Input.PeekFrame(out, viewport, 0.0f);
		}

		// Peek the same events the floating shell will consume in BeginFrame.
		void PeekWindowInput(WuiInputState& out, glm::vec2 viewport, bool focused)
		{
			if (!focused)
				m_LocalInput.Reset();
			m_LocalInput.PeekFrame(out, viewport, 0.0f);
		}

		void UseLocalInput(glm::vec2 viewport);
		void SetViewportSize(glm::vec2 viewport)
		{
			m_PhysicalViewport = viewport;
			const float scale = UiScale() > 0.0f ? UiScale() : 1.0f;
			m_Viewport = viewport / scale;
		}
		void SetCursorWindow(void* nativeWindow)
		{
			if (m_CursorWindow != nativeWindow)
				m_AppliedCursorIndex = -1;
			m_CursorWindow = nativeWindow;
		}
		void LocalKey(uint32_t keyCode, bool down, bool repeat) { m_LocalInput.OnKey(keyCode, down, repeat); }
		void LocalChar(uint32_t codepoint) { m_LocalInput.OnChar(codepoint); }
		void LocalMouseButton(int button, bool down) { m_LocalInput.OnMouseButton(button, down); }
		void LocalMouseButton(const MouseButtonEvent& event, bool down) { m_LocalInput.OnMouseButton(event, down); }
		void LocalCancelHeldButtons() { m_LocalInput.CancelHeldButtons(); }
		void LocalMouseMove(float x, float y) { m_LocalInput.OnMouseMove(x, y); }
		void LocalMouseScroll(float dx, float dy) { m_LocalInput.OnMouseScroll(dx, dy); }
		void LocalResetMouseState() { m_LocalInput.ResetMouseState(); }

		bool BeginFrame(WuiInputState& input) override;
		bool Submitted() const { return m_Submitted; }
		// Last submitted linear, premultiplied target. Read only until the next frame.
		Rhi::Handle<Rhi::Texture> CompositedTexture() const;
		uint64_t UploadedVertexBytes() const { return m_UploadedVertexBytes; }
		void Render(const std::vector<WuiDrawCommand>& commands, const std::vector<WuiDrawCommand>& overlayCommands) override;
		void EndFrame(WuiCursor cursor = WuiCursor::Arrow) override;

		void ReleaseDeviceResources();

		static uint32_t InvalidateShaders();

	private:
		bool m_Submitted = false;
		struct Glyph
		{
			float X = 0, Y = 0, W = 0, H = 0;
			float OffsetX = 0, OffsetY = 0;
			float PixelSize = 16.0f;
		};
		struct FontFace
		{
			std::vector<unsigned char> Ttf;
			stbtt_fontinfo* Info = nullptr;
			float BaseSize = 16.0f;
			float ScaleFor1Px = 0.0f;
			float GameSizeFactor = 1.0f;
			std::vector<int32_t> GlyphIndexLut;
			std::vector<int32_t> RawAdvanceLut;
			uint32_t AtlasW = 2048, AtlasH = 2048;
			std::vector<unsigned char> Atlas;
			uint32_t CursorX = 1, CursorY = 1, RowH = 0;
			bool AtlasDirty = false;
			uint16_t UploadedRows = 0; // Last Render, including full uploads (atlas height <= 4096).
			uint32_t Index = 0;
			uint32_t PeakRows = 0;
			uint32_t Bakes = 0;
			uint32_t FullHits = 0;
			uint32_t MissingGlyphLogs = 0;
			uint32_t AtlasFullLogs = 0;
			bool NeedsReset = false;
			uint32_t Resets = 0;
			Glyph Fallback;
			Rhi::Handle<Rhi::Texture> AtlasTexture;
			std::unordered_map<uint64_t, Glyph> Glyphs;
		};

		static int FindGlyphIndexFast(FontFace& face, uint32_t cp);

		void EnsureResources();
		void ResetFaceAtlas(FontFace& face);
		bool BuildShaderAndPipeline(const Rhi::Handle<Rhi::Device>& device, bool reload,
			Rhi::Handle<Rhi::Shader>& outShader, Rhi::Handle<Rhi::Pipeline>& outPipeline,
			std::string* error);
		void ReleaseResources();
		void DrawList(const std::vector<WuiDrawCommand>& commands);
		void PushQuad(const WuiRect& rect, const WuiColor& color, const WuiRect& uv);
		void PushQuadVertices(const std::array<glm::vec2, 4>& positions, const WuiColor& color);
		void PushGradientQuad(const WuiRect& rect, const std::array<WuiColor, 4>& corners);
		void PushSolidQuad(const WuiRect& rect, const WuiColor& color);
		void SetActiveTexture(const Rhi::Handle<Rhi::Texture>& texture);
		void Flush();
		void ApplyScissor(const WuiRect& rect);
		Rhi::Handle<Rhi::DescriptorSet> TextureSetFor(const Rhi::Handle<Rhi::Texture>& texture);
		void ReleaseStaleTextureSets();

		FontFace* PrimaryFace(WuiFontFamily family, bool bold);
		FontFace* FaceForCodepoint(WuiFontFamily family, bool bold, uint32_t codepoint);
		Glyph& Bake(FontFace& face, uint32_t codepoint, float pixelSize);
		float AdvanceOf(FontFace* face, uint32_t codepoint, float fontSize);
		void PrepareFonts();
		void EndTextLayout();
		std::shared_ptr<const TextLayout::Run> LayoutText(std::string_view text, float fontSize, WuiFontFamily family, bool bold);
		friend struct WuiTextLayoutProbe;
		struct TextCache;
		std::unique_ptr<TextCache> m_TextCache;
		uint64_t m_LayoutHits = 0, m_LayoutBuilds = 0, m_LayoutEvictions = 0, m_FontGeneration = 0;
		float m_FrameScale = 1.0f;
		void DrawText(const WuiDrawCommand& command);
		void DrawRectCommand(const WuiDrawCommand& command, bool outline);
		void DrawImageCommand(const WuiDrawCommand& command);

		static WuiInputCollector s_Input;
		WuiInputCollector m_LocalInput;
		bool m_UseLocalInput = false;
		int8_t m_AppliedCursorIndex = -1;
		void* m_CursorWindow = nullptr;

		glm::vec2 m_Viewport {};
		glm::vec2 m_PhysicalViewport {};
		float m_Fps = 0;
		double m_LastTime = -1;
		void* m_DeviceKey = nullptr;

		static constexpr uint32_t kFramesInFlight = Renderer::FramesInFlight;
		static uint32_t s_ShaderGeneration;
		static bool s_FontStats;
		static bool s_LegacyBlankBake;
		static uint32_t s_FontMissLogs;
		static uint32_t s_FontStatsFrame;
		static constexpr uint32_t kAtlasLogLimit = 8;
		static uint32_t s_LiveInstances;
		uint32_t m_SeenShaderGeneration = 0;
		uint32_t FrameSlot() const;

		Rhi::Handle<Rhi::CommandBuffer> m_Cmds[kFramesInFlight];
		Rhi::Handle<Rhi::Shader> m_Shader;
		Rhi::Handle<Rhi::Pipeline> m_Pipeline;
		Rhi::Handle<Rhi::Buffer> m_Vbs[kFramesInFlight], m_Ibs[kFramesInFlight], m_Ubos[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSetLayout> m_TextureLayout;
		Rhi::Handle<Rhi::DescriptorSet> m_GlobalSets[kFramesInFlight];
		Rhi::Handle<Rhi::Sampler> m_Sampler;
		Rhi::Handle<Rhi::Texture> m_WhiteTexture;
		Rhi::Handle<Rhi::RenderPass> m_UiPass;
		Rhi::Handle<Rhi::Texture> m_UiColor;
		Rhi::Handle<Rhi::Framebuffer> m_UiFramebuffer;
		uint32_t m_UiWidth = 0, m_UiHeight = 0;
		std::vector<FontFace> m_Faces;
		glm::mat4 m_Projection { 1.0f };

		struct Vertex
		{
			float X, Y, R, G, B, A, U, V;
			glm::vec4 Params {0.0f};
			glm::vec4 Local {0.0f};
		};
		struct Composition;
		std::shared_ptr<Composition> m_Composition;
		uint64_t m_UploadedVertexBytes = 0;
		std::vector<Vertex> m_ResidentVertices[kFramesInFlight];
		static_assert(sizeof(Vertex) == 64);
		static_assert(offsetof(Vertex, Params) == 32 && offsetof(Vertex, Local) == 48);
		static_assert(offsetof(Vertex, X) == 0 && offsetof(Vertex, Y) == 4);
		static_assert(offsetof(Vertex, R) == 8 && offsetof(Vertex, G) == 12);
		static_assert(offsetof(Vertex, B) == 16 && offsetof(Vertex, A) == 20);
		static_assert(offsetof(Vertex, U) == 24 && offsetof(Vertex, V) == 28);
		Vertex* AllocateQuad();
		void UploadGeometry(uint32_t slot);
		std::vector<Vertex> m_Vertices;
		std::vector<uint32_t> m_Indices;
		Rhi::Handle<Rhi::Texture> m_ActiveTexture;
		bool m_TextureChanged = true;
		std::vector<WuiRect> m_ClipStack;
		WuiRect m_CurrentClip {};
		bool m_IsVulkan = false;
		size_t m_VertexCount = 0;
		size_t m_SubmittedIndices = 0;
		std::unordered_map<const void*, Rhi::Handle<Rhi::DescriptorSet>> m_TextureSets[kFramesInFlight];
		uint32_t m_TextureContentRevision = 0;
	};
}
