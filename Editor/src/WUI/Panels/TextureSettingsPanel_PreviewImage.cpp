#include "TextureSettingsPanel_Internal.h"

namespace World
{

using namespace TextureSettingsPanelDetail;

namespace TextureSettingsPanelDetail
{

void DownsampleBox2x(const std::vector<uint8_t>& source, uint32_t sourceWidth, uint32_t sourceHeight, bool srgb, std::vector<uint8_t>& out, uint32_t& outWidth, uint32_t& outHeight){
			outWidth = std::max(1u, sourceWidth / 2);
			outHeight = std::max(1u, sourceHeight / 2);
			out.assign(static_cast<size_t>(outWidth) * outHeight * 4u, 0);
			for (uint32_t y = 0; y < outHeight; ++y)
			{
				for (uint32_t x = 0; x < outWidth; ++x)
				{
					uint32_t accumulators[4] = { 0, 0, 0, 0 };
					uint32_t samples = 0;
					for (uint32_t dy = 0; dy < 2; ++dy)
					{
						const uint32_t sourceY = std::min(sourceHeight - 1, y * 2 + dy);
						for (uint32_t dx = 0; dx < 2; ++dx)
						{
							const uint32_t sourceX = std::min(sourceWidth - 1, x * 2 + dx);
							const uint8_t* texel = source.data()
								+ (static_cast<size_t>(sourceY) * sourceWidth + sourceX) * 4u;
							for (int channel = 0; channel < 4; ++channel)
							{
								const uint8_t value = srgb && channel < 3 ? ToLinearByte(texel[channel])
									: texel[channel];
								accumulators[channel] += value;
							}
							++samples;
						}
					}
					uint8_t* target = out.data() + (static_cast<size_t>(y) * outWidth + x) * 4u;
					for (int channel = 0; channel < 4; ++channel)
					{
						const uint8_t averaged = static_cast<uint8_t>(
							(accumulators[channel] + samples / 2) / samples);
						target[channel] = srgb && channel < 3 ? ToSrgbByte(averaged) : averaged;
					}
				}
			}
		}


std::vector<uint8_t> ResampleToMaxEdge(const std::vector<uint8_t>& source, uint32_t sourceWidth, uint32_t sourceHeight, uint32_t maxEdge, bool srgb, uint32_t& outWidth, uint32_t& outHeight){
			outWidth = sourceWidth;
			outHeight = sourceHeight;
			if (maxEdge == 0 || std::max(sourceWidth, sourceHeight) <= maxEdge
				|| sourceWidth == 0 || sourceHeight == 0)
				return source;
			const double scale = static_cast<double>(maxEdge)
				/ static_cast<double>(std::max(sourceWidth, sourceHeight));
			const uint32_t targetWidth = std::max(1u, static_cast<uint32_t>(std::floor(sourceWidth * scale)));
			const uint32_t targetHeight = std::max(1u, static_cast<uint32_t>(std::floor(sourceHeight * scale)));

			std::vector<uint8_t> current = source;
			uint32_t width = sourceWidth;
			uint32_t height = sourceHeight;
			while (width / 2 >= targetWidth && height / 2 >= targetHeight && (width > 1 || height > 1))
			{
				std::vector<uint8_t> next;
				uint32_t nextWidth = 0;
				uint32_t nextHeight = 0;
				DownsampleBox2x(current, width, height, srgb, next, nextWidth, nextHeight);
				current.swap(next);
				width = nextWidth;
				height = nextHeight;
			}
			if (width != targetWidth || height != targetHeight)
			{
				std::vector<uint8_t> resized(static_cast<size_t>(targetWidth) * targetHeight * 4u, 0);
				for (uint32_t y = 0; y < targetHeight; ++y)
				{
					const uint32_t sourceY = std::min(height - 1,
						static_cast<uint32_t>(static_cast<uint64_t>(y) * height / targetHeight));
					for (uint32_t x = 0; x < targetWidth; ++x)
					{
						const uint32_t sourceX = std::min(width - 1,
							static_cast<uint32_t>(static_cast<uint64_t>(x) * width / targetWidth));
						std::memcpy(resized.data() + (static_cast<size_t>(y) * targetWidth + x) * 4u,
							current.data() + (static_cast<size_t>(sourceY) * width + sourceX) * 4u, 4u);
					}
				}
				current.swap(resized);
				width = targetWidth;
				height = targetHeight;
			}
			outWidth = width;
			outHeight = height;
			return current;
		}


void FlipRowsInPlace(std::vector<uint8_t>& pixels, uint32_t width, uint32_t height){
			const size_t rowBytes = static_cast<size_t>(width) * 4u;
			if (rowBytes == 0 || height < 2 || pixels.size() < rowBytes * height)
				return;
			std::vector<uint8_t> scratch(rowBytes);
			for (uint32_t row = 0; row < height / 2; ++row)
			{
				uint8_t* top = pixels.data() + static_cast<size_t>(row) * rowBytes;
				uint8_t* bottom = pixels.data() + static_cast<size_t>(height - 1u - row) * rowBytes;
				std::memcpy(scratch.data(), top, rowBytes);
				std::memcpy(top, bottom, rowBytes);
				std::memcpy(bottom, scratch.data(), rowBytes);
			}
		}


void PremultiplyAlphaInPlace(std::vector<uint8_t>& pixels){
			for (size_t offset = 0; offset + 3 < pixels.size(); offset += 4)
			{
				const uint32_t alpha = pixels[offset + 3];
				for (int channel = 0; channel < 3; ++channel)
					pixels[offset + static_cast<size_t>(channel)] = static_cast<uint8_t>(
						(pixels[offset + static_cast<size_t>(channel)] * alpha + 127) / 255);
			}
		}


void ApplyChannelMask(std::vector<uint8_t>& pixels, int channel){
			if (channel <= 0)
				return;
			const size_t index = static_cast<size_t>(channel - 1);
			for (size_t offset = 0; offset + 3 < pixels.size(); offset += 4)
			{
				const uint8_t value = pixels[offset + index];
				pixels[offset + 0] = value;
				pixels[offset + 1] = value;
				pixels[offset + 2] = value;
				pixels[offset + 3] = 255;
			}
		}


Rhi::Format PreviewDisplayFormat(TextureBlockFormat format){
			switch (format)
			{
				case TextureBlockFormat::Rgba8: return Rhi::Format::R8G8B8A8_UNORM;
				case TextureBlockFormat::Bc7: return Rhi::Format::BC7_UNORM;
				case TextureBlockFormat::Bc5: return Rhi::Format::BC5_UNORM;
				case TextureBlockFormat::Bc4: return Rhi::Format::BC4_UNORM;
				case TextureBlockFormat::Bc1: return Rhi::Format::BC1_UNORM;
				case TextureBlockFormat::Bc3: return Rhi::Format::BC3_UNORM;
				default: return Rhi::Format::Undefined;
			}
		}


const char* PreviewChannelCode(int channel){
			switch (channel)
			{
				case 1: return "r";
				case 2: return "g";
				case 3: return "b";
				case 4: return "a";
				default: return "rgb";
			}
		}


const char* PreviewStateCode(int state){
			switch (state)
			{
				case 1: return "pending";
				case 2: return "encoding";
				case 3: return "baked";
				case 4: return "failed";
				default: return "idle";
			}
		}


std::filesystem::path ArtifactPathForSource(const std::filesystem::path& sourceFile){
			return sourceFile.parent_path() / (sourceFile.stem().string() + ".wtexc");
		}


std::filesystem::path LegacyArtifactPathForSource(const std::filesystem::path& sourceFile){
			return std::filesystem::path(sourceFile.string() + ".wtexc");
		}


PreviewZoomRange PreviewZoomFor(const Wui::WuiRect& rect, uint32_t width, uint32_t height){
			PreviewZoomRange range;
			if (width == 0 || height == 0 || rect.W <= 1.0f || rect.H <= 1.0f)
				return range;
			const float textureW = static_cast<float>(width);
			const float textureH = static_cast<float>(height);
			range.Fit = std::min(rect.W / textureW, rect.H / textureH);
			const float minZoom = std::min(range.Fit, 1.0f);
			const float maxZoom = std::max(range.Fit, kMaxZoomFactor);
			range.MinFactor = range.Fit > 0.0f ? minZoom / range.Fit : 1.0f;
			range.MaxFactor = range.Fit > 0.0f ? maxZoom / range.Fit : 1.0f;
			return range;
		}

}
}
