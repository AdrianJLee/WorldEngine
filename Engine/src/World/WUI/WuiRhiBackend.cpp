#include "wldpch.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/RHI/RhiFramebufferBridge.h"
#include "World/RHI/RhiTextureUpload.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiTextLayout.h"
#include "World/Utils/Paths.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiEffectStack.h"
#include "World/Renderer/UiMaterialCompiler.h"

#include "World/Core/Application.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/WuiWidgets.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <GLFW/glfw3.h>


#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <list>
#include <utility>

namespace World::Wui
{
	WuiInputCollector WuiRhiBackend::s_Input;
	uint32_t WuiRhiBackend::s_ShaderGeneration = 1;
	uint32_t WuiRhiBackend::s_LiveInstances = 0;
	bool WuiRhiBackend::s_FontStats = std::getenv("WLD_WUI_FONT_STATS") != nullptr;
	bool WuiRhiBackend::s_LegacyBlankBake = std::getenv("WLD_WUI_FONT_LEGACY_BLANK") != nullptr;
	uint32_t WuiRhiBackend::s_FontMissLogs = 0;
	uint32_t WuiRhiBackend::s_FontStatsFrame = 0;

	namespace
	{
		constexpr uint32_t MaxQuads = 65536;

		constexpr const char* FontNames[] = {
			"UiRegular.ttf", "UiBold.ttf", "CjkRegular.ttf", "MonoRegular.ttf", "MonoBold.ttf", "CjkBold.ttf"
		};
		constexpr int FallbackFaces[] = { -1, 0, -1, 0, 1, 2 };
	}

	struct WuiRhiBackend::TextCache
	{
		struct Entry
		{
			size_t Hash, Bytes;
			std::string Text;
			TextLayout::Result Layout;
			float Size;
			WuiFontFamily Family;
			bool Bold;
		};
		static constexpr size_t MaxEntries = 1024;
		static constexpr size_t MaxBytes = 2 * 1024 * 1024;
		// Only retain a range in the previous CPU staging array. A weak run
		// does not pin evicted text, and no glyph or texture pointer survives.
		struct Label
		{
			std::weak_ptr<const TextLayout::Run> Layout;
			std::array<float, 17> Style {};
			uint32_t First = 0, End = 0, Face = 0, Resets = 0;
		};
		std::vector<Label> Labels;
		size_t NextLabel = 0;
		std::list<Entry> Lru;
		std::unordered_multimap<size_t, std::list<Entry>::iterator> Index;
		size_t Bytes = 0;
		uint64_t Mount = 0, Revision = 0;
		const void* Device = nullptr;
		uint32_t ResourceGeneration = 0;
		bool Active = false, Loaded = false;
		std::chrono::steady_clock::time_point CheckAt {};
		std::array<std::filesystem::file_time_type, std::size(FontNames)> WriteTimes {};
		std::array<std::string, std::size(FontNames)> Sources {};
		std::filesystem::path Directory;

		void Clear()
		{
			Labels.clear();
			NextLabel = 0;
			Index.clear();
			Lru.clear();
			Bytes = 0;
			Revision = TextLayout::NewRevision();
		}
	};

	WuiRhiBackend::WuiRhiBackend() : m_TextCache(std::make_unique<TextCache>())
	{
		m_Faces.resize(std::size(FontNames));
		++s_LiveInstances;
	}

	void WuiRhiBackend::EndTextLayout()
	{
		if (!m_TextCache->Active) return;
		ClearTextMeasureHook(this);
		m_TextCache->Active = false;
	}

	WuiRhiBackend::~WuiRhiBackend()
	{
		ReleaseDeviceResources();
		for (FontFace& face : m_Faces)
			delete face.Info;
		if (s_LiveInstances > 0)
			--s_LiveInstances;
	}

	void WuiRhiBackend::ReleaseDeviceResources()
	{
		EndTextLayout();
		m_TextCache->Clear();
		m_TextCache->Loaded = false;
		Renderer::UnregisterDeviceReleaseHook(this);
		ReleaseResources();
	}

	void WuiRhiBackend::FeedKey(uint32_t keyCode, bool down, bool repeat) { s_Input.OnKey(keyCode, down, repeat); }
	void WuiRhiBackend::FeedChar(uint32_t codepoint) { s_Input.OnChar(codepoint); }
	void WuiRhiBackend::FeedMouseButton(int button, bool down) { s_Input.OnMouseButton(button, down); }
	void WuiRhiBackend::FeedMouseMove(float x, float y) { s_Input.OnMouseMove(x, y); }
	void WuiRhiBackend::FeedMouseScroll(float dx, float dy) { s_Input.OnMouseScroll(dx, dy); }
	void WuiRhiBackend::ResetMouseState() { s_Input.ResetMouseState(); }

	bool WuiRhiBackend::BeginFrame(WuiInputState& input)
	{
		EndTextLayout();
		if (Application::HasInstance() && !m_UseLocalInput)
		{
			m_PhysicalViewport = { static_cast<float>(Application::Get().GetWindow().GetWidth()),
				static_cast<float>(Application::Get().GetWindow().GetHeight()) };
		}
		if (m_PhysicalViewport.x <= 0.0f || m_PhysicalViewport.y <= 0.0f)
			return false;
		const float scale = std::isfinite(UiScale()) && UiScale() > 0.0f ? UiScale() : 1.0f;
		if (m_FrameScale != scale) m_TextCache->Clear();
		m_FrameScale = scale;
		m_Viewport = m_PhysicalViewport / m_FrameScale;
		// The floating window's GL context is only made current for Render.
		// Resolve CPU metrics now, and create GPU atlases on first bake.
		PrepareFonts();
		TextLayout::Begin(this,
			[](void* owner, std::string_view text, float size, WuiFontFamily family, bool bold) {
				return static_cast<WuiRhiBackend*>(owner)->LayoutText(text, size, family, bold);
			},
			[](void* owner, uint64_t mount) {
				auto& cache = *static_cast<WuiRhiBackend*>(owner)->m_TextCache;
				if (cache.Mount != mount) cache.Clear();
				cache.Mount = mount;
				return cache.Revision;
			}, m_TextCache->Revision);
		m_TextCache->Active = true;
		const double now = glfwGetTime();
		if (m_LastTime > 0 && now > m_LastTime)
			m_Fps = static_cast<float>(1.0 / (now - m_LastTime));
		m_LastTime = now;
		if (m_UseLocalInput)
			m_LocalInput.BeginFrame(input, m_Viewport, m_Fps);
		else
			s_Input.BeginFrame(input, m_Viewport, m_Fps);
		return true;
	}

	void WuiRhiBackend::UseLocalInput(glm::vec2 viewport)
	{
		m_UseLocalInput = true;
		m_AppliedCursorIndex = -1;
		m_PhysicalViewport = viewport;
		m_Viewport = viewport / (UiScale() > 0.0f ? UiScale() : 1.0f);
		m_CursorWindow = nullptr;
	}

	void WuiRhiBackend::ReleaseResources()
	{
		m_AppliedCursorIndex = -1;
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_Cmds[slot] = nullptr;
			m_Vbs[slot] = nullptr;
			m_Ibs[slot] = nullptr;
			m_Ubos[slot] = nullptr;
			m_GlobalSets[slot] = nullptr;
			m_TextureSets[slot].clear();
			m_ResidentVertices[slot].clear();
		}
		m_Composition.reset();
		m_Shader = nullptr;
		m_Pipeline = nullptr;
		m_TextureLayout = nullptr;
		m_Sampler = nullptr;
		m_WhiteTexture = nullptr;
		m_UiPass = nullptr;
		m_UiColor = nullptr;
		m_UiFramebuffer = nullptr;
		m_UiWidth = m_UiHeight = 0;
		m_ActiveTexture = nullptr;
		for (FontFace& face : m_Faces)
		{
			face.AtlasTexture = nullptr;
			face.AtlasDirty = !face.Atlas.empty();
		}
		++m_TextureContentRevision;
		m_TextureChanged = true;
		m_DeviceKey = nullptr;
	}

	uint32_t WuiRhiBackend::InvalidateShaders()
	{
		++s_ShaderGeneration;
		return s_LiveInstances;
	}

	bool WuiRhiBackend::BuildShaderAndPipeline(const Rhi::Handle<Rhi::Device>& device, bool reload,
		Rhi::Handle<Rhi::Shader>& outShader, Rhi::Handle<Rhi::Pipeline>& outPipeline, std::string* error)
	{
		if (!device || !m_UiPass || !m_TextureLayout)
		{
			if (error) *error = "WUI backend is not initialized";
			return false;
		}

		Rhi::ShaderDesc shaderDesc;
		shaderDesc.DebugName = "WUI";
		Rhi::ShaderStageSource vertexStage;
		Rhi::ShaderStageSource pixelStage;
		if (reload)
		{
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/Wui_Ui.slang",
					"VSMain", "vs_6_0", vertexStage, error)
				|| !ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/Wui_Ui.slang",
					"PSMain", "ps_6_0", pixelStage, error))
				return false;
		}
		else
		{
			vertexStage = ShaderCompiler::CompileStage(
				Rhi::ShaderStage::Vertex, "assets/shaders/Wui_Ui.slang", "VSMain", "vs_6_0");
			pixelStage = ShaderCompiler::CompileStage(
				Rhi::ShaderStage::Fragment, "assets/shaders/Wui_Ui.slang", "PSMain", "ps_6_0");
		}
		shaderDesc.Stages.push_back(std::move(vertexStage));
		shaderDesc.Stages.push_back(std::move(pixelStage));
		Rhi::Handle<Rhi::Shader> shader = device->CreateShader(shaderDesc);
		if (!shader)
		{
			if (error) *error = "CreateShader failed for assets/shaders/Wui_Ui.slang";
			return false;
		}

		Rhi::PipelineDesc pipelineDesc;
		pipelineDesc.Shader = shader;
		pipelineDesc.RenderPass = m_IsVulkan ? Renderer::GetPresentRenderPass() : m_UiPass;
		pipelineDesc.DescriptorSetLayouts = { Renderer::GetGlobalDescriptorSetLayout(), m_TextureLayout };
		pipelineDesc.Topology = Rhi::PrimitiveTopology::TriangleList;
		pipelineDesc.Cull = Rhi::CullMode::None;
		pipelineDesc.VertexBindings.push_back({ 0, sizeof(Vertex), false });
		pipelineDesc.VertexAttributes = {
			{ 0, 0, Rhi::Format::R32G32_SFLOAT, 0 },
			{ 1, 0, Rhi::Format::R32G32B32A32_SFLOAT, 8 },
			{ 2, 0, Rhi::Format::R32G32_SFLOAT, 24 },
			{ 3, 0, Rhi::Format::R32G32B32A32_SFLOAT, 32 },
			{ 4, 0, Rhi::Format::R32G32B32A32_SFLOAT, 48 },
		};
		pipelineDesc.Blends.push_back({
			true,
			Rhi::BlendFactor::One, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
			Rhi::BlendFactor::One, Rhi::BlendFactor::OneMinusSrcAlpha, Rhi::BlendOp::Add,
			0xF });
		pipelineDesc.DepthStencil.DepthTest = false;
		pipelineDesc.DepthStencil.DepthWrite = false;
		pipelineDesc.DebugName = "WUI";
		Rhi::Handle<Rhi::Pipeline> pipeline = device->CreatePipeline(pipelineDesc);
		if (!pipeline)
		{
			if (error) *error = "CreatePipeline failed (WUI)";
			return false;
		}
		outShader = shader;
		outPipeline = pipeline;
		return true;
	}

	void WuiRhiBackend::EnsureResources()
	{
		const Rhi::Handle<Rhi::Device>& device = Renderer::GetDevice();
		if (!device)
			return;
		if (device.get() == m_DeviceKey && m_Pipeline)
		{
			if (m_SeenShaderGeneration != s_ShaderGeneration)
			{
				Rhi::Handle<Rhi::Shader> shader;
				Rhi::Handle<Rhi::Pipeline> pipeline;
				std::string error;
				if (BuildShaderAndPipeline(device, /*reload*/ true, shader, pipeline, &error))
				{
					const Rhi::Handle<Rhi::Shader> oldShader = m_Shader;
					const Rhi::Handle<Rhi::Pipeline> oldPipeline = m_Pipeline;
					m_Shader = shader;
					m_Pipeline = pipeline;
					Renderer::QueueRelease([oldShader, oldPipeline]() {});
				}
				else
				{
					WLD_CORE_ERROR("[wui] engine shader hot reload failed: {0}", error);
				}
				m_SeenShaderGeneration = s_ShaderGeneration;
			}
			return;
		}
		Renderer::RegisterDeviceReleaseHook(this, [this] {
			EndTextLayout();
			m_TextCache->Clear();
			m_TextCache->Loaded = false;
			ReleaseResources();
		});
		ReleaseResources();
		m_DeviceKey = device.get();
		m_IsVulkan = Renderer::GetBackendName() == "vulkan";

		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
			m_Cmds[slot] = device->CreateCommandBuffer("WuiBackend");

		Rhi::DescriptorSetLayoutDesc textureLayoutDesc;
		textureLayoutDesc.Bindings.push_back({ 1, Rhi::DescriptorType::CombinedImageSampler,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		m_TextureLayout = device->CreateDescriptorSetLayout(textureLayoutDesc);
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
			m_GlobalSets[slot] = device->CreateDescriptorSet(Renderer::GetGlobalDescriptorSetLayout());

		Rhi::SamplerDesc samplerDesc;
		samplerDesc.MinFilter = Rhi::Filter::Linear;
		samplerDesc.MagFilter = Rhi::Filter::Linear;
		samplerDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
		samplerDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
		m_Sampler = device->CreateSampler(samplerDesc);

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment colorAttachment;
		colorAttachment.Format = m_IsVulkan ? Rhi::Format::B8G8R8A8_UNORM : Rhi::Format::R8G8B8A8_UNORM;
		colorAttachment.Samples = Rhi::SampleCount::Count1;
		colorAttachment.Load = Rhi::LoadOp::Clear;
		colorAttachment.Store = Rhi::StoreOp::Store;
		colorAttachment.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		colorAttachment.FinalLayout = m_IsVulkan ? Rhi::AttachmentLayout::Present : Rhi::AttachmentLayout::ShaderReadOnly;
		passDesc.Attachments = { colorAttachment };
		Rhi::SubpassDesc subpass;
		subpass.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment } };
		passDesc.Subpasses = { subpass };
		passDesc.DebugName = "WuiTarget";
		m_UiPass = device->CreateRenderPass(passDesc);

		{
			std::string error;
			if (!BuildShaderAndPipeline(device, /*reload*/ false, m_Shader, m_Pipeline, &error))
			{
				WLD_CORE_ERROR("[wui] engine shader/pipeline creation failed: {0}", error);
			}
		}
		m_SeenShaderGeneration = s_ShaderGeneration;

		// Vertex data changes per frame. All slots can read the same immutable
		// index sequence since every UI primitive emits quads in the same order.
		Rhi::BufferDesc vertexDesc;
		vertexDesc.Size = static_cast<uint64_t>(MaxQuads) * 4 * sizeof(Vertex);
		vertexDesc.Usage = Rhi::BufferUsageVertex;
		vertexDesc.Memory = Rhi::MemoryHint::HostVisible;
		Rhi::BufferDesc indexDesc;
		indexDesc.Size = static_cast<uint64_t>(MaxQuads) * 6 * sizeof(uint32_t);
		indexDesc.Usage = Rhi::BufferUsageIndex;
		indexDesc.Memory = Rhi::MemoryHint::HostVisible;
		if (m_Indices.empty())
		{
			m_Indices.resize(MaxQuads * 6);
			for (uint32_t q = 0; q < MaxQuads; ++q)
			{
				const uint32_t v = q * 4;
				uint32_t* indices = m_Indices.data() + q * 6;
				indices[0] = v;
				indices[1] = v + 1;
				indices[2] = v + 2;
				indices[3] = v;
				indices[4] = v + 2;
				indices[5] = v + 3;
			}
		}
		indexDesc.InitialData = m_Indices.data();
		const auto quadIndices = device->CreateBuffer(indexDesc);
		Rhi::BufferDesc uboDesc;
		uboDesc.Size = sizeof(glm::mat4);
		uboDesc.Usage = Rhi::BufferUsageUniform;
		uboDesc.Memory = Rhi::MemoryHint::HostVisible;
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			m_Vbs[slot] = device->CreateBuffer(vertexDesc);
			m_Ibs[slot] = quadIndices;
			m_Ubos[slot] = device->CreateBuffer(uboDesc);
			Rhi::DescriptorWrite globalWrite;
			globalWrite.Binding = 0;
			globalWrite.Type = Rhi::DescriptorType::UniformBuffer;
			globalWrite.Buffer = m_Ubos[slot];
			m_GlobalSets[slot]->Update({ globalWrite });
		}

		Rhi::TextureDesc whiteDesc;
		whiteDesc.Type = Rhi::TextureType::Texture2D;
		whiteDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		whiteDesc.Extent = { 1, 1, 1 };
		whiteDesc.Usage = Rhi::TextureUsageSampled;
		m_WhiteTexture = device->CreateTexture(whiteDesc);
		const unsigned char white[4] = { 255, 255, 255, 255 };
		m_WhiteTexture->SetData(white, 4);

		m_VertexCount = 0;
		m_SubmittedIndices = 0;
		m_ActiveTexture = m_WhiteTexture;
		m_TextureChanged = true;
	}

	void WuiRhiBackend::PrepareFonts()
	{
		auto& cache = *m_TextCache;
		const auto device = Renderer::GetDevice().get();
		const auto generation = WuiTextureRegistry::Get().Generation();
		const auto now = std::chrono::steady_clock::now();
		bool reload = !cache.Loaded || cache.Device != device || cache.ResourceGeneration != generation;
		if (!reload && now < cache.CheckAt) return;
		cache.CheckAt = now + std::chrono::seconds(1);
		const bool packaged = UI::UiPackageOnly();
		const auto directory = packaged ? std::filesystem::path {} : Paths::EngineContentRoot() / "ui" / "fonts";
		reload |= directory != cache.Directory;
		cache.Directory = directory;
		for (size_t i = 0; i < m_Faces.size(); ++i)
		{
			std::error_code ec;
			std::filesystem::file_time_type time {};
			if (!packaged) time = std::filesystem::last_write_time(directory / FontNames[i], ec);
			std::string source;
			if (Application::HasInstance())
			{
				Vfs::StatInfo stat;
				if (Application::Get().GetContext().Vfs().Stat(std::string("engine/ui/fonts/") + FontNames[i], stat, ec))
					source = stat.mountId + "/" + std::to_string(stat.size);
			}
			reload |= time != cache.WriteTimes[i] || source != cache.Sources[i];
			cache.WriteTimes[i] = time;
			cache.Sources[i] = std::move(source);
		}
		if (!reload) return;
		cache.Loaded = true;
		cache.Device = device;
		cache.ResourceGeneration = generation;
		cache.Clear();
		++m_FontGeneration;
		for (size_t i = 0; i < m_Faces.size(); ++i)
		{
			auto& face = m_Faces[i];
			face.Index = static_cast<uint32_t>(i);
			std::vector<unsigned char> bytes;
			stbtt_fontinfo parsed {};
			const auto load = [&](int index) {
				if (index < 0 || !UI::ReadUiBytes(std::string("engine/ui/fonts/") + FontNames[index], bytes)
					|| bytes.size() < 12) return false;
				const int offset = stbtt_GetFontOffsetForIndex(bytes.data(), 0);
				return offset >= 0 && static_cast<size_t>(offset) <= bytes.size() - 12
					&& stbtt_InitFont(&parsed, bytes.data(), offset) != 0;
			};
			const bool loaded = load(static_cast<int>(i)) || load(FallbackFaces[i]);
			if (loaded && face.Info && bytes == face.Ttf) continue;
			face.Glyphs.clear();
			face.GlyphIndexLut.clear();
			face.RawAdvanceLut.clear();
			face.Atlas.clear();
			face.CursorX = face.CursorY = 1;
			face.RowH = face.PeakRows = 0;
			face.NeedsReset = face.AtlasDirty = false;
			face.GameSizeFactor = 1.0f;
			if (!loaded)
			{
				WLD_CORE_WARN("[wui-font] cannot load {0} or its fallback", FontNames[i]);
				delete face.Info;
				face.Info = nullptr;
				face.Ttf.clear();
				face.ScaleFor1Px = 0.0f;
				continue;
			}
			if (!face.Info) face.Info = new stbtt_fontinfo;
			face.Ttf = std::move(bytes);
			*face.Info = parsed; // vector move preserves the bytes referenced by stbtt.
			face.ScaleFor1Px = stbtt_ScaleForPixelHeight(face.Info, 1.0f);
			face.GameSizeFactor = (i == 2 || i == 5) && face.ScaleFor1Px > 0.0f
				? 0.86f * stbtt_ScaleForMappingEmToPixels(face.Info, 1.0f) / face.ScaleFor1Px : 1.0f;
			if (!face.AtlasTexture)
				if (const char* atlasSize = std::getenv("WLD_WUI_ATLAS"))
				{
					const int size = std::atoi(atlasSize);
					if (size >= 64 && size <= 4096)
						face.AtlasW = face.AtlasH = static_cast<uint32_t>(size);
				}
		}
	}

	WuiRhiBackend::FontFace* WuiRhiBackend::PrimaryFace(WuiFontFamily family, bool bold)
	{
		if (m_Faces.size() < 5)
			return nullptr;
		if (family == WuiFontFamily::Monospace)
			return &m_Faces[bold ? 4 : 3];
		return &m_Faces[bold ? 1 : 0];
	}

	int WuiRhiBackend::FindGlyphIndexFast(FontFace& face, uint32_t cp)
	{
		if (!face.Info)
			return 0;
		if (cp < 65536)
		{
			if (face.GlyphIndexLut.empty())
				face.GlyphIndexLut.assign(65536, -2);
			const int32_t cached = face.GlyphIndexLut[cp];
			if (cached != -2)
				return cached;
			const int idx = stbtt_FindGlyphIndex(face.Info, static_cast<int>(cp));
			face.GlyphIndexLut[cp] = idx;
			return idx;
		}
		return stbtt_FindGlyphIndex(face.Info, static_cast<int>(cp));
	}

	WuiRhiBackend::FontFace* WuiRhiBackend::FaceForCodepoint(WuiFontFamily family, bool bold, uint32_t codepoint)
	{
		FontFace* primary = PrimaryFace(family, bold);
		if (codepoint == '\t' || codepoint == '\r' || codepoint == '\n' || codepoint == 0)
			return primary;
		if (primary && primary->Info && FindGlyphIndexFast(*primary, codepoint) != 0)
			return primary;
		if (bold && m_Faces.size() > 5 && m_Faces[5].Info && FindGlyphIndexFast(m_Faces[5], codepoint))
			return &m_Faces[5];
		FontFace* fallback = m_Faces.size() > 2 ? &m_Faces[2] : nullptr;
		if (fallback && fallback->Info)
			return fallback;
		return primary ? primary : fallback;
	}

	void WuiRhiBackend::ResetFaceAtlas(FontFace& face)
	{
		face.Glyphs.clear();
		face.Atlas.assign(static_cast<size_t>(face.AtlasW) * face.AtlasH * 4, 0);
		face.CursorX = 1;
		face.CursorY = 1;
		face.RowH = 0;
		face.PeakRows = 0;
		face.AtlasDirty = true;
		face.NeedsReset = false;
		++face.Resets;
	}

	static float BucketStep(float pixelSize)
	{
		float step = 0.25f;
		while (step < pixelSize * 0.008f && step < 2.0f)
			step *= 2.0f;
		return step;
	}

	WuiRhiBackend::Glyph& WuiRhiBackend::Bake(FontFace& face, uint32_t codepoint, float pixelSize)
	{
		if (!face.AtlasTexture)
		{
			Rhi::TextureDesc atlas;
			atlas.Type = Rhi::TextureType::Texture2D;
			atlas.Format = Rhi::Format::R8G8B8A8_UNORM;
			atlas.Extent = { face.AtlasW, face.AtlasH, 1 };
			atlas.Usage = Rhi::TextureUsageSampled;
			face.AtlasTexture = Renderer::GetDevice()->CreateTexture(atlas);
		}
		if (face.Atlas.empty()) face.Atlas.resize(static_cast<size_t>(face.AtlasW) * face.AtlasH * 4);
		const float step = BucketStep(pixelSize);
		const uint32_t sizeStep = static_cast<uint32_t>(std::max(1.0f, std::round(pixelSize / step)));
		const float bucketSize = static_cast<float>(sizeStep) * step;
		const uint32_t quant = static_cast<uint32_t>(std::max(24.0f, std::round(bucketSize * 4.0f)));
		const uint64_t key = (static_cast<uint64_t>(quant) << 32) | codepoint;
		auto it = face.Glyphs.find(key);
		if (it != face.Glyphs.end())
			return it->second;

		Glyph glyph;
		glyph.PixelSize = static_cast<float>(quant) / 4.0f;
		if (FindGlyphIndexFast(face, codepoint) == 0 && face.MissingGlyphLogs < 8)
		{
			++face.MissingGlyphLogs;
			WLD_CORE_WARN("[wui-font] face#{0} has no glyph for U+{1:X} at {2}px — will draw blank",
				face.Index, codepoint, glyph.PixelSize);
		}
		const float scale = stbtt_ScaleForPixelHeight(face.Info, glyph.PixelSize);
		int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		stbtt_GetCodepointBitmapBox(face.Info, codepoint, scale, scale, &x0, &y0, &x1, &y1);
		const int width = x1 - x0;
		const int height = y1 - y0;
		bool placed = false;
		if (width > 0 && height > 0)
		{
			if (face.CursorX + width + 1 >= face.AtlasW)
			{
				face.CursorX = 1;
				face.CursorY += face.RowH + 1;
				face.RowH = 0;
			}
			if (face.CursorX + width + 1 < face.AtlasW && face.CursorY + height + 1 < face.AtlasH)
			{
				std::vector<unsigned char> bitmap(static_cast<size_t>(width) * height);
				stbtt_MakeCodepointBitmap(face.Info, bitmap.data(), width, height, width, scale, scale, codepoint);
				for (int row = 0; row < height; ++row)
					for (int col = 0; col < width; ++col)
					{
						const size_t dst = (static_cast<size_t>(face.CursorY + row) * face.AtlasW + face.CursorX + col) * 4;
						const unsigned char v = bitmap[static_cast<size_t>(row) * width + col];
						face.Atlas[dst] = 255;
						face.Atlas[dst + 1] = 255;
						face.Atlas[dst + 2] = 255;
						face.Atlas[dst + 3] = v;
					}
				glyph.X = static_cast<float>(face.CursorX);
				glyph.Y = static_cast<float>(face.CursorY);
				glyph.W = static_cast<float>(width);
				glyph.H = static_cast<float>(height);
				face.CursorX += width + 1;
				face.RowH = std::max(face.RowH, static_cast<uint32_t>(height));
				face.PeakRows = std::max(face.PeakRows, face.CursorY + face.RowH + 1);
				face.Bakes += 1;
				face.AtlasDirty = true;
				placed = true;
			}
		}
		if (!placed && width > 0 && height > 0 && s_LegacyBlankBake)
		{
			glyph.OffsetX = static_cast<float>(x0);
			glyph.OffsetY = static_cast<float>(y0);
			return face.Glyphs.emplace(key, glyph).first->second;
		}
		if (!placed && width > 0 && height > 0)
		{
			//
			face.NeedsReset = true;
			face.FullHits += 1;
			if (face.AtlasFullLogs < 8)
			{
				++face.AtlasFullLogs;
				WLD_CORE_WARN("[wui-font] face#{0} atlas full at U+{1:X} ({2}x{3}, peak rows {4}) — rebuild next frame",
					face.Index, codepoint, face.AtlasW, face.AtlasH, face.PeakRows);
			}
			Glyph* nearest = nullptr;
			uint32_t nearestDistance = 0xFFFFFFFFu;
			for (auto& entry : face.Glyphs)
			{
				if (static_cast<uint32_t>(entry.first & 0xFFFFFFFFull) != codepoint)
					continue;
				const uint32_t cached = static_cast<uint32_t>(entry.first >> 32);
				const uint32_t distance = cached > quant ? cached - quant : quant - cached;
				if (distance < nearestDistance)
				{
					nearestDistance = distance;
					nearest = &entry.second;
				}
			}
			if (nearest != nullptr)
				return *nearest;
		}
		glyph.OffsetX = static_cast<float>(x0);
		glyph.OffsetY = static_cast<float>(y0);
		if (!placed && width > 0 && height > 0)
		{
			face.Fallback = glyph;
			return face.Fallback;
		}
		const auto result = face.Glyphs.emplace(key, glyph);
		return result.first->second;
	}

	float WuiRhiBackend::AdvanceOf(FontFace* face, uint32_t codepoint, float fontSize)
	{
		if (codepoint == '\r' || codepoint == '\n')
			return 0.0f;
		if (!face || !face->Info)
			return fontSize * (codepoint == '\t' ? 2.4f : (codepoint < 0x80 ? 0.6f : 1.0f));

		const uint32_t queryCp = (codepoint == '\t') ? ' ' : codepoint;
		int advance = 0;
		if (queryCp < 65536)
		{
			if (face->RawAdvanceLut.empty())
				face->RawAdvanceLut.assign(65536, -1);
			const int32_t cached = face->RawAdvanceLut[queryCp];
			if (cached >= 0)
				advance = cached;
			else
			{
				stbtt_GetCodepointHMetrics(face->Info, static_cast<int>(queryCp), &advance, nullptr);
				face->RawAdvanceLut[queryCp] = advance;
			}
		}
		else
		{
			stbtt_GetCodepointHMetrics(face->Info, static_cast<int>(queryCp), &advance, nullptr);
		}

		float width = advance * (face->ScaleFor1Px * fontSize);
		if (codepoint == '\t')
			width *= 4.0f;
		return width;
	}

	TextLayout::Result WuiRhiBackend::LayoutText(std::string_view text, float fontSize, WuiFontFamily family, bool bold)
	{
		if (!(fontSize > 0.0f) || !std::isfinite(fontSize)) fontSize = 15.0f;
		// Each backend owns one mount, device, font generation and scale at a
		// time. Their transitions clear this cache before the first lookup.
		auto& cache = *m_TextCache;
		const size_t hash = std::hash<std::string_view>{}(text) ^ (std::hash<float>{}(fontSize) << 1)
			^ (static_cast<size_t>(family) << 2) ^ size_t(bold);
		auto range = cache.Index.equal_range(hash);
		for (auto it = range.first; it != range.second; ++it)
		{
			const auto entry = it->second;
			if (entry->Size != fontSize || entry->Family != family || entry->Bold != bold || entry->Text != text)
				continue;
			cache.Lru.splice(cache.Lru.begin(), cache.Lru, entry);
			++m_LayoutHits;
			return entry->Layout;
		}

		++m_LayoutBuilds;
		auto run = std::make_shared<TextLayout::Run>();
		run->Bytes = text.size();
		run->Baseline = fontSize * 0.8f;
		if (const auto* primary = PrimaryFace(family, bold); primary && primary->Info)
		{
			int ascent = 0;
			stbtt_GetFontVMetrics(primary->Info, &ascent, nullptr, nullptr);
			run->Baseline = ascent * (primary->ScaleFor1Px * fontSize);
		}
		run->Glyphs.reserve(std::min<size_t>(text.size(), 1024));
		for (size_t byte = 0; byte < text.size();)
		{
			const auto start = byte;
			const auto cp = TextLayout::Decode(text, byte);
			auto* face = FaceForCodepoint(family, bold, cp);
			const float size = family == WuiFontFamily::Game && face ? fontSize * face->GameSizeFactor : fontSize;
			const float advance = AdvanceOf(face, cp, size);
			const bool missing = !face || !face->Info || !FindGlyphIndexFast(*face, cp);
			run->Glyphs.push_back({ start, cp, run->Width, advance, size * m_FrameScale,
				static_cast<uint8_t>(face ? face->Index : 0), missing });
			run->Width += advance;
		}

		const size_t bytes = sizeof(TextCache::Entry) + sizeof(TextLayout::Run) + text.size()
			+ run->Glyphs.capacity() * sizeof(TextLayout::Placement);
		if (bytes > TextCache::MaxBytes) return run;
		while (cache.Lru.size() >= TextCache::MaxEntries || cache.Bytes + bytes > TextCache::MaxBytes)
		{
			auto oldest = std::prev(cache.Lru.end());
			const auto matches = cache.Index.equal_range(oldest->Hash);
			for (auto it = matches.first; it != matches.second; ++it)
				if (it->second == oldest) { cache.Index.erase(it); break; }
			cache.Bytes -= oldest->Bytes;
			cache.Lru.pop_back();
			++m_LayoutEvictions;
		}
		cache.Lru.push_front({ hash, bytes, std::string(text), run, fontSize, family, bold });
		cache.Index.emplace(hash, cache.Lru.begin());
		cache.Bytes += bytes;
		return run;
	}

	WuiRhiBackend::Vertex* WuiRhiBackend::AllocateQuad()
	{
		if (m_VertexCount >= MaxQuads * 4)
		{
			static bool s_BufferOverflowLogged = false;
			if (!s_BufferOverflowLogged)
			{
				s_BufferOverflowLogged = true;
				WLD_CORE_WARN("[wui] UI buffer capacity exceeded (MaxQuads={0}), truncating excess quads", MaxQuads);
			}
			return nullptr;
		}
		// Grow CPU staging only when we reach a new high water mark.
		if (m_VertexCount == m_Vertices.size())
		{
			const size_t firstQuad = m_VertexCount / 4;
			const size_t capacity = std::min<size_t>(MaxQuads, std::max<size_t>(256, firstQuad * 2));
			m_Vertices.resize(capacity * 4);
		}
		Vertex* quad = m_Vertices.data() + m_VertexCount;
		m_VertexCount += 4;
		return quad;
	}

	void WuiRhiBackend::PushQuad(const WuiRect& rect, const WuiColor& color, const WuiRect& uv)
	{
		Vertex* quad = AllocateQuad();
		if (!quad) return;
		const float x1 = rect.X + rect.W;
		const float y1 = rect.Y + rect.H;
		quad[0] = { rect.X, rect.Y, color.R, color.G, color.B, color.A, uv.X, uv.Y };
		quad[1] = { x1, rect.Y, color.R, color.G, color.B, color.A, uv.X + uv.W, uv.Y };
		quad[2] = { x1, y1, color.R, color.G, color.B, color.A, uv.X + uv.W, uv.Y + uv.H };
		quad[3] = { rect.X, y1, color.R, color.G, color.B, color.A, uv.X, uv.Y + uv.H };
	}

	void WuiRhiBackend::PushSolidQuad(const WuiRect& rect, const WuiColor& color)
	{
		PushQuad(rect, color, { -1.0f, 0.0f, 0.0f, 0.0f });
	}

	void WuiRhiBackend::PushQuadVertices(const std::array<glm::vec2, 4>& positions, const WuiColor& color)
	{
		Vertex* quad = AllocateQuad();
		if (!quad) return;
		for (size_t i = 0; i < positions.size(); ++i)
			quad[i] = { positions[i].x, positions[i].y, color.R, color.G, color.B, color.A, -1.0f, 0.0f };
	}

	void WuiRhiBackend::PushGradientQuad(const WuiRect& rect, const std::array<WuiColor, 4>& corners)
	{
		Vertex* quad = AllocateQuad();
		if (!quad) return;
		const glm::vec2 positions[4] = {
			{ rect.X, rect.Y },
			{ rect.X + rect.W, rect.Y },
			{ rect.X + rect.W, rect.Y + rect.H },
			{ rect.X, rect.Y + rect.H },
		};
		for (size_t i = 0; i < corners.size(); ++i)
		{
			const WuiColor& color = corners[i];
			quad[i] = { positions[i].x, positions[i].y, color.R, color.G, color.B, color.A, -1.0f, 0.0f };
		}
	}

	void WuiRhiBackend::SetActiveTexture(const Rhi::Handle<Rhi::Texture>& texture)
	{
		if (texture.get() == m_ActiveTexture.get())
			return;
		Flush();
		m_ActiveTexture = texture;
		m_TextureChanged = true;
	}

	Rhi::Handle<Rhi::DescriptorSet> WuiRhiBackend::TextureSetFor(const Rhi::Handle<Rhi::Texture>& texture)
	{
		const uint32_t slot = FrameSlot();
		auto& textureSets = m_TextureSets[slot];
		const void* key = texture.get();
		auto it = textureSets.find(key);
		if (it != textureSets.end())
			return it->second;
		Rhi::Handle<Rhi::DescriptorSet> set = Renderer::GetDevice()->CreateDescriptorSet(m_TextureLayout);
		if (set)
		{
			Rhi::DescriptorWrite write;
			write.Binding = 1;
			write.Type = Rhi::DescriptorType::CombinedImageSampler;
			write.Texture = texture;
			write.Sampler = m_Sampler;
			set->Update({ write });
		}
		textureSets.emplace(key, set);
		return set;
	}

	uint32_t WuiRhiBackend::FrameSlot() const
	{
		return static_cast<uint32_t>(Renderer::FrameSlot()) % kFramesInFlight;
	}

	void WuiRhiBackend::ReleaseStaleTextureSets()
	{
		std::vector<std::unordered_map<const void*, Rhi::Handle<Rhi::DescriptorSet>>> stale;
		stale.reserve(kFramesInFlight);
		for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			if (m_TextureSets[slot].empty())
				continue;
			stale.push_back(std::move(m_TextureSets[slot]));
			m_TextureSets[slot].clear();
		}
		if (stale.empty())
			return;
		Renderer::QueueRelease([stale = std::move(stale)]() mutable { stale.clear(); });
	}

	void WuiRhiBackend::Flush()
	{
		// A clip or texture change ends a draw range, not the upload. Preserve
		// draw order and the current scissor; the frame buffers stay bound.
		const size_t end = m_VertexCount / 4 * 6;
		if (end == m_SubmittedIndices)
			return;
		const auto& cmd = m_Cmds[FrameSlot()];
		if (m_TextureChanged)
		{
			cmd->BindDescriptorSet(TextureSetFor(m_ActiveTexture), 1);
			m_TextureChanged = false;
		}
		cmd->DrawIndexed(static_cast<uint32_t>(end - m_SubmittedIndices), 1,
			static_cast<uint32_t>(m_SubmittedIndices));
		m_SubmittedIndices = end;
	}

	void WuiRhiBackend::UploadGeometry(uint32_t slot)
	{
		if (!m_SubmittedIndices)
			return;
		// The other slots can still be in flight. Keep this slot's high-water
		// tail: temporarily hiding widgets does not overwrite their GPU bytes.
		auto& resident = m_ResidentVertices[slot];
		const size_t shared = std::min(resident.size(), m_VertexCount);
		const auto same = [&](size_t i, size_t count) {
			return std::memcmp(resident.data() + i, m_Vertices.data() + i, count * sizeof(Vertex)) == 0;
		};
		if (shared == m_VertexCount && same(0, shared)) return;

		// Separate distant animated widgets without issuing a driver call per
		// changed quad. Merge adjacent dirty blocks and cap the number of writes.
		struct Span { size_t First, End; };
		std::array<Span, 8> dirty;
		size_t count = 0;
		const auto add = [&](size_t first, size_t end) {
			if (count && (dirty[count - 1].End == first || count == dirty.size()))
				dirty[count - 1].End = end;
			else dirty[count++] = {first, end};
		};
		constexpr size_t block = 4096 / sizeof(Vertex);
		for (size_t first = 0; first < shared; first += block)
		{
			const size_t n = std::min(block, shared - first);
			if (!same(first, n)) add(first, first + n);
		}
		if (shared < m_VertexCount)
		{
			add(shared, m_VertexCount);
			resident.resize(m_VertexCount);
		}
		for (size_t i = 0; i < count; ++i)
		{
			auto [first, end] = dirty[i];
			while (first < end && first < shared && same(first, 1)) ++first;
			while (end > first && end <= shared && same(end - 1, 1)) --end;
			const auto bytes = (end - first) * sizeof(Vertex);
			m_Vbs[slot]->SetData(m_Vertices.data() + first, bytes, first * sizeof(Vertex));
			std::memcpy(resident.data() + first, m_Vertices.data() + first, bytes);
			m_UploadedVertexBytes += bytes;
		}
	}

	void WuiRhiBackend::ApplyScissor(const WuiRect& rect)
	{
		const uint32_t slot = FrameSlot();
		if (!m_Cmds[slot])
			return;
		const float scale = m_FrameScale;
		const float px = rect.X * scale;
		const float py = rect.Y * scale;
		const float pw = rect.W * scale;
		const float ph = rect.H * scale;
		Rhi::Scissor scissor;
		scissor.X = std::max(0, static_cast<int32_t>(px));
		scissor.Width = static_cast<uint32_t>(std::max(0.0f, pw));
		if (m_IsVulkan)
		{
			scissor.Y = std::max(0, static_cast<int32_t>(py));
		}
		else
		{
			const int32_t top = static_cast<int32_t>(py);
			const int32_t height = std::max(0, static_cast<int32_t>(ph));
			scissor.Y = std::max(0, static_cast<int32_t>(m_PhysicalViewport.y) - top - height);
		}
		scissor.Height = static_cast<uint32_t>(std::max(0.0f, ph));
		m_Cmds[slot]->SetScissor(scissor);
	}

	void WuiRhiBackend::DrawText(const WuiDrawCommand& command)
	{
		const float scale = m_FrameScale;
		const float designSize = command.FontSize > 0 && std::isfinite(command.FontSize) ? command.FontSize : 15.0f;
		const auto run = LayoutText(command.Text, designSize, command.Family, command.Bold);
		// The run carries the exact text, scale, size, font family and weight.
		// Editing and mixed-face runs still emit their individual draw ranges.
		auto& cache = *m_TextCache;
		TextCache::Label* label = nullptr;
		if (command.TextCaretByte < 0 && command.TextCursorByte < 0 && command.TextSelStart < 0 &&
			!run->Glyphs.empty() && cache.NextLabel < TextCache::MaxEntries)
		{
			if (cache.NextLabel == cache.Labels.size()) cache.Labels.emplace_back();
			label = &cache.Labels[cache.NextLabel++];
			const auto& c = command.Color;
			const auto& s = command.TextShadowColor;
			const auto& o = command.TextOutlineColor;
			const std::array<float, 17> style = {command.Rect.X, command.Rect.Y, c.R, c.G, c.B, c.A,
				command.TextShadowOffset.x, command.TextShadowOffset.y, s.R, s.G, s.B, s.A,
				command.TextOutlineSize, o.R, o.G, o.B, o.A};
			if (label->End > label->First && label->First == m_VertexCount &&
				std::memcmp(label->Style.data(), style.data(), style.size() * sizeof(float)) == 0 &&
				label->Layout.lock() == run && label->Resets == m_Faces[label->Face].Resets && m_Faces[label->Face].AtlasTexture)
			{
				SetActiveTexture(m_Faces[label->Face].AtlasTexture);
				m_VertexCount = label->End;
				return;
			}
			label->End = 0;
			label->First = static_cast<uint32_t>(m_VertexCount);
			label->Style = style;
		}
		FontFace* activeFace = nullptr;
		const float baseline = command.Rect.Y + run->Baseline;
		if (command.TextSelStart >= 0 && command.TextSelEnd > command.TextSelStart)
		{
			const float x0 = run->Position(command.TextSelStart);
			const float x1 = run->Position(command.TextSelEnd);
			if (x1 > x0)
				PushSolidQuad({ command.Rect.X + x0, command.Rect.Y, x1 - x0, designSize },
					{ 0.3f, 0.5f, 0.9f, 0.45f });
		}

		const auto emitGlyphPass = [&](float offsetX, float offsetY, const WuiColor& passColor, bool drawMissingBox)
		{
			const float snapBase = std::round((baseline + offsetY) * scale) / scale;
			for (const auto& item : run->Glyphs)
			{
				const auto cp = item.Codepoint;
				if (cp == '\t' || cp == '\r' || cp == '\n') continue;
				auto& face = m_Faces[item.Face];
				const float pen = std::round((command.Rect.X + offsetX + item.X) * scale) / scale;
				const auto* glyph = item.Missing ? nullptr : &Bake(face, cp, item.PixelSize);
				if (!glyph || glyph == &face.Fallback || !face.AtlasTexture)
				{
					label = nullptr;
					if (!drawMissingBox) continue;
					if (s_FontMissLogs < 8)
					{
						++s_FontMissLogs;
						WLD_CORE_WARN("[wui-font] face#{0} missing U+{1:X} in generation {2}", face.Index, cp, m_FontGeneration);
					}
					const float boxW = std::max(2.0f, item.Advance * 0.82f);
					const float boxH = std::max(2.0f, designSize * 0.62f);
					const float t = std::max(1.0f, designSize * 0.07f);
					const float y = snapBase - boxH;
					PushSolidQuad({ pen, y, boxW, t }, passColor);
					PushSolidQuad({ pen, y + boxH - t, boxW, t }, passColor);
					PushSolidQuad({ pen, y + t, t, boxH - 2 * t }, passColor);
					PushSolidQuad({ pen + boxW - t, y + t, t, boxH - 2 * t }, passColor);
					continue;
				}
				if (glyph->W <= 0 || glyph->H <= 0) continue;
				const float ratio = item.PixelSize / (glyph->PixelSize * scale);
				if (activeFace != &face)
				{
					if (activeFace) label = nullptr;
					activeFace = &face;
					SetActiveTexture(face.AtlasTexture);
				}
				PushQuad({ pen + glyph->OffsetX * ratio, snapBase + glyph->OffsetY * ratio,
					glyph->W * ratio, glyph->H * ratio }, passColor,
					{ glyph->X / face.AtlasW, glyph->Y / face.AtlasH, glyph->W / face.AtlasW, glyph->H / face.AtlasH });
			}
		};

		if (command.TextShadowColor.A > 0.001f &&
			(std::fabs(command.TextShadowOffset.x) > 0.01f || std::fabs(command.TextShadowOffset.y) > 0.01f))
		{
			WuiColor shadowCol = command.TextShadowColor;
			shadowCol.A *= command.Color.A;
			emitGlyphPass(command.TextShadowOffset.x, command.TextShadowOffset.y, shadowCol, false);
		}

		if (command.TextOutlineSize > 0.05f && command.TextOutlineColor.A > 0.001f)
		{
			const float r = std::min(command.TextOutlineSize, 6.0f);
			const float d = r * 0.70710678f;
			WuiColor outlineCol = command.TextOutlineColor;
			outlineCol.A *= command.Color.A;
			const glm::vec2 offsets[8] = {
				{ -r, 0.0f }, { r, 0.0f }, { 0.0f, -r }, { 0.0f, r },
				{ -d, -d },   { d, -d },   { -d, d },    { d, d }
			};
			for (const glm::vec2& off : offsets)
				emitGlyphPass(off.x, off.y, outlineCol, false);
		}

		emitGlyphPass(0.0f, 0.0f, command.Color, true);
		if (label && activeFace && m_VertexCount > label->First && m_VertexCount < MaxQuads * 4 && !activeFace->NeedsReset)
		{
			label->Layout = run;
			label->Face = activeFace->Index;
			label->Resets = activeFace->Resets;
			label->End = static_cast<uint32_t>(m_VertexCount);
		}

		if (command.TextCaretByte >= 0)
		{
			const float caretX = command.Rect.X +
				run->Position(command.TextCaretByte);
			const bool visible = std::fmod(glfwGetTime(), 1.0) < 0.5;
			if (visible)
				PushSolidQuad({ caretX, command.Rect.Y, 1.5f, designSize }, command.Color);
		}

		if (command.TextCursorByte >= 0)
		{
			const float cursorX = command.Rect.X +
				run->Position(command.TextCursorByte);
			PushSolidQuad({ cursorX, command.Rect.Y, 1.0f, designSize }, command.Color);
		}
	}

	void WuiRhiBackend::DrawRectCommand(const WuiDrawCommand& command, bool outline)
	{
		const WuiRect& r = command.Rect;
		if (r.W <= 0.0f || r.H <= 0.0f || command.Color.A <= 0.0005f)
			return;

		static constexpr int kPointsPerCorner = 6;
		static constexpr int kContourCount = 4 * kPointsPerCorner;
		static const glm::vec2 kUnitDirs[kContourCount] = {
			{ 1.000000f, 0.000000f }, { 0.951057f, 0.309017f }, { 0.809017f, 0.587785f },
			{ 0.587785f, 0.809017f }, { 0.309017f, 0.951057f }, { 0.000000f, 1.000000f },
			{ 0.000000f, 1.000000f }, { -0.309017f, 0.951057f }, { -0.587785f, 0.809017f },
			{ -0.809017f, 0.587785f }, { -0.951057f, 0.309017f }, { -1.000000f, 0.000000f },
			{ -1.000000f, 0.000000f }, { -0.951057f, -0.309017f }, { -0.809017f, -0.587785f },
			{ -0.587785f, -0.809017f }, { -0.309017f, -0.951057f }, { 0.000000f, -1.000000f },
			{ 0.000000f, -1.000000f }, { 0.309017f, -0.951057f }, { 0.587785f, -0.809017f },
			{ 0.809017f, -0.587785f }, { 0.951057f, -0.309017f }, { 1.000000f, 0.000000f }
		};

		const auto buildContour = [&](const WuiRect& box, float rad, float expand, std::array<glm::vec2, kContourCount>& outPts)
		{
			const float maxR = 0.5f * std::min(std::max(0.0f, box.W), std::max(0.0f, box.H));
			const float cr = std::clamp(rad, 0.0f, maxR);
			const float effR = std::max(0.0f, cr + expand);
			const glm::vec2 centers[4] = {
				{ box.X + box.W - cr, box.Y + box.H - cr },
				{ box.X + cr,         box.Y + box.H - cr },
				{ box.X + cr,         box.Y + cr },
				{ box.X + box.W - cr, box.Y + cr }
			};
			for (int q = 0; q < 4; ++q)
			{
				for (int s = 0; s < kPointsPerCorner; ++s)
				{
					const int idx = q * kPointsPerCorner + s;
					outPts[static_cast<size_t>(idx)] = centers[q] + kUnitDirs[idx] * effR;
				}
			}
		};

		const auto emitColoredQuad = [&](
			const glm::vec2& p0, const WuiColor& c0,
			const glm::vec2& p1, const WuiColor& c1,
			const glm::vec2& p2, const WuiColor& c2,
			const glm::vec2& p3, const WuiColor& c3)
		{
			Vertex* quad = AllocateQuad();
			if (!quad) return;
			quad[0] = { p0.x, p0.y, c0.R, c0.G, c0.B, c0.A, -1.0f, 0.0f };
			quad[1] = { p1.x, p1.y, c1.R, c1.G, c1.B, c1.A, -1.0f, 0.0f };
			quad[2] = { p2.x, p2.y, c2.R, c2.G, c2.B, c2.A, -1.0f, 0.0f };
			quad[3] = { p3.x, p3.y, c3.R, c3.G, c3.B, c3.A, -1.0f, 0.0f };
		};

		const float maxRadius = 0.5f * std::min(r.W, r.H);
		const float radius = std::clamp(command.Rounding, 0.0f, maxRadius);
		const float bevel = std::clamp(command.BevelStrength, 0.0f, 1.0f);

		if (!outline && command.ShadowSize > 0.1f && command.ShadowColor.A > 0.001f)
		{
			const WuiRect sr { r.X + command.ShadowOffset.x, r.Y + command.ShadowOffset.y, r.W, r.H };
			const float spread = std::min(command.ShadowSize, 48.0f);
			const WuiColor sc0 { command.ShadowColor.R, command.ShadowColor.G, command.ShadowColor.B,
				command.ShadowColor.A * command.Color.A * 0.72f };
			const WuiColor scMid { command.ShadowColor.R, command.ShadowColor.G, command.ShadowColor.B,
				command.ShadowColor.A * command.Color.A * 0.26f };
			const WuiColor scOuter { command.ShadowColor.R, command.ShadowColor.G, command.ShadowColor.B, 0.0f };

			std::array<glm::vec2, kContourCount> ring0 {};
			std::array<glm::vec2, kContourCount> ringMid {};
			std::array<glm::vec2, kContourCount> ringOuter {};
			buildContour(sr, radius, -0.5f, ring0);
			buildContour(sr, radius, spread * 0.42f, ringMid);
			buildContour(sr, radius, spread, ringOuter);

			const glm::vec2 center { sr.X + sr.W * 0.5f, sr.Y + sr.H * 0.5f };
			for (int k = 0; k < kContourCount / 2; ++k)
			{
				const size_t i0 = static_cast<size_t>(2 * k);
				const size_t i1 = static_cast<size_t>(2 * k + 1);
				const size_t i2 = static_cast<size_t>((2 * k + 2) % kContourCount);
				emitColoredQuad(center, sc0, ring0[i0], sc0, ring0[i1], sc0, ring0[i2], sc0);
			}
			for (size_t i = 0; i < kContourCount; ++i)
			{
				const size_t next = (i + 1) % kContourCount;
				emitColoredQuad(ring0[i], sc0, ringMid[i], scMid, ringMid[next], scMid, ring0[next], sc0);
				emitColoredQuad(ringMid[i], scMid, ringOuter[i], scOuter, ringOuter[next], scOuter, ringMid[next], scMid);
			}
		}

		if (!outline)
		{
			const auto sampleBevelColor = [&](float y, float alphaScale) -> WuiColor
			{
				if (bevel <= 0.001f)
					return WuiColor { command.Color.R, command.Color.G, command.Color.B, command.Color.A * alphaScale };
				const float t = std::clamp((y - r.Y) / std::max(1.0f, r.H), 0.0f, 1.0f);
				const float lift = (1.0f - t) * (0.075f * bevel);
				const float shade = 1.0f - t * (0.095f * bevel);
				return WuiColor {
					std::clamp(command.Color.R * shade + lift, 0.0f, 1.0f),
					std::clamp(command.Color.G * shade + lift, 0.0f, 1.0f),
					std::clamp(command.Color.B * shade + lift, 0.0f, 1.0f),
					command.Color.A * alphaScale
				};
			};

			if (radius <= 0.35f)
			{
				if (bevel <= 0.001f)
				{
					PushSolidQuad(r, command.Color);
				}
				else
				{
					const WuiColor topCol = sampleBevelColor(r.Y, 1.0f);
					const WuiColor botCol = sampleBevelColor(r.Y + r.H, 1.0f);
					PushGradientQuad(r, { topCol, topCol, botCol, botCol });
					if (r.W >= 6.0f && r.H >= 6.0f)
					{
						PushSolidQuad({ r.X + 1.0f, r.Y + 1.0f, r.W - 2.0f, 1.0f },
							{ 1.0f, 1.0f, 1.0f, 0.11f * bevel * command.Color.A });
					}
				}
				return;
			}

			const float aa = 0.65f;
			std::array<glm::vec2, kContourCount> innerPts {};
			std::array<glm::vec2, kContourCount> outerPts {};
			buildContour(r, radius, -aa * 0.45f, innerPts);
			buildContour(r, radius, aa * 0.55f, outerPts);

			const glm::vec2 center { r.X + r.W * 0.5f, r.Y + r.H * 0.5f };
			const WuiColor centerCol = sampleBevelColor(center.y, 1.0f);
			for (int k = 0; k < kContourCount / 2; ++k)
			{
				const size_t i0 = static_cast<size_t>(2 * k);
				const size_t i1 = static_cast<size_t>(2 * k + 1);
				const size_t i2 = static_cast<size_t>((2 * k + 2) % kContourCount);
				emitColoredQuad(
					center, centerCol,
					innerPts[i0], sampleBevelColor(innerPts[i0].y, 1.0f),
					innerPts[i1], sampleBevelColor(innerPts[i1].y, 1.0f),
					innerPts[i2], sampleBevelColor(innerPts[i2].y, 1.0f));
			}
			for (size_t i = 0; i < kContourCount; ++i)
			{
				const size_t next = (i + 1) % kContourCount;
				emitColoredQuad(
					innerPts[i], sampleBevelColor(innerPts[i].y, 1.0f),
					outerPts[i], sampleBevelColor(outerPts[i].y, 0.0f),
					outerPts[next], sampleBevelColor(outerPts[next].y, 0.0f),
					innerPts[next], sampleBevelColor(innerPts[next].y, 1.0f));
			}

			if (bevel > 0.01f && r.W >= 8.0f && r.H >= 8.0f)
			{
				const float rimAlpha = 0.12f * bevel * command.Color.A;
				const float x0 = r.X + std::max(2.0f, radius * 0.7f);
				const float x1 = r.X + r.W - std::max(2.0f, radius * 0.7f);
				if (x1 > x0 + 2.0f)
				{
					PushSolidQuad({ x0, r.Y + 1.0f, x1 - x0, 1.0f }, { 1.0f, 1.0f, 1.0f, rimAlpha });
				}
			}
			return;
		}

		const float t = command.Thickness > 0.0f ? command.Thickness : 1.0f;
		if (radius <= 0.35f)
		{
			PushSolidQuad({ r.X, r.Y, r.W, t }, command.Color);
			PushSolidQuad({ r.X, r.Y + r.H - t, r.W, t }, command.Color);
			PushSolidQuad({ r.X, r.Y + t, t, r.H - 2 * t }, command.Color);
			PushSolidQuad({ r.X + r.W - t, r.Y + t, t, r.H - 2 * t }, command.Color);
			return;
		}

		const float aa = 0.55f;
		const WuiColor solidCol = command.Color;
		const WuiColor zeroCol { command.Color.R, command.Color.G, command.Color.B, 0.0f };
		const WuiRect innerBox {
			r.X + t, r.Y + t,
			std::max(0.0f, r.W - 2.0f * t),
			std::max(0.0f, r.H - 2.0f * t)
		};
		const float innerRadius = std::max(0.0f, radius - t);

		std::array<glm::vec2, kContourCount> outAA {};
		std::array<glm::vec2, kContourCount> outEdge {};
		std::array<glm::vec2, kContourCount> inEdge {};
		std::array<glm::vec2, kContourCount> inAA {};
		buildContour(r, radius, aa * 0.5f, outAA);
		buildContour(r, radius, -aa * 0.3f, outEdge);
		buildContour(innerBox, innerRadius, aa * 0.3f, inEdge);
		buildContour(innerBox, innerRadius, -aa * 0.5f, inAA);

		for (size_t i = 0; i < kContourCount; ++i)
		{
			const size_t next = (i + 1) % kContourCount;
			emitColoredQuad(outEdge[i], solidCol, outAA[i], zeroCol, outAA[next], zeroCol, outEdge[next], solidCol);
			emitColoredQuad(inEdge[i], solidCol, outEdge[i], solidCol, outEdge[next], solidCol, inEdge[next], solidCol);
			emitColoredQuad(inAA[i], zeroCol, inEdge[i], solidCol, inEdge[next], solidCol, inAA[next], zeroCol);
		}
	}

	void WuiRhiBackend::DrawImageCommand(const WuiDrawCommand& command)
	{
		Rhi::Handle<Rhi::Texture> texture = WuiTextureRegistry::Get().Resolve(command.Image);
		if (!texture)
		{
			static int s_MissingLogged = 0;
			if (s_MissingLogged < 12)
			{
				WLD_CORE_WARN("[wui-img] unresolved image id={0} rect=({1},{2},{3},{4})",
					command.Image, command.Rect.X, command.Rect.Y, command.Rect.W, command.Rect.H);
				++s_MissingLogged;
			}
			return;
		}
		SetActiveTexture(texture);

		const auto& r = command.Rect;
		const auto& uv = command.Uv;
		if (r.W <= 0 || r.H <= 0) return;
		const auto& extent = texture->GetDesc().Extent;
		const float tw = static_cast<float>(std::max(1u, extent.Width));
		const float th = static_cast<float>(std::max(1u, extent.Height));
		auto dst = glm::max(command.NineSlice, glm::vec4(0));
		auto src = command.SourceSlice.x < 0 ? dst : glm::max(command.SourceSlice, glm::vec4(0));
		const auto fit = [](float& first, float& second, float available) {
			if (first + second <= available || first + second <= 0) return;
			const float f = available / (first + second);
			first *= f;
			second *= f;
		};
		fit(dst.x, dst.z, r.W);
		fit(dst.y, dst.w, r.H);
		fit(src.x, src.z, tw * std::abs(uv.W));
		fit(src.y, src.w, th * std::abs(uv.H));
		const float xs[4] = { r.X, r.X + dst.x, r.X + r.W - dst.z, r.X + r.W };
		const float ys[4] = { r.Y, r.Y + dst.y, r.Y + r.H - dst.w, r.Y + r.H };
		const float us[4] = { uv.X, uv.X + src.x / tw, uv.X + uv.W - src.z / tw, uv.X + uv.W };
		const float vs[4] = { uv.Y, uv.Y + src.y / th, uv.Y + uv.H - src.w / th, uv.Y + uv.H };
		// Clip each atlas patch to the same rounded rectangle. UVs follow the
		// clipped vertices, so a cut corner never stretches the neighbouring texels.
		const float radius = std::clamp(command.Rounding, 0.0f, 0.5f * std::min(r.W, r.H));
		const auto inset = [&](float y) {
			const float d = std::max(0.0f, radius - std::min(y - r.Y, r.Y + r.H - y));
			return radius - std::sqrt(std::max(0.0f, radius * radius - d * d));
		};
		for (int row = 0; row < 3; ++row)
		{
			const float h = ys[row+1] - ys[row];
			if (h <= 0) continue;
			float y = ys[row];
			while (y < ys[row+1])
			{
				const float end = ys[row+1];
				const float y1 = radius <= 0 ? end : (y < r.Y + radius || y >= r.Y + r.H - radius)
					? std::min(end, y + std::max(1.0f, radius / 10.0f)) : std::min(end, r.Y + r.H - radius);
				if (y1 <= y) break;
				for (int col = 0; col < 3; ++col)
				{
					const float width = xs[col+1] - xs[col];
					if (width <= 0) continue;
					const auto& c = command.Color;
					const float a = inset(y), b = inset(y1);
					auto left = [&](float i) { return std::clamp(r.X + i, xs[col], xs[col+1]); };
					auto right = [&](float i) { return std::clamp(r.X + r.W - i, xs[col], xs[col+1]); };
					if (left(a) >= right(a) && left(b) >= right(b)) continue;
					Vertex* quad = AllocateQuad();
					if (!quad) return;
					auto vertex = [&](float x, float py) -> Vertex {
						return {x, py, c.R, c.G, c.B, c.A,
							us[col] + (x - xs[col]) / width * (us[col+1] - us[col]),
							vs[row] + (py - ys[row]) / h * (vs[row+1] - vs[row])};
					};
					quad[0] = vertex(left(a), y);
					quad[1] = vertex(right(a), y);
					quad[2] = vertex(right(b), y1);
					quad[3] = vertex(left(b), y1);
				}
				y = y1;
			}
		}
	}

	// Each pass has a distinct read and write target. The pool is shared across
	// submissions on the same graphics queue, with explicit read/write barriers.
	struct WuiRhiBackend::Composition
	{
		using Texture = Rhi::Handle<Rhi::Texture>;
		using Pipeline = Rhi::Handle<Rhi::Pipeline>;
		struct Target
		{
			Texture Color;
			Rhi::Handle<Rhi::Framebuffer> Framebuffer;
			uint64_t LastUse = 0;
		};
		using Layer = std::shared_ptr<Target>;
		struct Scope
		{
			Layer Parent;
			const WuiDrawCommand* Command = nullptr;
			bool Backdrop = false;
		};
		struct Frozen { Layer Snapshot; uint64_t LastUse = 0; };
		struct Program { Pipeline Object; uint64_t LastUse = 0; };
		struct Contour
		{
			std::array<float, 19> Shape {};
			uint32_t First = 0, End = 0;
		};
		std::vector<Contour> Contours;
		size_t NextContour = 0;
		glm::vec2 ProjectedViewport[kFramesInFlight] {};
		bool ProjectionReady[kFramesInFlight] {};
		const Rhi::Pipeline* Bound = nullptr;
		WuiRhiBackend& B;
		Rhi::Handle<Rhi::RenderPass> Clear, Resume;
		Pipeline Draw, Replace;
		std::unordered_map<std::string, Program> Custom;
		std::unordered_map<std::string, Frozen> Snapshots;
		std::vector<Layer> Pool;
		std::vector<Scope> Stack;
		Layer Current;
		uint32_t Width = 0, Height = 0, Slot = 0;
		uint64_t Frame = 0;
		uint32_t Generation = 0;
		bool Warned = false;

		explicit Composition(WuiRhiBackend& backend) : B(backend) {}

		void Rectangle(const WuiDrawCommand& command, bool outline)
		{
			// A rounded border emits 72 quads. Keep its exact inputs and range,
			// never a duplicate mesh. The staging array is written front to back,
			// so the old range is intact only at the same starting vertex.
			if ((command.Rounding <= .35f && (outline || command.ShadowSize <= .1f)) ||
				NextContour >= MaxQuads / 32)
			{
				B.DrawRectCommand(command, outline);
				return;
			}
			if (NextContour == Contours.size()) Contours.emplace_back();
			auto& saved = Contours[NextContour++];
			const auto& r = command.Rect;
			const auto& c = command.Color;
			const auto& s = command.ShadowColor;
			const std::array<float, 19> shape = {r.X, r.Y, r.W, r.H, c.R, c.G, c.B, c.A, command.Rounding,
				command.Thickness, command.ShadowSize, command.ShadowOffset.x, command.ShadowOffset.y,
				s.R, s.G, s.B, s.A, command.BevelStrength, outline ? 1.f : 0.f};
			if (saved.End > saved.First && saved.First == B.m_VertexCount &&
				std::memcmp(saved.Shape.data(), shape.data(), shape.size() * sizeof(float)) == 0)
			{
				B.m_VertexCount = saved.End;
				return;
			}
			saved.First = static_cast<uint32_t>(B.m_VertexCount);
			saved.Shape = shape;
			B.DrawRectCommand(command, outline);
			saved.End = B.m_VertexCount < MaxQuads * 4 ? static_cast<uint32_t>(B.m_VertexCount) : 0;
		}

		void Warn(const char* reason)
		{
			if (!Warned) WLD_CORE_WARN("[wui] {0}. Preserving the last usable UI layer.", reason);
			Warned = true;
		}

		bool Initialize()
		{
			Width = static_cast<uint32_t>(B.m_PhysicalViewport.x);
			Height = static_cast<uint32_t>(B.m_PhysicalViewport.y);
			Generation = B.m_SeenShaderGeneration;
			const auto& device = Renderer::GetDevice();
			auto desc = B.m_UiPass->GetDesc();
			auto& color = desc.Attachments.front();
			color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			color.InitialLayout = color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			desc.DebugName = "Wui.Linear.Clear";
			Clear = device->CreateRenderPass(desc);
			color.Load = Rhi::LoadOp::Load;
			desc.DebugName = "Wui.Linear.Resume";
			Resume = device->CreateRenderPass(desc);
			if (!Clear || !Resume) return false;
			auto pipeline = B.m_Pipeline->GetDesc();
			pipeline.RenderPass = Clear;
			pipeline.DebugName = "Wui.Linear.Over";
			Draw = device->CreatePipeline(pipeline);
			pipeline.Blends.front().BlendEnable = false;
			pipeline.DebugName = "Wui.Linear.Replace";
			Replace = device->CreatePipeline(pipeline);
			return Draw && Replace;
		}

		Layer Acquire()
		{
			for (auto& layer : Pool)
				if (layer.use_count() == 1)
				{
					layer->LastUse = Frame;
					return layer;
				}
			// Always allow the primary target. Bound the optional scratch targets
			// by both their pixel footprint and the number of nested groups.
			const uint64_t bytes = uint64_t(Width) * Height * 8;
			if (Pool.size() >= 16 || (!Pool.empty() && bytes * (Pool.size()+1) > 384ull * 1024 * 1024))
			{
				Warn("UI effect surface budget exhausted");
				return {};
			}
			auto layer = std::make_shared<Target>();
			Rhi::TextureDesc color;
			color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			color.Extent = { Width, Height, 1 };
			color.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled | Rhi::TextureUsageTransferSrc;
			color.DebugName = "Wui.Linear";
			layer->Color = Renderer::GetDevice()->CreateTexture(color);
			if (!layer->Color) return {};
			Rhi::FramebufferDesc fb;
			fb.RenderPass = Clear;
			fb.Extent = {Width, Height};
			fb.Attachments = {layer->Color};
			fb.DebugName = "Wui.Linear";
			layer->Framebuffer = Renderer::GetDevice()->CreateFramebuffer(fb);
			if (!layer->Framebuffer) return {};
			layer->LastUse = Frame;
			Pool.push_back(layer);
			return layer;
		}

		void Transition(const Texture& texture, Rhi::ResourceState after)
		{
			Rhi::ResourceBarrier barrier;
			barrier.Texture = texture;
			barrier.Before = after == Rhi::ResourceState::ShaderReadOnly ?
				Rhi::ResourceState::ColorAttachment : Rhi::ResourceState::ShaderReadOnly;
			barrier.After = after;
			B.m_Cmds[Slot]->PipelineBarrier({barrier});
		}

		void Bind(const Pipeline& pipeline)
		{
			if (Bound == pipeline.get()) return;
			auto& cmd = B.m_Cmds[Slot];
			cmd->BindPipeline(pipeline);
			cmd->BindDescriptorSet(B.m_GlobalSets[Slot], 0);
			// Each GL pipeline owns a separate VAO. Restore both buffers
			// whenever switching between ordinary, replace and custom draws.
			cmd->BindVertexBuffer(0, B.m_Vbs[Slot], 0);
			cmd->BindIndexBuffer(B.m_Ibs[Slot], 0);
			Bound = pipeline.get();
		}

		void Open(const Rhi::Handle<Rhi::RenderPass>& pass, const Rhi::Handle<Rhi::Framebuffer>& target,
			const Pipeline& pipeline)
		{
			auto& cmd = B.m_Cmds[Slot];
			Rhi::ClearValue clear;
			clear.Color = {0,0,0,0};
			cmd->BeginRenderPass(pass, target, {clear});
			cmd->SetViewport({0,0,B.m_PhysicalViewport.x,B.m_PhysicalViewport.y,0.0f,1.0f});
			Bound = nullptr;
			Bind(pipeline);
			B.m_ActiveTexture = B.m_WhiteTexture;
			B.m_TextureChanged = true;
			B.ApplyScissor(B.m_CurrentClip);
		}

		void Start(const Layer& target, bool load = false)
		{
			Current = target;
			Transition(target->Color, Rhi::ResourceState::ColorAttachment);
			Open(load ? Resume : Clear, target->Framebuffer, Draw);
		}

		void Finish()
		{
			B.Flush();
			B.m_Cmds[Slot]->EndRenderPass();
			Transition(Current->Color, Rhi::ResourceState::ShaderReadOnly);
		}

		bool Begin(uint32_t slot)
		{
			Slot = slot;
			if (!ProjectionReady[slot] || ProjectedViewport[slot] != B.m_Viewport)
			{
				B.m_Projection = B.m_IsVulkan
					? glm::ortho(0.0f, B.m_Viewport.x, 0.0f, B.m_Viewport.y, -1.0f, 1.0f)
					: glm::ortho(0.0f, B.m_Viewport.x, B.m_Viewport.y, 0.0f, -1.0f, 1.0f);
				B.m_Ubos[slot]->SetData(&B.m_Projection, sizeof(glm::mat4), 0);
				ProjectedViewport[slot] = B.m_Viewport;
				ProjectionReady[slot] = true;
			}
			NextContour = 0;
			B.m_TextCache->NextLabel = 0;
			++Frame;
			Stack.clear();
			Current.reset();
			for (auto it = Snapshots.begin(); it != Snapshots.end();)
				if (it->second.LastUse + 1 < Frame) it = Snapshots.erase(it);
				else ++it;
			for (auto it = Custom.begin(); it != Custom.end();)
				if (it->second.LastUse + 120 < Frame)
				{
					Renderer::QueueRelease([pipeline = it->second.Object]() {});
					it = Custom.erase(it);
				}
				else ++it;
			const auto removed = std::remove_if(Pool.begin(), Pool.end(), [&](const Layer& layer) {
				if (layer.use_count() != 1 || layer->LastUse + 120 >= Frame) return false;
				Renderer::QueueRelease([layer]() {});
				return true;
			});
			if (removed != Pool.end()) { Pool.erase(removed, Pool.end()); B.ReleaseStaleTextureSets(); }
			auto root = Acquire();
			if (!root) return false;
			Start(root);
			return true;
		}

		Pipeline ProgramFor(const UI::UiEffectPass& effect)
		{
			if (effect.Kind != UI::UiEffectKind::Custom) return Draw;
			if (!effect.Program) return {};
			auto& cached = Custom[effect.Program->Key];
			cached.LastUse = Frame;
			if (cached.Object) return cached.Object;
			Rhi::ShaderDesc desc;
			desc.DebugName = "Wui.Effect." + effect.Program->Key;
			desc.Stages = { effect.Program->Vertex, effect.Program->Fragment };
			auto pipeline = Draw->GetDesc();
			pipeline.DebugName = desc.DebugName;
			pipeline.Shader = Renderer::GetDevice()->CreateShader(desc);
			if (pipeline.Shader) cached.Object = Renderer::GetDevice()->CreatePipeline(pipeline);
			return cached.Object;
		}

		void Sample(const Texture& input, const WuiRect& r, float mode, const Pipeline& pipeline,
			const UI::UiEffectPass* fx = nullptr)
		{
			if (!input || !pipeline || r.W <= 0 || r.H <= 0) return;
			B.Flush();
			Bind(pipeline);
			B.SetActiveTexture(input);
			B.m_TextureChanged = true;
			WuiRect uv {r.X / B.m_Viewport.x, r.Y / B.m_Viewport.y, r.W / B.m_Viewport.x, r.H / B.m_Viewport.y};
			if (!B.m_IsVulkan) { uv.Y = 1 - uv.Y; uv.H = -uv.H; }
			if (mode == 7) uv = {0,0,1,1};
			const size_t first = B.m_VertexCount;
			B.PushQuad(r, fx ? fx->Tint : WuiColor{}, uv);
			if (B.m_VertexCount == first) return;
			// Custom code can read time even when its speed is zero. The built-in
			// passes only consume time for a moving sweep.
			const bool timed = fx && (fx->Kind == UI::UiEffectKind::Custom ||
				(fx->Kind == UI::UiEffectKind::Sweep && fx->Speed != 0));
			const float seconds = timed ? float(std::fmod(glfwGetTime(), 4096.0)) : 0.f;
			for (size_t k = 0; k < 4; ++k)
			{
				auto& vertex = B.m_Vertices[first+k];
				vertex.Local = {k == 1 || k == 2 ? 1.f : 0.f, k >= 2 ? 1.f : 0.f, mode,
					fx ? (mode == 3 ? fx->Radius * B.m_PhysicalViewport.x / B.m_Viewport.x : fx->Angle) : 0.f};
				if (fx) vertex.Params = {fx->Strength, seconds, fx->Speed, fx->Width};
			}
			B.Flush();
		}

		void Push(const WuiDrawCommand& command)
		{
			if (!command.Effects || command.Effects->empty()) { Stack.push_back({}); return; }
			const auto layer = command.Effects->front().Layer;
			const bool backdrop = layer == UI::UiEffectLayer::Background || layer == UI::UiEffectLayer::Foreground;
			auto target = backdrop ? Current : Acquire();
			if (!target) { Stack.push_back({}); return; }
			Stack.push_back({Current, &command, backdrop});
			if (!backdrop) { Finish(); Start(target); }
		}

		void Pop()
		{
			if (Stack.empty()) return;
			const auto scope = Stack.back();
			Stack.pop_back();
			if (!scope.Command) return;
			const auto& rect = scope.Command->Rect;
			Finish();
			auto source = Current;
			const auto original = source;
			for (const auto& effect : *scope.Command->Effects)
			{
				std::string key;
				if (effect.Frozen)
				{
					key = scope.Command->Text + "/" + effect.Key;
					auto found = Snapshots.find(key);
					if (found != Snapshots.end())
					{
						found->second.LastUse = Frame;
						source = found->second.Snapshot;
						continue;
					}
				}
				auto target = Acquire();
				auto program = ProgramFor(effect);
				auto image = effect.Kind == UI::UiEffectKind::Texture ? WuiTextureRegistry::Get().Resolve(effect.TextureId) : Texture{};
				if (!target || !program || (effect.Kind == UI::UiEffectKind::Texture && !image))
				{
					Warn("UI effect pass unavailable");
					source = original;
					break;
				}
				Start(target);
				const float mode = 3.0f + static_cast<float>(effect.Kind);
				if (image)
				{
					Sample(source->Color, rect, 1, Draw);
					Sample(image, rect, 7, Draw, &effect);
				}
				else Sample(source->Color, rect, mode, program, &effect);
				Finish();
				source = target;
				if (effect.Frozen) Snapshots[key] = {source, Frame};
			}
			Start(scope.Parent, true);
			if (source != scope.Parent)
				Sample(source->Color, rect, 1, scope.Backdrop ? Replace : Draw);
			// The source and destination above are different. Rebind the ordinary
			// pipeline before recording any subsequent widget in the same pass.
			Bind(Draw);
			B.m_ActiveTexture = B.m_WhiteTexture;
			B.m_TextureChanged = true;
		}
	};

	Rhi::Handle<Rhi::Texture> WuiRhiBackend::CompositedTexture() const
	{
		return m_Submitted && m_Composition && m_Composition->Current ? m_Composition->Current->Color : nullptr;
	}

	void WuiRhiBackend::DrawList(const std::vector<WuiDrawCommand>& commands)
	{
		const auto setClip = [&](WuiRect next) {
			if (next.X == m_CurrentClip.X && next.Y == m_CurrentClip.Y &&
				next.W == m_CurrentClip.W && next.H == m_CurrentClip.H) return;
			Flush();
			m_CurrentClip = next;
			ApplyScissor(next);
		};
		for (const WuiDrawCommand& command : commands)
		{
			switch (command.Kind)
			{
				case WuiDrawKind::EffectBegin: m_Composition->Push(command); break;
				case WuiDrawKind::EffectEnd: m_Composition->Pop(); break;
				case WuiDrawKind::ClipPush:
				{
					m_ClipStack.push_back(m_CurrentClip);
					WuiRect next = m_CurrentClip;
					const float x0 = std::max(next.X, command.Rect.X);
					const float y0 = std::max(next.Y, command.Rect.Y);
					const float x1 = std::min(next.X + next.W, command.Rect.X + command.Rect.W);
					const float y1 = std::min(next.Y + next.H, command.Rect.Y + command.Rect.H);
					setClip({ x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) });
					break;
				}
				case WuiDrawKind::ClipPop:
				{
					if (m_ClipStack.empty())
						setClip({ 0, 0, m_Viewport.x, m_Viewport.y });
					else
					{
						setClip(m_ClipStack.back());
						m_ClipStack.pop_back();
					}
					break;
				}
				case WuiDrawKind::Rect: m_Composition->Rectangle(command, false); break;
				case WuiDrawKind::RectOutline: m_Composition->Rectangle(command, true); break;
				case WuiDrawKind::Text: DrawText(command); break;
				case WuiDrawKind::Image:
				{
					const auto first = m_VertexCount;
					DrawImageCommand(command);
					if (m_VertexCount != first && m_ActiveTexture)
					{
						const auto format = m_ActiveTexture->GetDesc().Format;
						if (format == Rhi::Format::R8G8B8A8_SRGB || format == Rhi::Format::B8G8R8A8_SRGB)
							for (auto i = first; i < m_VertexCount; ++i) m_Vertices[i].Local.z = 8.f;
					}
					break;
				}
				case WuiDrawKind::Quad: PushQuadVertices(command.Vertices, command.Color); break;
				case WuiDrawKind::Gradient: PushGradientQuad(command.Rect, command.Corners); break;
			}
		}
	}

	void WuiRhiBackend::Render(const std::vector<WuiDrawCommand>& commands, const std::vector<WuiDrawCommand>& overlayCommands)
	{
		WLD_TRACE_SCOPE("Wui.Render");
		m_Submitted = false;
		m_UploadedVertexBytes = 0;
		for (FontFace& face : m_Faces) face.UploadedRows = 0;
		if (!Renderer::GetDevice())
			return;
		if (m_PhysicalViewport.x <= 0.0f || m_PhysicalViewport.y <= 0.0f ||
		    m_Viewport.x <= 0.0f || m_Viewport.y <= 0.0f)
			return;
		if (m_DeviceKey && Renderer::GetDevice().get() != m_DeviceKey)
			WuiTextureRegistry::Get().Clear();
		if (WuiTextureRegistry::Get().ContentRevision() != m_TextureContentRevision)
		{
			ReleaseStaleTextureSets();
			m_TextureContentRevision = WuiTextureRegistry::Get().ContentRevision();
		}
		EnsureResources();
		const uint32_t slot = FrameSlot();
		if (!m_Cmds[slot] || !m_Pipeline)
			return;

		Rhi::Handle<Rhi::RenderPass> pass;
		Rhi::Handle<Rhi::Framebuffer> framebuffer;
		if (m_IsVulkan)
		{
			pass = Renderer::GetPresentRenderPass();
			framebuffer = Renderer::GetPresentFramebuffer();
			if (!framebuffer)
				return;
		}
		else
		{
			const uint32_t width = std::max(1u, static_cast<uint32_t>(m_PhysicalViewport.x));
			const uint32_t height = std::max(1u, static_cast<uint32_t>(m_PhysicalViewport.y));
			if (m_UiWidth != width || m_UiHeight != height || !m_UiFramebuffer)
			{
				m_UiWidth = width;
				m_UiHeight = height;
				if (m_UiFramebuffer || m_UiColor)
				{
					auto oldFramebuffer = m_UiFramebuffer;
					auto oldColor = m_UiColor;
					Renderer::QueueRelease([oldFramebuffer, oldColor]() {});
				}
				Rhi::TextureDesc colorDesc;
				colorDesc.Type = Rhi::TextureType::Texture2D;
				colorDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
				colorDesc.Extent = { width, height, 1 };
				colorDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
				m_UiColor = Renderer::GetDevice()->CreateTexture(colorDesc);
				Rhi::FramebufferDesc framebufferDesc;
				framebufferDesc.RenderPass = m_UiPass;
				framebufferDesc.Extent = { width, height };
				framebufferDesc.Attachments = { m_UiColor };
				framebufferDesc.DebugName = "WuiOffscreen";
				m_UiFramebuffer = Renderer::GetDevice()->CreateFramebuffer(framebufferDesc);
			}
			pass = m_UiPass;
			framebuffer = m_UiFramebuffer;
		}

		// Bake appends left-to-right, then moves down a shelf. Only a clean,
		// populated GPU atlas can accept an append. Keep this snapshot local to
		// this recording, independent of layout invalidation or another window.
		std::array<uint32_t, std::size(FontNames)> residentCursorY {};
		for (FontFace& face : m_Faces)
		{
			if (face.NeedsReset && face.AtlasTexture)
			{
				ResetFaceAtlas(face);
				if (face.Resets <= kAtlasLogLimit)
					WLD_CORE_WARN("[wui-font] face#{0} atlas rebuilt after filling up ({1}x{2}, reset #{3})",
						face.Index, face.AtlasW, face.AtlasH, face.Resets);
			}
			else if (face.AtlasTexture && !face.AtlasDirty && face.PeakRows != 0)
				residentCursorY[face.Index] = face.CursorY;
		}
		m_VertexCount = 0;
		m_SubmittedIndices = 0;
		m_ClipStack.clear();
		m_CurrentClip = { 0, 0, m_Viewport.x, m_Viewport.y };
		m_ActiveTexture = m_WhiteTexture;
		m_TextureChanged = true;

		if (!m_Composition || m_Composition->Width != uint32_t(m_PhysicalViewport.x) ||
			m_Composition->Height != uint32_t(m_PhysicalViewport.y) || m_Composition->Generation != m_SeenShaderGeneration)
		{
			auto next = std::make_shared<Composition>(*this);
			if (!next->Initialize())
			{
				WLD_CORE_ERROR("[wui] cannot create linear UI render pass");
				return;
			}
			if (m_Composition)
			{
				ReleaseStaleTextureSets();
				Renderer::QueueRelease([previous = std::move(m_Composition)]() {});
			}
			m_Composition = std::move(next);
		}
		m_Cmds[slot]->Begin();
		if (!m_Composition->Begin(slot))
		{
			m_Cmds[slot]->End();
			WLD_CORE_ERROR("[wui] cannot acquire composition surface");
			return;
		}
		{
			WLD_TRACE_SCOPE("Wui.DrawList");
			DrawList(commands);
			DrawList(overlayCommands);
		}
		// Drop unused ranges now. Later draws may overwrite any part of the
		// old tail, so an entry skipped this frame can never be reused.
		m_Composition->Contours.resize(m_Composition->NextContour);
		m_TextCache->Labels.resize(m_TextCache->NextLabel);
		while (!m_Composition->Stack.empty()) m_Composition->Pop();
		m_Composition->Finish();
		m_CurrentClip = { 0, 0, m_Viewport.x, m_Viewport.y };
		m_Composition->Open(pass, framebuffer, m_Pipeline);
		m_Composition->Sample(m_Composition->Current->Color, m_CurrentClip, 2, m_Pipeline);
		m_Cmds[slot]->EndRenderPass();
		m_Cmds[slot]->End();
		// DrawText bakes each newly encountered glyph while recording the UI.
		// Atlas resets happen only at frame start. The existing views remain
		// valid, and all uploads precede the first draw that samples them.
		uint64_t atlasBytes = 0;
		for (FontFace& face : m_Faces)
		{
			if (!face.AtlasDirty || !face.AtlasTexture) continue;
			WLD_TRACE_SCOPE("Wui.FontAtlasUpload");
			// CursorY starts at 1. Include the transparent row above the first
			// shelf and below the last glyph (already included in PeakRows).
			const uint32_t startY = residentCursorY[face.Index];
			const uint32_t firstRow = startY ? startY - 1 : 0;
			const uint64_t pitch = uint64_t(face.AtlasW) * 4;
			const uint32_t rows = face.PeakRows - firstRow;
			if (startY && firstRow < face.PeakRows && Rhi::TryUpdateRgba8Rows(*face.AtlasTexture, face.Atlas.data() + firstRow * pitch,
				rows * pitch, firstRow, rows))
				face.UploadedRows = static_cast<uint16_t>(rows);
			else
			{
				face.AtlasTexture->SetData(face.Atlas.data(), face.Atlas.size());
				face.UploadedRows = static_cast<uint16_t>(face.AtlasH);
			}
			atlasBytes += face.UploadedRows * pitch;
			face.AtlasDirty = false;
		}
		if (atlasBytes) WLD_TRACE_COUNTER("Wui.AtlasUploadBytes", atlasBytes);
		if (s_FontStats && (s_FontStatsFrame++ % 120) == 0)
			for (FontFace& face : m_Faces)
				if (face.AtlasTexture)
				{
					std::vector<uint32_t> buckets;
					buckets.reserve(face.Glyphs.size());
					for (const auto& entry : face.Glyphs)
						buckets.push_back(static_cast<uint32_t>(entry.first >> 32));
					std::sort(buckets.begin(), buckets.end());
					buckets.erase(std::unique(buckets.begin(), buckets.end()), buckets.end());
					WLD_CORE_INFO("[wui-font] face#{0} glyphs={1} buckets={2} rows={3}/{4} peak={5} bakes={6} full={7} missing={8} resets={9}",
						face.Index, face.Glyphs.size(), buckets.size(), face.CursorY + face.RowH + 1, face.AtlasH,
						face.PeakRows, face.Bakes, face.FullHits, face.MissingGlyphLogs, face.Resets);
				}

		{
			WLD_TRACE_SCOPE("Wui.UploadGeometry");
			UploadGeometry(slot);
		}
		{
			WLD_TRACE_SCOPE("Wui.SubmitUi");
			Renderer::SubmitUi(m_Cmds[slot]);
		}

		if (!m_IsVulkan)
		{
			WLD_TRACE_SCOPE("Wui.Blit");
			Rhi::BlitFramebufferToBackbuffer(m_UiFramebuffer, { m_UiWidth, m_UiHeight });
		}
		m_Submitted = true;
	}

	void WuiRhiBackend::EndFrame(WuiCursor cursor)
	{
		EndTextLayout();
		if (m_UseLocalInput)
			m_LocalInput.EndFrame();
		else
			s_Input.EndFrame();
		GLFWwindow* window = m_CursorWindow
			? static_cast<GLFWwindow*>(m_CursorWindow)
			: (Application::HasInstance()
				? static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow())
				: nullptr);
		// A hidden renderer still ends its logical input frame, but must
		// never select a native cursor on behalf of a background window.
		if (!window || glfwGetWindowAttrib(window, GLFW_VISIBLE) == GLFW_FALSE)
		{
			m_AppliedCursorIndex = -1;
			return;
		}
		if (cursor == WuiCursor::Arrow && glfwGetWindowAttrib(window, GLFW_MAXIMIZED) == GLFW_FALSE)
		{
			int border = 8;
			if (Application::HasInstance())
				border = Application::Get().GetWindow().ResizeBorderPixels();
			if (border > 0)
			{
				double mouseX = 0.0, mouseY = 0.0;
				int windowWidth = 0, windowHeight = 0;
				glfwGetCursorPos(window, &mouseX, &mouseY);
				glfwGetWindowSize(window, &windowWidth, &windowHeight);
				if (!(mouseX >= windowWidth - 102.f * m_FrameScale && mouseY < 24.f * m_FrameScale))
				{
					const bool left = mouseX < border;
					const bool right = mouseX >= windowWidth - border;
					const bool top = mouseY < border;
					const bool bottom = mouseY >= windowHeight - border;
					if ((left && top) || (right && bottom)) cursor = WuiCursor::ResizeNWSE;
					else if ((right && top) || (left && bottom)) cursor = WuiCursor::ResizeNESW;
					else if (left || right) cursor = WuiCursor::ResizeEW;
					else if (top || bottom) cursor = WuiCursor::ResizeNS;
				}
			}
		}
		int index = 0;
		int shape = GLFW_ARROW_CURSOR;
		switch (cursor)
		{
			case WuiCursor::IBeam: index = 1; shape = GLFW_IBEAM_CURSOR; break;
			case WuiCursor::ResizeEW: index = 2; shape = GLFW_HRESIZE_CURSOR; break;
			case WuiCursor::ResizeNS: index = 3; shape = GLFW_VRESIZE_CURSOR; break;
			case WuiCursor::ResizeNWSE: index = 4; shape = GLFW_RESIZE_NWSE_CURSOR; break;
			case WuiCursor::ResizeNESW: index = 5; shape = GLFW_RESIZE_NESW_CURSOR; break;
			case WuiCursor::Hand: index = 6; shape = GLFW_HAND_CURSOR; break;
			default: index = 0; shape = GLFW_ARROW_CURSOR; break;
		}
		// GLFW retains each window's shape and reapplies it on WM_SETCURSOR.
		// Setting it again runs a synchronous Win32 hit test (WindowFromPoint),
		// which can wait on an unrelated UI thread even for an unchanged cursor.
		// Resolve the border shape before comparing so a resize still takes effect.
		if (m_AppliedCursorIndex == index)
			return;
		static GLFWcursor* cursors[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
		if (!cursors[index])
			cursors[index] = glfwCreateStandardCursor(shape);
		if (cursors[index])
		{
			glfwSetCursor(window, cursors[index]);
			m_AppliedCursorIndex = static_cast<int8_t>(index);
		}
	}
}


