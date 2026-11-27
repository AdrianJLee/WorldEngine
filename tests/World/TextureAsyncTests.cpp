//
#include "World/Core/StringPool.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureLibrary.h"

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace
{
	using World::PathId;
	using World::StringPool;
	using World::TextureLibrary;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void AsyncIsIdempotentAndSafeWithoutDevice()
	{
		TextureLibrary& library = TextureLibrary::Get();
		library.Clear();

		const PathId path = StringPool::Get().InternPath("textures/__async_probe__.wtex");
		CHECK(!path.IsValid() == false);

		library.RequestAsync(path, /*srgb*/ true);
		const std::size_t first = library.PendingCount();
		library.RequestAsync(path, /*srgb*/ true);
		CHECK(library.PendingCount() == first);

		CHECK(library.PumpCompletions() == 0u);

		library.Clear();
		CHECK(library.PendingCount() == 0u);

		library.RequestAsync(PathId(), true);
		library.RequestAsync(std::string(), false);
		CHECK(library.PendingCount() == 0u);
	}

	void SrgbKeysAreDistinct()
	{
		TextureLibrary& library = TextureLibrary::Get();
		library.Clear();
		const PathId path = StringPool::Get().InternPath("textures/__async_srgb__.wtex");
		library.RequestAsync(path, /*srgb*/ true);
		library.RequestAsync(path, /*srgb*/ false);
		CHECK(library.PendingCount() == 2u);
		library.Clear();
		CHECK(library.PendingCount() == 0u);
	}

	void ThumbnailDownsampleRespectsMaxEdge()
	{
		World::TextureData src;
		src.Width = 512;
		src.Height = 256;
		src.Channels = 4;
		src.Valid = true;
		src.Pixels.resize(static_cast<size_t>(512) * 256 * 4u, 0);
		for (size_t i = 0; i < src.Pixels.size(); i += 4)
		{
			src.Pixels[i + 0] = 80;
			src.Pixels[i + 1] = 160;
			src.Pixels[i + 2] = 240;
			src.Pixels[i + 3] = 255;
		}
		const World::TextureData down = World::DownsampleTextureData(src, 128);
		CHECK(down.Valid);
		CHECK(down.Width == 128);
		CHECK(down.Height == 64);
		CHECK(down.Pixels.size() == static_cast<size_t>(128) * 64 * 4u);
		CHECK(down.Pixels[0] == 80 && down.Pixels[1] == 160 && down.Pixels[2] == 240 && down.Pixels[3] == 255);
	}

	void ThumbnailAsyncRequestIsIdempotentWithoutDevice()
	{
		TextureLibrary& library = TextureLibrary::Get();
		library.Clear();
		library.RequestThumbnailAsync("assets/textures/__async_thumb_probe__.png", 128);
		const std::size_t first = library.PendingThumbnailCount();
		CHECK(first == 1u);
		library.RequestThumbnailAsync("textures/__async_thumb_probe__.png", 128);
		CHECK(library.PendingThumbnailCount() == first);
		CHECK(library.TryGetOrRequestThumbnailAsync("textures/__async_thumb_probe__.png", 128) == nullptr);
		library.Clear();
		CHECK(library.PendingThumbnailCount() == 0u);
	}

	void DescribeIsStable()
	{
		TextureLibrary& library = TextureLibrary::Get();
		library.Clear();
		const std::string empty = library.DescribeLoads();
		CHECK(empty.find("pending=0") != std::string::npos);
		const PathId path = StringPool::Get().InternPath("textures/__async_desc__.wtex");
		library.RequestAsync(path, true);
		const std::string busy = library.DescribeLoads();
		CHECK(busy.find("pending=") != std::string::npos);
		library.Clear();
	}
}

int main()
{
	try
	{
		AsyncIsIdempotentAndSafeWithoutDevice();
		SrgbKeysAreDistinct();
		ThumbnailDownsampleRespectsMaxEdge();
		ThumbnailAsyncRequestIsIdempotentWithoutDevice();
		DescribeIsStable();
		std::printf("World.TextureAsync: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.TextureAsync: FAILED: %s\n", error.what());
		return 1;
	}
}
