// SPDX-License-Identifier: MIT
#include <roots/model_backend.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#include <signal.h>
#endif
namespace {
constexpr uint32_t limit=65536;
uint32_t u32(const char* b){
    auto p=reinterpret_cast<const unsigned char*>(b);
    return uint32_t(p[0])|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;
}
void put(char* p,uint32_t n){for(int i=0;i<4;++i)p[i]=char(n>>(8*i));}
struct reader{
    std::string_view s;
    uint32_t num(){if(s.size()<4)throw std::invalid_argument("short frame");auto n=u32(s.data());s.remove_prefix(4);return n;}
    std::string str(){auto n=num();if(n>s.size())throw std::invalid_argument("short string");std::string a(s.substr(0,n));s.remove_prefix(n);if(a.find('\0')!=std::string::npos)throw std::invalid_argument("embedded NUL");return a;}
    void finish(){if(!s.empty())throw std::invalid_argument("trailing bytes");}
};
void send(FILE* out,uint32_t type,std::string_view s={}){
    if(s.size()>limit)throw std::runtime_error("oversized reply");
    char h[8];put(h,type);put(h+4,uint32_t(s.size()));
    if(std::fwrite(h,1,8,out)!=8||(!s.empty()&&std::fwrite(s.data(),1,s.size(),out)!=s.size())||std::fflush(out))
        throw std::runtime_error("worker output closed");
}
// Keep library stdout logging out of the binary pipe.
FILE* protocol_output(){
#ifdef _WIN32
    if(_setmode(_fileno(stdin),_O_BINARY)<0||_setmode(_fileno(stdout),_O_BINARY)<0)return nullptr;
    int fd=_dup(_fileno(stdout));if(fd<0)return nullptr;
    if(_dup2(_fileno(stderr),_fileno(stdout))<0){_close(fd);return nullptr;}
    FILE* f=_fdopen(fd,"wb");if(!f)_close(fd);return f;
#else
    signal(SIGPIPE,SIG_IGN);
    int fd=dup(fileno(stdout));if(fd<0)return nullptr;
    if(dup2(fileno(stderr),fileno(stdout))<0){close(fd);return nullptr;}
    FILE* f=fdopen(fd,"wb");if(!f)close(fd);return f;
#endif
}
}
int main(int argc,char** argv){
    FILE* out=protocol_output();if(!out)return 1;
    try{
        uint64_t mib=argc==2?std::stoull(argv[1]):0;
        if(argc>2||mib>65536)throw std::invalid_argument("usage: roots-native-worker [idle-pool-MiB]");
        auto backend=roots::runtime::make_backend(mib*1024ull*1024ull);
        bool loaded=false;
        for(;;){
            char h[8];auto n=std::fread(h,1,8,stdin);
            if(!n&&std::feof(stdin))break;
            if(n!=8||u32(h+4)>limit)throw std::runtime_error("invalid worker frame");
            std::string body(u32(h+4),'\0');
            if(!body.empty()&&std::fread(body.data(),1,body.size(),stdin)!=body.size())throw std::runtime_error("truncated frame");
            try{
                reader r{body};auto op=u32(h);
                if(op==0){r.finish();send(out,1,"roots.native.v1");}
                else if(op==1){
                    roots::runtime::model_spec m;
                    m.context=r.num();m.gpu_layers=r.num();m.device=r.str();m.weights=r.str();
                    m.format=r.str();m.loader=r.str();m.options_json=r.str();r.finish();
                    if(m.weights.empty()||m.context<512||m.context>262144||m.gpu_layers>999)throw std::invalid_argument("invalid model spec");
                    loaded=false;backend->unload();backend->load(m);loaded=true;
                }else if(op==2){r.finish();loaded=false;backend->unload();}
                else if(op==3||op==4){
                    if(!loaded)throw std::runtime_error("model not resident");
                    roots::runtime::request q;q.max_tokens=r.num();
                    if(!q.max_tokens||q.max_tokens>262144)throw std::invalid_argument("invalid token budget");
                    if(op==3){q.prompt=r.str();if(q.prompt.empty())throw std::invalid_argument("empty prompt");}
                    else{
                        auto count=r.num();if(!count||count>256)throw std::invalid_argument("invalid messages");
                        for(uint32_t i=0;i<count;++i){
                            auto role=r.str();auto content=r.str();
                            if(role!="system"&&role!="user"&&role!="assistant"&&role!="tool"&&role!="developer")throw std::invalid_argument("invalid role");
                            q.messages.push_back({std::move(role),std::move(content)});
                        }
                        q.tools_json=r.str();q.tool_choice_json=r.str();
                    }
                    r.finish();backend->generate(q,[&](std::string_view bytes){
                        while(!bytes.empty()){auto p=bytes.substr(0,limit);send(out,1,p);bytes.remove_prefix(p.size());}
                    });
                }else throw std::invalid_argument("unknown operation");
                send(out,0);
            }catch(const std::exception& e){std::fprintf(stderr,"Native worker error: %s\n",e.what());send(out,2,"native backend operation failed");}
        }
        backend->unload();backend.reset();std::fclose(out);return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"Native worker: %s\n",e.what());std::fclose(out);return 1;}
}
