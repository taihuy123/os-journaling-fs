#include "experiment.hpp"
namespace jfs {
void shell(){
    Temp tmp;auto path=tmp.dir/"session.img";format(path);
    cout<<"Private 256 KiB disk | full journaling | absolute virtual paths\n"
        <<"mkdir create write append cat move rename delete tree check quit\n";
    string line;
    while(cout<<"jfs> "&&getline(cin,line)){
        try{
            istringstream in(line);vector<string> args;string word;
            while(in>>quoted(word))args.push_back(word);
            if(args.empty())continue;
            auto cmd=args[0];if(cmd=="quit")break;
            Disk d(path);FileSystem f(d);
            if(cmd=="tree"){
                for(auto& [name,data]:f.snapshot())cout<<name<<' '<<(data?to_string(data->size())+" bytes":"dir")<<'\n';
            }else if(cmd=="cat"&&args.size()==2)cout<<f.data(f.state.lookup(args[1]))<<'\n';
            else if(cmd=="check")cout<<"PASS revision "<<f.state.generation<<", "<<f.state.nodes.size()<<" inodes\n";
            else{
                need(args.size()>=2,"missing path");
                string arg;
                if(cmd=="append"||cmd=="write"){
                    need(args.size()>=3,"missing bytes");
                    arg=args[2];for(size_t i=3;i<args.size();++i)arg+=" "+args[i];
                }else if(cmd=="move"||cmd=="rename"){need(args.size()==3,"missing destination");arg=args[2];}
                else need(args.size()==2,"unexpected argument");
                f.op({cmd,args[1],arg});
                for(auto& e:d.events)cout<<e.n<<":"<<phases[e.phase]<<"["<<e.block<<"] ";
                cout<<'\n';
            }
        }catch(const Invalid& e){cout<<"Rejected: "<<e.what()<<'\n';}
    }
}
int number(string s){
    need(!s.empty()&&s.find_first_not_of("0123456789")==string::npos,"expected number");return stoi(s);
}
int run(int argc,char** argv){
    string cmd=argc>1?argv[1]:"demo";
    if(cmd=="demo")demo(cout);
    else if(cmd=="shell")shell();
    else if(cmd=="test")tests(cout);
    else if(cmd=="reproduce"&&argc==4&&string(argv[2])=="--out")reproduce(argv[3]);
    else if(cmd=="trial"&&argc>=5){
        bool json=false;int again=0;
        for(int i=5;i<argc;i++){
            string flag=argv[i];
            if(flag=="--json")json=true;
            else if(flag=="--again"&&i+1<argc)again=number(argv[++i]);
            else throw Invalid("invalid trial option");
        }
        auto r=sample(argv[2],argv[3],number(argv[4]),again);
        if(json)cout<<r.json()<<'\n';else show(r,cout);
    }else{
        cout<<"./jfs demo | test | shell | reproduce --out DIR\n"
            <<"./jfs trial direct|metadata|full CASE CUT [--again N] [--json]\nCases:";
        for(auto& c:cases)cout<<" "<<c.name;
        cout<<endl;return cmd=="--help"?0:2;
    }
    return 0;
}
}
int main(int argc,char** argv){
    try{return jfs::run(argc,argv);}
    catch(const std::exception& e){std::cerr<<"Error: "<<e.what()<<std::endl;return 1;}
}
