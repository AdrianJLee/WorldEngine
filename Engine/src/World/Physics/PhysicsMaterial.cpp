#include "wldpch.h"
#include "World/Physics/PhysicsMaterial.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

namespace World
{
	namespace
	{
		std::string CombineModeToString(PhysMatCombineMode mode)
		{
			switch (mode)
			{
			case PhysMatCombineMode::Average:  return "Average";
			case PhysMatCombineMode::Minimum:  return "Minimum";
			case PhysMatCombineMode::Multiply: return "Multiply";
			case PhysMatCombineMode::Maximum:  return "Maximum";
			default:                           return "Average";
			}
		}

		PhysMatCombineMode CombineModeFromString(const std::string& str)
		{
			std::string s = str;
			std::transform(s.begin(), s.end(), s.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (s == "minimum" || s == "min" || s == "1") return PhysMatCombineMode::Minimum;
			if (s == "multiply" || s == "mul" || s == "2") return PhysMatCombineMode::Multiply;
			if (s == "maximum" || s == "max" || s == "3") return PhysMatCombineMode::Maximum;
			return PhysMatCombineMode::Average;
		}
	}

	float PhysicsMaterial::Combine(PhysMatCombineMode mode, float a, float b)
	{
		switch (mode)
		{
		case PhysMatCombineMode::Average:
			return (a + b) * 0.5f;
		case PhysMatCombineMode::Minimum:
			return std::min(a, b);
		case PhysMatCombineMode::Multiply:
			return a * b;
		case PhysMatCombineMode::Maximum:
			return std::max(a, b);
		default:
			return (a + b) * 0.5f;
		}
	}

	std::string PhysicsMaterial::SerializeYaml() const
	{
		YAML::Emitter out;
		out << YAML::BeginMap;
		out << YAML::Key << "Friction" << YAML::Value << Friction;
		out << YAML::Key << "Restitution" << YAML::Value << Restitution;
		out << YAML::Key << "FrictionCombine" << YAML::Value << CombineModeToString(FrictionCombine);
		out << YAML::Key << "RestitutionCombine" << YAML::Value << CombineModeToString(RestitutionCombine);
		out << YAML::EndMap;

		return out.good() ? std::string(out.c_str()) : std::string{};
	}

	bool PhysicsMaterial::SaveToFile(const std::string& filepath) const
	{
		const auto yaml = SerializeYaml();
		if (yaml.empty()) return false;
		std::ofstream fout(filepath);
		fout << yaml;
		fout.close();
		return fout.good();
	}

	bool PhysicsMaterial::LoadFromFile(const std::string& filepath, PhysicsMaterial& outMaterial)
	{
		std::ifstream input(filepath);
		if (!input) return false;
		std::ostringstream yaml;
		yaml << input.rdbuf();
		return !input.bad() && DeserializeYaml(yaml.str(), outMaterial);
	}

	bool PhysicsMaterial::DeserializeYaml(const std::string& yaml, PhysicsMaterial& outMaterial)
	{
		try
		{
			const YAML::Node root = YAML::Load(yaml);
			if (!root || !root.IsMap() || (!root["Friction"] && !root["Restitution"]
				&& !root["FrictionCombine"] && !root["RestitutionCombine"]))
				return false;

			PhysicsMaterial parsed;
			if (root["Friction"])
				parsed.Friction = root["Friction"].as<float>();
			if (root["Restitution"])
				parsed.Restitution = root["Restitution"].as<float>();
			if (root["FrictionCombine"] && root["FrictionCombine"].IsScalar())
				parsed.FrictionCombine = CombineModeFromString(root["FrictionCombine"].as<std::string>());
			if (root["RestitutionCombine"] && root["RestitutionCombine"].IsScalar())
				parsed.RestitutionCombine = CombineModeFromString(root["RestitutionCombine"].as<std::string>());
			if (!std::isfinite(parsed.Friction) || !std::isfinite(parsed.Restitution)
				|| parsed.Friction < 0 || parsed.Restitution < 0 || parsed.Restitution > 1) return false;
			outMaterial = parsed;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}
}
