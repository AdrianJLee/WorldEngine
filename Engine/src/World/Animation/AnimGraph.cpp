#include "wldpch.h"

#include "World/Animation/AnimGraph.h"
#include "World/Animation/AnimGraphCondition.h"
#include "World/Animation/AnimGraphSampling.h"
#include "World/Core/Vfs/MountRevision.h"
#include "World/Renderer/Skinning.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World
{
	namespace AnimGraphSampling
	{
		static std::atomic<uint64_t> s_Revision { 1 };

		void Invalidate()
		{
			s_Revision.fetch_add(1, std::memory_order_release);
		}
	}

	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;

		float SmoothStep(float edge0, float edge1, float x)
		{
			if (std::fabs(edge1 - edge0) <= 1e-8f)
				return x < edge0 ? 0.0f : 1.0f;
			const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		glm::quat SafeNormalize(const glm::quat& value)
		{
			const float length = glm::length(value);
			if (!std::isfinite(length) || length <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return value / length;
		}

		void WarnOnce(const std::string& key, const std::string& message)
		{
			static std::unordered_set<std::string> warned;
			if (warned.insert(key).second)
				WLD_CORE_WARN("{0}", message);
		}

		bool AlwaysTrueTransitionCondition(const std::unordered_map<std::string, float>&)
		{
			return true;
		}

		const Asset::WModelAnimation* FindClip(const Asset::WModelData& model, const std::string& name)
		{
			for (const Asset::WModelAnimation& animation : model.Animations)
				if (animation.Name == name)
					return &animation;
			return nullptr;
		}

		void FillBindPose(const Asset::WModelData& model, AnimPose& outPose)
		{
			const size_t nodeCount = model.Nodes.size();
			outPose.Joints.resize(nodeCount);
			for (size_t i = 0; i < nodeCount; ++i)
			{
				outPose.Joints[i].Translation = model.Nodes[i].Translation;
				outPose.Joints[i].Rotation = SafeNormalize(model.Nodes[i].Rotation);
				outPose.Joints[i].Scale = model.Nodes[i].Scale;
			}
			outPose.RootMotionDelta = glm::vec3(0.0f);
			outPose.RootRotationDelta = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		}

		void ApplyClip(const Asset::WModelAnimation& clip, float time, AnimPose& pose)
		{
			const float duration = clip.Duration;
			const float sampleTime = (duration > 0.0f) ? std::clamp(time, 0.0f, duration) : 0.0f;
			for (const AnimationSample& sample : SampleAnimation(clip, sampleTime))
			{
				if (static_cast<size_t>(sample.Node) >= pose.Joints.size())
					continue;
				auto& joint = pose.Joints[sample.Node];
				switch (sample.Path)
				{
				case Asset::WModelIO::WModelAnimationPath::Translation:
					joint.Translation = glm::vec3(sample.Value);
					break;
				case Asset::WModelIO::WModelAnimationPath::Rotation:
					joint.Rotation = SafeNormalize(glm::quat(sample.Value.w, sample.Value.x, sample.Value.y, sample.Value.z));
					break;
				case Asset::WModelIO::WModelAnimationPath::Scale:
					joint.Scale = glm::vec3(sample.Value);
					break;
				}
			}
		}

		float ClipSampleTime(const Asset::WModelAnimation& clip, float time, bool loop)
		{
			const float duration = clip.Duration;
			if (!(duration > 0.0f))
				return 0.0f;
			if (loop)
			{
				float wrapped = std::fmod(time, duration);
				if (wrapped < 0.0f)
					wrapped += duration;
				return wrapped;
			}
			return std::clamp(time, 0.0f, duration);
		}

		struct SampleCache
		{
			struct Skeleton
			{
				Asset::WSkeletonData Data;
				std::chrono::steady_clock::time_point NextCheck {};
			};
			std::unordered_map<std::string, Asset::WAnimationClipData> Clips;
			std::unordered_map<std::string, Skeleton> Skeletons;
			std::filesystem::path AssetRoot, EngineRoot;
			uint64_t Revision = 0;
			uint64_t MountRevision = 0;
		};

		SampleCache& LocalSamples()
		{
			static thread_local SampleCache cache;
			return cache;
		}

		SampleCache& Samples()
		{
			auto& cache = LocalSamples();
			const uint64_t revision = AnimGraphSampling::s_Revision.load(std::memory_order_acquire);
			const uint64_t mounts = Vfs::Detail::MountRevision();
			const auto& assets = Paths::AssetRoot();
			const auto& engine = Paths::EngineContentRoot();
			if (cache.Revision != revision || cache.MountRevision != mounts ||
				cache.AssetRoot != assets || cache.EngineRoot != engine)
			{
				cache.Clips.clear();
				cache.Skeletons.clear();
				cache.AssetRoot = assets;
				cache.EngineRoot = engine;
				cache.Revision = revision;
				cache.MountRevision = mounts;
			}
			return cache;
		}

		const Asset::WAnimationClipData* ResolveClipAsset(const std::string& pathOrName)
		{
			if (pathOrName.empty())
				return nullptr;

			auto& clips = Samples().Clips;
			auto it = clips.find(pathOrName);
			if (it != clips.end())
				return &it->second;

			if (pathOrName.find(".wclip") != std::string::npos ||
				pathOrName.rfind("animation/", 0) == 0 ||
				pathOrName.rfind("engine/animation/", 0) == 0 ||
				pathOrName.rfind("Engine/content/animation/", 0) == 0)
			{
				Asset::WAnimationClipData data;
				if (Asset::WAnimationClipIO::ReadFile(pathOrName, data))
				{
					return &clips.emplace(pathOrName, std::move(data)).first->second;
				}
			}
			return nullptr;
		}

		void ApplySkeletonPoseToModel(const Asset::WModelData& model,
			const Asset::WSkeletonData& skeleton,
			const std::vector<JointTransform>& localTransforms,
			AnimPose& outPose)
		{
			const size_t nodeCount = model.Nodes.size();
			if (outPose.Joints.size() < nodeCount)
				outPose.Joints.resize(nodeCount);

			for (size_t j = 0; j < skeleton.Bones.size() && j < localTransforms.size(); ++j)
			{
				int32_t nodeIdx = -1;
				if (!model.Skins.empty())
				{
					const auto& skin = model.Skins[0];
					if (j < skin.JointNodes.size())
						nodeIdx = static_cast<int32_t>(skin.JointNodes[j]);
				}
				if (nodeIdx < 0)
				{
					for (size_t n = 0; n < nodeCount; ++n)
					{
						if (model.Nodes[n].Name == skeleton.Bones[j].NameStr)
						{
							nodeIdx = static_cast<int32_t>(n);
							break;
						}
					}
				}
				if (nodeIdx >= 0 && static_cast<size_t>(nodeIdx) < nodeCount)
				{
					outPose.Joints[nodeIdx] = localTransforms[j];
				}
			}
		}

		void SampleExternalClip(const Asset::WModelData& model, const Asset::WAnimationClipData& clip,
			float time, bool loop, AnimPose& pose)
		{
			const Asset::WSkeletonData* skeleton = nullptr;
			if (!clip.SkeletonPath.empty())
			{
				// Match the graph reload cadence. Always resolve through the asset
				// reader so a mounted package keeps precedence over a loose fallback.
				// ResolveClipAsset already checked the generation. Defer any
				// concurrent invalidation until this clip reference is no longer in use.
				auto& entry = LocalSamples().Skeletons[clip.SkeletonPath];
				const auto now = std::chrono::steady_clock::now();
				if (entry.Data.Bones.empty() || now >= entry.NextCheck)
				{
					Asset::WSkeletonData next;
					if (Asset::WSkeletonIO::ReadFile(clip.SkeletonPath, next) && !next.Bones.empty())
					{
						entry.Data = std::move(next);
						entry.NextCheck = now + std::chrono::milliseconds(250);
					}
					else
						entry = {};
				}
				if (!entry.Data.Bones.empty())
					skeleton = &entry.Data;
			}
			// An embedded fallback belongs to this model, never to the clip path.
			Asset::WSkeletonData fallback;
			if (!skeleton)
			{
				std::vector<Asset::WAnimationClipData> unused;
				Asset::WSkeletonIO::ExtractSkeletonAndClips(model, fallback, unused);
				skeleton = &fallback;
			}
			std::vector<JointTransform> localTransforms;
			Asset::WAnimationClipIO::SampleAnimationClip(clip, time, loop, *skeleton, localTransforms);
			ApplySkeletonPoseToModel(model, *skeleton, localTransforms, pose);
		}

		void SampleClipStep(const Asset::WModelData& model, const std::string& clipName,
			float time, bool loop, AnimPose& pose)
		{
			FillBindPose(model, pose);
			if (const Asset::WAnimationClipData* wclip = ResolveClipAsset(clipName))
			{
				SampleExternalClip(model, *wclip, time, loop, pose);
				return;
			}
			const Asset::WModelAnimation* clip = FindClip(model, clipName);
			if (!clip && !model.Animations.empty() && clipName.empty())
				clip = &model.Animations.front();
			if (!clip)
				return;
			ApplyClip(*clip, ClipSampleTime(*clip, time, loop), pose);
		}

		int32_t FindNodeIndex(const Asset::WModelData& model, const std::vector<std::string>& names)
		{
			for (const std::string& name : names)
			{
				for (size_t i = 0; i < model.Nodes.size(); ++i)
					if (model.Nodes[i].Name == name)
						return static_cast<int32_t>(i);
			}
			return -1;
		}

		int32_t RootNodeIndex(const Asset::WModelData& model)
		{
			if (model.Nodes.empty())
				return -1;
			int32_t index = FindNodeIndex(model, { "Root" });
			if (index < 0)
				index = FindNodeIndex(model, { "Hips" });
			return index >= 0 ? index : 0;
		}

		std::vector<glm::mat4> ComputeNodeWorld(const Asset::WModelData& model, const AnimPose& pose)
		{
			const size_t nodeCount = model.Nodes.size();
			std::vector<glm::mat4> world(nodeCount, glm::mat4(1.0f));
			if (nodeCount == 0)
				return world;
			const auto* pNodes = model.Nodes.data();
			const JointTransform* pJoints = pose.Joints.data();
			const size_t jointCount = pose.Joints.size();
			glm::mat4* pWorld = world.data();
			bool topoSorted = true;
			for (size_t i = 0; i < nodeCount; ++i)
			{
				const int32_t parent = pNodes[i].Parent;
				if (parent >= static_cast<int32_t>(i))
				{
					topoSorted = false;
					break;
				}
				const JointTransform& jt = (i < jointCount) ? pJoints[i] : JointTransform{};
				const glm::mat4 local = glm::translate(glm::mat4(1.0f), jt.Translation)
					* glm::mat4_cast(jt.Rotation)
					* glm::scale(glm::mat4(1.0f), jt.Scale);
				pWorld[i] = (parent >= 0) ? (pWorld[static_cast<size_t>(parent)] * local) : local;
			}
			if (!topoSorted)
			{
				static thread_local std::vector<uint8_t> state;
				static thread_local std::vector<size_t> stack;
				state.assign(nodeCount, 0u);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					if (state[i] == 2u)
						continue;
					stack.clear();
					size_t cur = i;
					while (cur < nodeCount && state[cur] == 0u)
					{
						state[cur] = 1u;
						stack.push_back(cur);
						const int32_t parent = pNodes[cur].Parent;
						if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != cur)
							cur = static_cast<size_t>(parent);
						else
							break;
					}
					for (size_t k = stack.size(); k > 0; --k)
					{
						const size_t idx = stack[k - 1];
						const int32_t parent = pNodes[idx].Parent;
						const JointTransform& jt = (idx < jointCount) ? pJoints[idx] : JointTransform{};
						const glm::mat4 local = glm::translate(glm::mat4(1.0f), jt.Translation)
							* glm::mat4_cast(jt.Rotation)
							* glm::scale(glm::mat4(1.0f), jt.Scale);
						const bool validParent = (parent >= 0 && static_cast<size_t>(parent) < nodeCount
							&& static_cast<size_t>(parent) != idx && state[static_cast<size_t>(parent)] == 2u);
						pWorld[idx] = validParent ? (pWorld[static_cast<size_t>(parent)] * local) : local;
						state[idx] = 2u;
					}
				}
			}
			return world;
		}

		std::string Trim(std::string_view value)
		{
			size_t begin = 0;
			size_t end = value.size();
			while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])))
				++begin;
			while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])))
				--end;
			return std::string(value.substr(begin, end - begin));
		}

		std::string LowerAscii(std::string value)
		{
			for (char& ch : value)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return value;
		}

		std::vector<std::string> SplitWhitespace(const std::string& value)
		{
			std::vector<std::string> tokens;
			std::istringstream stream(value);
			std::string token;
			while (stream >> token)
				tokens.push_back(token);
			return tokens;
		}

		std::string FormatFloat(float value)
		{
			if (!std::isfinite(value))
				value = 0.0f;
			if (value == 0.0f)
				return "0";
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(value));
			return buffer;
		}

		bool ParseFloat(const std::string& text, float& out)
		{
			if (text.empty())
				return false;
			char* end = nullptr;
			const float value = std::strtof(text.c_str(), &end);
			if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
				return false;
			out = value;
			return true;
		}

		bool ParseBool(const std::string& text, bool& out)
		{
			if (text == "true" || text == "1")
			{
				out = true;
				return true;
			}
			if (text == "false" || text == "0")
			{
				out = false;
				return true;
			}
			return false;
		}

		const char* KindToString(AnimStateKind kind)
		{
			switch (kind)
			{
			case AnimStateKind::BlendSpace1D: return "blend1d";
			case AnimStateKind::BlendSpace2D: return "blend2d";
			default: return "clip";
			}
		}

		bool KindFromString(const std::string& text, AnimStateKind& out)
		{
			if (text == "clip") { out = AnimStateKind::SingleClip; return true; }
			if (text == "blend1d") { out = AnimStateKind::BlendSpace1D; return true; }
			if (text == "blend2d") { out = AnimStateKind::BlendSpace2D; return true; }
			return false;
		}

		struct BuildTriangle
		{
			int A = 0;
			int B = 0;
			int C = 0;
		};

		double Cross2(const glm::dvec2& a, const glm::dvec2& b, const glm::dvec2& c)
		{
			return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
		}

		bool CircumcircleContains(const std::vector<glm::dvec2>& points, const BuildTriangle& tri, const glm::dvec2& p)
		{
			const glm::dvec2& a = points[static_cast<size_t>(tri.A)];
			const glm::dvec2& b = points[static_cast<size_t>(tri.B)];
			const glm::dvec2& c = points[static_cast<size_t>(tri.C)];
			const double d = 2.0 * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
			if (std::fabs(d) <= 1e-14)
				return false;
			const double a2 = a.x * a.x + a.y * a.y;
			const double b2 = b.x * b.x + b.y * b.y;
			const double c2 = c.x * c.x + c.y * c.y;
			const double ux = (a2 * (b.y - c.y) + b2 * (c.y - a.y) + c2 * (a.y - b.y)) / d;
			const double uy = (a2 * (c.x - b.x) + b2 * (a.x - c.x) + c2 * (b.x - a.x)) / d;
			const double dx = p.x - ux;
			const double dy = p.y - uy;
			const double radius2 = (a.x - ux) * (a.x - ux) + (a.y - uy) * (a.y - uy);
			return dx * dx + dy * dy <= radius2 + 1e-10;
		}

		struct BuildEdge
		{
			int A = 0;
			int B = 0;
		};

		bool SameEdge(const BuildEdge& lhs, const BuildEdge& rhs)
		{
			return (lhs.A == rhs.A && lhs.B == rhs.B) || (lhs.A == rhs.B && lhs.B == rhs.A);
		}

		glm::vec2 ClosestPointOnSegment(const glm::vec2& point, const glm::vec2& a, const glm::vec2& b)
		{
			const glm::vec2 delta = b - a;
			const float lengthSq = glm::dot(delta, delta);
			if (lengthSq <= 1e-12f)
				return a;
			const float t = std::clamp(glm::dot(point - a, delta) / lengthSq, 0.0f, 1.0f);
			return a + delta * t;
		}

		bool Barycentric(const glm::vec2& p, const glm::vec2& a, const glm::vec2& b, const glm::vec2& c,
			float& outU, float& outV, float& outW)
		{
			const glm::vec2 v0 = b - a;
			const glm::vec2 v1 = c - a;
			const glm::vec2 v2 = p - a;
			const float d00 = glm::dot(v0, v0);
			const float d01 = glm::dot(v0, v1);
			const float d11 = glm::dot(v1, v1);
			const float d20 = glm::dot(v2, v0);
			const float d21 = glm::dot(v2, v1);
			const float denom = d00 * d11 - d01 * d01;
			if (std::fabs(denom) <= 1e-16f)
				return false;
			outV = (d11 * d20 - d01 * d21) / denom;
			outW = (d00 * d21 - d01 * d20) / denom;
			outU = 1.0f - outV - outW;
			return std::isfinite(outU) && std::isfinite(outV) && std::isfinite(outW);
		}
	}

	glm::mat4 JointTransform::ToMatrix() const
	{
		glm::mat4 m = glm::translate(glm::mat4(1.0f), Translation);
		m *= glm::mat4_cast(Rotation);
		m = glm::scale(m, Scale);
		return m;
	}

	JointTransform JointTransform::Lerp(const JointTransform& a, const JointTransform& b, float factor)
	{
		JointTransform out;
		out.Translation = glm::mix(a.Translation, b.Translation, factor);
		out.Rotation = glm::slerp(a.Rotation, b.Rotation, factor);
		out.Scale = glm::mix(a.Scale, b.Scale, factor);
		return out;
	}

	AnimPose AnimPose::Blend(const AnimPose& a, const AnimPose& b, float factor)
	{
		AnimPose out;
		const size_t count = std::min(a.Joints.size(), b.Joints.size());
		out.Joints.resize(count);
		for (size_t i = 0; i < count; ++i)
			out.Joints[i] = JointTransform::Lerp(a.Joints[i], b.Joints[i], factor);
		out.RootMotionDelta = glm::mix(a.RootMotionDelta, b.RootMotionDelta, factor);
		out.RootRotationDelta = glm::slerp(a.RootRotationDelta, b.RootRotationDelta, factor);
		return out;
	}

	AnimPose AnimPose::LayeredBlend(const AnimPose& basePose, const AnimPose& layerPose,
		const std::vector<float>& boneMask, float weight)
	{
		AnimPose out = basePose;
		const size_t count = std::min(basePose.Joints.size(), layerPose.Joints.size());
		for (size_t i = 0; i < count; ++i)
		{
			const float mask = (i < boneMask.size()) ? boneMask[i] : 0.0f;
			const float finalWeight = std::clamp(mask * weight, 0.0f, 1.0f);
			if (finalWeight > 0.001f)
				out.Joints[i] = JointTransform::Lerp(basePose.Joints[i], layerPose.Joints[i], finalWeight);
		}
		return out;
	}

	AnimPose AnimPose::MakeAdditive(const AnimPose& targetPose, const AnimPose& referencePose)
	{
		AnimPose out;
		const size_t count = std::min(targetPose.Joints.size(), referencePose.Joints.size());
		out.Joints.resize(count);
		for (size_t i = 0; i < count; ++i)
		{
			const JointTransform& tgt = targetPose.Joints[i];
			const JointTransform& ref = referencePose.Joints[i];
			out.Joints[i].Translation = tgt.Translation - ref.Translation;
			const glm::quat refRot = SafeNormalize(ref.Rotation);
			const glm::quat tgtRot = SafeNormalize(tgt.Rotation);
			glm::quat deltaRot = SafeNormalize(glm::conjugate(refRot) * tgtRot);
			if (deltaRot.w < 0.0f) deltaRot = -deltaRot;
			out.Joints[i].Rotation = deltaRot;
			out.Joints[i].Scale = glm::vec3(
				std::fabs(ref.Scale.x) > 1e-5f ? (tgt.Scale.x / ref.Scale.x) : 1.0f,
				std::fabs(ref.Scale.y) > 1e-5f ? (tgt.Scale.y / ref.Scale.y) : 1.0f,
				std::fabs(ref.Scale.z) > 1e-5f ? (tgt.Scale.z / ref.Scale.z) : 1.0f);
		}
		return out;
	}

	AnimPose AnimPose::ApplyAdditive(const AnimPose& basePose, const AnimPose& additivePose,
		float weight, const std::vector<float>* boneMask)
	{
		AnimPose out = basePose;
		const size_t count = std::min(basePose.Joints.size(), additivePose.Joints.size());
		const glm::quat kIdentity(1.0f, 0.0f, 0.0f, 0.0f);
		for (size_t i = 0; i < count; ++i)
		{
			const float mask = (boneMask && i < boneMask->size()) ? (*boneMask)[i] : 1.0f;
			const float w = std::clamp(weight * mask, 0.0f, 1.0f);
			if (w <= 1e-5f)
				continue;
			const JointTransform& base = basePose.Joints[i];
			const JointTransform& add = additivePose.Joints[i];
			out.Joints[i].Translation = base.Translation + add.Translation * w;
			glm::quat addRot = SafeNormalize(add.Rotation);
			if (addRot.w < 0.0f) addRot = -addRot;
			const glm::quat scaledDelta = SafeNormalize(glm::slerp(kIdentity, addRot, w));
			out.Joints[i].Rotation = SafeNormalize(SafeNormalize(base.Rotation) * scaledDelta);
			out.Joints[i].Scale = base.Scale * glm::mix(glm::vec3(1.0f), add.Scale, w);
		}
		return out;
	}

	float PoseInertializer::EvaluateQuinticDecay(float x0, float v0, float duration, float t)
	{
		if (duration <= 1e-5f || t >= duration || std::fabs(x0) <= 1e-7f)
			return 0.0f;
		if (t <= 0.0f)
			return x0;
		// Bollo (GDC 2018 / UE5) C2-continuous zero-overshoot quintic decay
		float effT = duration;
		if (x0 > 0.0f && v0 < 0.0f)
		{
			// Moving toward zero: clamp effective duration so curve reaches 0 smoothly without overshooting negative
			effT = std::min(effT, -5.0f * x0 / v0);
		}
		if (t >= effT)
			return 0.0f;
		const float T = std::max(effT, 1e-5f);
		const float T2 = T * T;
		const float T3 = T2 * T;
		const float T4 = T3 * T;
		const float T5 = T4 * T;
		float a0 = (-8.0f * v0 * T - 20.0f * x0) / T2;
		if (x0 > 0.0f && a0 > 0.0f) a0 = 0.0f;
		if (x0 < 0.0f && a0 < 0.0f) a0 = 0.0f;
		const float A = -(a0 * T2 + 6.0f * v0 * T + 12.0f * x0) / (2.0f * T5);
		const float B = (3.0f * a0 * T2 + 16.0f * v0 * T + 30.0f * x0) / (2.0f * T4);
		const float C = -(3.0f * a0 * T2 + 12.0f * v0 * T + 20.0f * x0) / (2.0f * T3);
		const float t2 = t * t;
		const float t3 = t2 * t;
		const float t4 = t3 * t;
		const float t5 = t4 * t;
		return A * t5 + B * t4 + C * t3 + 0.5f * a0 * t2 + v0 * t + x0;
	}

	void PoseInertializer::Capture(const AnimPose& prevPose, const AnimPose& prevPrevPose, float prevDt,
		const AnimPose& targetPose, float duration)
	{
		Reset();
		const size_t count = std::min(prevPose.Joints.size(), targetPose.Joints.size());
		if (count == 0u || duration <= 1e-4f)
			return;
		const float invDt = (prevDt > 1e-4f) ? (1.0f / prevDt) : 0.0f;
		const bool hasPrevPrev = (prevPrevPose.Joints.size() == prevPose.Joints.size()) && (invDt > 0.0f);

		m_Offsets.resize(count);
		m_Duration = duration;
		m_Elapsed = 0.0f;
		m_Active = true;

		for (size_t i = 0; i < count; ++i)
		{
			JointOffset& off = m_Offsets[i];
			const JointTransform& tgt = targetPose.Joints[i];
			const JointTransform& p1 = prevPose.Joints[i];

			const glm::vec3 xVec = p1.Translation - tgt.Translation;
			const float xLen = glm::length(xVec);
			if (xLen > 1e-6f)
			{
				off.PosDir = xVec / xLen;
				off.PosX0 = xLen;
				if (hasPrevPrev)
				{
					const glm::vec3 xPrev = prevPrevPose.Joints[i].Translation - tgt.Translation;
					const float xPrevProj = glm::dot(xPrev, off.PosDir);
					off.PosV0 = std::min((xLen - xPrevProj) * invDt, 0.0f);
				}
				off.PosDuration = duration;
			}

			const glm::quat qTgt = SafeNormalize(tgt.Rotation);
			const glm::quat q1 = SafeNormalize(p1.Rotation);
			glm::quat qDiff = SafeNormalize(q1 * glm::conjugate(qTgt));
			if (qDiff.w < 0.0f) qDiff = -qDiff;
			const glm::vec3 qVec(qDiff.x, qDiff.y, qDiff.z);
			const float sinHalf = glm::length(qVec);
			if (sinHalf > 1e-6f)
			{
				off.RotAxis = qVec / sinHalf;
				off.RotAngle0 = 2.0f * std::atan2(sinHalf, std::clamp(qDiff.w, -1.0f, 1.0f));
				if (hasPrevPrev)
				{
					const glm::quat q0 = SafeNormalize(prevPrevPose.Joints[i].Rotation);
					glm::quat qPrevDiff = SafeNormalize(q0 * glm::conjugate(qTgt));
					if (qPrevDiff.w < 0.0f) qPrevDiff = -qPrevDiff;
					const float prevAngle = 2.0f * std::atan2(
						glm::dot(glm::vec3(qPrevDiff.x, qPrevDiff.y, qPrevDiff.z), off.RotAxis),
						std::clamp(qPrevDiff.w, -1.0f, 1.0f));
					off.RotVel0 = std::min((off.RotAngle0 - prevAngle) * invDt, 0.0f);
				}
				off.RotDuration = duration;
			}
			off.ScaleOffset = p1.Scale - tgt.Scale;
		}
	}

	void PoseInertializer::Apply(AnimPose& inOutTargetPose, float deltaSeconds)
	{
		if (!m_Active)
			return;
		m_Elapsed += std::max(0.0f, deltaSeconds);
		if (m_Elapsed >= m_Duration)
		{
			Reset();
			return;
		}
		const size_t count = std::min(inOutTargetPose.Joints.size(), m_Offsets.size());
		const float scaleDecay = EvaluateQuinticDecay(1.0f, 0.0f, m_Duration, m_Elapsed);
		for (size_t i = 0; i < count; ++i)
		{
			const JointOffset& off = m_Offsets[i];
			JointTransform& j = inOutTargetPose.Joints[i];
			if (off.PosX0 > 1e-6f)
			{
				const float x = EvaluateQuinticDecay(off.PosX0, off.PosV0, off.PosDuration, m_Elapsed);
				j.Translation += off.PosDir * x;
			}
			if (off.RotAngle0 > 1e-6f)
			{
				const float angle = EvaluateQuinticDecay(off.RotAngle0, off.RotVel0, off.RotDuration, m_Elapsed);
				const glm::quat deltaQ = glm::angleAxis(angle, off.RotAxis);
				j.Rotation = SafeNormalize(deltaQ * SafeNormalize(j.Rotation));
			}
			j.Scale += off.ScaleOffset * scaleDecay;
		}
	}

	void PoseInertializer::Reset()
	{
		m_Offsets.clear();
		m_Elapsed = 0.0f;
		m_Duration = 0.0f;
		m_Active = false;
	}

	bool TwoBoneIK::Solve(
		const glm::vec3& rootPos,
		const glm::vec3& midPos,
		const glm::vec3& endPos,
		const glm::vec3& targetPos,
		const glm::vec3& poleVector,
		glm::quat& outRootRot,
		glm::quat& outMidRot)
	{
		const float d1 = glm::distance(rootPos, midPos);
		const float d2 = glm::distance(midPos, endPos);
		if (d1 <= 0.001f || d2 <= 0.001f)
			return false;

		const float maxReach = d1 + d2 - 0.001f;
		const float targetDist = std::clamp(glm::distance(rootPos, targetPos), 0.001f, maxReach);

		const float cosAlpha = std::clamp((d1 * d1 + targetDist * targetDist - d2 * d2) / (2.0f * d1 * targetDist), -1.0f, 1.0f);
		const float cosBeta = std::clamp((d1 * d1 + d2 * d2 - targetDist * targetDist) / (2.0f * d1 * d2), -1.0f, 1.0f);

		const float angleAlpha = std::acos(cosAlpha);
		const float angleBeta = std::acos(cosBeta);

		const glm::vec3 toTarget = glm::normalize(targetPos - rootPos);
		glm::vec3 bendNormal = glm::cross(toTarget, glm::normalize(poleVector - rootPos));
		if (glm::length(bendNormal) < 0.001f)
			bendNormal = glm::vec3(0.0f, 0.0f, 1.0f);
		else
			bendNormal = glm::normalize(bendNormal);

		outRootRot = glm::angleAxis(angleAlpha, bendNormal);
		outMidRot = glm::angleAxis(kPi - angleBeta, bendNormal);
		return true;
	}

	void FootIK::SolveTerrainPlacement(
		const TerrainData& terrain,
		const glm::vec3& characterPos,
		const glm::vec3& characterForward,
		float footSpacing,
		float& outPelvisYOffset,
		float& outLeftFootYOffset,
		float& outRightFootYOffset,
		glm::vec3& outLeftNormal,
		glm::vec3& outRightNormal)
	{
		glm::vec3 forward = characterForward;
		if (glm::length(forward) < 1e-5f)
			forward = glm::vec3(0.0f, 0.0f, 1.0f);
		const glm::vec3 right = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), forward));

		const glm::vec3 leftFootPos = characterPos + right * (footSpacing * 0.5f);
		const glm::vec3 rightFootPos = characterPos - right * (footSpacing * 0.5f);

		const float leftH = terrain.SampleHeight(leftFootPos.x, leftFootPos.z);
		const float rightH = terrain.SampleHeight(rightFootPos.x, rightFootPos.z);

		outLeftNormal = terrain.SampleNormal(leftFootPos.x, leftFootPos.z);
		outRightNormal = terrain.SampleNormal(rightFootPos.x, rightFootPos.z);

		const float minH = std::min(leftH, rightH);
		outPelvisYOffset = std::min(0.0f, minH - characterPos.y);
		outLeftFootYOffset = leftH - (characterPos.y + outPelvisYOffset);
		outRightFootYOffset = rightH - (characterPos.y + outPelvisYOffset);
	}

	void BlendSpace1D::AddSample(float value, const std::string& clipName)
	{
		BlendSample1D sample;
		sample.Value = value;
		sample.ClipName = clipName;
		m_Samples.push_back(sample);
		std::sort(m_Samples.begin(), m_Samples.end(),
			[](const BlendSample1D& a, const BlendSample1D& b) { return a.Value < b.Value; });
	}

	void BlendSpace1D::Evaluate(float param, size_t& outIdx0, size_t& outIdx1, float& outFactor) const
	{
		if (m_Samples.empty())
		{
			outIdx0 = outIdx1 = 0;
			outFactor = 0.0f;
			return;
		}
		if (!std::isfinite(param))
			param = m_Samples.front().Value;
		if (m_Samples.size() == 1 || param <= m_Samples.front().Value)
		{
			outIdx0 = outIdx1 = 0;
			outFactor = 0.0f;
			return;
		}
		if (param >= m_Samples.back().Value)
		{
			outIdx0 = outIdx1 = m_Samples.size() - 1;
			outFactor = 0.0f;
			return;
		}
		for (size_t i = 0; i + 1 < m_Samples.size(); ++i)
		{
			if (param >= m_Samples[i].Value && param <= m_Samples[i + 1].Value)
			{
				outIdx0 = i;
				outIdx1 = i + 1;
				const float range = m_Samples[i + 1].Value - m_Samples[i].Value;
				outFactor = (range > 1e-4f) ? ((param - m_Samples[i].Value) / range) : 0.0f;
				return;
			}
		}
		outIdx0 = outIdx1 = 0;
		outFactor = 0.0f;
	}

	void BlendSpace2D::AddSample(const glm::vec2& point, const std::string& clipName)
	{
		BlendSample2D sample;
		sample.Point = point;
		sample.ClipName = clipName;
		m_Samples.push_back(sample);
		m_TrianglesDirty = true;
	}

	const std::vector<BlendTriangle2D>& BlendSpace2D::GetTriangles() const
	{
		if (m_TrianglesDirty)
			RebuildTriangulation();
		return m_Triangles;
	}

	void BlendSpace2D::RebuildTriangulation() const
	{
		m_Triangles.clear();
		m_TrianglesDirty = false;

		const size_t count = m_Samples.size();
		if (count < 3)
			return;

		std::vector<size_t> unique;
		unique.reserve(count);
		for (size_t i = 0; i < count; ++i)
		{
			bool duplicate = false;
			for (size_t j : unique)
			{
				const glm::vec2 d = m_Samples[i].Point - m_Samples[j].Point;
				if (glm::dot(d, d) <= 1e-12f)
				{
					duplicate = true;
					break;
				}
			}
			if (!duplicate)
				unique.push_back(i);
		}
		if (unique.size() < 3)
			return;

		glm::vec2 minPoint = m_Samples[unique[0]].Point;
		glm::vec2 maxPoint = minPoint;
		for (size_t i : unique)
		{
			minPoint = glm::min(minPoint, m_Samples[i].Point);
			maxPoint = glm::max(maxPoint, m_Samples[i].Point);
		}

		bool collinear = true;
		for (size_t k = 2; k < unique.size(); ++k)
		{
			const glm::vec2 a = m_Samples[unique[0]].Point;
			const glm::vec2 b = m_Samples[unique[1]].Point;
			const glm::vec2 c = m_Samples[unique[k]].Point;
			const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
			if (std::fabs(area) > 1e-8f)
			{
				collinear = false;
				break;
			}
		}
		if (collinear)
			return;

		std::vector<glm::dvec2> points;
		points.reserve(unique.size() + 3);
		for (size_t i : unique)
			points.emplace_back(static_cast<double>(m_Samples[i].Point.x), static_cast<double>(m_Samples[i].Point.y));

		const double extent = static_cast<double>(std::max(maxPoint.x - minPoint.x, maxPoint.y - minPoint.y));
		const double radius = std::max(1.0, extent * 10.0);
		const glm::dvec2 center(static_cast<double>(minPoint.x + maxPoint.x) * 0.5,
			static_cast<double>(minPoint.y + maxPoint.y) * 0.5);
		const int baseCount = static_cast<int>(points.size());
		points.push_back(center + glm::dvec2(0.0, radius * 3.0));
		points.push_back(center + glm::dvec2(-radius * 2.6, -radius * 1.5));
		points.push_back(center + glm::dvec2(radius * 2.6, -radius * 1.5));

		std::vector<BuildTriangle> triangles;
		triangles.push_back({ baseCount, baseCount + 1, baseCount + 2 });

		for (int index = 0; index < baseCount; ++index)
		{
			const glm::dvec2& point = points[static_cast<size_t>(index)];
			std::vector<BuildTriangle> kept;
			std::vector<BuildEdge> boundary;
			kept.reserve(triangles.size());
			for (const BuildTriangle& tri : triangles)
			{
				if (CircumcircleContains(points, tri, point))
				{
					boundary.push_back({ tri.A, tri.B });
					boundary.push_back({ tri.B, tri.C });
					boundary.push_back({ tri.C, tri.A });
				}
				else
				{
					kept.push_back(tri);
				}
			}

			std::vector<BuildEdge> hullEdges;
			hullEdges.reserve(boundary.size());
			std::vector<bool> consumed(boundary.size(), false);
			for (size_t i = 0; i < boundary.size(); ++i)
			{
				if (consumed[i])
					continue;
				bool shared = false;
				for (size_t j = i + 1; j < boundary.size(); ++j)
				{
					if (!consumed[j] && SameEdge(boundary[i], boundary[j]))
					{
						consumed[i] = true;
						consumed[j] = true;
						shared = true;
						break;
					}
				}
				if (!shared)
					hullEdges.push_back(boundary[i]);
			}

			for (const BuildEdge& edge : hullEdges)
			{
				const glm::dvec2& a = points[static_cast<size_t>(edge.A)];
				const glm::dvec2& b = points[static_cast<size_t>(edge.B)];
				if (std::fabs(Cross2(a, b, point)) <= 1e-14)
					continue;
				kept.push_back({ edge.A, edge.B, index });
			}
			triangles.swap(kept);
		}

		std::set<std::tuple<int, int, int>> dedupe;
		for (const BuildTriangle& tri : triangles)
		{
			if (tri.A >= baseCount || tri.B >= baseCount || tri.C >= baseCount)
				continue;
			int a = tri.A;
			int b = tri.B;
			int c = tri.C;
			if (a > b) std::swap(a, b);
			if (b > c) std::swap(b, c);
			if (a > b) std::swap(a, b);

			const glm::dvec2& pa = points[static_cast<size_t>(tri.A)];
			const glm::dvec2& pb = points[static_cast<size_t>(tri.B)];
			const glm::dvec2& pc = points[static_cast<size_t>(tri.C)];
			if (std::fabs(Cross2(pa, pb, pc)) <= 1e-12)
				continue;
			if (!dedupe.insert({ a, b, c }).second)
				continue;
			m_Triangles.push_back({ static_cast<uint32_t>(unique[static_cast<size_t>(tri.A)]),
				static_cast<uint32_t>(unique[static_cast<size_t>(tri.B)]),
				static_cast<uint32_t>(unique[static_cast<size_t>(tri.C)]) });
		}
	}

	void BlendSpace2D::Evaluate(const glm::vec2& param, std::vector<std::pair<size_t, float>>& outWeights) const
	{
		outWeights.clear();
		if (m_Samples.empty())
			return;
		if (m_Samples.size() == 1)
		{
			outWeights.push_back({ 0, 1.0f });
			return;
		}

		glm::vec2 query = param;
		if (!std::isfinite(query.x) || !std::isfinite(query.y))
			query = m_Samples.front().Point;

		if (m_TrianglesDirty)
			RebuildTriangulation();

		const auto pushNormalized = [&](std::vector<std::pair<size_t, float>>& weights)
		{
			float sum = 0.0f;
			for (auto& entry : weights)
			{
				if (!std::isfinite(entry.second) || entry.second < 0.0f)
					entry.second = 0.0f;
				sum += entry.second;
			}
			if (sum <= 1e-8f || !std::isfinite(sum))
			{
				weights.clear();
				size_t nearest = 0;
				float best = std::numeric_limits<float>::max();
				for (size_t i = 0; i < m_Samples.size(); ++i)
				{
					const float d = glm::distance(query, m_Samples[i].Point);
					if (d < best)
					{
						best = d;
						nearest = i;
					}
				}
				weights.push_back({ nearest, 1.0f });
				return;
			}
			for (auto& entry : weights)
				entry.second /= sum;
			weights.erase(std::remove_if(weights.begin(), weights.end(),
				[](const std::pair<size_t, float>& entry) { return entry.second <= 1e-6f; }), weights.end());
		};

		if (m_Triangles.empty())
		{
			size_t nearestEdgeA = 0;
			size_t nearestEdgeB = 1;
			float bestDistance = std::numeric_limits<float>::max();
			glm::vec2 bestPoint = m_Samples[0].Point;
			bool found = false;
			for (size_t i = 0; i < m_Samples.size(); ++i)
			{
				for (size_t j = i + 1; j < m_Samples.size(); ++j)
				{
					const glm::vec2 a = m_Samples[i].Point;
					const glm::vec2 b = m_Samples[j].Point;
					const glm::vec2 q = ClosestPointOnSegment(query, a, b);
					const float d = glm::distance(query, q);
					if (d < bestDistance)
					{
						bestDistance = d;
						nearestEdgeA = i;
						nearestEdgeB = j;
						bestPoint = q;
						found = true;
					}
				}
			}
			if (!found)
			{
				outWeights.push_back({ 0, 1.0f });
				return;
			}
			const glm::vec2 a = m_Samples[nearestEdgeA].Point;
			const glm::vec2 b = m_Samples[nearestEdgeB].Point;
			const glm::vec2 delta = b - a;
			const float lengthSq = glm::dot(delta, delta);
			const float t = (lengthSq > 1e-12f) ? std::clamp(glm::dot(bestPoint - a, delta) / lengthSq, 0.0f, 1.0f) : 0.0f;
			outWeights.push_back({ nearestEdgeA, 1.0f - t });
			outWeights.push_back({ nearestEdgeB, t });
			pushNormalized(outWeights);
			return;
		}

		for (const BlendTriangle2D& tri : m_Triangles)
		{
			const glm::vec2& a = m_Samples[tri.A].Point;
			const glm::vec2& b = m_Samples[tri.B].Point;
			const glm::vec2& c = m_Samples[tri.C].Point;
			float u = 0.0f, v = 0.0f, w = 0.0f;
			if (!Barycentric(query, a, b, c, u, v, w))
				continue;
			if (u >= -1e-5f && v >= -1e-5f && w >= -1e-5f)
			{
				outWeights.push_back({ tri.A, std::max(0.0f, u) });
				outWeights.push_back({ tri.B, std::max(0.0f, v) });
				outWeights.push_back({ tri.C, std::max(0.0f, w) });
				pushNormalized(outWeights);
				return;
			}
		}

		float bestDistance = std::numeric_limits<float>::max();
		size_t bestEdgeA = 0;
		size_t bestEdgeB = 0;
		glm::vec2 bestPoint = query;
		for (const BlendTriangle2D& tri : m_Triangles)
		{
			const uint32_t indices[3][2] = { { tri.A, tri.B }, { tri.B, tri.C }, { tri.C, tri.A } };
			for (const auto& edge : indices)
			{
				const glm::vec2& a = m_Samples[edge[0]].Point;
				const glm::vec2& b = m_Samples[edge[1]].Point;
				const glm::vec2 q = ClosestPointOnSegment(query, a, b);
				const float d = glm::distance(query, q);
				if (d < bestDistance)
				{
					bestDistance = d;
					bestEdgeA = edge[0];
					bestEdgeB = edge[1];
					bestPoint = q;
				}
			}
		}

		const glm::vec2 a = m_Samples[bestEdgeA].Point;
		const glm::vec2 b = m_Samples[bestEdgeB].Point;
		const glm::vec2 delta = b - a;
		const float lengthSq = glm::dot(delta, delta);
		const float t = (lengthSq > 1e-12f) ? std::clamp(glm::dot(bestPoint - a, delta) / lengthSq, 0.0f, 1.0f) : 0.0f;
		outWeights.push_back({ bestEdgeA, 1.0f - t });
		outWeights.push_back({ bestEdgeB, t });
		pushNormalized(outWeights);
	}

	AnimGraph::AnimGraph() = default;

	void AnimGraph::Clear()
	{
		m_States.clear();
		m_CurrentStateName.clear();
		m_InitialStateName.clear();
		m_TransitionTargetState.clear();
		m_StateTime = 0.0f;
		m_TransitionTargetTime = 0.0f;
		m_TransitionProgress = 0.0f;
		m_InTransition = false;
		m_Layers.clear();
		m_ModelHint.clear();
		m_GraphName.clear();
		m_Skeleton = AssetRef{};
		m_SkeletonPath.clear();
		m_RootMotionMode = RootMotionMode::Planar;
		m_TotalCycleDisplacement = glm::vec3(0.0f);
		m_LoopWrappedThisFrame = false;
		m_ParameterDefaults.clear();
		m_ParameterDefinitions.clear();
		m_Parameters.clear();
		m_LastRootPos = glm::vec3(0.0f);
		m_LastRootRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		m_HaveRootSample = false;
	}

	void AnimGraph::EnsureTransitionConditions()
	{
		for (auto& entry : m_States)
		{
			for (AnimTransition& transition : entry.second.Transitions)
			{
				const std::string expression = Trim(transition.ConditionExpression);
				if (expression.empty())
				{
					if (!transition.Condition)
						transition.Condition = AlwaysTrueTransitionCondition;
					continue;
				}
				if (transition.Condition)
					continue;
				std::string error;
				transition.Condition = AnimGraphCondition::Parse(expression, &error);
				if (!transition.Condition)
				{
					WarnOnce("animgraph-condition:" + expression,
						"AnimGraph : '" + expression + "' — " + error);
				}
			}
		}
	}

	void AnimGraph::AddState(const AnimState& state)
	{
		m_States[state.Name] = state;
		if (m_CurrentStateName.empty())
			m_CurrentStateName = state.Name;
		if (m_InitialStateName.empty())
			m_InitialStateName = state.Name;
		EnsureTransitionConditions();
	}

	void AnimGraph::SetInitialState(const std::string& stateName)
	{
		m_InitialStateName = stateName;
		m_CurrentStateName = stateName;
		m_StateTime = 0.0f;
		m_TransitionTargetTime = 0.0f;
		m_TransitionProgress = 0.0f;
		m_InTransition = false;
		m_TransitionTargetState.clear();
		m_HaveRootSample = false;
	}

	const AnimState* AnimGraph::FindState(const std::string& name) const
	{
		const auto it = m_States.find(name);
		return it == m_States.end() ? nullptr : &it->second;
	}

	bool AnimGraph::RemoveState(const std::string& name)
	{
		const bool erased = m_States.erase(name) > 0;
		if (erased && m_CurrentStateName == name)
		{
			m_CurrentStateName.clear();
			m_InTransition = false;
			m_TransitionTargetState.clear();
		}
		if (erased && m_TransitionTargetState == name)
		{
			m_InTransition = false;
			m_TransitionTargetState.clear();
		}
		return erased;
	}

	void AnimGraph::SetFloat(const std::string& name, float value)
	{
		m_Parameters[name] = std::isfinite(value) ? value : 0.0f;
	}

	float AnimGraph::GetFloat(const std::string& name, float fallback) const
	{
		const auto it = m_Parameters.find(name);
		return (it != m_Parameters.end()) ? it->second : fallback;
	}

	void AnimGraph::SetBool(const std::string& name, bool value)
	{
		m_Parameters[name] = value ? 1.0f : 0.0f;
	}

	bool AnimGraph::GetBool(const std::string& name, bool fallback) const
	{
		const auto it = m_Parameters.find(name);
		return (it != m_Parameters.end()) ? (it->second > 0.5f) : fallback;
	}

	void AnimGraph::SetParameterDefault(const std::string& name, float value)
	{
		const std::string trimmed = Trim(name);
		if (trimmed.empty())
			return;

		AnimParameterDefinition definition;
		const auto it = m_ParameterDefinitions.find(trimmed);
		if (it != m_ParameterDefinitions.end())
		{
			definition = it->second;
		}
		else
		{
			definition.Name = trimmed;
			definition.Type = AnimParameterType::Float;
			definition.MinValue = 0.0f;
			definition.MaxValue = 1.0f;
		}
		definition.DefaultValue = value;
		SetParameterDefinition(definition);
	}

	void AnimGraph::SetParameterDefinition(const AnimParameterDefinition& definition)
	{
		const std::string name = Trim(definition.Name);
		if (name.empty())
			return;

		AnimParameterDefinition normalized = definition;
		normalized.Name = name;
		normalized.Unit = Trim(normalized.Unit);
		if (normalized.Type != AnimParameterType::Bool)
			normalized.Type = AnimParameterType::Float;

		if (normalized.Type == AnimParameterType::Bool)
		{
			normalized.DefaultValue = (std::isfinite(normalized.DefaultValue) && normalized.DefaultValue > 0.5f) ? 1.0f : 0.0f;
			normalized.MinValue = 0.0f;
			normalized.MaxValue = 1.0f;
			normalized.Unit.clear();
		}
		else
		{
			if (!std::isfinite(normalized.MinValue) || !std::isfinite(normalized.MaxValue))
			{
				normalized.MinValue = 0.0f;
				normalized.MaxValue = 1.0f;
			}
			else if (normalized.MinValue > normalized.MaxValue)
			{
				std::swap(normalized.MinValue, normalized.MaxValue);
			}
			if (!std::isfinite(normalized.DefaultValue))
				normalized.DefaultValue = 0.0f;
			normalized.DefaultValue = std::clamp(normalized.DefaultValue, normalized.MinValue, normalized.MaxValue);
		}

		m_ParameterDefinitions[name] = normalized;
		m_ParameterDefaults[name] = normalized.DefaultValue;
		m_Parameters[name] = normalized.DefaultValue;
	}

	bool AnimGraph::RemoveParameterDefinition(const std::string& name)
	{
		const std::string trimmed = Trim(name);
		if (trimmed.empty())
			return false;

		const bool removed = m_ParameterDefinitions.erase(trimmed) > 0;
		m_ParameterDefaults.erase(trimmed);
		m_Parameters.erase(trimmed);
		return removed;
	}

	const AnimGraph::AnimParameterDefinition* AnimGraph::FindParameterDefinition(const std::string& name) const
	{
		const std::string trimmed = Trim(name);
		const auto it = m_ParameterDefinitions.find(trimmed);
		return it == m_ParameterDefinitions.end() ? nullptr : &it->second;
	}

	AnimGraph::AnimParameterType AnimGraph::GetParameterType(const std::string& name,
		AnimParameterType fallback) const
	{
		const AnimParameterDefinition* definition = FindParameterDefinition(name);
		return definition ? definition->Type : fallback;
	}

	void AnimGraph::Update(float deltaSeconds)
	{
		if (m_CurrentStateName.empty())
			return;
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
			deltaSeconds = 0.0f;

		EnsureTransitionConditions();

		const auto itState = m_States.find(m_CurrentStateName);
		if (itState == m_States.end())
			return;

		m_LastDeltaSeconds = deltaSeconds;
		const float prevTime = m_StateTime;
		m_StateTime += deltaSeconds * itState->second.Speed;
		m_LoopWrappedThisFrame = false;

		auto collectClipEvents = [&](const Asset::WAnimationClipData* wclip, float t0, float t1, bool loop)
		{
			if (!wclip || wclip->Duration <= 1e-4f || deltaSeconds <= 0.0f) return;
			const float wt0 = loop ? std::fmod(std::max(0.0f, t0), wclip->Duration) : std::clamp(t0, 0.0f, wclip->Duration);
			const float wt1 = loop ? std::fmod(std::max(0.0f, t1), wclip->Duration) : std::clamp(t1, 0.0f, wclip->Duration);
			const uint32_t frameIdx = static_cast<uint32_t>(std::max(0.0f, wt1 * std::max(1.0f, wclip->SampleRate)));
			std::vector<const Asset::AnimationEvent*> evs;
			Asset::WAnimationClipIO::CollectTriggeredEvents(*wclip, wt0, wt1, loop, evs);
			for (const Asset::AnimationEvent* ev : evs)
				if (!ev->NameStr.empty()) m_PendingEvents.emplace_back(ev->NameStr, frameIdx);
			std::vector<Asset::TriggeredNotifyState> nss;
			Asset::WAnimationClipIO::CollectActiveNotifyStates(*wclip, wt0, wt1, loop, nss);
			for (const auto& ns : nss)
			{
				if (!ns.State || ns.State->NameStr.empty()) continue;
				const char* suf = (ns.Phase == Asset::NotifyStatePhase::Begin) ? ":begin"
					: ((ns.Phase == Asset::NotifyStatePhase::End) ? ":end" : ":tick");
				m_PendingEvents.emplace_back(ns.State->NameStr + suf, frameIdx);
			}
		};

		const AnimState& curState = itState->second;
		float curClipDuration = 0.0f;
		if (curState.Kind == AnimStateKind::SingleClip)
		{
			if (const Asset::WAnimationClipData* wclip = ResolveClipAsset(curState.ClipName))
			{
				curClipDuration = wclip->Duration;
				if (wclip->Duration > 1e-4f && std::floor(m_StateTime / wclip->Duration) > std::floor(prevTime / wclip->Duration))
					m_LoopWrappedThisFrame = true;
				if (wclip->RootTranslation.size() >= 2)
					m_TotalCycleDisplacement = wclip->RootTranslation.back().Value - wclip->RootTranslation.front().Value;
				collectClipEvents(wclip, prevTime, m_StateTime, curState.Loop);
			}
		}
		if (!curState.SyncGroup.empty() && curClipDuration > 1e-4f)
		{
			float phase = std::fmod(m_StateTime, curClipDuration) / curClipDuration;
			if (phase < 0.0f) phase += 1.0f;
			m_SyncGroupPhases[curState.SyncGroup] = phase;
		}

		if (m_MontageActive)
		{
			const float prevM = m_MontageTime;
			m_MontageTime += deltaSeconds * std::max(0.0f, m_Montage.PlayRate);
			if (const Asset::WAnimationClipData* mClip = ResolveClipAsset(m_Montage.ClipName))
			{
				if (m_MontageDuration <= 1e-4f) m_MontageDuration = mClip->Duration;
				collectClipEvents(mClip, prevM, m_MontageTime, false);
			}
			if (m_MontageStopping)
			{
				m_MontageStopElapsed += deltaSeconds;
				if (m_MontageStopElapsed >= m_MontageStopDuration)
				{
					m_MontageActive = false;
					m_MontageStopping = false;
				}
			}
			else if (m_MontageDuration > 1e-4f && m_MontageTime >= m_MontageDuration)
			{
				m_MontageActive = false;
			}
		}

		if (m_InTransition)
		{
			m_TransitionElapsed += deltaSeconds;
			const auto itTarget = m_States.find(m_TransitionTargetState);
			const float targetSpeed = (itTarget != m_States.end()) ? itTarget->second.Speed : 1.0f;
			m_TransitionTargetTime += deltaSeconds * targetSpeed;
			m_TransitionProgress = std::clamp(m_TransitionElapsed / std::max(m_TransitionDuration, 0.001f), 0.0f, 1.0f);
			if (m_TransitionProgress >= 1.0f)
			{
				m_CurrentStateName = m_TransitionTargetState;
				m_StateTime = m_TransitionTargetTime;
				m_InTransition = false;
				m_TransitionProgress = 0.0f;
				m_TransitionElapsed = 0.0f;
				m_TransitionTargetState.clear();
			}
		}
		else
		{
			for (const AnimTransition& transition : itState->second.Transitions)
			{
				if (!transition.Condition || !transition.Condition(m_Parameters))
					continue;
				if (transition.TargetState.empty() || m_States.find(transition.TargetState) == m_States.end())
					continue;
				const auto itTarget = m_States.find(transition.TargetState);
				const AnimState& targetState = itTarget->second;
				const float targetSpeed = targetState.Speed;

				float syncedStartTime = deltaSeconds * targetSpeed;
				if (!targetState.SyncGroup.empty())
				{
					const auto phIt = m_SyncGroupPhases.find(targetState.SyncGroup);
					if (phIt != m_SyncGroupPhases.end() && targetState.Kind == AnimStateKind::SingleClip)
					{
						if (const Asset::WAnimationClipData* twc = ResolveClipAsset(targetState.ClipName); twc && twc->Duration > 1e-4f)
							syncedStartTime = phIt->second * twc->Duration + deltaSeconds * targetSpeed;
					}
				}

				if (transition.UseInertialization)
				{
					m_CurrentStateName = transition.TargetState;
					m_StateTime = syncedStartTime;
					m_InTransition = false;
					m_TransitionProgress = 0.0f;
					m_PendingInertialCapture = true;
					m_PendingInertialDuration = std::max(transition.Duration, 0.01f);
				}
				else
				{
					m_InTransition = true;
					m_TransitionTargetState = transition.TargetState;
					m_TransitionDuration = std::max(transition.Duration, 0.001f);
					m_TransitionElapsed = deltaSeconds;
					m_TransitionTargetTime = syncedStartTime;
					m_TransitionProgress = std::clamp(m_TransitionElapsed / m_TransitionDuration, 0.0f, 1.0f);
				}
				break;
			}
		}
	}
	void AnimGraph::SampleStatePose(const AnimState& state, float time, const Asset::WModelData& model, AnimPose& outPose) const
	{
		FillBindPose(model, outPose);

		const bool hasBlend1D = state.Blend1D.GetSampleCount() > 0;
		const bool hasBlend2D = state.Blend2D.GetSampleCount() > 0;
		if (state.Kind == AnimStateKind::SingleClip || (!hasBlend1D && !hasBlend2D))
		{
			SampleClipStep(model, state.ClipName, time, state.Loop, outPose);
			return;
		}

		std::vector<std::pair<size_t, float>> weights;
		if (state.Kind == AnimStateKind::BlendSpace1D)
		{
			size_t idx0 = 0;
			size_t idx1 = 0;
			float factor = 0.0f;
			state.Blend1D.Evaluate(GetFloat(state.ParameterX, 0.0f), idx0, idx1, factor);
			const auto& samples = state.Blend1D.GetSamples();
			if (samples.empty())
				return;
			if (idx0 >= samples.size())
				idx0 = samples.size() - 1;
			if (idx1 >= samples.size())
				idx1 = samples.size() - 1;
			weights.push_back({ idx0, 1.0f - factor });
			if (idx1 != idx0 && factor > 1e-6f)
				weights.push_back({ idx1, factor });
		}
		else
		{
			state.Blend2D.Evaluate(glm::vec2(GetFloat(state.ParameterX, 0.0f), GetFloat(state.ParameterY, 0.0f)), weights);
		}

		if (weights.empty())
			return;

		float weightedDuration = 0.0f;
		float activeWeightSum = 0.0f;
		for (const auto& entry : weights)
		{
			const size_t sampleIndex = entry.first;
			const float weight = entry.second;
			if (!(weight > 1e-6f))
				continue;
			const std::string* clipName = nullptr;
			if (state.Kind == AnimStateKind::BlendSpace1D)
			{
				const auto& samples = state.Blend1D.GetSamples();
				if (sampleIndex < samples.size())
					clipName = &samples[sampleIndex].ClipName;
			}
			else
			{
				const auto& samples = state.Blend2D.GetSamples();
				if (sampleIndex < samples.size())
					clipName = &samples[sampleIndex].ClipName;
			}
			if (!clipName)
				continue;

			float dur = 0.0f;
			if (const Asset::WAnimationClipData* wclip = ResolveClipAsset(*clipName))
				dur = wclip->Duration;
			else if (const Asset::WModelAnimation* clip = FindClip(model, *clipName))
				dur = clip->Duration;

			if (dur > 1e-4f)
			{
				weightedDuration += dur * weight;
				activeWeightSum += weight;
			}
		}

		if (activeWeightSum > 1e-6f)
			weightedDuration /= activeWeightSum;
		else
			weightedDuration = 1.0f;

		float normalizedPhase = 0.0f;
		if (weightedDuration > 1e-4f)
		{
			normalizedPhase = std::fmod(time / weightedDuration, 1.0f);
			if (normalizedPhase < 0.0f)
				normalizedPhase += 1.0f;
		}

		const size_t nodeCount = model.Nodes.size();
		std::vector<JointTransform> accumulator(nodeCount);
		for (JointTransform& joint : accumulator)
		{
			joint.Translation = glm::vec3(0.0f);
			joint.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			joint.Scale = glm::vec3(0.0f);
		}
		float totalWeight = 0.0f;
		bool first = true;

		for (const auto& entry : weights)
		{
			const size_t sampleIndex = entry.first;
			const float weight = entry.second;
			if (!(weight > 1e-6f))
				continue;
			const std::string* clipName = nullptr;
			if (state.Kind == AnimStateKind::BlendSpace1D)
			{
				const auto& samples = state.Blend1D.GetSamples();
				if (sampleIndex < samples.size())
					clipName = &samples[sampleIndex].ClipName;
			}
			else
			{
				const auto& samples = state.Blend2D.GetSamples();
				if (sampleIndex < samples.size())
					clipName = &samples[sampleIndex].ClipName;
			}
			if (!clipName)
				continue;

			AnimPose samplePose;
			FillBindPose(model, samplePose);

			if (const Asset::WAnimationClipData* wclip = ResolveClipAsset(*clipName))
			{
				const float sampleTime = normalizedPhase * wclip->Duration;
				SampleExternalClip(model, *wclip, sampleTime, state.Loop, samplePose);
			}
			else if (const Asset::WModelAnimation* clip = FindClip(model, *clipName))
			{
				const float sampleTime = (clip->Duration > 1e-4f) ? (normalizedPhase * clip->Duration) : time;
				ApplyClip(*clip, ClipSampleTime(*clip, sampleTime, state.Loop), samplePose);
			}
			else
			{
				WarnOnce("animgraph-clip:" + *clipName, "AnimGraph '" + *clipName + "'");
				continue;
			}

			const float denom = totalWeight + weight;
			const float blendFactor = denom > 1e-8f ? weight / denom : 0.0f;
			for (size_t i = 0; i < nodeCount; ++i)
			{
				accumulator[i].Translation += samplePose.Joints[i].Translation * weight;
				accumulator[i].Scale += samplePose.Joints[i].Scale * weight;
				accumulator[i].Rotation = first
					? samplePose.Joints[i].Rotation
					: SafeNormalize(glm::slerp(accumulator[i].Rotation, samplePose.Joints[i].Rotation, blendFactor));
			}
			first = false;
			totalWeight += weight;
		}

		if (totalWeight <= 1e-6f)
			return;

		for (size_t i = 0; i < nodeCount; ++i)
		{
			outPose.Joints[i].Translation = accumulator[i].Translation / totalWeight;
			outPose.Joints[i].Scale = accumulator[i].Scale / totalWeight;
			outPose.Joints[i].Rotation = SafeNormalize(accumulator[i].Rotation);
		}
	}

	bool AnimGraph::EvaluatePose(const Asset::WModelData& model, AnimPose& outPose)
	{
		outPose.Joints.clear();
		outPose.RootMotionDelta = glm::vec3(0.0f);
		outPose.RootRotationDelta = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		if (m_CurrentStateName.empty() || model.Nodes.empty())
			return false;
		const AnimState* state = FindState(m_CurrentStateName);
		if (!state)
			return false;

		AnimPose basePose;
		SampleStatePose(*state, m_StateTime, model, basePose);

		AnimPose finalPose = basePose;
		if (m_PendingInertialCapture)
		{
			m_PendingInertialCapture = false;
			if (m_HasPrevEvaluatedPose)
				m_Inertializer.Capture(m_PrevEvaluatedPose, m_PrevPrevEvaluatedPose,
					m_LastDeltaSeconds, finalPose, m_PendingInertialDuration);
		}
		if (m_Inertializer.IsActive())
		{
			m_Inertializer.Apply(finalPose, m_LastDeltaSeconds);
		}
		else if (m_InTransition)
		{
			if (const AnimState* target = FindState(m_TransitionTargetState))
			{
				AnimPose targetPose;
				SampleStatePose(*target, m_TransitionTargetTime, model, targetPose);
				const float smoothT = SmoothStep(0.0f, 1.0f, m_TransitionProgress);
				finalPose = AnimPose::Blend(basePose, targetPose, smoothT);
			}
		}

		auto buildMask = [&](const std::vector<BoneMaskEntry>& entries, bool recursive, size_t jointCount)
		{
			std::vector<float> mask(jointCount, entries.empty() ? 1.0f : 0.0f);
			for (const BoneMaskEntry& entry : entries)
			{
				const int32_t index = FindNodeIndex(model, { entry.BoneName });
				if (index >= 0 && static_cast<size_t>(index) < mask.size())
				{
					mask[static_cast<size_t>(index)] = std::clamp(entry.Weight, 0.0f, 1.0f);
					if (recursive)
					{
						std::vector<size_t> stack { static_cast<size_t>(index) };
						while (!stack.empty())
						{
							const size_t cur = stack.back();
							stack.pop_back();
							for (size_t child = 0; child < model.Nodes.size(); ++child)
							{
								if (model.Nodes[child].Parent == static_cast<int32_t>(cur) && child != cur)
								{
									bool explicitOverride = false;
									for (const BoneMaskEntry& e : entries)
									{
										if (FindNodeIndex(model, { e.BoneName }) == static_cast<int32_t>(child))
										{
											explicitOverride = true;
											break;
										}
									}
									if (!explicitOverride)
										mask[child] = std::clamp(entry.Weight, 0.0f, 1.0f);
									stack.push_back(child);
								}
							}
						}
					}
				}
			}
			return mask;
		};

		for (const AnimLayer& layer : m_Layers)
		{
			const float weight = layer.WeightParameter.empty()
				? 1.0f
				: std::clamp(GetFloat(layer.WeightParameter, 0.0f), 0.0f, 1.0f);
			if (weight <= 0.0f)
				continue;
			AnimPose layerPose;
			SampleClipStep(model, layer.ClipName, m_StateTime, true, layerPose);
			const std::vector<float> mask = layer.BoneMask.empty() && !layer.IsAdditive
				? std::vector<float>(finalPose.Joints.size(), 0.0f)
				: buildMask(layer.BoneMask, layer.RecursiveMask, finalPose.Joints.size());
			if (layer.IsAdditive)
			{
				AnimPose refPose;
				const std::string& refClip = layer.ReferenceClipName.empty() ? layer.ClipName : layer.ReferenceClipName;
				SampleClipStep(model, refClip, 0.0f, false, refPose);
				const AnimPose additive = AnimPose::MakeAdditive(layerPose, refPose);
				finalPose = AnimPose::ApplyAdditive(finalPose, additive, weight, &mask);
			}
			else
			{
				finalPose = AnimPose::LayeredBlend(finalPose, layerPose, mask, weight);
			}
		}

		// Apply active AnimMontage dynamic one-shot overlay (BlendIn -> Hold -> BlendOut)
		if (m_MontageActive && !m_Montage.ClipName.empty())
		{
			if (m_MontageDuration <= 1e-4f)
			{
				if (const Asset::WAnimationClipData* wc = ResolveClipAsset(m_Montage.ClipName))
					m_MontageDuration = wc->Duration;
				else if (const Asset::WModelAnimation* mc = FindClip(model, m_Montage.ClipName))
					m_MontageDuration = mc->Duration;
			}
			float env = 1.0f;
			if (m_Montage.BlendIn > 1e-4f && m_MontageTime < m_Montage.BlendIn)
				env *= SmoothStep(0.0f, m_Montage.BlendIn, m_MontageTime);
			if (m_MontageDuration > 1e-4f && m_Montage.BlendOut > 1e-4f)
			{
				const float rem = m_MontageDuration - m_MontageTime;
				if (rem < m_Montage.BlendOut)
					env *= SmoothStep(0.0f, m_Montage.BlendOut, std::max(0.0f, rem));
			}
			if (m_MontageStopping)
				env *= (1.0f - SmoothStep(0.0f, std::max(m_MontageStopDuration, 1e-4f), m_MontageStopElapsed));
			const float mWeight = std::clamp(m_Montage.Weight * env, 0.0f, 1.0f);
			if (mWeight > 1e-4f)
			{
				AnimPose montagePose;
				SampleClipStep(model, m_Montage.ClipName, m_MontageTime, false, montagePose);
				const std::vector<float> mask = buildMask(m_Montage.BoneMask, m_Montage.RecursiveMask, finalPose.Joints.size());
				if (m_Montage.IsAdditive)
				{
					AnimPose refPose;
					const std::string& refClip = m_Montage.ReferenceClipName.empty() ? m_Montage.ClipName : m_Montage.ReferenceClipName;
					SampleClipStep(model, refClip, 0.0f, false, refPose);
					finalPose = AnimPose::ApplyAdditive(finalPose, AnimPose::MakeAdditive(montagePose, refPose), mWeight, &mask);
				}
				else
				{
					finalPose = AnimPose::LayeredBlend(finalPose, montagePose, mask, mWeight);
				}
			}
		}

		m_PrevPrevEvaluatedPose = m_PrevEvaluatedPose;
		m_PrevEvaluatedPose = finalPose;
		m_HasPrevEvaluatedPose = true;

		outPose = std::move(finalPose);

		const int32_t rootIndex = RootNodeIndex(model);
		if (rootIndex >= 0 && static_cast<size_t>(rootIndex) < outPose.Joints.size())
		{
			const glm::vec3 currentPos = outPose.Joints[static_cast<size_t>(rootIndex)].Translation;
			const glm::quat currentRot = SafeNormalize(outPose.Joints[static_cast<size_t>(rootIndex)].Rotation);
			if (m_HaveRootSample)
			{
				glm::vec3 delta = currentPos - m_LastRootPos;

				if (m_LoopWrappedThisFrame && glm::length(m_TotalCycleDisplacement) > 1e-4f)
				{
					delta += m_TotalCycleDisplacement;
				}
				else if (glm::length(m_TotalCycleDisplacement) > 1e-4f &&
					glm::dot(delta, m_TotalCycleDisplacement) < -0.3f * glm::dot(m_TotalCycleDisplacement, m_TotalCycleDisplacement))
				{
					delta += m_TotalCycleDisplacement;
				}

				if (m_RootMotionMode == RootMotionMode::Planar)
				{
					delta.y = 0.0f;
				}
				else if (m_RootMotionMode == RootMotionMode::None)
				{
					delta = glm::vec3(0.0f);
				}

			if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z))
				delta = glm::vec3(0.0f);
			outPose.RootMotionDelta = delta;
			outPose.RootRotationDelta = SafeNormalize(currentRot * glm::conjugate(m_LastRootRot));
			}

			if (m_RootMotionMode == RootMotionMode::Planar)
			{
				outPose.Joints[static_cast<size_t>(rootIndex)].Translation.x = 0.0f;
				outPose.Joints[static_cast<size_t>(rootIndex)].Translation.z = 0.0f;
			}
			else if (m_RootMotionMode == RootMotionMode::Full)
			{
				outPose.Joints[static_cast<size_t>(rootIndex)].Translation = glm::vec3(0.0f);
			}

			m_LastRootPos = currentPos;
			m_LastRootRot = currentRot;
			m_HaveRootSample = true;
		}

		return true;
	}

	bool AnimGraph::BuildPalette(const Asset::WModelData& model, uint32_t skinIndex,
		const AnimPose& pose, std::vector<glm::mat4>& outPalette) const
	{
		std::vector<glm::mat4> dummyNodeWorld;
		return BuildPaletteAndNodeWorld(model, skinIndex, pose, outPalette, dummyNodeWorld);
	}

	bool AnimGraph::BuildPaletteAndNodeWorld(const Asset::WModelData& model, uint32_t skinIndex,
		const AnimPose& pose, std::vector<glm::mat4>& outPalette,
		std::vector<glm::mat4>& outNodeWorld) const
	{
		outPalette.clear();
		outNodeWorld.clear();
		if (static_cast<size_t>(skinIndex) >= model.Skins.size())
			return false;
		const Asset::WModelSkin& skin = model.Skins[skinIndex];
		if (skin.JointNodes.empty() || skin.InverseBindMatrices.size() < skin.JointNodes.size())
			return false;

		const size_t nodeCount = model.Nodes.size();
		outNodeWorld = ComputeNodeWorld(model, pose);

		glm::mat4 meshWorld(1.0f);
		for (size_t index = 0; index < nodeCount; ++index)
		{
			const int32_t meshIndex = model.Nodes[index].MeshIndex;
			if (meshIndex < 0 || static_cast<size_t>(meshIndex) >= model.Meshes.size())
				continue;
			if (model.Meshes[static_cast<size_t>(meshIndex)].SkinIndex != static_cast<int32_t>(skinIndex))
				continue;
			meshWorld = outNodeWorld[index];
			break;
		}

		outPalette = BuildJointMatrices(skin, outNodeWorld, meshWorld);
		return !outPalette.empty();
	}

	void AnimGraph::PlayMontage(const AnimMontageRequest& request)
	{
		if (request.ClipName.empty())
			return;
		m_Montage = request;
		m_MontageActive = true;
		m_MontageStopping = false;
		m_MontageTime = 0.0f;
		m_MontageDuration = 0.0f;
		if (const Asset::WAnimationClipData* wc = ResolveClipAsset(request.ClipName))
			m_MontageDuration = wc->Duration;
		m_MontageStopElapsed = 0.0f;
	}

	void AnimGraph::StopMontage(float blendOut)
	{
		if (!m_MontageActive)
			return;
		if (blendOut <= 1e-4f)
		{
			m_MontageActive = false;
			m_MontageStopping = false;
			return;
		}
		m_MontageStopping = true;
		m_MontageStopElapsed = 0.0f;
		m_MontageStopDuration = blendOut;
	}

	void AnimGraph::ConsumeTriggeredEvents(std::vector<std::pair<std::string, uint32_t>>& outEvents)
	{
		outEvents.swap(m_PendingEvents);
		m_PendingEvents.clear();
	}

	bool AnimGraph::EvaluatePalette(const Asset::WModelData& model, uint32_t skinIndex,
		std::vector<glm::mat4>& outPalette, glm::vec3& outRootMotionDelta)
	{
		outPalette.clear();
		outRootMotionDelta = glm::vec3(0.0f);

		AnimPose pose;
		if (!EvaluatePose(model, pose))
			return false;
		outRootMotionDelta = pose.RootMotionDelta;
		return BuildPalette(model, skinIndex, pose, outPalette);
	}

	// =========================================================================
	// =========================================================================

	bool AnimGraph::SaveToFile(const std::string& path) const
	{
		return SaveToFile(path, nullptr);
	}

	bool AnimGraph::SaveToFile(const std::string& path, std::string* error) const
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		if (!stream.is_open())
		{
			if (error)
				*error = "Cannot write '" + path + "'";
			return false;
		}

		stream << SerializeText();
		stream.close();

		if (!stream.good())
		{
			if (error)
				*error = "Write '" + path + "' failed";
			return false;
		}
		if (error)
			error->clear();
		return true;
	}

	std::string AnimGraph::SerializeText() const
	{
		std::ostringstream stream;
		stream << "version: " << m_Version << "\n";
		if (!m_GraphName.empty())
			stream << "name: " << m_GraphName << "\n";
		if (!m_ModelHint.empty())
			stream << "model: " << m_ModelHint << "\n";
		if (!m_SkeletonPath.empty())
			stream << "skeleton: " << m_SkeletonPath << "\n";
		const std::string& initialState = m_InitialStateName.empty() ? m_CurrentStateName : m_InitialStateName;
		if (!initialState.empty())
			stream << "initial: " << initialState << "\n";
		for (const auto& entry : m_ParameterDefinitions)
		{
			const AnimParameterDefinition& definition = entry.second;
			stream << "parameter: " << entry.first << " "
				<< (definition.Type == AnimParameterType::Bool ? "bool" : "float") << " "
				<< FormatFloat(definition.DefaultValue) << " "
				<< FormatFloat(definition.MinValue) << " "
				<< FormatFloat(definition.MaxValue);
			if (!definition.Unit.empty())
				stream << " " << definition.Unit;
			stream << "\n";
		}

		for (const auto& stateEntry : m_States)
		{
			const AnimState& state = stateEntry.second;
			stream << "\nstate " << state.Name << "\n";
			stream << "  kind: " << KindToString(state.Kind) << "\n";
			if (state.Kind == AnimStateKind::SingleClip)
				stream << "  clip: " << state.ClipName << "\n";
			if (state.Kind != AnimStateKind::SingleClip)
				stream << "  x: " << state.ParameterX << "\n";
			if (state.Kind == AnimStateKind::BlendSpace2D)
				stream << "  y: " << state.ParameterY << "\n";
			if (state.Kind == AnimStateKind::SingleClip)
			{
				stream << "  loop: " << (state.Loop ? "true" : "false") << "\n";
				stream << "  speed: " << FormatFloat(state.Speed) << "\n";
			}
			else if (state.Kind == AnimStateKind::BlendSpace1D)
			{
				stream << "  speed: " << FormatFloat(state.Speed) << "\n";
				for (const BlendSample1D& sample : state.Blend1D.GetSamples())
					stream << "  sample: " << FormatFloat(sample.Value) << " " << sample.ClipName << "\n";
			}
			else
			{
				stream << "  speed: " << FormatFloat(state.Speed) << "\n";
				for (const BlendSample2D& sample : state.Blend2D.GetSamples())
					stream << "  sample: " << FormatFloat(sample.Point.x) << " " << FormatFloat(sample.Point.y)
						<< " " << sample.ClipName << "\n";
			}
			if (!state.SyncGroup.empty())
				stream << "  sync_group: " << state.SyncGroup << "\n";
			for (const AnimTransition& transition : state.Transitions)
			{
				const std::string expression = Trim(transition.ConditionExpression);
				stream << "  " << (transition.UseInertialization ? "transition_inertial: " : "transition: ")
					<< transition.TargetState << " " << FormatFloat(transition.Duration)
					<< (expression.empty() ? "\n" : " " + expression + "\n");
			}
		}

		std::vector<const AnimLayer*> sortedLayers;
		sortedLayers.reserve(m_Layers.size());
		for (const AnimLayer& layer : m_Layers)
			sortedLayers.push_back(&layer);
		std::stable_sort(sortedLayers.begin(), sortedLayers.end(),
			[](const AnimLayer* lhs, const AnimLayer* rhs) { return lhs->Name < rhs->Name; });

		for (const AnimLayer* layerPtr : sortedLayers)
		{
			const AnimLayer& layer = *layerPtr;
			stream << "\nlayer " << layer.Name << "\n";
			stream << "  clip: " << layer.ClipName << "\n";
			stream << "  weight: " << layer.WeightParameter << "\n";
			if (layer.IsAdditive)
				stream << "  additive: true\n";
			if (!layer.ReferenceClipName.empty())
				stream << "  reference: " << layer.ReferenceClipName << "\n";
			stream << "  " << (layer.RecursiveMask ? "mask_recursive:" : "mask:");
			for (size_t i = 0; i < layer.BoneMask.size(); ++i)
			{
				if (i > 0)
					stream << ",";
				stream << " " << layer.BoneMask[i].BoneName << " " << FormatFloat(layer.BoneMask[i].Weight);
			}
			if (layer.BoneMask.empty())
				stream << " ";
			stream << "\n";
		}
		return stream.str();
	}

	bool AnimGraph::LoadFromFile(const std::string& path)
	{
		return LoadFromFile(path, nullptr);
	}

	bool AnimGraph::LoadFromFile(const std::string& path, std::string* error)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream.is_open())
		{
			if (error)
				*error = "Cannot read '" + path + "'";
			return false;
		}
		std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		return LoadFromText(std::move(text), error);
	}

	bool AnimGraph::LoadFromText(std::string text, std::string* error)
	{
		if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF
			&& static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
			text.erase(0, 3);

		Clear();

		AnimState* currentState = nullptr;
		AnimLayer* currentLayer = nullptr;
		std::string currentStateName;

		int lineNumber = 0;
		bool versionSeen = false;

		std::istringstream lines(text);
		std::string rawLine;
		while (std::getline(lines, rawLine))
		{
			++lineNumber;
			const size_t comment = rawLine.find('#');
			if (comment != std::string::npos)
				rawLine.erase(comment);
			const std::string line = Trim(rawLine);
			if (line.empty())
				continue;

			if (line.rfind("state ", 0) == 0)
			{
				currentStateName = Trim(line.substr(6));
				if (currentStateName.empty())
				{
					if (error)
						*error = "Line " + std::to_string(lineNumber) + ": state";
					return false;
				}
				m_States[currentStateName] = AnimState{};
				m_States[currentStateName].Name = currentStateName;
				currentState = &m_States[currentStateName];
				currentLayer = nullptr;
				continue;
			}
			if (line.rfind("layer ", 0) == 0)
			{
				const std::string name = Trim(line.substr(6));
				m_Layers.push_back(AnimLayer{});
				m_Layers.back().Name = name;
				currentLayer = &m_Layers.back();
				currentState = nullptr;
				continue;
			}

			const size_t colon = line.find(':');
			if (colon == std::string::npos)
			{
				WarnOnce("animgraph-unknown-line:" + line,
					"AnimGraph" + std::to_string(lineNumber) + " is unrecognized and was ignored: " + line);
				continue;
			}
			const std::string key = Trim(std::string_view(line).substr(0, colon));
			const std::string value = Trim(std::string_view(line).substr(colon + 1));

			if (currentState)
			{
				if (key == "kind")
				{
					AnimStateKind kind = AnimStateKind::SingleClip;
					if (!KindFromString(value, kind))
					{
						if (error)
							*error = "Line " + std::to_string(lineNumber) + ": kind '" + value + "'";
						return false;
					}
					currentState->Kind = kind;
				}
				else if (key == "clip")
					currentState->ClipName = value;
				else if (key == "loop")
				{
					bool loop = true;
					if (!ParseBool(value, loop))
						WarnOnce("animgraph-bad-loop:" + value, "AnimGraph loop :" + value);
					else
						currentState->Loop = loop;
				}
				else if (key == "speed")
				{
					float speed = 1.0f;
					if (ParseFloat(value, speed))
						currentState->Speed = speed;
					else
						WarnOnce("animgraph-bad-speed:" + value, "AnimGraph speed :" + value);
				}
				else if (key == "x")
					currentState->ParameterX = value;
				else if (key == "y")
					currentState->ParameterY = value;
				else if (key == "sample")
				{
					const std::vector<std::string> tokens = SplitWhitespace(value);
					if (tokens.size() == 2)
					{
						float sampleValue = 0.0f;
						if (ParseFloat(tokens[0], sampleValue))
							currentState->Blend1D.AddSample(sampleValue, tokens[1]);
						else
							WarnOnce("animgraph-bad-sample:" + value, "AnimGraph 1D sample :" + value);
						currentState->Kind = AnimStateKind::BlendSpace1D;
					}
					else if (tokens.size() == 3)
					{
						float x = 0.0f;
						float y = 0.0f;
						if (ParseFloat(tokens[0], x) && ParseFloat(tokens[1], y))
							currentState->Blend2D.AddSample(glm::vec2(x, y), tokens[2]);
						else
							WarnOnce("animgraph-bad-sample:" + value, "AnimGraph 2D sample :" + value);
						currentState->Kind = AnimStateKind::BlendSpace2D;
					}
					else
					{
						WarnOnce("animgraph-bad-sample:" + value, "AnimGraph sample :" + value);
					}
				}
				else if (key == "sync_group")
					currentState->SyncGroup = value;
				else if (key == "transition" || key == "transition_inertial")
				{
					const size_t firstSpace = value.find_first_of(" \t");
					const size_t secondSpace = (firstSpace == std::string::npos)
						? std::string::npos : value.find_first_of(" \t", firstSpace + 1);
					if (firstSpace == std::string::npos)
					{
						WarnOnce("animgraph-bad-transition:" + value, "AnimGraph transition :" + value);
					}
					else
					{
						AnimTransition transition;
						transition.TargetState = value.substr(0, firstSpace);
						const std::string durationText = value.substr(firstSpace + 1,
							secondSpace == std::string::npos ? std::string::npos : secondSpace - firstSpace - 1);
						float duration = 0.2f;
						if (!ParseFloat(durationText, duration))
							duration = 0.2f;
						transition.Duration = duration;
						transition.UseInertialization = (key == "transition_inertial");
						if (secondSpace != std::string::npos)
							transition.ConditionExpression = Trim(value.substr(secondSpace + 1));
						currentState->Transitions.push_back(transition);
					}
				}
				else
				{
					WarnOnce("animgraph-unknown-state-key:" + key, "AnimGraph state '" + key + "' was ignored");
				}
				continue;
			}

			if (currentLayer)
			{
				if (key == "clip")
					currentLayer->ClipName = value;
				else if (key == "weight")
					currentLayer->WeightParameter = value;
				else if (key == "additive")
				{
					bool addFlag = false;
					if (ParseBool(value, addFlag))
						currentLayer->IsAdditive = addFlag;
				}
				else if (key == "reference")
					currentLayer->ReferenceClipName = value;
				else if (key == "mask" || key == "mask_recursive")
				{
					if (key == "mask_recursive")
						currentLayer->RecursiveMask = true;
					std::istringstream maskStream(value);
					std::string entry;
					while (std::getline(maskStream, entry, ','))
					{
						const std::vector<std::string> tokens = SplitWhitespace(entry);
						if (tokens.empty())
							continue;
						BoneMaskEntry bone;
						bone.BoneName = tokens[0];
						if (tokens.size() > 1)
						{
							if (!ParseFloat(tokens[1], bone.Weight))
							{
								WarnOnce("animgraph-bad-mask:" + entry, "AnimGraph mask :" + entry);
								continue;
							}
						}
						currentLayer->BoneMask.push_back(bone);
					}
				}
				else
				{
					WarnOnce("animgraph-unknown-layer-key:" + key, "AnimGraph layer '" + key + "' was ignored");
				}
				continue;
			}

			if (key == "version")
		{
			float version = 0.0f;
			versionSeen = true;
			if (!ParseFloat(value, version) || (std::fabs(version - 1.0f) >= 1e-6f && std::fabs(version - 2.0f) >= 1e-6f))
			{
				if (error)
					*error = "AnimGraph :" + value;
				return false;
			}
			m_Version = static_cast<uint32_t>(std::round(version));
			continue;
		}
		else if (key == "name")
				SetGraphName(value);
			else if (key == "model")
				SetModelHint(value);
			else if (key == "skeleton")
			{
				SetSkeletonPath(value);
				SetSkeleton(AssetRef::FromPath(value));
			}
			else if (key == "initial")
				SetInitialState(value);
			else if (key == "parameter")
			{
				const std::vector<std::string> tokens = SplitWhitespace(value);
				if (tokens.size() < 2)
				{
					WarnOnce("animgraph-bad-parameter:" + value, "AnimGraph parameter :" + value);
					continue;
				}

				const std::string typeText = LowerAscii(tokens[1]);
				const bool hasExplicitType = (typeText == "float" || typeText == "bool");
				if (tokens.size() == 2 && !hasExplicitType)
				{
					float defaultValue = 0.0f;
					if (!ParseFloat(tokens[1], defaultValue))
					{
						WarnOnce("animgraph-bad-parameter:" + value, "AnimGraph parameter :" + value);
						continue;
					}
					AnimParameterDefinition definition;
					definition.Name = tokens[0];
					definition.Type = AnimParameterType::Float;
					definition.DefaultValue = defaultValue;
					definition.MinValue = 0.0f;
					definition.MaxValue = 1.0f;
					SetParameterDefinition(definition);
					continue;
				}

				AnimParameterDefinition definition;
				definition.Name = tokens[0];
				if (typeText == "bool")
					definition.Type = AnimParameterType::Bool;
				else
				{
					definition.Type = AnimParameterType::Float;
					if (!hasExplicitType)
					{
						WarnOnce("animgraph-parameter-type:" + value,
							"AnimGraph parameter , float :" + value);
					}
				}

				float parsed = 0.0f;
				if (tokens.size() > 2)
				{
					if (ParseFloat(tokens[2], parsed))
						definition.DefaultValue = parsed;
					else
					{
						WarnOnce("animgraph-parameter-default:" + value,
							"AnimGraph parameter , 0 :" + value);
					}
				}
				if (tokens.size() > 3)
				{
					if (ParseFloat(tokens[3], parsed))
						definition.MinValue = parsed;
					else
					{
						WarnOnce("animgraph-parameter-min:" + value,
							"AnimGraph parameter , 0 :" + value);
					}
				}
				if (tokens.size() > 4)
				{
					if (ParseFloat(tokens[4], parsed))
						definition.MaxValue = parsed;
					else
					{
						WarnOnce("animgraph-parameter-max:" + value,
							"AnimGraph parameter , 1 :" + value);
					}
				}
				if (tokens.size() > 5)
				{
					std::ostringstream unit;
					for (size_t i = 5; i < tokens.size(); ++i)
					{
						if (i > 5)
							unit << ' ';
						unit << tokens[i];
					}
					definition.Unit = unit.str();
				}
				SetParameterDefinition(definition);
			}
			else
			{
				WarnOnce("animgraph-unknown-header-key:" + key, "AnimGraph '" + key + "' was ignored");
			}
		}

		if (!versionSeen)
		{
			if (error)
				*error = "AnimGraph version";
			return false;
		}

		if (m_CurrentStateName.empty() && !m_States.empty())
			SetInitialState(m_States.begin()->first);
		else if (!m_InitialStateName.empty())
			SetInitialState(m_InitialStateName);

		EnsureTransitionConditions();
		if (error)
			error->clear();
		return true;
	}
}

