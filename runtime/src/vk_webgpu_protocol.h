#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"

namespace nx::vk_webgpu {

struct Message {
    std::string json_text;
    std::vector<uint8_t> binary;
    json::Json root;
};

std::vector<uint8_t> encode_frame(std::string_view json_text, const uint8_t* binary = nullptr, size_t binary_size = 0);
Message decode_frame(const std::vector<uint8_t>& frame);
std::string json_escape(std::string_view value);
uint64_t json_u64(const json::Json* value, uint64_t fallback = 0);
int64_t json_i64(const json::Json* value, int64_t fallback = 0);
double json_number(const json::Json* value, double fallback = 0.0);
std::string json_string(const json::Json* value, std::string fallback = {});
bool json_bool(const json::Json* value, bool fallback = false);

// Send an unacknowledged operation, or synchronously request one reply. Requests are serialized;
// VkRenderer itself executes messages in order, and this keeps reply ownership unambiguous.
void send_oneway(const std::string& json_text, const uint8_t* binary = nullptr, size_t binary_size = 0);
Message request(const std::string& json_text, const uint8_t* binary = nullptr, size_t binary_size = 0);

}  // namespace nx::vk_webgpu
