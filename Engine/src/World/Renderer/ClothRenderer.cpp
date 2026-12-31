#include "wldpch.h"
#include "World/Renderer/ClothRenderer.h"
#include "World/Renderer/ClothDeformer.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Renderer/MaterialSlotRuntime.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/Entity.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/Renderer3D_Internal.h"
#include "World/Physics/ClothSystem.h"
#include "World/Scene/Components.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace World
{
	namespace
	{
		constexpr uint32_t kSlots = Renderer::FramesInFlight;
		static_assert(kSlots > 1, "Previous and current cloth streams must be distinct");
		using ClothBuffer = Rhi::Handle<Rhi::Buffer>;

		bool EnabledByEnvironment(const char* name)
		{
			const char* value = std::getenv(name);
			return value && value[0] != '\0' && value[0] != '0';
		}

		Ref<Material> MakeFabric(uint32_t index)
		{
			// The existing solid BSDF evaluates Charlie microfiber sheen, anisotropic
			// GGX in the deformed tangent frame, and back-light transmission.
			struct Fabric
			{
				glm::vec3 Tint;
				float Roughness, Sheen, Anisotropy, Transmission;
			};
			static const Fabric fabrics[] = {
				{ { 0.66f, 0.15f, 0.24f }, 0.31f, 0.76f, 0.72f, 0.30f }, // silk
				{ { 0.38f, 0.57f, 0.62f }, 0.78f, 0.40f, 0.19f, 0.18f }, // cotton
				{ { 0.76f, 0.62f, 0.43f }, 0.75f, 0.48f, 0.42f, 0.29f }, // linen
				{ { 0.12f, 0.25f, 0.45f }, 0.74f, 0.37f, 0.32f, 0.08f }, // denim
				{ { 0.32f, 0.15f, 0.09f }, 0.48f, 0.12f, 0.09f, 0.02f }, // leather
				{ { 0.54f, 0.47f, 0.32f }, 0.86f, 0.30f, 0.22f, 0.10f }  // canvas
			};
			const auto& f = fabrics[index];
			auto m = MaterialLibrary::Get().CreateDefault("Cloth.Fabric." + std::to_string(index));
			m->SetBaseColor(glm::vec4(f.Tint, 1.0f));
			m->SetMetallic(0.0f);
			m->SetRoughness(f.Roughness);
			m->SetAnisotropy(f.Anisotropy);
			m->SetSheen(f.Sheen);
			m->SetSubsurface(f.Transmission);
			m->SetSubsurfaceColor(f.Tint);
			m->SetDoubleSided(true);
			return m;
		}

		// The editor and its camera preview share the published simulation.
		// Compare pixels per world unit at this particular garment, accounting
		// for both lens and distance. A small preview can still be a close-up.
		float ProjectionScale(const glm::mat4& vp, uint32_t height, const FrameMeshDraw& draw)
		{
			if (!height) return 0.f;
			const auto center = 0.5f * (draw.WorldMax + draw.WorldMin);
			const float w = (vp * glm::vec4(center, 1.f)).w;
			const float scale = glm::length(glm::vec3(vp[0].y, vp[1].y, vp[2].y));
			if (!(w > 0.f) || !(scale > 0.f)) return 0.f;
			const float pixels = 0.5f * float(height) * scale / w;
			return std::isfinite(pixels) ? pixels : 0.f;
		}

		uint32_t VisualDetail(const ClothFrame& frame, const ClothComponent& component,
			const FrameMeshDraw& draw, float pixelsPerMeter, size_t visibleControls, uint32_t previous)
		{
			const uint32_t requested = std::clamp<uint32_t>(frame.Detail, 1, MaxClothDetail);
			if (frame.Quality.Mode == ClothQualityMode::Full || requested == 1 || !pixelsPerMeter || !visibleControls)
				return requested;
			// Distance LOD and destruction budgets are independent. The
			// showcase deliberately locks camera LOD for close inspection.
			// Bound the extra samples generated after the physical surface
			// itself has already been densely subdivided by a blade.
			if (!component.AutoLod)
			{
				if (!(frame.CutSegments || frame.TornEdges) || frame.PerformancePressure<.35f) return requested;
				const float budget = float(requested);
				const float estimated = std::sqrt(16000.f/std::max(1.f,float(frame.Indices.size()/3)));
				const float ratio = glm::smoothstep(.35f,.85f,frame.PerformancePressure);
				return std::clamp(uint32_t(glm::mix(budget,std::min(estimated,budget),ratio)+.25f),1u,requested);
			}
			// Approximate projected edge length from the projected bounding sphere.
			// A hysteresis band keeps topology stable when a camera hovers at a threshold.
			float edgePx = glm::length(draw.WorldMax - draw.WorldMin) * pixelsPerMeter /
				std::sqrt(static_cast<float>(visibleControls));
			// One subdivision factor for the entire chart keeps adjacent faces
			// watertight. Raise the pixel threshold progressively only on damaged
			// cloth. Large projected edges still get the requested close-up detail.
			if (frame.CutSegments || frame.TornEdges)
			{
				const float pressure = std::clamp(frame.PerformancePressure, 0.f, 1.f);
				const float closeUp = glm::smoothstep(3.f, 8.f, ClothDeformer::MaxOffset * pixelsPerMeter);
				edgePx /= 1.f + 4.f * pressure * pressure * (1.f - closeUp);
			}
			uint32_t d = previous ? std::min(requested, previous) : requested;
			constexpr float transitions[] = { 0.0f, 1.75f, 3.5f, 6.5f, 10.f, 14.f };
			static_assert(std::size(transitions) == MaxClothDetail);
			while (d > 1 && edgePx < transitions[d - 1] * 0.85f) --d;
			while (d < requested && edgePx > transitions[d] * 1.15f) ++d;
			return d;
		}

		struct FrameSlot
		{
			struct Update
			{
				const ClothBuffer* Target;
				const uint8_t* Source;
				size_t Bytes, Offset;
			};
			Ref<Mesh> Stream;
			ClothBuffer Vertices, Extensions, Indices, Controls, Samples, Params;
			Rhi::Handle<Rhi::DescriptorSet> Set;
			std::vector<Update> Updates;
			uint64_t Generation = 0;
			uint64_t PatchLayout = 0;
			uint64_t ControlVersion = 0;
			uint64_t LastWrite = UINT64_MAX;
			uint64_t TraceRevision = 0;
			uint32_t Entity = 0, TraceCuts = 0, TraceTears = 0;
			uint32_t VertexCount = 0, UpdateCount = 0;
			float Thickness = 0.f;
			uint8_t Debug = 0;
			bool TraceReady = false;

			// Prepared topology and packed controls are owned by this garment.
			// Like Pending's slot pointers they remain stable until Dispatch.
			void Upload(const ClothBuffer& target, const void* source, size_t bytes, size_t offset = 0)
			{
				if (!bytes) return;
				if (target->GetDesc().Memory == Rhi::MemoryHint::GpuOnly)
					Updates.push_back({&target,static_cast<const uint8_t*>(source),bytes,offset});
				else target->SetData(source,bytes,offset);
			}

			void MeshReady(uint64_t serial) const
			{
				WLD_CORE_INFO("[cloth-present-mesh] frame={} id={} revision={} cuts={} tears={} ready_us={}",
					serial,Entity,TraceRevision,TraceCuts,TraceTears,
					std::chrono::duration_cast<std::chrono::microseconds>(
						std::chrono::steady_clock::now().time_since_epoch()).count());
			}

			size_t UploadControls(const std::vector<ClothDeformer::Control>& controls, size_t count,
				const ClothDeformer::ControlPages* pages, size_t& writes)
			{
				using Control = ClothDeformer::Control;
				if (pages && Controls->GetDesc().Memory!=Rhi::MemoryHint::GpuOnly)
				{
					// On GL SetData writes the slot immediately. A skipped
					// Dispatch does not discard these input-buffer writes.
					ClothDeformer::ControlPages::GLRanges ranges;
					writes = pages->PlanGLUploads(count,ControlVersion,ranges);
					size_t sent = 0;
					for (size_t i=0; i<writes; ++i)
					{
						const auto span = ranges[i];
						const size_t n = span.y-span.x;
						Controls->SetData(controls.data()+span.x,n*sizeof(Control),span.x*sizeof(Control));
						sent += n;
					}
					ControlVersion = pages->Version;
					return sent;
				}
				if (!pages || !ControlVersion)
				{
					Upload(Controls,controls.data(),count*sizeof(Control));
					ControlVersion = pages ? pages->Version : 0;
					writes = count ? 1 : 0;
					return count;
				}
				constexpr size_t width = ClothDeformer::ControlPages::Width;
				const auto& changed = pages->Changed;
				size_t sent = 0, i = 0;
				while (i<changed.size())
				{
					if (changed[i]<=ControlVersion) { ++i; continue; }
					const size_t begin = i*width;
					do { ++i; } while (i<changed.size() && changed[i]>ControlVersion);
					const size_t n = std::min(count,i*width)-begin;
					Upload(Controls,controls.data()+begin,n*sizeof(Control),begin*sizeof(Control));
					++writes;
					sent += n;
				}
				ControlVersion = pages->Version;
				return sent;
			}
		};

		// Fragmented sheets can have thousands of tiny islands. Spend the
		// bounded number of upload splits on the largest untouched regions.
		void SelectResidentSpans(std::vector<glm::uvec2>& spans, size_t stride)
		{
			constexpr size_t maxSpans = 96;
			spans.erase(std::remove_if(spans.begin(),spans.end(),[&](glm::uvec2 s) {
				return (s.y-s.x)*stride < 2048;
			}),spans.end());
			if (spans.size()<=maxSpans) return;
			std::nth_element(spans.begin(),spans.begin()+maxSpans,spans.end(),[](glm::uvec2 a, glm::uvec2 b) {
				const uint32_t x=a.y-a.x, y=b.y-b.x;
				return x==y ? a.x<b.x : x>y;
			});
			spans.resize(maxSpans);
			std::sort(spans.begin(),spans.end(),[](glm::uvec2 a, glm::uvec2 b) { return a.x<b.x; });
		}

		// Each frame slot can lag several generations. Only skip spans that
		// have stayed immutable since this slot last received the layout.
		template<class T>
		size_t UploadTopology(FrameSlot& slot, const ClothBuffer& buffer, const std::vector<T>& values,
			const std::vector<glm::uvec2>& fixed, bool resident, uint32_t& writes)
		{
			size_t from = 0, bytes = 0;
			const auto send = [&](size_t end) {
				if (end==from) return;
				const size_t size = (end-from)*sizeof(T);
				slot.Upload(buffer,values.data()+from,size,from*sizeof(T));
				bytes += size;
				++writes;
			};
			if (resident)
				for (auto span : fixed)
				{
					send(span.x);
					from=span.y;
				}
			send(values.size());
			return bytes;
		}

		struct Garment
		{
			std::array<FrameSlot, kSlots> Slots;
			ClothDeformer::Topology Topology;
			ClothDeformer::UnitPatches Patches;
			ClothDeformer::Partition Partition;
			std::vector<uint8_t> CachedRest;
			glm::vec2 MetersPerUv { 0.0f };
			std::vector<ClothDeformer::Control> Controls;
			ClothDeformer::ControlPages ControlPages;
			std::vector<Asset::WModelVertex> Coarse;
			std::vector<GpuVertexExt> CoarseExt;
			uint64_t TopologyRevision = 0, Generation = 0, LastSeen = UINT64_MAX;
			uint64_t RestRevision = 0, LastPartition = 0, LastLodChange = 0, LastBuild = UINT64_MAX;
			uint32_t SourceCount = 0, IndexCount = 0, Requested = 0, Recycled = 0;
			bool Gpu = false, Partitioned = false, ThinRims = false, LastRecorded = false, Editing = false;

			const ClothDeformer::Topology& Stream() const { return Partitioned ? Partition.Stream : Topology; }
			size_t ControlCount() const { return Partitioned ? Partition.ControlSources.size() : SourceCount; }

			bool RefreshPartition(const ClothFrame& frame, bool rebuilt, bool live, uint64_t serial, ClothDeformer::Scratch& scratch)
			{
				// A freshly remapped stream needs a complete upload in every
				// in-flight slot. During a stroke keep the source numbering
				// until that moving-prefix cache can actually be reused.
				const bool recent = LastBuild != UINT64_MAX && serial - LastBuild < 2 * kSlots;
				if (rebuilt) LastBuild = serial;
				// On a fragmented unit-detail mesh even waking a single patch
				// can invalidate all three remapped streams. Retain the material
				// addresses across grabs and landings. Packing still compares
				// live values, including the last pose of a newly sleeping patch.
				const bool direct = Gpu && SourceCount>=4096 && Requested==1;
				if (live && (direct || (recent && (rebuilt || Editing))) && (frame.CutSegments || frame.TornEdges) &&
					frame.Resting.size() == SourceCount && frame.SleepingFragments)
				{
					const bool remapped = rebuilt || Partitioned;
					Editing = true;
					Partitioned = false;
					RestRevision = frame.RestRevision;
					if (remapped) ++Generation;
					return remapped;
				}
				// Wakes are already live in the unpartitioned stream and
				// retirements rebuild its visible faces. Replay and stroke
				// end must restore the mapping even at the same rest revision.
				if (!rebuilt && !Editing)
				{
					if (RestRevision == frame.RestRevision) return false;
					// A pile settles over many successive ticks. Batch additions,
					// but never defer waking a cached piece or retiring any island.
					if (serial - LastPartition < 4 * kSlots && CachedRest.size() == frame.Resting.size())
					{
						size_t i = 0;
						for (; i < CachedRest.size(); ++i)
							if (CachedRest[i] != frame.Resting[i] && (CachedRest[i] || frame.Resting[i] != 1))
								break;
						if (i == CachedRest.size()) return false;
					}
				}
				Editing = false;
				RestRevision = frame.RestRevision;
				CachedRest = frame.Resting;
				LastPartition = serial;
				Partitioned = CachedRest.size() == SourceCount &&
					std::any_of(CachedRest.begin(), CachedRest.end(), [](uint8_t value) { return value != 0; });
				if (Partitioned) ClothDeformer::PartitionResting(frame, Topology, Partition, scratch);
				++Generation;
				return true;
			}
		};

		struct Measurement
		{
			Rhi::Handle<Rhi::QueryPool> Pool;
			ClothBuffer Values;
			std::vector<ClothRenderer::Pass> Passes;
			std::vector<uint64_t> Results;
			uint64_t Frame = UINT64_MAX;
			uint32_t Draws = 0, Vertices = 0, Triangles = 0, Rebuilt = 0;
			bool Overflow = false;

			uint32_t Count() const { return 2u + static_cast<uint32_t>(Passes.size()) * 2u; }

			float Read(double periodNs, bool trace)
			{
				const size_t size = Count() * sizeof(uint64_t);
				if (void* mapped = Values->Map(0, size))
				{
					std::memcpy(Results.data(), mapped, size);
					Values->Unmap();
					bool valid = !Overflow && Results[0] && Results[1] >= Results[0];
					const double deform = double(Results[1] - Results[0]) * periodNs / 1.0e6;
					double raster[4] {};
					double longestSurface = 0.0;
					uint32_t surfaceDraw = 0, longestDraw = 0;
					for (size_t i = 0; i < Passes.size(); ++i)
					{
						const uint64_t start = Results[2 + i * 2], end = Results[3 + i * 2];
						if (!start || end < start) valid = false;
						const double elapsed = double(end - start) * periodNs / 1.0e6;
						raster[static_cast<uint8_t>(Passes[i])] += elapsed;
						if (Passes[i] == ClothRenderer::Pass::Surface)
						{
							++surfaceDraw;
							if (elapsed > longestSurface)
							{
								longestSurface = elapsed;
								longestDraw = surfaceDraw;
							}
						}
					}
					if (valid)
					{
						const double total = deform + raster[0] + raster[1] + raster[2] + raster[3];
						if (trace) WLD_CORE_INFO("[cloth-gpu] frame={0} draws={1} vertices={2} triangles={3} rebuilt={4} deform_ms={5:.6f} "
							"shadow_ms={6:.6f} surface_ms={7:.6f} velocity_ms={8:.6f} probe_ms={9:.6f} total_ms={10:.6f} raster_draws={11} "
							"surface_peak_draw={12} surface_peak_ms={13:.6f}",
							Frame, Draws, Vertices, Triangles, Rebuilt, deform,
							raster[0], raster[1], raster[2], raster[3], total, Passes.size(), longestDraw, longestSurface);
						return static_cast<float>(total);
					}
				}
				if (trace) WLD_CORE_WARN("[cloth-gpu] frame={0} timestamp result unavailable (overflow={1})", Frame, Overflow);
				return -1.f;
			}
		};

		void Retire(FrameSlot& slot)
		{
			if (slot.Stream)
				Renderer3D::PurgeMeshGpu(slot.Stream.get());
			if (slot.Vertices || slot.Set)
				Renderer::QueueRelease([old = std::move(slot)] {});
			slot = {};
		}

		void Retire(Garment& garment)
		{
			for (auto& slot : garment.Slots)
				Retire(slot);
		}

		// Both material caches use the object address as a key. These private
		// render-only instances do not pass through the asset library's eviction
		// path. Remove their keys before another allocation can reuse the address.
		void RetireMaterial(const Ref<Material>& material)
		{
			if (!material) return;
			auto& renderer = Renderer3DDetail::GetState();
			const auto retire = [&](auto& cache)
			{
				const auto it = cache.find(material.get());
				if (it == cache.end()) return;
				Renderer::QueueRelease([old = std::move(it->second)] {});
				cache.erase(it);
			};
			retire(renderer.MaterialCache);
			retire(renderer.SurfaceCache);
		}

		ClothBuffer Allocate(const Rhi::Handle<Rhi::Device>& device, uint64_t size, uint32_t usage,
			const char* name, Rhi::MemoryHint memory = Rhi::MemoryHint::HostVisible, uint64_t required = 0,
			bool optional = false)
		{
			Rhi::BufferDesc desc;
			desc.Size = size;
			desc.Usage = usage;
			desc.Memory = memory;
			desc.DebugName = name;
			for (;;)
			{
				const bool canShrink = required && required<desc.Size;
				try
				{
					auto result = device->CreateBuffer(desc);
					if (result || !canShrink) return result;
				}
				catch (const std::exception& exception)
				{
					if (optional) return nullptr;
					if (!canShrink)
					{
						WLD_CORE_ERROR("[cloth] {0}: {1}", name, exception.what());
						return nullptr;
					}
				}
				// Spare capacity is optional. Retry this buffer at the exact
				// live size and check all five capacities on the next edit.
				WLD_CORE_WARN("[cloth] Retrying {} without growth reserve",name);
				desc.Size = required;
			}
		}

		// The Vulkan RHI records up to 64 KiB inline per UpdateBuffer.
		// Larger single calls create a mapped staging allocation every time.
		constexpr size_t kInlineBytes = 64 * 1024;

		bool AllocateSlot(const Rhi::Handle<Rhi::Device>& device,
			const Rhi::Handle<Rhi::DescriptorSetLayout>& layout, const Garment& garment, FrameSlot& slot,
			const ClothInteractionComponent* interaction, bool trace)
		{
			const size_t vertices = garment.Stream().Samples.size();
			const size_t indices = garment.Stream().Indices.size();
			const size_t controlsNeeded = garment.ControlCount();
			const bool gpu = garment.Gpu;
			const bool fits = slot.Stream && static_cast<bool>(slot.Set) == gpu &&
				slot.Vertices->GetDesc().Size >= vertices * sizeof(Asset::WModelVertex) &&
				slot.Extensions->GetDesc().Size >= vertices * sizeof(GpuVertexExt) &&
				slot.Indices->GetDesc().Size >= indices * sizeof(uint32_t) &&
				(!gpu || (slot.Controls->GetDesc().Size >= controlsNeeded * sizeof(ClothDeformer::Control) &&
					slot.Samples->GetDesc().Size >= vertices * sizeof(glm::uvec4)));
			const bool cutting = interaction && interaction->Enabled && (interaction->Cutting || interaction->Tearing);
			const bool incremental = gpu && slot.Stream && slot.Set && garment.Editing &&
				garment.Topology.Detail==1 && cutting;
			if (fits && (!incremental || garment.LastBuild!=Renderer::FrameNumber())) return true;

			// A stroke crossing a quad splits two triangles and refines both
			// lips. Budget for two traversals of a roughly square sheet, at
			// about eight added controls per cell. Budget for indices as
			// well as samples since both sides of a cut need rim triangles.
			// Bound the extra reserve even for long narrow or dense garments.
			size_t extraControls = controlsNeeded / 8;
			size_t extraVertices = vertices / 8;
			size_t extraIndices = indices / 8;
			if (cutting)
			{
				const size_t span = static_cast<size_t>(std::ceil(std::sqrt(garment.IndexCount / 6.0))) + 2;
				const size_t detail = garment.Topology.Detail;
				const size_t controls = std::min<size_t>({ 16 * span, controlsNeeded, 2048 });
				// d*d interior samples per control, plus side walls and fibres.
				const size_t reserve = std::min<size_t>({ controls * (detail * detail + detail),
					vertices, 16384 });
				extraControls = std::max(extraControls, controls);
				extraVertices = std::max(extraVertices, reserve);
				extraIndices = std::max(extraIndices, std::min(indices, 6 * reserve));
				if (gpu && garment.Editing && detail==1)
				{
					// A continued stroke can grow all five buffers. Limit the
					// extra headroom per slot to 6 MiB of display data and
					// 1.25 MiB each of control and index data on this path.
					extraControls = std::min<size_t>(16384,std::max(extraControls,controlsNeeded/2));
					extraVertices = std::min<size_t>(49152,std::max(extraVertices,vertices/2));
					extraIndices = std::min<size_t>(327680,std::max(extraIndices,indices/2));
				}
			}
			const size_t storage = static_cast<size_t>(device->GetCapabilities().MaxStorageBufferSize);
			const size_t capacity = std::max(vertices, std::min(vertices + extraVertices, storage / sizeof(GpuVertexExt)));
			const size_t controlCapacity = std::max(controlsNeeded,
				std::min(controlsNeeded + extraControls, storage / sizeof(ClothDeformer::Control)));
			static const bool forceMapped = EnabledByEnvironment("WLD_CLOTH_VK_MAPPED_UPLOAD");
			const bool inlineUpdates = gpu && !forceMapped && Renderer::GetBackendName()=="vulkan";
			const auto input = [&](uint64_t bytes, uint32_t usage, const char* name,
				Rhi::MemoryHint mapped, uint64_t needed, bool optional = false) {
				// Bound command memory per stream. A very large stream, or a
				// device that cannot allocate it locally, keeps the mapped path.
				if (inlineUpdates && bytes<=128*kInlineBytes)
				{
					auto local = Allocate(device,bytes,usage | Rhi::BufferUsageTransferDst,name,
						Rhi::MemoryHint::GpuOnly,0,true);
					if (local) return local;
				}
				return Allocate(device,bytes,usage,name,mapped,needed,optional);
			};
			if (incremental)
			{
				// This reclaimed slot gets a full pose and fresh bindings below.
				// Spread allocations over cuts as each stream consumes its last
				// third of reserve. Never replace an in-flight neighbour, or keep
				// an additional warm copy of the entire garment on the device.
				bool attempted = false;
				const auto grow = [&](ClothBuffer& buffer, uint64_t needed, uint64_t target, bool topology) {
					const auto& desc = buffer->GetDesc();
					const bool early = needed<=desc.Size;
					if (early && (!fits || attempted || target<=desc.Size ||
						desc.Size-needed > (target-needed)/3)) return true;
					attempted = true;
					auto next = topology || &buffer==&slot.Controls ?
						input(target,desc.Usage,desc.DebugName.c_str(),
							topology ? Rhi::MemoryHint::DeviceLocal : Rhi::MemoryHint::HostVisible,early ? 0 : needed,early) :
						Allocate(device,target,desc.Usage,desc.DebugName.c_str(),desc.Memory,early ? 0 : needed,early);
					if (!next) return early;
					if (trace)
						WLD_CORE_INFO("[cloth-stream] resize frame={} slot={} buffer={} early={} old={} needed={} bytes={}",
							Renderer::FrameNumber(),Renderer::FrameSlot(),desc.DebugName,int(early),desc.Size,needed,next->GetDesc().Size);
					Renderer::QueueRelease([old = std::move(buffer)] {});
					buffer = std::move(next);
					if (topology) slot.Generation = slot.PatchLayout = 0;
					if (&buffer==&slot.Controls) slot.ControlVersion = 0;
					return true;
				};
				return grow(slot.Extensions,vertices*sizeof(GpuVertexExt),capacity*sizeof(GpuVertexExt),false) &&
					grow(slot.Vertices,vertices*sizeof(Asset::WModelVertex),capacity*sizeof(Asset::WModelVertex),false) &&
					grow(slot.Indices,indices*sizeof(uint32_t),(indices+extraIndices)*sizeof(uint32_t),true) &&
					grow(slot.Controls,controlsNeeded*sizeof(ClothDeformer::Control),controlCapacity*sizeof(ClothDeformer::Control),false) &&
					grow(slot.Samples,vertices*sizeof(glm::uvec4),capacity*sizeof(glm::uvec4),true);
			}
			if (trace && slot.Stream)
				WLD_CORE_INFO("[cloth-stream] grow frame={0} vertices={1} indices={2} controls={3}",
					Renderer::FrameNumber(), vertices, indices, controlsNeeded);
			Retire(slot);
			const auto output = gpu ? Rhi::MemoryHint::GpuOnly : Rhi::MemoryHint::HostVisible;
			slot.Vertices = Allocate(device, capacity * sizeof(Asset::WModelVertex),
				Rhi::BufferUsageVertex | Rhi::BufferUsageStorage, "Cloth.Vertices", output, vertices*sizeof(Asset::WModelVertex));
			slot.Extensions = Allocate(device, capacity * sizeof(GpuVertexExt),
				Rhi::BufferUsageStorage, "Cloth.VertexExt", output, vertices*sizeof(GpuVertexExt));
			// Topology is uploaded on a cut, then reused by every draw until
			// the next edit. CPU deformation always uses mapped inputs.
			slot.Indices = input((indices + extraIndices) * sizeof(uint32_t),
				Rhi::BufferUsageIndex, "Cloth.Indices", Rhi::MemoryHint::DeviceLocal, indices*sizeof(uint32_t));
			if (!slot.Vertices || !slot.Extensions || !slot.Indices)
				return false;
			if (!gpu) return true;
			slot.Controls = input(controlCapacity * sizeof(ClothDeformer::Control),
				Rhi::BufferUsageStorage, "Cloth.Control", Rhi::MemoryHint::HostVisible, controlsNeeded*sizeof(ClothDeformer::Control));
			slot.Samples = input(capacity * sizeof(glm::uvec4),
				Rhi::BufferUsageStorage, "Cloth.Samples", Rhi::MemoryHint::DeviceLocal, vertices*sizeof(glm::uvec4));
			slot.Params = Allocate(device, sizeof(ClothDeformer::Parameters), Rhi::BufferUsageUniform, "Cloth.Params");
			slot.Set = device->CreateDescriptorSet(layout);
			return slot.Controls && slot.Samples && slot.Params && slot.Set;
		}

		// The compute fallback uses subdivision 1, so rim samples always
		// reference a control and its two oriented boundary neighbours.
		void ShapeCoarseRim(const Garment& garment, const glm::uvec4& sample, float thickness,
			Asset::WModelVertex& v, GpuVertexExt& ext)
		{
			const auto& control = garment.Controls[sample.x];
			const auto unit = [](glm::vec3 value, glm::vec3 fallback)
			{
				const float len2 = glm::dot(value, value);
				return len2 > 1.e-12f ? value / std::sqrt(len2) : fallback;
			};
			const glm::vec3 incoming = v.Position - glm::vec3(garment.Controls[sample.y].PositionStress);
			const glm::vec3 outgoing = glm::vec3(garment.Controls[sample.z].PositionStress) - v.Position;
			const glm::vec3 n = unit(v.Normal, glm::vec3(0, 0, 1));
			const auto outgoingUnit = unit(outgoing, glm::vec3(0.0f));
			const auto along = unit(unit(incoming, glm::vec3(0.0f)) + outgoingUnit, outgoingUnit);
			const auto outward = unit(glm::cross(along, n), glm::vec3(0.0f));
			const float inLength = glm::length(incoming), outLength = glm::length(outgoing);
			const float span = sample.y == sample.x || sample.z == sample.x ?
				std::max(inLength, outLength) : std::min(inLength, outLength);
			const float width = std::min({ thickness, ClothDeformer::MaxRimThickness, 0.22f * span });
			const float free = (1.f - glm::clamp(control.UvPinThickness.z, 0.f, 1.f)) *
				(1.f - glm::smoothstep(0.f, 0.12f, control.NormalContact.w));
			const bool torn = (sample.w & ClothDeformer::Torn) != 0;
			const float variation = torn ? float(sample.w >> 24u) / 255.f - 0.5f : 0.f;
			const uint32_t part = sample.w & ClothDeformer::RimMask;
			const bool bottom = part == ClothDeformer::RimBottom;
			if (part == ClothDeformer::RimFibre)
				v.Position += width * (outward * (1.55f + variation) + n * (1.3f * variation) + along * 0.56f);
			else
				v.Position += width * (outward * ((bottom ? 0.49f : 0.38f) + 0.54f * variation) +
					n * ((bottom ? -0.5f : 0.5f) + free * (0.22f + 0.62f * variation)));
			v.Normal = unit(outward + n * (bottom ? -0.62f : 0.85f), n);
			ext.TexCoord1AndPad.w = torn ? 1.f : -1.f;
		}

		void UploadCoarse(Garment& garment, FrameSlot& slot, bool validHistory, float thickness)
		{
			const auto& samples = garment.Stream().Samples;
			garment.Coarse.resize(samples.size());
			garment.CoarseExt.resize(samples.size());
			for (size_t i = 0; i < slot.UpdateCount; ++i)
			{
				const auto& input = garment.Controls[samples[i].x];
				auto& v = garment.Coarse[i];
				auto& ext = garment.CoarseExt[i];
				const auto lastPosition = validHistory ? v.Position : glm::vec3(0.0f);
				v.Position = glm::vec3(input.PositionStress);
				v.Normal = glm::vec3(input.NormalContact);
				v.TexCoord = glm::vec2(input.UvPinThickness);
				if (samples[i].w & ClothDeformer::HighSide) v.TexCoord.x += 1.f;
				ext.Tangent = input.Tangent;
				ext.Color = input.Color;
				const float localThickness = thickness * input.UvPinThickness.w;
				ext.TexCoord1AndPad = glm::vec4(v.TexCoord, localThickness, 0.0f);
				if (samples[i].w & ClothDeformer::RimMask)
					ShapeCoarseRim(garment, samples[i], localThickness, v, ext);
				ext.Joints1 = glm::vec4(validHistory ? lastPosition : v.Position, 1.0f);
			}
			slot.Vertices->SetData(garment.Coarse.data(), slot.UpdateCount * sizeof(Asset::WModelVertex));
			slot.Extensions->SetData(garment.CoarseExt.data(), slot.UpdateCount * sizeof(GpuVertexExt));
		}
	}

	struct ClothRenderer::State
	{
		Rhi::Handle<Rhi::Device> Device;
		Rhi::Handle<Rhi::DescriptorSetLayout> Layout;
		Rhi::Handle<Rhi::Pipeline> Pipeline;
		const Scene* SceneKey = nullptr;
		std::unordered_map<uint32_t, Garment> Garments;
		ClothDeformer::Scratch Scratch;
		std::array<Ref<Material>, 6> Defaults;
		Ref<Material> DebugMaterial;
		struct MaterialCopy
		{
			Ref<Material> Source, DoubleSided;
			uint32_t Revision = 0;
		};
		std::unordered_map<uint32_t, MaterialCopy> Overrides;
		std::vector<FrameSlot*> Pending;
		std::vector<Rhi::ResourceBarrier> Barriers;
		// GL can have all geometry slots in flight, with none of the last
		// frame's timestamps available yet. Keep timing queries independent
		// of stream reuse. This does not queue any additional rendered frames.
		std::array<Measurement, 2 * kSlots> Timings;
		uint64_t LastPrepare = UINT64_MAX, LastFixedStep = UINT64_MAX;
		uint32_t TimingSlot = 0;
		Rhi::CommandBuffer* TimingCmd = nullptr;
		uint32_t Rebuilt = 0, Triangles = 0, Vertices = 0;
		bool Attempted = false;
		bool Trace = EnabledByEnvironment("WLD_CLOTH_GPU_TIMING");
		bool TraceStream = EnabledByEnvironment("WLD_CLOTH_STEP_TIMING");
		// ClothStats and the Inspector consume the same asynchronous sample
		// even when the global profiler is off. No query is issued without
		// a cloth draw. Unsupported devices keep reporting unavailable.
		bool Timing = true;
		uint16_t SceneSlot = 0, SceneGeneration = 0;

		void DropOverride(uint32_t entity)
		{
			const auto it = Overrides.find(entity);
			if (it == Overrides.end()) return;
			RetireMaterial(it->second.DoubleSided);
			Overrides.erase(it);
		}

		void SwitchScene(const Scene& scene)
		{
			// More than one view can render a scene, but only its current
			// extraction sink is notified on destruction. An allocator can
			// reuse the address and the new scene's first entity handle.
			if (SceneKey == &scene && SceneSlot == scene.GetSceneSlot() &&
				SceneGeneration == scene.GetSceneGeneration()) return;
			for (auto& pair : Garments) Retire(pair.second);
			for (auto& pair : Overrides) RetireMaterial(pair.second.DoubleSided);
			Garments.clear();
			Overrides.clear();
			Pending.clear();
			LastPrepare = LastFixedStep = UINT64_MAX;
			for (auto& measurement : Timings) measurement.Frame = UINT64_MAX;
			SceneKey = &scene;
			SceneSlot = scene.GetSceneSlot();
			SceneGeneration = scene.GetSceneGeneration();
		}

		void InitPipeline()
		{
			Attempted = true;
			if (Timing && !Device->GetCapabilities().TimestampQueries)
			{
				Timing = false;
				WLD_CORE_WARN("[cloth-gpu] Timestamp queries not supported on {0}", Renderer::GetBackendName());
			}
			if (EnabledByEnvironment("WLD_CLOTH_FORCE_CPU") || !Device->GetCapabilities().Compute)
			{
				WLD_CORE_WARN("[cloth] Compute unavailable or WLD_CLOTH_FORCE_CPU set, using CPU simulation mesh");
				return;
			}
			Rhi::ShaderStageSource cs;
			std::string reason;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Compute,
				"assets/shaders/ClothDeform.slang", "CSMain", "cs_6_0", cs, &reason))
			{
				WLD_CORE_ERROR("[cloth] ClothDeform.slang:CSMain compile failed, using CPU simulation mesh: {0}", reason);
				return;
			}
			Rhi::DescriptorSetLayoutDesc layoutDesc;
			layoutDesc.DebugName = "Cloth.Layout";
			for (uint32_t i = 0; i < 6; ++i)
				layoutDesc.Bindings.push_back({ i, i ? Rhi::DescriptorType::StorageBuffer : Rhi::DescriptorType::UniformBuffer,
					Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			Layout = Device->CreateDescriptorSetLayout(layoutDesc);
			Rhi::ShaderDesc shader;
			shader.DebugName = "ClothDeform.CS";
			shader.Stages.push_back(std::move(cs));
			Rhi::PipelineDesc pipeline;
			pipeline.Shader = Device->CreateShader(shader);
			pipeline.DebugName = "ClothDeform.Pipeline";
			if (Layout && pipeline.Shader)
			{
				pipeline.DescriptorSetLayouts = { Layout };
				Pipeline = Device->CreatePipeline(pipeline);
			}
			if (!Pipeline)
			{
				WLD_CORE_ERROR("[cloth] Failed to create ClothDeform compute pipeline on {0}, using CPU simulation mesh",
					Renderer::GetBackendName());
				return;
			}
			WLD_CORE_INFO("[cloth] ClothDeform compute pipeline ready on {0}", Renderer::GetBackendName());
		}
	};

	ClothRenderer::ClothRenderer() : m_State(std::make_unique<State>()) {}

	ClothRenderer::~ClothRenderer()
	{
		for (auto& pair : m_State->Garments) Retire(pair.second);
		for (auto& pair : m_State->Overrides) RetireMaterial(pair.second.DoubleSided);
		for (auto& material : m_State->Defaults) RetireMaterial(material);
		RetireMaterial(m_State->DebugMaterial);
		if (m_State->Attempted)
		{
			Renderer::QueueRelease([layout = std::move(m_State->Layout), pipeline = std::move(m_State->Pipeline),
				timings = std::move(m_State->Timings)] {});
		}
	}

	void ClothRenderer::Extract(SceneRenderer& owner, Scene& scene, FrameExtract& extract)
	{
		auto& state = *m_State;
		state.SwitchScene(scene);
		static const glm::mat4 identity(1.0f);
		const auto& registry = static_cast<const Scene&>(scene).GetRegistry();
		const auto view = registry.view<TransformComponent, ClothComponent>();
		std::unordered_map<entt::entity, int32_t> replacements;
		// Indices stay valid while appending garments. A whole-model garment
		// cannot identify one source slot if its submeshes use different slots.
		std::unordered_map<entt::entity, size_t> sourceDraws;
		for (size_t i = 0; i < extract.Draws.size(); ++i)
		{
			const auto& source = extract.Draws[i];
			if (source.SourceMeshIndex < 0 || !registry.all_of<ClothComponent>(source.Entity)) continue;
			const auto* frame = ClothSystem::GetFrame(scene, source.Entity);
			if (!frame || !frame->ReplacesSource) continue;
			const uint32_t index = source.SubmeshIndex == UINT32_MAX ? 0u : source.SubmeshIndex;
			if (frame->TargetSubmesh >= 0 && index != static_cast<uint32_t>(frame->TargetSubmesh)) continue;
			auto [it, inserted] = sourceDraws.emplace(source.Entity, i);
			if (!inserted && it->second != SIZE_MAX &&
				extract.Draws[it->second].SourceMaterialSlot != source.SourceMaterialSlot)
				it->second = SIZE_MAX;
		}
		for (auto entity : view)
		{
			const auto& cloth = view.get<ClothComponent>(entity);
			if (!cloth.Enabled || !scene.IsEntityInActiveDataLayers(entity)) continue;
			const ClothFrame* frame = ClothSystem::GetFrame(scene, entity);
			if (!frame) continue;
			FrameMeshDraw draw;
			const uint32_t id = static_cast<uint32_t>(entity);
			if (!ClothDeformer::Bounds(*frame, draw.WorldMin, draw.WorldMax))
			{
				if (frame->RecycledFragments && frame->Resting.size() == frame->Positions.size() &&
					std::all_of(frame->Resting.begin(), frame->Resting.end(), [](uint8_t value) { return value == 2; }))
				{
					// Do not resurrect the original mesh after its last scrap faded.
					if (frame->ReplacesSource) replacements.emplace(entity, frame->TargetSubmesh);
					frame->GpuMs = -1.f;
					continue;
				}
				owner.WarnOnce("cloth-frame:" + std::to_string(id),
					"Cloth entity " + std::to_string(id) + " has no valid render geometry. " + frame->Error);
				continue;
			}
			draw.Entity = entity;
			draw.Model = &identity;
			draw.WorldSpaceCloth = true;
			if (frame->ReplacesSource)
				replacements.emplace(entity, frame->TargetSubmesh);
			const auto resolve = [&](const AssetRef& source)
			{
				std::string error;
				auto material = owner.ResolveMaterialAsset(source, &error);
				if (!material)
					owner.WarnOnce("cloth-material:" + std::to_string(id) + error,
						"Cannot resolve material on cloth entity " + std::to_string(id) + ". " + error);
				return material;
			};
			if (cloth.Material.HasPath() || cloth.Material.Identity.IsValid())
				draw.MaterialAsset = resolve(cloth.Material);
			if (!draw.MaterialAsset && !frame->MaterialPath.empty())
				draw.MaterialAsset = resolve(AssetRef::FromPath(frame->MaterialPath));
			if (!draw.MaterialAsset)
			{
				const uint32_t preset = std::min<uint32_t>(frame->Preset, 5u);
				auto& material = state.Defaults[preset];
				if (!material) material = MakeFabric(preset);
				draw.MaterialAsset = material;
			}
			bool authoredSidedness = false;
			if (const auto found = sourceDraws.find(entity); found != sourceDraws.end() && found->second != SIZE_MAX)
			{
				const auto& source = extract.Draws[found->second];
				draw.SourceSkinned = source.SourceSkinned;
				draw.SourceMeshIndex = source.SourceMeshIndex;
				draw.SourceMaterialSlot = source.SourceMaterialSlot;
				const auto& model = draw.SourceSkinned
					? registry.get<SkinnedMeshRendererComponent>(entity).Mesh
					: registry.get<MeshRendererComponent>(entity).Mesh;
				const auto& path = StringPool::Get().PathOf(model.Path);
				const auto& slots = source.MeshAsset->GetMaterialSlots();
				if (const auto* local = FindMaterialSlot(Entity(&scene, entity), draw.SourceSkinned,
					draw.SourceMeshIndex, draw.SourceMaterialSlot, path, slots))
				{
					authoredSidedness = local->Patch.Overridden.Has(MaterialField::DoubleSided) || !local->MaterialPath.empty();
					// The inherited draw already contains the local patch. An
					// explicit cloth material instead supplies the fallback base.
					if (source.MaterialAsset && !cloth.Material.HasPath() && !cloth.Material.Identity.IsValid())
						draw.MaterialAsset = source.MaterialAsset;
					else
						draw.MaterialAsset = ResolveSlotMaterial(Entity(&scene, entity), draw.SourceSkinned,
							draw.SourceMeshIndex, draw.SourceMaterialSlot, path, slots, draw.MaterialAsset);
				}
			}
			if (!authoredSidedness && !draw.MaterialAsset->GetDesc().DoubleSided)
			{
				// Keep shader parameters and texture overrides. Never modify a shared
				// project material just because one use of it is a thin surface.
				auto& copy = state.Overrides[id];
				if (copy.Source != draw.MaterialAsset || copy.Revision != draw.MaterialAsset->GetRevision())
				{
					RetireMaterial(copy.DoubleSided);
					copy.Source = draw.MaterialAsset;
					copy.Revision = copy.Source->GetRevision();
					copy.DoubleSided = CreateRef<Material>(*copy.Source);
					copy.DoubleSided->SetDoubleSided(true);
				}
				draw.MaterialAsset = copy.DoubleSided;
			}
			else
				state.DropOverride(id);
			const uint8_t debug = frame->WeightPreview && !scene.IsActive() ? 6 : cloth.DebugView;
			if (debug == 2 || debug == 3 || debug == 5 || debug == 6)
			{
				if (!state.DebugMaterial)
				{
					state.DebugMaterial = MaterialLibrary::Get().CreateDefault("Cloth.Debug");
					state.DebugMaterial->SetBaseColor(glm::vec4(1.0f));
					state.DebugMaterial->SetDoubleSided(true);
					state.DebugMaterial->SetShadingModel(MaterialShadingModel::Unlit);
				}
				draw.MaterialAsset = state.DebugMaterial;
				draw.SourceMeshIndex = -1;
			}
			const auto& desc = draw.MaterialAsset->GetDesc();
			draw.Color = desc.BaseColor;
			draw.Transparent = IsTranslucentBlendMode(desc.BlendMode);
			draw.AlphaMasked = desc.BlendMode == MaterialBlendMode::Masked;
			extract.Draws.push_back(std::move(draw));
		}
		if (!replacements.empty())
		{
			auto& draws = extract.Draws;
			draws.erase(std::remove_if(draws.begin(), draws.end(), [&](const FrameMeshDraw& draw)
			{
				if (draw.WorldSpaceCloth) return false;
				const auto it = replacements.find(draw.Entity);
				if (it == replacements.end()) return false;
				const uint32_t submesh = draw.SubmeshIndex == UINT32_MAX ? 0u : draw.SubmeshIndex;
				return it->second < 0 || submesh == static_cast<uint32_t>(it->second);
			}), draws.end());
		}
	}

	void ClothRenderer::Prepare(Scene& scene, FrameExtract& extract, const Rhi::Handle<Rhi::Device>& device,
		const glm::mat4& viewProjection, uint32_t height)
	{
		if (m_State->Device && m_State->Device != device)
		{
			ClothRenderer retired;
			retired.m_State.swap(m_State);
		}
		auto& state = *m_State;
		state.SwitchScene(scene);
		state.Device = device;
		state.Pending.clear();
		state.Vertices = state.Triangles = state.Rebuilt = 0;
		const uint64_t serial = Renderer::FrameNumber();
		const uint32_t index = Renderer::FrameSlot();
		const uint64_t fixedStep = scene.GetTime().FixedStepCount;
		bool mayRefresh = state.LastPrepare!=UINT64_MAX && state.LastPrepare+1==serial &&
			fixedStep==state.LastFixedStep;
		state.LastPrepare = serial;
		state.LastFixedStep = fixedStep;
		float gpuMs = -1.f;
		if (device && state.Timing)
		{
			state.TimingSlot = Renderer::GetBackendName() == "vulkan" ? index :
				static_cast<uint32_t>(serial % state.Timings.size());
			auto& measurement = state.Timings[state.TimingSlot];
			// Vulkan has fenced this slot. GL only copies results when the
			// entire asynchronous query set has reported availability.
			if (measurement.Frame != UINT64_MAX && measurement.Frame != serial)
			{
				gpuMs = measurement.Read(device->GetTimestampPeriodNanoseconds(), state.Trace);
				measurement.Frame = UINT64_MAX;
			}
		}
		const auto& registry = static_cast<const Scene&>(scene).GetRegistry();
		for (auto& draw : extract.Draws)
		{
			if (!draw.WorldSpaceCloth) continue;
			draw.MeshAsset.reset();
			const auto* frame = ClothSystem::GetFrame(scene, draw.Entity);
			const auto* component = registry.try_get<ClothComponent>(draw.Entity);
			if (!frame || !component || !component->Enabled || !device) continue;
			if (!state.Attempted) state.InitPipeline();
			const bool preview = ClothSystem::IsAssetPreview(scene);
			const bool recorded = preview && ClothSystem::GetSimulationFrame(scene, draw.Entity) != frame;
			const float pixelsPerMeter = ProjectionScale(viewProjection, height, draw);
			if (!recorded && pixelsPerMeter >= ProjectionScale(frame->ViewProjection, frame->ViewHeight, draw))
			{
				// Keep the latest complete scene timing for the winning view,
				// including when a paused simulation reuses a published frame.
				frame->GpuMs = gpuMs;
				if (pixelsPerMeter > 0.f)
				{
					frame->ViewProjection = viewProjection;
					frame->ViewHeight = height;
				}
			}
			const uint32_t eid = static_cast<uint32_t>(draw.Entity);
			Garment& garment = state.Garments[eid];
			auto& slot = garment.Slots[index];
			if (slot.Stream && slot.LastWrite == serial)
			{
				draw.MeshAsset = slot.Stream;
				continue;
			}

			const bool gpu = state.Pipeline != nullptr;
			using Clock = std::chrono::steady_clock;
			auto mark = state.TraceStream ? Clock::now() : Clock::time_point{};
			auto elapsed = [&]() {
				if (!state.TraceStream) return 0.f;
				const auto now = Clock::now();
				const auto ms = std::chrono::duration<float, std::milli>(now - mark).count();
				mark = now;
				return ms;
			};
			size_t visible = frame->Positions.size();
			if (frame->RecycledFragments && frame->Resting.size() == visible)
			{
				if (garment.Partitioned && garment.TopologyRevision == frame->TopologyRevision &&
					garment.RestRevision == frame->RestRevision && garment.Recycled == frame->RecycledFragments)
					visible = garment.ControlCount();
				else
					visible -= std::count(frame->Resting.begin(), frame->Resting.end(), uint8_t(2));
			}
			uint32_t detail = gpu ? VisualDetail(*frame, *component, draw, pixelsPerMeter, visible, garment.Requested) : 1;
			if (gpu && frame->Quality.Mode != ClothQualityMode::Full && garment.Requested &&
				(component->AutoLod || frame->PerformancePressure>0.f) && (frame->CutSegments || frame->TornEdges) &&
				garment.TopologyRevision == frame->TopologyRevision && serial - garment.LastLodChange < 2 * kSlots)
				detail = std::min<uint32_t>(garment.Requested, std::max<uint32_t>(frame->Detail, 1u));
			// When the bevel's three bands project to less than half a pixel
			// each, keep a single two-sided roll along the same cut. Restore
			// the closed profile and individual fibres on zoom, with hysteresis.
			const float rimPixels=frame->Thickness*pixelsPerMeter;
			const bool thinRims=frame->Quality.Mode != ClothQualityMode::Full && detail==1 &&
				frame->PerformancePressure>(garment.ThinRims?.5f:.75f)
				&& pixelsPerMeter>0.f && rimPixels<(garment.ThinRims?1.8f:1.5f);
			// Reusing disconnected rim blocks may reorder opaque triangles.
			// Preserve source order for transparent materials and editor views.
			const bool allowPatches = gpu && detail == 1 && !preview && scene.IsActive() &&
				!draw.Transparent && !component->DebugView && frame->Shape != 3;
			const bool changed = !garment.Generation || garment.TopologyRevision != frame->TopologyRevision ||
				garment.SourceCount != frame->Positions.size() || garment.IndexCount != frame->Indices.size() ||
				garment.Recycled != frame->RecycledFragments ||
				garment.Requested != detail || garment.Gpu != gpu || garment.ThinRims!=thinRims ||
				(!allowPatches && garment.Patches.ReusedFaces);
			bool refreshed = false;
			float refreshMs = 0.f;
			if (changed)
			{
				state.Scratch.ThinRims=thinRims;
				garment.Patches.ReusedFaces = 0;
				const bool usePatches = allowPatches && frame->SleepingFragments >= 128 && frame->Positions.size() >= 4096;
				const bool built = usePatches ?
					ClothDeformer::BuildEdited(*frame, garment.Topology, state.Scratch, garment.Patches) :
					ClothDeformer::Build(*frame, detail, garment.Topology, state.Scratch);
				if (!built)
				{
					WLD_CORE_ERROR("[cloth] Invalid topology on entity {0}, revision {1}", eid, frame->TopologyRevision);
					continue;
				}
				garment.SourceCount = static_cast<uint32_t>(frame->Positions.size());
				garment.IndexCount = static_cast<uint32_t>(frame->Indices.size());
				garment.Recycled = frame->RecycledFragments;
				// Calibrate once per intact source. Never re-fit the texture to a
				// stretched piece just because it changed LOD or was cut in two.
				if (!garment.Generation || (garment.TopologyRevision != frame->TopologyRevision &&
					!frame->TornEdges && !frame->CutSegments))
					garment.MetersPerUv = ClothDeformer::MeasureUv(*frame);
				garment.TopologyRevision = frame->TopologyRevision;
				if (detail != garment.Requested) garment.LastLodChange = serial;
				garment.Requested = detail;
				garment.Gpu = gpu;
				garment.ThinRims = thinRims;
				if (garment.Topology.Layout)
				{
					SelectResidentSpans(garment.Patches.FixedSamples,sizeof(glm::uvec4));
					SelectResidentSpans(garment.Patches.FixedIndices,sizeof(uint32_t));
				}
				++state.Rebuilt;
				if (garment.Topology.Detail != detail)
					WLD_CORE_WARN("[cloth] Storage range limits entity {0} to subdivision {1}", eid, garment.Topology.Detail);
			}
			else if (mayRefresh && allowPatches && garment.Editing && serial-garment.LastBuild<2*kSlots &&
				garment.Patches.Assemblies>=12 &&
				4ull*garment.Patches.ReusedFaces<garment.Patches.SurfaceCount)
			{
				// A long stroke gradually invalidates the captured islands.
				// Rebase below 75% reuse, before the 50% cold rebuild. Spend
				// at most one refresh per view, only on a frame without a
				// fixed step or any pending mesh change on this garment.
				const auto start = state.TraceStream ? Clock::now() : Clock::time_point{};
				refreshed = ClothDeformer::RefreshEdited(*frame,garment.Topology,state.Scratch,garment.Patches);
				if (refreshed) mayRefresh = false;
				if (state.TraceStream) refreshMs = std::chrono::duration<float,std::milli>(Clock::now()-start).count();
			}
			const float buildMs = elapsed();
			const bool live = !recorded && scene.IsActive() && (!frame->RecycledFragments || allowPatches);
			const bool remapped = garment.RefreshPartition(*frame, changed, live, serial, state.Scratch);
			const float partitionMs = elapsed();
			const auto& topology = garment.Stream();
			// Timeline and pinned comparison frames share the original recording.
			// Replaying from a different camera must not rewrite its diagnostics.
			if (!recorded)
			{
				frame->RenderDetail = static_cast<uint8_t>(topology.Detail);
				if ((!gpu && frame->Detail>1) || garment.Topology.Detail<detail)
					frame->QualityReasons |= ClothQualityHardware;
				if (gpu && detail<frame->Detail)
					frame->QualityReasons |= frame->PerformancePressure>0.f ? ClothQualityPressure : ClothQualityDistance;
			}
			if (topology.Indices.empty()) continue;
			if (!AllocateSlot(device, state.Layout, garment, slot,
				registry.try_get<ClothInteractionComponent>(draw.Entity), state.Trace || state.TraceStream))
			{
				WLD_CORE_ERROR("[cloth] Stream allocation failed for entity {0} on {1}", eid, Renderer::GetBackendName());
				Retire(slot);
				continue;
			}
			slot.VertexCount = static_cast<uint32_t>(topology.Samples.size());
			slot.Entity = eid;
			if (!slot.Updates.empty())
			{
				// A view abandoned before Dispatch has no resident input.
				slot.Generation = slot.PatchLayout = slot.ControlVersion = 0;
				slot.Updates.clear();
			}
			const float allocationMs = elapsed();
			const bool uploadTopology = slot.Generation != garment.Generation;
			size_t topologyBytes = 0;
			uint32_t topologyWrites = 0;
			if (uploadTopology)
			{
				const bool resident = topology.Layout && slot.PatchLayout==topology.Layout;
				topologyBytes = UploadTopology(slot,slot.Indices,topology.Indices,garment.Patches.FixedIndices,resident,topologyWrites);
				if (gpu)
					topologyBytes += UploadTopology(slot,slot.Samples,topology.Samples,garment.Patches.FixedSamples,resident,topologyWrites);
				slot.PatchLayout = topology.Layout;
				slot.Generation = garment.Generation;
			}
			const float topologyMs = elapsed();
			const auto& previous = garment.Slots[(index + kSlots - 1) % kSlots];
			// Scrubbing can jump between two unrelated poses of the same topology.
			// Neither that jump nor the first live frame has valid motion history.
			const bool history = !recorded && !garment.LastRecorded && !remapped && serial != 0 && previous.LastWrite == serial - 1 &&
				previous.Updates.empty() && previous.Generation == garment.Generation && previous.VertexCount == slot.VertexCount;
			garment.LastRecorded = recorded;
			const uint8_t debug = frame->WeightPreview && !scene.IsActive() ? 6 : component->DebugView;
			const float thickness = std::isfinite(frame->Thickness) ? std::clamp(frame->Thickness, 0.f, 0.1f) : 0.f;
			// A slot receives a complete, self-contained stream once per
			// generation. Subsequent updates only overwrite its moving prefix.
			// Debug colours and live weight painting must bypass the cache.
			const bool edit = debug || slot.Debug || !scene.IsActive() || (!uploadTopology && slot.Thickness != thickness);
			const bool full = uploadTopology || !garment.Partitioned || edit;
			slot.Thickness = thickness;
			slot.Debug = debug;
			slot.UpdateCount = full ? slot.VertexCount : garment.Partition.MovingSamples;
			const size_t controls = full ? garment.ControlCount() : garment.Partition.MovingControls;
			auto* pages = allowPatches && garment.Editing && !garment.Partitioned && controls>=4096 &&
				(slot.Controls->GetDesc().Memory==Rhi::MemoryHint::GpuOnly ||
					(!edit && Renderer::GetBackendName()=="opengl")) ? &garment.ControlPages : nullptr;
			// Repartition, preview, a mapped Vulkan fallback, or a debug pass
			// can replace the packed array. Force every page dirty on return
			// without rewinding the version still held by the other slots.
			if (!pages) garment.ControlPages.Changed.clear();
			if (controls)
				ClothDeformer::Pack(*frame, debug, garment.Controls, garment.Partitioned ? &garment.Partition : nullptr,
					remapped || edit,pages);
			if (preview && !recorded)
			{
				// Tint only the display stream. Selection is indexed by the rest
				// mesh, even when sleeping controls have been reordered for upload.
				uint32_t hover;
				if (const auto* selected = ClothSystem::GetPreviewSelection(scene, draw.Entity, hover))
					for (size_t dst = 0; dst < controls; ++dst)
					{
						const auto src = garment.Partitioned ? garment.Partition.ControlSources[dst] : uint32_t(dst);
						auto& color = garment.Controls[dst].Color;
						if (src == hover) color = glm::vec4(3.4f, 2.1f, .08f, 1.f);
						else if (debug == 6 && !selected->empty())
						{
							// Preserve the quantitative weight ramp inside the mask.
							if (src >= selected->size() || !(*selected)[src])
								color = glm::vec4(glm::vec3(color) * .38f, color.a);
						}
						else if (src < selected->size() && (*selected)[src])
							color = glm::mix(color, glm::vec4(.04f, 1.9f, 3.4f, 1.f), .88f);
					}
			}
			const float packMs = elapsed();
			size_t uploadedControls = controls, controlWrites = 0;
			if (gpu && slot.UpdateCount)
			{
				const ClothDeformer::Parameters params { glm::uvec4(slot.UpdateCount, topology.Detail,
					history ? 1u : 0u, static_cast<uint32_t>(thickness * 1.e6f + 0.5f)) };
				slot.Params->SetData(&params, sizeof(params));
				uploadedControls = slot.UploadControls(garment.Controls,controls,pages,controlWrites);
				// A valid, read-only dummy must still be bound after a reset. Avoid
				// aliasing the new output as both input and output in that case.
				const auto& last = history ? previous.Vertices : slot.Controls;
				slot.Set->Update({
					{ 0, 0, Rhi::DescriptorType::UniformBuffer, slot.Params },
					{ 1, 0, Rhi::DescriptorType::StorageBuffer, slot.Controls },
					{ 2, 0, Rhi::DescriptorType::StorageBuffer, slot.Samples },
					{ 3, 0, Rhi::DescriptorType::StorageBuffer, last },
					{ 4, 0, Rhi::DescriptorType::StorageBuffer, slot.Vertices },
					{ 5, 0, Rhi::DescriptorType::StorageBuffer, slot.Extensions }
				});
			}
			else if (slot.UpdateCount)
				UploadCoarse(garment, slot, history, thickness);
			if (state.TraceStream)
				WLD_CORE_INFO("[cloth-stream-cpu] frame={} id={} slot={} detail={} thin={} rebuilt={} remapped={} partitioned={} "
					"reused_faces={} controls={} updated_controls={} samples={} updated_samples={} indices={} build_ms={} partition_ms={} "
					"allocate_ms={} topology_upload_ms={} pack_ms={} controls_upload_ms={} topology_bytes={} topology_writes={} "
					"refreshed={} refresh_ms={} control_writes={}",
					serial, eid, index, topology.Detail, int(thinRims), int(changed), int(remapped), int(garment.Partitioned),
					changed ? garment.Patches.ReusedFaces : 0u, garment.ControlCount(), uploadedControls, slot.VertexCount, slot.UpdateCount, topology.Indices.size(),
					buildMs, partitionMs, allocationMs, topologyMs, packMs, elapsed(), topologyBytes, topologyWrites,
					int(refreshed),refreshMs,controlWrites);
			state.Pending.push_back(&slot);
			state.Vertices += slot.VertexCount;
			state.Triangles += static_cast<uint32_t>(topology.Indices.size() / 3);

			if (!slot.Stream)
			{
				MeshDesc desc;
				desc.Layout = Mesh::MakeStandardLayout();
				desc.DebugName = "Cloth.Proxy." + std::to_string(eid) + "." + std::to_string(index);
				slot.Stream = Ref<Mesh>(new Mesh(std::move(desc), MeshBounds{}));
			}
			slot.Stream->m_Bounds = { draw.WorldMin, draw.WorldMax };
			slot.Stream->m_StreamVertexCount = slot.VertexCount;
			slot.Stream->m_StreamIndexCount = static_cast<uint32_t>(topology.Indices.size());
			auto& stream = Renderer3DDetail::GetState().MeshCache[slot.Stream.get()];
			stream.Owner = slot.Stream;
			stream.VertexBuffer = slot.Vertices;
			stream.IndexBuffer = slot.Indices;
			stream.VertexExtBuffer = slot.Extensions;
			stream.VertexCount = slot.VertexCount;
			stream.IndexCount = slot.Stream->GetIndexCount();
			stream.ClothHistory = true;
			// Warp/weft bundles per metre, fibre relief and twill fraction.
			// Leather deliberately has no interlaced threads.
			static const glm::vec4 fabrics[] = {
				{ 1050.0f, 910.0f, 0.36f, 0.75f }, // silk
				{  660.0f, 590.0f, 0.72f, 0.00f }, // cotton
				{  450.0f, 395.0f, 1.00f, 0.00f }, // linen
				{  590.0f, 510.0f, 0.86f, 1.00f }, // denim
				{    0.0f,   0.0f, 0.00f, 0.00f }, // leather
				{  390.0f, 370.0f, 1.00f, 0.05f }  // canvas
			};
			stream.ClothWeave = fabrics[std::min<uint32_t>(frame->Preset, 5u)] *
				glm::vec4(garment.MetersPerUv, 1.0f, 1.0f);
			draw.MeshAsset = slot.Stream;
			slot.LastWrite = garment.LastSeen = serial;
			slot.TraceReady = state.Trace && changed;
			if (slot.TraceReady)
			{
				slot.TraceRevision = frame->TopologyRevision;
				slot.TraceCuts = frame->CutSegments;
				slot.TraceTears = frame->TornEdges;
				if (slot.Updates.empty()) slot.MeshReady(serial);
			}
		}
		auto& draws = extract.Draws;
		draws.erase(std::remove_if(draws.begin(), draws.end(), [](const FrameMeshDraw& draw)
		{
			return draw.WorldSpaceCloth && !draw.MeshAsset;
		}), draws.end());
		for (auto it = state.Garments.begin(); it != state.Garments.end(); )
		{
			if (it->second.LastSeen == serial)
			{
				++it;
				continue;
			}
			Retire(it->second);
			state.DropOverride(it->first);
			it = state.Garments.erase(it);
		}
	}

	void ClothRenderer::Dispatch(const Rhi::Handle<Rhi::CommandBuffer>& cmd, bool emptyProbeGrid)
	{
		auto& state = *m_State;
		if (!cmd || !state.Device) return;
		const uint64_t serial = Renderer::FrameNumber();
		const bool gl = state.Timing && Renderer::GetBackendName() != "vulkan";
		auto& measurement = state.Timings[state.TimingSlot];
		if (gl)
		{
			// Keep the same number of nonblocking polls. On a busy GL queue
			// polling frames N-1 and N-2 would discard valid late measurements.
			for (auto& pending : state.Timings)
				if (pending.Frame < serial && serial - pending.Frame > kSlots)
					cmd->CopyQueryResults(pending.Pool, pending.Values, 0, pending.Count());
		}
		if (state.Pending.empty()) return;
		if (state.Timing)
		{
			// Four cascades, local shadow tiles, six probe faces, colour and
			// velocity. Grow only the fenced slot and copy only written queries.
			const uint32_t required = 2u + 2u * (12u + Renderer3D::MaxLocalShadowCasters) *
				static_cast<uint32_t>(state.Pending.size());
			if (measurement.Results.size() < required)
			{
				measurement.Pool = state.Device->CreateQueryPool(Rhi::QueryType::Timestamp, required);
				measurement.Values = Allocate(state.Device, sizeof(uint64_t) * required,
					Rhi::BufferUsageTransferDst, "Cloth.Timestamps");
				measurement.Results.resize(required);
				if (!measurement.Pool || !measurement.Values)
				{
					state.Timing = false;
					WLD_CORE_WARN("[cloth-gpu] Timestamp resources unavailable");
				}
			}
		}
		if (state.Timing)
		{
			if (gl)
			{
				std::fill(measurement.Results.begin(), measurement.Results.end(), 0u);
				measurement.Values->SetData(measurement.Results.data(), sizeof(uint64_t) * measurement.Results.size());
			}
			state.TimingCmd = cmd.get();
			measurement.Passes.clear();
			measurement.Overflow = false;
			measurement.Frame = serial;
			measurement.Draws = static_cast<uint32_t>(state.Pending.size());
			measurement.Vertices = state.Vertices;
			measurement.Triangles = state.Triangles;
			measurement.Rebuilt = state.Rebuilt;
			cmd->ResetQueryPool(measurement.Pool, 0, static_cast<uint32_t>(measurement.Results.size()));
			cmd->WriteTimestamp(measurement.Pool, 0);
		}
		auto& barriers = state.Barriers;
		barriers.clear();
		auto& meshes = Renderer3DDetail::GetState().MeshCache;
		for (auto* slot : state.Pending)
		{
			// Bake completion is polled after extraction. Select the variant
			// against the volume list actually uploaded for this frame slot.
			const auto mesh = meshes.find(slot->Stream.get());
			if (mesh != meshes.end())
				mesh->second.ClothEmptyProbeGrid = emptyProbeGrid;
			if (!state.Pipeline || !slot->UpdateCount) continue;
			if (!slot->Updates.empty())
			{
				// The slot fence has retired all prior readers of its input
				// arrays. Record transfers inside the cloth timestamp bracket,
				// before compute and all subsequent indexed draws. Destinations
				// are disjoint even when an unchanged rim is skipped.
				using Clock = std::chrono::steady_clock;
				const auto start = state.TraceStream ? Clock::now() : Clock::time_point{};
				size_t bytes = 0, writes = 0;
				const ClothBuffer* previous = nullptr;
				for (const auto& update : slot->Updates)
				{
					for (size_t pos = 0; pos < update.Bytes; pos += kInlineBytes)
					{
						// All sources, sizes and offsets are whole 32-bit words.
						const size_t count = std::min(kInlineBytes,update.Bytes-pos);
						cmd->UpdateBuffer(*update.Target,update.Source+pos,count,update.Offset+pos);
						++writes;
					}
					bytes += update.Bytes;
					if (previous==update.Target) continue;
					previous = update.Target;
					const auto after = previous==&slot->Indices ? Rhi::ResourceState::IndexBuffer :
						Rhi::ResourceState::ShaderReadOnly;
					barriers.push_back({nullptr,*previous,Rhi::ResourceState::CopyDst,after});
				}
				slot->Updates.clear();
				if (state.TraceStream)
					WLD_CORE_INFO("[cloth-upload-cpu] frame={} id={} bytes={} writes={} record_ms={}",
						serial,slot->Entity,bytes,writes,std::chrono::duration<float,std::milli>(Clock::now()-start).count());
				if (slot->TraceReady) slot->MeshReady(serial);
			}
			// A slot's vertex buffer also served as history for the following
			// frame. Order that read before writing the recycled stream.
			barriers.push_back({ nullptr, slot->Vertices, Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::General });
		}
		if (barriers.empty())
		{
			state.Pending.clear();
			if (state.Timing) cmd->WriteTimestamp(measurement.Pool, 1);
			return;
		}
		cmd->PipelineBarrier(barriers);
		barriers.clear();
		cmd->BindPipeline(state.Pipeline);
		for (const auto* slot : state.Pending)
		{
			if (!slot->UpdateCount) continue;
			cmd->BindDescriptorSet(slot->Set, 0);
			cmd->Dispatch((slot->UpdateCount + 63u) / 64u, 1, 1);
			barriers.push_back({ nullptr, slot->Vertices, Rhi::ResourceState::General, Rhi::ResourceState::VertexBuffer });
			barriers.push_back({ nullptr, slot->Extensions, Rhi::ResourceState::General, Rhi::ResourceState::ShaderReadOnly });
		}
		cmd->PipelineBarrier(barriers);
		barriers.clear();
		state.Pending.clear();
		if (state.Timing)
			cmd->WriteTimestamp(measurement.Pool, 1);
	}

	ClothRenderer::DrawTimer::DrawTimer(ClothRenderer* renderer, Pass pass)
	{
		if (!renderer || !renderer->m_State->TimingCmd) return;
		auto& state = *renderer->m_State;
		auto& measurement = state.Timings[state.TimingSlot];
		if (measurement.Count() + 2 > measurement.Results.size())
		{
			measurement.Overflow = true;
			return;
		}
		m_Renderer = renderer;
		state.TimingCmd->WriteTimestamp(measurement.Pool, measurement.Count());
		measurement.Passes.push_back(pass);
	}

	ClothRenderer::DrawTimer::~DrawTimer()
	{
		if (!m_Renderer) return;
		auto& state = *m_Renderer->m_State;
		auto& measurement = state.Timings[state.TimingSlot];
		state.TimingCmd->WriteTimestamp(measurement.Pool, measurement.Count() - 1);
	}

	void ClothRenderer::EndTiming()
	{
		auto& state = *m_State;
		if (!state.TimingCmd) return;
		auto& measurement = state.Timings[state.TimingSlot];
		if (Renderer::GetBackendName() == "vulkan")
			state.TimingCmd->CopyQueryResults(measurement.Pool, measurement.Values, 0, measurement.Count());
		state.TimingCmd = nullptr;
	}

	void ClothRenderer::DrawDebug(const Scene& scene, float uiScale)
	{
		const auto& registry = scene.GetRegistry();
		const auto view = registry.view<TransformComponent, ClothComponent>();
		for (const auto entity : view)
		{
			const auto& cloth = view.get<ClothComponent>(entity);
			if (!cloth.Enabled || !scene.IsEntityInActiveDataLayers(entity)) continue;
			// Stress and painted weights are continuous, depth-tested vertex colours
			// in the solid pass. Pins and contacts additionally show exact nodes.
			const uint8_t mode = cloth.DebugView;
			if (mode != 1 && mode != 2 && mode != 4 && mode != 5) continue;
			const auto* frame = ClothSystem::GetFrame(scene, entity);
			if (!frame || frame->Positions.empty() || (frame->WeightPreview && !scene.IsActive())) continue;
			const int id = static_cast<int>(entity);
			const auto line = [&](const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, float px)
			{
				Renderer2D::DrawThickLine3D(from, to, color, px * std::max(0.75f, uiScale), id, 0.001f);
			};
			if (mode == 1)
			{
				const glm::vec4 color(0.07f, 0.88f, 0.96f, 0.9f);
				std::unordered_set<uint64_t> drawn;
				drawn.reserve(frame->Indices.size() / 2);
				for (size_t i = 0; i + 2 < frame->Indices.size(); i += 3)
					for (size_t j = 0; j < 3; ++j)
					{
						const uint32_t a = frame->Indices[i + j], b = frame->Indices[i + (j + 1) % 3];
						if (a >= frame->Positions.size() || b >= frame->Positions.size()) continue;
						if (a < frame->Resting.size() && frame->Resting[a] == 2) continue;
						const uint64_t key = (uint64_t(std::min(a, b)) << 32) | std::max(a, b);
						if (drawn.insert(key).second)
							line(frame->Positions[a], frame->Positions[b], color, 1.35f);
					}
			}
			else if (mode == 2 || mode == 5)
			{
				const glm::vec4 marker(1.0f, 0.92f, 0.65f, 1.0f);
				for (size_t i = 0; i < frame->Positions.size(); ++i)
				{
					if (i < frame->Resting.size() && frame->Resting[i] == 2) continue;
					if (mode == 2 && (i >= frame->Weights.size() ||
						(frame->Weights[i].Pin <= 0.001f && frame->Weights[i].MaxDistance > 0.0f))) continue;
					if (mode == 5 && (i >= frame->Contact.size() || frame->Contact[i] <= 0.0f)) continue;
					const auto& p = frame->Positions[i];
					const glm::vec3 t = i < frame->Tangents.size() ? glm::vec3(frame->Tangents[i]) : glm::vec3(1, 0, 0);
					const glm::vec3 n = i < frame->Normals.size() ? frame->Normals[i] : glm::vec3(0, 0, 1);
					const glm::vec3 dx = t * 0.006f, dy = glm::cross(n, t) * 0.006f;
					line(p - dx, p + dx, marker, 2.25f);
					line(p - dy, p + dy, marker, 2.25f);
				}
			}
			else
			{
				constexpr float pi = 3.14159265f;
				const glm::vec4 color(0.24f, 0.95f, 0.65f, 0.96f);
				for (const auto& cap : frame->Capsules)
				{
					const auto& a = cap.PointA;
					const auto& b = cap.PointB;
					const float length = glm::length(b - a);
					const glm::vec3 axis = length > 1e-6f ? (b - a) / length : glm::vec3(0, 1, 0);
					const glm::vec3 basis = std::abs(axis.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
					const glm::vec3 u = glm::normalize(glm::cross(axis, basis)) * cap.Radius;
					const glm::vec3 v = glm::cross(axis, u);
					const auto radial = [&](float alpha) { return u * std::cos(alpha) + v * std::sin(alpha); };
					for (int i = 0; i < 24; ++i)
					{
						const glm::vec3 r0 = radial(i * pi / 12.0f), r1 = radial((i + 1) * pi / 12.0f);
						line(a + r0, a + r1, color, 1.5f);
						if (length > 1e-6f) line(b + r0, b + r1, color, 1.5f);
						if (i % 6 == 0) line(a + r0, b + r0, color, 1.5f);
					}
					for (const glm::vec3& r : { u, v })
						for (int i = 0; i < 12; ++i)
						{
							const float t0 = i * pi / 12.0f, t1 = (i + 1) * pi / 12.0f;
							const glm::vec3 s0 = r * std::cos(t0), s1 = r * std::cos(t1);
							const glm::vec3 h0 = axis * (cap.Radius * std::sin(t0)), h1 = axis * (cap.Radius * std::sin(t1));
							line(a + s0 - h0, a + s1 - h1, color, 1.5f);
							line(b + s0 + h0, b + s1 + h1, color, 1.5f);
						}
				}
			}
		}
	}
}
