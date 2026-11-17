#include "World/Renderer/Mesh.h"

#include <cstdio>
#include <cstring>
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
}

int main()
{
	try
	{
		using namespace World;

		{
			const MeshVertexLayout layout = Mesh::MakeStandardLayout();
			CHECK(layout.Attributes.size() == 3);
			CHECK(layout.GetStride(0) == 32);
			CHECK(layout.Attributes[0].Location == 0 && layout.Attributes[0].Offset == 0);
			CHECK(layout.Attributes[1].Offset == 12);
			CHECK(layout.Attributes[2].Offset == 24);
		}

		{
			const Ref<Mesh> cube = Mesh::CreateUnitCube(1.0f);
			CHECK(cube != nullptr);
			CHECK(cube->GetVertexCount() == 24);
			CHECK(cube->GetIndexCount() == 36);
			const MeshBounds cubeBounds = cube->GetBounds();
			CHECK(std::fabs(cubeBounds.Min.x + 0.5f) < 1e-5f && std::fabs(cubeBounds.Max.y - 0.5f) < 1e-5f);
			CHECK(std::fabs(cubeBounds.GetRadius() - glm::length(glm::vec3(0.5f))) < 1e-4f);

			const Ref<Mesh> plane = Mesh::CreateUnitPlane(2.0f);
			CHECK(plane != nullptr);
			CHECK(plane->GetVertexCount() == 4);
			CHECK(plane->GetIndexCount() == 6);
			CHECK(std::fabs(plane->GetBounds().Min.y) < 1e-6f && std::fabs(plane->GetBounds().Max.y) < 1e-6f);
			CHECK(std::fabs(plane->GetBounds().Max.x - 1.0f) < 1e-5f);
		}

		{
			MeshDesc desc;
			desc.Layout = Mesh::MakeStandardLayout();
			CHECK(Mesh::Create(desc) == nullptr);

			desc.VertexData.resize(32 * 3 + 7);
			CHECK(Mesh::Create(desc) == nullptr);

			desc.VertexData.resize(32 * 3);
			desc.Indices = { 0, 1, 2 };
			CHECK(Mesh::Create(desc) != nullptr);
			desc.Indices = { 0, 1, 3 };
			CHECK(Mesh::Create(desc) == nullptr);
		}

		{
			MeshDesc desc;
			desc.Layout.Attributes = { { 0, 0, Rhi::Format::R32G32B32_SFLOAT, 0 } };
			desc.Layout.Bindings = { { 0, 12, false } };
			const float positions[6] = { -1.0f, -2.0f, -3.0f, 4.0f, 5.0f, 6.0f };
			desc.VertexData.resize(sizeof(positions));
			std::memcpy(desc.VertexData.data(), positions, sizeof(positions));
			desc.Indices = { 0, 1, 0 };

			const Ref<Mesh> mesh = Mesh::Create(desc);
			CHECK(mesh != nullptr);
			CHECK(mesh->GetVertexCount() == 2);
			CHECK(std::fabs(mesh->GetBounds().Min.x + 1.0f) < 1e-6f);
			CHECK(std::fabs(mesh->GetBounds().Max.z - 6.0f) < 1e-6f);
		}

		{
			struct TestVertex { glm::vec3 Position; glm::vec3 Normal; glm::vec2 TexCoord; };
			const auto checkOutward = [&](const Ref<Mesh>& mesh, const char* label)
			{
				CHECK(mesh != nullptr);
				const MeshDesc& desc = mesh->GetDesc();
				CHECK(desc.VertexData.size() == sizeof(TestVertex) * mesh->GetVertexCount());
				const auto* vertices = reinterpret_cast<const TestVertex*>(desc.VertexData.data());
				for (size_t index = 0; index + 2 < desc.Indices.size(); index += 3)
				{
					const TestVertex& v0 = vertices[desc.Indices[index]];
					const TestVertex& v1 = vertices[desc.Indices[index + 1]];
					const TestVertex& v2 = vertices[desc.Indices[index + 2]];
					const glm::vec3 faceNormal =
						glm::cross(v1.Position - v0.Position, v2.Position - v0.Position);
					if (glm::length(faceNormal) > 1e-6f)
					{
						const glm::vec3 avgNormal = v0.Normal + v1.Normal + v2.Normal;
						CHECK(glm::dot(faceNormal, avgNormal) > 0.0f);
					}
				}
				(void)label;
			};
			checkOutward(Mesh::CreateUnitCube(1.0f), "UnitCube");
			checkOutward(Mesh::CreateUnitPlane(1.0f), "UnitPlane");
			checkOutward(Mesh::CreateUnitSphere(2.0f, 48, 24), "UnitSphere");
		}

		std::printf("World.Mesh: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Mesh FAILED: %s\n", error.what());
		return 1;
	}
}
