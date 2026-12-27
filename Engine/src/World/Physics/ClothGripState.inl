// Members of ClothDetail::State. Distances are measured on the unstrained
// sheet, not in space: folding two pieces together must not glue the grip.
using Path = std::pair<float, uint32_t>;
struct GripPoint { uint32_t Id; float Weight; };
// Per-vertex ranges stay valid when an independent island appends its
// rows. A compact rebuild packs them back into material vertex order.
struct NeighbourRange { uint32_t Begin = 0, End = 0; };
std::vector<NeighbourRange> NeighbourRows;
std::vector<Path> Neighbours, GripQueue;
std::vector<float> GripDistance;
std::vector<GripPoint> GripPoints;
// Reachable pins in surface-distance order. A pose update moves these
// supports without changing the paths to them.
std::vector<uint32_t> GripAnchors;
vec3 GripOffset {0}, GripGoal {0}, GripLambda {0}, GripTravel {0};
vec3 GripContactOffset {0};
float GripPitch = 0.0f, GripWidth = 0.0f, GripOverload = 0.0f;
float GripArea = 0.f, GripBearing = 0.f;
float GripCompliance = 0.0f;
bool GripTaut = false, GripBlocked = false, GripPeeling = false;
bool Slipped = false, GripDirty = true;
float ArrestedLimit = 0.f;

void SetGrip(uint32_t index, const vec3& target);
void ReleaseGrip();
void BuildGrip(float radius);
float GripSupport() const { return GripWidth + .5f * GripPitch; }
float GripFalloff(float r) const
{
	const float t = 1.f - r*r;
	const float weight = t*t;
	if (!GripPeeling) return weight;
	const float squared = weight*weight;
	return squared*squared;
}
void PrepareGrip(float dt);
void ProjectGrip(float h, float fraction, bool predict);
bool CanTear() const;
