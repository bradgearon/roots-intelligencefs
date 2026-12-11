// SPDX-License-Identifier: MIT
#pragma once
#include <roots/llm_uapi.h>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <span>
#include <system_error>
#include <stdexcept>
#include <utility>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <limits>
#include <array>
#include <mutex>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
namespace roots {
[[noreturn]] inline void fail(const char* what) { throw std::system_error(errno, std::generic_category(), what); }
class mapped_weights {
    void* ptr_ = MAP_FAILED;
    size_t size_ = 0;
public:
    explicit mapped_weights(const std::string& path) {
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) fail("open weights");
        struct stat s{};
        if (::fstat(fd, &s) < 0) { int e = errno; ::close(fd); errno = e; fail("stat weights"); }
        if (!S_ISREG(s.st_mode) || s.st_size <= 0 || static_cast<uintmax_t>(s.st_size) > std::numeric_limits<size_t>::max()) {
            ::close(fd); throw std::invalid_argument("invalid weight file size/type");
        }
        size_ = static_cast<size_t>(s.st_size);
        ptr_ = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        int e = errno; ::close(fd);
        if (ptr_ == MAP_FAILED) { errno = e; fail("mmap weights"); }
    }
    ~mapped_weights() { if (ptr_ != MAP_FAILED) ::munmap(ptr_, size_); }
    mapped_weights(const mapped_weights&) = delete;
    mapped_weights& operator=(const mapped_weights&) = delete;
    mapped_weights(mapped_weights&& o) noexcept : ptr_(std::exchange(o.ptr_, MAP_FAILED)), size_(std::exchange(o.size_, 0)) {}
    const std::byte* data() const noexcept { return ptr_ == MAP_FAILED ? nullptr : static_cast<const std::byte*>(ptr_); }
    size_t size() const noexcept { return size_; }
    std::span<const std::byte> bytes() const noexcept { return {data(), size_}; }
};
// An owning, noncopyable proxy. operator-> returns a real C++ object;
// inference itself is a framed device transaction, not pointer dereference.
class llm_ptr {
    int fd_ = -1;
    std::mutex mu_;
    std::string socket_;
    std::string need_;
    // These operation codes extend the Unix socket only, not the kernel ABI.
    static constexpr int stream_op=1, cap_stream_op=2, cap_buffer_op=3, prefetch_op=4, status_op=5, chat_stream_op=6, chat_buffer_op=7;
    static bool valid_need(std::string_view need) noexcept {
        if (need.empty() || need.size()>96) return false;
        for (unsigned char c:need)
            if (!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-')) return false;
        return true;
    }
    static void exchange_bytes(int fd, void* buf, size_t len, bool sending) {
        auto* p = static_cast<char*>(buf);
        while (len) {
            ssize_t n = sending ? ::send(fd,p,len,MSG_NOSIGNAL) : ::recv(fd,p,len,0);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail(sending ? "send inference" : "receive inference");
            if (!n) throw std::runtime_error("socket closed during inference");
            p += n; len -= static_cast<size_t>(n);
        }
    }
    template<class Callback>
    std::string socket_call(std::string_view prompt, int operation, Callback&& emit, bool streaming) {
        std::string envelope;
        if (operation>=cap_stream_op) {
            envelope=need_+"\n";
            envelope.append(prompt);
            prompt=envelope;
        }
        if (prompt.empty() || prompt.size()>ROOTS_LLM_MAX_PAYLOAD) throw std::invalid_argument("request exceeds frame bounds");
        struct owned_fd { int fd; ~owned_fd(){ if(fd>=0) ::close(fd); } } s{::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0)};
        if(s.fd<0) fail("create intelligence socket");
        sockaddr_un addr{}; addr.sun_family=AF_UNIX;
        if(socket_.empty() || socket_.size()>=sizeof(addr.sun_path)) throw std::invalid_argument("invalid socket path");
        std::memcpy(addr.sun_path,socket_.c_str(),socket_.size()+1);
        timeval timeout{300,0};
        if(::setsockopt(s.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)<0 ||
           ::setsockopt(s.fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout)<0) fail("set socket timeout");
        if(::connect(s.fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)<0) fail("connect intelligence socket");
        roots_llm_frame h{1,static_cast<__u32>(prompt.size()),operation};
        exchange_bytes(s.fd,&h,sizeof h,true);
        exchange_bytes(s.fd,const_cast<char*>(prompt.data()),prompt.size(),true);
        for (;;) {
            exchange_bytes(s.fd,&h,sizeof h,false);
            if(h.id!=1 || h.size>ROOTS_LLM_MAX_PAYLOAD || h.status < -4095 ||
               (h.status<0 && h.size) || h.status>1 ||
               (!streaming && h.status>0) ||
               (streaming && ((h.status==0 && h.size) || (h.status==1 && !h.size))))
                throw std::runtime_error("invalid inference reply");
            if(h.status<0) throw std::system_error(-h.status,std::generic_category(),"inference backend");
            std::string out(h.size,'\0');
            exchange_bytes(s.fd,out.data(),out.size(),false);
            if (!streaming) return out;
            if (h.status==0) return {};
            emit(std::string_view(out));
        }
    }
public:
    static std::string default_endpoint() {
        const char* s=std::getenv("ROOTS_LLM_SOCKET");
        if (s && *s) return std::string("unix:") + s;
        const auto path = "/run/roots-intelligence-" + std::to_string(::getuid()) + "/llm.sock";
        struct stat st{};
        if (::lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && st.st_uid == ::getuid())
            return "unix:" + path;
        return "/dev/llm-1";
    }
    explicit llm_ptr(const std::string& device = default_endpoint()) {
        if(device.starts_with("unix:")) { socket_=device.substr(5); if(socket_.empty()) throw std::invalid_argument("empty socket path"); return; }
        fd_ = ::open(device.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) fail("open intelligence device");
    }
    llm_ptr(const std::string& endpoint, std::string_view need) : llm_ptr(endpoint) {
        if (!valid_need(need) || socket_.empty()) throw std::invalid_argument("capability resolution requires a valid need and Unix socket");
        need_=need;
    }
    ~llm_ptr() { if (fd_ >= 0) ::close(fd_); }
    llm_ptr(const llm_ptr&) = delete;
    llm_ptr& operator=(const llm_ptr&) = delete;
    llm_ptr* operator->() noexcept { return this; }
    std::string think(std::string_view prompt) {
        if (prompt.empty() || prompt.size() > ROOTS_LLM_MAX_PAYLOAD) throw std::invalid_argument("prompt length must be 1..65536 bytes");
        std::lock_guard guard(mu_);
        if(!socket_.empty()) return socket_call(prompt, need_.empty()?0:cap_buffer_op, [](std::string_view){}, false);
        ssize_t n;
        do { n = ::write(fd_, prompt.data(), prompt.size()); } while (n < 0 && errno == EINTR);
        if (n < 0) fail("submit inference");
        if (static_cast<size_t>(n) != prompt.size()) throw std::runtime_error("short device write");
        std::array<char, ROOTS_LLM_MAX_PAYLOAD> out{};
        do { n = ::read(fd_, out.data(), out.size()); } while (n < 0 && errno == EINTR);
        if (n < 0) fail("read inference");
        return {out.data(), static_cast<size_t>(n)};
    }
    // Callback receives byte chunks while generation is in progress. A view
    // is valid only for that callback; do not re-enter the same handle.
    template<class Callback>
    void stream(std::string_view prompt, Callback&& emit) {
        if (prompt.empty() || prompt.size()>ROOTS_LLM_MAX_PAYLOAD) throw std::invalid_argument("invalid prompt size");
        if (socket_.empty()) { auto text=think(prompt); emit(std::string_view(text)); return; }
        std::lock_guard guard(mu_);
        socket_call(prompt, need_.empty()?stream_op:cap_stream_op, std::forward<Callback>(emit), true);
    }
    // Structured text messages and tool definitions, JSON request envelope.
    template<class Callback>
    void stream_chat_json(std::string_view request, Callback&& emit) {
        if (socket_.empty() || need_.empty()) throw std::logic_error("structured chat requires a resolved socket capability");
        if(request.empty()) throw std::invalid_argument("empty chat request");
        std::lock_guard guard(mu_);
        socket_call(request, chat_stream_op, std::forward<Callback>(emit), true);
    }
    std::string chat_json(std::string_view request) {
        if (socket_.empty() || need_.empty()) throw std::logic_error("structured chat requires a resolved socket capability");
        if(request.empty()) throw std::invalid_argument("empty chat request");
        std::lock_guard guard(mu_);
        return socket_call(request, chat_buffer_op, [](std::string_view){}, false);
    }
    std::string prefetch() {
        if (need_.empty()) throw std::logic_error("resolve a capability before prefetch");
        std::lock_guard guard(mu_);
        return socket_call({}, prefetch_op, [](std::string_view){}, false);
    }
    std::string residency_status() {
        if (need_.empty()) throw std::logic_error("resolve a capability before status");
        std::lock_guard guard(mu_);
        return socket_call({}, status_op, [](std::string_view){}, false);
    }
    std::string operator()(std::string_view prompt) { return think(prompt); }
    mapped_weights weights(const std::string& path) const { return mapped_weights(path); }
};
namespace intelligence {
inline llm_ptr resolve(std::string_view need, const std::string& endpoint=llm_ptr::default_endpoint()) {
    return llm_ptr(endpoint, need);
}
} // namespace intelligence
} // namespace roots
