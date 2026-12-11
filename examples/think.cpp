// SPDX-License-Identifier: MIT
#include <roots/intelligence.hpp>
#include <iostream>
#include <memory>
#include <vector>
int main(int argc, char** argv) {
    bool buffered=false;
    std::string need, operation="think";
    std::vector<std::string> args;
    for(int i=1;i<argc;++i) {
        std::string a=argv[i];
        if(a=="--buffered") buffered=true;
        else if(a=="--capability" && i+1<argc) need=argv[++i];
        else if(a=="--prefetch") operation="prefetch";
        else if(a=="--status") operation="status";
        else if(a=="--") { while(++i<argc) args.emplace_back(argv[i]); break; }
        else args.push_back(std::move(a));
    }
    if ((operation=="think" && (args.empty() || args.size()>2)) ||
        (operation!="think" && (!args.empty() || need.empty()))) {
        std::cerr << "usage: roots-think [--buffered] [--capability NEED] PROMPT [WEIGHTS_PATH]\n"
                     "       roots-think --capability NEED --prefetch|--status\n"; return 2;
    }
    try {
        auto mind=need.empty()?std::make_unique<roots::llm_ptr>():
            std::make_unique<roots::llm_ptr>(roots::llm_ptr::default_endpoint(),need);
        if(operation=="prefetch") { std::cout<<mind->prefetch()<<'\n'; return 0; }
        if(operation=="status") { std::cout<<mind->residency_status()<<'\n'; return 0; }
        if (args.size()==2) {
            auto weights=mind->weights(args[1]);
            std::cerr << "model mapped at " << static_cast<const void*>(weights.data()) << ", " << weights.size() << " bytes\n";
        }
        if(buffered) std::cout<<mind->think(args[0]);
        else mind->stream(args[0],[](std::string_view chunk){
            std::cout.write(chunk.data(),static_cast<std::streamsize>(chunk.size()));
            std::cout.flush();
            if(!std::cout) throw std::runtime_error("output stream failed");
        });
        std::cout<<'\n';
    } catch (const std::exception& e) { std::cerr << "\n" << e.what() << '\n'; return 1; }
}
