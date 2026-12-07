#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Console::Attach {

enum class FrameType : uint8_t { Hello = 1, Data = 2, Resize = 3, Close = 4 };

constexpr size_t FrameHeaderSize = 5;
constexpr size_t MaxFramePayload = 1024 * 1024;

struct AttachHello {
    std::string path;
    bool logs = true;
    uint16_t cols = 80;
    uint16_t rows = 24;
};

enum class DecodeStatus : uint8_t { Ok, Incomplete, Invalid };

inline void appendU16(std::string& out, uint16_t value) {
    out.push_back(static_cast<char>(value & 0xff));
    out.push_back(static_cast<char>((value >> 8) & 0xff));
}

inline void appendU32(std::string& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<char>((value >> shift) & 0xff));
}

inline uint16_t readU16(const char* data) {
    return static_cast<uint16_t>(static_cast<unsigned char>(data[0])) |
           (static_cast<uint16_t>(static_cast<unsigned char>(data[1])) << 8);
}

inline uint32_t readU32(const char* data) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value |= static_cast<uint32_t>(static_cast<unsigned char>(data[i])) << (i * 8);
    return value;
}

inline std::string encodeFrame(FrameType type, std::string_view payload) {
    std::string out;
    out.reserve(FrameHeaderSize + payload.size());
    out.push_back(static_cast<char>(type));
    appendU32(out, static_cast<uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

inline std::string encodeHello(const AttachHello& hello) {
    std::string payload;
    payload.reserve(9 + hello.path.size());
    payload.push_back(hello.logs ? 1 : 0);
    appendU16(payload, hello.cols);
    appendU16(payload, hello.rows);
    appendU32(payload, static_cast<uint32_t>(hello.path.size()));
    payload.append(hello.path);
    return encodeFrame(FrameType::Hello, payload);
}

inline std::optional<AttachHello> decodeHello(std::string_view payload) {
    if (payload.size() < 9) return std::nullopt;
    AttachHello hello;
    hello.logs = payload[0] != 0;
    hello.cols = readU16(payload.data() + 1);
    hello.rows = readU16(payload.data() + 3);
    const uint32_t pathLen = readU32(payload.data() + 5);
    if (pathLen != payload.size() - 9) return std::nullopt;
    hello.path.assign(payload.substr(9));
    return hello;
}

inline std::string encodeResize(uint16_t cols, uint16_t rows) {
    std::string payload;
    payload.reserve(4);
    appendU16(payload, cols);
    appendU16(payload, rows);
    return encodeFrame(FrameType::Resize, payload);
}

inline std::optional<std::pair<uint16_t, uint16_t>> decodeResize(std::string_view payload) {
    if (payload.size() != 4) return std::nullopt;
    return std::pair{readU16(payload.data()), readU16(payload.data() + 2)};
}

inline DecodeStatus tryDecodeFrame(std::string& buffer, FrameType& type, std::string& payload) {
    if (buffer.size() < FrameHeaderSize) return DecodeStatus::Incomplete;
    const uint8_t rawType = static_cast<uint8_t>(buffer[0]);
    if (rawType < static_cast<uint8_t>(FrameType::Hello) || rawType > static_cast<uint8_t>(FrameType::Close))
        return DecodeStatus::Invalid;
    const uint32_t length = readU32(buffer.data() + 1);
    if (length > MaxFramePayload) return DecodeStatus::Invalid;
    if (buffer.size() < FrameHeaderSize + length) return DecodeStatus::Incomplete;
    type = static_cast<FrameType>(rawType);
    payload.assign(buffer.data() + FrameHeaderSize, length);
    buffer.erase(0, FrameHeaderSize + length);
    return DecodeStatus::Ok;
}

}
