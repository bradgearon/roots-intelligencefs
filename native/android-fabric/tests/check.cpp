#include "ranf.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
static void check(bool v,const char* what) {
    if(!v) { std::fprintf(stderr,"FAIL: %s\n",what); std::exit(1); }
}
static void ok(int r,const char* what) {
    if(r!=RANF_OK) { std::fprintf(stderr,"FAIL: %s status=%d\n",what,r); std::exit(1); }
}
int main(int argc,char** argv) {
    uint32_t backend=(argc>1 && !std::strcmp(argv[1],"vulkan"))?RANF_VULKAN:RANF_CPU;
    uint32_t n=1024*1024;
    ranf_context* c=nullptr; ranf_handle b=0,p=0; ranf_caps caps{};
    ok(ranf_create(backend,&c),"create"); ok(ranf_get_caps(c,&caps),"caps");
    std::printf("backend=%u device=%s ahb_blob_allocatable=%u ahb_import_advertised=%u\n",
        caps.backend,caps.device,caps.ahb_blob_allocatable,caps.ahb_import_advertised);
    ok(ranf_alloc(c,n,&b),"alloc");
    std::vector<ranf_op> ops;
    for(int i=0;i<8;++i) {
        ops.push_back({RANF_ADD,0.25f}); ops.push_back({RANF_MUL,0.5f});
        ops.push_back({RANF_RELU,0}); ops.push_back({RANF_ADD,0.125f});
    }
    ranf_op bad{99,0}; ranf_handle invalid=123;
    check(ranf_compile(c,b,&bad,1,&invalid)==RANF_INVALID && invalid==0,"reject invalid opcode");
    float* data=nullptr; ok(ranf_map(c,b,&data),"map");
    for(uint32_t i=0;i<n;++i) data[i]=float(int(i%19)-9);
    check(ranf_compile(c,b,ops.data(),uint32_t(ops.size()),&p)==RANF_BUSY,"reject compile mapped");
    ok(ranf_unmap(c,b),"unmap");
    ok(ranf_compile(c,b,ops.data(),uint32_t(ops.size()),&p),"compile");
    check(ranf_release(c,b)==RANF_BUSY,"retain buffer");
    ok(ranf_map(c,b,&data),"map again"); ranf_stats stats{};
    check(ranf_execute(c,p,&stats)==RANF_BUSY,"reject execute mapped");
    ok(ranf_unmap(c,b),"unmap again");
    for(int i=0;i<5;++i) {
        ok(ranf_execute(c,p,&stats),"execute");
        check(stats.dispatches==(backend==RANF_VULKAN?1u:0u),"dispatch count");
        check(stats.explicit_payload_copy_bytes==0,"no explicit payload copy");
        check(stats.logical_ops==uint64_t(n)*ops.size(),"logical ops");
        std::printf("iteration=%d execute_ms=%.4f elements=%llu logical_ops=%llu dispatches=%llu explicit_payload_copy_bytes=%llu\n",
          i,stats.execute_ms,(unsigned long long)stats.elements,(unsigned long long)stats.logical_ops,
          (unsigned long long)stats.dispatches,(unsigned long long)stats.explicit_payload_copy_bytes);
    }
    ok(ranf_map(c,b,&data),"read");
    for(uint32_t i=0;i<n;++i) {
        float expected=float(int(i%19)-9);
        for(int repeat=0;repeat<5;++repeat)
            for(auto op:ops) {
                if(op.opcode==RANF_ADD) expected+=op.value;
                else if(op.opcode==RANF_MUL) expected*=op.value;
                else if(expected<0) expected=0;
            }
        check(std::isfinite(data[i]) && std::abs(data[i]-expected)<1e-6f,"numerical parity");
    }
    ok(ranf_unmap(c,b),"unmap read"); ok(ranf_release_program(c,p),"release program");
    check(ranf_execute(c,p,&stats)==RANF_INVALID,"reject stale program");
    ok(ranf_release(c,b),"release buffer"); ok(ranf_destroy(c),"destroy");
    std::puts("ranf_validated=yes"); return 0;
}
