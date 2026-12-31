// brewsim.cpp -- offline alchemy table for Theatrical Autobrew's scheduler (src/brew_logic.h), next to the
// hourglass sequence of 1.0.2 for comparison.  Portable C++17, no game needed.
//   brewsim <alch_recipes.txt> [runs per recipe] [seed] [v]
// Rules (libKCD2 notes on C_Alchemy): heat rises to 1.0 in 3 s on the fire and holds (weak boil); a bellows squeeze
// sets it to 2.0, falling back to 1.0 in 6 s (strong boil); each pot record collects weak or strong seconds while the
// pot is on the fire and not swinging; a step passes if |1 - seconds/(10*turns)| <= tolerance.
// Animation lengths are NOT known offline: every run draws them at random around a guess, so totals are
// estimates, while the boil errors show whether the scheduler copes with whatever it meets.
#include "../src/brew_logic.h"
#include <cstring>
#include <cstdlib>
#include <map>
#include <string>
using namespace brew;

struct Recipe { int id=0, base=0; std::vector<std::string> g; std::vector<Ing> ing; bool distill=false, milled=false; };
static std::vector<Recipe> load(const char* path){
    std::vector<Recipe> out; FILE* f=fopen(path,"r"); if(!f){ printf("cannot open %s\n",path); exit(2); }
    char line[256]; Recipe c;
    while(fgets(line,sizeof line,f)){
        char gs[64]={0}; int n=0;
        if(line[0]=='R'){ c=Recipe(); sscanf(line+2,"%d %d",&c.id,&c.base); }
        else if(strchr("IMWS",line[0])){
            sscanf(line+2,"%63s %d",gs,&n); size_t i=0; while(i<c.g.size() && c.g[i]!=gs) i++;
            if(line[0]=='I'){ Ing x; x.qty=n; c.g.push_back(gs); c.ing.push_back(x); continue; }
            if(line[0]=='M'){ if(n==1) c.ing[i].milled=true; }
            else if(line[0]=='W') c.ing[i].w=std::max(c.ing[i].w,n); else c.ing[i].s=std::max(c.ing[i].s,n);
        }
        else if(line[0]=='D') c.distill=atoi(line+2)==1;
        else if(line[0]=='P') c.milled=atoi(line+2)==1;
        else if(line[0]=='E') out.push_back(c);
    }
    fclose(f); return out;
}

static uint32_t g_rng=1;
static float rnd(){ g_rng=g_rng*1664525u+1013904223u; return (g_rng>>8)/16777216.f; }
static float around(float v,float spread){ return v*(1-spread+2*spread*rnd()); }

struct Sim : Table {
    struct Rec { int ing; bool milled; float weak=0, strong=0; bool base=false; };
    struct Slot { bool on=false; int verb=0; float t=0, len=0, fx=0; bool fired=false; } slot;
    std::vector<Ing> ing; std::vector<int> stock; std::vector<Rec*> potV, mortar, bowl, held; std::vector<Rec*> all;
    int st=21; bool fire=false, mov=false, finished=false, noPlate=false, verbose=false; float X=0.01f, sand=0, clockS=0; std::string fail;
    int finishVerb=0;
    // animation lengths (seconds) and the moment the effect happens
    float dPour,dTake,dPut,dGrind,dMove,dBell,dFlip, fPut,fMove0,fMove1,fBell,fFlip;
    void init(const Recipe& r,float spread){
        ing=r.ing; stock.clear(); for(auto& i:ing) stock.push_back(i.qty);
        dPour=around(3.f,spread); dTake=around(1.6f,spread); dPut=around(1.7f,spread); dGrind=around(4.5f,spread); dMove=around(1.7f,spread);
        dBell=around(1.7f,spread); dFlip=around(1.8f,spread);
        fPut=dPut*(.35f+.3f*rnd()); fMove0=dMove*(.1f+.2f*rnd()); fMove1=dMove*(.75f+.15f*rnd()); fBell=dBell*(.4f+.4f*rnd()); fFlip=dFlip*(.4f+.3f*rnd());
    }
    int verbMeaning(int v){                          // 0 = not possible
        if(st==21){
            if(v>=7 && v<7+(int)ing.size()) return stock[v-7]>0? 1:0;                    // take herb v-7
            if(v==VMortar) return !mortar.empty()? 2 : potV.size()>=2? 3:0;                // grind / finish from the mortar
            if(v==VBowl) return bowl.empty()? 0:4; if(v==VMovePot||v==VPot) return 5;
            if(v==VBellows) return 6; if(v==1) return 7; if(v==VTakePot) return potV.size()>=2 && !fire? 8:0;
            if(v>=13 && v<=16) return potV.empty()? 9:0; return 0;
        }
        if(st>=7 && st<13){ if(v==VPot) return 10; if(v==VMortar) return 11; if(v==VBowl) return noPlate? 0:12; if(v==st) return 13; return 0; }
        if(st==2){ if(v==VPot) return 10; if(v==VBowl) return noPlate? 0:12; if(v==2) return 13; return 0; }
        if(st==0){ if(v==VPot) return 10; if(v==0) return 13; return 0; }
        if(st==5){ if(v==VPot) return 14; if(v==VDistill) return 14; return 0; }
        return 0;
    }
    int what=0;
    bool can(int v) override { return !slot.on && verbMeaning(v)!=0; }
    void perform(int v) override {
        what=verbMeaning(v); if(!what){ fail="illegal verb"; return; }
        if(verbose) printf("  %6.2f  verb %2d (%d)  heat %.2f fire %d\n",clockS,v,what,X,fire);
        slot=Slot(); slot.on=true; slot.verb=v;
        switch(what){ case 9: slot.len=dPour; slot.fx=dPour*.6f; break; case 1: case 4: case 8: case 13: slot.len=dTake; slot.fx=dTake*.5f; break;
            case 2: slot.len=dGrind; slot.fx=dGrind*.7f; break; case 5: slot.len=dMove; slot.fx=fMove0; break; case 6: slot.len=dBell; slot.fx=fBell; break;
            case 7: slot.len=dFlip; slot.fx=fFlip; break; default: slot.len=dPut; slot.fx=fPut; }
        if(what==3||what==14){ finished=true; finishVerb=v; }
    }
    void effect(){
        int v=slot.verb;
        if(what==9){ Rec* r=new Rec{-1,false}; r->base=true; all.push_back(r); potV.push_back(r); }
        else if(what==1){ stock[v-7]--; Rec* r=new Rec{v-7,false}; all.push_back(r); held={r}; st=v; }
        else if(what==2){ for(auto* r:mortar) r->milled=true; held=mortar; mortar.clear(); st=2; }
        else if(what==4){ held=bowl; bowl.clear(); st=0; }
        else if(what==8) st=5;
        else if(what==5) mov=true;
        else if(what==6){ if(fire&&!mov) X=2.f; }
        else if(what==7) sand=1.f;
        else if(what==10){ for(auto* r:held) potV.push_back(r); held.clear(); st=21; }
        else if(what==11){ for(auto* r:held) mortar.push_back(r); held.clear(); st=21; }
        else if(what==12){ for(auto* r:held) bowl.push_back(r); held.clear(); st=21; }
        else if(what==13){ if(st==2) mortar=held; else if(st==0) bowl=held; else stock[st-7]++; held.clear(); st=21; }
    }
    void step(float dt){
        clockS+=dt;
        if(slot.on){ slot.t+=dt; if(!slot.fired && slot.t>=slot.fx){ slot.fired=true; effect(); } if(what==5 && mov && slot.t>=fMove1){ mov=false; fire=!fire; } if(slot.t>=slot.len) slot.on=false; }
        if(sand>0) sand=std::max(0.f,sand-dt/10.f);
        bool heatOn=fire && !mov && !potV.empty();
        if(heatOn){ if(X<1.f) X=std::min(1.f,X+dt/3.f); else if(X>1.f) X=std::max(1.f,X-dt/6.f);
            for(auto* r:potV){ if(X>1.f) r->strong+=dt; else if(X>=1.f) r->weak+=dt; } }
        else X=std::max(0.01f,X-dt/3.f);
    }
    int state() override { return st; }  bool busy() override { return slot.on; }  bool onFire() override { return fire; }
    bool moving() override { return mov; }  float heat() override { return X; }  int takeVerb(int i) override { return 7+i; }
    void pot(std::vector<PotRec>& o) override { o.clear(); for(auto* r:potV) o.push_back({r,r->weak,r->strong,r->base}); }
    void log(const char* s) override { if(verbose) printf("  %6.2f  %s\n",clockS,s); }
    // the game's verdict: worst relative boil error; wrong count or grinding = 9.  zero = worst boil (s) on a "0 turns" step
    float grade(const Recipe& r,float& zero){
        float worst=0; zero=0;
        if(finishVerb!=(r.milled? VMortar : r.distill? VDistill : VPot)) return 9;
        for(int i=0;i<(int)ing.size();i++){
            float w=0,s=0; int n=0; for(auto* x:potV) if(x->ing==i){ w+=x->weak; s+=x->strong; n++; if(x->milled!=ing[i].milled) return 9; }
            if(n!=ing[i].qty) return 9;
            w/=n; s/=n;
            if(ing[i].w>0) worst=std::max(worst,std::fabs(1-w/(10*ing[i].w))); else if(ing[i].w==0) zero=std::max(zero,w);
            if(ing[i].s>0) worst=std::max(worst,std::fabs(1-s/(10*ing[i].s)));
        }
        return worst;
    }
    ~Sim(){ for(auto* r:all) delete r; }
};

// ---- 1.0.2: build_plan and the SandTurn state machine of alchemy.cpp ----
struct Old {
    struct Op { int k; int v; int i; bool strong; int after; }; std::vector<Op> plan; size_t cur=0; int sub=0; int pend=21;
    enum { V, TAKE, HOLD, ON, OFF, SAND };
    void build(const Recipe& r){
        struct P { int i,w,s; }; std::vector<P> p; for(int i=0;i<(int)r.ing.size();i++) p.push_back({i,r.ing[i].w,r.ing[i].s});
        std::stable_sort(p.begin(),p.end(),[](const P&a,const P&b){ return a.w!=b.w? a.w>b.w : a.s>b.s; });
        std::vector<int> W(p.size()+1),S(p.size()+1); int w=0,s=0; for(size_t i=p.size();i-->0;){ if(p[i].w>=0) w=p[i].w; if(p[i].s>=0) s=p[i].s; W[i]=w; S[i]=s; }
        plan.push_back({V,13+r.base,0,false,0});
        for(size_t i=0;i<p.size();i++){ auto& e=r.ing[p[i].i];
            for(int q=0;q<e.qty;q++){ plan.push_back({TAKE,0,p[i].i,false,0}); plan.push_back({V,e.milled?2:6,0,false,0}); }
            if(e.milled){ plan.push_back({V,2,0,false,0}); plan.push_back({V,6,0,false,0}); }
            int a=W[i]-W[i+1], b=S[i]-S[i+1];
            if(a>0||b>0){ plan.push_back({ON,0,0,false,0}); for(int t=0;t<a;t++) plan.push_back({SAND,0,0,false,0}); for(int t=0;t<b;t++) plan.push_back({SAND,0,0,true,b-1-t}); plan.push_back({OFF,0,0,false,0}); } }
        if(r.milled) plan.push_back({V,2,0,false,0}); else { plan.push_back({HOLD,0,0,false,0}); plan.push_back({V,r.distill?4:6,0,false,0}); }
    }
    bool tick(Sim& t){
        if(!t.busy() && pend!=21){ if(t.can(pend)) t.perform(pend); pend=21; }
        if(cur>=plan.size()) return true;
        Op& o=plan[cur]; bool sand=o.k==SAND && sub>=1; if(t.busy() && !sand) return false;
        bool adv=false; int boil=t.X>1.f?2:t.X>=1.f?1:0; if(!t.fire||t.mov) boil=0;
        switch(o.k){
        case V: if(t.can(o.v)){ t.perform(o.v); adv=true; } break;
        case TAKE: if(t.can(7+o.i)){ t.perform(7+o.i); adv=true; } break;
        case HOLD: if(t.st==5) adv=true; else if(t.can(5)){ t.perform(5); adv=true; } break;
        case ON: case OFF: if(t.mov) break; if(t.fire==(o.k==ON)){ adv=true; break; } if(t.can(20)) t.perform(20); break;
        case SAND:
            if(sub==0){ if(o.strong && boil<2){ pend=18; break; } if(boil!=(o.strong?2:1)) break; if(t.sand<=0.0001f && t.can(1)){ t.perform(1); sub=1; } break; }
            if(sub==1){ if(t.sand>0.05f) sub=2; break; }
            if(o.strong){ if(t.sand*10+10*o.after>(t.X-1)*6) pend=18; else if(pend==18) pend=21; }
            if(t.sand<=0.0001f){ if(pend==18 && !o.after) pend=21; adv=true; }
        }
        if(adv){ cur++; sub=0; }
        return false;
    }
};

struct Stat { double t=0, err=0, zero=0; int fails=0, over10=0, over20=0, n=0; };
int main(int argc,char** argv){
    if(argc<2){ printf("brewsim <alch_recipes.txt> [runs] [seed] [v]\n"); return 2; }
    auto rs=load(argv[1]); int runs=argc>2? atoi(argv[2]):200; g_rng=argc>3? (uint32_t)atoi(argv[3]):1; bool verb=argc>4 && strchr(argv[4],'v'), noPlate=argc>4 && strchr(argv[4],'p');
    int only=argc>5? atoi(argv[5]) : 0; const float DT=1/60.f; int bad=0; Stat sumN,sumO;
    printf("recipe | 1.0.2: time  worst err  >20%% | new: time  worst err: 1st brew, later  0-turn boil  >10%%  fails | saved\n");
    for(auto& r:rs){ if(only && r.id!=only) continue;
        Stat N,O; double firstErr=0;
        for(int k=0;k<runs;k++){
            uint32_t seed=g_rng;
            { Sim t; t.init(r,.35f); Old o; o.build(r); while(!t.finished && t.clockS<400){ o.tick(t); t.step(DT); }
              float z, e=t.finished? t.grade(r,z):9; O.t+=t.clockS; O.err=std::max(O.err,(double)e); O.over20+=e>.2f; O.n++; }
            uint32_t after=g_rng; g_rng=seed;
            // the same animation lengths; brew twice with one Timing: the first run starts from the defaults, the second has learned
            Timing T; Sim ref; ref.init(r,.35f);
            for(int pass=0;pass<2;pass++){
                Sim t; t.ing=ref.ing; t.stock=ref.stock; t.dPour=ref.dPour; t.dTake=ref.dTake; t.dPut=ref.dPut; t.dGrind=ref.dGrind; t.dMove=ref.dMove; t.dBell=ref.dBell; t.dFlip=ref.dFlip;
                t.fPut=ref.fPut; t.fMove0=ref.fMove0; t.fMove1=ref.fMove1; t.fBell=ref.fBell; t.fFlip=ref.fFlip; t.noPlate=noPlate; t.verbose=verb && !k && pass;
                Brewer b; if(!b.plan(r.ing,r.base,r.distill,r.milled,&T)){ if(!k&&!pass) printf("%d: NOT PLANNED\n",r.id); N.fails++; continue; }
                Brewer::Result res=Brewer::Running; while(res==Brewer::Running && t.clockS<400 && t.fail.empty()){ res=b.tick(t,1000+(uint64_t)(t.clockS*1000)); t.step(DT); }
                float z=0, e=res==Brewer::Done? t.grade(r,z):9;
                if(e>=9){ if(!N.fails) printf("%d: FAILED run %d pass %d: %s %s (%s)\n",r.id,k,pass,b.error,t.fail.c_str(),b.phaseName()); N.fails++; continue; }
                if(pass) N.t+=t.clockS, N.n++; else firstErr=std::max(firstErr,(double)e);
                if(pass) N.err=std::max(N.err,(double)e);
                N.zero=std::max(N.zero,(double)z); N.over10+=e>.1f;
                if(t.verbose){ char s[512]; b.report(s,sizeof s); printf("  %6.2f  %s\n",t.clockS,s); }
            }
            g_rng=after;
        }
        double tn=N.n? N.t/N.n:0, to=O.t/O.n; bad+=N.fails;
        printf("%6d | %11.1f %9.0f%% %5.0f%% | %9.1f %8.1f%% %8.1f%% %10.1fs %6d %6d | %5.1f s\n",r.id,to,O.err*100,100.*O.over20/O.n,tn,firstErr*100,N.err*100,N.zero,N.over10,N.fails,to-tn);
        sumN.t+=tn; sumO.t+=to; sumN.over10+=N.over10; sumN.err=std::max(sumN.err,N.err); sumO.err=std::max(sumO.err,firstErr); sumO.over20+=O.over20; sumO.n+=O.n; sumN.zero=std::max(sumN.zero,N.zero);
    }
    printf("all: mean %.1f s -> %.1f s; 1.0.2 over 20%% in %.0f%% of brews; new worst error %.1f%% (first brew), %.1f%% (later), 0-turn boil %.1f s, failures %d\n",
        sumO.t/rs.size(),sumN.t/rs.size(),100.*sumO.over20/sumO.n,sumO.err*100,sumN.err*100,sumN.zero,bad);
    return bad? 1:0;
}
