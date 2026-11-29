#pragma once

#include "data.hpp"

#include <string_view>

namespace proximity {
struct Packet {
    Json meta;
    std::string binary;
};

class Channel {
public:
    explicit Channel(int socket);
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;
    Channel(Channel&& other) noexcept;
    Channel& operator=(Channel&& other) noexcept;

    void send(const Json& meta, std::string_view binary = {}) const;
    Packet receive() const;
    static Channel connect(const fs::path& socket);

private:
    int socket_;
};

class Listener {
public:
    explicit Listener(const fs::path& path);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    Channel accept() const;

private:
    fs::path path_;
    int socket_;
};
}
