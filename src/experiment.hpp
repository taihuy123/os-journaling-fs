#pragma once
#include "tests.hpp"
namespace jfs {
struct Stats {
    int cuts=0,retries=0,failures=0;
    map<string,int> counts;
    vector<long long> times;
    int writes=0;
};
using Results=map<string,Stats>;
void sweep(const fs::path& out,Results& stats){
    Temp tmp;auto path=tmp.dir/"trial.img";
    string csv="case,mode,cut,total,phase,block,recovery_cut,committed,marker_at_mount,bitmap_at_mount,structural_ok,metadata,data,generation,error\n";
    string jsonl,rows="[";
    int count=0;
    auto record=[&](const Row& r){
        auto& s=stats[r.mode];
        if(r.second.empty()){s.cuts++;s.counts[r.data]++;}
        else{s.retries++;s.failures+=(r.meta!="new"||r.data!="new");}
        auto json=r.json();if(count++)rows+=",";
        rows+=json;jsonl+=json+"\n";csv+=r.csv();
    };
    for(auto& c:cases){
        auto seed=prepare(c);
        for(auto& mode:modes){
            auto clean=control(path,c,seed,mode);
            for(auto& e:clean.writes){
                Row r=trial(path,c,seed,mode,clean,e.n);record(r);
                if(e.phase==Commit)
                    for(int i=1;i<=int(r.replay.size());i++)
                        record(trial(path,c,seed,mode,clean,e.n,i));
            }
        }
        cout<<c.name<<"  "<<count<<" cumulative trials"<<endl;
    }
    check(stats["direct"].counts["invalid"]>0&&stats["metadata"].counts["mixed"]>0,"control failure");
    save(out/"cuts.csv",csv);save(out/"traces.jsonl",jsonl);
    auto view=readFile("src/explorer.html");string key="/*DATA*/[]";
    view.replace(view.find(key),key.size(),rows+"]");save(out/"Demo.html",view);
}
constexpr int REPEATS=9;
void benchmark(const fs::path& out,Results& stats){
    Temp tmp;auto path=tmp.dir/"timed.img";
    ostringstream log;log<<"case,mode,repeat,elapsed_ns,writes,bytes_written\n";
    vector<Seed> seeds;
    for(auto& c:cases)seeds.push_back(prepare(c));
    for(int r=0;r<REPEATS;r++)for(size_t j=0;j<cases.size();j++){
        for(size_t k=0;k<modes.size();k++){
            const auto& mode=modes[(r+j+k)%modes.size()];
            save(path,seeds[j].image);Disk d(path);FileSystem mounted(d);
            auto start=chrono::steady_clock::now();
            mounted.op(cases[j].tx,mode);
            auto elapsed=chrono::steady_clock::now()-start;
            auto ns=chrono::duration_cast<chrono::nanoseconds>(elapsed).count();
            check(mounted.snapshot()==seeds[j].after,"benchmark mismatch");
            stats[mode].times.push_back(ns);stats[mode].writes+=int(d.events.size());
            log<<cases[j].name<<','<<mode<<','<<r+1<<','<<ns<<','<<d.events.size()
               <<','<<BS*d.events.size()<<'\n';
        }
    }
    save(out/"timings.csv",log.str());
}
string summary(Results& stats){
    struct utsname host{};syscheck(uname(&host)==0,"uname");
    ostringstream s;
    s<<"{\n  \"cases\": "<<cases.size()<<", \"block_bytes\": "<<BS<<", \"blocks\": "<<COUNT
     <<", \"data_start\": "<<DATA<<",\n  \"host\": "<<quoteJson(host.sysname)
     <<", \"release\": "<<quoteJson(host.release)<<", \"arch\": "<<quoteJson(host.machine)
     <<",\n  \"language\": \"C++17\", \"compiler\": "<<quoteJson(__VERSION__)
     <<", \"fault\": \"_exit(86) after pwrite and fsync\",\n  \"results\": {";
    string sep;
    for(auto& m:modes){
        auto& t=stats.at(m);
        s<<sep<<"\n    "<<quoteJson(m)<<": {\"cuts\": "<<t.cuts;
        for(string k:{"old","new","mixed","invalid"})s<<", "<<quoteJson(k)<<": "<<t.counts[k];
        s<<", \"recovery_cuts\": "<<t.retries<<", \"recovery_failures\": "<<t.failures<<"}";
        sep=",";
    }
    s<<"\n  },\n  \"timings\": {"<<fixed<<setprecision(6);sep="";
    for(auto& m:modes){
        auto& t=stats.at(m);auto& v=t.times;sort(v.begin(),v.end());size_t n=v.size();
        check(n==cases.size()*REPEATS&&t.writes==t.cuts*REPEATS,"inconsistent counts");
        double median=(v[(n-1)/2]+v[n/2])/2e6;
        s<<sep<<"\n    "<<quoteJson(m)<<": {\"samples\": "<<n<<", \"median_ms\": "<<median
         <<", \"p95_ms\": "<<v[(95*n+99)/100-1]/1e6<<", \"writes_per_suite\": "<<t.writes/REPEATS<<"}";
        sep=",";
    }
    return s.str()+"\n  }\n}\n";
}
void reproduce(const fs::path& out){
    need(fs::create_directory(out),"select a new output directory");
    ostringstream log;tests(log);save(out/"tests.txt",log.str());cout<<log.str()<<flush;
    Results stats;sweep(out,stats);benchmark(out,stats);
    string result=summary(stats);save(out/"summary.json",result);cout<<result;
}
} // namespace jfs
