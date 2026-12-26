// Included by ViewportPanel.cpp. The region is authored in mesh bind space.
namespace
{
	void DrawDeformableRegion(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
		const ViewportOcclusionHelper& occlusion, const glm::mat4& world, const DeformableComponent& volume)
	{
		if (!occlusion.HasScene || volume.AnchorFace > 5) return;
		for (int i = 0; i < 3; ++i)
			if (!std::isfinite(volume.Center[i]) || !std::isfinite(volume.HalfExtents[i]) || volume.HalfExtents[i] <= 0)
				return;

		// Transform the center as a point and the three half-edges as vectors.
		// Keep the full hierarchy basis, including reflections and shear.
		const int axis = volume.AnchorFace / 2;
		const int a = (axis + 1) % 3, b = (axis + 2) % 3;
		const glm::mat3 basis(world);
		const glm::dmat3 metricBasis(basis);
		const auto determinant = glm::determinant(metricBasis);
		if (!std::isfinite(determinant) || std::abs(determinant) <= 1.e-12) return;
		const glm::vec3 center(world * glm::vec4(volume.Center, 1.0f));
		const auto fixedOffset = basis[axis] * (volume.AnchorFace % 2 ? 1.0f : -1.0f) * volume.HalfExtents[axis];
		const auto u = basis[a] * volume.HalfExtents[a];
		const auto v = basis[b] * volume.HalfExtents[b];
		const auto fixed = center + fixedOffset;
		const auto freeFace = center - fixedOffset;
		const glm::vec3 corners[] = { -u - v, u - v, u + v, -u + v };
		const auto segment = [&](const glm::vec3& p, const glm::vec3& q, const Wui::WuiColor& color, float width) {
			if (!std::isfinite(glm::distance(p, q))) return;
			// Short edges can cross a silhouette even with both ends visible.
			// Subdivide before the shared clipper's metre-based sampling, including
			// the selected mesh itself among the occluders.
			constexpr int pieces = 4;
			for (int i = 0; i < pieces; ++i)
				occlusion.PushOccludedWorldSegment(ctx, glm::mix(p, q, float(i) / pieces),
					glm::mix(p, q, float(i + 1) / pieces), color, width);
		};
		const auto& outline = volume.Enabled ? theme.Info : theme.TextMuted;
		const auto& anchor = theme.Warning;
		const auto& load = volume.Enabled && volume.Pressure > 0 ? theme.Success : theme.Text;
		const float stroke = theme.PadSmall * 0.5f;
		for (int i = 0; i < 4; ++i)
		{
			const auto& here = corners[i];
			const auto& next = corners[(i + 1) % 4];
			segment(fixed + here, fixed + next, anchor, stroke);
			segment(freeFace + here, freeFace + next, outline, stroke);
			segment(fixed + here, freeFace + here, outline, stroke);
		}
		segment(fixed + corners[0], fixed + corners[2], anchor, stroke);
		segment(fixed + corners[1], fixed + corners[3], anchor, stroke);

		// LocalVolume applies pressure along the inverse-transpose normal.
		// Projecting the signed half-edge onto it gives the actual half-depth
		// and keeps the arrow pointing inward even under a reflected parent.
		const glm::vec3 normal(glm::normalize(glm::transpose(glm::inverse(metricBasis))[axis]));
		const auto inward = normal * glm::dot(normal, fixedOffset);
		segment(freeFace - inward, freeFace, load, stroke);
		const auto head = freeFace - inward * 0.32f;
		for (const auto& side : { u, -u, v, -v })
			segment(head + side * 0.18f, freeFace, load, stroke);
	}
}
