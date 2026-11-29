#include "evaluation.hpp"

#include <chrono>
#include <cmath>

namespace proximity {
namespace {
using Clock = std::chrono::steady_clock;
double elapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

Json renderPosition(Geo position, Point point) {
    return {{"lat", position.lat}, {"lon", position.lon},
            {"east", point.east}, {"north", point.north}};
}
}

void expect(const Packet& packet, std::string_view type, std::uint64_t run, Millis t) {
    if (packet.meta.value("type", "") == "error") {
        throw std::runtime_error("피해자 노드에서 프레임 처리를 완료하지 못했습니다");
    }
    if (packet.meta.value("type", "") != type ||
        packet.meta.at("run").get<std::uint64_t>() != run ||
        packet.meta.at("t_ms").get<Millis>() != t) {
        throw std::runtime_error("피해자 노드 응답의 프레임이 일치하지 않습니다");
    }
}

Evaluator::Evaluator(const fs::path& socket) : channel_(Channel::connect(socket)) {
    auto ready = channel_.receive();
    if (ready.meta.value("type", "") != "keys" || ready.meta.value("version", 0) != 1 ||
        ready.meta.value("profile", "") != CryptoProfile) {
        throw std::runtime_error("피해자 노드 프로토콜 버전이 일치하지 않습니다");
    }
    lbcrypto::RingGSWBTKey keys;
    deserialize(std::move(ready.binary), keys);
    context_.GenerateBinFHEContext(CryptoPreset);
    context_.BTKeyLoad(keys);
#if NATIVEINT != 32
    // Deserialized keys do not initialize the lazy GINX tables. Build them
    // before the first gate can use the context from two threads.
    if (keys.BSkey32) context_.GetParams()->GetRingGSWParams()->GetMonomialsPrecon32();
#endif
}

void Evaluator::open(const std::string& id, std::uint64_t run, std::size_t expectedFrames) {
    channel_.send({{"type", "open"}, {"scenario", id}, {"run", run}});
    const auto reply = channel_.receive();
    expect(reply, "opened", run, 0);
    if (reply.meta.at("frames").get<std::size_t>() != expectedFrames) {
        throw std::runtime_error("두 GPS 파일의 프레임 수가 일치하지 않습니다");
    }
    run_ = run;
}

Frame Evaluator::evaluate(Sample offender, Geo origin) {
    const auto start = Clock::now();
    Frame frame{};
    frame.offender = offender;
    frame.offenderPoint = project(origin, offender.position);
    const auto offenderGrid = quantize(frame.offenderPoint);
    channel_.send({{"type", "sample"}, {"run", run_}, {"t_ms", offender.time}});

    const auto encrypted = channel_.receive();
    expect(encrypted, "encrypted", run_, offender.time);
    EncryptedPosition victim;
    deserialize(encrypted.binary, victim);
    const auto computation = Clock::now();
    const auto flag = evaluateDisclosure(context_, victim, offenderGrid);
    frame.evaluationMs = elapsedMs(computation);
    channel_.send({{"type", "flag"}, {"run", run_}, {"t_ms", offender.time}}, serialize(flag));

    const auto reply = channel_.receive();
    expect(reply, "decision", run_, offender.time);
    if (reply.meta.at("disclosed").get<bool>()) {
        frame.victim = geoFromJson(reply.meta.at("position"));
        frame.victimPoint = project(origin, *frame.victim);
        frame.distanceSquared = squaredDistance(offenderGrid, quantize(*frame.victimPoint));
        if (*frame.distanceSquared > DisclosureLimit) {
            throw std::runtime_error("공개된 프레임의 평문 거리와 1km 판정이 일치하지 않습니다");
        }
        frame.urgent = withinEmergency(*frame.distanceSquared);
    } else if (reply.meta.contains("position") || !reply.binary.empty()) {
        throw std::runtime_error("비공개 프레임의 응답 형식이 올바르지 않습니다");
    }
    frame.totalMs = elapsedMs(start);
    return frame;
}

Json frameJson(const Frame& frame, bool entry) {
    Json output = {{"t_ms", frame.offender.time},
                   {"offender", renderPosition(frame.offender.position, frame.offenderPoint)},
                   {"disclosed", frame.victim.has_value()}, {"urgent", frame.urgent}, {"entry", entry},
                   {"evaluation_ms", frame.evaluationMs}, {"total_ms", frame.totalMs},
                   {"stage", frame.urgent ? "urgent" : frame.victim ? "response" : "normal"}};
    if (frame.victim) {
        output["victim"] = renderPosition(*frame.victim, *frame.victimPoint);
        output["distance_m"] = std::sqrt(*frame.distanceSquared);
    }
    return output;
}
}
