#include "vk_webgpu_protocol.h"

#include <cassert>
#include <cstring>
#include <iostream>

namespace nx::vk_webgpu {
namespace {
std::vector<uint8_t> last_sent;
}
void send_frame(const uint8_t* bytes, size_t length) {
    last_sent.assign(bytes, bytes + length);
}
std::vector<uint8_t> wait_frame() {
    return encode_frame("{\"r\":1,\"version\":1,\"ok\":true}", nullptr, 0);
}
}

int main() {
    using namespace nx::vk_webgpu;
    const std::string json = "{\"op\":\"hello\",\"text\":\"a\\n\\\"b\"}";
    const uint8_t binary[] = {0, 1, 2, 127, 255};
    auto frame = encode_frame(json, binary, sizeof binary);
    auto decoded = decode_frame(frame);
    assert(decoded.json_text == json);
    assert(decoded.binary.size() == sizeof binary);
    assert(std::memcmp(decoded.binary.data(), binary, sizeof binary) == 0);
    assert(json_string(decoded.root.get("text")) == "a\n\"b");

    const std::string escaped = json_escape("quote \" slash \\ line\n");
    auto parsed = decode_frame(encode_frame("{\"value\":" + escaped + "}"));
    assert(json_string(parsed.root.get("value")) == "quote \" slash \\ line\n");

    auto reply = request("{\"op\":\"hello\"}");
    assert(json_u64(reply.root.get("r")) == 1);
    assert(json_u64(reply.root.get("version")) == 1);
    assert(json_bool(reply.root.get("ok")));

    bool rejected = false;
    try {
        decode_frame(std::vector<uint8_t>{1, 2, 3});
    } catch (...) {
        rejected = true;
    }
    assert(rejected);
    std::cout << "WebGPU Vulkan protocol: all checks passed\n";
}
