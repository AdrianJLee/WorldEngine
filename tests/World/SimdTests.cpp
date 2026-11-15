//
#include "World/Math/Simd/FrustumCullSimd.h"
#include "World/Renderer/FrustumCull.h"
#include "World/Math/Simd/Mat4xVec4Batch.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	FrustumPlanes MakeCameraFrustum()
	{
		const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
		return ExtractFrustumPlanes(proj * view);
	}

	void MakeRandomAabbs(std::mt19937& rng, std::size_t count,
		std::vector<glm::vec3>& mins, std::vector<glm::vec3>& maxs)
	{
		std::uniform_real_distribution<float> near(-6.0f, 6.0f);
		std::uniform_real_distribution<float> far(-400.0f, 400.0f);
		std::uniform_real_distribution<float> size(0.0f, 3.0f);
		mins.resize(count);
		maxs.resize(count);
		for (std::size_t i = 0; i < count; ++i)
		{
			const bool insideish = (i % 2) == 0;
			const float x = insideish ? near(rng) : far(rng);
			const float y = insideish ? near(rng) : far(rng);
			const float z = insideish ? near(rng) : far(rng);
			const glm::vec3 extent(size(rng));
			mins[i] = glm::vec3(x, y, z);
			maxs[i] = mins[i] + extent;
		}
	}

	void MakeBoundaryAabbs(const FrustumPlanes& frustum, std::vector<glm::vec3>& mins,
		std::vector<glm::vec3>& maxs)
	{
		mins.clear();
		maxs.clear();
		for (int p = 0; p < 6; ++p)
		{
			const glm::vec4& plane = frustum.Planes[p];
			const float inv = (plane.z != 0.0f) ? (1.0f / plane.z) : 0.0f;
			const float z = -plane.w * inv;
			const glm::vec3 onPlane(0.0f, 0.0f, z);
			const float eps[3] = { 0.0f, 1e-6f, 0.5f };
			for (float e : eps)
			{
				mins.push_back(onPlane - glm::vec3(e));
				maxs.push_back(onPlane + glm::vec3(e));
				mins.push_back(onPlane);
				maxs.push_back(onPlane);
				mins.push_back(onPlane - glm::vec3(e, 0.0f, 0.0f));
				maxs.push_back(onPlane + glm::vec3(0.0f, e, 0.0f));
			}
		}
	}

	//
	void CheckMat4BatchMatchesGlmBits()
	{
		std::mt19937 rng(20261005u);
		std::uniform_real_distribution<float> dist(-50.0f, 50.0f);
		const glm::vec4 corners[4] = {
			{ -0.5f, -0.5f, 0.0f, 1.0f }, { 0.5f, -0.5f, 0.0f, 1.0f },
			{ 0.5f, 0.5f, 0.0f, 1.0f }, { -0.5f, 0.5f, 0.0f, 1.0f } };

		std::size_t differences = 0;
		constexpr int kCases = 2000;
		for (int c = 0; c < kCases; ++c)
		{
			glm::mat4 transform(1.0f);
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					transform[column][row] = dist(rng);

			glm::vec3 simdOut[4];
			Math::Simd::MultiplyMat4ByVec4Batch4(transform, corners, simdOut);

			for (int i = 0; i < 4; ++i)
			{
				const glm::vec3 glmOut(transform * corners[i]);
				for (int component = 0; component < 3; ++component)
				{
					std::uint32_t a = 0, b = 0;
					std::memcpy(&a, &simdOut[i][component], sizeof(a));
					std::memcpy(&b, &glmOut[component], sizeof(b));
					if (a != b)
					{
						if (c < 3 && differences < 6)
							std::printf("[diag] case=%d corner=%d comp=%d simd=%.9g glm=%.9g\n",
								c, i, component, static_cast<double>(simdOut[i][component]),
								static_cast<double>(glmOut[component]));
						++differences;
					}
				}
			}
		}
		std::printf("[info] mat4 batch vs glm: %d cases x 4 corners x 3 components, bit-differences=%zu\n",
			kCases, differences);
		CHECK(differences == 0);
	}

	std::vector<std::uint8_t> RunTiled(const FrustumPlanes& frustum,
		const std::vector<glm::vec3>& mins, const std::vector<glm::vec3>& maxs)
	{
		std::vector<std::uint8_t> visible(mins.size(), 0);
		if (!mins.empty())
			Math::Simd::AabbInFrustumTiled(frustum.Planes, mins.size(),
				[&](std::size_t i, glm::vec3& outMin, glm::vec3& outMax)
				{
					outMin = mins[i];
					outMax = maxs[i];
				},
				visible.data());
		return visible;
	}

	std::vector<std::uint8_t> RunBatch(const FrustumPlanes& frustum,
		const std::vector<glm::vec3>& mins, const std::vector<glm::vec3>& maxs)
	{
		std::vector<std::uint8_t> visible(mins.size(), 0);
		if (!mins.empty())
			Math::Simd::AabbInFrustumBatch(frustum.Planes, mins.data(), maxs.data(), mins.size(), visible.data());
		return visible;
	}

	void CheckBatchMatchesScalar(const char* label, const FrustumPlanes& frustum,
		const std::vector<glm::vec3>& mins, const std::vector<glm::vec3>& maxs)
	{
		const std::vector<std::uint8_t> batch = RunBatch(frustum, mins, maxs);
		const std::vector<std::uint8_t> tiled = RunTiled(frustum, mins, maxs);


		std::size_t visibleCount = 0;
		for (std::size_t i = 0; i < mins.size(); ++i)
		{
			const bool ref = Math::Simd::AabbInFrustumScalar(frustum.Planes, mins[i], maxs[i]);
			const bool authoritative = AabbInFrustum(frustum, mins[i], maxs[i]);
			CHECK(authoritative == ref);
			CHECK(batch[i] == (ref ? 1u : 0u));
			CHECK(tiled[i] == batch[i]);
			visibleCount += batch[i];
		}
		std::printf("[info] %s: %zu/%zu visible (%s backend)\n",
			label, visibleCount, mins.size(), Math::Simd::BackendName());
		CHECK((visibleCount > 0) && (visibleCount < mins.size()));
	}
}

int main()
{
	try
	{
		const FrustumPlanes frustum = MakeCameraFrustum();

		CheckMat4BatchMatchesGlmBits();

		{
			std::mt19937 rng(20261005u);
			std::vector<glm::vec3> mins, maxs;
			MakeRandomAabbs(rng, 4096, mins, maxs);
			CheckBatchMatchesScalar("random 4096", frustum, mins, maxs);
		}

		{
			std::vector<glm::vec3> mins, maxs;
			MakeBoundaryAabbs(frustum, mins, maxs);
			CheckBatchMatchesScalar("boundary", frustum, mins, maxs);
		}

		{
			std::mt19937 rng(7u);
			std::vector<glm::vec3> allMin, allMax;
			MakeRandomAabbs(rng, 64, allMin, allMax);
			for (std::size_t count : { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 2 }, std::size_t { 3 },
				std::size_t { 4 }, std::size_t { 5 }, std::size_t { 7 }, std::size_t { 8 }, std::size_t { 63 } })
			{
				std::vector<glm::vec3> mins(allMin.begin(), allMin.begin() + static_cast<std::ptrdiff_t>(count));
				std::vector<glm::vec3> maxs(allMax.begin(), allMax.begin() + static_cast<std::ptrdiff_t>(count));
				const std::vector<std::uint8_t> batch = RunTiled(frustum, mins, maxs);
				for (std::size_t i = 0; i < count; ++i)
					CHECK(batch[i] == (Math::Simd::AabbInFrustumScalar(frustum.Planes, mins[i], maxs[i]) ? 1u : 0u));
			}
			std::printf("[info] count sweep (0,1,2,3,4,5,7,8,63): tiled == scalar; tile-count coverage 0..33 ok\n");
			for (std::size_t count : { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 15 }, std::size_t { 16 },
				std::size_t { 17 }, std::size_t { 31 }, std::size_t { 32 }, std::size_t { 33 } })
			{
				const std::size_t expected = (count + 15) / 16;
				CHECK(Math::Simd::AabbCullTileCount(count) == expected);
			}
		}

		{
			FrustumPlanes mutated = frustum;
			mutated.Planes[0].w += 1000.0f;
			std::mt19937 rng(99u);
			std::vector<glm::vec3> mins, maxs;
			MakeRandomAabbs(rng, 512, mins, maxs);
			const std::vector<std::uint8_t> before = RunBatch(frustum, mins, maxs);
			const std::vector<std::uint8_t> after = RunBatch(mutated, mins, maxs);
			CHECK(std::memcmp(before.data(), after.data(), before.size()) != 0);
			for (std::size_t i = 0; i < mins.size(); ++i)
				CHECK(after[i] == (Math::Simd::AabbInFrustumScalar(mutated.Planes, mins[i], maxs[i]) ? 1u : 0u));
			std::printf("[info] mutated plane changes the visible set (test has discriminating power)\n");
		}

		std::puts("World.Simd: all checks passed");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.Simd: FAILED - %s\n", e.what());
		return 1;
	}
}
