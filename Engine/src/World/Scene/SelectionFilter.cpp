#include "wldpch.h"
#include "World/Scene/SelectionFilter.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"

namespace World
{
	void SelectionFilter::SetLayerSelectable(uint32_t layerMask, bool selectable)
	{
		if (selectable)
			m_SelectableMask |= layerMask;
		else
			m_SelectableMask &= ~layerMask;
	}

	bool SelectionFilter::IsLayerSelectable(uint32_t layerMask) const
	{
		return (m_SelectableMask & layerMask) == layerMask;
	}

	void SelectionFilter::SetLayerVisible(uint32_t layerMask, bool visible)
	{
		if (visible)
			m_VisibleMask |= layerMask;
		else
			m_VisibleMask &= ~layerMask;
	}

	bool SelectionFilter::IsLayerVisible(uint32_t layerMask) const
	{
		return (m_VisibleMask & layerMask) == layerMask;
	}

	void SelectionFilter::SetLayerLocked(uint32_t layerMask, bool locked)
	{
		if (locked)
			m_LockedMask |= layerMask;
		else
			m_LockedMask &= ~layerMask;
	}

	bool SelectionFilter::IsLayerLocked(uint32_t layerMask) const
	{
		return (m_LockedMask & layerMask) != 0;
	}

	void SelectionFilter::Reset()
	{
		m_SelectableMask = Layer_All;
		m_VisibleMask    = Layer_All;
		m_LockedMask     = 0;
	}

	bool SelectionFilter::CanSelectEntity(Entity entity, const Scene& scene) const
	{
		const uint32_t layer = ClassifyEntityLayer(entity, scene);
		if (!layer || scene.IsPendingDestroy(entity) || !scene.IsEntityInActiveDataLayers(entity)) return false;
		if ((m_VisibleMask & layer) == 0) return false;
		if ((m_LockedMask & layer) != 0) return false;
		if ((m_SelectableMask & layer) == 0) return false;
		return true;
	}

	uint32_t SelectionFilter::ClassifyEntityLayer(Entity entity, const Scene& scene)
	{
		if (!entity.IsValid() || entity.GetScene() != &scene) return 0;
		const entt::entity handle = static_cast<entt::entity>(entity);
		const auto& reg = scene.GetRegistry();
		if (const auto* layer = reg.try_get<SelectionLayerComponent>(handle))
		{
			// Selection layers are independent of physics masks, data layers, draw
			// ordering and the human-readable entity name. Zero means automatic.
			constexpr uint32_t layers[] = { 0, Layer_Background, Layer_Decor, Layer_Trigger,
				Layer_Collider, Layer_Light, Layer_Actor, Layer_UI };
			if (layer->Layer > 0 && layer->Layer < std::size(layers)) return layers[layer->Layer];
		}

		if (reg.any_of<CharacterControllerComponent, HealthComponent, NavMeshAgentComponent>(handle))
			return Layer_Actor;
		if (reg.any_of<DirectionalLightComponent, PointLightComponent, AmbientLightComponent, AreaLightComponent,
			SpotLight3DComponent, PointLight2DComponent, GlobalLight2DComponent, FreeformLight2DComponent>(handle))
			return Layer_Light;
		if (reg.any_of<AreaEffector2DComponent, BuoyancyEffector2DComponent, SurfaceEffector2DComponent,
			NavMeshAreaModifierComponent, WeatherVolumeComponent, PartitionVolumeComponent>(handle))
			return Layer_Trigger;

		const auto sensor = [](const auto* collider) { return collider && collider->IsSensor; };
		const auto* body3D = reg.try_get<RigidBody3DComponent>(handle);
		if (sensor(body3D) || sensor(reg.try_get<BoxCollider2DComponent>(handle))
			|| sensor(reg.try_get<CircleCollider2DComponent>(handle)) || sensor(reg.try_get<PolygonCollider2DComponent>(handle))
			|| sensor(reg.try_get<ChainCollider2DComponent>(handle)) || sensor(reg.try_get<CapsuleCollider2DComponent>(handle))
			|| sensor(reg.try_get<CompositeCollider2DComponent>(handle)))
			return Layer_Trigger;
		const auto* body2D = reg.try_get<RigidBody2DComponent>(handle);
		if ((body2D && body2D->Type != RigidBody2DComponent::BodyType::Static)
			|| (body3D && body3D->Type != RigidBody3DComponent::MotionType::Static))
			return Layer_Actor;
		if (reg.any_of<BoxCollider2DComponent, CircleCollider2DComponent, CapsuleCollider2DComponent,
			PolygonCollider2DComponent, ChainCollider2DComponent, CompositeCollider2DComponent,
			BoxCollider3DComponent, SphereCollider3DComponent, CapsuleCollider3DComponent,
			MeshCollider3DComponent, NavMeshObstacleComponent>(handle))
			return Layer_Collider;
		if (reg.all_of<ParallaxLayerComponent>(handle)) return Layer_Background;
		if (reg.any_of<SmartObjectComponent, SkinnedMeshRendererComponent, SpriteAnimatorComponent>(handle))
			return Layer_Actor;
		return Layer_Decor;
	}
}
