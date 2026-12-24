#pragma once
#include "workloads.hpp"
namespace jfs {
struct Control {Trace writes;array<Bytes,3> meta;};
Control control(const fs::path& path,const Case& c,const Seed& seed,const string& mode){
    save(path,seed.image);
    Disk d(path);FileSystem fs(d);fs.op(c.tx,mode);
    check(fs.snapshot()==seed.after,"clean operation failed");
    Disk again(path);FileSystem mounted(again);
    check(again.events.empty()&&mounted.snapshot()==seed.after,"clean remount failed");
    return {d.events,mounted.state.encode()};
}
// The parent only waits with an empty pipe or a trace that fits in one pipe buffer.
Trace interrupt(const fs::path& path,const Op& op,const string& mode,int cut,bool recovery){
    check(cut>=1 && cut<=32,"bad cut");
    static_assert(32*sizeof(Event)<=4096);
    int channel[2];syscheck(pipe(channel)==0,"pipe");
    pid_t pid=fork();
    if(pid==0){
        close(channel[0]);alarm(20);
        try{
            Disk d(path,cut,channel[1]);
            FileSystem fs(d);
            if(!recovery)fs.op(op,mode);
        }catch(...){_exit(87);}
        _exit(88); // The requested cut was not reached.
    }
    close(channel[1]);
    if(pid<0){close(channel[0]);throw runtime_error("fork failed");}
    int status=0;
    pid_t done;
    do {done=waitpid(pid,&status,0);} while(done<0 && errno==EINTR);
    if(done!=pid || !WIFEXITED(status) || WEXITSTATUS(status)!=CRASH_EXIT){
        close(channel[0]);throw runtime_error("worker did not exit at the planned cut");
    }
    Trace trace(cut);
    ssize_t got=read(channel[0],trace.data(),sizeof(Event)*cut);
    close(channel[0]);
    check(got==ssize_t(cut*sizeof(Event)),"incomplete trace");
    for(int i=0;i<cut;i++)check(trace[i].n==i+1,"out-of-order trace");
    return trace;
}
string quoteJson(const string& s){
    string out="\"";
    for(unsigned char ch:s){
        if(ch=='"'||ch=='\\')out+='\\';
        if(ch<32||ch=='<')out+="\\u00"+hexcrc(ch).substr(6);
        else out+=char(ch);
    }
    return out+"\"";
}
string describe(const Tree& t){
    string s="{";
    for(auto& [name,data]:t){
        if(s.size()>1)s+=",";
        s+=quoteJson(name)+":";
        if(!data){s+="\"directory\"";continue;}
        s+="{\"size\":"+to_string(data->size())+",\"crc32\":"+quoteJson(hexcrc(crc(*data)))+",\"blocks\":[";
        for(size_t i=0;i<data->size();i+=BS){
            if(i)s+=",";
            s+=quoteJson(hexcrc(crc(data->substr(i,BS))));
        }
        s+="]}";
    }
    return s+"}";
}
string eventsJson(const Trace& t){
    ostringstream s;s<<"[";
    for(auto& e:t){
        if(e.n>1)s<<",";
        s<<"{\"n\":"<<e.n<<",\"phase\":"<<quoteJson(phases[e.phase])<<",\"block\":"<<e.block
         <<",\"target\":"<<(e.target<0?"null":to_string(e.target))
         <<",\"crc32\":\""<<hexcrc(e.sum)<<"\"}";
    }
    return s.str()+"]";
}
struct Row {
    string scenario,mode,meta="invalid",data="invalid",error,revision;
    int total=0; bool committed=false,markerAtMount=false;
    uint64_t bitmap=0;Trace tx,second,replay;
    Tree before,after,observed;
    string json()const{
        auto& e=tx.back();ostringstream s;
        s<<boolalpha<<"{\"case\":"<<quoteJson(scenario)<<",\"mode\":"<<quoteJson(mode)
         <<",\"cut\":"<<e.n<<",\"total\":"<<total<<",\"phase\":"<<quoteJson(phases[e.phase])
         <<",\"block\":"<<e.block<<",\"recovery_cut\":"<<second.size()
         <<",\"committed\":"<<committed<<",\"marker_at_mount\":"<<markerAtMount
         <<",\"bitmap_at_mount\":"<<bitmap<<",\"structural_ok\":"<<error.empty()
         <<",\"metadata\":"<<quoteJson(meta)<<",\"data\":"<<quoteJson(data)
         <<",\"generation\":"<<(revision.empty()?"null":revision)<<",\"error\":"<<quoteJson(error)
         <<",\"tx_trace\":"<<eventsJson(tx)<<",\"interrupted_replay\":"<<eventsJson(second)
         <<",\"recovery_trace\":"<<eventsJson(replay)<<",\"before\":"<<describe(before)
         <<",\"expected\":"<<describe(after)<<",\"observed\":"<<describe(observed)<<"}";
        return s.str();
    }
    string csv()const{
        auto& e=tx.back();ostringstream s;
        auto flag=[](bool b){return b?"True":"False";};
        s<<scenario<<','<<mode<<','<<e.n<<','<<total<<','<<phases[e.phase]<<','<<e.block
         <<','<<second.size()<<','<<flag(committed)<<','<<flag(markerAtMount)<<','<<bitmap
         <<','<<flag(error.empty())<<','<<meta<<','<<data<<','<<revision<<','<<quoted(error)<<'\n';
        return s.str();
    }
};
Row trial(const fs::path& path,const Case& c,const Seed& seed,const string& mode,
          const Control& clean,int cut,int again=0){
    Row r;r.mode=mode;r.scenario=c.name;r.total=int(clean.writes.size());
    need(cut>0&&cut<=r.total&&again>=0,"cut outside transaction");
    save(path,seed.image);
    r.before=seed.before;r.after=seed.after;
    r.tx=interrupt(path,c.tx,mode,cut,false);
    check(equal(r.tx.begin(),r.tx.end(),clean.writes.begin()),"trace differs from clean prefix");
    r.committed=any_of(r.tx.begin(),r.tx.end(),[](auto& e){return e.phase==Commit;});
    if(again){
        auto commit=find_if(r.tx.begin(),r.tx.end(),[](auto& e){return e.phase==Commit;});
        need(commit!=r.tx.end()&&cut<r.total&&again<=r.total-commit->n,"bad recovery cut");
        r.second=interrupt(path,c.tx,mode,again,true);
        for(auto& e:r.second){
            Event expected=clean.writes[commit->n+e.n-1];expected.n=e.n;
            if(expected.phase==Install)expected.phase=Replay;
            check(e==expected,"wrong replay prefix");
        }
    }
    Disk d(path);
    r.markerAtMount=d.readBlock(HEAD)!=ZERO;
    r.bitmap=Decoder(d.readBlock(MAP)).num(8);
    try{
        FileSystem fs(d);
        auto meta=fs.state.encode();
        r.observed=fs.snapshot();
        r.revision=to_string(fs.state.generation);
        r.data=r.observed==seed.before?"old":r.observed==seed.after?"new":"mixed";
        r.meta=meta==seed.meta?"old":meta==clean.meta?"new":"mixed";
        check(d.readBlock(HEAD)==ZERO,"marker still set");
    }catch(const Corrupt& e){r.error=e.what();}
    r.replay=d.events;
    if(r.error.empty()){
        auto bytes=readFile(path);Disk second(path);FileSystem mounted(second);
        check(second.events.empty()&&mounted.snapshot()==r.observed&&bytes==readFile(path),
              "recovery is not idempotent");
    }
    string target=r.committed?"new":"old";
    if(mode!="direct"){
        check(r.meta==target,"metadata violated commit rule");
        if(mode=="full"||r.committed)check(r.data==target,"data violated commit rule");
    }
    return r;
}
Row sample(const string& mode,const string& name,int cut,int again=0){
    Temp tmp;auto path=tmp.dir/"trial.img";
    for(auto& c:cases)if(c.name==name){
        auto seed=prepare(c);auto clean=control(path,c,seed,mode);
        return trial(path,c,seed,mode,clean,cut,again);
    }
    throw Invalid("unknown workload");
}
void show(const Row& r,ostream& out){
    out<<r.mode<<" / "<<r.scenario<<" / cut "<<r.tx.size()<<" of "<<r.total<<'\n';
    auto print=[&](const char* tag,const Trace& trace){
        for(auto& e:trace){
            out<<tag<<" #"<<e.n<<"  "<<phases[e.phase]<<" block "<<e.block;
            if(e.target>=0)out<<" for "<<e.target;
            out<<'\n';
        }
    };
    print("TX",r.tx);print("REBOOT 1",r.second);print("RECOVERY",r.replay);
    out<<"Structure: "<<(r.error.empty()?"PASS":"FAIL")<<" "<<r.error<<"\nMetadata: "<<r.meta
       <<"    File tree and bytes: "<<r.data<<"\n";
    for(auto& [key,value]:r.after)if(!r.before.count(key)||r.before.at(key)!=value){
        out<<key<<"\n";
        auto report=[&](const char* label,const Tree& tree){
            out<<label;
            if(!tree.count(key))out<<"absent";
            else if(!tree.at(key))out<<"directory";
            else{
                auto& bytes=*tree.at(key);out<<bytes.size()<<" bytes";
                for(size_t i=0;i<bytes.size();i+=BS)out<<" "<<hexcrc(crc(bytes.substr(i,BS)));
            }
            out<<'\n';
        };
        report("before   ",r.before);report("target   ",r.after);report("observed ",r.observed);
    }
    out<<'\n';
}
void demo(ostream& out){
    for(auto& [mode,name,cut,again,want]:vector<tuple<string,string,int,int,string>>{
        {"direct","allocate",3,0,"invalid"},{"metadata","overwrite",1,0,"mixed"},
        {"full","overwrite",3,0,"old"},{"full","overwrite",4,0,"new"},{"full","overwrite",4,1,"new"}}){
        auto row=sample(mode,name,cut,again);show(row,out);check(row.data==want,"demo failed");
    }
    out<<"All five demo outcomes matched the reference.\n";
}
} // namespace jfs
