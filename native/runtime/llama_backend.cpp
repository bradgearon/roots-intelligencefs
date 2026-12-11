// SPDX-License-Identifier: MIT
#include <roots/model_backend.hpp>
#include "llama.h"
#include "ggml-backend.h"
#ifdef ROOTS_NVME_POOL
#include "wds-vulkan-pool-api.h"
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
namespace roots::runtime {
namespace {
using model_ptr=std::unique_ptr<llama_model,decltype(&llama_model_free)>;
struct context_deleter{void operator()(llama_context* p)const{if(p){llama_synchronize(p);llama_free(p);}}};
using context_ptr=std::unique_ptr<llama_context,context_deleter>;
using sampler_ptr=std::unique_ptr<llama_sampler,decltype(&llama_sampler_free)>;
class llama_runtime final:public model_backend{
    model_ptr model_{nullptr,llama_model_free};
    uint32_t context_=4096;
    bool pool_=false;
    std::string format(const request& q){
        if(q.messages.empty())return q.prompt;
        auto messages=q.messages;
        if(!q.tools_json.empty()&&q.tools_json!="[]"){
            std::string contract="Available tools (JSON definitions): "+q.tools_json+
                "\nTool choice: "+q.tool_choice_json+
                "\nWhen requesting a tool, output only a JSON object with tool_calls, each containing a name and arguments object. Tool results arrive as messages. Do not claim a tool was executed until its result is supplied.";
            if(messages.front().role=="system")messages.front().content+="\n\n"+contract;
            else messages.insert(messages.begin(),{"system",std::move(contract)});
        }
        std::vector<llama_chat_message> chat;chat.reserve(messages.size());
        for(auto& m:messages){
            if(m.role=="developer")m.role="system";
            if(m.role=="tool"){m.role="user";m.content="Tool result:\n"+m.content;}
            chat.push_back({m.role.c_str(),m.content.c_str()});
        }
        const char* tmpl=llama_model_chat_template(model_.get(),nullptr);
        if(!tmpl)throw std::runtime_error("model has no chat template");
        std::vector<char> buf(4096);
        int n=llama_chat_apply_template(tmpl,chat.data(),chat.size(),true,buf.data(),int(buf.size()));
        if(n<0||n>1024*1024)throw std::runtime_error("unsupported or oversized chat template");
        if(size_t(n)>buf.size()){
            buf.resize(size_t(n));int written=llama_chat_apply_template(tmpl,chat.data(),chat.size(),true,buf.data(),int(buf.size()));
            if(written!=n)throw std::runtime_error("chat rendering failed");
        }
        return std::string(buf.data(),size_t(n));
    }
public:
    explicit llama_runtime(uint64_t pool){
        ggml_backend_load_all();llama_backend_init();
        if(pool){
#ifdef ROOTS_NVME_POOL
            if(!llama_wds_vulkan_pool_begin(pool)){llama_backend_free();throw std::runtime_error("allocation pool unavailable");}
            pool_=true;
#else
            llama_backend_free();throw std::runtime_error("worker built without NVMe pool");
#endif
        }
    }
    ~llama_runtime()override{
        model_.reset();
#ifdef ROOTS_NVME_POOL
        if(pool_)llama_wds_vulkan_pool_end();
#endif
        llama_backend_free();
    }
    void unload()override{model_.reset();}
    void load(const model_spec& spec)override{
        if(spec.format!="gguf")throw std::invalid_argument("llama backend requires GGUF");
        if(spec.options_json!="{}")throw std::invalid_argument("unsupported llama backend options");
        auto p=llama_model_default_params();
        if(spec.loader=="mmap")p.load_mode=LLAMA_LOAD_MODE_MMAP;
        else if(spec.loader=="buffered")p.load_mode=LLAMA_LOAD_MODE_NONE;
        else if(spec.loader=="direct-io")p.load_mode=LLAMA_LOAD_MODE_DIRECT_IO;
        else if(spec.loader=="nvme-vulkan"){
#ifdef ROOTS_NVME_POOL
            if(spec.device.rfind("Vulkan",0)!=0)throw std::invalid_argument("NVMe loader requires a Vulkan device");
            p.load_mode=LLAMA_LOAD_MODE_MMAP;
#else
            throw std::invalid_argument("worker built without Windows NVMe adapter");
#endif
        }else throw std::invalid_argument("unknown llama loader");
#ifdef ROOTS_NVME_POOL
        // Actual load selection remains explicit, even in a patched binary.
        if(_putenv_s("WDS_LLAMA_VULKAN_BAR",spec.loader=="nvme-vulkan"?"1":"0"))
            throw std::runtime_error("cannot select NVMe loader");
#endif
        ggml_backend_dev_t devices[2]={nullptr,nullptr};
        if(!spec.device.empty()){
            devices[0]=ggml_backend_dev_by_name(spec.device.c_str());
            if(!devices[0])throw std::runtime_error("device unavailable");
            p.devices=devices;p.split_mode=LLAMA_SPLIT_MODE_NONE;p.main_gpu=0;
        }
        p.n_gpu_layers=spec.gpu_layers==999?-1:int(spec.gpu_layers);
        auto start=std::chrono::steady_clock::now();
        model_.reset(llama_model_load_from_file(spec.weights.c_str(),p));
        if(!model_)throw std::runtime_error("model load failed");
        if(llama_model_has_encoder(model_.get())||!llama_model_has_decoder(model_.get())){model_.reset();throw std::runtime_error("decoder-only backend");}
        context_=spec.context;
        std::fprintf(stderr,"Roots native load_ms=%.3f\n",std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
#ifdef ROOTS_NVME_POOL
        if(pool_){llama_wds_vulkan_pool_stats s{};if(llama_wds_vulkan_pool_get_stats(&s))std::fprintf(stderr,"Roots pool hits=%llu reused_bytes=%llu retained_bytes=%llu\n",(unsigned long long)s.hits,(unsigned long long)s.reused_bytes,(unsigned long long)s.retained_bytes);}
#endif
    }
    void generate(const request& q,const output& emit)override{
        if(!model_)throw std::runtime_error("no model");
        auto text=format(q);if(text.empty())throw std::invalid_argument("empty prompt");
        auto* vocab=llama_model_get_vocab(model_.get());
        int n=llama_tokenize(vocab,text.data(),int(text.size()),nullptr,0,true,true);
        if(n>=0||n<-int(context_))throw std::runtime_error("prompt exceeds context");
        std::vector<llama_token> tokens(static_cast<size_t>(-n));
        n=llama_tokenize(vocab,text.data(),int(text.size()),tokens.data(),int(tokens.size()),true,true);
        if(n<=0||size_t(n)!=tokens.size())throw std::runtime_error("tokenization failed");
        auto c=llama_context_default_params();c.n_ctx=context_;c.n_batch=512;c.n_ubatch=128;c.n_seq_max=1;
        context_ptr ctx(llama_init_from_model(model_.get(),c));
        if(!ctx)throw std::runtime_error("context creation failed");
        auto capacity=llama_n_ctx(ctx.get());
        if(tokens.size()>=capacity)throw std::runtime_error("prompt fills context");
        for(size_t off=0;off<tokens.size();){
            auto count=std::min<size_t>(512,tokens.size()-off);
            if(llama_decode(ctx.get(),llama_batch_get_one(tokens.data()+off,int(count)))!=0)throw std::runtime_error("prompt decode failed");
            off+=count;
        }
        sampler_ptr sampler(llama_sampler_init_greedy(),llama_sampler_free);
        if(!sampler)throw std::runtime_error("sampler creation failed");
        auto count=std::min<uint32_t>(q.max_tokens,capacity-uint32_t(tokens.size()));
        std::vector<char> piece(256);
        for(uint32_t i=0;i<count;++i){
            auto token=llama_sampler_sample(sampler.get(),ctx.get(),-1);
            if(token<0)throw std::runtime_error("sampling failed");
            if(llama_vocab_is_eog(vocab,token))break;
            int bytes=llama_token_to_piece(vocab,token,piece.data(),int(piece.size()),0,false);
            if(bytes<0){if(bytes<-65536)throw std::runtime_error("oversized token");piece.resize(size_t(-bytes));bytes=llama_token_to_piece(vocab,token,piece.data(),int(piece.size()),0,false);}
            if(bytes<0||size_t(bytes)>piece.size())throw std::runtime_error("token rendering failed");
            if(bytes)emit(std::string_view(piece.data(),size_t(bytes)));
            if(i+1<count&&llama_decode(ctx.get(),llama_batch_get_one(&token,1))!=0)throw std::runtime_error("generation decode failed");
        }
    }
};
}
std::unique_ptr<model_backend> make_backend(uint64_t bytes){return std::make_unique<llama_runtime>(bytes);}
}
