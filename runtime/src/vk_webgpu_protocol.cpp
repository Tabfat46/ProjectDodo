#include "vk_webgpu_protocol.h"

#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>

#include "vk_webgpu_transport.h"

namespace nx::vk_webgpu {

namespace {
std::atomic<uint32_t> g_next_request{1};

void put_u32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
    out[offset + 0] = uint8_t(value);
    out[offset + 1] = uint8_t(value >> 8);
    out[offset + 2] = uint8_t(value >> 16);
    out[offset + 3] = uint8_t(value >> 24);
}

uint32_t get_u32(const std::vector<uint8_t>& in, size_t offset) {
    return uint32_t(in[offset]) | (uint32_t(in[offset + 1]) << 8) |
           (uint32_t(in[offset + 2]) << 16) | (uint32_t(in[offset + 3]) << 24);
}

std::string with_request_id(const std::string& json, uint32_t id) {
    if (json.size() < 2 || json.front() != '{' || json.back() != '}')
        throw std::invalid_argument("Vulkan protocol request must be a JSON object");
    std::string out;
    out.reserve(json.size() + 24);
    out.append(json.data(), json.size() - 1);
    if (json.size() > 2) out.push_back(',');
    out += "\"r\":";
    out += std::to_string(id);
    out.push_back('}');
    return out;
}

json::Json parse_json(const std::string& text) {
    json::Parser parser{text, 0, {}};
    json::Json root;
    if (!parser.value(root) || root.kind != json::Json::Object)
        throw std::runtime_error("invalid Vulkan host JSON reply: " + parser.error);
    parser.ws();
    if (parser.i != text.size()) throw std::runtime_error("trailing bytes in Vulkan host JSON reply");
    return root;
}
}

std::vector<uint8_t> encode_frame(std::string_view json_text, const uint8_t* binary, size_t binary_size) {
    if (json_text.size() > UINT32_MAX || binary_size > UINT32_MAX)
        throw std::length_error("Vulkan protocol frame is too large");
    const size_t padded_json = (json_text.size() + 3) & ~size_t(3);
    if (padded_json > UINT32_MAX - binary_size)
        throw std::length_error("Vulkan protocol frame length overflow");
    const uint32_t total = static_cast<uint32_t>(padded_json + binary_size);
    std::vector<uint8_t> frame(8 + total, 0);
    put_u32(frame, 0, total);
    put_u32(frame, 4, static_cast<uint32_t>(json_text.size()));
    std::memcpy(frame.data() + 8, json_text.data(), json_text.size());
    if (binary_size) std::memcpy(frame.data() + 8 + padded_json, binary, binary_size);
    return frame;
}

Message decode_frame(const std::vector<uint8_t>& frame) {
    if (frame.size() < 8) throw std::runtime_error("short Vulkan protocol frame");
    const uint32_t total = get_u32(frame, 0);
    const uint32_t json_size = get_u32(frame, 4);
    if (total != frame.size() - 8) throw std::runtime_error("Vulkan protocol frame length mismatch");
    const size_t padded_json = (size_t(json_size) + 3) & ~size_t(3);
    if (padded_json > total) throw std::runtime_error("Vulkan protocol JSON length exceeds frame");
    Message message;
    message.json_text.assign(reinterpret_cast<const char*>(frame.data() + 8), json_size);
    message.binary.assign(frame.begin() + 8 + padded_json, frame.end());
    message.root = parse_json(message.json_text);
    return message;
}

std::string json_escape(std::string_view value) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 15]);
                } else out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
    return out;
}

uint64_t json_u64(const json::Json* value, uint64_t fallback) {
    if (!value || value->kind != json::Json::Number) return fallback;
    char* end = nullptr;
    const unsigned long long n = std::strtoull(value->str.c_str(), &end, 10);
    return end && *end == 0 ? static_cast<uint64_t>(n) : fallback;
}

int64_t json_i64(const json::Json* value, int64_t fallback) {
    if (!value || value->kind != json::Json::Number) return fallback;
    char* end = nullptr;
    const long long n = std::strtoll(value->str.c_str(), &end, 10);
    return end && *end == 0 ? static_cast<int64_t>(n) : fallback;
}

double json_number(const json::Json* value, double fallback) {
    if (!value || value->kind != json::Json::Number) return fallback;
    char* end = nullptr;
    const double n = std::strtod(value->str.c_str(), &end);
    return end && *end == 0 && std::isfinite(n) ? n : fallback;
}

std::string json_string(const json::Json* value, std::string fallback) {
    return value && value->kind == json::Json::String ? value->str : std::move(fallback);
}

bool json_bool(const json::Json* value, bool fallback) {
    if (!value || value->kind != json::Json::Bool) return fallback;
    return value->str == "true";
}

void send_oneway(const std::string& json_text, const uint8_t* binary, size_t binary_size) {
    auto frame = encode_frame(json_text, binary, binary_size);
    send_frame(frame.data(), frame.size());
}

Message request(const std::string& json_text, const uint8_t* binary, size_t binary_size) {
    const uint32_t id = g_next_request.fetch_add(1, std::memory_order_relaxed);
    const std::string request_json = with_request_id(json_text, id);
    auto frame = encode_frame(request_json, binary, binary_size);
    send_frame(frame.data(), frame.size());
    Message reply = decode_frame(wait_frame());
    const json::Json* reply_id = reply.root.get("r");
    if (json_u64(reply_id) != id) {
        if (const auto* lost = reply.root.get("lost"))
            throw std::runtime_error("WebGPU Vulkan device lost: " + json_string(lost));
        throw std::runtime_error("unexpected WebGPU Vulkan reply id");
    }
    if (const auto* error = reply.root.get("err"))
        throw std::runtime_error("WebGPU Vulkan request failed: " + json_string(error));
    return reply;
}

}  // namespace nx::vk_webgpu
