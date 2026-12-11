// SPDX-License-Identifier: MIT
#include <roots/intelligence.hpp>
#include "../src/gguf_index.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <cstring>
#include <unistd.h>
static void require(bool x){if(!x)throw std::runtime_error("test assertion failed");}
template<class T> void put(std::vector<char>& v,T x){auto p=reinterpret_cast<const char*>(&x);v.insert(v.end(),p,p+sizeof x);}
static void str(std::vector<char>& v,const std::string& s){put<uint64_t>(v,s.size());v.insert(v.end(),s.begin(),s.end());}
int main(){
    char path[]="/tmp/roots-unit-XXXXXX"; int fd=mkstemp(path);if(fd<0)return 1;close(fd);
    try{
        static_assert(sizeof(roots_llm_frame)==16);
        std::vector<char> v;put<uint32_t>(v,0x46554747);put<uint32_t>(v,3);put<uint64_t>(v,2);put<uint64_t>(v,1);
        str(v,"general.alignment");put<uint32_t>(v,4);put<uint32_t>(v,32);
        for(int i=0;i<2;++i){str(v,i?"b":"a");put<uint32_t>(v,1);put<uint64_t>(v,8);put<uint32_t>(v,0);put<uint64_t>(v,32*i);}
        auto offset=(v.size()+31)&~size_t(31);v.resize(offset+64,'x');
        {std::ofstream f(path,std::ios::binary);f.write(v.data(),v.size());}
        auto idx=roots::gguf_reader(path).parse();require(idx.data_offset==offset&&idx.tensors.size()==2&&idx.tensors[0].length==32&&idx.tensors[1].offset==offset+32);
        roots::mapped_weights m(path);require(m.size()==v.size()&&std::memcmp(m.data(),v.data(),v.size())==0);
        {std::ofstream f(path,std::ios::binary|std::ios::trunc);f.write("bad",3);} // do not touch the mapping after truncation
        bool rejected=false;try{roots::gguf_reader(path).parse();}catch(const std::exception&){rejected=true;}require(rejected);
        unlink(path);std::cout<<"GGUF index, ABI and mmap tests passed\n";return 0;
    }catch(const std::exception& e){unlink(path);std::cerr<<e.what()<<'\n';return 1;}
}
