#include "World/Core/Core.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/CameraRay.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Renderer/EditorCamera3D.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Scene/Systems/CameraSystem.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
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

	float DistanceToRay(const World::Ray& ray, const glm::vec3& point)
	{
		const glm::vec3 toPoint = point - ray.Origin;
		const float t = glm::dot(toPoint, ray.Direction);
		return glm::length(toPoint - ray.Direction * t);
	}
}

int main()
{
	try
	{
		using namespace World;

		EditorCamera3D camera(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);
		camera.SetViewportSize(1280, 720);
		camera.SetTarget({ 0.0f, 0.0f, 0.0f });

		{
			const glm::vec3 toTarget = camera.GetTarget() - camera.GetPosition();
			const float length = glm::length(toTarget);
			CHECK(std::fabs(length - camera.GetDistance()) < 1e-4f);
			CHECK(glm::length(toTarget / length - camera.GetForward()) < 1e-5f);
			CHECK(glm::dot(camera.GetForward(), glm::vec3(0.0f, 0.0f, 1.0f)) > 0.999f);
		}

		{
			const float before = glm::length(camera.GetTarget() - camera.GetPosition());
			camera.Orbit(35.0f, 25.0f);
			const float after = glm::length(camera.GetTarget() - camera.GetPosition());
			CHECK(std::fabs(before - after) < 1e-3f);
			CHECK(std::fabs(after - camera.GetDistance()) < 1e-3f);

			camera.Orbit(0.0f, 1000.0f);
			CHECK(camera.GetPitch() <= 89.0f + 1e-3f);
			CHECK(camera.GetPitch() >= -89.0f - 1e-3f);
			camera.Orbit(0.0f, -5000.0f);
			CHECK(camera.GetPitch() >= -89.0f - 1e-3f);
		}

		{
			camera.Dolly(-1000.0f);
			CHECK(camera.GetDistance() > 0.0f);
			camera.SetDistance(12.0f);
			const glm::vec3 forwardBefore = camera.GetForward();
			camera.Pan(1.0f, -0.5f);
			CHECK(glm::length(camera.GetForward() - forwardBefore) < 1e-5f);
		}

		{
			const glm::mat4 viewProjection = camera.GetViewProjectionMatrix(false);
			const glm::mat4 inverseViewProjection = glm::inverse(viewProjection);
			const glm::vec3 worldPoint(2.0f, 1.5f, 3.0f);

			bool visible = false;
			const glm::vec2 ndc = WorldToNdc(worldPoint, viewProjection, &visible);
			CHECK(visible);

			const Ray ray = ScreenPointToRay(ndc, inverseViewProjection);
			CHECK(std::fabs(glm::length(ray.Direction) - 1.0f) < 1e-4f);
			CHECK(DistanceToRay(ray, worldPoint) < 1e-3f);

			const Ray centerRay = ScreenPointToRay({ 0.0f, 0.0f }, inverseViewProjection);
			CHECK(glm::length(centerRay.Direction - camera.GetForward()) < 1e-3f);
		}

		{
			const glm::mat4 gl = camera.GetProjectionMatrix(false);
			const glm::mat4 vk = camera.GetProjectionMatrix(true);
			for (int column = 0; column < 4; ++column)
			{
				CHECK(std::fabs(vk[column][1] + gl[column][1]) < 1e-6f);
				CHECK(std::fabs(vk[column][2] - (0.5f * gl[column][2] + 0.5f * gl[column][3])) < 1e-6f);
				CHECK(std::fabs(vk[column][3] - gl[column][3]) < 1e-6f);
			}
		}

		{
			const float nearClip = camera.GetNearClip();
			const float farClip = camera.GetFarClip();
			const glm::vec3 origin = camera.GetPosition();
			const glm::vec3 forward = camera.GetForward();
			const auto depthAt = [&](const glm::mat4& viewProjection, float distance)
			{
				const glm::vec4 clip = viewProjection * glm::vec4(origin + forward * distance, 1.0f);
				return clip.z / clip.w;
			};

			const glm::mat4 gl = camera.GetViewProjectionMatrix(false);
			CHECK(std::fabs(depthAt(gl, nearClip) + 1.0f) < 1e-3f);
			CHECK(std::fabs(depthAt(gl, farClip) - 1.0f) < 1e-3f);
			CHECK(depthAt(gl, nearClip) < depthAt(gl, 0.5f * (nearClip + farClip)));
			CHECK(depthAt(gl, 0.5f * (nearClip + farClip)) < depthAt(gl, farClip));

			const glm::mat4 vk = camera.GetViewProjectionMatrix(true);
			CHECK(std::fabs(depthAt(vk, nearClip) - 0.0f) < 1e-3f);
			CHECK(std::fabs(depthAt(vk, farClip) - 1.0f) < 1e-3f);
			CHECK(depthAt(vk, nearClip) < depthAt(vk, 0.5f * (nearClip + farClip)));
			CHECK(depthAt(vk, 0.5f * (nearClip + farClip)) < depthAt(vk, farClip));

			for (float t = 0.0f; t <= 1.0f; t += 0.1f)
			{
				const float distance = nearClip + (farClip - nearClip) * t;
				const float glDepth = depthAt(gl, distance);
				const float vkDepth = depthAt(vk, distance);
				CHECK(glDepth >= -1.0f - 1e-3f && glDepth <= 1.0f + 1e-3f);
				CHECK(vkDepth >= -1e-3f && vkDepth <= 1.0f + 1e-3f);
			}
		}

		{
			const glm::vec3 origin = camera.GetPosition();
			const glm::vec3 right = camera.GetRight();
			const glm::vec3 up = camera.GetUp();
			const glm::vec3 forward = camera.GetForward();
			const float distance = camera.GetDistance();
			const float half = 0.5f;
			const glm::vec3 a = origin + forward * distance - right * half - up * half;
			const glm::vec3 b = origin + forward * distance + right * half - up * half;
			const glm::vec3 c = origin + forward * distance - right * half + up * half;

			const auto signedArea = [&](const glm::mat4& viewProjection)
			{
				const auto toNdc = [&](const glm::vec3& point)
				{
					const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
					return glm::vec2(clip.x / clip.w, clip.y / clip.w);
				};
				const glm::vec2 p0 = toNdc(a);
				const glm::vec2 p1 = toNdc(b);
				const glm::vec2 p2 = toNdc(c);
				return 0.5f * ((p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y));
			};

			const float glArea = signedArea(camera.GetViewProjectionMatrix(false));
			const float vkArea = signedArea(camera.GetViewProjectionMatrix(true));
			CHECK(glArea > 0.0f);
			CHECK(vkArea < 0.0f);
			CHECK(std::fabs(glArea + vkArea) < 1e-4f);
		}

		{
			const Ray ray { { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f } };
			float t = -1.0f;
			CHECK(IntersectPlane(ray, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, &t));
			CHECK(std::fabs(t - 1.0f) < 1e-5f);

			const Ray parallel { { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } };
			CHECK(!IntersectPlane(parallel, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, nullptr));

			const Ray away { { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
			CHECK(!IntersectPlane(away, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, nullptr));
		}

		{
			const std::filesystem::path root = std::filesystem::temp_directory_path() / "we-camera-pod-tests";
			std::filesystem::remove_all(root);
			std::filesystem::create_directories(root);
			const std::filesystem::path scenePath = root / "camera_pod.wd";

			{
				WorldContext context;
				Ref<Scene> scene = CreateRef<Scene>(context);
				Entity entity = Entity::CreateEntity(scene.get(), "Camera");
				CameraComponent cameraComponent;
				cameraComponent.Camera.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
				cameraComponent.Camera.m_PerspectiveFOV = 63.0f;
				cameraComponent.Camera.m_PerspectiveNearClip = 0.25f;
				cameraComponent.Camera.m_PerspectiveFarClip = 250.0f;
				cameraComponent.FixedAspectRatio = true;
				cameraComponent.Primary = true;
				entity.AddComponent<CameraComponent>(cameraComponent);

				SceneSerializer serializer(scene);
				if (!serializer.Serialize(scenePath.string()))
					throw std::runtime_error(std::string("camera pod test: serialize failed: ") + serializer.GetLastError());
			}

			WorldContext loadedContext;
			Ref<Scene> loaded = CreateRef<Scene>(loadedContext);
			{
				SceneSerializer serializer(loaded);
				if (!serializer.Deserialize(scenePath.string()))
					throw std::runtime_error(std::string("camera pod test: deserialize failed: ") + serializer.GetLastError());
			}

			const entt::registry& loadedRegistry = static_cast<const Scene*>(loaded.get())->GetRegistry();
			entt::entity handle = entt::null;
			for (const entt::entity candidate : loadedRegistry.view<CameraComponent>())
			{
				handle = candidate;
				break;
			}
			CHECK(handle != entt::null);
			const CameraComponent& restored = loadedRegistry.get<CameraComponent>(handle);
			CHECK(restored.FixedAspectRatio);
			CHECK(restored.Camera.m_ProjectionType == CameraSettings::ProjectionType::Perspective);
			CHECK(std::fabs(restored.Camera.m_PerspectiveFOV - 63.0f) < 1e-4f);
			CHECK(std::fabs(restored.Camera.m_AspectRatio - 1.0f) < 1e-6f);

			const Camera& restoredView = loaded->GetCameraView(handle);
			const glm::mat4 expected = glm::perspective(glm::radians(63.0f), 1.0f, 0.25f, 250.0f);
			const glm::mat4& actual = restoredView.GetProjectionMatrix();
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					CHECK(std::fabs(actual[column][row] - expected[column][row]) < 1e-6f);

			WorldContext legacyContext;
			Ref<Scene> legacy = CreateRef<Scene>(legacyContext);
			{
				SceneSerializer serializer(legacy);
				if (!serializer.Deserialize("tests/fixtures/legacy-camera-pod.wprefab"))
					throw std::runtime_error(std::string("camera pod test: legacy prefab load failed: ") + serializer.GetLastError());
			}
			const entt::registry& legacyRegistry = static_cast<const Scene*>(legacy.get())->GetRegistry();
			entt::entity legacyHandle = entt::null;
			for (const entt::entity candidate : legacyRegistry.view<CameraComponent>())
			{
				legacyHandle = candidate;
				break;
			}
			CHECK(legacyHandle != entt::null);
			const CameraComponent& legacyCamera = legacyRegistry.get<CameraComponent>(legacyHandle);
			CHECK(legacyCamera.Camera.m_ProjectionType == CameraSettings::ProjectionType::Perspective);
			CHECK(std::fabs(legacyCamera.Camera.m_PerspectiveFarClip - 200.0f) < 1e-4f);
			CHECK(legacyCamera.Primary);
			legacy->EnsureCameraView(legacyHandle);
			const glm::mat4 legacyProjection =
				CameraSystem::EnsureView(legacy->GetRegistry(), legacyHandle, 1280, 720).GetProjectionMatrix();
			const glm::mat4 legacyExpected = glm::perspective(glm::radians(legacyCamera.Camera.m_PerspectiveFOV),
				1280.0f / 720.0f, legacyCamera.Camera.m_PerspectiveNearClip, legacyCamera.Camera.m_PerspectiveFarClip);
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					CHECK(std::fabs(legacyProjection[column][row] - legacyExpected[column][row]) < 1e-6f);

			WorldContext cacheContext;
			Ref<Scene> cacheScene = CreateRef<Scene>(cacheContext);
			Entity cacheEntity = Entity::CreateEntity(cacheScene.get(), "CacheCamera");
			CameraComponent cacheComponent;
			cacheComponent.Camera.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
			cacheComponent.Camera.m_PerspectiveFOV = 50.0f;
			cacheEntity.AddComponent<CameraComponent>(cacheComponent);
			const entt::entity cacheHandle = static_cast<entt::entity>(cacheEntity);

			entt::registry& cacheRegistry = cacheScene->GetRegistry();
			CameraSystem::UpdateAllCameras(cacheRegistry, 1280, 720);
			CHECK(cacheRegistry.try_get<CameraViewComponent>(cacheHandle) == nullptr);

			const uint64_t beforeFirst = CameraSystem::ProjectionRebuildCount();
			cacheScene->EnsureCameraView(cacheHandle);
			const glm::mat4 firstProjection =
				CameraSystem::EnsureView(cacheRegistry, cacheHandle, 1280, 720).GetProjectionMatrix();
			CHECK(CameraSystem::ProjectionRebuildCount() == beforeFirst + 1);
			const float expectedFocal = 1.0f / std::tan(glm::radians(50.0f) * 0.5f);
			CHECK(std::fabs(firstProjection[1][1] - expectedFocal) < 1e-5f);

			auto* cacheView = cacheRegistry.try_get<CameraViewComponent>(cacheHandle);
			CHECK(cacheView != nullptr && cacheView->Valid);
			cacheView->View = Camera(glm::mat4(0.0f));
			const uint64_t beforeLoop = CameraSystem::ProjectionRebuildCount();
			for (int i = 0; i < 64; ++i)
				CameraSystem::UpdateAllCameras(cacheRegistry, 1280, 720);
			CHECK(CameraSystem::ProjectionRebuildCount() == beforeLoop);
			CHECK(std::fabs(cacheView->View.GetProjectionMatrix()[0][0]) < 1e-9f);

			cacheRegistry.get<CameraComponent>(cacheHandle).Camera.m_PerspectiveFOV = 70.0f;
			CameraSystem::UpdateAllCameras(cacheRegistry, 1280, 720);
			CHECK(CameraSystem::ProjectionRebuildCount() == beforeLoop + 1);
		}

		{
			EditorCamera orthoCam(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
			orthoCam.SetViewportSize(1600.0f, 900.0f);
			orthoCam.SetOrthographic(true);
			orthoCam.SetOrthographicSize(10.0f);
			orthoCam.SetFocalPoint(glm::vec3(5.0f, -3.0f, 0.0f));

			CHECK(orthoCam.IsOrthographic());
			CHECK(std::fabs(orthoCam.GetOrthographicSize() - 10.0f) < 1e-5f);
			CHECK(std::fabs(orthoCam.GetPitch()) < 1e-5f);
			CHECK(std::fabs(orthoCam.GetYaw()) < 1e-5f);

			const glm::mat4 vp = orthoCam.GetViewProjection();
			const glm::vec4 clip1 = vp * glm::vec4(5.0f, -3.0f, 10.0f, 1.0f);
			const glm::vec4 clip2 = vp * glm::vec4(5.0f, -3.0f, -50.0f, 1.0f);
			CHECK(std::fabs(clip1.x - clip2.x) < 1e-5f);
			CHECK(std::fabs(clip1.y - clip2.y) < 1e-5f);
			CHECK(std::fabs(clip1.x) < 1e-4f);
			CHECK(std::fabs(clip1.y) < 1e-4f);

			const float orthoH = orthoCam.GetOrthographicSize();
			const float fov3d = 60.0f;
			const float halfRad = glm::radians(fov3d * 0.5f);
			const float dist3d = (orthoH * 0.5f) / std::tan(halfRad);
			const float restoredOrthoH = 2.0f * dist3d * std::tan(halfRad);
			CHECK(std::fabs(orthoH - restoredOrthoH) < 1e-4f);

			orthoCam.SetOrthographicAxis(OrthographicAxis::Top);
			CHECK(orthoCam.GetOrthographicAxis() == OrthographicAxis::Top);
			CHECK(glm::dot(orthoCam.GetForwardDirection(), glm::vec3(0.0f, -1.0f, 0.0f)) > 0.999f);
			CHECK(glm::dot(orthoCam.GetUpDirection(), glm::vec3(0.0f, 0.0f, -1.0f)) > 0.999f);
			CHECK(glm::dot(orthoCam.GetRightDirection(), glm::vec3(1.0f, 0.0f, 0.0f)) > 0.999f);

			orthoCam.SetOrthographicAxis(OrthographicAxis::Right);
			CHECK(orthoCam.GetOrthographicAxis() == OrthographicAxis::Right);
			CHECK(glm::dot(orthoCam.GetForwardDirection(), glm::vec3(-1.0f, 0.0f, 0.0f)) > 0.999f);
			CHECK(glm::dot(orthoCam.GetUpDirection(), glm::vec3(0.0f, 1.0f, 0.0f)) > 0.999f);
			CHECK(glm::dot(orthoCam.GetRightDirection(), glm::vec3(0.0f, 0.0f, -1.0f)) > 0.999f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 12.0f);
			cam.SetViewportSize(1600, 900);
			cam.SetTarget(glm::vec3(0.0f, 2.0f, 0.0f));

			CHECK(!cam.IsOrthographic());
			CHECK(cam.GetProjection() == ViewportProjection::Perspective);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Free);

			cam.SetViewpoint(ViewportViewpoint::Top);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Top);
			CHECK(cam.GetProjection() == ViewportProjection::Perspective);
			CHECK(cam.GetPitch() > 88.0f);

			cam.SetProjection(ViewportProjection::Orthographic);
			CHECK(cam.IsOrthographic());
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Top);
			CHECK(cam.GetPitch() > 88.0f);

			cam.SetViewpoint(ViewportViewpoint::Front);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Front);
			CHECK(cam.IsOrthographic());
			CHECK(std::fabs(cam.GetPitch()) < 1e-4f);
			CHECK(std::fabs(cam.GetYaw() - 180.0f) < 1e-4f);

			cam.Orbit(15.0f, 10.0f);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Free);
			CHECK(cam.IsOrthographic());
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);

			cam.SetDistance(50000.0f);
			CHECK(std::fabs(cam.GetDistance() - 1000.0f) < 1e-4f);
			cam.SetDistance(0.01f);
			CHECK(std::fabs(cam.GetDistance() - 0.5f) < 1e-4f);

			cam.SetProjection(ViewportProjection::Orthographic);
			cam.SetOrthographicSize(100000.0f);
			CHECK(std::fabs(cam.GetOrthographicSize() - 1000.0f) < 1e-4f);
			cam.SetOrthographicSize(0.01f);
			CHECK(std::fabs(cam.GetOrthographicSize() - 0.5f) < 1e-4f);

			cam.Dolly(10000.0f);
			CHECK(cam.GetOrthographicSize() <= 1000.0f + 1e-4f);
			cam.Dolly(-10000.0f);
			CHECK(cam.GetOrthographicSize() >= 0.5f - 1e-4f);

			cam.SetOrthographicSize(1000.0f);
			const glm::mat4 orthoProj = cam.GetProjectionMatrix(false);
			const float clipExtent = -1.0f / orthoProj[2][2];
			CHECK(clipExtent >= 3500.0f - 1.0f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);

			const glm::vec3 targetPoint(15.0f, 2.0f, -8.0f);
			cam.FocusOn(targetPoint, 5.0f);
			CHECK(glm::length(cam.GetTarget() - targetPoint) < 1e-4f);
			CHECK(std::fabs(cam.GetDistance() - 5.0f) < 1e-4f);

			cam.SetProjection(ViewportProjection::Orthographic);
			cam.FocusOn(targetPoint, 6.0f);
			CHECK(glm::length(cam.GetTarget() - targetPoint) < 1e-4f);
			const float halfRad = glm::radians(60.0f * 0.5f);
			const float expectedOrthoH = 2.0f * 6.0f * std::tan(halfRad);
			CHECK(std::fabs(cam.GetOrthographicSize() - expectedOrthoH) < 1e-4f);

			const glm::vec3 beforeFly = cam.GetTarget();
			cam.Fly(10.0f, -5.0f, 2.0f);
			const glm::vec3 expectedDelta = cam.GetForward() * 10.0f + cam.GetRight() * -5.0f + cam.GetUp() * 2.0f;
			CHECK(glm::length(cam.GetTarget() - (beforeFly + expectedDelta)) < 1e-4f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);
			CHECK(!cam.Is2DMode());

			cam.SetProjection(ViewportProjection::Orthographic);
			cam.SetViewpoint(ViewportViewpoint::Top);
			cam.Set2DMode(true);
			CHECK(cam.Is2DMode());
			CHECK(cam.IsOrthographic());
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Top);
			CHECK(cam.GetPitch() > 88.0f);

			cam.Orbit(45.0f, -30.0f);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Top);
			CHECK(cam.GetPitch() > 88.0f);

			cam.SetViewpoint(ViewportViewpoint::Front);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Front);
			CHECK(std::fabs(cam.GetPitch()) < 1e-4f);
			CHECK(std::fabs(cam.GetYaw() - 180.0f) < 1e-4f);

			cam.Orbit(25.0f, 15.0f);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Front);
			CHECK(std::fabs(cam.GetPitch()) < 1e-4f);

			cam.Set2DMode(false);
			CHECK(!cam.Is2DMode());
			cam.Orbit(30.0f, 15.0f);
			CHECK(cam.GetViewpoint() == ViewportViewpoint::Free);
			CHECK(std::fabs(cam.GetPitch() - 15.0f) < 1e-4f);

			const glm::vec3 posBefore = cam.GetPosition();
			cam.RotateInPlace(40.0f, 20.0f);
			const glm::vec3 posAfter = cam.GetPosition();
			CHECK(glm::distance(posBefore, posAfter) < 1e-4f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);
			cam.SetTarget({ 0.0f, 0.0f, 0.0f });
			cam.SetViewpoint(ViewportViewpoint::Front);

			CHECK(glm::dot(cam.GetForward(), glm::vec3(0.0f, 0.0f, -1.0f)) > 0.999f);
			CHECK(glm::dot(cam.GetRight(), glm::vec3(1.0f, 0.0f, 0.0f)) > 0.999f);
			CHECK(glm::dot(cam.GetUp(), glm::vec3(0.0f, 1.0f, 0.0f)) > 0.999f);

			const glm::vec3 targetBefore = cam.GetTarget();
			cam.Fly(0.0f, 5.0f, 0.0f);
			CHECK(std::fabs(cam.GetTarget().x - (targetBefore.x + 5.0f)) < 1e-4f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);
			cam.SetTarget({ 0.0f, 0.0f, 0.0f });
			cam.SetYawPitch(180.0f, 0.0f);
			const float initialY = cam.GetPosition().y;

			cam.Orbit(0.0f, 25.0f);
			CHECK(cam.GetPosition().y > initialY + 1.0f);

			cam.Orbit(0.0f, -50.0f);
			CHECK(cam.GetPosition().y < initialY - 1.0f);
		}

		{
			EditorCamera3D cam(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f, 10.0f);
			cam.SetTarget({ 0.0f, 0.0f, 0.0f });
			cam.SetYawPitch(180.0f, 0.0f);

			cam.RotateInPlace(0.0f, -20.0f);
			CHECK(cam.GetForward().y > 0.1f);

			cam.RotateInPlace(0.0f, 40.0f);
			CHECK(cam.GetForward().y < -0.1f);
		}

		std::printf("World.Camera3D: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Camera3D FAILED: %s\n", error.what());
		return 1;
	}
}
