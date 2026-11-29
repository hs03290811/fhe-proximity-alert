#pragma once

#include "crypto.hpp"
#include "protocol.hpp"

#include <optional>

namespace proximity {

inline constexpr auto CryptoPreset = lbcrypto::STD128;
inline constexpr auto CryptoProfile = "OpenFHE-1.6.1-BinFHE-STD128";

struct Frame {
    Sample offender;
    std::optional<Geo> victim;
    std::optional<std::int64_t> distanceSquared;
    bool urgent{};
    double evaluationMs{};
    double totalMs{};
    Point offenderPoint{};
    std::optional<Point> victimPoint;
};

void expect(const Packet& packet, std::string_view type, std::uint64_t run, Millis t);
Json frameJson(const Frame& frame, bool entry);

class Evaluator {
public:
    explicit Evaluator(const fs::path& socket);
    void open(const std::string& id, std::uint64_t run, std::size_t expectedFrames);
    Frame evaluate(Sample offender, Geo origin);

private:
    Channel channel_;
    lbcrypto::BinFHEContext context_;
    std::uint64_t run_{};
};
}
