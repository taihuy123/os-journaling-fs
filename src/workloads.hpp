#pragma once
#include "filesystem.hpp"
namespace jfs {
struct Case {string name;vector<Op> setup;Op tx;};
const string A="/work/a",TWO=string(BS,'A')+string(BS,'B'),NEW=string(BS,'X')+string(BS,'Y');
const vector<Op> baseOps={{"mkdir","/work"},{"mkdir","/done"},{"create","/keep"},
                          {"write","/keep","unchanged\n"},{"create",A}};
Bytes binary(int n){
    Bytes b;for(int i=0;i<256*n;i++)b.push_back(char(i%256));return b;
}
const vector<Case> cases={
    {"allocate",{},{"write",A,string(BS,'P')+string(100,'Q')}},
    {"overwrite",{{"write",A,TWO}},{"write",A,NEW}},
    {"append",{{"write",A,string(BS-4,'A')}},{"append",A,"+append!"}},
    {"mkdir",{},{"mkdir","/work/sub"}},
    {"create",{},{"create","/work/new"}},
    {"rename",{{"write",A,"hello"}},{"rename",A,"/work/b"}},
    {"move",{{"write",A,TWO}},{"move",A,"/done/a"}},
    {"subtree",{{"mkdir","/work/sub"},{"move",A,"/work/sub/a"},{"write","/work/sub/a","hello"}},
                {"move","/work/sub","/done/sub"}},
    {"delete",{{"write",A,TWO}},{"delete",A}},
    {"rmdir",{{"mkdir","/work/sub"}},{"delete","/work/sub"}},
    {"shrink",{{"write",A,TWO}},{"write",A,"short"}},
    {"truncate",{{"write",A,TWO}},{"write",A,""}},
    {"reuse",{{"write",A,TWO},{"delete",A},{"create","/work/new"}},
              {"write","/work/new",string(BS+17,'N')}},
    {"maxfile",{},{"write",A,string(MAX_FILE,'Z')}},
    {"replace12",{{"write",A,string(MAX_FILE,'A')}},{"write",A,string(MAX_FILE,'R')}},
    {"binary",{{"write",A,binary(17)}},{"append",A,binary(33)}},
    {"grow",{{"write",A,TWO}},{"write",A,string(5*BS+1,'Z')}},
    {"fragment",{{"create","/work/b"},{"write",A,string(BS,'a')},{"write","/work/b",string(BS,'b')}},
                {"append",A,string(3*BS,'+')}},
    {"utf8",{{"create","/work/nhật_ký"}},{"write","/work/nhật_ký","Dữ liệu"}},
    {"boundary",{{"write",A,string(BS,'7')}},{"append",A,"8"}}
};
// An independent logical oracle: no block numbers, journal or inode state.
Tree model(const Tree& state,const Op& op){
    Tree out=state;
    const auto& [cmd,path,arg]=op;
    if(cmd=="mkdir")out[path]=nullopt;
    else if(cmd=="create")out[path]=Bytes();
    else if(cmd=="write")out[path]=arg;
    else if(cmd=="append")out.at(path).value()+=arg;
    else if(cmd=="delete")out.erase(path);
    else if(cmd=="move"||cmd=="rename"){
        for(auto& [key,value]:state)if(key==path||key.rfind(path+"/",0)==0){
            out.erase(key);out[arg+key.substr(path.size())]=value;
        }
    }else throw Invalid("unknown model operation");
    return out;
}
struct Seed {Bytes image;Tree before,after;array<Bytes,3> meta;};
Seed prepare(const Case& c){
    Temp tmp;auto p=tmp.dir/"seed.img";format(p);Disk d(p);FileSystem f(d);
    Tree expected;
    vector<Op> setup=baseOps;
    setup.insert(setup.end(),c.setup.begin(),c.setup.end());
    for(auto& step:setup){
        f.op(step);expected=model(expected,step);
        check(f.snapshot()==expected,"setup differs from model");
    }
    return {readFile(p),expected,model(expected,c.tx),f.state.encode()};
}
} // namespace jfs
