#pragma once
#include "trials.hpp"
namespace jfs {
template<class Error,class Action> void rejects(Action run){
    try{run();}catch(const Error&){return;}
    throw runtime_error("expected rejection");
}
void tests(ostream& out){
    int passed=0;
    auto test=[&](string name,auto action){
        Temp tmp;auto path=tmp.dir/"test.img";format(path);
        try{action(path);}
        catch(const exception& e){throw runtime_error(name+": "+e.what());}
        out<<"PASS  "<<name<<"\n";++passed;
    };
    test("paths and binary data",[](auto p){
        for(auto& mode:modes){
            Tree t;
            for(auto& op:vector<Op>{{"mkdir","/d"},{"mkdir","/d/c"},{"create","/d/c/α"},
                {"write","/d/c/α",binary(20)},{"append","/d/c/α","xyz"},{"move","/d/c","/new"},
                {"rename","/new/α","/new/β"},{"delete","/new/β"},{"delete","/new"},{"delete","/d"}}){
                Disk d(p);FileSystem f(d);f.op(op,mode);t=model(t,op);
                Disk again(p);FileSystem g(again);check(g.snapshot()==t&&again.events.empty(),"path mismatch");
            }
        }
    });
    test("free-space bitmap: 1 free, 0 allocated",[](auto p){
        Disk d(p);FileSystem f(d);
        auto bits=[&](){return Decoder(d.readBlock(MAP)).num(8);};
        constexpr uint64_t initial=(1ULL<<44)-1;
        check(bits()==initial,"fresh image must have 44 free bits");
        for(const auto& mode:modes){
            f.op({"create","/probe"},mode);
            f.op({"write","/probe",string(BS+1,'a')},mode);
            check(bits()==(initial & ~3ULL),"blocks 20 and 21 must both be allocated");
            f.op({"write","/probe","x"},mode);
            check(bits()==(initial & ~1ULL),"shrinking must release block 21");
            f.op({"delete","/probe"},mode);
            check(bits()==initial,"deletion must release block 20");
        }
        State duplicate;
        duplicate.nodes[1]={2,1,{DATA}};
        duplicate.nodes[2]={2,1,{DATA}};
        rejects<Corrupt>([&]{duplicate.freeBitmap();});
    });
    test("capacity, reuse and truncate",[](auto p){
        Disk d(p);FileSystem f(d);
        for(int i=0;i<4;i++){
            string name="/f"+to_string(i);
            f.op({"create",name});f.op({"write",name,string(i<3?MAX_FILE:BS*8,'x')});
        }
        check(Decoder(d.readBlock(MAP)).num(8)==0,"full disk must have no free bits");
        auto image=readFile(p);
        rejects<Invalid>([&]{f.op({"append","/f3","y"});});
        check(readFile(p)==image,"changed full disk");
        f.op({"write","/f0",""});f.op({"append","/f3","y"});
        check(f.snapshot().at("/f3")==string(BS*8,'x')+"y" &&
              f.state.nodes.at(f.state.lookup("/f3")).blocks.back()==DATA,"failed reuse");
    });
    test("invalid requests leave disk unchanged",[](auto p){
        Disk d(p);FileSystem f(d);f.op({"mkdir","/dir"});f.op({"create","/dir/f"});
        auto bytes=readFile(p);
        for(auto& op:vector<Op>{{"delete","/"},{"delete","/dir"},{"create","/dir/f"},{"create","/dir/f/x"},
            {"create","/../q"},{"create","/dir//x"},{"create","/missing/a"},{"create","/"+string(33,'a')},
            {"write","/dir/f",string(MAX_FILE+1,'x')},{"write","/dir","bad"},{"move","/dir","/dir/a"},
            {"delete","/bad"},{"rename","/dir/f","/dir"},{"create","//z"},{"move","/dir/f",""}})
            rejects<Invalid>([&]{f.op(op);});
        check(bytes==readFile(p),"invalid request wrote data");
    });
    test("inode limit",[](auto p){
        Disk d(p);FileSystem f(d);
        for(int i=1;i<MAX_NODES;i++)f.op({"create","/"+string(30,'a')+to_string(i)});
        rejects<Invalid>([&]{f.op({"create","/extra"});});
    });
    test("refuse to reformat",[](auto p){
        auto bytes=readFile(p);rejects<system_error>([&]{format(p);});check(readFile(p)==bytes,"overwritten");
    });
    test("seeded logical reference",[](auto p){
        mt19937 rng(904);Tree ref;Disk d(p);FileSystem f(d);
        for(int i=0;i<100;i++){
            Op op{"create","/n"+to_string(i)};
            if(!ref.empty()&&(ref.size()>=10||rng()%4)){
                auto it=next(ref.begin(),rng()%ref.size());
                op.path=it->first;
                switch(rng()%4){
                    case 0:op.cmd="delete";break;
                    case 1:op.cmd="rename";op.arg="/r"+to_string(i);break;
                    default:op.cmd=rng()%2?"write":"append";
                        op.arg=string(min(size_t(rng()%5000),MAX_FILE-it->second->size()),char(rng()));break;
                }
            }
            f.op(op);ref=model(ref,op);check(f.snapshot()==ref,"model mismatch");
        }
    });
    auto committed=[](auto p){
        auto seed=prepare(cases[1]);save(p,seed.image);
        interrupt(p,cases[1].tx,"full",4,false);
    };
    auto refused=[](auto p){
        auto bytes=readFile(p);
        rejects<Corrupt>([&]{Disk d(p);FileSystem f(d);});
        check(readFile(p)==bytes,"partial replay");
    };
    test("automatic recovery",[&](auto p){
        committed(p);Disk d(p);FileSystem f(d);
        check(f.snapshot().at(A)==NEW&&d.events.size()==4,"missing replay");
        Disk d2(p);FileSystem again(d2);check(d2.events.empty(),"repeat replay");
    });
    test("damaged last redo image",[&](auto p){
        committed(p);Disk d(p);auto bad=d.readBlock(LOG+2);bad[25]^=1;
        d.put(LOG+2,bad,Direct);refused(p);
    });
    test("invalid commit destination",[&](auto p){
        committed(p);Disk d(p);d.put(HEAD,marker({{0,d.readBlock(LOG)}}),Direct);refused(p);
    });
    test("torn commit record",[&](auto p){
        committed(p);Disk d(p);auto bad=d.readBlock(HEAD);bad[5]^=1;d.put(HEAD,bad,Direct);refused(p);
    });
    test("directory cycle",[&](auto p){
        Disk d(p);FileSystem f(d);f.op({"mkdir","/x"});
        f.state.links.at(1).parent=1;d.put(DIR,f.state.encode()[2],Direct);refused(p);
    });
    test("unclaimed data block",[&](auto p){
        Disk d(p);
        auto corruptMap=[&](uint64_t bits){
            Encoder bitmap;bitmap.num(bits,8);d.put(MAP,bitmap.finish(),Direct);refused(p);
        };
        corruptMap(ALL_FREE & ~1ULL); // Lost block 20.
        corruptMap(ALL_FREE | (1ULL<<44)); // Nonzero padding.
        Encoder reset;reset.num(ALL_FREE,8);d.put(MAP,reset.finish(),Direct);
        FileSystem f(d);f.op({"create","/x"});f.op({"write","/x","x"});
        corruptMap(ALL_FREE); // An owned block is incorrectly marked free.
    });
    test("image size and superblock",[&](auto p){
        auto b=readFile(p);save(p,b.substr(0,b.size()-1));refused(p);
        b[0]^=1;save(p,b);refused(p);
    });
    test("real child exit controls",[](auto){
        check(sample("direct","allocate",3).data=="invalid","leak missing");
        check(sample("metadata","overwrite",1).data=="mixed","mixed control missing");
        check(sample("full","overwrite",4,1).data=="new","replay failed");
    });
    out<<passed<<" tests passed\n";
}
} // namespace jfs
