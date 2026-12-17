// Members of ClothDetail::State. Distances are measured on the unstrained
// sheet, not in space: folding two pieces together must not glue the grip.
using Path = std::pair<float, uint32_t>;
struct GripPoint { uint32_t Id; float Weight; };
std::vector<uint32_t> NeighbourOffsets;
std::vector<Path> Neighbours, GripQueue;
std::vector<float> GripDistance;
std::vector<GripPoint> GripPoints;
vec3 GripOffset {0}, GripGoal {0}, GripLambda {0}, GripTravel {0};
vec3 GripContactOffset {0};
float GripPitch = 0.0f, GripWidth = 0.0f, GripOverload = 0.0f;
float GripCompliance = 0.0f;
bool GripTaut = false;
bool Slipped = false, GripDirty = true;
float ArrestedLimit = 0.f;

void SetGrip(uint32_t index, const vec3& target);
void ReleaseGrip();
void BuildGrip(float radius);
void PrepareGrip(float dt);
void ProjectGrip(float h, float fraction, bool predict);
bool CanTear() const;
