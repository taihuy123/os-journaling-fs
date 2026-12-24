#pragma once
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <cstdint>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <signal.h>

namespace jfs {
using namespace std;
namespace fs=std::filesystem;
using Bytes=string;
using Changes=vector<pair<int,Bytes>>;
constexpr int BS=4096, COUNT=64, MAP=1, INODES=2, DIR=3;
constexpr int HEAD=4, LOG=5, DATA=20, MAX_NODES=32, MAX_FILE=12*BS;
// Block 1 stores one bit per data block. A set bit denotes free space.
constexpr uint64_t ALL_FREE=(1ULL<<(COUNT-DATA))-1;
constexpr int CRASH_EXIT=86;
const Bytes ZERO(BS,0);
const array<string,3> modes={"direct","metadata","full"};
struct Corrupt:runtime_error {using runtime_error::runtime_error;};
struct Invalid:runtime_error {using runtime_error::runtime_error;};
void check(bool ok,const string& why){if(!ok) throw runtime_error(why);}
void valid(bool ok,const string& why){if(!ok) throw Corrupt(why);}
void need(bool ok,const string& why){if(!ok) throw Invalid(why);}
void syscheck(bool ok,const char* what){
    if(!ok) throw system_error(errno,generic_category(),what);
}
uint32_t crc(const Bytes& data){
    static const auto table=[]{
        array<uint32_t,256> t{};
        for(unsigned i=0;i<256;i++){
            unsigned v=i;
            for(int k=0;k<8;k++) v=(v>>1)^((v&1)?0xedb88320U:0);
            t[i]=v;
        }
        return t;
    }();
    uint32_t c=~0U;
    for(unsigned char b:data)c=table[(c^b)&255]^(c>>8);
    return ~c;
}
string hexcrc(uint32_t value){
    ostringstream s; s<<hex<<setw(8)<<setfill('0')<<value;return s.str();
}
// Metadata uses fixed 4 KiB records, little-endian integers and a trailing CRC.
struct Encoder {
    Bytes buf;
    void num(uint64_t x,int len=4){
        for(int i=0;i<len;i++)buf.push_back(char((x>>(8*i))&255));
    }
    Bytes finish(){
        check(buf.size()<=BS-4,"record overflow");
        buf.resize(BS-4,0); num(crc(buf)); return buf;
    }
};
struct Decoder {
    Bytes buf; size_t pos=0;
    explicit Decoder(const Bytes& b):buf(b){
        valid(b.size()==BS,"short record");pos=BS-4;
        valid(num()==crc(b.substr(0,BS-4)),"record CRC mismatch");pos=0;
    }
    uint64_t num(int n=4){
        valid(pos+n<=buf.size(),"short field");uint64_t x=0;
        for(int i=0;i<n;i++)x|=uint64_t(uint8_t(buf[pos++]))<<(8*i);
        return x;
    }
    Bytes take(size_t n){
        valid(pos+n<=BS-4,"short name");pos+=n;return buf.substr(pos-n,n);
    }
};
const Bytes SUPER=[]{
    Encoder e;e.buf="JFS9CPP2";for(int v:{BS,COUNT,DATA,MAX_NODES,MAX_FILE})e.num(v);
    return e.finish();
}();
struct Temp {
    fs::path dir;
    Temp(){
        string name=(fs::temp_directory_path()/"jfs9-XXXXXX").string();
        syscheck(mkdtemp(name.data())!=nullptr,"mkdtemp"); dir=name;
    }
    Temp(const Temp&)=delete;
    ~Temp(){error_code ec;fs::remove_all(dir,ec);}
};
string readFile(const fs::path& p){
    ifstream in(p,ios::binary);check(bool(in),"cannot open "+p.string());
    string b((istreambuf_iterator<char>(in)),{});check(!in.bad(),"read failed");return b;
}
void save(const fs::path& p,const string& b){
    ofstream out(p,ios::binary);out.exceptions(ios::badbit|ios::failbit);out<<b;out.close();
}
enum Phase {Direct,Data,Log,Commit,Install,Clear,Replay};
const char* const phases[]={"direct","data","log","commit","install","clear","replay"};
struct Event {
    int n,block,target; Phase phase; uint32_t sum;
    bool operator==(const Event& r)const{
        return tie(n,block,target,phase,sum)==tie(r.n,r.block,r.target,r.phase,r.sum);
    }
};
using Trace=vector<Event>;
bool home(int i){return (i>=MAP && i<=DIR)||(i>=DATA && i<COUNT);}
Bytes marker(const Changes& redo){
    Encoder e;e.num(redo.size());
    for(const auto& [dest,b]:redo){e.num(dest);e.num(crc(b));}
    return e.finish();
}
struct Disk {
    int fd,cut,channel;
    Trace events;
    Disk(const Disk&)=delete;
    explicit Disk(const fs::path& p,int stop=0,int pipefd=-1):cut(stop),channel(pipefd){
        fd=open(p.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        syscheck(fd>=0,"open disk");
        try{
            struct stat st{};syscheck(fstat(fd,&st)==0,"stat");
            valid(S_ISREG(st.st_mode)&&st.st_size==BS*COUNT,"wrong image size");
            valid(readBlock(0)==SUPER,"wrong superblock");
        }catch(...){close(fd);throw;}
    }
    ~Disk(){close(fd);}
    Bytes readBlock(int id)const{
        valid(id>=0 && id<COUNT,"read outside disk");Bytes b(BS,0);
        ssize_t n=pread(fd,b.data(),BS,off_t(id)*BS);
        syscheck(n>=0,"pread");valid(n==BS,"short read");return b;
    }
    void put(int id,const Bytes& b,Phase phase,int target=-1){
        check(id>0 && id<COUNT && b.size()==BS,"invalid write");
        ssize_t n=pwrite(fd,b.data(),BS,off_t(id)*BS);
        syscheck(n>=0,"pwrite");check(n==BS,"short write");
        syscheck(fsync(fd)==0,"fsync");
        Event e{int(events.size())+1,id,target,phase,crc(b)};
        events.push_back(e);
        if(channel>=0)check(write(channel,&e,sizeof e)==sizeof e,"trace write");
        if(e.n==cut) _exit(CRASH_EXIT);
    }
    void apply(const Changes& changes,const string& mode){
        need(count(modes.begin(),modes.end(),mode)==1,"unknown mode");
        valid(readBlock(HEAD)==ZERO,"pending transaction");
        Changes redo;
        for(const auto& [id,b]:changes){
            check(home(id),"bad home block");
            if(mode=="direct") put(id,b,Direct);
            else if(mode=="metadata" && id>=DATA) put(id,b,Data);
            else redo.emplace_back(id,b);
        }
        if(mode=="direct") return;
        check(!redo.empty() && redo.size()<=DATA-LOG,"journal capacity");
        int slot=LOG;
        for(const auto& [id,b]:redo) put(slot++,b,Log,id);
        put(HEAD,marker(redo),Commit);
        for(const auto& [id,b]:redo) put(id,b,Install);
        put(HEAD,ZERO,Clear);
    }
    void recover();
};
} // namespace jfs
