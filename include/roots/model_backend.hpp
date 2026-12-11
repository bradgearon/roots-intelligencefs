// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
namespace roots::runtime {
// Platform-neutral model contract. No GPU, OS or transport headers.
struct model_spec {
    std::string weights, device;
    std::string format="gguf", loader="mmap", options_json="{}";
    std::uint32_t context=4096, gpu_layers=999;
};
struct message { std::string role, content; };
struct request {
    std::uint32_t max_tokens=256;
    std::string prompt;
    std::vector<message> messages;
    std::string tools_json, tool_choice_json;
};
using output=std::function<void(std::string_view)>;
class model_backend {
public:
    virtual ~model_backend()=default;
    virtual void load(const model_spec&)=0;
    virtual void unload()=0;
    virtual void generate(const request&,const output&)=0;
};
// Exclusive lifecycle thread. Alternate adapters implement this factory.
std::unique_ptr<model_backend> make_backend(std::uint64_t idle_pool_bytes);
}
