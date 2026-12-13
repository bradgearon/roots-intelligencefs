// Copyright (c) 2026 We Develop Software LLC. All rights reserved.
#include "ranf.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <vector>
#include <cmath>
#ifdef RANF_VK
#include <android/hardware_buffer.h>
#include <vulkan/vulkan.h>
#include "chain_spv.h"
#endif
namespace {
static_assert(sizeof(ranf_op)==8 && sizeof(float)==4);
constexpr uint32_t max_ops=8192;
constexpr uint64_t max_work=uint64_t(1)<<30;
struct Error { int code; };
void require(bool ok, int code=RANF_INVALID) { if (!ok) throw Error{code}; }
template<class F> int api(F f) noexcept {
    try { f(); return RANF_OK; }
    catch (const Error& e) { return e.code; }
    catch (const std::bad_alloc&) { return RANF_NO_MEMORY; }
    catch (...) { return RANF_DEVICE_ERROR; }
}
#ifdef RANF_VK
void vkcheck(VkResult r) {
    if (r==VK_ERROR_OUT_OF_HOST_MEMORY || r==VK_ERROR_OUT_OF_DEVICE_MEMORY)
        throw Error{RANF_NO_MEMORY};
    require(r==VK_SUCCESS,RANF_DEVICE_ERROR);
}
struct Storage {
    VkDevice dev{};
    VkBuffer buffer{};
    VkDeviceMemory mem{};
    void* ptr{};
    VkDeviceSize bytes{};
    bool coherent{};
    ~Storage() {
        if (ptr) vkUnmapMemory(dev,mem);
        if (buffer) vkDestroyBuffer(dev,buffer,nullptr);
        if (mem) vkFreeMemory(dev,mem,nullptr);
    }
    void sync(bool read) {
        if (coherent) return;
        VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        r.memory=mem; r.offset=0; r.size=VK_WHOLE_SIZE;
        vkcheck(read ? vkInvalidateMappedMemoryRanges(dev,1,&r)
                     : vkFlushMappedMemoryRanges(dev,1,&r));
    }
};
struct Gpu {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family{};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipeline_layout{};
    VkPipeline pipeline{};
    VkCommandPool pool{};
    VkFence fence{};
    ~Gpu() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (fence) vkDestroyFence(device,fence,nullptr);
            if (pool) vkDestroyCommandPool(device,pool,nullptr);
            if (pipeline) vkDestroyPipeline(device,pipeline,nullptr);
            if (pipeline_layout) vkDestroyPipelineLayout(device,pipeline_layout,nullptr);
            if (layout) vkDestroyDescriptorSetLayout(device,layout,nullptr);
            vkDestroyDevice(device,nullptr);
        }
        if (instance) vkDestroyInstance(instance,nullptr);
    }
    void init(ranf_caps& caps) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName="Roots Android Fabric"; app.apiVersion=VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo=&app;
        vkcheck(vkCreateInstance(&ici,nullptr,&instance));
        uint32_t n=0; vkcheck(vkEnumeratePhysicalDevices(instance,&n,nullptr));
        require(n>0,RANF_UNSUPPORTED);
        std::vector<VkPhysicalDevice> devices(n);
        vkcheck(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
        for (auto d:devices) {
            VkPhysicalDeviceProperties p{}; vkGetPhysicalDeviceProperties(d,&p);
            if (p.apiVersion<VK_API_VERSION_1_1 || p.limits.maxComputeWorkGroupInvocations<128 ||
                p.limits.maxComputeWorkGroupSize[0]<128) continue;
            uint32_t qn=0; vkGetPhysicalDeviceQueueFamilyProperties(d,&qn,nullptr);
            std::vector<VkQueueFamilyProperties> qs(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(d,&qn,qs.data());
            for (uint32_t j=0;j<qn;++j) {
                if (qs[j].queueCount && (qs[j].queueFlags&VK_QUEUE_COMPUTE_BIT)) {
                    physical=d; family=j; props=p; break;
                }
            }
            if (physical) break;
        }
        require(physical!=VK_NULL_HANDLE,RANF_UNSUPPORTED);
        vkGetPhysicalDeviceMemoryProperties(physical,&memory);
        caps.max_buffer_bytes=props.limits.maxStorageBufferRange;
        std::strncpy(caps.device,props.deviceName,sizeof(caps.device)-1);
        // Report both allocator and Vulkan extension support independently.
        AHardwareBuffer_Desc desc{};
        desc.width=4096; desc.height=1; desc.layers=1;
        desc.format=AHARDWAREBUFFER_FORMAT_BLOB;
        desc.usage=AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER |
                   AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
        AHardwareBuffer* ahb=nullptr;
        if (AHardwareBuffer_isSupported(&desc) &&
            AHardwareBuffer_allocate(&desc,&ahb)==0 && ahb) {
            caps.ahb_blob_allocatable=1; AHardwareBuffer_release(ahb);
        }
        uint32_t en=0; vkcheck(vkEnumerateDeviceExtensionProperties(physical,nullptr,&en,nullptr));
        std::vector<VkExtensionProperties> extensions(en);
        if (en) vkcheck(vkEnumerateDeviceExtensionProperties(physical,nullptr,&en,extensions.data()));
        for (const auto& e:extensions)
            if (!std::strcmp(e.extensionName,"VK_ANDROID_external_memory_android_hardware_buffer")) {
                VkPhysicalDeviceExternalBufferInfo bi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
                bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                bi.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
                VkExternalBufferProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
                vkGetPhysicalDeviceExternalBufferProperties(physical,&bi,&ep);
                caps.ahb_import_advertised=bool(ep.externalMemoryProperties.externalMemoryFeatures&
                                                VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
            }
        float priority=1;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex=family; qi.queueCount=1; qi.pQueuePriorities=&priority;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount=1; di.pQueueCreateInfos=&qi;
        vkcheck(vkCreateDevice(physical,&di,nullptr,&device));
        vkGetDeviceQueue(device,family,0,&queue);
        VkDescriptorSetLayoutBinding binds[2]{};
        for (uint32_t i=0;i<2;++i) {
            binds[i].binding=i; binds[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            binds[i].descriptorCount=1; binds[i].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount=2; li.pBindings=binds;
        vkcheck(vkCreateDescriptorSetLayout(device,&li,nullptr,&layout));
        VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,8};
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount=1; pi.pSetLayouts=&layout;
        pi.pushConstantRangeCount=1; pi.pPushConstantRanges=&push;
        vkcheck(vkCreatePipelineLayout(device,&pi,nullptr,&pipeline_layout));
        // Copy into actual uint32_t objects, avoiding aliasing an unsigned-char array.
        require(sizeof(ranf_chain_spv)%4==0,RANF_DEVICE_ERROR);
        std::vector<uint32_t> words(sizeof(ranf_chain_spv)/4);
        std::memcpy(words.data(),ranf_chain_spv,sizeof(ranf_chain_spv));
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        si.codeSize=sizeof(ranf_chain_spv); si.pCode=words.data();
        VkShaderModule module{};
        vkcheck(vkCreateShaderModule(device,&si,nullptr,&module));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module=module;
        ci.stage.pName="main"; ci.layout=pipeline_layout;
        auto result=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&ci,nullptr,&pipeline);
        vkDestroyShaderModule(device,module,nullptr); vkcheck(result);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.queueFamilyIndex=family;
        vkcheck(vkCreateCommandPool(device,&cp,nullptr,&pool));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkcheck(vkCreateFence(device,&fi,nullptr,&fence));
    }
    std::unique_ptr<Storage> alloc(VkDeviceSize bytes) {
        require(bytes && bytes<=props.limits.maxStorageBufferRange,RANF_INVALID);
        auto s=std::make_unique<Storage>(); s->dev=device; s->bytes=bytes;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes; bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        vkcheck(vkCreateBuffer(device,&bi,nullptr,&s->buffer));
        VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device,s->buffer,&req);
        uint32_t chosen=UINT32_MAX; int best=-1;
        for (uint32_t i=0;i<memory.memoryTypeCount;++i) {
            auto f=memory.memoryTypes[i].propertyFlags;
            if (!(req.memoryTypeBits&(uint32_t(1)<<i)) || !(f&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
            int score=4*bool(f&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)+
                      2*bool(f&VK_MEMORY_PROPERTY_HOST_CACHED_BIT)+bool(f&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (score>best) { best=score; chosen=i; }
        }
        require(chosen!=UINT32_MAX,RANF_UNSUPPORTED);
        s->coherent=bool(memory.memoryTypes[chosen].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize=req.size; ai.memoryTypeIndex=chosen;
        vkcheck(vkAllocateMemory(device,&ai,nullptr,&s->mem));
        vkcheck(vkBindBufferMemory(device,s->buffer,s->mem,0));
        vkcheck(vkMapMemory(device,s->mem,0,VK_WHOLE_SIZE,0,&s->ptr));
        return s;
    }
};
#endif
struct Buffer {
    uint32_t count{};
    uint32_t refs{};
    bool mapped{};
    std::vector<float> cpu;
#ifdef RANF_VK
    std::unique_ptr<Storage> gpu;
#endif
    float* pointer() {
#ifdef RANF_VK
        if (gpu) return static_cast<float*>(gpu->ptr);
#endif
        return cpu.data();
    }
};
struct Program {
    Buffer* buffer{};
    std::vector<ranf_op> ops;
#ifdef RANF_VK
    Gpu* gpu{};
    std::unique_ptr<Storage> code;
    VkDescriptorPool descriptors{};
    VkCommandBuffer cmd{};
    ~Program() {
        if (!gpu) return;
        if (cmd) vkFreeCommandBuffers(gpu->device,gpu->pool,1,&cmd);
        if (descriptors) vkDestroyDescriptorPool(gpu->device,descriptors,nullptr);
    }
    void record(Gpu& g) {
        gpu=&g;
        code=g.alloc(ops.size()*sizeof(ranf_op));
        std::memcpy(code->ptr,ops.data(),ops.size()*sizeof(ranf_op)); code->sync(false);
        VkDescriptorPoolSize sz{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets=1; dpi.poolSizeCount=1; dpi.pPoolSizes=&sz;
        vkcheck(vkCreateDescriptorPool(g.device,&dpi,nullptr,&descriptors));
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool=descriptors; da.descriptorSetCount=1; da.pSetLayouts=&g.layout;
        VkDescriptorSet set{};
        vkcheck(vkAllocateDescriptorSets(g.device,&da,&set));
        VkDescriptorBufferInfo bs[2]{{buffer->gpu->buffer,0,buffer->gpu->bytes},
                                     {code->buffer,0,code->bytes}};
        VkWriteDescriptorSet wr[2]{};
        for (uint32_t i=0;i<2;++i) {
            wr[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[i].dstSet=set; wr[i].dstBinding=i; wr[i].descriptorCount=1;
            wr[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[i].pBufferInfo=&bs[i];
        }
        vkUpdateDescriptorSets(g.device,2,wr,0,nullptr);
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool=g.pool; ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount=1;
        vkcheck(vkAllocateCommandBuffers(g.device,&ca,&cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkcheck(vkBeginCommandBuffer(cmd,&begin));
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        before.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&before,0,nullptr,0,nullptr);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,g.pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,g.pipeline_layout,0,1,&set,0,nullptr);
        uint32_t push[2]{buffer->count,static_cast<uint32_t>(ops.size())};
        vkCmdPushConstants(cmd,g.pipeline_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(push),push);
        uint32_t groups=static_cast<uint32_t>((uint64_t(buffer->count)+127)/128);
        groups=std::min(groups,g.props.limits.maxComputeWorkGroupCount[0]);
        vkCmdDispatch(cmd,groups,1,1);
        VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        after.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        after.dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_HOST_WRITE_BIT|
                            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&after,0,nullptr,0,nullptr);
        vkcheck(vkEndCommandBuffer(cmd));
    }
    void submit() {
        auto& g=*gpu;
        vkcheck(vkResetFences(g.device,1,&g.fence));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount=1; si.pCommandBuffers=&cmd;
        vkcheck(vkQueueSubmit(g.queue,1,&si,g.fence));
        vkcheck(vkWaitForFences(g.device,1,&g.fence,VK_TRUE,UINT64_MAX));
    }
#endif
    void run_cpu() {
        auto* data=buffer->pointer();
        for (uint32_t i=0;i<buffer->count;++i) {
            float v=data[i];
            for (const auto& o:ops) {
                if (o.opcode==RANF_ADD) v+=o.value;
                else if (o.opcode==RANF_MUL) v*=o.value;
                else if (v<0.0f) v=0.0f;
            }
            data[i]=v;
        }
    }
};
}
struct ranf_context {
    ranf_caps caps{};
    uint64_t next=1;
    bool failed=false;
#ifdef RANF_VK
    std::unique_ptr<Gpu> gpu; // Declared first; destroyed after all Vulkan resources.
#endif
    std::map<ranf_handle,std::unique_ptr<Buffer>> buffers;
    std::map<ranf_handle,std::unique_ptr<Program>> programs;
    ranf_handle id() { require(next!=UINT64_MAX,RANF_NO_MEMORY); return next++; }
    Buffer& buffer(ranf_handle h) {
        auto it=buffers.find(h); require(it!=buffers.end()); return *it->second;
    }
    Program& program(ranf_handle h) {
        auto it=programs.find(h); require(it!=programs.end()); return *it->second;
    }
    void ready() { require(!failed,RANF_DEVICE_ERROR); }
};
extern "C" {
uint32_t ranf_abi_version(void) { return 1; }
int ranf_create(uint32_t backend, ranf_context** out) {
    if (!out) return RANF_INVALID;
    *out=nullptr;
    return api([&] {
        auto ctx=std::make_unique<ranf_context>(); ctx->caps.backend=backend;
        if (backend==RANF_CPU) {
            ctx->caps.max_buffer_bytes=uint64_t(std::numeric_limits<uint32_t>::max())*4;
            std::strcpy(ctx->caps.device,"CPU reference");
        } else if (backend==RANF_VULKAN) {
#ifdef RANF_VK
            ctx->gpu=std::make_unique<Gpu>(); ctx->gpu->init(ctx->caps);
#else
            throw Error{RANF_UNSUPPORTED};
#endif
        } else throw Error{RANF_INVALID};
        *out=ctx.release();
    });
}
int ranf_destroy(ranf_context* c) {
    return api([&] {
        require(c);
        for (const auto& x:c->buffers) require(!x.second->mapped,RANF_BUSY);
#ifdef RANF_VK
        if(c->gpu) vkDeviceWaitIdle(c->gpu->device);
#endif
        delete c;
    });
}
int ranf_get_caps(ranf_context* c, ranf_caps* out) {
    return api([&] { require(c && out); *out=c->caps; });
}
int ranf_alloc(ranf_context* c,uint32_t n,ranf_handle* out) {
    if (!out) return RANF_INVALID;
    *out=0;
    return api([&] {
        require(c && n); c->ready();
        uint64_t bytes=uint64_t(n)*4;
        require(bytes<=c->caps.max_buffer_bytes && bytes<=SIZE_MAX);
        auto b=std::make_unique<Buffer>(); b->count=n;
#ifdef RANF_VK
        if (c->gpu) b->gpu=c->gpu->alloc(bytes); else
#endif
        b->cpu.resize(n);
        auto h=c->id(); c->buffers.emplace(h,std::move(b)); *out=h;
    });
}
int ranf_release(ranf_context* c,ranf_handle h) {
    return api([&] { require(c); auto& b=c->buffer(h);
        require(!b.mapped && !b.refs,RANF_BUSY); c->ready(); c->buffers.erase(h); });
}
int ranf_map(ranf_context* c,ranf_handle h,float** out) {
    if (!out) return RANF_INVALID;
    *out=nullptr;
    return api([&] {
        require(c); c->ready(); auto& b=c->buffer(h); require(!b.mapped,RANF_BUSY);
#ifdef RANF_VK
        if(b.gpu) b.gpu->sync(true);
#endif
        b.mapped=true; *out=b.pointer();
    });
}
int ranf_unmap(ranf_context* c,ranf_handle h) {
    return api([&] {
        require(c); auto& b=c->buffer(h); require(b.mapped);
        b.mapped=false;
#ifdef RANF_VK
        try { if(b.gpu) b.gpu->sync(false); } catch (...) { c->failed=true; throw; }
#endif
    });
}
int ranf_compile(ranf_context* c,ranf_handle h,const ranf_op* ops,uint32_t n,ranf_handle* out) {
    if (!out) return RANF_INVALID;
    *out=0;
    return api([&] {
        require(c && ops && n && n<=max_ops); c->ready(); auto& b=c->buffer(h);
        require(!b.mapped,RANF_BUSY); require(uint64_t(b.count)*n<=max_work);
        require(b.refs!=UINT32_MAX,RANF_NO_MEMORY);
        for(uint32_t i=0;i<n;++i)
            require(ops[i].opcode>=RANF_ADD && ops[i].opcode<=RANF_RELU && std::isfinite(ops[i].value));
        auto p=std::make_unique<Program>(); p->buffer=&b; p->ops.assign(ops,ops+n);
#ifdef RANF_VK
        if(c->gpu) p->record(*c->gpu);
#endif
        auto id=c->id(); c->programs.emplace(id,std::move(p)); ++b.refs; *out=id;
    });
}
int ranf_execute(ranf_context* c,ranf_handle h,ranf_stats* out) {
    if (!out) return RANF_INVALID;
    *out={};
    return api([&] {
        require(c); c->ready(); auto& p=c->program(h);
        require(!p.buffer->mapped,RANF_BUSY);
        auto start=std::chrono::steady_clock::now();
#ifdef RANF_VK
        if(c->gpu) {
            try { p.submit(); } catch (...) { c->failed=true; throw; }
            out->dispatches=1;
        } else
#endif
        p.run_cpu();
        out->execute_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        out->elements=p.buffer->count;
        out->logical_ops=uint64_t(p.buffer->count)*p.ops.size();
    });
}
int ranf_release_program(ranf_context* c,ranf_handle h) {
    return api([&] { require(c); c->ready(); auto& p=c->program(h);
        --p.buffer->refs; c->programs.erase(h); });
}
}
