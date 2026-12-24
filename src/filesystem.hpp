#pragma once
#include "disk.hpp"
namespace jfs {
using Tree=map<string,optional<Bytes>>;
struct Op {string cmd,path; Bytes arg{};};
struct Node {int type=0,size=0;vector<int> blocks;}; // 1 directory, 2 file
struct Link {int parent=0;string name;};
bool goodName(const string& s){
    if(s.empty()||s.size()>32||s=="."||s=="..")return false;
    for(size_t i=0;i<s.size();){
        unsigned c=uint8_t(s[i++]);
        if(c<32||c==127||c=='/')return false;
        if(c<128)continue;
        int n=c<0xc2?0:c<0xe0?1:c<0xf0?2:c<=0xf4?3:0;
        if(!n||i+n>s.size())return false;
        unsigned cp=c & (0x7f>>(n+1));
        for(int j=0;j<n;j++){
            unsigned v=uint8_t(s[i++]);if((v&192)!=128)return false;
            cp=(cp<<6)|(v&63);
        }
        if((n==2&&cp<2048)||(n==3&&cp<65536)||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))return false;
    }
    return true;
}
struct State {
    uint64_t generation=0;
    map<int,Node> nodes{{0,{1,0,{}}}};
    map<int,Link> links;
    uint64_t freeBitmap()const{
        uint64_t bits=ALL_FREE;
        for(const auto& [id,node]:nodes){
            valid(id>=0&&id<MAX_NODES&&(node.type==1||node.type==2),"invalid inode");
            valid(node.size>=0 && node.size<=MAX_FILE && (node.type==2||!node.size),"bad length");
            valid((node.size+BS-1)/BS==int(node.blocks.size()),"wrong block count");
            for(int b:node.blocks){
                valid(b>=DATA && b<COUNT,"invalid data block");
                uint64_t bit=1ULL<<(b-DATA);
                valid((bits&bit)!=0,"duplicate block");
                bits &= ~bit;
            }
        }
        return bits;
    }
    void validate(uint64_t onDiskFree)const{
        valid(nodes.count(0)&&nodes.at(0).type==1,"missing root");
        valid((onDiskFree & ~ALL_FREE)==0,"nonzero bitmap padding");
        const auto expectedFree=freeBitmap();
        if(expectedFree!=onDiskFree){
            string msg="allocation mismatch";
            for(int i=DATA;i<COUNT;i++){
                uint64_t bit=1ULL<<(i-DATA);
                if((expectedFree ^ onDiskFree) & bit)
                    msg+=string((onDiskFree & bit)?" marked free but owned ":" leaked ")+to_string(i);
            }
            throw Corrupt(msg);
        }
        valid(links.size()+1==nodes.size(),"unreachable inode");
        set<pair<int,string>> names;
        for(const auto& [id,l]:links){
            valid(id!=0&&nodes.count(id)&&nodes.count(l.parent)&&nodes.at(l.parent).type==1,"bad link");
            valid(goodName(l.name)&&names.emplace(l.parent,l.name).second,"bad name");
            set<int> seen;
            for(int next=id;next;next=links.at(next).parent)
                valid(links.count(next)&&seen.insert(next).second,"cycle or orphan");
        }
    }
    array<Bytes,3> encode()const{
        Encoder mapbuf,table,dirs;
        mapbuf.num(freeBitmap(),8);
        table.num(generation,8);table.num(nodes.size(),1);
        for(auto& [id,n]:nodes){
            table.num(id,1);table.num(n.type,1);table.num(n.size);table.num(n.blocks.size(),1);
            for(int b:n.blocks)table.num(b,1);
        }
        dirs.num(links.size(),1);
        for(auto& [id,l]:links){
            dirs.num(id,1);dirs.num(l.parent,1);dirs.num(l.name.size(),1);dirs.buf+=l.name;
        }
        return {mapbuf.finish(),table.finish(),dirs.finish()};
    }
    int findChild(int parent,const string& name)const{
        for(auto& [id,l]:links)if(l.parent==parent&&l.name==name)return id;
        return -1;
    }
    int lookup(const string& path)const{
        if(path=="/")return 0;
        need(path.size()>1&&path.front()=='/'&&path.back()!='/',"invalid absolute path");
        int id=0;istringstream in(path.substr(1));string part;
        while(getline(in,part,'/')){
            need(goodName(part),"invalid name");id=findChild(id,part);need(id>=0,"path not found");
        }
        return id;
    }
    Link destination(const string& path)const{
        auto pos=path.rfind('/');
        need(pos!=string::npos&&path.find("//")==string::npos,"invalid path");
        int parent=lookup(pos?path.substr(0,pos):"/");string name=path.substr(pos+1);
        need(nodes.at(parent).type==1&&goodName(name),"invalid destination");
        need(findChild(parent,name)==-1,"destination exists");
        return {parent,name};
    }
    string pathOf(int id)const{
        string path;
        while(id){auto& l=links.at(id);path="/"+l.name+path;id=l.parent;}
        return path;
    }
};
State load(const Disk& disk,const Changes& pending={}){
    auto read=[&](int id){
        for(auto& [dest,b]:pending)if(id==dest)return b;
        return disk.readBlock(id);
    };
    State s;s.nodes.clear();
    Decoder bitmap(read(MAP)),nodes(read(INODES)),dirs(read(DIR));
    s.generation=nodes.num(8);
    int count=nodes.num(1);valid(count<=MAX_NODES,"too many inodes");
    while(count--){
        int id=nodes.num(1);Node n;n.type=nodes.num(1);n.size=int(nodes.num());
        int len=nodes.num(1);valid(len<=12,"inode too large");
        while(len--)n.blocks.push_back(nodes.num(1));
        valid(s.nodes.emplace(id,n).second,"repeated inode");
    }
    count=dirs.num(1);valid(count<MAX_NODES,"directory overflow");
    while(count--){
        int id=dirs.num(1),parent=dirs.num(1),len=dirs.num(1);
        valid(s.links.emplace(id,Link{parent,dirs.take(len)}).second,"repeated directory entry");
    }
    s.validate(bitmap.num(8));return s;
}
void Disk::recover(){
    Bytes header=readBlock(HEAD);
    if(header==ZERO)return;
    Decoder record(header);int count=int(record.num());
    valid(count>0&&count<=DATA-LOG,"invalid marker length");
    Changes pending;set<int> targets;
    for(int i=0;i<count;++i){
        int id=int(record.num());auto sum=record.num();
        valid(home(id)&&targets.insert(id).second,"invalid commit target");
        Bytes image=readBlock(LOG+i);valid(crc(image)==sum,"bad journal CRC");
        pending.emplace_back(id,image);
    }
    valid(targets.count(INODES),"missing revision");
    load(*this,pending); // Validate the entire post-replay tree before writing.
    for(const auto& [id,b]:pending)put(id,b,Replay);
    put(HEAD,ZERO,Clear);
}
void format(const fs::path& path){
    int fd=open(path.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC,0600);
    syscheck(fd>=0,"create disk");
    try{
        Bytes image=SUPER;
        for(auto& b:State{}.encode())image+=b;
        image.resize(COUNT*BS,0);
        check(write(fd,image.data(),image.size())==ssize_t(image.size()),"format failed");
        syscheck(fsync(fd)==0,"format sync");
    }catch(...){close(fd);throw;}
    close(fd);
}
struct FileSystem {
    Disk& disk;
    State state;
    explicit FileSystem(Disk& d):disk(d){disk.recover();state=load(d);}
    Bytes data(int id)const{
        auto& node=state.nodes.at(id);need(node.type==2,"not a file");
        Bytes result;
        for(int b:node.blocks)result+=disk.readBlock(b);
        result.resize(node.size);return result;
    }
    Tree snapshot()const{
        Tree result;
        for(auto& [id,l]:state.links){
            auto& val=result[state.pathOf(id)];
            if(state.nodes.at(id).type==2)val=data(id);
        }
        return result;
    }
    void op(const Op& op,const string& mode="full"){
        const auto& [cmd,path,arg]=op;
        State next=state;Changes changes;
        if(cmd=="create"||cmd=="mkdir"){
            Link l=state.destination(path);int id=1;
            while(state.nodes.count(id))++id;
            need(id<MAX_NODES,"inode table full");
            next.nodes[id]={cmd=="mkdir"?1:2,0,{}};next.links[id]=l;
        }else{
            int id=state.lookup(path);need(id!=0,"cannot alter root");
            if(cmd=="write"||cmd=="append"){
                auto& node=next.nodes.at(id);need(node.type==2,"not a file");
                Bytes payload=cmd=="append"?data(id)+arg:arg;
                need(payload.size()<=MAX_FILE,"file too large");
                node.size=int(payload.size());
                size_t required=(payload.size()+BS-1)/BS;
                auto& blocks=node.blocks;
                if(blocks.size()>required)blocks.resize(required);
                const uint64_t freeBits=state.freeBitmap();
                for(int b=DATA;b<COUNT&&blocks.size()<required;b++)
                    if(freeBits & (1ULL<<(b-DATA)))blocks.push_back(b);
                need(blocks.size()==required,"no space");
                for(size_t i=0;i<required;i++){
                    Bytes buf=payload.substr(i*BS,BS);buf.resize(BS,0);
                    if(disk.readBlock(blocks[i])!=buf)changes.emplace_back(blocks[i],buf);
                }
            }else if(cmd=="delete"){
                for(auto& item:state.links)need(item.second.parent!=id,"directory not empty");
                next.nodes.erase(id);next.links.erase(id);
            }else if(cmd=="move"||cmd=="rename"){
                Link dst=state.destination(arg);
                for(int p=dst.parent;p;p=state.links.at(p).parent)need(p!=id,"directory cycle");
                next.links[id]=dst;
            }else throw Invalid("unknown command");
        }
        ++next.generation;
        auto records=next.encode();
        for(int i=MAP;i<=DIR;i++)
            if(records[i-1]!=disk.readBlock(i))changes.emplace_back(i,records[i-1]);
        load(disk,changes);
        disk.apply(changes,mode);
        state=load(disk);
    }
};
} // namespace jfs
