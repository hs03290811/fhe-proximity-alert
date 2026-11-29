#include "protocol.hpp"

#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace proximity {
namespace {
constexpr std::size_t maxMetadata = 256 * 1024;
constexpr std::size_t maxKeyBundle = 1024ULL * 1024 * 1024;
constexpr std::size_t maxFrameCiphertext = 1024 * 1024;

std::runtime_error socketError(const char* operation) {
    return std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

int closeOnExec(int socket) {
    if (::fcntl(socket, F_SETFD, FD_CLOEXEC) < 0) {
        const auto error = socketError("소켓 close-on-exec 설정 실패");
        ::close(socket);
        throw error;
    }
    return socket;
}

int unixSocket() {
    const int socket = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (socket < 0) throw socketError("소켓 생성 실패");
    return closeOnExec(socket);
}

sockaddr_un address(const fs::path& path) {
    sockaddr_un value{};
    value.sun_family = AF_UNIX;
    const auto name = path.string();
    if (name.empty() || name.size() >= sizeof(value.sun_path)) {
        throw std::runtime_error("유닉스 소켓 경로 길이가 올바르지 않습니다");
    }
    std::memcpy(value.sun_path, name.c_str(), name.size() + 1);
    return value;
}

void writeBytes(int socket, const char* data, std::size_t remaining) {
    while (remaining) {
        const auto count = ::send(socket, data, remaining, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw socketError("피해자 노드 연결에 전송 실패");
        data += count;
        remaining -= count;
    }
}

void readBytes(int socket, char* data, std::size_t remaining) {
    while (remaining) {
        const auto count = ::recv(socket, data, remaining, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw socketError("피해자 노드 연결에서 수신 실패");
        if (!count) throw std::runtime_error("피해자 노드 연결이 종료되었습니다");
        data += count;
        remaining -= count;
    }
}

void checkSizes(std::size_t meta, std::size_t binary, std::size_t limit) {
    if (!meta || meta > maxMetadata || binary > limit) {
        throw std::runtime_error("피해자 노드 메시지 크기가 올바르지 않습니다");
    }
}
}

Channel::Channel(int socket) : socket_(socket) {}
Channel::~Channel() { if (socket_ >= 0) ::close(socket_); }
Channel::Channel(Channel&& other) noexcept : socket_(std::exchange(other.socket_, -1)) {}
Channel& Channel::operator=(Channel&& other) noexcept {
    if (this != &other) {
        if (socket_ >= 0) ::close(socket_);
        socket_ = std::exchange(other.socket_, -1);
    }
    return *this;
}

Channel Channel::connect(const fs::path& path) {
    const auto target = address(path);
    const int socket = unixSocket();
    Channel channel(socket);
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) < 0) {
        throw socketError("피해자 노드에 연결할 수 없습니다");
    }
    const timeval timeout{120, 0};
    if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        ::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        throw socketError("피해자 노드 연결 제한 시간 설정 실패");
    }
    return channel;
}

void Channel::send(const Json& meta, std::string_view binary) const {
    const auto encoded = meta.dump();
    checkSizes(encoded.size(), binary.size(), meta.value("type", "") == "keys" ? maxKeyBundle : maxFrameCiphertext);
    const std::array header{htonl(encoded.size()), htonl(binary.size())};
    writeBytes(socket_, reinterpret_cast<const char*>(header.data()), sizeof(header));
    writeBytes(socket_, encoded.data(), encoded.size());
    writeBytes(socket_, binary.data(), binary.size());
}

Packet Channel::receive() const {
    std::array<std::uint32_t, 2> header{};
    readBytes(socket_, reinterpret_cast<char*>(header.data()), sizeof(header));
    const auto metaSize = ntohl(header[0]);
    const auto binarySize = ntohl(header[1]);
    checkSizes(metaSize, binarySize, maxKeyBundle);
    std::string meta(metaSize, '\0');
    readBytes(socket_, meta.data(), meta.size());
    auto parsed = Json::parse(meta);
    if (parsed.value("type", "") != "keys") checkSizes(metaSize, binarySize, maxFrameCiphertext);
    std::string binary(binarySize, '\0');
    readBytes(socket_, binary.data(), binary.size());
    return {std::move(parsed), std::move(binary)};
}

Listener::Listener(const fs::path& path) : path_(path), socket_(-1) {
    const auto target = address(path);
    socket_ = unixSocket();
    const auto formerMask = ::umask(0077);
    const int result = ::bind(socket_, reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    ::umask(formerMask);
    if (result < 0) {
        const auto error = socketError("피해자 노드 소켓을 열 수 없습니다");
        ::close(socket_);
        throw error;
    }
    if (::listen(socket_, 4) < 0) {
        const auto error = socketError("피해자 노드 소켓 대기 실패");
        ::unlink(path_.c_str());
        ::close(socket_);
        throw error;
    }
}

Listener::~Listener() {
    ::close(socket_);
    ::unlink(path_.c_str());
}

Channel Listener::accept() const {
    int peer;
    do {
        peer = ::accept(socket_, nullptr, nullptr);
    } while (peer < 0 && errno == EINTR);
    if (peer < 0) throw socketError("피해자 노드 연결 수신 실패");
    return Channel(closeOnExec(peer));
}
}
