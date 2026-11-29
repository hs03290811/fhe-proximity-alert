#include "data.hpp"

#include <cerrno>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <geodesic.h>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace proximity {
namespace {
const geod_geodesic& wgs84() {
    static const auto model = [] {
        geod_geodesic value;
        geod_init(&value, 6378137.0, 1.0 / 298.257223563);
        return value;
    }();
    return model;
}

Millis timestamp(std::string_view value) {
    Millis result{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || end != value.data() + value.size()) {
        throw std::runtime_error("GPS CSV에 유효하지 않은 숫자가 있습니다");
    }
    return result;
}

double coordinate(std::string_view value) {
    if (value.empty() || value.front() == '+' ||
        std::isspace(static_cast<unsigned char>(value.front())) ||
        value.find_first_of("xX") != std::string_view::npos) {
        throw std::runtime_error("GPS CSV에 유효하지 않은 숫자가 있습니다");
    }
    const std::string text(value);
    const char* const begin = text.c_str();
    char* end = nullptr;
    errno = 0;
    const double result = std::strtod(begin, &end);
    // strtod can report ERANGE for a representable subnormal value.
    if (end != begin + text.size() ||
        (errno == ERANGE && (result == 0 || !std::isfinite(result)))) {
        throw std::runtime_error("GPS CSV에 유효하지 않은 숫자가 있습니다");
    }
    return result;
}

std::string_view field(std::string_view& row) {
    const auto comma = row.find(',');
    if (comma == row.npos) throw std::runtime_error("GPS CSV의 필드 수가 맞지 않습니다");
    const auto result = row.substr(0, comma);
    row.remove_prefix(comma + 1);
    return result;
}
}

std::string readText(const fs::path& path) {
    std::ifstream source(path, std::ios::binary);
    if (!source) throw std::runtime_error("파일을 열 수 없습니다: " + path.string());
    return {std::istreambuf_iterator<char>(source), {}};
}

Json readJson(const fs::path& path) {
    return Json::parse(readText(path));
}

Geo geo(double lat, double lon) {
    if (!std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat) > 90 || std::abs(lon) > 180) {
        throw std::runtime_error("위·경도 범위를 벗어났습니다");
    }
    return {lat, lon};
}

Geo geoFromJson(const Json& coordinates) {
    if (!coordinates.is_array() || coordinates.size() < 2 || coordinates.size() > 3) {
        throw std::runtime_error("경도, 위도 순서의 좌표가 필요합니다");
    }
    return geo(coordinates.at(1).get<double>(), coordinates.at(0).get<double>());
}

Json geoJson(Geo point) {
    return Json::array({point.lon, point.lat});
}

Point pointFromJson(const Json& coordinates) {
    if (!coordinates.is_array() || coordinates.size() != 2) {
        throw std::runtime_error("동쪽, 북쪽 순서의 평면 좌표가 필요합니다");
    }
    return {coordinates.at(0).get<double>(), coordinates.at(1).get<double>()};
}

Point project(Geo origin, Geo position) {
    double distance, bearing;
    geod_inverse(&wgs84(), origin.lat, origin.lon, position.lat, position.lon,
                 &distance, &bearing, nullptr);
    const auto radians = bearing * std::numbers::pi / 180;
    return {distance * std::sin(radians), distance * std::cos(radians)};
}

Geo unproject(Geo origin, Point position) {
    const auto distance = std::hypot(position.east, position.north);
    const auto bearing = std::atan2(position.east, position.north) * 180 / std::numbers::pi;
    double lat, lon;
    geod_direct(&wgs84(), origin.lat, origin.lon, bearing, distance, &lat, &lon, nullptr);
    return geo(lat, lon);
}

Grid quantize(Point point) {
    const auto toGrid = [](double value) {
        if (!std::isfinite(value) || std::abs(value) >= GridLimit + 0.5) {
            throw std::runtime_error("공통 원점 기준 1m 격자 좌표 범위를 벗어났습니다");
        }
        return static_cast<int>(std::llround(value));
    };
    return {toGrid(point.east), toGrid(point.north)};
}

std::int64_t squaredDistance(Grid a, Grid b) {
    const std::int64_t dx = a.east - b.east;
    const std::int64_t dy = a.north - b.north;
    return dx * dx + dy * dy;
}

std::vector<Sample> readGps(const fs::path& file) {
    std::ifstream source(file);
    std::string line;
    if (!std::getline(source, line)) throw std::runtime_error("GPS CSV를 열 수 없거나 비어 있습니다");
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "t_ms,lat_deg,lon_deg") throw std::runtime_error("GPS CSV 헤더가 맞지 않습니다");

    std::vector<Sample> samples;
    while (std::getline(source, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view row(line);
        const auto time = timestamp(field(row));
        const auto lat = coordinate(field(row));
        if (time < 0 || (!samples.empty() && time <= samples.back().time)) {
            throw std::runtime_error("GPS CSV의 시각은 중복 없이 증가해야 합니다");
        }
        samples.push_back({time, geo(lat, coordinate(row))});
    }
    if (source.bad() || samples.empty()) throw std::runtime_error("GPS CSV에 읽을 프레임이 없습니다");
    return samples;
}

void validateId(const std::string& id) {
    if (id.empty() || id.size() > 60 || id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != id.npos) {
        throw std::runtime_error("시나리오 ID에는 소문자, 숫자, 하이픈을 사용하세요");
    }
}
}
