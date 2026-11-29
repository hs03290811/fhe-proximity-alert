#include "evaluation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace proximity;

namespace {
struct Truth {
    Millis time;
    double distance;
};

std::vector<Truth> readTruth(const fs::path& path) {
    std::ifstream stream(path);
    std::string line;
    if (!std::getline(stream, line) || line != "t_ms,v_e_m,v_n_m,a_e_m,a_n_m,d_true_m") {
        throw std::runtime_error("참값 CSV를 읽을 수 없습니다");
    }
    std::vector<Truth> rows;
    while (std::getline(stream, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream fields(line);
        double ve, vn, ae, an;
        Truth row{};
        if (!(fields >> row.time >> ve >> vn >> ae >> an >> row.distance) ||
            !std::isfinite(row.distance) || row.distance < 0 || !(fields >> std::ws).eof()) {
            throw std::runtime_error("참값 CSV 행의 형식이 올바르지 않습니다");
        }
        rows.push_back(row);
    }
    return rows;
}

std::array<std::uint64_t, 2> referenceDistance(Grid a, Grid v) {
    const auto dx = static_cast<std::int64_t>(a.east) - v.east;
    const auto dy = static_cast<std::int64_t>(a.north) - v.north;
    return {static_cast<std::uint64_t>(dx * dx), static_cast<std::uint64_t>(dy * dy)};
}

int verify(const fs::path& root, const fs::path& socket, const std::string& id,
           const fs::path& reportPath, const fs::path& templatePath) {
    if (reportPath.extension() != ".html") throw std::runtime_error("검증 보고서는 .html 경로가 필요합니다");
    validateId(id);
    const auto base = root / "public" / id;
    const auto manifest = readJson(base / "scenario.json");
    const auto origin = geoFromJson(manifest.at("origin"));
    const auto offender = readGps(base / "offender_gps.csv");
    const auto victim = readGps(root / "private" / id / "victim_gps.csv");
    const auto truth = readTruth(root / "verification" / id / "truth.csv");
    if (offender.size() != victim.size() || truth.size() != offender.size()) {
        throw std::runtime_error("검증 파일의 프레임 수가 다릅니다");
    }

    Evaluator evaluator(socket);
    evaluator.open(id, 1, offender.size());
    Json rows = Json::array();
    unsigned disclosureMismatch{}, emergencyMismatch{}, fpDisclosure{}, fnDisclosure{}, fpUrgent{}, fnUrgent{};
    std::vector<double> evaluationTimes, totalTimes;
    Json truthDisclosureEntry, truthUrgentEntry, actualDisclosureEntry, actualUrgentEntry;
    bool previousInside = false;
    for (std::size_t i = 0; i < offender.size(); ++i) {
        const auto time = offender[i].time;
        if (victim[i].time != time || truth[i].time != time) {
            throw std::runtime_error("검증 파일의 시각이 일치하지 않습니다");
        }

        const auto a = project(origin, offender[i].position);
        const auto v = project(origin, victim[i].position);
        const auto [dx2, dy2] = referenceDistance(quantize(a), quantize(v));
        const auto squared = dx2 + dy2;
        const bool referenceDisclosure = squared <= DisclosureLimit;
        const bool referenceEmergency = squared <= EmergencyLimit;
        const bool truthDisclosure = truth[i].distance <= 1000;
        const bool truthEmergency = truth[i].distance <= 100;
        const auto frame = evaluator.evaluate(offender[i], origin);
        const bool inside = frame.victim.has_value();
        const bool entry = inside && !previousInside;
        previousInside = inside;
        const bool sameCoordinates = !inside ||
            (frame.victim->lat == victim[i].position.lat && frame.victim->lon == victim[i].position.lon);
        disclosureMismatch += (referenceDisclosure != inside || !sameCoordinates);
        emergencyMismatch += (referenceEmergency != frame.urgent);
        fpDisclosure += inside && !truthDisclosure;
        fnDisclosure += !inside && truthDisclosure;
        fpUrgent += frame.urgent && !truthEmergency;
        fnUrgent += !frame.urgent && truthEmergency;
        if (truthDisclosure && truthDisclosureEntry.is_null()) truthDisclosureEntry = time;
        if (truthEmergency && truthUrgentEntry.is_null()) truthUrgentEntry = time;
        if (inside && actualDisclosureEntry.is_null()) actualDisclosureEntry = time;
        if (frame.urgent && actualUrgentEntry.is_null()) actualUrgentEntry = time;
        evaluationTimes.push_back(frame.evaluationMs);
        totalTimes.push_back(frame.totalMs);

        rows.push_back({{"t_ms", time}, {"truth_m", truth[i].distance},
                        {"observed_m", std::hypot(a.east - v.east, a.north - v.north)},
                        {"grid_m", std::sqrt(squared)}, {"reference_1km", referenceDisclosure},
                        {"reference_100m", referenceEmergency}, {"disclosed", inside},
                        {"server_100m", inside ? Json(frame.urgent) : Json(nullptr)}, {"entry", entry},
                        {"evaluation_ms", frame.evaluationMs}, {"total_ms", frame.totalMs}});
        std::cout << id << ' ' << i + 1 << '/' << offender.size() << " t=" << time << "ms "
                  << (frame.urgent ? "긴급" : inside ? "1km 대응" : "평상시 감시")
                  << " OpenFHE " << static_cast<int>(frame.evaluationMs) << "ms\n" << std::flush;
    }

    const auto percentile = [](std::vector<double> values, double p) {
        std::sort(values.begin(), values.end());
        return values[static_cast<std::size_t>(std::ceil(p * values.size())) - 1];
    };
    const Json summary = {{"disclosure_mismatches", disclosureMismatch}, {"emergency_mismatches", emergencyMismatch},
                          {"fp_1km", fpDisclosure}, {"fn_1km", fnDisclosure},
                          {"fp_100m", fpUrgent}, {"fn_100m", fnUrgent},
                          {"truth_entry_1km_ms", truthDisclosureEntry}, {"truth_entry_100m_ms", truthUrgentEntry},
                          {"actual_entry_1km_ms", actualDisclosureEntry}, {"actual_entry_100m_ms", actualUrgentEntry},
                          {"fhe_p50_ms", percentile(evaluationTimes, .5)}, {"fhe_p95_ms", percentile(evaluationTimes, .95)},
                          {"total_p50_ms", percentile(totalTimes, .5)}, {"total_p95_ms", percentile(totalTimes, .95)}};
    const Json report = {{"id", id}, {"title", manifest.at("title")}, {"summary", summary}, {"frames", rows}};
    auto reportJson = reportPath;
    reportJson.replace_extension(".json");
    std::ofstream jsonFile(reportJson);
    jsonFile.exceptions(std::ios::badbit | std::ios::failbit);
    jsonFile << report.dump(2) << '\n';
    jsonFile.close();

    auto html = readText(templatePath);
    auto json = report.dump(-1, ' ', true);
    std::string safeJson;
    for (char character : json) {
        if (character == '<') safeJson += "\\u003c";
        else safeJson += character;
    }
    const std::string marker = "<!-- REPORT_DATA -->";
    const auto position = html.find(marker);
    if (position == std::string::npos) throw std::runtime_error("검증 보고서 템플릿이 올바르지 않습니다");
    html.replace(position, marker.size(), safeJson);
    std::ofstream htmlFile(reportPath);
    htmlFile.exceptions(std::ios::badbit | std::ios::failbit);
    htmlFile << html;
    htmlFile.close();
    std::cout << summary.dump(2) << '\n';
    return disclosureMismatch || emergencyMismatch ? 1 : 0;
}

int comparatorTest() {
    lbcrypto::BinFHEContext context;
    context.GenerateBinFHEContext(CryptoPreset);
    const auto key = context.KeyGen();
    context.BTKeyGen(key);
    for (int delta : {-1, 0, 1}) {
        std::vector<Ciphertext> distance;
        for (int bit = 0; bit < DistanceBits; ++bit) {
            distance.push_back(context.Encrypt(key, ((DisclosureLimit + delta) >> bit) & 1));
        }
        lbcrypto::LWEPlaintext result{};
        context.Decrypt(key, compareDisclosure(context, distance), &result);
        if (result != (delta <= 0) || withinEmergency(EmergencyLimit + delta) != (delta <= 0)) {
            throw std::runtime_error("경계값 비교 시험 실패");
        }
    }
    std::cout << "두 비교기의 T−1, T, T+1 시험 통과\n";
    return 0;
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--comparator-test") return comparatorTest();
        if (argc != 6) {
            std::cerr << "사용법: proximity_verify DATA_ROOT SOCKET SCENARIO REPORT.html TEMPLATE.html\n"
                         "        proximity_verify --comparator-test\n";
            return 2;
        }
        return verify(argv[1], argv[2], argv[3], argv[4], argv[5]);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
