// Subtrees can contain both active and stationary leaves. The ordinary box
// still covers the entire subtree, including resting support. One additional
// bound encloses only the leaves that can initiate a query in this pass.
std::vector<Bounds> QueryBounds;
// A cut can keep the primary swept boxes of untouched sleeping subtrees.
// RefitPatch lists old nodes in reverse tree order. Descendants created
// by this cut occupy the suffix beginning at FirstGraft.
std::vector<uint32_t> RefitPatch;
// Ancestors whose two children did not fit in one refit range.
std::array<std::vector<uint32_t>,MaxMaterialJobs> RefitJoins;
uint32_t FirstGraft = 0;
bool ReceiverBounds = false;
// Only inner sweeps from the same substep can share unchanged geometry.
std::vector<uint8_t> ChangedVertices, ChangedBranches;
uint32_t ChangedCount = Invalid;

// Fracture appends to an immutable material prefix. A set bit is only
// a broad-phase hint. Any possible match still checks the exact source IDs.
std::vector<uint64_t> ContactSources;

// The material vertex across each manifold edge survives the removal of
// the sleeping island's dynamic graph. Free or ambiguous rims use Invalid.
std::vector<uvec3> FaceFans, PreviousFans;
std::vector<uint8_t> PreviousFeatures, SeenCorners;
// Incremental edits and a full spatial repartition never overlap.
std::vector<uint32_t> TreeKeys, TreeScratch, TreeOrder;
// Inverse permutations for waking dormant triangles. A face can move to
// another solver slot while its public surface id and BVH leaf stay fixed.
struct FaceLocation { uint32_t Surface, Leaf; };
std::vector<FaceLocation> FaceLocations;
std::vector<vec3> FaceCenters;

// Project all face trajectories onto the start normal once per refit.
// Sleeping leaves retain the wider, full-skin interval for both phases.
struct FaceProjection
{
	vec3 Normal;
	float Length;
	float Low, High;
};
static_assert(sizeof(FaceProjection) == 24 && offsetof(FaceProjection, Normal) == 0 &&
	offsetof(FaceProjection, Length) == 12 && offsetof(FaceProjection, Low) == 16 &&
	offsetof(FaceProjection, High) == 20);
std::vector<FaceProjection> FaceProjections;
