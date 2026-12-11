// SPDX-License-Identifier: MIT
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "wds-overlapped-read.h"
#include <cstdio>
#include <cstring>
#include <vector>
struct file { HANDLE h=INVALID_HANDLE_VALUE; ~file(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);} };
struct temporary { wchar_t path[MAX_PATH]{}; ~temporary(){if(path[0])DeleteFileW(path);} };
int main(){
    using namespace wds_nvme;
    if(bounded_depth(4,32*MiB,32,64*MiB)!=2 ||
       bounded_depth(4,32*MiB,32,128*MiB)!=4 ||
       bounded_depth(4,64*MiB,32,128*MiB)!=2 ||
       bounded_depth(16,16*MiB,32,64*MiB)!=4 ||
       bounded_depth(16,16*MiB,32,128*MiB)!=8 ||
       bounded_depth(16,16*MiB,32,256*MiB)!=16 ||
       bounded_depth(4,64*MiB,32,256*MiB)!=4 ||
       bounded_depth(4,64*MiB,32,257*MiB)!=0)return 1;
    _putenv_s("WDS_NVME_CHUNK_KIB","32768");
    _putenv_s("WDS_NVME_QUEUE_DEPTH","4");
    _putenv_s("WDS_NVME_INFLIGHT_MIB","128");
    auto c=model_settings(true);
    if(c.chunk!=32*MiB || c.depth!=4 || c.budget!=128*MiB)return 2;
    if(model_settings(false).chunk!=MiB || model_settings(false).budget!=64*MiB)return 3;
    _putenv_s("WDS_NVME_CHUNK_KIB","16384");
    _putenv_s("WDS_NVME_QUEUE_DEPTH","");
    _putenv_s("WDS_NVME_INFLIGHT_MIB","256");
    c=model_settings(true);
    if(c.chunk!=16*MiB || c.depth!=16 || c.budget!=256*MiB)return 12;
    _putenv_s("WDS_NVME_INFLIGHT_MIB","257");
    if(model_settings(true).budget!=64*MiB)return 13;
    wchar_t dir[MAX_PATH]{}; temporary tmp;
    if(!GetTempPathW(MAX_PATH,dir)||!GetTempFileNameW(dir,L"rio",0,tmp.path))return 4;
    constexpr size_t n=257*MiB+137;
    std::vector<unsigned char> src(n),dst(n+16,0xcd);
    for(size_t i=0;i<n;++i)src[i]=static_cast<unsigned char>((i*29+i/4096)%251);
    {file f; f.h=CreateFileW(tmp.path,GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,0,nullptr);
     DWORD written=0;if(f.h==INVALID_HANDLE_VALUE||!WriteFile(f.h,src.data(),DWORD(n),&written,nullptr)||written!=n)return 5;}
    file in;in.h=CreateFileW(tmp.path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
    if(in.h==INVALID_HANDLE_VALUE)return 6;
    queue q;stats st{};
    for(settings cfg: {settings{4,16*MiB,64*MiB},settings{2,32*MiB,64*MiB},
                       settings{1,64*MiB,64*MiB},settings{4,32*MiB,128*MiB},
                       settings{2,64*MiB,128*MiB},settings{8,16*MiB,128*MiB},
                       settings{16,16*MiB,256*MiB},settings{8,32*MiB,256*MiB},
                       settings{4,64*MiB,256*MiB}}){
        std::fill(dst.begin(),dst.end(),0xcd);
        if(!q.run(in.h,0,dst.data(),n,1,cfg,st)||st.completed!=n||
            st.requests!=(n+cfg.chunk-1)/cfg.chunk||st.effective_depth!=cfg.depth||
            st.peak_pending>cfg.depth||st.peak_pending_bytes>cfg.budget||st.effective_depth*st.chunk_bytes>cfg.budget||
            std::memcmp(dst.data(),src.data(),n))return 7;
        for(size_t i=n;i<dst.size();++i)if(dst[i]!=0xcd)return 8;
        std::printf("verified ordinary file chunk=%zu depth=%zu budget=%zu requests=%llu\n",cfg.chunk,cfg.depth,cfg.budget,(unsigned long long)st.requests);
    }
    if(q.run(in.h,0,dst.data(),n,1,{4,32*MiB,257*MiB},st)||st.requests)return 9;
    if(q.run(in.h,n-137,dst.data(),32*MiB,1,{16,16*MiB,256*MiB},st))return 10;
    if(!q.run(in.h,0,dst.data(),n,1,{16,16*MiB,256*MiB},st)||std::memcmp(dst.data(),src.data(),n))return 11;
    std::puts("Large IO queue byte equality, bounds and EOF recovery passed; not GPU qualification.");
}
