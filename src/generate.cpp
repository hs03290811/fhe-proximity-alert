#include "data.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <unistd.h>

using namespace proximity;

namespace {
class Track {
public:
    Track(const Json& settings, const fs::path& base, Geo origin, std::size_t frames)
        : speed_(settings.value("speed_mps", 0.0)), departure_(settings.value("departure_ms", Millis{})) {
        if (!std::isfinite(speed_) || speed_ < 0 || departure_ < 0) {
            throw std::runtime_error("속도와 출발 지연은 음수일 수 없습니다");
        }
        for (const auto& stop : settings.value("stops_ms", Json::array())) {
            const auto start = stop.at(0).get<Millis>();
            const auto end = stop.at(1).get<Millis>();
            if (start < 0 || end <= start || (!stops_.empty() && start < stops_.back().second)) {
                throw std::runtime_error("정차 구간은 시간순으로 지정하고 서로 겹치지 않아야 합니다");
            }
            stops_.emplace_back(start, end);
        }

        if (settings.contains("samples_m")) {
            const auto& samples = settings.at("samples_m");
            if (!samples.is_array() || samples.size() != frames) {
                throw std::runtime_error("고정 좌표 표본 수가 시나리오 프레임 수와 다릅니다");
            }
            for (const auto& point : samples) fixed_.push_back(pointFromJson(point));
            return;
        }

        std::vector<Point> points;
        if (settings.contains("geojson")) {
            const auto input = readJson(base / settings.at("geojson").get<std::string>());
            const auto geometry = input.at("type") == "Feature" ? input.at("geometry") : input;
            if (geometry.at("type") == "Point") {
                points.push_back(project(origin, geoFromJson(geometry.at("coordinates"))));
            } else if (geometry.at("type") == "LineString" &&
                       geometry.at("coordinates").is_array() && geometry.at("coordinates").size() >= 2) {
                for (const auto& coord : geometry.at("coordinates")) {
                    points.push_back(project(origin, geoFromJson(coord)));
                }
            } else {
                throw std::runtime_error("GeoJSON 경로에는 Point 또는 LineString이 필요합니다");
            }
        } else {
            const auto& waypoints = settings.at("waypoints_m");
            if (!waypoints.is_array()) throw std::runtime_error("waypoints_m은 좌표 배열이어야 합니다");
            for (const auto& coord : waypoints) points.push_back(pointFromJson(coord));
        }

        for (const auto point : points) {
            quantize(point);
            if (points_.empty()) {
                points_.push_back(point);
                lengths_.push_back(0);
                continue;
            }
            const auto length = std::hypot(point.east - points_.back().east, point.north - points_.back().north);
            if (length > 0) {
                points_.push_back(point);
                lengths_.push_back(lengths_.back() + length);
            }
        }
        if (points_.empty()) throw std::runtime_error("경로에 좌표가 없습니다");
    }

    Point sample(std::size_t frame, Millis time) const {
        if (!fixed_.empty()) return fixed_.at(frame);
        if (time <= departure_ || speed_ == 0 || points_.size() == 1) return points_.front();
        auto active = time - departure_;
        for (const auto& [start, end] : stops_) {
            active -= std::max<Millis>(0, std::min(time, end) - std::max(departure_, start));
        }
        const auto distance = speed_ * (active / 1000.0);
        if (distance >= lengths_.back()) return points_.back();
        const auto segment = std::upper_bound(lengths_.begin(), lengths_.end(), distance) - lengths_.begin() - 1;
        const auto fraction = (distance - lengths_[segment]) / (lengths_[segment + 1] - lengths_[segment]);
        const auto a = points_[segment];
        const auto b = points_[segment + 1];
        return {std::lerp(a.east, b.east, fraction), std::lerp(a.north, b.north, fraction)};
    }

    Json route() const {
        Json result = Json::array();
        for (const auto point : points_) result.push_back({point.east, point.north});
        return result;
    }

private:
    double speed_;
    Millis departure_;
    std::vector<std::pair<Millis, Millis>> stops_;
    std::vector<Point> points_;
    std::vector<double> lengths_;
    std::vector<Point> fixed_;
};

class Noise {
public:
    Noise(std::uint64_t seed, unsigned stream, double sigma, double rho)
        : sigma_(sigma), rho_(rho), innovation_(sigma * std::sqrt(1 - rho * rho)) {
        std::seed_seq sequence{static_cast<unsigned>(seed), static_cast<unsigned>(seed >> 32), stream};
        generator_.seed(sequence);
    }

    double sample() {
        if (!sigma_) return 0;
        const auto z = normal_(generator_);
        last_ = first_ ? sigma_ * z : rho_ * last_ + innovation_ * z;
        first_ = false;
        return last_;
    }

private:
    double sigma_, rho_, innovation_;
    std::mt19937_64 generator_;
    std::normal_distribution<double> normal_;
    double last_{};
    bool first_{true};
};

std::ofstream output(const fs::path& path) {
    std::ofstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(path);
    file << std::setprecision(17);
    return file;
}

void writeGps(std::ostream& out, Millis time, Geo origin, Point point, Noise& east, Noise& north) {
    point.east += east.sample();
    point.north += north.sample();
    quantize(point);
    const auto coordinate = unproject(origin, point);
    const auto restored = project(origin, coordinate);
    quantize(restored);
    if (std::hypot(restored.east - point.east, restored.north - point.north) > 0.001) {
        throw std::runtime_error("평면 좌표 왕복 오차가 1mm를 넘었습니다");
    }
    out << time << ',' << coordinate.lat << ',' << coordinate.lon << '\n';
}

Json generate(const Json& scenario, const fs::path& source, const fs::path& root) {
    const auto id = scenario.at("id").get<std::string>();
    validateId(id);
    const auto title = scenario.at("title").get<std::string>();
    const auto origin = geoFromJson(scenario.at("origin"));
    const auto interval = scenario.value("sample_ms", Millis{1000});
    const auto duration = scenario.at("duration_ms").get<Millis>();
    if (interval <= 0 || duration < 0 || duration % interval || duration / interval >= 10000) {
        throw std::runtime_error("재생 길이는 표본 간격의 배수이며 프레임 수는 1~10000이어야 합니다");
    }
    const auto frames = static_cast<std::size_t>(duration / interval) + 1;
    const auto sigma = scenario.value("sigma_m", 0.0);
    const auto rho = scenario.value("rho", 0.0);
    const auto seed = scenario.value("seed", std::uint64_t{0});
    if (!std::isfinite(sigma) || !std::isfinite(rho) || sigma < 0 || rho < 0 || rho >= 1) {
        throw std::runtime_error("노이즈 설정은 sigma_m >= 0, 0 <= rho < 1이어야 합니다");
    }

    const Track victim(scenario.at("victim"), source, origin, frames);
    const Track offender(scenario.at("offender"), source, origin, frames);
    Noise ve(seed, 0, sigma, rho), vn(seed, 1, sigma, rho);
    Noise ae(seed, 2, sigma, rho), an(seed, 3, sigma, rho);

    const auto publicDir = root / "public" / id;
    const auto privateDir = root / "private" / id;
    const auto verificationDir = root / "verification" / id;
    if (!fs::create_directories(publicDir)) throw std::runtime_error("중복된 시나리오 ID: " + id);
    fs::create_directories(privateDir);
    fs::create_directories(verificationDir);
    fs::permissions(privateDir, fs::perms::owner_all);
    fs::permissions(verificationDir, fs::perms::owner_all);

    auto victimGps = output(privateDir / "victim_gps.csv");
    auto offenderGps = output(publicDir / "offender_gps.csv");
    auto truth = output(verificationDir / "truth.csv");
    victimGps << "t_ms,lat_deg,lon_deg\n";
    offenderGps << "t_ms,lat_deg,lon_deg\n";
    truth << "t_ms,v_e_m,v_n_m,a_e_m,a_n_m,d_true_m\n";
    for (std::size_t i = 0; i < frames; ++i) {
        const auto t = static_cast<Millis>(i) * interval;
        const auto v = victim.sample(i, t);
        const auto a = offender.sample(i, t);
        writeGps(victimGps, t, origin, v, ve, vn);
        writeGps(offenderGps, t, origin, a, ae, an);
        truth << t << ',' << v.east << ',' << v.north << ',' << a.east << ',' << a.north
              << ',' << std::hypot(v.east - a.east, v.north - a.north) << '\n';
    }
    victimGps.close();
    offenderGps.close();
    truth.close();

    Json index = {{"id", id}, {"title", title}, {"frames", frames},
                  {"description", scenario.value("description", "")}};
    if (scenario.value("verification", false)) index["verification"] = true;
    auto manifest = index;
    manifest["origin"] = geoJson(origin);
    manifest["sample_ms"] = interval;
    manifest["duration_ms"] = duration;
    manifest["source"] = scenario.value("source", "");
    if (scenario.value("show_offender_route", false)) manifest["road"] = offender.route();
    output(publicDir / "scenario.json") << manifest.dump(2) << '\n';
    output(privateDir / "scenario.json") << Json{{"origin", geoJson(origin)}}.dump(2) << '\n';
    output(verificationDir / "generation.json") << scenario.dump(2) << '\n';
    return index;
}
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "사용법: proximity_generate SCENARIOS.json OUTPUT_DIR\n";
        return 2;
    }
    try {
        const fs::path config = argv[1];
        const auto target = fs::absolute(argv[2]).lexically_normal();
        if (fs::exists(target)) throw std::runtime_error("출력 디렉터리가 이미 존재합니다");
        const auto scenarios = readJson(config);
        if (!scenarios.is_array() || scenarios.empty()) throw std::runtime_error("시나리오 배열이 필요합니다");
        auto staging = target;
        staging += ".generating-" + std::to_string(::getpid());
        if (!fs::create_directories(staging)) throw std::runtime_error("임시 출력 폴더를 생성할 수 없습니다");
        try {
            Json index = Json::array();
            for (const auto& scenario : scenarios) {
                try {
                    index.push_back(generate(scenario, config.parent_path(), staging));
                } catch (const std::exception& failure) {
                    throw std::runtime_error(scenario.value("id", "?") + ": " + failure.what());
                }
            }
            output(staging / "public" / "index.json") << index.dump(2) << '\n';
            fs::rename(staging, target);
        } catch (...) {
            fs::remove_all(staging);
            throw;
        }
        std::cout << "GPS 시나리오 생성 완료: " << target << '\n';
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
