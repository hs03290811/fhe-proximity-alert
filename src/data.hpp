#pragma once

#include <filesystem>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace proximity {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Millis = std::int64_t;

inline constexpr int GridLimit = 4095;
inline constexpr int CoordinateBits = 13;
inline constexpr int DistanceBits = 27;
inline constexpr std::int64_t DisclosureLimit = 1'000'000;
inline constexpr std::int64_t EmergencyLimit = 10'000;

constexpr bool withinEmergency(std::int64_t distanceSquared) {
    return distanceSquared <= EmergencyLimit;
}

struct Geo {
    double lat;
    double lon;
};
struct Point {
    double east;
    double north;
};
struct Grid {
    int east;
    int north;
};
struct Sample {
    Millis time;
    Geo position;
};

std::string readText(const fs::path& path);
Json readJson(const fs::path& path);
Geo geo(double lat, double lon);
Geo geoFromJson(const Json& coordinates);
Json geoJson(Geo point);
Point pointFromJson(const Json& coordinates);
Point project(Geo origin, Geo position);
Geo unproject(Geo origin, Point position);
Grid quantize(Point point);
std::int64_t squaredDistance(Grid a, Grid b);
std::vector<Sample> readGps(const fs::path& file);
void validateId(const std::string& id);
}
