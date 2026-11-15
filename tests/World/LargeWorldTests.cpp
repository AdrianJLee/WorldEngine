#include "World/Scene/LWC.h"
#include "World/Level/WorldPartition3D.h"
#include "World/Renderer/HLODManager.h"
#include "World/Scene/Components.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace World;

static void TestLWCPrecisionAndCameraRelative()
{
	const glm::dvec3 objectWorldDouble(100000.0, 500.0, 100000.0);
	const glm::dvec3 cameraWorldDouble( 99990.0, 500.0, 100000.0);

	WorldTransform64 xform;
	xform.DoublePosition = objectWorldDouble;
	xform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	xform.Scale = glm::vec3(1.0f);

	glm::vec3 relPos = WorldTransform64::ToCameraRelative(objectWorldDouble, cameraWorldDouble);
	assert(std::abs(relPos.x - 10.0f) < 1e-5f);
	assert(std::abs(relPos.y -  0.0f) < 1e-5f);
	assert(std::abs(relPos.z -  0.0f) < 1e-5f);

	glm::mat4 relMat = xform.ToCameraRelativeMatrix(cameraWorldDouble);
	assert(std::abs(relMat[3][0] - 10.0f) < 1e-5f);
	assert(std::abs(relMat[3][1] -  0.0f) < 1e-5f);
	assert(std::abs(relMat[3][2] -  0.0f) < 1e-5f);

	std::cout << "[PASS] TestLWCPrecisionAndCameraRelative (100km Sub-millimeter Jitter-Free)\n";
}

static void TestWorldPartition3DStreaming()
{
	WorldPartition3D partition(64.0f, 128.0f);

	const glm::dvec3 viewerStart(0.0, 0.0, 0.0);
	std::vector<PartitionCell3D> toLoad, toUnload;

	partition.UpdateViewer(viewerStart, toLoad, toUnload);
	assert(!toLoad.empty());
	assert(toUnload.empty());
	assert(partition.GetActiveCells().size() == toLoad.size());

	const glm::dvec3 viewerMoved(500.0, 0.0, 500.0);
	partition.UpdateViewer(viewerMoved, toLoad, toUnload);

	assert(!toLoad.empty());
	assert(!toUnload.empty());

	std::cout << "[PASS] TestWorldPartition3DStreaming (Active Cells: "
		<< partition.GetActiveCells().size() << ")\n";
}

static void TestHLODEvaluation()
{
	bool drawProxy = false;
	bool drawChildren = false;

	HLODManager::EvaluateCluster(50.0f, 200.0f, 1000.0f, drawProxy, drawChildren);
	assert(!drawProxy);
	assert(drawChildren);

	HLODManager::EvaluateCluster(350.0f, 200.0f, 1000.0f, drawProxy, drawChildren);
	assert(drawProxy);
	assert(!drawChildren);

	HLODManager::EvaluateCluster(1200.0f, 200.0f, 1000.0f, drawProxy, drawChildren);
	assert(!drawProxy);
	assert(!drawChildren);

	std::cout << "[PASS] TestHLODEvaluation\n";
}

static void TestLargeWorldComponentLayout()
{
	HLODComponent hlod;
	assert(sizeof(hlod) == 48);
	assert(hlod.TransitionDistance == 200.0f);
	assert(hlod.CullDistance == 1000.0f);

	RVTComponent rvt;
	assert(sizeof(rvt) == 32);
	assert(rvt.SoftBlendRadius == 0.5f);

	std::cout << "[PASS] TestLargeWorldComponentLayout\n";
}

static void TestLargeWorldShowcaseLevelFiles()
{
	const std::filesystem::path levelEntry = "templates/project-example/assets/scenes/LargeWorldShowcase.wlevel";
	assert(std::filesystem::is_regular_file(levelEntry));

	const std::filesystem::path entityDir = "templates/project-example/assets/levels/LargeWorldShowcase/entities";
	assert(std::filesystem::is_directory(entityDir));

	size_t entityCount = 0;
	bool hasCamera = false;
	bool hasPartitionVolume = false;
	bool hasHLOD = false;
	bool hasRVT = false;
	bool hasLWCWaymarker = false;

	for (const auto& entry : std::filesystem::directory_iterator(entityDir))
	{
		if (entry.path().extension() == ".entity")
		{
			++entityCount;
			std::ifstream fin(entry.path());
			std::string content((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
			if (content.find("World::CameraComponent") != std::string::npos)
				hasCamera = true;
			if (content.find("World::PartitionVolumeComponent") != std::string::npos)
				hasPartitionVolume = true;
			if (content.find("World::HLODComponent") != std::string::npos)
				hasHLOD = true;
			if (content.find("World::RVTComponent") != std::string::npos)
				hasRVT = true;
			if (content.find("LWC 100km Waymarker Beacon") != std::string::npos)
				hasLWCWaymarker = true;
		}
	}

	assert(entityCount == 19);
	assert(hasCamera);
	assert(hasPartitionVolume);
	assert(hasHLOD);
	assert(hasRVT);
	assert(hasLWCWaymarker);

	std::cout << "[PASS] TestLargeWorldShowcaseLevelFiles (19 Entities: LWC, PartitionVolume, HLOD, RVT verified)\n";
}

int main()
{
	std::cout << "Starting World.LargeWorld tests...\n";
	TestLWCPrecisionAndCameraRelative();
	TestWorldPartition3DStreaming();
	TestHLODEvaluation();
	TestLargeWorldComponentLayout();
	TestLargeWorldShowcaseLevelFiles();
	std::cout << "All World.LargeWorld tests passed successfully!\n";
	return 0;
}
