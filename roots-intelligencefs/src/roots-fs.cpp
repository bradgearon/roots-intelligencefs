// SPDX-License-Identifier: MIT
#define FUSE_USE_VERSION 31
#include <fuse3/fuse.h>
#include "gguf_index.hpp"
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <iostream>
#include <map>
#include <sstream>
#include <iomanip>
#include <memory>
struct node { bool dir=false; uint64_t offset=0, size=0; std::string text; bool virtual_text=false; std::vector<std::string> children; };
struct state { int fd=-1; std::map<std::string,node> nodes; ~state(){ if(fd>=0) close(fd); } };
static state* fs() { return static_cast<state*>(fuse_get_context()->private_data); }
static void add(state& s,const std::string& path,node n) {
    if(path!="/") { auto pos=path.rfind('/'); auto parent=pos?path.substr(0,pos):"/"; s.nodes.at(parent).children.push_back(path.substr(pos+1)); }
    if(!s.nodes.emplace(path,std::move(n)).second) throw std::runtime_error("duplicate namespace entry");
}
static std::string encode(const std::string& name) {
    std::ostringstream o; o << std::hex << std::setfill('0');
    for(unsigned char c:name) { if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-') o<<char(c); else o<<'%'<<std::setw(2)<<unsigned(c); }
    return o.str();
}
static int attr(const char* p,struct stat* st,struct fuse_file_info*) {
    auto it=fs()->nodes.find(p); if(it==fs()->nodes.end()) return -ENOENT;
    memset(st,0,sizeof(*st)); const auto& n=it->second; st->st_mode=n.dir?S_IFDIR|0555:S_IFREG|0444; st->st_nlink=n.dir?2:1; st->st_uid=getuid(); st->st_gid=getgid(); st->st_size=static_cast<off_t>(n.size); return 0;
}
static int list(const char* p,void* buf,fuse_fill_dir_t fill,off_t off,struct fuse_file_info*,enum fuse_readdir_flags) {
    auto it=fs()->nodes.find(p); if(it==fs()->nodes.end()) return -ENOENT; if(!it->second.dir) return -ENOTDIR;
    if(off<0) return -EINVAL;
    const auto& v=it->second.children; for(size_t i=static_cast<size_t>(off);i<v.size()+2;++i) {
        const char* name=i==0?".":i==1?"..":v[i-2].c_str(); if(fill(buf,name,nullptr,static_cast<off_t>(i+1),static_cast<fuse_fill_dir_flags>(0))) break;
    } return 0;
}
static int open_file(const char* p,struct fuse_file_info* fi) {
    auto it=fs()->nodes.find(p); if(it==fs()->nodes.end()) return -ENOENT; if(it->second.dir) return -EISDIR;
    if((fi->flags&O_ACCMODE)!=O_RDONLY) return -EROFS;
    return 0; // ordinary cached reads, supports mmap; no claim of zero copy
}
static int read_file(const char* p,char* buf,size_t count,off_t off,struct fuse_file_info*) {
    auto it=fs()->nodes.find(p); if(it==fs()->nodes.end()) return -ENOENT; const auto& n=it->second;
    if(n.dir) return -EISDIR; if(off<0) return -EINVAL; auto at=static_cast<uint64_t>(off); if(at>=n.size) return 0;
    count=static_cast<size_t>(std::min<uint64_t>({count,n.size-at,INT_MAX}));
    if(n.virtual_text){memcpy(buf,n.text.data()+at,count);return static_cast<int>(count);}
    ssize_t got; do { got=pread(fs()->fd,buf,count,static_cast<off_t>(n.offset+at)); } while(got<0&&errno==EINTR);
    return got<0?-errno:static_cast<int>(got);
}
int main(int argc,char** argv) {
    if(argc<3){std::cerr<<"usage: roots-fs MODEL.gguf MOUNTPOINT [FUSE options]\n";return 2;}
    try {
        state s; s.fd=open(argv[1],O_RDONLY|O_CLOEXEC|O_NOFOLLOW); if(s.fd<0) throw std::runtime_error("cannot open backing model");
        struct stat st{}; if(fstat(s.fd,&st)||!S_ISREG(st.st_mode)||st.st_size<=0) throw std::runtime_error("backing model must be regular file");
        // Parse the already opened inode rather than reopening a mutable pathname.
        auto idx=roots::gguf_reader("/proc/self/fd/"+std::to_string(s.fd)).parse();
        if(idx.size!=static_cast<uint64_t>(st.st_size)) throw std::runtime_error("backing file changed");
        node dir;dir.dir=true; add(s,"/",dir);add(s,"/models",dir);add(s,"/models/default",dir);add(s,"/models/default/tensor-extents",dir);
        node whole;whole.size=idx.size;add(s,"/models/default/weights.gguf",whole);
        std::ostringstream manifest;manifest<<"GGUF stored extents; lengths include possible alignment padding\nname\toffset\tstored_extent_bytes\tggml_type\tdimensions\n";
        for(const auto& t:idx.tensors){auto name=encode(t.name);if(name.size()>255)throw std::runtime_error("encoded tensor name too long");node n;n.offset=t.offset;n.size=t.length;add(s,"/models/default/tensor-extents/"+name,n);manifest<<name<<'\t'<<t.offset<<'\t'<<t.length<<'\t'<<t.type<<'\t';for(auto d:t.dimensions)manifest<<d<<',';manifest<<'\n';}
        node m;m.virtual_text=true;m.text=manifest.str();m.size=m.text.size();add(s,"/models/default/manifest.tsv",std::move(m));
        fuse_operations ops{};ops.getattr=attr;ops.readdir=list;ops.open=open_file;ops.read=read_file;
        std::vector<char*> args{argv[0]};for(int i=2;i<argc;++i)args.push_back(argv[i]);char ro[]="-oro,default_permissions";args.push_back(ro);args.push_back(nullptr);
        return fuse_main(static_cast<int>(args.size()-1),args.data(),&ops,&s);
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
