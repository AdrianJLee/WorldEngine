#include "World/Renderer/MeshSimplifier.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		struct SymmetricMatrix
		{
			// [0] m00, [1] m01, [2] m02, [3] m03
			//          [4] m11, [5] m12, [6] m13
			//                   [7] m22, [8] m23
			//                            [9] m33
			double m[10] = { 0.0 };

			SymmetricMatrix() = default;

			SymmetricMatrix(double a, double b, double c, double d)
			{
				m[0] = a * a;  m[1] = a * b;  m[2] = a * c;  m[3] = a * d;
				               m[4] = b * b;  m[5] = b * c;  m[6] = b * d;
				                              m[7] = c * c;  m[8] = c * d;
				                                             m[9] = d * d;
			}

			SymmetricMatrix& operator+=(const SymmetricMatrix& n)
			{
				for (int i = 0; i < 10; ++i)
					m[i] += n.m[i];
				return *this;
			}

			SymmetricMatrix operator+(const SymmetricMatrix& n) const
			{
				SymmetricMatrix res = *this;
				res += n;
				return res;
			}

			double Evaluate(const glm::vec3& p) const
			{
				double x = p.x;
				double y = p.y;
				double z = p.z;
				return m[0] * x * x + 2.0 * m[1] * x * y + 2.0 * m[2] * x * z + 2.0 * m[3] * x
				     + m[4] * y * y + 2.0 * m[5] * y * z + 2.0 * m[6] * y
				     + m[7] * z * z + 2.0 * m[8] * z
				     + m[9];
			}
		};

		struct SimpTriangle
		{
			uint32_t v[3] = { 0, 0, 0 };
			glm::vec3 Normal { 0.0f };
			bool Deleted = false;
		};

		struct SimpVertex
		{
			glm::vec3 Position { 0.0f };
			glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
			glm::vec2 TexCoord { 0.0f };
			SymmetricMatrix Q;
			std::vector<uint32_t> Faces;
			bool Valid = true;
			bool IsBorder = false;
		};

		struct EdgeKey
		{
			uint32_t u = 0;
			uint32_t v = 0;
			bool operator==(const EdgeKey& o) const { return u == o.u && v == o.v; }
		};

		struct EdgeKeyHash
		{
			size_t operator()(const EdgeKey& k) const
			{
				return (static_cast<size_t>(k.u) << 32) ^ static_cast<size_t>(k.v);
			}
		};

		struct EdgeCandidate
		{
			uint32_t u = 0;
			uint32_t v = 0;
			float Cost = 0.0f;
			glm::vec3 TargetPos { 0.0f };
			uint64_t Timestamp = 0;

			bool operator>(const EdgeCandidate& o) const
			{
				return Cost > o.Cost;
			}
		};

		struct ModelWedgeVertex
		{
			uint32_t GeomId = 0;
			glm::vec3 Position { 0.0f };
			glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
			glm::vec2 TexCoord { 0.0f };
			glm::vec4 Tangent { 1.0f, 0.0f, 0.0f, 1.0f };
			glm::vec2 TexCoord1 { 0.0f };
			glm::vec4 Color { 1.0f };
			Asset::WModelSkinVertex Skin0 {};
			Asset::WModelSkinVertex Skin1 {};
			int32_t DominantBone = -1;
		};

		struct ModelGeomVertex
		{
			glm::vec3 Position { 0.0f };
			SymmetricMatrix Q;
			std::vector<uint32_t> Wedges;
			std::vector<uint32_t> Faces;
			int32_t FirstSubmesh = -1;
			bool IsGeomBorder = false;
			bool IsMaterialBorder = false;
			bool Valid = true;
		};

		struct ModelTriangle
		{
			uint32_t v[3] = { 0, 0, 0 };
			uint32_t g[3] = { 0, 0, 0 };
			uint32_t SubmeshIdx = 0;
			glm::vec3 Normal { 0.0f };
			bool Deleted = false;
		};

		inline uint64_t SpatialCellHash(int64_t x, int64_t y, int64_t z)
		{
			const uint64_t ux = static_cast<uint64_t>(x) * 73856093ull;
			const uint64_t uy = static_cast<uint64_t>(y) * 19349663ull;
			const uint64_t uz = static_cast<uint64_t>(z) * 83492791ull;
			return ux ^ uy ^ uz;
		}

		inline glm::vec3 SafeNormalizeVec3(const glm::vec3& v, const glm::vec3& fallback)
		{
			const float len = glm::length(v);
			if (!std::isfinite(len) || len <= 1e-6f)
				return fallback;
			return v / len;
		}

		inline glm::vec4 BlendAndOrthogonalizeTangent(
			const glm::vec4& tanU, const glm::vec4& tanV,
			const glm::vec3& newNormal, float t)
		{
			const float wU = (tanU.w < 0.0f) ? -1.0f : 1.0f;
			const float wV = (tanV.w < 0.0f) ? -1.0f : 1.0f;
			const float handedness = (wU == wV) ? wU : ((t < 0.5f) ? wU : wV);

			glm::vec3 rawT = glm::mix(glm::vec3(tanU), glm::vec3(tanV), t);
			glm::vec3 orthoT = rawT - newNormal * glm::dot(newNormal, rawT);
			float len = glm::length(orthoT);
			if (!std::isfinite(len) || len <= 1e-6f)
			{
				orthoT = glm::vec3(tanU) - newNormal * glm::dot(newNormal, glm::vec3(tanU));
				len = glm::length(orthoT);
			}
			if (!std::isfinite(len) || len <= 1e-6f)
			{
				const glm::vec3 axis = std::fabs(newNormal.y) < 0.999f
					? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
				orthoT = SafeNormalizeVec3(glm::cross(axis, newNormal), glm::vec3(1.0f, 0.0f, 0.0f));
			}
			else
			{
				orthoT /= len;
			}
			return glm::vec4(orthoT, handedness);
		}

		inline void AccumulateBoneEntry(std::pair<int32_t, float>* entries, int& count, int capacity, int32_t joint, float weight)
		{
			if (!std::isfinite(weight) || weight <= 0.0f)
				return;
			const int32_t maxJoint = static_cast<int32_t>(Asset::WModelIO::kMaxJointsPerSkin - 1u);
			joint = std::clamp(joint, 0, maxJoint);
			for (int i = 0; i < count; ++i)
			{
				if (entries[i].first == joint)
				{
					entries[i].second += weight;
					return;
				}
			}
			if (count < capacity)
				entries[count++] = { joint, weight };
		}

		void FinalizeSkinEntries(
			std::pair<int32_t, float>* entries, int count, bool hasSkin8,
			Asset::WModelSkinVertex& out0, Asset::WModelSkinVertex& out1, int32_t& outDomBone)
		{
			out0 = Asset::WModelSkinVertex{};
			out1 = Asset::WModelSkinVertex{};
			if (count > 1)
			{
				std::sort(entries, entries + count, [](const auto& a, const auto& b)
				{
					if (a.second != b.second)
						return a.second > b.second;
					return a.first < b.first;
				});
			}

			const int maxSlots = hasSkin8 ? 8 : 4;
			const int kept = std::min(count, maxSlots);
			double sum = 0.0;
			for (int i = 0; i < kept; ++i)
				sum += static_cast<double>(entries[i].second);

			if (kept <= 0 || sum <= 1e-8)
			{
				out0.Joints[0] = 0.0f;
				out0.Weights[0] = 1.0f;
				outDomBone = 0;
				return;
			}

			double tailSum = 0.0;
			for (int i = 1; i < kept; ++i)
			{
				const float w = static_cast<float>(static_cast<double>(entries[i].second) / sum);
				entries[i].second = w;
				tailSum += static_cast<double>(w);
			}
			entries[0].second = static_cast<float>(std::max(0.0, 1.0 - tailSum));

			for (int i = 0; i < kept; ++i)
			{
				if (i < 4)
				{
					out0.Joints[i] = static_cast<float>(entries[i].first);
					out0.Weights[i] = entries[i].second;
				}
				else
				{
					out1.Joints[i - 4] = static_cast<float>(entries[i].first);
					out1.Weights[i - 4] = entries[i].second;
				}
			}
			outDomBone = entries[0].first;
		}

		inline void NormalizeSingleSkin(
			const Asset::WModelSkinVertex& in0, const Asset::WModelSkinVertex& in1, bool hasSkin8,
			Asset::WModelSkinVertex& out0, Asset::WModelSkinVertex& out1, int32_t& outDomBone)
		{
			std::pair<int32_t, float> entries[8];
			int count = 0;
			for (int c = 0; c < 4; ++c)
			{
				const int32_t j = std::isfinite(in0.Joints[c]) ? static_cast<int32_t>(std::llround(in0.Joints[c])) : 0;
				AccumulateBoneEntry(entries, count, 8, j, in0.Weights[c]);
			}
			if (hasSkin8)
			{
				for (int c = 0; c < 4; ++c)
				{
					const int32_t j = std::isfinite(in1.Joints[c]) ? static_cast<int32_t>(std::llround(in1.Joints[c])) : 0;
					AccumulateBoneEntry(entries, count, 8, j, in1.Weights[c]);
				}
			}
			FinalizeSkinEntries(entries, count, hasSkin8, out0, out1, outDomBone);
		}

		inline void BlendSkins(
			const Asset::WModelSkinVertex& u0, const Asset::WModelSkinVertex& u1,
			const Asset::WModelSkinVertex& v0, const Asset::WModelSkinVertex& v1,
			float t, bool hasSkin8,
			Asset::WModelSkinVertex& out0, Asset::WModelSkinVertex& out1, int32_t& outDomBone)
		{
			const float wu = std::clamp(1.0f - t, 0.0f, 1.0f);
			const float wv = std::clamp(t, 0.0f, 1.0f);
			std::pair<int32_t, float> entries[16];
			int count = 0;

			for (int c = 0; c < 4; ++c)
			{
				const int32_t j = std::isfinite(u0.Joints[c]) ? static_cast<int32_t>(std::llround(u0.Joints[c])) : 0;
				AccumulateBoneEntry(entries, count, 16, j, u0.Weights[c] * wu);
			}
			if (hasSkin8)
			{
				for (int c = 0; c < 4; ++c)
				{
					const int32_t j = std::isfinite(u1.Joints[c]) ? static_cast<int32_t>(std::llround(u1.Joints[c])) : 0;
					AccumulateBoneEntry(entries, count, 16, j, u1.Weights[c] * wu);
				}
			}
			for (int c = 0; c < 4; ++c)
			{
				const int32_t j = std::isfinite(v0.Joints[c]) ? static_cast<int32_t>(std::llround(v0.Joints[c])) : 0;
				AccumulateBoneEntry(entries, count, 16, j, v0.Weights[c] * wv);
			}
			if (hasSkin8)
			{
				for (int c = 0; c < 4; ++c)
				{
					const int32_t j = std::isfinite(v1.Joints[c]) ? static_cast<int32_t>(std::llround(v1.Joints[c])) : 0;
					AccumulateBoneEntry(entries, count, 16, j, v1.Weights[c] * wv);
				}
			}
			FinalizeSkinEntries(entries, count, hasSkin8, out0, out1, outDomBone);
		}

		float ComputeSkinWeightL1Diff(
			const Asset::WModelSkinVertex& u0, const Asset::WModelSkinVertex& u1,
			const Asset::WModelSkinVertex& v0, const Asset::WModelSkinVertex& v1,
			bool hasSkin8)
		{
			std::pair<int32_t, float> diffs[16];
			int count = 0;
			auto addSigned = [&](int32_t j, float signedW)
			{
				for (int i = 0; i < count; ++i)
				{
					if (diffs[i].first == j)
					{
						diffs[i].second += signedW;
						return;
					}
				}
				if (count < 16)
					diffs[count++] = { j, signedW };
			};
			for (int c = 0; c < 4; ++c)
			{
				if (u0.Weights[c] > 0.0f)
					addSigned(static_cast<int32_t>(std::llround(u0.Joints[c])), u0.Weights[c]);
				if (v0.Weights[c] > 0.0f)
					addSigned(static_cast<int32_t>(std::llround(v0.Joints[c])), -v0.Weights[c]);
			}
			if (hasSkin8)
			{
				for (int c = 0; c < 4; ++c)
				{
					if (u1.Weights[c] > 0.0f)
						addSigned(static_cast<int32_t>(std::llround(u1.Joints[c])), u1.Weights[c]);
					if (v1.Weights[c] > 0.0f)
						addSigned(static_cast<int32_t>(std::llround(v1.Joints[c])), -v1.Weights[c]);
				}
			}
			float sumAbs = 0.0f;
			for (int i = 0; i < count; ++i)
				sumAbs += std::fabs(diffs[i].second);
			return std::clamp(0.5f * sumAbs, 0.0f, 1.0f);
		}
	}

	bool MeshSimplifier::Simplify(
		const WModelVertex* vertices, size_t vertexCount,
		const uint32_t* indices, size_t indexCount,
		const SimplificationOptions& options,
		SimplificationResult& outResult,
		std::string* outError)
	{
		if (!vertices || vertexCount == 0 || !indices || indexCount < 3)
		{
			outResult = SimplificationResult{};
			if (outError) *outError = "Invalid input mesh: null or empty buffers";
			return false;
		}

		uint32_t rawTriCount = static_cast<uint32_t>(indexCount / 3);

		if (options.TargetRatio >= 1.0f)
		{
			outResult.Vertices.assign(vertices, vertices + vertexCount);
			outResult.Indices.assign(indices, indices + indexCount);
			outResult.OriginalTriangles = rawTriCount;
			outResult.SimplifiedTriangles = rawTriCount;
			outResult.ActualRatio = 1.0f;
			outResult.MaxErrorObserved = 0.0f;
			return true;
		}

		std::vector<SimpVertex> verts(vertexCount);
		for (size_t i = 0; i < vertexCount; ++i)
		{
			verts[i].Position = vertices[i].Position;
			verts[i].Normal = vertices[i].Normal;
			verts[i].TexCoord = vertices[i].TexCoord;
		}

		std::vector<SimpTriangle> triangles;
		triangles.reserve(rawTriCount);

		for (uint32_t i = 0; i < rawTriCount; ++i)
		{
			uint32_t i0 = indices[i * 3 + 0];
			uint32_t i1 = indices[i * 3 + 1];
			uint32_t i2 = indices[i * 3 + 2];

			if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
				continue;
			if (i0 == i1 || i1 == i2 || i0 == i2)
				continue;

			glm::vec3 p0 = verts[i0].Position;
			glm::vec3 p1 = verts[i1].Position;
			glm::vec3 p2 = verts[i2].Position;

			glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
			float len = glm::length(fn);
			if (len < 1e-12f)
				continue;

			fn /= len;
			double d = -glm::dot(fn, p0);
			SymmetricMatrix Kp(fn.x, fn.y, fn.z, d);

			verts[i0].Q += Kp;
			verts[i1].Q += Kp;
			verts[i2].Q += Kp;

			uint32_t triIdx = static_cast<uint32_t>(triangles.size());
			SimpTriangle tri;
			tri.v[0] = i0;
			tri.v[1] = i1;
			tri.v[2] = i2;
			tri.Normal = fn;
			triangles.push_back(tri);

			verts[i0].Faces.push_back(triIdx);
			verts[i1].Faces.push_back(triIdx);
			verts[i2].Faces.push_back(triIdx);
		}

		uint32_t originalTriangles = static_cast<uint32_t>(triangles.size());
		if (originalTriangles == 0)
		{
			outResult.OriginalTriangles = rawTriCount;
			outResult.SimplifiedTriangles = 0;
			outResult.ActualRatio = 0.0f;
			outResult.MaxErrorObserved = 0.0f;
			return true;
		}

		std::unordered_map<EdgeKey, std::vector<uint32_t>, EdgeKeyHash> edgeFaces;
		edgeFaces.reserve(triangles.size() * 3);

		for (uint32_t t = 0; t < triangles.size(); ++t)
		{
			const auto& tri = triangles[t];
			for (int e = 0; e < 3; ++e)
			{
				uint32_t a = tri.v[e];
				uint32_t b = tri.v[(e + 1) % 3];
				uint32_t u = std::min(a, b);
				uint32_t v = std::max(a, b);
				edgeFaces[{u, v}].push_back(t);
			}
		}

		std::unordered_set<EdgeKey, EdgeKeyHash> boundaryEdges;
		for (const auto& [edge, fList] : edgeFaces)
		{
			if (fList.size() == 1)
			{
				boundaryEdges.insert(edge);
				verts[edge.u].IsBorder = true;
				verts[edge.v].IsBorder = true;

				if (options.PreserveBorders)
				{
					uint32_t triIdx = fList[0];
					glm::vec3 fn = triangles[triIdx].Normal;
					glm::vec3 pU = verts[edge.u].Position;
					glm::vec3 pV = verts[edge.v].Position;
					glm::vec3 edgeDir = pV - pU;
					float eLen = glm::length(edgeDir);
					if (eLen > 1e-12f)
					{
						edgeDir /= eLen;
						glm::vec3 bn = glm::cross(edgeDir, fn);
						float bnLen = glm::length(bn);
						if (bnLen > 1e-12f)
						{
							bn /= bnLen;
							double bd = -glm::dot(bn, pU);
							SymmetricMatrix bKp(bn.x, bn.y, bn.z, bd);
							for (int k = 0; k < 10; ++k)
								bKp.m[k] *= 1000.0;
							verts[edge.u].Q += bKp;
							verts[edge.v].Q += bKp;
						}
					}
				}
			}
		}

		auto EvaluateEdgeCost = [&](uint32_t u, uint32_t v, glm::vec3& outTargetPos, float& outCost) -> bool
		{
			SymmetricMatrix Q = verts[u].Q + verts[v].Q;
			glm::vec3 pU = verts[u].Position;
			glm::vec3 pV = verts[v].Position;
			glm::vec3 pMid = 0.5f * (pU + pV);

			bool isBoundaryEdge = boundaryEdges.find({std::min(u, v), std::max(u, v)}) != boundaryEdges.end();

			if (options.PreserveBorders)
			{
				if (verts[u].IsBorder && verts[v].IsBorder && !isBoundaryEdge)
				{
					return false;
				}

				if (verts[u].IsBorder && !verts[v].IsBorder)
				{
					outTargetPos = pU;
					outCost = static_cast<float>(std::max(0.0, Q.Evaluate(pU))) + 100.0f;
					return true;
				}
				if (!verts[u].IsBorder && verts[v].IsBorder)
				{
					outTargetPos = pV;
					outCost = static_cast<float>(std::max(0.0, Q.Evaluate(pV))) + 100.0f;
					return true;
				}

				if (isBoundaryEdge)
				{
					double eU = Q.Evaluate(pU);
					double eV = Q.Evaluate(pV);
					double eM = Q.Evaluate(pMid);
					double minE = eU;
					outTargetPos = pU;
					if (eV < minE) { minE = eV; outTargetPos = pV; }
					if (eM < minE) { minE = eM; outTargetPos = pMid; }
					outCost = static_cast<float>(std::max(0.0, minE)) + 50.0f;
					return true;
				}
			}

			double eU = Q.Evaluate(pU);
			double eV = Q.Evaluate(pV);
			double eM = Q.Evaluate(pMid);

			double minE = eU;
			outTargetPos = pU;
			if (eV < minE) { minE = eV; outTargetPos = pV; }
			if (eM < minE) { minE = eM; outTargetPos = pMid; }

			outCost = static_cast<float>(std::max(0.0, minE));
			return true;
		};

		auto CheckNormalFlipping = [&](uint32_t u, uint32_t v, const glm::vec3& targetPos) -> bool
		{
			for (uint32_t fIdx : verts[u].Faces)
			{
				const auto& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				if (tri.v[0] == v || tri.v[1] == v || tri.v[2] == v)
					continue;

				glm::vec3 p[3];
				for (int k = 0; k < 3; ++k)
					p[k] = (tri.v[k] == u) ? targetPos : verts[tri.v[k]].Position;

				glm::vec3 newN = glm::cross(p[1] - p[0], p[2] - p[0]);
				if (glm::dot(newN, tri.Normal) <= 0.0f)
					return true;
			}

			for (uint32_t fIdx : verts[v].Faces)
			{
				const auto& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				if (tri.v[0] == u || tri.v[1] == u || tri.v[2] == u)
					continue;

				glm::vec3 p[3];
				for (int k = 0; k < 3; ++k)
					p[k] = (tri.v[k] == v) ? targetPos : verts[tri.v[k]].Position;

				glm::vec3 newN = glm::cross(p[1] - p[0], p[2] - p[0]);
				if (glm::dot(newN, tri.Normal) <= 0.0f)
					return true;
			}

			return false;
		};

		std::priority_queue<EdgeCandidate, std::vector<EdgeCandidate>, std::greater<EdgeCandidate>> pq;
		std::unordered_map<EdgeKey, uint64_t, EdgeKeyHash> edgeTimestamps;
		uint64_t nextTimestamp = 0;

		for (const auto& [edge, fList] : edgeFaces)
		{
			glm::vec3 targetPos;
			float cost = 0.0f;
			if (EvaluateEdgeCost(edge.u, edge.v, targetPos, cost))
			{
				uint64_t ts = ++nextTimestamp;
				edgeTimestamps[edge] = ts;
				pq.push({edge.u, edge.v, cost, targetPos, ts});
			}
		}

		uint32_t targetTriangles = static_cast<uint32_t>(std::ceil(options.TargetRatio * static_cast<float>(rawTriCount)));
		if (targetTriangles < 1) targetTriangles = 1;
		if (targetTriangles > originalTriangles) targetTriangles = originalTriangles;
		uint32_t activeTriangles = originalTriangles;
		float maxErrorObserved = 0.0f;

		while (!pq.empty() && activeTriangles > targetTriangles)
		{
			EdgeCandidate cand = pq.top();
			pq.pop();

			uint32_t u = cand.u;
			uint32_t v = cand.v;

			if (!verts[u].Valid || !verts[v].Valid)
				continue;

			EdgeKey ek{std::min(u, v), std::max(u, v)};
			auto itTs = edgeTimestamps.find(ek);
			if (itTs == edgeTimestamps.end() || itTs->second != cand.Timestamp)
				continue;

			if (cand.Cost > options.MaxError)
				break;

			if (options.CheckNormalFlip && CheckNormalFlipping(u, v, cand.TargetPos))
				continue;

			maxErrorObserved = std::max(maxErrorObserved, cand.Cost);

			glm::vec3 diff = verts[v].Position - verts[u].Position;
			float d2 = glm::dot(diff, diff);
			float t = 0.5f;
			if (d2 > 1e-12f)
			{
				t = glm::clamp(glm::dot(cand.TargetPos - verts[u].Position, diff) / d2, 0.0f, 1.0f);
			}
			verts[u].Position = cand.TargetPos;
			glm::vec3 n = glm::mix(verts[u].Normal, verts[v].Normal, t);
			float nLen = glm::length(n);
			verts[u].Normal = (nLen > 1e-6f) ? (n / nLen) : verts[u].Normal;
			verts[u].TexCoord = glm::mix(verts[u].TexCoord, verts[v].TexCoord, t);
			verts[u].Q += verts[v].Q;
			verts[u].IsBorder = (verts[u].IsBorder || verts[v].IsBorder);
			verts[v].Valid = false;

			std::vector<uint32_t> affectedFaces;
			affectedFaces.reserve(verts[u].Faces.size() + verts[v].Faces.size());

			for (uint32_t fIdx : verts[v].Faces)
			{
				auto& tri = triangles[fIdx];
				if (tri.Deleted) continue;

				if (tri.v[0] == u || tri.v[1] == u || tri.v[2] == u)
				{
					tri.Deleted = true;
					if (activeTriangles > 0) --activeTriangles;
				}
				else
				{
					for (int k = 0; k < 3; ++k)
					{
						if (tri.v[k] == v) tri.v[k] = u;
					}
					affectedFaces.push_back(fIdx);
				}
			}

			for (uint32_t fIdx : verts[u].Faces)
			{
				auto& tri = triangles[fIdx];
				if (tri.Deleted) continue;

				if (tri.v[0] == tri.v[1] || tri.v[1] == tri.v[2] || tri.v[0] == tri.v[2])
				{
					tri.Deleted = true;
					if (activeTriangles > 0) --activeTriangles;
				}
				else
				{
					affectedFaces.push_back(fIdx);
				}
			}

			verts[u].Faces.clear();
			std::unordered_set<uint32_t> neighborVerts;
			for (uint32_t fIdx : affectedFaces)
			{
				auto& tri = triangles[fIdx];
				if (tri.Deleted) continue;

				glm::vec3 fn = glm::cross(verts[tri.v[1]].Position - verts[tri.v[0]].Position,
				                          verts[tri.v[2]].Position - verts[tri.v[0]].Position);
				float fnLen = glm::length(fn);
				if (fnLen > 1e-12f)
				{
					tri.Normal = fn / fnLen;
					verts[u].Faces.push_back(fIdx);

					for (int k = 0; k < 3; ++k)
					{
						if (tri.v[k] != u && verts[tri.v[k]].Valid)
							neighborVerts.insert(tri.v[k]);
					}
				}
				else
				{
					tri.Deleted = true;
					if (activeTriangles > 0) --activeTriangles;
				}
			}

			for (uint32_t w : neighborVerts)
			{
				EdgeKey newEk{std::min(u, w), std::max(u, w)};
				glm::vec3 newTarget;
				float newCost = 0.0f;
				if (EvaluateEdgeCost(newEk.u, newEk.v, newTarget, newCost))
				{
					uint64_t ts = ++nextTimestamp;
					edgeTimestamps[newEk] = ts;
					pq.push({newEk.u, newEk.v, newCost, newTarget, ts});
				}
			}
		}

		std::vector<int32_t> remap(verts.size(), -1);
		outResult.Vertices.clear();
		outResult.Indices.clear();

		for (const auto& tri : triangles)
		{
			if (tri.Deleted) continue;
			for (int k = 0; k < 3; ++k)
			{
				uint32_t vid = tri.v[k];
				if (remap[vid] == -1)
				{
					remap[vid] = static_cast<int32_t>(outResult.Vertices.size());
					WModelVertex mv;
					mv.Position = verts[vid].Position;
					mv.Normal = verts[vid].Normal;
					mv.TexCoord = verts[vid].TexCoord;
					outResult.Vertices.push_back(mv);
				}
				outResult.Indices.push_back(static_cast<uint32_t>(remap[vid]));
			}
		}

		outResult.OriginalTriangles = rawTriCount;
		outResult.SimplifiedTriangles = static_cast<uint32_t>(outResult.Indices.size() / 3);
		outResult.ActualRatio = rawTriCount > 0 ? (static_cast<float>(outResult.SimplifiedTriangles) / static_cast<float>(rawTriCount)) : 0.0f;
		outResult.MaxErrorObserved = maxErrorObserved;

		return true;
	}

	bool MeshSimplifier::SimplifyModelData(
		const Asset::WModelData& srcModel,
		const SimplificationOptions& options,
		Asset::WModelData& outModel,
		float* outActualRatio,
		std::string* outError)
	{
		if (srcModel.Vertices.empty() || srcModel.Indices.size() < 3)
		{
			outModel = Asset::WModelData{};
			if (outActualRatio) *outActualRatio = 0.0f;
			if (outError) *outError = "Invalid input model: empty vertex or index buffer";
			return false;
		}

		const size_t srcVCount = srcModel.Vertices.size();
		const bool hasSkin0 = (srcModel.VertexLayoutId == Asset::WModelIO::kVertexLayoutSkinned)
			&& (srcModel.SkinVertices.size() == srcVCount);
		const bool hasSkin8 = hasSkin0
			&& (srcModel.HasSkin8 || !srcModel.SkinVertices1.empty())
			&& (srcModel.SkinVertices1.size() == srcVCount);
		const bool hasTangents = (srcModel.Tangents.size() == srcVCount);
		const bool hasUv1 = (srcModel.TexCoords1.size() == srcVCount);
		const bool hasColors = (srcModel.Colors.size() == srcVCount);
		const size_t morphCount = srcModel.MorphTargets.size();

		std::vector<Asset::WModelSubmesh> srcSubmeshes;
		if (srcModel.Submeshes.empty())
		{
			Asset::WModelSubmesh single;
			single.IndexOffset = 0u;
			single.IndexCount = static_cast<uint32_t>(srcModel.Indices.size());
			single.MaterialSlot = srcModel.MaterialSlots.empty() ? -1 : 0;
			single.Bounds = srcModel.Bounds;
			srcSubmeshes.push_back(single);
		}
		else
		{
			srcSubmeshes = srcModel.Submeshes;
		}

		uint32_t rawTriCount = 0u;
		for (const auto& sub : srcSubmeshes)
		{
			if (static_cast<uint64_t>(sub.IndexOffset) + sub.IndexCount <= srcModel.Indices.size())
				rawTriCount += sub.IndexCount / 3u;
		}
		if (rawTriCount == 0u)
		{
			outModel = Asset::WModelData{};
			if (outActualRatio) *outActualRatio = 0.0f;
			if (outError) *outError = "Invalid input model: no valid triangles in submeshes";
			return false;
		}

		if (options.TargetRatio >= 1.0f)
		{
			Asset::WModelData copy = srcModel;
			outModel = std::move(copy);
			if (outActualRatio) *outActualRatio = 1.0f;
			return true;
		}

		// 1. Compute bounding box & 3D position welding grid
		glm::vec3 aabbMin(std::numeric_limits<float>::max());
		glm::vec3 aabbMax(std::numeric_limits<float>::lowest());
		for (const auto& v : srcModel.Vertices)
		{
			aabbMin = glm::min(aabbMin, v.Position);
			aabbMax = glm::max(aabbMax, v.Position);
		}
		const glm::vec3 extent = aabbMax - aabbMin;
		const float rawDiag = glm::length(extent);
		const float diag = std::isfinite(rawDiag) ? rawDiag : 1.0f;
		const float diagSq = std::max(1e-8f, diag * diag);
		const float weldEps = std::max(1e-6f, diag * 1e-5f);
		const float weldEpsSq = weldEps * weldEps;
		const float cellSize = weldEps * 2.0f;

		std::vector<ModelWedgeVertex> wedges(srcVCount);
		std::vector<ModelGeomVertex> geomVerts;
		geomVerts.reserve(srcVCount);

		std::unordered_map<uint64_t, int32_t> cellHead;
		cellHead.reserve(srcVCount);
		std::vector<int32_t> nextGeomInCell;
		nextGeomInCell.reserve(srcVCount);

		for (size_t vi = 0; vi < srcVCount; ++vi)
		{
			const Asset::WModelVertex& srcV = srcModel.Vertices[vi];
			ModelWedgeVertex& w = wedges[vi];
			w.Position = srcV.Position;
			w.Normal = SafeNormalizeVec3(srcV.Normal, glm::vec3(0.0f, 1.0f, 0.0f));
			w.TexCoord = srcV.TexCoord;
			if (hasTangents)
			{
				const glm::vec4& st = srcModel.Tangents[vi];
				const float handedness = (st.w < 0.0f) ? -1.0f : 1.0f;
				glm::vec3 ortho = glm::vec3(st) - w.Normal * glm::dot(w.Normal, glm::vec3(st));
				const float oLen = glm::length(ortho);
				if (std::isfinite(oLen) && oLen > 1e-6f)
					w.Tangent = glm::vec4(ortho / oLen, handedness);
				else
					w.Tangent = BlendAndOrthogonalizeTangent(
						glm::vec4(1.0f, 0.0f, 0.0f, handedness),
						glm::vec4(1.0f, 0.0f, 0.0f, handedness),
						w.Normal, 0.0f);
			}
			if (hasUv1) w.TexCoord1 = srcModel.TexCoords1[vi];
			if (hasColors) w.Color = srcModel.Colors[vi];
			if (hasSkin0)
			{
				const Asset::WModelSkinVertex zeroSkin{};
				NormalizeSingleSkin(
					srcModel.SkinVertices[vi],
					hasSkin8 ? srcModel.SkinVertices1[vi] : zeroSkin,
					hasSkin8,
					w.Skin0, w.Skin1, w.DominantBone);
			}

			const int64_t cx = static_cast<int64_t>(std::floor(srcV.Position.x / cellSize));
			const int64_t cy = static_cast<int64_t>(std::floor(srcV.Position.y / cellSize));
			const int64_t cz = static_cast<int64_t>(std::floor(srcV.Position.z / cellSize));

			int32_t matchedGeom = -1;
			float bestDistSq = weldEpsSq;
			for (int64_t dz = -1; dz <= 1; ++dz)
			{
				for (int64_t dy = -1; dy <= 1; ++dy)
				{
					for (int64_t dx = -1; dx <= 1; ++dx)
					{
						auto it = cellHead.find(SpatialCellHash(cx + dx, cy + dy, cz + dz));
						if (it == cellHead.end())
							continue;
						for (int32_t g = it->second; g != -1; g = nextGeomInCell[static_cast<size_t>(g)])
						{
							const glm::vec3 diff = geomVerts[static_cast<size_t>(g)].Position - srcV.Position;
							const float d2 = glm::dot(diff, diff);
							if (d2 < bestDistSq)
							{
								bestDistSq = d2;
								matchedGeom = g;
							}
						}
					}
				}
			}

			if (matchedGeom < 0)
			{
				matchedGeom = static_cast<int32_t>(geomVerts.size());
				ModelGeomVertex gv;
				gv.Position = srcV.Position;
				geomVerts.push_back(std::move(gv));

				const uint64_t key = SpatialCellHash(cx, cy, cz);
				auto itHead = cellHead.find(key);
				const int32_t prevHead = (itHead != cellHead.end()) ? itHead->second : -1;
				nextGeomInCell.push_back(prevHead);
				cellHead[key] = matchedGeom;
			}

			w.GeomId = static_cast<uint32_t>(matchedGeom);
			geomVerts[static_cast<size_t>(matchedGeom)].Wedges.push_back(static_cast<uint32_t>(vi));
		}

		std::vector<uint8_t> morphHasPos(morphCount, 0u);
		std::vector<uint8_t> morphHasNorm(morphCount, 0u);
		std::vector<uint8_t> morphHasTan(morphCount, 0u);
		bool anyMorphPos = false;
		bool anyMorphNorm = false;
		bool anyMorphTan = false;
		for (size_t m = 0; m < morphCount; ++m)
		{
			const auto& mt = srcModel.MorphTargets[m];
			if (mt.PositionDeltas.size() == srcVCount) { morphHasPos[m] = 1u; anyMorphPos = true; }
			if (mt.NormalDeltas.size() == srcVCount) { morphHasNorm[m] = 1u; anyMorphNorm = true; }
			if (mt.TangentDeltas.size() == srcVCount) { morphHasTan[m] = 1u; anyMorphTan = true; }
		}
		std::vector<glm::vec3> morphPosPool;
		std::vector<glm::vec3> morphNormPool;
		std::vector<glm::vec3> morphTanPool;
		if (anyMorphPos)
		{
			morphPosPool.assign(srcVCount * morphCount, glm::vec3(0.0f));
			for (size_t m = 0; m < morphCount; ++m)
				if (morphHasPos[m])
					for (size_t vi = 0; vi < srcVCount; ++vi)
						morphPosPool[vi * morphCount + m] = srcModel.MorphTargets[m].PositionDeltas[vi];
		}
		if (anyMorphNorm)
		{
			morphNormPool.assign(srcVCount * morphCount, glm::vec3(0.0f));
			for (size_t m = 0; m < morphCount; ++m)
				if (morphHasNorm[m])
					for (size_t vi = 0; vi < srcVCount; ++vi)
						morphNormPool[vi * morphCount + m] = srcModel.MorphTargets[m].NormalDeltas[vi];
		}
		if (anyMorphTan)
		{
			morphTanPool.assign(srcVCount * morphCount, glm::vec3(0.0f));
			for (size_t m = 0; m < morphCount; ++m)
				if (morphHasTan[m])
					for (size_t vi = 0; vi < srcVCount; ++vi)
						morphTanPool[vi * morphCount + m] = srcModel.MorphTargets[m].TangentDeltas[vi];
		}

		// 2. Build triangles per submesh & accumulate quadrics onto welded geometric vertices
		std::vector<ModelTriangle> triangles;
		triangles.reserve(rawTriCount);
		std::vector<uint32_t> submeshActiveTris(srcSubmeshes.size(), 0u);
		std::vector<uint32_t> submeshInitialTris(srcSubmeshes.size(), 0u);

		for (uint32_t subIdx = 0; subIdx < static_cast<uint32_t>(srcSubmeshes.size()); ++subIdx)
		{
			const auto& sub = srcSubmeshes[subIdx];
			if (static_cast<uint64_t>(sub.IndexOffset) + sub.IndexCount > srcModel.Indices.size())
				continue;

			const uint32_t triCount = sub.IndexCount / 3u;
			for (uint32_t t = 0; t < triCount; ++t)
			{
				const uint32_t i0 = srcModel.Indices[sub.IndexOffset + t * 3u + 0u];
				const uint32_t i1 = srcModel.Indices[sub.IndexOffset + t * 3u + 1u];
				const uint32_t i2 = srcModel.Indices[sub.IndexOffset + t * 3u + 2u];

				if (i0 >= srcVCount || i1 >= srcVCount || i2 >= srcVCount)
					continue;
				if (i0 == i1 || i1 == i2 || i0 == i2)
					continue;

				const uint32_t g0 = wedges[i0].GeomId;
				const uint32_t g1 = wedges[i1].GeomId;
				const uint32_t g2 = wedges[i2].GeomId;
				if (g0 == g1 || g1 == g2 || g0 == g2)
					continue;

				const glm::vec3& p0 = geomVerts[g0].Position;
				const glm::vec3& p1 = geomVerts[g1].Position;
				const glm::vec3& p2 = geomVerts[g2].Position;
				glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
				const float len = glm::length(fn);
				if (!std::isfinite(len) || len < 1e-12f)
					continue;

				fn /= len;
				const double d = -glm::dot(fn, p0);
				const SymmetricMatrix Kp(fn.x, fn.y, fn.z, d);

				const uint32_t triIdx = static_cast<uint32_t>(triangles.size());
				ModelTriangle tri;
				tri.v[0] = i0; tri.v[1] = i1; tri.v[2] = i2;
				tri.g[0] = g0; tri.g[1] = g1; tri.g[2] = g2;
				tri.SubmeshIdx = subIdx;
				tri.Normal = fn;
				triangles.push_back(tri);

				++submeshActiveTris[subIdx];
				++submeshInitialTris[subIdx];

				for (int k = 0; k < 3; ++k)
				{
					ModelGeomVertex& gv = geomVerts[tri.g[k]];
					gv.Q += Kp;
					gv.Faces.push_back(triIdx);
					if (gv.FirstSubmesh < 0)
						gv.FirstSubmesh = static_cast<int32_t>(subIdx);
					else if (gv.FirstSubmesh != static_cast<int32_t>(subIdx))
						gv.IsMaterialBorder = true;
				}
			}
		}

		const uint32_t originalTriangles = static_cast<uint32_t>(triangles.size());
		if (originalTriangles == 0u)
		{
			outModel = srcModel;
			outModel.Indices.clear();
			outModel.Vertices.clear();
			outModel.SkinVertices.clear();
			outModel.SkinVertices1.clear();
			outModel.Tangents.clear();
			outModel.TexCoords1.clear();
			outModel.Colors.clear();
			for (auto& sub : outModel.Submeshes)
			{
				sub.IndexOffset = 0u;
				sub.IndexCount = 0u;
			}
			if (outActualRatio) *outActualRatio = 0.0f;
			return true;
		}
		// 3. Identify geometric borders (in welded position-ID space) and material boundaries
		std::unordered_map<EdgeKey, std::vector<uint32_t>, EdgeKeyHash> edgeFaces;
		edgeFaces.reserve(triangles.size() * 3u);
		for (uint32_t ti = 0; ti < originalTriangles; ++ti)
		{
			const ModelTriangle& tri = triangles[ti];
			for (int e = 0; e < 3; ++e)
			{
				const uint32_t a = tri.g[e];
				const uint32_t b = tri.g[(e + 1) % 3];
				edgeFaces[{ std::min(a, b), std::max(a, b) }].push_back(ti);
			}
		}

		for (const auto& [edge, fList] : edgeFaces)
		{
			if (fList.size() == 1u)
			{
				geomVerts[edge.u].IsGeomBorder = true;
				geomVerts[edge.v].IsGeomBorder = true;

				if (options.PreserveBorders)
				{
					const glm::vec3& fn = triangles[fList[0]].Normal;
					const glm::vec3& pU = geomVerts[edge.u].Position;
					const glm::vec3& pV = geomVerts[edge.v].Position;
					glm::vec3 edgeDir = pV - pU;
					const float eLen = glm::length(edgeDir);
					if (eLen > 1e-12f)
					{
						edgeDir /= eLen;
						glm::vec3 bn = glm::cross(edgeDir, fn);
						const float bnLen = glm::length(bn);
						if (bnLen > 1e-12f)
						{
							bn /= bnLen;
							const double bd = -glm::dot(bn, pU);
							SymmetricMatrix bKp(bn.x, bn.y, bn.z, bd);
							for (int k = 0; k < 10; ++k)
								bKp.m[k] *= 1000.0;
							geomVerts[edge.u].Q += bKp;
							geomVerts[edge.v].Q += bKp;
						}
					}
				}
			}
			else if (fList.size() >= 2u)
			{
				const uint32_t sub0 = triangles[fList[0]].SubmeshIdx;
				for (size_t i = 1; i < fList.size(); ++i)
				{
					if (triangles[fList[i]].SubmeshIdx != sub0)
					{
						geomVerts[edge.u].IsMaterialBorder = true;
						geomVerts[edge.v].IsMaterialBorder = true;
						break;
					}
				}
			}
		}

		constexpr float kCos45 = 0.7071067811865475f;
		std::vector<uint32_t> evalSharedFaces;
		evalSharedFaces.reserve(16);

		auto CollectSharedFaces = [&](uint32_t gU, uint32_t gV, std::vector<uint32_t>& outShared)
		{
			outShared.clear();
			for (uint32_t fIdx : geomVerts[gU].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted)
					continue;
				if (tri.g[0] == gV || tri.g[1] == gV || tri.g[2] == gV)
					outShared.push_back(fIdx);
			}
		};

		auto EvaluateModelEdgeCost = [&](
			uint32_t rawU, uint32_t rawV,
			uint32_t& outSurv, uint32_t& outRem,
			glm::vec3& outTargetPos, float& outCost) -> bool
		{
			if (!geomVerts[rawU].Valid || !geomVerts[rawV].Valid)
				return false;

			CollectSharedFaces(rawU, rawV, evalSharedFaces);
			if (evalSharedFaces.empty())
				return false;

			const bool matU = geomVerts[rawU].IsMaterialBorder;
			const bool matV = geomVerts[rawV].IsMaterialBorder;
			const bool geoU = geomVerts[rawU].IsGeomBorder;
			const bool geoV = geomVerts[rawV].IsGeomBorder;

			// Strictly lock cross-submesh material boundaries
			if (matU && matV)
				return false;
			if ((matU && geoV) || (matV && geoU))
				return false;

			const bool isGeomBoundaryEdge = (evalSharedFaces.size() == 1u);
			if (options.PreserveBorders && geoU && geoV && !isGeomBoundaryEdge)
				return false;

			bool pinToSurv = false;
			if (matU)
			{
				outSurv = rawU; outRem = rawV; pinToSurv = true;
			}
			else if (matV)
			{
				outSurv = rawV; outRem = rawU; pinToSurv = true;
			}
			else if (options.PreserveBorders && geoU && !geoV)
			{
				outSurv = rawU; outRem = rawV; pinToSurv = true;
			}
			else if (options.PreserveBorders && geoV && !geoU)
			{
				outSurv = rawV; outRem = rawU; pinToSurv = true;
			}
			else if (geomVerts[rawU].Wedges.size() > 1u && geomVerts[rawV].Wedges.size() == 1u)
			{
				outSurv = rawU; outRem = rawV; pinToSurv = true;
			}
			else if (geomVerts[rawV].Wedges.size() > 1u && geomVerts[rawU].Wedges.size() == 1u)
			{
				outSurv = rawV; outRem = rawU; pinToSurv = true;
			}
			else
			{
				outSurv = rawU; outRem = rawV; pinToSurv = false;
			}

			const glm::vec3 pU = geomVerts[outSurv].Position;
			const glm::vec3 pV = geomVerts[outRem].Position;
			const glm::vec3 pMid = 0.5f * (pU + pV);
			const glm::vec3 edgeVec = pV - pU;
			const float edgeLenSq = glm::dot(edgeVec, edgeVec);
			const float edgeLen = std::sqrt(edgeLenSq);

			bool hasSeamU = false;
			bool hasSeamV = false;
			bool sharedUvDiscontinuity = false;
			bool hasHardCreaseAtEndpoint = false;
			bool hasHardDihedralOrEdge = false;
			float minNormalDot = 1.0f;
			bool hasSkinBoundary = false;
			float maxSkinDiff = 0.0f;

			const auto& wedgesU = geomVerts[outSurv].Wedges;
			const auto& wedgesV = geomVerts[outRem].Wedges;
			if (wedgesU.size() > 1u)
			{
				const ModelWedgeVertex& ref = wedges[wedgesU[0]];
				for (size_t i = 1; i < wedgesU.size(); ++i)
				{
					const ModelWedgeVertex& cur = wedges[wedgesU[i]];
					const glm::vec2 duv = cur.TexCoord - ref.TexCoord;
					const glm::vec2 duv1 = hasUv1 ? (cur.TexCoord1 - ref.TexCoord1) : glm::vec2(0.0f);
					if (glm::dot(duv, duv) > 1e-8f || glm::dot(duv1, duv1) > 1e-8f)
						hasSeamU = true;
					const float nd = glm::dot(cur.Normal, ref.Normal);
					if (nd < kCos45)
					{
						hasHardCreaseAtEndpoint = true;
						minNormalDot = std::min(minNormalDot, nd);
					}
					if (hasSkin0 && cur.DominantBone != ref.DominantBone)
					{
						hasSkinBoundary = true;
						maxSkinDiff = std::max(maxSkinDiff,
							ComputeSkinWeightL1Diff(cur.Skin0, cur.Skin1, ref.Skin0, ref.Skin1, hasSkin8));
					}
				}
			}
			if (wedgesV.size() > 1u)
			{
				const ModelWedgeVertex& ref = wedges[wedgesV[0]];
				for (size_t i = 1; i < wedgesV.size(); ++i)
				{
					const ModelWedgeVertex& cur = wedges[wedgesV[i]];
					const glm::vec2 duv = cur.TexCoord - ref.TexCoord;
					const glm::vec2 duv1 = hasUv1 ? (cur.TexCoord1 - ref.TexCoord1) : glm::vec2(0.0f);
					if (glm::dot(duv, duv) > 1e-8f || glm::dot(duv1, duv1) > 1e-8f)
						hasSeamV = true;
					const float nd = glm::dot(cur.Normal, ref.Normal);
					if (nd < kCos45)
					{
						hasHardCreaseAtEndpoint = true;
						minNormalDot = std::min(minNormalDot, nd);
					}
					if (hasSkin0 && cur.DominantBone != ref.DominantBone)
					{
						hasSkinBoundary = true;
						maxSkinDiff = std::max(maxSkinDiff,
							ComputeSkinWeightL1Diff(cur.Skin0, cur.Skin1, ref.Skin0, ref.Skin1, hasSkin8));
					}
				}
			}

			uint32_t firstWedgeU = UINT32_MAX;
			uint32_t firstWedgeV = UINT32_MAX;
			for (size_t fi = 0; fi < evalSharedFaces.size(); ++fi)
			{
				const ModelTriangle& tri = triangles[evalSharedFaces[fi]];
				uint32_t wu = 0u, wv = 0u;
				for (int k = 0; k < 3; ++k)
				{
					if (tri.g[k] == outSurv) wu = tri.v[k];
					else if (tri.g[k] == outRem) wv = tri.v[k];
				}
				if (fi == 0u)
				{
					firstWedgeU = wu;
					firstWedgeV = wv;
				}
				else
				{
					if (wu != firstWedgeU)
					{
						const glm::vec2 duv = wedges[wu].TexCoord - wedges[firstWedgeU].TexCoord;
						const glm::vec2 duv1 = hasUv1 ? (wedges[wu].TexCoord1 - wedges[firstWedgeU].TexCoord1) : glm::vec2(0.0f);
						if (glm::dot(duv, duv) > 1e-8f || glm::dot(duv1, duv1) > 1e-8f)
							sharedUvDiscontinuity = true;
					}
					if (wv != firstWedgeV)
					{
						const glm::vec2 duv = wedges[wv].TexCoord - wedges[firstWedgeV].TexCoord;
						const glm::vec2 duv1 = hasUv1 ? (wedges[wv].TexCoord1 - wedges[firstWedgeV].TexCoord1) : glm::vec2(0.0f);
						if (glm::dot(duv, duv) > 1e-8f || glm::dot(duv1, duv1) > 1e-8f)
							sharedUvDiscontinuity = true;
					}
					const float faceDot = glm::dot(tri.Normal, triangles[evalSharedFaces[0]].Normal);
					if (faceDot < kCos45)
					{
						hasHardDihedralOrEdge = true;
						minNormalDot = std::min(minNormalDot, faceDot);
					}
				}
				const float edgeNormalDot = glm::dot(wedges[wu].Normal, wedges[wv].Normal);
				if (edgeNormalDot < kCos45)
				{
					hasHardDihedralOrEdge = true;
					minNormalDot = std::min(minNormalDot, edgeNormalDot);
				}
				if (hasSkin0 && wedges[wu].DominantBone != wedges[wv].DominantBone)
				{
					hasSkinBoundary = true;
					maxSkinDiff = std::max(maxSkinDiff, ComputeSkinWeightL1Diff(
						wedges[wu].Skin0, wedges[wu].Skin1,
						wedges[wv].Skin0, wedges[wv].Skin1, hasSkin8));
				}
			}

			const bool bothOnUvSeam = hasSeamU && hasSeamV;
			const bool anyOnUvSeam = hasSeamU || hasSeamV || sharedUvDiscontinuity;
			const bool isHardNormalEdge = hasHardCreaseAtEndpoint || hasHardDihedralOrEdge;

			SymmetricMatrix Q = geomVerts[outSurv].Q + geomVerts[outRem].Q;

			const float seamPlaneWeight = (sharedUvDiscontinuity || bothOnUvSeam)
				? options.UvSeamWeight
				: (isHardNormalEdge ? options.NormalHardEdgeWeight : 0.0f);
			if (seamPlaneWeight > 0.0f && edgeLen > 1e-12f)
			{
				const glm::vec3 edgeDir = edgeVec / edgeLen;
				for (uint32_t fIdx : evalSharedFaces)
				{
					glm::vec3 bn = glm::cross(edgeDir, triangles[fIdx].Normal);
					const float bnLen = glm::length(bn);
					if (bnLen > 1e-12f)
					{
						bn /= bnLen;
						const double bd = -glm::dot(bn, pU);
						SymmetricMatrix sKp(bn.x, bn.y, bn.z, bd);
						for (int k = 0; k < 10; ++k)
							sKp.m[k] *= static_cast<double>(seamPlaneWeight);
						Q += sKp;
					}
				}
			}

			double qErr = 0.0;
			if (pinToSurv)
			{
				outTargetPos = pU;
				qErr = std::max(0.0, Q.Evaluate(pU));
			}
			else
			{
				const double eU = Q.Evaluate(pU);
				const double eV = Q.Evaluate(pV);
				const double eM = Q.Evaluate(pMid);
				double minE = eU;
				outTargetPos = pU;
				if (eV < minE) { minE = eV; outTargetPos = pV; }
				if (eM < minE) { minE = eM; outTargetPos = pMid; }
				qErr = std::max(0.0, minE);
			}

			double penalty = 0.0;
			const double scaleFactor = static_cast<double>(std::max(edgeLenSq, diagSq * 0.0025f));

			if (geomVerts[outSurv].IsMaterialBorder)
				penalty += 25.0;

			if (options.PreserveBorders)
			{
				if (isGeomBoundaryEdge)
					penalty += 50.0;
				else if (geomVerts[outSurv].IsGeomBorder)
					penalty += 100.0;
			}

			if (anyOnUvSeam && options.UvSeamWeight > 0.0f)
			{
				const double uvFactor = (sharedUvDiscontinuity || bothOnUvSeam) ? 1.0 : 0.25;
				penalty += static_cast<double>(options.UvSeamWeight) * uvFactor * scaleFactor;
			}

			if (isHardNormalEdge && options.NormalHardEdgeWeight > 0.0f)
			{
				const double hardStrength = std::clamp(static_cast<double>(1.0f - minNormalDot), 0.3, 1.5);
				const double hardFactor = (pinToSurv && !hasHardDihedralOrEdge) ? 0.25 : 1.0;
				penalty += static_cast<double>(options.NormalHardEdgeWeight) * hardStrength * hardFactor * scaleFactor;
			}

			if (hasSkinBoundary && options.SkinInfluencePenalty > 0.0f)
			{
				const double skinStrength = 0.5 + 0.5 * static_cast<double>(maxSkinDiff);
				penalty += static_cast<double>(options.SkinInfluencePenalty) * skinStrength * scaleFactor;
			}

			outCost = static_cast<float>(qErr + penalty);
			return true;
		};

		auto CheckModelNormalFlipping = [&](uint32_t gU, uint32_t gV, const glm::vec3& targetPos) -> bool
		{
			for (uint32_t fIdx : geomVerts[gU].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				if (tri.g[0] == gV || tri.g[1] == gV || tri.g[2] == gV)
					continue;

				glm::vec3 p[3];
				for (int k = 0; k < 3; ++k)
					p[k] = (tri.g[k] == gU) ? targetPos : geomVerts[tri.g[k]].Position;

				const glm::vec3 newN = glm::cross(p[1] - p[0], p[2] - p[0]);
				const float nLenSq = glm::dot(newN, newN);
				if (nLenSq < 1e-24f || glm::dot(newN, tri.Normal) <= 0.0f)
					return true;
			}

			for (uint32_t fIdx : geomVerts[gV].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				if (tri.g[0] == gU || tri.g[1] == gU || tri.g[2] == gU)
					continue;

				glm::vec3 p[3];
				for (int k = 0; k < 3; ++k)
					p[k] = (tri.g[k] == gV) ? targetPos : geomVerts[tri.g[k]].Position;

				const glm::vec3 newN = glm::cross(p[1] - p[0], p[2] - p[0]);
				const float nLenSq = glm::dot(newN, newN);
				if (nLenSq < 1e-24f || glm::dot(newN, tri.Normal) <= 0.0f)
					return true;
			}

			return false;
		};

		std::priority_queue<EdgeCandidate, std::vector<EdgeCandidate>, std::greater<EdgeCandidate>> pq;
		std::unordered_map<EdgeKey, uint64_t, EdgeKeyHash> edgeTimestamps;
		edgeTimestamps.reserve(triangles.size() * 2u);
		uint64_t nextTimestamp = 0u;

		std::vector<EdgeKey> sortedEdges;
		sortedEdges.reserve(edgeFaces.size());
		for (const auto& [edge, fList] : edgeFaces)
		{
			(void)fList;
			sortedEdges.push_back(edge);
		}
		std::sort(sortedEdges.begin(), sortedEdges.end(), [](const EdgeKey& a, const EdgeKey& b)
		{
			return (a.u != b.u) ? (a.u < b.u) : (a.v < b.v);
		});

		for (const EdgeKey& edge : sortedEdges)
		{
			uint32_t surv = 0u, rem = 0u;
			glm::vec3 targetPos{ 0.0f };
			float cost = 0.0f;
			if (EvaluateModelEdgeCost(edge.u, edge.v, surv, rem, targetPos, cost))
			{
				const EdgeKey ek{ std::min(surv, rem), std::max(surv, rem) };
				const uint64_t ts = ++nextTimestamp;
				edgeTimestamps[ek] = ts;
				pq.push({ surv, rem, cost, targetPos, ts });
			}
		}

		uint32_t targetTriangles = static_cast<uint32_t>(std::ceil(options.TargetRatio * static_cast<float>(rawTriCount)));
		uint32_t minSubmeshFloor = 0u;
		for (uint32_t c : submeshInitialTris)
			if (c > 0u) ++minSubmeshFloor;
		minSubmeshFloor = std::max(1u, minSubmeshFloor);
		if (targetTriangles < minSubmeshFloor) targetTriangles = minSubmeshFloor;
		if (targetTriangles > originalTriangles) targetTriangles = originalTriangles;
		uint32_t activeTriangles = originalTriangles;

		std::vector<uint32_t> sharedFaces;
		std::vector<uint32_t> neighborsU;
		std::vector<uint32_t> neighborsV;
		std::vector<uint32_t> affectedFaces;
		std::vector<uint32_t> neighborGeoms;
		std::vector<uint32_t> deletedSubCounts(srcSubmeshes.size(), 0u);
		std::vector<uint32_t> touchedSubs;
		struct WedgePairLink { uint32_t wU; uint32_t wV; };
		std::vector<WedgePairLink> sharedLinks;
		std::vector<uint32_t> activeWedgesV;
		std::vector<uint32_t> pairedUs;
		std::vector<uint32_t> mergedWUList;

		while (!pq.empty() && activeTriangles > targetTriangles)
		{
			const EdgeCandidate cand = pq.top();
			pq.pop();

			const uint32_t u = cand.u;
			const uint32_t v = cand.v;
			if (!geomVerts[u].Valid || !geomVerts[v].Valid)
				continue;

			const EdgeKey ek{ std::min(u, v), std::max(u, v) };
			auto itTs = edgeTimestamps.find(ek);
			if (itTs == edgeTimestamps.end() || itTs->second != cand.Timestamp)
				continue;

			if (cand.Cost > options.MaxError)
				break;

			CollectSharedFaces(u, v, sharedFaces);
			if (sharedFaces.empty())
				continue;

			touchedSubs.clear();
			bool wouldVanishSubmesh = false;
			for (uint32_t fIdx : sharedFaces)
			{
				const uint32_t sIdx = triangles[fIdx].SubmeshIdx;
				if (deletedSubCounts[sIdx] == 0u)
					touchedSubs.push_back(sIdx);
				++deletedSubCounts[sIdx];
			}
			for (uint32_t sIdx : touchedSubs)
			{
				if (submeshActiveTris[sIdx] <= deletedSubCounts[sIdx])
					wouldVanishSubmesh = true;
			}
			if (wouldVanishSubmesh)
			{
				for (uint32_t sIdx : touchedSubs) deletedSubCounts[sIdx] = 0u;
				continue;
			}

			neighborsU.clear();
			for (uint32_t fIdx : geomVerts[u].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				for (int k = 0; k < 3; ++k)
				{
					const uint32_t g = tri.g[k];
					if (g != u && g != v && std::find(neighborsU.begin(), neighborsU.end(), g) == neighborsU.end())
						neighborsU.push_back(g);
				}
			}
			neighborsV.clear();
			uint32_t commonNeighborCount = 0u;
			for (uint32_t fIdx : geomVerts[v].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				for (int k = 0; k < 3; ++k)
				{
					const uint32_t g = tri.g[k];
					if (g != u && g != v && std::find(neighborsV.begin(), neighborsV.end(), g) == neighborsV.end())
					{
						neighborsV.push_back(g);
						if (std::find(neighborsU.begin(), neighborsU.end(), g) != neighborsU.end())
							++commonNeighborCount;
					}
				}
			}
			if (commonNeighborCount > static_cast<uint32_t>(sharedFaces.size()))
			{
				for (uint32_t sIdx : touchedSubs) deletedSubCounts[sIdx] = 0u;
				continue;
			}

			if (options.CheckNormalFlip && CheckModelNormalFlipping(u, v, cand.TargetPos))
			{
				for (uint32_t sIdx : touchedSubs) deletedSubCounts[sIdx] = 0u;
				continue;
			}

			for (uint32_t sIdx : touchedSubs)
			{
				submeshActiveTris[sIdx] -= deletedSubCounts[sIdx];
				deletedSubCounts[sIdx] = 0u;
			}

			const glm::vec3 diff = geomVerts[v].Position - geomVerts[u].Position;
			const float d2 = glm::dot(diff, diff);
			float t = 0.0f;
			if (d2 > 1e-12f)
				t = glm::clamp(glm::dot(cand.TargetPos - geomVerts[u].Position, diff) / d2, 0.0f, 1.0f);

			sharedLinks.clear();
			for (uint32_t fIdx : sharedFaces)
			{
				ModelTriangle& tri = triangles[fIdx];
				uint32_t wu = 0u, wv = 0u;
				for (int k = 0; k < 3; ++k)
				{
					if (tri.g[k] == u) wu = tri.v[k];
					else if (tri.g[k] == v) wv = tri.v[k];
				}
				bool exists = false;
				for (const auto& lk : sharedLinks)
				{
					if (lk.wU == wu && lk.wV == wv) { exists = true; break; }
				}
				if (!exists)
					sharedLinks.push_back({ wu, wv });
				tri.Deleted = true;
				if (activeTriangles > 0u) --activeTriangles;
			}

			activeWedgesV.clear();
			for (uint32_t fIdx : geomVerts[v].Faces)
			{
				const ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				for (int k = 0; k < 3; ++k)
				{
					if (tri.g[k] == v)
					{
						const uint32_t wv = tri.v[k];
						if (std::find(activeWedgesV.begin(), activeWedgesV.end(), wv) == activeWedgesV.end())
							activeWedgesV.push_back(wv);
					}
				}
			}

			mergedWUList.clear();
			for (uint32_t wv : activeWedgesV)
			{
				pairedUs.clear();
				for (const auto& lk : sharedLinks)
				{
					if (lk.wV == wv)
						pairedUs.push_back(lk.wU);
				}

				if (pairedUs.size() == 1u)
				{
					const uint32_t wu = pairedUs[0];
					const bool wuAlreadyMerged = (std::find(mergedWUList.begin(), mergedWUList.end(), wu) != mergedWUList.end());
					if (!wuAlreadyMerged)
					{
						mergedWUList.push_back(wu);
						if (t > 0.0f)
						{
							ModelWedgeVertex& dst = wedges[wu];
							const ModelWedgeVertex& src = wedges[wv];
							dst.Normal = SafeNormalizeVec3(glm::mix(dst.Normal, src.Normal, t), dst.Normal);
							dst.TexCoord = glm::mix(dst.TexCoord, src.TexCoord, t);
							if (hasTangents)
								dst.Tangent = BlendAndOrthogonalizeTangent(dst.Tangent, src.Tangent, dst.Normal, t);
							if (hasUv1)
								dst.TexCoord1 = glm::mix(dst.TexCoord1, src.TexCoord1, t);
							if (hasColors)
								dst.Color = glm::mix(dst.Color, src.Color, t);
							if (hasSkin0)
								BlendSkins(dst.Skin0, dst.Skin1, src.Skin0, src.Skin1, t, hasSkin8,
									dst.Skin0, dst.Skin1, dst.DominantBone);
							if (anyMorphPos)
							{
								for (size_t m = 0; m < morphCount; ++m)
									if (morphHasPos[m])
										morphPosPool[wu * morphCount + m] = glm::mix(
											morphPosPool[wu * morphCount + m], morphPosPool[wv * morphCount + m], t);
							}
							if (anyMorphNorm)
							{
								for (size_t m = 0; m < morphCount; ++m)
									if (morphHasNorm[m])
										morphNormPool[wu * morphCount + m] = glm::mix(
											morphNormPool[wu * morphCount + m], morphNormPool[wv * morphCount + m], t);
							}
							if (anyMorphTan)
							{
								for (size_t m = 0; m < morphCount; ++m)
									if (morphHasTan[m])
										morphTanPool[wu * morphCount + m] = glm::mix(
											morphTanPool[wu * morphCount + m], morphTanPool[wv * morphCount + m], t);
							}
						}
						for (uint32_t fIdx : geomVerts[v].Faces)
						{
							ModelTriangle& tri = triangles[fIdx];
							if (tri.Deleted) continue;
							for (int k = 0; k < 3; ++k)
							{
								if (tri.g[k] == v && tri.v[k] == wv)
									tri.v[k] = wu;
							}
						}
					}
					else
					{
						wedges[wv].GeomId = u;
						wedges[wv].Position = cand.TargetPos;
						geomVerts[u].Wedges.push_back(wv);
					}
				}
				else if (pairedUs.size() > 1u)
				{
					for (uint32_t fIdx : geomVerts[v].Faces)
					{
						ModelTriangle& tri = triangles[fIdx];
						if (tri.Deleted) continue;
						for (int k = 0; k < 3; ++k)
						{
							if (tri.g[k] != v || tri.v[k] != wv)
								continue;
							glm::vec2 avgOtherUv(0.0f);
							int otherCnt = 0;
							for (int ok = 0; ok < 3; ++ok)
							{
								if (ok != k)
								{
									avgOtherUv += wedges[tri.v[ok]].TexCoord;
									++otherCnt;
								}
							}
							if (otherCnt > 0) avgOtherUv /= static_cast<float>(otherCnt);
							uint32_t bestWu = pairedUs[0];
							float bestScore = std::numeric_limits<float>::max();
							for (uint32_t candWu : pairedUs)
							{
								const glm::vec2 duv = wedges[candWu].TexCoord - avgOtherUv;
								const float nPen = 1.0f - glm::dot(wedges[candWu].Normal, wedges[wv].Normal);
								const float score = glm::dot(duv, duv) + 0.1f * std::max(0.0f, nPen);
								if (score < bestScore)
								{
									bestScore = score;
									bestWu = candWu;
								}
							}
							tri.v[k] = bestWu;
						}
					}
				}
				else
				{
					int32_t identicalWu = -1;
					for (uint32_t candWu : geomVerts[u].Wedges)
					{
						const glm::vec2 duv = wedges[candWu].TexCoord - wedges[wv].TexCoord;
						const glm::vec2 duv1 = hasUv1 ? (wedges[candWu].TexCoord1 - wedges[wv].TexCoord1) : glm::vec2(0.0f);
						const glm::vec4 dcol = hasColors ? (wedges[candWu].Color - wedges[wv].Color) : glm::vec4(0.0f);
						if (glm::dot(duv, duv) < 1e-8f
							&& glm::dot(duv1, duv1) < 1e-8f
							&& glm::dot(dcol, dcol) < 1e-8f
							&& glm::dot(wedges[candWu].Normal, wedges[wv].Normal) > 0.999f
							&& wedges[candWu].DominantBone == wedges[wv].DominantBone
							&& (!hasSkin0 || ComputeSkinWeightL1Diff(wedges[candWu].Skin0, wedges[candWu].Skin1, wedges[wv].Skin0, wedges[wv].Skin1, hasSkin8) < 1e-4f))
						{
							identicalWu = static_cast<int32_t>(candWu);
							break;
						}
					}
					if (identicalWu >= 0)
					{
						const uint32_t wu = static_cast<uint32_t>(identicalWu);
						for (uint32_t fIdx : geomVerts[v].Faces)
						{
							ModelTriangle& tri = triangles[fIdx];
							if (tri.Deleted) continue;
							for (int k = 0; k < 3; ++k)
								if (tri.g[k] == v && tri.v[k] == wv) tri.v[k] = wu;
						}
					}
					else
					{
						wedges[wv].GeomId = u;
						wedges[wv].Position = cand.TargetPos;
						geomVerts[u].Wedges.push_back(wv);
					}
				}
			}

			geomVerts[u].Position = cand.TargetPos;
			geomVerts[u].Q += geomVerts[v].Q;
			geomVerts[u].IsGeomBorder = (geomVerts[u].IsGeomBorder || geomVerts[v].IsGeomBorder);
			geomVerts[u].IsMaterialBorder = (geomVerts[u].IsMaterialBorder || geomVerts[v].IsMaterialBorder);
			geomVerts[v].Valid = false;

			affectedFaces.clear();
			for (uint32_t fIdx : geomVerts[v].Faces)
			{
				ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				for (int k = 0; k < 3; ++k)
				{
					if (tri.g[k] == v)
						tri.g[k] = u;
				}
				if (tri.g[0] == tri.g[1] || tri.g[1] == tri.g[2] || tri.g[0] == tri.g[2])
				{
					tri.Deleted = true;
					if (activeTriangles > 0u) --activeTriangles;
					if (submeshActiveTris[tri.SubmeshIdx] > 0u) --submeshActiveTris[tri.SubmeshIdx];
				}
				else
				{
					affectedFaces.push_back(fIdx);
				}
			}
			for (uint32_t fIdx : geomVerts[u].Faces)
			{
				ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;
				if (tri.g[0] == tri.g[1] || tri.g[1] == tri.g[2] || tri.g[0] == tri.g[2])
				{
					tri.Deleted = true;
					if (activeTriangles > 0u) --activeTriangles;
					if (submeshActiveTris[tri.SubmeshIdx] > 0u) --submeshActiveTris[tri.SubmeshIdx];
				}
				else
				{
					affectedFaces.push_back(fIdx);
				}
			}

			geomVerts[u].Faces.clear();
			geomVerts[u].Wedges.clear();
			neighborGeoms.clear();
			for (uint32_t fIdx : affectedFaces)
			{
				ModelTriangle& tri = triangles[fIdx];
				if (tri.Deleted) continue;

				const glm::vec3 fn = glm::cross(
					geomVerts[tri.g[1]].Position - geomVerts[tri.g[0]].Position,
					geomVerts[tri.g[2]].Position - geomVerts[tri.g[0]].Position);
				const float fnLen = glm::length(fn);
				if (std::isfinite(fnLen) && fnLen > 1e-12f)
				{
					tri.Normal = fn / fnLen;
					geomVerts[u].Faces.push_back(fIdx);
					for (int k = 0; k < 3; ++k)
					{
						const uint32_t ng = tri.g[k];
						if (ng == u)
						{
							const uint32_t wu = tri.v[k];
							wedges[wu].Position = cand.TargetPos;
							if (std::find(geomVerts[u].Wedges.begin(), geomVerts[u].Wedges.end(), wu) == geomVerts[u].Wedges.end())
								geomVerts[u].Wedges.push_back(wu);
						}
						else if (geomVerts[ng].Valid
							&& std::find(neighborGeoms.begin(), neighborGeoms.end(), ng) == neighborGeoms.end())
						{
							neighborGeoms.push_back(ng);
						}
					}
				}
				else
				{
					tri.Deleted = true;
					if (activeTriangles > 0u) --activeTriangles;
					if (submeshActiveTris[tri.SubmeshIdx] > 0u) --submeshActiveTris[tri.SubmeshIdx];
				}
			}

			for (uint32_t nw : neighborGeoms)
			{
				uint32_t surv = 0u, rem = 0u;
				glm::vec3 newTarget{ 0.0f };
				float newCost = 0.0f;
				const EdgeKey newEk{ std::min(u, nw), std::max(u, nw) };
				if (EvaluateModelEdgeCost(u, nw, surv, rem, newTarget, newCost))
				{
					const uint64_t ts = ++nextTimestamp;
					edgeTimestamps[newEk] = ts;
					pq.push({ surv, rem, newCost, newTarget, ts });
				}
				else
				{
					edgeTimestamps.erase(newEk);
				}
			}
		}

		// 4. Compact surviving vertices and rebuild submeshes, extended streams, and morph targets
		std::vector<std::vector<uint32_t>> submeshTris(srcSubmeshes.size());
		for (uint32_t ti = 0; ti < originalTriangles; ++ti)
		{
			if (!triangles[ti].Deleted)
				submeshTris[triangles[ti].SubmeshIdx].push_back(ti);
		}

		Asset::WModelData result;
		result.Meta = srcModel.Meta;
		result.Flags = srcModel.Flags;
		result.VertexLayoutId = hasSkin0
			? Asset::WModelIO::kVertexLayoutSkinned
			: Asset::WModelIO::kVertexLayoutStandard;
		result.MaterialSlots = srcModel.MaterialSlots;
		result.Nodes = srcModel.Nodes;
		result.Skins = srcModel.Skins;
		result.Animations = srcModel.Animations;
		result.Collision = srcModel.Collision;
		result.HasUv1 = hasUv1;
		result.HasColors = hasColors;
		result.HasSkin8 = hasSkin8;
		result.DefaultMorphWeights = srcModel.DefaultMorphWeights;
		result.MorphTargets.resize(morphCount);
		for (size_t m = 0; m < morphCount; ++m)
			result.MorphTargets[m].Name = srcModel.MorphTargets[m].Name;

		std::vector<int32_t> remap(srcVCount, -1);
		glm::vec3 globalMin(std::numeric_limits<float>::max());
		glm::vec3 globalMax(std::numeric_limits<float>::lowest());
		bool anyGlobalVert = false;

		for (size_t sIdx = 0; sIdx < srcSubmeshes.size(); ++sIdx)
		{
			Asset::WModelSubmesh newSub;
			newSub.IndexOffset = static_cast<uint32_t>(result.Indices.size());
			newSub.MaterialSlot = srcSubmeshes[sIdx].MaterialSlot;

			glm::vec3 subMin(std::numeric_limits<float>::max());
			glm::vec3 subMax(std::numeric_limits<float>::lowest());
			bool anySubVert = false;

			for (uint32_t ti : submeshTris[sIdx])
			{
				const ModelTriangle& tri = triangles[ti];
				for (int k = 0; k < 3; ++k)
				{
					const uint32_t wid = tri.v[k];
					if (remap[wid] < 0)
					{
						remap[wid] = static_cast<int32_t>(result.Vertices.size());
						const ModelWedgeVertex& w = wedges[wid];

						Asset::WModelVertex mv;
						mv.Position = w.Position;
						mv.Normal = SafeNormalizeVec3(w.Normal, glm::vec3(0.0f, 1.0f, 0.0f));
						mv.TexCoord = w.TexCoord;
						result.Vertices.push_back(mv);

						if (hasSkin0)
						{
							Asset::WModelSkinVertex n0{}, n1{};
							int32_t dom = 0;
							NormalizeSingleSkin(w.Skin0, w.Skin1, hasSkin8, n0, n1, dom);
							result.SkinVertices.push_back(n0);
							if (hasSkin8)
								result.SkinVertices1.push_back(n1);
						}
						if (hasTangents)
							result.Tangents.push_back(w.Tangent);
						if (hasUv1)
							result.TexCoords1.push_back(w.TexCoord1);
						if (hasColors)
							result.Colors.push_back(w.Color);
						for (size_t m = 0; m < morphCount; ++m)
						{
							if (morphHasPos[m])
								result.MorphTargets[m].PositionDeltas.push_back(morphPosPool[wid * morphCount + m]);
							if (morphHasNorm[m])
								result.MorphTargets[m].NormalDeltas.push_back(morphNormPool[wid * morphCount + m]);
							if (morphHasTan[m])
								result.MorphTargets[m].TangentDeltas.push_back(morphTanPool[wid * morphCount + m]);
						}
					}

					const uint32_t outIdx = static_cast<uint32_t>(remap[wid]);
					result.Indices.push_back(outIdx);
					const glm::vec3& p = result.Vertices[outIdx].Position;
					subMin = glm::min(subMin, p);
					subMax = glm::max(subMax, p);
					globalMin = glm::min(globalMin, p);
					globalMax = glm::max(globalMax, p);
					anySubVert = true;
					anyGlobalVert = true;
				}
			}

			newSub.IndexCount = static_cast<uint32_t>(result.Indices.size()) - newSub.IndexOffset;
			newSub.Bounds = anySubVert ? Asset::WModelBounds{ subMin, subMax } : srcSubmeshes[sIdx].Bounds;
			result.Submeshes.push_back(newSub);
		}

		result.Bounds = anyGlobalVert ? Asset::WModelBounds{ globalMin, globalMax } : srcModel.Bounds;
		if (srcModel.Submeshes.empty())
		{
			Asset::WModelMeshRange mr;
			mr.FirstSubmesh = 0u;
			mr.SubmeshCount = 1u;
			mr.SkinIndex = (hasSkin0 && !result.Skins.empty()) ? 0 : -1;
			result.Meshes.push_back(mr);
		}
		else
		{
			result.Meshes = srcModel.Meshes;
		}

		const uint32_t outTris = static_cast<uint32_t>(result.Indices.size() / 3u);
		if (outActualRatio)
			*outActualRatio = (rawTriCount > 0u) ? (static_cast<float>(outTris) / static_cast<float>(rawTriCount)) : 0.0f;

		outModel = std::move(result);
		return true;
	}
}

