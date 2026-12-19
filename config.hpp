#pragma once
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <charconv>
#include <regex>

struct Config {
    std::string iface;
    int machine=0,size=2048,cycles=10000,slot=9,window=200,loop=0,logs=0,crash=0,run=1;
    int cpu=-1, fifo=0, spin=1, warmup=0, jumbo=1;
    int ring=0,phase=-1,advance=400;
};

inline Config load(std::istream &in) {
    Config c;
    struct Field { int &value; int low,high; };
    std::map<std::string,Field> fields{
        {"machine",{c.machine,0,2}}, {"size",{c.size,2048,2048}},
        {"cycles",{c.cycles,1,10000000}}, {"slot_us",{c.slot,1,499}},
        {"window_us",{c.window,1,19999}}, {"loop",{c.loop,0,1}},
        {"logs",{c.logs,0,1}}, {"crash_at",{c.crash,0,10000000}},
        {"run_id",{c.run,1,65535}}, {"cpu",{c.cpu,-2,1023}},
        {"fifo",{c.fifo,0,50}}, {"spin",{c.spin,0,2}}, {"warmup",{c.warmup,0,10000}},
        {"jumbo",{c.jumbo,1,1}}, {"ring",{c.ring,0,1}},
        {"phase_us",{c.phase,-1,999}}, {"advance_us",{c.advance,0,800}}
    };
    auto trim=[](std::string s){
        auto a=s.find_first_not_of(" \t\r");
        return a==s.npos ? std::string{} : s.substr(a,s.find_last_not_of(" \t\r")-a+1);
    };
    std::set<std::string> seen;
    for(std::string line;std::getline(in,line);){
        line=trim(line.substr(0,line.find('#')));
        if(line.empty()) continue;
        auto p=line.find('=');
        auto key=trim(line.substr(0,p)), v=trim(line.substr(p+1));
        if(p==line.npos || !seen.insert(key).second) throw std::runtime_error("invalid or duplicate field");
        if(key=="iface"){
            if(!std::regex_match(v,std::regex("[a-zA-Z0-9_.-]{1,15}"))) throw std::runtime_error("invalid iface");
            c.iface=v;
        }else{
            if(!fields.count(key)) throw std::runtime_error("unknown field");
            auto f=fields.at(key);
            auto end=v.data()+v.size();
            auto r=std::from_chars(v.data(),end,f.value);
            if(r.ec!=std::errc{} || r.ptr!=end || f.value<f.low || f.value>f.high)
                throw std::runtime_error("invalid "+key);
        }
    }
    for(auto k:{"iface","machine","size"}) if(!seen.count(k)) throw std::runtime_error("missing field");
    return c;
}
