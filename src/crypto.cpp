#include "crypto.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <thread>

namespace proximity {
namespace {
using namespace lbcrypto;

struct Bit {
    Ciphertext encrypted{};
    bool value{};
};
using Bits = std::vector<Bit>;
using Columns = std::array<Bits, DistanceBits>;

template<class Function> void parallelFor(std::size_t count, Function work) {
    const auto concurrency = std::clamp(std::thread::hardware_concurrency(), 1U, 8U);
    const auto workers = std::min<std::size_t>(count, concurrency);
    std::atomic<std::size_t> next{0};
    const auto run = [&] {
        for (auto i = next.fetch_add(1); i < count; i = next.fetch_add(1)) work(i);
    };
    std::vector<std::future<void>> tasks;
    for (std::size_t i = 1; i < workers; ++i) tasks.push_back(std::async(std::launch::async, run));
    run();
    for (auto& task : tasks) task.get();
}

class Circuit {
public:
    explicit Circuit(const BinFHEContext& context) : context_(context) {}

    Bit invert(const Bit& a) const {
        if (!a.encrypted) return {{}, !a.value};
        return {context_.EvalNOT(a.encrypted)};
    }

    Bit andBit(const Bit& a, const Bit& b) const {
        if (!a.encrypted) return a.value ? b : a;
        if (!b.encrypted) return b.value ? a : b;
        if (a.encrypted == b.encrypted) return a;
        return {context_.EvalBinGate(AND, a.encrypted, b.encrypted)};
    }

    Bit orBit(const Bit& a, const Bit& b) const {
        if (!a.encrypted) return a.value ? a : b;
        if (!b.encrypted) return b.value ? b : a;
        if (a.encrypted == b.encrypted) return a;
        return {context_.EvalBinGate(OR, a.encrypted, b.encrypted)};
    }

    Bit xorBit(const Bit& a, const Bit& b) const {
        if (!a.encrypted) return a.value ? invert(b) : b;
        if (!b.encrypted) return b.value ? invert(a) : a;
        if (a.encrypted == b.encrypted) return {};
        return {context_.EvalBinGate(XOR, a.encrypted, b.encrypted)};
    }

    Bit majority(const Bit& a, const Bit& b, const Bit& c) const {
        if (!a.encrypted) return a.value ? orBit(b, c) : andBit(b, c);
        if (!b.encrypted) return b.value ? orBit(a, c) : andBit(a, c);
        if (!c.encrypted) return c.value ? orBit(a, b) : andBit(a, b);
        if (a.encrypted == b.encrypted || a.encrypted == c.encrypted) return a;
        if (b.encrypted == c.encrypted) return b;
        return {context_.EvalBinGate(MAJORITY, {a.encrypted, b.encrypted, c.encrypted})};
    }

    Bits absoluteDifference(const std::vector<Ciphertext>& position, int publicPosition) const {
        // Offset coordinates into [0, 8190]. A 14-bit two's-complement difference
        // can represent both extremes. Its magnitude needs only 13 bits.
        constexpr int width = CoordinateBits + 1;
        constexpr unsigned mask = (1U << width) - 1;
        const unsigned negative = static_cast<unsigned>(-(publicPosition + GridLimit)) & mask;
        Bits difference;
        Bit carry;
        for (int i = 0; i < width; ++i) {
            const Bit a{i < CoordinateBits ? position.at(i) : nullptr};
            const Bit b{{}, ((negative >> i) & 1U) != 0};
            difference.push_back(xorBit(xorBit(a, b), carry));
            if (i + 1 < width) carry = majority(a, b, carry);
        }

        const auto sign = difference.back();
        carry = sign;
        Bits result;
        for (int i = 0; i < CoordinateBits; ++i) {
            const auto flipped = xorBit(difference[i], sign);
            result.push_back(xorBit(flipped, carry));
            if (i + 1 < CoordinateBits) carry = andBit(flipped, carry);
        }
        return result;
    }

    Columns squareTerms(const Bits& east, const Bits& north) const {
        struct Product {
            int column;
            Bit left, right, result;
        };
        Columns columns;
        std::vector<Product> products;
        for (const auto* magnitude : {&east, &north}) {
            for (int i = 0; i < CoordinateBits; ++i) {
                // b_i² = b_i, and doubling an off-diagonal product shifts it one bit.
                columns[2 * i].push_back(magnitude->at(i));
                for (int j = i + 1; j < CoordinateBits; ++j) {
                    products.push_back({i + j + 1, magnitude->at(i), magnitude->at(j), {}});
                }
            }
        }
        parallelFor(products.size(), [&](std::size_t index) {
            auto& product = products[index];
            product.result = andBit(product.left, product.right);
        });
        for (auto& product : products) columns[product.column].push_back(std::move(product.result));
        return columns;
    }

    Bits sumColumns(Columns columns) const {
        struct Triple {
            std::size_t index;
            Bit a, b, c, sum, carry;
        };
        // Reduce both squares into two rows using independent full adders per round.
        while (true) {
            std::vector<Triple> triples;
            for (std::size_t i = 0; i < columns.size(); ++i) {
                auto& column = columns[i];
                while (column.size() >= 3) triples.push_back({i, pop(column), pop(column), pop(column), {}, {}});
            }
            if (triples.empty()) break;
            parallelFor(triples.size(), [&](std::size_t index) {
                auto& item = triples[index];
                item.sum = xorBit(xorBit(item.a, item.b), item.c);
                item.carry = majority(item.a, item.b, item.c);
            });
            for (auto& item : triples) {
                columns[item.index].push_back(std::move(item.sum));
                if (item.index + 1 < columns.size()) {
                    columns[item.index + 1].push_back(std::move(item.carry));
                }
            }
        }

        Bits result;
        Bit carry;
        for (const auto& column : columns) {
            const auto a = column.empty() ? Bit{} : column.front();
            const auto b = column.size() < 2 ? Bit{} : column.back();
            result.push_back(xorBit(xorBit(a, b), carry));
            carry = majority(a, b, carry);
        }
        return result;
    }

    Ciphertext withinLimit(const Bits& distance) const {
        Bit within{{}, true};
        for (std::size_t i = 0; i < distance.size(); ++i) {
            const auto notSet = invert(distance[i]);
            if ((DisclosureLimit >> i) & 1) {
                within = orBit(notSet, within);
            } else {
                within = andBit(notSet, within);
            }
        }
        return within.encrypted ? within.encrypted : context_.EvalConstant(within.value);
    }

private:
    static Bit pop(Bits& column) {
        auto item = std::move(column.back());
        column.pop_back();
        return item;
    }

    const BinFHEContext& context_;
};

std::vector<Ciphertext> encryptCoordinate(const BinFHEContext& context,
                                          const LWEPrivateKey& key, int coordinate) {
    const auto offset = static_cast<unsigned>(coordinate + GridLimit);
    std::vector<Ciphertext> result;
    result.reserve(CoordinateBits);
    for (int i = 0; i < CoordinateBits; ++i) {
        result.push_back(context.Encrypt(key, (offset >> i) & 1U));
    }
    return result;
}

void checkBits(const std::vector<Ciphertext>& bits, std::size_t width) {
    if (bits.size() != width || std::any_of(bits.begin(), bits.end(),
                                          [](const auto& bit) { return !bit; })) {
        throw std::runtime_error("암호문 비트열의 형식이 올바르지 않습니다");
    }
}
}

EncryptedPosition encryptPosition(const BinFHEContext& context, const LWEPrivateKey& key,
                                  Grid position) {
    return {encryptCoordinate(context, key, position.east),
            encryptCoordinate(context, key, position.north)};
}

Ciphertext evaluateDisclosure(const BinFHEContext& context,
                              const EncryptedPosition& victim, Grid offender) {
    checkBits(victim.east, CoordinateBits);
    checkBits(victim.north, CoordinateBits);
    const Circuit circuit(context);
    auto east = std::async(std::launch::async, [&] {
        return circuit.absoluteDifference(victim.east, offender.east);
    });
    const auto north = circuit.absoluteDifference(victim.north, offender.north);
    return circuit.withinLimit(circuit.sumColumns(circuit.squareTerms(east.get(), north)));
}

Ciphertext compareDisclosure(const BinFHEContext& context,
                             const std::vector<Ciphertext>& distanceBits) {
    checkBits(distanceBits, DistanceBits);
    Bits bits;
    for (const auto& encrypted : distanceBits) bits.push_back({encrypted});
    return Circuit(context).withinLimit(bits);
}
}
