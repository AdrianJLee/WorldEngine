#include "World/Renderer/FrustumCull.h"
#include "World/Renderer/ProjectionConventions.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	World::FrustumPlanes PerspectiveFrustum(bool vulkan)
	{
		const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
		const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
			glm::vec3(0.0f, 1.0f, 0.0f));
		return World::ExtractFrustumPlanes(
			World::AdaptViewProjectionForOffscreen(projection * view, vulkan));
	}

	void TestPerspectiveFrustum()
	{
		for (const bool vulkan : { false, true })
		{
			const World::FrustumPlanes frustum = PerspectiveFrustum(vulkan);
			CHECK(World::AabbInFrustum(frustum, { -0.5f, -0.5f, -5.5f }, { 0.5f, 0.5f, -4.5f }));
			CHECK(!World::AabbInFrustum(frustum, { -0.5f, -0.5f, 0.5f }, { 0.5f, 0.5f, 1.5f }));
			CHECK(!World::AabbInFrustum(frustum, { -0.5f, -0.5f, -201.0f }, { 0.5f, 0.5f, -200.0f }));
			CHECK(!World::AabbInFrustum(frustum, { 49.0f, -0.5f, -5.5f }, { 51.0f, 0.5f, -4.5f }));
			CHECK(World::AabbInFrustum(frustum, { -0.2f, -0.2f, -0.2f }, { 0.2f, 0.2f, 0.2f }));
		}
	}

	void TestOrthographicFrustum()
	{
		const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f),
			glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::mat4 projection = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 20.0f);
		for (const bool vulkan : { false, true })
		{
			const World::FrustumPlanes frustum = World::ExtractFrustumPlanes(
				World::AdaptViewProjectionForOffscreen(projection * view, vulkan));
			CHECK(World::AabbInFrustum(frustum, { -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f }));
			CHECK(!World::AabbInFrustum(frustum, { -40.0f, -1.0f, -1.0f }, { -30.0f, 1.0f, 1.0f }));
			CHECK(!World::AabbInFrustum(frustum, { -1.0f, 60.0f, -1.0f }, { 1.0f, 70.0f, 1.0f }));
			CHECK(World::AabbInFrustum(frustum, { 9.0f, -1.0f, -1.0f }, { 11.0f, 1.0f, 1.0f }));
		}
	}

	void TestTransformAabb()
	{
		const glm::mat4 rotation = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		glm::vec3 min;
		glm::vec3 max;
		World::TransformAabb(rotation, { -1.0f, -1.0f, -0.5f }, { 1.0f, 1.0f, 0.5f }, min, max);
		const float half = std::sqrt(2.0f);
		CHECK(std::fabs(min.x + half) < 1e-4f && std::fabs(max.x - half) < 1e-4f);
		CHECK(std::fabs(min.y + half) < 1e-4f && std::fabs(max.y - half) < 1e-4f);
		CHECK(std::fabs(min.z + 0.5f) < 1e-4f && std::fabs(max.z - 0.5f) < 1e-4f);

		const glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f))
			* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 0.5f, 1.0f));
		World::TransformAabb(transform, { -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f }, min, max);
		CHECK(std::fabs(min.x - 8.0f) < 1e-4f && std::fabs(max.x - 12.0f) < 1e-4f);
		CHECK(std::fabs(min.y + 0.5f) < 1e-4f && std::fabs(max.y - 0.5f) < 1e-4f);
	}
}

int main()
{
	try
	{
		TestPerspectiveFrustum();
		TestOrthographicFrustum();
		TestTransformAabb();
	}
	catch (const std::exception& exception)
	{
		std::fprintf(stderr, "[FAIL] %s\n", exception.what());
		return 1;
	}
	std::printf("[PASS] World.Frustum\n");
	return 0;
}
