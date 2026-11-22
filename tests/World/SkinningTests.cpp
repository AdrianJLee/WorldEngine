//
//   4. BuildJointMatrices:palette[j] = inverse(meshWorld) * jointWorld[JointNodes[j]] * inverseBind[j];
#include "World/Renderer/Skinning.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool Nearly(float left, float right, float epsilon = 1e-5f)
	{
		return std::fabs(left - right) <= epsilon;
	}

	bool NearlyVec3(const glm::vec3& left, const glm::vec3& right, float epsilon = 1e-5f)
	{
		return Nearly(left.x, right.x, epsilon) && Nearly(left.y, right.y, epsilon)
			&& Nearly(left.z, right.z, epsilon);
	}

	bool NearlyMat4(const glm::mat4& left, const glm::mat4& right, float epsilon = 1e-5f)
	{
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				if (!Nearly(left[column][row], right[column][row], epsilon))
					return false;
		return true;
	}

	World::Asset::WModelAnimationChannel MakeChannel(uint32_t node,
		World::Asset::WModelIO::WModelAnimationPath path,
		std::vector<World::Asset::WModelAnimationKey> keys)
	{
		World::Asset::WModelAnimationChannel channel;
		channel.TargetNode = node;
		channel.Path = path;
		channel.Keys = std::move(keys);
		return channel;
	}

	void SampleAnimationInterpolatesTranslationKeys()
	{
		using namespace World;
		Asset::WModelAnimation clip;
		clip.Name = "Move";
		clip.Duration = 1.0f;
		clip.Channels = {
			MakeChannel(7u, Asset::WModelIO::WModelAnimationPath::Translation, {
				{ 0.0f, { 0.0f, 0.0f, 0.0f, 0.0f } },
				{ 0.5f, { 0.0f, 0.5f, 0.0f, 0.0f } },
				{ 1.0f, { 0.0f, 1.0f, 0.0f, 0.0f } },
			}),
		};

		const std::vector<AnimationSample> at0 = SampleAnimation(clip, 0.0f);
		CHECK(at0.size() == 1u);
		CHECK(at0[0].Node == 7u);
		CHECK(at0[0].Path == Asset::WModelIO::WModelAnimationPath::Translation);
		CHECK(Nearly(at0[0].Value.y, 0.0f));
		CHECK(Nearly(SampleAnimation(clip, 0.5f)[0].Value.y, 0.5f));
		CHECK(Nearly(SampleAnimation(clip, 1.0f)[0].Value.y, 1.0f));
		CHECK(Nearly(SampleAnimation(clip, 1.5f)[0].Value.y, 1.0f));
		CHECK(Nearly(SampleAnimation(clip, -1.0f)[0].Value.y, 0.0f));
		CHECK(Nearly(SampleAnimation(clip, 0.25f)[0].Value.y, 0.25f));
		CHECK(Nearly(SampleAnimation(clip, 0.75f)[0].Value.y, 0.75f));
	}

	void SampleAnimationSlerpsRotationKeys()
	{
		using namespace World;
		const glm::quat ninetyAboutY = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		Asset::WModelAnimation clip;
		clip.Duration = 1.0f;
		clip.Channels = {
			MakeChannel(3u, Asset::WModelIO::WModelAnimationPath::Rotation, {
				{ 0.0f, { 0.0f, 0.0f, 0.0f, 1.0f } },
				{ 1.0f, { ninetyAboutY.x, ninetyAboutY.y, ninetyAboutY.z, ninetyAboutY.w } },
			}),
		};

		const AnimationSample mid = SampleAnimation(clip, 0.5f)[0];
		CHECK(mid.Node == 3u);
		CHECK(mid.Path == Asset::WModelIO::WModelAnimationPath::Rotation);
		CHECK(Nearly(mid.Value.w, std::cos(glm::radians(22.5f)), 1e-4f));
		CHECK(Nearly(mid.Value.y, std::sin(glm::radians(22.5f)), 1e-4f));
		CHECK(Nearly(mid.Value.x, 0.0f, 1e-4f));
		CHECK(Nearly(mid.Value.z, 0.0f, 1e-4f));
	}

	void SampleAnimationHandlesEdgeCases()
	{
		using namespace World;

		const Asset::WModelAnimation empty;
		CHECK(SampleAnimation(empty, 0.5f).empty());

		Asset::WModelAnimation hold;
		hold.Duration = 2.0f;
		hold.Channels = {
			MakeChannel(1u, Asset::WModelIO::WModelAnimationPath::Scale, {
				{ 1.0f, { 2.0f, 2.0f, 2.0f, 0.0f } },
			}),
		};
		const std::vector<AnimationSample> before = SampleAnimation(hold, 0.0f);
		const std::vector<AnimationSample> after = SampleAnimation(hold, 5.0f);
		CHECK(before.size() == 1u && after.size() == 1u);
		CHECK(before[0].Path == Asset::WModelIO::WModelAnimationPath::Scale);
		CHECK(NearlyVec3(glm::vec3(before[0].Value), glm::vec3(2.0f)));
		CHECK(NearlyVec3(glm::vec3(after[0].Value), glm::vec3(2.0f)));

		Asset::WModelAnimation keyless;
		keyless.Duration = 1.0f;
		keyless.Channels = {
			MakeChannel(2u, Asset::WModelIO::WModelAnimationPath::Translation, {}),
			MakeChannel(3u, Asset::WModelIO::WModelAnimationPath::Rotation, {}),
		};
		const std::vector<AnimationSample> samples = SampleAnimation(keyless, 0.25f);
		CHECK(samples.size() == 2u);
		CHECK(Nearly(samples[0].Value.x, 0.0f) && Nearly(samples[0].Value.w, 0.0f));
		CHECK(Nearly(samples[1].Value.w, 1.0f));
		CHECK(Nearly(samples[1].Value.x, 0.0f) && Nearly(samples[1].Value.y, 0.0f)
			&& Nearly(samples[1].Value.z, 0.0f));
	}

	void BuildJointMatricesAppliesMeshInverseAndBindPose()
	{
		using namespace World;
		const glm::mat4 identity(1.0f);
		Asset::WModelSkin skin;
		skin.JointNames = { "a", "b" };
		skin.JointNodes = { 0u, 1u };
		skin.JointParents = { -1, 0 };
		skin.InverseBindMatrices = { identity, identity };
		skin.BindTranslations = { glm::vec3(0.0f), glm::vec3(0.0f) };
		skin.BindRotations = { glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };
		skin.BindScales = { glm::vec3(1.0f), glm::vec3(1.0f) };

		const std::vector<glm::mat4> identityPalette = BuildJointMatrices(skin,
			{ identity, identity }, identity);
		CHECK(identityPalette.size() == 2u);
		for (const glm::mat4& matrix : identityPalette)
			CHECK(NearlyMat4(matrix, identity));

		const glm::mat4 movedJoint = glm::translate(identity, glm::vec3(0.0f, 2.0f, 0.0f));
		const std::vector<glm::mat4> movedPalette = BuildJointMatrices(skin,
			{ movedJoint, identity }, identity);
		CHECK(movedPalette.size() == 2u);
		CHECK(NearlyVec3(glm::vec3(movedPalette[0][3]), glm::vec3(0.0f, 2.0f, 0.0f)));
		CHECK(NearlyVec3(glm::vec3(movedPalette[1][3]), glm::vec3(0.0f)));

		const std::vector<glm::mat4> cancelling = BuildJointMatrices(skin,
			{ movedJoint, movedJoint }, movedJoint);
		CHECK(cancelling.size() == 2u);
		CHECK(NearlyMat4(cancelling[0], identity));
		CHECK(NearlyVec3(glm::vec3(cancelling[0][3]), glm::vec3(0.0f)));
	}

	void BuildJointMatricesUsesJointNodesIndirection()
	{
		using namespace World;
		const glm::mat4 identity(1.0f);

		Asset::WModelSkin skin;
		skin.JointNodes = { 0u, 2u };
		skin.InverseBindMatrices = { identity, identity };
		const glm::mat4 moved = glm::translate(identity, glm::vec3(0.0f, 3.0f, 0.0f));
		const std::vector<glm::mat4> palette = BuildJointMatrices(skin,
			{ identity, identity, moved }, identity);
		CHECK(palette.size() == 2u);
		CHECK(NearlyVec3(glm::vec3(palette[0][3]), glm::vec3(0.0f)));
		CHECK(NearlyVec3(glm::vec3(palette[1][3]), glm::vec3(0.0f, 3.0f, 0.0f)));

		Asset::WModelSkin single;
		single.JointNodes = { 1u };
		single.InverseBindMatrices = { glm::translate(identity, glm::vec3(0.0f, 5.0f, 0.0f)) };
		const std::vector<glm::mat4> singlePalette = BuildJointMatrices(single,
			{ identity, identity }, identity);
		CHECK(singlePalette.size() == 1u);
		CHECK(NearlyVec3(glm::vec3(singlePalette[0][3]), glm::vec3(0.0f, 5.0f, 0.0f)));

		skin.JointNodes[1] = 4u;
		CHECK(BuildJointMatrices(skin, { identity, identity, moved }, identity).empty());

		Asset::WModelSkin incomplete;
		incomplete.JointNodes = { 0u, 1u };
		incomplete.InverseBindMatrices = { identity };
		CHECK(BuildJointMatrices(incomplete, { identity, identity }, identity).empty());

		Asset::WModelSkin noJoints;
		CHECK(BuildJointMatrices(noJoints, {}, identity).empty());
	}

	void DualQuaternionMatchesLBSForRigidBone()
	{
		using namespace World;
		const glm::mat4 rot = glm::rotate(glm::mat4(1.0f), glm::radians(63.0f), glm::normalize(glm::vec3(0.3f, 0.8f, -0.5f)));
		const glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(1.5f, -2.25f, 4.0f)) * rot;
		const GpuSkinBone bone = BuildGpuSkinBone(m, m);
		const uint32_t joints[1] = { 0u };
		const float weights[1] = { 1.0f };
		const glm::vec3 pts[] = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.25f, -0.75f }, { -0.4f, 2.0f, 0.8f } };
		for (const glm::vec3& p : pts)
		{
			const glm::vec3 expected = glm::vec3(m * glm::vec4(p, 1.0f));
			const glm::vec3 actual = SkinPointDualQuaternion(p, &bone, 1u, joints, weights, 1u);
			CHECK(glm::length(actual - expected) < 1e-4f);
		}
	}

	void DualQuaternionPreservesVolumeUnder180DegTwist()
	{
		using namespace World;
		// Bone 0 at rest, Bone 1 twisted 180 degrees around X axis (classic candy-wrapper stress test)
		const glm::mat4 m0(1.0f);
		const glm::mat4 m1 = glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		const GpuSkinBone bones[2] = { BuildGpuSkinBone(m0, m0), BuildGpuSkinBone(m1, m1) };
		const uint32_t joints[2] = { 0u, 1u };
		const float weights[2] = { 0.5f, 0.5f };

		const float radius = 0.25f;
		const glm::vec3 p(0.5f, radius, 0.0f);

		// Prove LBS collapses cross-section radius to 0
		const glm::vec3 lbs = glm::vec3((m0 * 0.5f + m1 * 0.5f) * glm::vec4(p, 1.0f));
		const float lbsRadius = std::hypot(lbs.y, lbs.z);
		CHECK(lbsRadius < 1e-3f);

		// Prove DQS strictly preserves cylindrical arm radius without volume collapse
		const glm::vec3 dqs = SkinPointDualQuaternion(p, bones, 2u, joints, weights, 2u);
		const float dqsRadius = std::hypot(dqs.y, dqs.z);
		CHECK(std::fabs(dqsRadius - radius) < 1e-4f);
		CHECK(std::fabs(dqs.x - p.x) < 1e-4f);
	}

	void MorphWeightAnimationSamplingIsAccurate()
	{
		using namespace World;
		Asset::WModelAnimation anim;
		anim.Name = "FacialTest";
		anim.Duration = 2.0f;
		Asset::WModelMorphAnimationChannel ch;
		ch.TargetNode = 0u;
		ch.TargetCount = 3u;
		ch.Times = { 0.0f, 1.0f, 2.0f };
		ch.Weights = {
			0.0f, 0.0f, 0.2f,
			1.0f, 0.5f, 0.8f,
			0.2f, 1.0f, 0.0f
		};
		anim.MorphChannels.push_back(ch);

		const std::vector<float> mid = SampleMorphWeights(anim, 0.5f, 3u);
		CHECK(mid.size() == 3u);
		CHECK(std::fabs(mid[0] - 0.5f) < 1e-5f);
		CHECK(std::fabs(mid[1] - 0.25f) < 1e-5f);
		CHECK(std::fabs(mid[2] - 0.5f) < 1e-5f);

		const std::vector<float> end = SampleMorphWeights(anim, 2.5f, 3u);
		CHECK(std::fabs(end[0] - 0.2f) < 1e-5f);
		CHECK(std::fabs(end[1] - 1.0f) < 1e-5f);
		CHECK(std::fabs(end[2] - 0.0f) < 1e-5f);
	}

}

int main()
{
	try
	{
		const std::pair<const char*, void(*)()> tests[] = {
			{ "SampleAnimation interpolates translation keys (clamped)",
				SampleAnimationInterpolatesTranslationKeys },
			{ "SampleAnimation slerps rotation keys", SampleAnimationSlerpsRotationKeys },
			{ "SampleAnimation handles empty clips / single keys / keyless channels",
				SampleAnimationHandlesEdgeCases },
			{ "BuildJointMatrices applies mesh inverse + inverse bind",
				BuildJointMatricesAppliesMeshInverseAndBindPose },
			{ "BuildJointMatrices follows JointNodes indirection + rejects out-of-range",
				BuildJointMatricesUsesJointNodesIndirection },
			{ "DualQuaternion matches LBS on rigid bone transform", DualQuaternionMatchesLBSForRigidBone },
			{ "DualQuaternion preserves volume under 180-deg candy-wrapper twist", DualQuaternionPreservesVolumeUnder180DegTwist },
			{ "SampleMorphWeights interpolates multi-target morph channels accurately", MorphWeightAnimationSamplingIsAccurate },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try { test(); std::printf("[PASS] %s\n", name); }
			catch (const std::exception& error)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what());
			}
			catch (...)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name);
			}
		}
		if (failures == 0)
			std::printf("World.Skinning: all checks passed\n");
		else
			std::fprintf(stderr, "World.Skinning: %d group(s) failed\n", failures);
		return failures == 0 ? 0 : 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Skinning: fatal: %s\n", error.what());
		return 1;
	}
}
