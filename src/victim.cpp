#include "evaluation.hpp"

#include <iostream>

using namespace proximity;

namespace {
void serve(const Channel& channel, const fs::path& directory, const lbcrypto::BinFHEContext& context,
           const lbcrypto::LWEPrivateKey& key) {
    channel.send({{"type", "keys"}, {"version", 1}, {"profile", CryptoProfile}}, serialize(context.GetBTKey()));
    std::vector<Sample> samples;
    std::uint64_t activeRun{};
    std::size_t next{};
    Geo origin{};
    while (true) {
        const auto command = channel.receive();
        const auto type = command.meta.at("type").get<std::string>();
        const auto run = command.meta.at("run").get<std::uint64_t>();
        if (type == "open") {
            const auto id = command.meta.at("scenario").get<std::string>();
            validateId(id);
            const auto path = directory / id;
            origin = geoFromJson(readJson(path / "scenario.json").at("origin"));
            samples = readGps(path / "victim_gps.csv");
            activeRun = run;
            next = 0;
            channel.send({{"type", "opened"}, {"run", run}, {"t_ms", 0}, {"frames", samples.size()}});
            continue;
        }
        if (type != "sample" || run != activeRun || next >= samples.size() ||
            command.meta.at("t_ms").get<Millis>() != samples[next].time) {
            throw std::runtime_error("피해자 GPS 시각과 평가 요청이 일치하지 않습니다");
        }

        const auto sample = samples[next];
        const auto encrypted = encryptPosition(context, key, quantize(project(origin, sample.position)));
        channel.send({{"type", "encrypted"}, {"run", run}, {"t_ms", sample.time}}, serialize(encrypted));
        const auto returned = channel.receive();
        expect(returned, "flag", run, sample.time);
        Ciphertext flag;
        deserialize(returned.binary, flag);
        if (!flag) throw std::runtime_error("위치 공개 플래그가 비어 있습니다");
        lbcrypto::LWEPlaintext value = -1;
        context.Decrypt(key, flag, &value);
        if (value != 0 && value != 1) throw std::runtime_error("위치 공개 플래그가 이진값이 아닙니다");

        Json decision = {{"type", "decision"}, {"run", run}, {"t_ms", sample.time}, {"disclosed", value == 1}};
        if (value == 1) decision["position"] = geoJson(sample.position);
        channel.send(decision);
        ++next;
    }
}
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "사용법: proximity_victim PRIVATE_DATA SOCKET\n";
        return 2;
    }
    try {
        lbcrypto::BinFHEContext context;
        context.GenerateBinFHEContext(CryptoPreset);
        const auto key = context.KeyGen();
        context.BTKeyGen(key);
        Listener listener(argv[2]);
        std::cerr << "피해자 노드 준비 완료 (" << CryptoProfile << ")\n";
        while (true) {
            auto channel = listener.accept();
            try {
                serve(channel, argv[1], context, key);
            } catch (const std::exception& failure) {
                if (std::string_view(failure.what()) != "피해자 노드 연결이 종료되었습니다") {
                    std::cerr << "피해자 노드 요청 실패: " << failure.what() << '\n';
                    try { channel.send({{"type", "error"}}); } catch (const std::exception&) {}
                }
            }
        }
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
