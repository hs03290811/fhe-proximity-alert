#include "evaluation.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <httplib.h>
#include <iostream>
#include <mutex>
#include <thread>

using namespace proximity;

namespace {
struct Scenario {
    Json manifest;
    Geo origin;
    std::vector<Sample> frames;
};

Scenario scenarioFrom(const fs::path& root, const std::string& id) {
    validateId(id);
    const auto directory = root / id;
    auto manifest = readJson(directory / "scenario.json");
    auto frames = readGps(directory / "offender_gps.csv");
    const auto origin = geoFromJson(manifest.at("origin"));
    const auto interval = manifest.at("sample_ms").get<Millis>();
    const auto duration = manifest.at("duration_ms").get<Millis>();
    if (interval <= 0 || duration < 0 || duration % interval ||
        static_cast<std::uint64_t>(duration / interval) + 1 != frames.size() ||
        manifest.at("frames").get<std::size_t>() != frames.size() || manifest.at("id") != id) {
        throw std::runtime_error("시나리오와 가해자 GPS 파일의 시간 규격이 다릅니다");
    }
    std::array bounds{origin.lon, origin.lat, origin.lon, origin.lat};
    const auto extendBounds = [&](Geo position) {
        const double lon = origin.lon + std::remainder(position.lon - origin.lon, 360.0);
        bounds[0] = std::min(bounds[0], lon);
        bounds[1] = std::min(bounds[1], position.lat);
        bounds[2] = std::max(bounds[2], lon);
        bounds[3] = std::max(bounds[3], position.lat);
    };
    for (std::size_t index = 0; index < frames.size(); ++index) {
        if (frames[index].time != static_cast<Millis>(index) * interval) {
            throw std::runtime_error("가해자 GPS 파일에 누락된 시각이 있습니다");
        }
        extendBounds(frames[index].position);
    }
    if (manifest.contains("road")) {
        auto route = Json::array();
        for (const auto& point : manifest.at("road")) {
            const auto position = unproject(origin, pointFromJson(point));
            extendBounds(position);
            route.push_back(geoJson(position));
        }
        manifest["map_route"] = std::move(route);
    }
    manifest["map_bounds"] = bounds;
    return {std::move(manifest), origin, std::move(frames)};
}

class Playback {
public:
    Playback(const fs::path& root, fs::path socket)
        : root_(root), socket_(std::move(socket)), catalog_(readJson(root / "index.json")) {
        if (!catalog_.is_array() || catalog_.empty()) throw std::runtime_error("시나리오 목록이 비어 있습니다");
        scenario_ = scenarioFrom(root_, catalog_.front().at("id").get<std::string>());
        worker_ = std::thread([this] { run(); });
    }

    ~Playback() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        worker_.join();
    }

    const Json& catalog() const { return catalog_; }

    Json state() const {
        const std::lock_guard lock(mutex_);
        return stateLocked();
    }

    Json control(const Json& command) {
        const auto action = command.at("action").get<std::string>();
        std::optional<Scenario> selected;
        if (action == "select") {
            const auto id = command.at("scenario").get<std::string>();
            const auto match = [&id](const Json& entry) { return entry.at("id") == id; };
            if (std::none_of(catalog_.begin(), catalog_.end(), match)) {
                throw std::runtime_error("목록에 없는 시나리오입니다");
            }
            selected = scenarioFrom(root_, id);
        }

        const std::lock_guard lock(mutex_);
        if (selected) {
            reset();
            scenario_ = std::move(*selected);
        } else if (action == "restart") {
            reset();
            phase_ = "playing";
        } else if (action == "play") {
            if (phase_ == "ready" || phase_ == "paused") phase_ = "playing";
        } else if (action == "pause") {
            if (phase_ == "playing") phase_ = "paused";
        } else {
            throw std::runtime_error("지원하지 않는 재생 조작입니다");
        }
        condition_.notify_all();
        return stateLocked();
    }

private:
    void reset() {
        ++runId_;
        next_ = 0;
        phase_ = "ready";
        last_ = nullptr;
        pending_.reset();
        error_.clear();
        previousInside_ = false;
        events_ = Json::array();
    }

    Json stateLocked() const {
        return {{"run", runId_}, {"phase", phase_}, {"scenario", scenario_.manifest},
                {"completed", next_}, {"frame_count", scenario_.frames.size()},
                {"pending_t_ms", pending_ ? Json(*pending_) : Json(nullptr)},
                {"frame", last_}, {"events", events_}, {"error", error_}};
    }

    void run() {
        std::optional<Evaluator> evaluator;
        std::uint64_t openedRun{};
        std::unique_lock lock(mutex_);
        while (true) {
            condition_.wait(lock, [this] { return stopping_ || phase_ == "playing"; });
            if (stopping_) break;
            const auto run = runId_;
            const auto sample = scenario_.frames.at(next_);
            const auto count = scenario_.frames.size();
            const auto id = scenario_.manifest.at("id").get<std::string>();
            const auto origin = scenario_.origin;
            const auto startedAt = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            pending_ = sample.time;
            lock.unlock();

            Frame frame{};
            std::string error;
            try {
                if (!evaluator) evaluator.emplace(socket_);
                if (openedRun != run) {
                    evaluator->open(id, run, count);
                    openedRun = run;
                }
                frame = evaluator->evaluate(sample, origin);
            } catch (const std::exception& failure) {
                error = failure.what();
                evaluator.reset();
                openedRun = 0;
            }

            lock.lock();
            if (run != runId_) continue;
            pending_.reset();
            if (!error.empty()) {
                phase_ = "error";
                error_ = error;
                last_ = nullptr;
                continue;
            }

            const bool inside = frame.victim.has_value();
            const bool entry = inside && !previousInside_;
            const bool newUrgent = frame.urgent && (last_.is_null() || !last_.value("urgent", false));
            if (entry || newUrgent || (previousInside_ && !inside)) {
                if (events_.size() >= 40) events_.erase(events_.begin());
                events_.push_back({{"t_ms", sample.time}, {"entry", entry},
                                   {"urgent", newUrgent}, {"exit", previousInside_ && !inside}});
            }
            last_ = frameJson(frame, entry);
            last_["started_at_ms"] = startedAt;
            previousInside_ = inside;
            if (++next_ == count) phase_ = "ended";
            condition_.wait_for(lock, std::chrono::milliseconds(400),
                                [this, run] { return stopping_ || run != runId_ || phase_ != "playing"; });
        }
    }

    fs::path root_, socket_;
    Json catalog_;
    Scenario scenario_;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    bool stopping_{false};
    std::uint64_t runId_{1};
    std::size_t next_{};
    std::string phase_{"ready"}, error_;
    std::optional<Millis> pending_;
    bool previousInside_{};
    Json events_ = Json::array();
    Json last_;
    std::thread worker_;
};

void jsonResponse(httplib::Response& response, const Json& data, int status = 200) {
    response.status = status;
    response.set_content(data.dump(), "application/json; charset=utf-8");
}

int portFrom(std::string_view input) {
    int port{};
    const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), port);
    if (error != std::errc{} || end != input.data() + input.size() || port < 1024 || port > 65535) {
        throw std::runtime_error("1024~65535 범위의 포트가 필요합니다");
    }
    return port;
}
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "사용법: proximity_server PUBLIC_DATA SOCKET WEB_DIR PORT\n";
        return 2;
    }
    try {
        const auto port = portFrom(argv[4]);
        const auto host = "127.0.0.1:" + std::to_string(port);
        const auto origin = "http://" + host;
        const fs::path web = argv[3];
        Playback playback(argv[1], argv[2]);
        httplib::Server server;
        server.set_payload_max_length(8 * 1024);
        server.set_default_headers({{"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"},
                                    {"Content-Security-Policy", "default-src 'self'; img-src 'self' https://tile.openstreetmap.org; "
                                                                "object-src 'none'; frame-ancestors 'none'; base-uri 'none'"}});
        server.set_pre_routing_handler([&](const httplib::Request& request, httplib::Response& response) {
            if (request.get_header_value("Host") != host) {
                jsonResponse(response, {{"error", "127.0.0.1 주소로 접속하세요"}}, 403);
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });
        const auto addFile = [&](const std::string& route, const std::string& file, const char* mime) {
            const auto content = readText(web / file);
            server.Get(route, [content, mime](const auto&, auto& response) { response.set_content(content, mime); });
        };
        addFile("/", "index.html", "text/html; charset=utf-8");
        addFile("/styles.css", "styles.css", "text/css; charset=utf-8");
        addFile("/app.js", "app.js", "text/javascript; charset=utf-8");
        addFile("/korean.woff2", "korean.woff2", "font/woff2");
        server.Get("/api/scenarios", [&](const auto&, auto& res) { jsonResponse(res, playback.catalog()); });
        server.Get("/api/state", [&](const auto&, auto& res) { jsonResponse(res, playback.state()); });
        server.Post("/api/control", [&](const auto& request, auto& response) {
            if ((request.has_header("Origin") && request.get_header_value("Origin") != origin) ||
                request.get_header_value("Content-Type") != "application/json") {
                jsonResponse(response, {{"error", "이 관제 화면에서 재생을 조작하세요"}}, 403);
                return;
            }
            try {
                jsonResponse(response, playback.control(Json::parse(request.body)));
            } catch (const std::exception& failure) {
                jsonResponse(response, {{"error", failure.what()}}, 400);
            }
        });

        if (!server.bind_to_port("127.0.0.1", port)) {
            throw std::runtime_error("관제 서버의 포트를 열 수 없습니다");
        }
        std::cout << "관제 화면: " << origin << '\n' << std::flush;
        if (!server.listen_after_bind()) throw std::runtime_error("관제 서버를 실행할 수 없습니다");
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
