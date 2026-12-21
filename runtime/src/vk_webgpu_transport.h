#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace nx::vk_webgpu {

// One framed request is delivered to the browser main thread; replies arrive asynchronously
// from VkRenderer's send callback. The game/renderer worker may block waiting for a reply.
void send_frame(const uint8_t* bytes, size_t length);
std::vector<uint8_t> wait_frame();

}  // namespace nx::vk_webgpu

extern "C" {
void webvk_on_reply(const uint8_t* bytes, uint32_t length);
void webvk_on_lost(const char* reason);
}
