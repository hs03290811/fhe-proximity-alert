#pragma once

#include "data.hpp"

#include <binfhecontext-ser.h>
#include <sstream>
#include <stdexcept>

namespace proximity {
using Ciphertext = lbcrypto::LWECiphertext;

struct EncryptedPosition {
    std::vector<Ciphertext> east;
    std::vector<Ciphertext> north;

    template<class Archive> void serialize(Archive& archive) {
        archive(east, north);
    }
};

template<class T> std::string serialize(const T& value) {
    std::ostringstream stream(std::ios::binary);
    lbcrypto::Serial::Serialize(value, stream, lbcrypto::SerType::BINARY);
    return std::move(stream).str();
}

template<class T> void deserialize(std::string value, T& result) {
    std::istringstream stream(std::move(value), std::ios::binary);
    lbcrypto::Serial::Deserialize(result, stream, lbcrypto::SerType::BINARY);
    if (stream.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("OpenFHE 메시지 뒤에 읽지 않은 데이터가 있습니다");
    }
}

EncryptedPosition encryptPosition(const lbcrypto::BinFHEContext& context,
                                  const lbcrypto::LWEPrivateKey& key, Grid position);
Ciphertext evaluateDisclosure(const lbcrypto::BinFHEContext& context,
                              const EncryptedPosition& victim, Grid offender);
Ciphertext compareDisclosure(const lbcrypto::BinFHEContext& context,
                             const std::vector<Ciphertext>& distanceBits);
}
