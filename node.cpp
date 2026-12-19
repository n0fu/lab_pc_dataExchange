#include "config.hpp"
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sched.h>
#include <linux/filter.h>
#include <unistd.h>
#include <poll.h>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <vector>
#include <array>
#include <algorithm>
#include <system_error>

using namespace std;
using namespace chrono;
using Clock=steady_clock;
constexpr int protocol=0x88b5;
volatile sig_atomic_t stopped=0;
void stop(int){stopped=1;}
[[gnu::noinline]] void diagnostic_crash(){raise(SIGSEGV);}
struct __attribute__((packed)) Frame {
    unsigned char dst[6],src[6];
    uint16_t type,magic,run,size;
    uint32_t cycle;
    uint8_t sender,part;
    unsigned char data[2048];
};
constexpr int header=offsetof(Frame,data);
int checked(int n){
    if(n<0) throw system_error(errno,generic_category());
    return n;
}
void pin_cpu(int cpu){
    if(cpu==-1) return;
    cpu_set_t allowed;
    if(cpu==-2){
        checked(sched_getaffinity(0,sizeof allowed,&allowed));
        cpu=CPU_SETSIZE-1;
        while(cpu>=0 && !CPU_ISSET(cpu,&allowed)) --cpu;
        if(cpu<0) throw runtime_error("no available CPU");
    }
    CPU_ZERO(&allowed);
    CPU_SET(cpu,&allowed);
    checked(sched_setaffinity(0,sizeof allowed,&allowed));
}
void tune(int fd,int option,int value,const char *name){
    if(setsockopt(fd,SOL_SOCKET,option,&value,sizeof value))
        cerr<<name<<": "<<strerror(errno)<<'\n';
}
// Sleep between rounds so real-time tasks never need a full CPU indefinitely.
void wait_start(Clock::time_point next,bool sleep_first=true, microseconds advance=400us){
    auto wake=next-advance;
    if(sleep_first && Clock::now()<wake){
        auto ns=duration_cast<nanoseconds>(wake.time_since_epoch()).count();
        timespec t{ns/1000000000, ns%1000000000};
        clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,nullptr);
    }
    while(!stopped && Clock::now()<next){}
}
// One page per 2074-byte frame, including TPACKET metadata.
// The kernel publishes a slot with TP_STATUS_USER; return it after copying.
struct RxRing {
    static constexpr unsigned slot=4096, slots=128, bytes=slot*slots;
    unsigned char *base=nullptr;
    unsigned head=0;
    void attach(int fd){
        int v=TPACKET_V2;
        checked(setsockopt(fd,SOL_PACKET,PACKET_VERSION,&v,sizeof v));
        tpacket_req req{};
        req.tp_block_size=slot*8;
        req.tp_block_nr=slots/8;
        req.tp_frame_size=slot;
        req.tp_frame_nr=slots;
        checked(setsockopt(fd,SOL_PACKET,PACKET_RX_RING,&req,sizeof req));
        void *mem=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_POPULATE,fd,0);
        if(mem==MAP_FAILED) throw system_error(errno,generic_category());
        base=static_cast<unsigned char*>(mem);
    }
    ~RxRing(){if(base) munmap(base,bytes);}
    int read(Frame &dst){
        auto *p=base+head*slot;
        auto *h=reinterpret_cast<tpacket2_hdr*>(p);
        if(!(__atomic_load_n(&h->tp_status,__ATOMIC_ACQUIRE)&TP_STATUS_USER)) return -1;
        unsigned n=h->tp_snaplen;
        if(n==h->tp_len && n<=sizeof dst && h->tp_mac<=slot-n)
            memcpy(&dst,p+h->tp_mac,n);
        else n=0;
        __atomic_store_n(&h->tp_status,TP_STATUS_KERNEL,__ATOMIC_RELEASE);
        head=(head+1)%slots;
        return int(n);
    }
};
struct Link {
    int fd;
    Config c;
    Frame tx[1]{};
    int parts,chunk;
    RxRing ring;
    explicit Link(Config cfg):c(cfg),chunk(2048){
        fd=checked(socket(AF_PACKET,SOCK_RAW,htons(protocol)));
        sockaddr_ll addr{};
        addr.sll_family=AF_PACKET;
        addr.sll_protocol=htons(protocol);
        addr.sll_ifindex=checked(if_nametoindex(c.iface.c_str())?:-1);
        checked(bind(fd,(sockaddr*)&addr,sizeof addr));
        tune(fd,SO_PRIORITY,6,"SO_PRIORITY");
#ifdef SO_BUSY_POLL
        if(c.spin==1) tune(fd,SO_BUSY_POLL,50,"SO_BUSY_POLL");
#endif
        // Drop our own loopback frames before they enter the receive queue.
        sock_filter rules[]={
            BPF_STMT(BPF_LD|BPF_B|BPF_ABS,offsetof(Frame,sender)),
            BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K,unsigned(c.machine),0,1),
            BPF_STMT(BPF_RET|BPF_K,0),
            BPF_STMT(BPF_RET|BPF_K,0xffffffff)
        };
        sock_fprog filter{4,rules};
        checked(setsockopt(fd,SOL_SOCKET,SO_ATTACH_FILTER,&filter,sizeof filter));
        if(c.ring) ring.attach(fd);
        ifreq req{};
        strcpy(req.ifr_name,c.iface.c_str());
        checked(ioctl(fd,SIOCGIFMTU,&req));
        if(req.ifr_mtu<min(chunk,c.size)+header-14) throw runtime_error("MTU must be >= 2060 for 2048 bytes of data");
        checked(ioctl(fd,SIOCGIFHWADDR,&req));
        parts=(c.size+chunk-1)/chunk;
        for(int p=0;p<parts;p++){
            auto &frame=tx[p];
            memcpy(frame.src,req.ifr_hwaddr.sa_data,6);
            memset(frame.dst,255,6);
            frame.type=htons(protocol);
            frame.magic=htons(0x4d34);
            frame.run=htons(c.run);
            frame.size=htons(c.size);
            frame.sender=c.machine;
            frame.part=p;
        }
    }
    ~Link(){close(fd);}
    int length(int part) const {return min(chunk,c.size-part*chunk);}
    void send_block(uint32_t cycle){
        tx[0].cycle=htonl(cycle);
        memset(tx[0].data,(cycle+17*c.machine)&255,2048);
        if(checked(send(fd,tx,sizeof(Frame),MSG_DONTWAIT))!=sizeof(Frame))
            throw runtime_error("incomplete Ethernet send");
    }
    bool receive(Frame &f, Clock::time_point deadline,Clock::time_point spin_end){
        pollfd event{fd,POLLIN,0};
        while(!stopped){
            auto now=Clock::now();
            auto ns=duration_cast<nanoseconds>(deadline-now).count();
            if(ns<=0) break;
            int n=c.ring?ring.read(f):recv(fd,&f,sizeof f,MSG_TRUNC|MSG_DONTWAIT);
            if(n<0 && !c.ring && errno==EINTR) continue;
            if(n<0 && (c.ring || errno==EAGAIN)){
                if(c.spin && now<spin_end){
                    if(c.spin==2) sched_yield();
                    continue;
                }
                timespec t{ns/1000000000,ns%1000000000};
                int r=ppoll(&event,1,&t,nullptr);
                if(r<0 && errno==EINTR) continue;
                if(!checked(r)) break;
                continue;
            }
            checked(n);
            if(n<header || f.type!=tx[0].type || f.magic!=tx[0].magic || f.run!=tx[0].run ||
               f.size!=tx[0].size || f.sender>2 || f.sender==c.machine ||
               f.part*chunk>=c.size || (n!=max(60,header+length(f.part)) && n!=header+length(f.part))) continue;
            f.cycle=ntohl(f.cycle);
            unsigned char expected=(f.cycle+17*f.sender+f.part)&255;
            if(f.data[0]==expected && !memcmp(f.data,f.data+1,length(f.part)-1)) return true;
        }
        return false;
    }
};

struct Stats {
    vector<uint64_t> hist=vector<uint64_t>(20001);
    uint64_t ok=0,lost=0,late=0;
    double sum=0,maximum=0,minimum=20000;
    uint64_t warm_late=0,warm_lost=0,warm_ok=0;
    int percentile(double q){
        uint64_t count=0;
        for(int i=0;i<=20000;i++) if((count+=hist[i])>=ok*q) return i;
        return 20000;
    }
    void save(string tag, Config c){
        ofstream csv("hist-"+tag+".csv"), out("report-"+tag+".txt");
        csv<<"us_floor,count\n";
        for(int i=0;i<=20000;i++) if(hist[i]) csv<<i<<","<<hist[i]<<"\n";
        for(ostream *s:array<ostream*,2>{&cout,&out}){
            *s<<tag<<" bytes="<<c.size<<" window_us="<<c.window<<" cycles="<<ok+lost
              <<" complete="<<ok<<" late="<<late<<" lost="<<lost;
            if(ok) *s<<" min="<<minimum<<" median="<<percentile(.5)<<" avg="<<sum/ok
                     <<" p99="<<percentile(.99)<<" p99.9="<<percentile(.999)<<" max="<<maximum;
            *s<<" warm_complete="<<warm_ok<<" warm_late="<<warm_late<<" warm_lost="<<warm_lost;
            *s<<endl;
        }
        csv.flush();
        if(!out || !csv) throw runtime_error("report write failed");
    }
};

int exchange(Config c){
    pin_cpu(c.cpu);
    Link net(c);
    string tag="m"+to_string(c.machine);
    Stats stats;
    ofstream log;
    struct Sample { unsigned cycle; double us; bool lost; };
    vector<Sample> samples;
    if(c.logs && !c.loop) samples.resize(c.cycles+c.warmup);
    size_t written=0;
    if(c.logs){log.exceptions(ios::badbit|ios::failbit);log.open("timer-"+tag+".csv");log<<"cycle,us,status\n";}
    int needed=2*net.parts;
    unsigned char inbox[3][2048]{};
    Frame f{};
    bool pending=false;
    uint32_t cycle=0;
    const unsigned warm=c.warmup;
    if(mlockall(MCL_CURRENT|MCL_FUTURE)){
        if(c.fifo) throw system_error(errno,generic_category(),"mlockall");
        cerr<<"mlockall: "<<strerror(errno)<<'\n';
    }
    if(c.fifo){
        sched_param param{};
        param.sched_priority=c.fifo;
        checked(sched_setscheduler(0,SCHED_FIFO,&param));
    }
    cout<<tag<<" cpu="<<sched_getcpu()<<" fifo="<<c.fifo<<" spin="<<c.spin<<" ready"<<endl;
    auto next=Clock::now();
    if(!c.machine && c.phase>=0)
        next=time_point_cast<milliseconds>(next)+1ms+microseconds(c.phase);
    const auto offset=microseconds(c.slot*c.machine);
    while(!stopped && (c.loop || cycle<unsigned(c.cycles)+warm)){
        auto start=Clock::now();
        if(!c.machine){
            wait_start(next,c.fifo!=0,microseconds(c.advance));
            if(stopped) break;
            start=Clock::now();
            next+=1ms;
            if(next<=start) next=start+1ms;
            ++cycle;
        }else{
            auto limit=start+30s;
            if(cycle && !pending && c.spin==1 && c.fifo) wait_start(next-500us);
            while(!pending){
                if(!net.receive(f,limit,cycle && c.spin==1?next+200us:start)){
                    if(stopped) break;
                    stats.save(tag,c);
                    throw runtime_error("leader timeout");
                }
                pending=!f.sender && !f.part && f.cycle>cycle;
            }
            if(stopped) break;
            start=Clock::now();
            next=start+1ms;
            pending=false;
            unsigned missed=f.cycle-cycle-1;
            unsigned early=min(f.cycle-1,warm)-min(cycle,warm);
            stats.warm_lost+=early;
            stats.lost+=missed-early;
            cycle=f.cycle;
        }
        if(c.crash && cycle==unsigned(c.crash)) diagnostic_crash();
        unsigned mask=0;
        int have=0;
        auto accept=[&]{
            unsigned bit=1u<<(4*f.sender+f.part);
            if(mask&bit) return;
            memcpy(inbox[f.sender]+net.chunk*f.part,f.data,net.length(f.part));
            mask|=bit;
            ++have;
        };
        if(c.machine) accept();
        while(Clock::now()<start+offset){}
        net.send_block(cycle);
        if(c.spin==2 && !c.machine) sched_yield();
        auto deadline=start+20ms;
        while(have<needed && net.receive(f,deadline,start+250us)){
            if(f.cycle==cycle) accept();
            else if(!f.sender && !f.part && f.cycle>cycle){pending=true;break;}
        }
        // Keep the entire reassembled payload materialized before taking the end time.
        asm volatile("" : : "m"(inbox) : "memory");
        double us=duration<double,micro>(Clock::now()-start).count();
        // Let peers finish their receives before the leader waits for the next slot.
        if(c.spin==2) sched_yield();
        if(stopped && have<needed) break;
        bool lost=have<needed || us>=20000;
        if(cycle<=warm){
            stats.warm_lost+=lost;
            stats.warm_ok+=!lost;
            stats.warm_late+=!lost && us>c.window;
        }else if(lost) ++stats.lost;
        else{
            ++stats.ok;
            ++stats.hist[int(us)];
            stats.sum+=us;
            stats.minimum=min(stats.minimum,us);
            stats.maximum=max(stats.maximum,us);
            stats.late+=us>c.window;
        }
        if(c.logs && !c.loop) samples.at(written++)={cycle,us,lost};
        else if(c.logs) log<<cycle<<","<<us<<","<<(lost?"lost":us>c.window?"late":"ok")<<"\n";
    }
    if(c.fifo){
        sched_param normal{};
        checked(sched_setscheduler(0,SCHED_OTHER,&normal));
    }
    munlockall();
    for(size_t i=0;i<written;++i){
        const auto &s=samples[i];
        log<<s.cycle<<","<<s.us<<","<<(s.lost?"lost":s.us>c.window?"late":"ok")<<"\n";
    }
    stats.save(tag,c);
    if(!c.loop && stats.ok+stats.lost!=unsigned(c.cycles)) return 2;
    return stats.lost?3:stats.late?4:0;
}
extern "C" {
#include "autostart.h"
uint64_t monotonic_ns(void){
    return duration_cast<nanoseconds>(Clock::now().time_since_epoch()).count();
}
}
static_assert(sizeof(Frame)==2074);
int automatic(int argc,char **argv){
    signal(SIGHUP,stop);
    signal(SIGPIPE,SIG_IGN);
    setvbuf(stdout,nullptr,_IOLBF,0);
    ifstream input("config.ini");
    Config c=load(input);
    if(c.loop || c.crash || c.window!=200 || c.cycles%1000)
        throw runtime_error("auto requires loop=0 crash_at=0 window_us=200 and cycles divisible by 1000");
    struct config net{};
    net.duration_s=c.cycles/1000;
    struct options opt{};
    int rc=auto_setup(argc,argv,&opt,&net,&stopped);
    if(rc) return rc;
    c.machine=opt.local;
    c.iface=net.iface[opt.local];
    c.cpu=opt.cpu;
    if(!opt.rt) c.fifo=0;
    checked(chdir(opt.output));
    cout<<"machine="<<c.machine<<" cycles="<<c.cycles<<" bytes=2048"<<endl;
    if(!c.machine) sleep(2);
    if(stopped) return 130;
    return exchange(c);
}
int main(int argc,char **argv) try {
    signal(SIGINT,stop); signal(SIGTERM,stop);
    if(argc>=2 && string(argv[1])=="--auto") return automatic(argc,argv);
    if(argc==2 && string(argv[1])=="--list") return list_interfaces();
    if(argc==2 && string(argv[1])=="--check"){load(cin);return 0;}
    if(argc>2) throw runtime_error("usage: node [config.ini]");
    ifstream in(argc==2?argv[1]:"config.ini");
    if(!in) throw runtime_error("cannot open config");
    auto c=load(in);
    if(c.crash==1 && c.iface=="lo") diagnostic_crash();
    return exchange(c);
}catch(const exception &e){cerr<<e.what()<<endl;return 2;}
