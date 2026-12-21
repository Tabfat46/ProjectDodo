#include "vk_webgpu_transport.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>

#include <emscripten.h>

namespace {
struct ReplyQueue {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<std::vector<uint8_t>> frames;
    std::string lost;
};
ReplyQueue g_replies;
}

namespace nx::vk_webgpu {

void send_frame(const uint8_t* bytes, size_t length) {
    if (!bytes || !length || length > UINT32_MAX) throw std::runtime_error("invalid WebGPU Vulkan frame");
    MAIN_THREAD_ASYNC_EM_ASM({
        const connection = globalThis.__projectdodoVkConnection;
        if (!connection) {
            const message = stringToNewUTF8("WebGPU Vulkan host connection is not initialized");
            _webvk_on_lost(message);
            _free(message);
        } else {
            const frame = HEAPU8.slice($0, $0 + $1);
            connection.feed(frame);
        }
    }, bytes, static_cast<uint32_t>(length));
}

std::vector<uint8_t> wait_frame() {
    std::unique_lock lock(g_replies.mutex);
    g_replies.ready.wait(lock, [] { return !g_replies.frames.empty() || !g_replies.lost.empty(); });
    if (!g_replies.lost.empty()) throw std::runtime_error(g_replies.lost);
    auto frame = std::move(g_replies.frames.front());
    g_replies.frames.pop_front();
    return frame;
}

}  // namespace nx::vk_webgpu

extern "C" EMSCRIPTEN_KEEPALIVE void webvk_on_reply(const uint8_t* bytes, uint32_t length) {
    if (!bytes || !length) return;
    std::vector<uint8_t> frame(bytes, bytes + length);
    {
        std::lock_guard lock(g_replies.mutex);
        g_replies.frames.push_back(std::move(frame));
    }
    g_replies.ready.notify_one();
}

extern "C" EMSCRIPTEN_KEEPALIVE void webvk_on_lost(const char* reason) {
    {
        std::lock_guard lock(g_replies.mutex);
        if (g_replies.lost.empty()) g_replies.lost = reason ? reason : "WebGPU Vulkan connection lost";
    }
    g_replies.ready.notify_all();
}
