// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
namespace roots {
struct tensor_extent { std::string name; uint64_t offset, length; uint32_t type; std::vector<uint64_t> dimensions; };
struct gguf_index { uint64_t size, data_offset, alignment; std::vector<tensor_extent> tensors; };
class gguf_reader {
    std::ifstream in;
    uint64_t size_, pos_ = 0;
    static constexpr uint64_t max_count = 10000000, max_header = 512ull*1024*1024;
public:
    explicit gguf_reader(const std::string& path) : in(path, std::ios::binary) {
        if (!in) throw std::runtime_error("cannot open GGUF");
        in.seekg(0, std::ios::end); auto end = in.tellg();
        if (end < 0) throw std::runtime_error("cannot size GGUF");
        size_ = static_cast<uint64_t>(end); in.seekg(0);
    }
    void check(uint64_t n) const { if (n > size_ - pos_ || pos_ > max_header || n > max_header - pos_) throw std::runtime_error("truncated or oversized GGUF header"); }
    void skip(uint64_t n) { check(n); in.seekg(static_cast<std::streamoff>(n), std::ios::cur); if (!in) throw std::runtime_error("GGUF seek"); pos_ += n; }
    template<class T> T get() { static_assert(std::endian::native == std::endian::little); T v{}; check(sizeof v); if (!in.read(reinterpret_cast<char*>(&v), sizeof v)) throw std::runtime_error("GGUF read"); pos_ += sizeof v; return v; }
    std::string str() { auto n = get<uint64_t>(); if (n > 1024*1024) throw std::runtime_error("GGUF name too long"); check(n); std::string s(static_cast<size_t>(n), '\0'); if (!in.read(s.data(), s.size())) throw std::runtime_error("GGUF string"); pos_ += n; return s; }
    void skip_string() { skip(get<uint64_t>()); }
    static uint64_t scalar(uint32_t t) { switch(t) { case 0: case 1: case 7:return 1; case 2:case 3:return 2; case 4:case 5:case 6:return 4; case 10:case 11:case 12:return 8; default:return 0; } }
    void value(uint32_t type) {
        if (auto n=scalar(type)) { skip(n); return; }
        if (type==8) { skip_string(); return; }
        if (type!=9) throw std::runtime_error("unsupported GGUF metadata type");
        auto elem=get<uint32_t>(); auto count=get<uint64_t>();
        if (count>max_count) throw std::runtime_error("GGUF array exceeds limit");
        if (auto n=scalar(elem)) { skip(count*n); return; }
        if (elem!=8) throw std::runtime_error("unsupported nested GGUF array");
        while(count--) skip_string();
    }
    gguf_index parse() {
        if (get<uint32_t>()!=0x46554747) throw std::runtime_error("not little-endian GGUF");
        auto version=get<uint32_t>(); if(version!=2 && version!=3) throw std::runtime_error("GGUF v2/v3 required");
        auto nt=get<uint64_t>(), nk=get<uint64_t>();
        if(nt>100000 || nk>100000) throw std::runtime_error("GGUF entry count exceeds limit");
        uint64_t align=32;
        while(nk--) { auto key=str(); auto type=get<uint32_t>(); if(key=="general.alignment") { if(type!=4) throw std::runtime_error("invalid GGUF alignment type"); align=get<uint32_t>(); } else value(type); }
        if (!align || align>1024*1024 || (align&(align-1))) throw std::runtime_error("invalid GGUF alignment");
        gguf_index idx{size_,0,align,{}};
        idx.tensors.reserve(nt);
        while(nt--) {
            tensor_extent t{}; t.name=str(); auto nd=get<uint32_t>();
            if (!nd || nd>4 || t.name.empty() || t.name.find('\0')!=std::string::npos) throw std::runtime_error("invalid tensor descriptor");
            while(nd--) { auto d=get<uint64_t>(); if(!d) throw std::runtime_error("zero tensor dimension"); t.dimensions.push_back(d); }
            t.type=get<uint32_t>(); t.offset=get<uint64_t>();
            if(t.offset%align) throw std::runtime_error("unaligned GGUF tensor offset");
            idx.tensors.push_back(std::move(t));
        }
        idx.data_offset=(pos_+align-1)&~(align-1);
        if(idx.data_offset>size_) throw std::runtime_error("invalid GGUF data start");
        std::sort(idx.tensors.begin(),idx.tensors.end(),[](const auto& a,const auto& b){return a.offset<b.offset;});
        for(size_t i=0;i<idx.tensors.size();++i) {
            auto& t=idx.tensors[i]; auto end=i+1<idx.tensors.size()?idx.tensors[i+1].offset:size_-idx.data_offset;
            if(t.offset>=end || end>size_-idx.data_offset) throw std::runtime_error("invalid or overlapping tensor extents");
            t.length=end-t.offset; t.offset+=idx.data_offset;
        }
        return idx;
    }
};
}
