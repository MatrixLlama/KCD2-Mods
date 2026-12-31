// brew_logic.h -- Theatrical Autobrew: the brewing scheduler (no game or Windows code in here, so
// tools/brewsim.cpp can run it offline).  GNU GPL v3 (see LICENSE).
//
// How the game grades a boil (libKCD2 notes): every ingredient in the pot has its own weak-boil and
// strong-boil seconds; one recipe "turn" is 10 of them, and a step passes if |1 - seconds/(10*turns)| is
// within Henry's tolerance.  The hourglass is never read.  So:
//   * nothing touches the hourglass; the pot records are the clock;
//   * the pot goes on the fire once and stays there: an ingredient that needs less boiling is dropped
//     into the boiling pot when exactly its own time is left;
//   * the next ingredients are fetched and ground meanwhile, and wait in hand or on the plate;
//   * if something is not ready in time the pot is lifted (the clock stops) instead of over-boiling;
//   * which herbs get a head start (in the mortar or on the plate before the boil), and how much is loaded
//     before the pot goes down, is found by rehearsing the recipe against a model of the table with the
//     action lengths measured in game, and taking the fastest way that keeps every boil exact.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace brew {

enum Verb { VBowl=0, VMortar=2, VDistill=4, VTakePot=5, VPot=6, VPourBase=13, VBellows=18, VMovePot=20, VNone=21 };
enum { ST_HOLDPOT=5, ST_IDLE=21 };
static const float TURN = 10.f;             // seconds of boiling per recipe turn
static const float CHARGE = 6.f;            // seconds of strong boil per bellows squeeze (heat 2 -> 1)

struct Ing { int qty=1; bool milled=false; int w=-1, s=-1; };          // w/s: weak/strong turns, -1 = the recipe does not say
struct PotRec { const void* id; float weak, strong; bool base; };

// What the scheduler needs from the table (the game in alchemy.cpp, a simulation in brewsim.cpp).
struct Table {
    virtual bool can(int verb)=0;
    virtual void perform(int verb)=0;
    virtual int  state()=0;                 // what Henry holds (21 = nothing)
    virtual bool busy()=0;                  // an action is playing
    virtual bool onFire()=0;
    virtual bool moving()=0;                // pot swinging
    virtual float heat()=0;                 // 1 = boiling point, 2 = just squeezed the bellows
    virtual int  takeVerb(int ing)=0;       // shelf verb of ingredient i
    virtual void pot(std::vector<PotRec>& out)=0;
    virtual void log(const char* s)=0;
};

// Action lengths and the delay from starting an action to its effect, in seconds.  The defaults were measured
// in game (1.1.0 log); shelf slots 3-6 and herb -> plate are estimates.  All are re-measured as they play.
enum Act { ATake, AMortar=ATake+6, AGrind, APlateHerb, APlateMortar, APotHerb, APotPlate, APotMortar, ATakePlate, ALower, ALift, ABellows, ACount };
struct Timing {
    float dur[ACount] = { 2.28f,1.85f,2.1f,2.2f,2.2f,2.2f, 1.68f, 9.29f, 2.3f, 5.66f, 2.33f, 4.59f, 5.93f, 1.28f, 3.45f, 2.52f, 3.40f };
    float latPot[3] = { 0.68f, 0.89f, 1.16f };                          // herb, plate, mortar -> in the pot
    float latLift=0.77f, latLand=2.25f, latBellows=1.02f;               // off the fire / on the fire / heat jumps
    bool  seen[ACount] = {};
    float cut=0.10f;                        // boil this much shorter than the book says (the game allows 20 % either way, more with skill)
    bool  noPlate=false;                    // the plate refused something: do without it
    void learn(int a, float t){
        if(t<0.05f || t>20.f) return;
        dur[a] = seen[a]? 0.7f*dur[a]+0.3f*t : t; seen[a]=true;
    }
};

// The choices found by rehearsal (Planner).
struct Policy {
    int  lowerAt=0;                         // handfuls of the first load that go in before the pot is lowered
    int  head=0;                            // preparations for later loads done before the first load boils
    bool lastFirst=false;                   // ... starting with the last load instead of the next one
    bool platter=false;                     // ground herbs for a timed drop wait on the plate, not in hand
    bool boost=false;                       // strong boil first (its herbs all go in at the start), then the weak one
    float over=0;                           // share of the boil tolerance (2 x Timing::cut) used to finish a preparation
};

class Brewer {
public:
    enum Result { Running, Done, Failed };
    const char* error = "";

    // false = the recipe has a boil order this scheduler cannot do.
    bool plan(const std::vector<Ing>& ings, int base, bool distill, bool resultMilled, Timing* timing, const Policy& policy=Policy(), bool rehearsal=false){
        ing=ings; T=timing; P=policy; dry=rehearsal; headLeft=P.head; slotOf.clear(); idle=0; total=0; baseVerb=VPourBase+base; finishVerb = resultMilled? VMortar : distill? VDistill : VPot;
        loads.clear(); entries.clear(); seenRecs.clear(); hand=Chain(); phase=Pour; pausedFor=-1; meas=Meas(); boilS=blockS=0; clock=0; now=1000; lastMove=0; mustFire=false;
        if(distill && resultMilled) return false;
        W=0; S=0; bool weakHasStrong=false;
        for(auto& i:ing){ W=std::max(W,i.w); S=std::max(S,i.s); }
        for(auto& i:ing){
            if(i.s>0 && i.s!=S) return false;                          // only one strong boil, at the end
            if(i.w>0 && i.s==0 && S>0) return false;
            if(i.w!=0 && i.s>0) weakHasStrong=true;
        }
        boosted=false; squeezes=0; strongPortions=0;
        if(P.boost){
            if(W<=0 || S<=0) return false;
            for(auto& i:ing) if(i.s>0 && i.w>=0 && i.w<W) return false;
        }
        add(First, W, [&](const Ing& i){ return W>0? i.w==W || (P.boost && i.w<0 && i.s>0) : (i.w<0 || i.s>0); });
        for(int w=W-1;w>0;w--) add(Timed, w, [&](const Ing& i){ return i.w==w; });
        if(W>0) add(Free, 0, [&](const Ing& i){ return i.w<0 && !(P.boost && i.s>0); });
        if(W>0) add(Strong, 0, [&](const Ing& i){ return i.w==0 && i.s>0; });
        add(After, 0, [&](const Ing& i){ return i.w==0 && i.s<=0; });
        for(auto& l:loads) if(l.kind==Strong && weakHasStrong) return false;   // the others must not get extra strong boil
        if(P.boost){                                                   // what the bellows are for goes in first
            std::stable_partition(loads[0].p.begin(),loads[0].p.end(),[&](const Portion& p){ return needsStrong(p); });
            for(auto& p:loads[0].p) strongPortions+=needsStrong(p);
            if(P.lowerAt<strongPortions) return false;
        }
        if(P.platter) for(auto& l:loads) if(l.kind==Timed) l.plate=true;
        return !loads.empty();
    }

    Result tick(Table& t, uint64_t nowMs){
        uint64_t step = clock? std::min<uint64_t>(nowMs-clock,dry? 60000 : 250) : 0;    // a paused game does not count
        clock=nowMs; now+=step; float dt=step/1000.f;
        if(slotOf.empty()) for(int i=0;i<(int)ing.size();i++) slotOf.push_back(t.takeVerb(i));
        t.pot(recs); track(t); total+=dt;
        bool busy=t.busy();
        measure(t,busy);
        if(busy){ blockS=0; return Running; }
        acted=false; waiting=false;
        Result r=decide(t);
        if(r!=Running) return r;
        if(waiting && !acted && phase!=Pour) idle+=dt;
        if(acted || waiting) blockS=0; else { blockS+=dt; if(blockS>12.f){ error="stalled"; return Failed; } }
        if(phase==Weak || phase==StrongBoil){ boilS = acted? 0 : boilS+dt; if(boilS>W*TURN+S*TURN+60.f){ error="the pot does not boil"; return Failed; } }
        return Running;
    }
    // "ing 0: weak 30.1/30 s ..." for the log
    void report(char* out, size_t cap){
        size_t n=0; out[0]=0;
        for(size_t i=0;i<ing.size() && n+80<cap;i++){
            float w=acc((int)i,false), s=acc((int)i,true); char a[16]="-", b[16]="-";
            if(ing[i].w>=0) snprintf(a,sizeof a,"%d",ing[i].w*10);
            if(ing[i].s>=0) snprintf(b,sizeof b,"%d",ing[i].s*10);
            n+=(size_t)snprintf(out+n,cap-n,"%s#%d weak %.1f/%s s, strong %.1f/%s s",i?" | ":"",(int)i,w,a,s,b);
        }
    }
    float seconds() const { return total; }                             // since the start, and how much of it Henry stood waiting
    float idleSeconds() const { return idle; }
    // Switch to the way the rehearsals chose; only before anything but the base is in.
    void choose(const Policy& p){ Phase ph=phase; uint64_t c=clock,n=now; float s=total; bool dist=finishVerb==VDistill, mill=finishVerb==VMortar;
        std::vector<Ing> copy=ing; plan(copy,baseVerb-VPourBase,dist,mill,T,p); phase=ph; clock=c; now=n; total=s; }
    int  firstPortions() const { return loads.empty()? 0 : (int)loads[0].p.size(); }
    int  laterChains() const { int n=0; for(size_t i=1;i<loads.size();i++) for(auto& p:loads[i].p) n+=1+(p.mill? (int)p.units.size():0); return n; }
    int  laterLoads() const { return (int)loads.size()-1; }
    bool hasTimedGrind() const { for(auto& l:loads) if(l.kind==Timed) for(auto& p:l.p) if(p.mill) return true; return false; }
    bool pouring() const { return phase==Pour; }
    // The worst relative boil error, and the most boil a "0 turns" ingredient got.
    void errors(float& err,float& zero) const {
        err=zero=0;
        for(int i=0;i<(int)ing.size();i++) for(int k=0;k<2;k++){
            int n=k? ing[i].s : ing[i].w; float a=acc(i,k!=0);
            if(n>0) err=std::max(err,std::fabs(1-a/(n*TURN))); else if(n==0) zero=std::max(zero,a);
        }
    }
    const char* phaseName() const { static const char* n[]={"pour","load","weak boil","strong boil","lift","last ingredients","finish"}; return n[phase]; }

private:
    enum Phase { Pour, Loading, Weak, StrongBoil, Lift, Tail, Finish };
    enum Kind { First, Timed, Free, Strong, After };
    enum Loc { Shelf, Mortar, Plate, InPot };
    struct Portion { std::vector<int> units; bool mill=false; size_t placed=0; Loc loc=Shelf; };   // one raw handful, or one mortar batch
    struct Load { Kind kind; int w; std::vector<Portion> p; bool plate=false; };
    struct Chain { int load=-1, portion=-1; Act a=ATake, b=APotHerb; bool active=false; };             // two actions, hands empty before and after
    struct Entry { std::vector<int> units; std::vector<const void*> recs; };                       // one drop into the pot
    struct Meas { int act=-1; uint64_t t0=0; bool wasBusy=false, effect=false; float heat0=0; size_t n0=0; };

    std::vector<Ing> ing; std::vector<Load> loads; std::vector<Entry> entries; std::vector<const void*> seenRecs; std::vector<PotRec> recs;
    Timing* T=nullptr; Policy P; std::vector<int> slotOf; int headLeft=0, squeezes=0, strongPortions=0; bool dry=false, boosted=false; float idle=0,total=0; Chain hand; Meas meas; Phase phase=Pour;
    int W=0, S=0, baseVerb=0, finishVerb=0, pausedFor=-1;
    uint64_t clock=0, now=0, lastMove=0; float blockS=0, boilS=0; bool acted=false, waiting=false, mustFire=false;

    template<class Fn> void add(Kind k,int w,Fn want){
        Load l; l.kind=k; l.w=w; Portion m; m.mill=true;
        for(int i=0;i<(int)ing.size();i++) if(want(ing[i])) for(int q=0;q<ing[i].qty;q++){
            if(ing[i].milled) m.units.push_back(i); else { Portion r; r.units.push_back(i); l.p.push_back(r); }
        }
        if(!m.units.empty()) l.p.insert(l.p.begin(),m);                // the slow part first
        if(l.p.empty()) return;
        // Several things that must enter together, or something ground ahead of a moment that needs empty hands: use the plate.
        if(k==Timed) l.plate=l.p.size()>1;
        if(k==Strong || k==After) l.plate=l.p.size()>1 || l.p[0].mill;
        loads.push_back(l);
    }

    bool needsStrong(const Portion& p) const { for(int i:p.units) if(ing[i].s>0) return true; return false; }
    bool strongLast() const { return S>0 && !P.boost; }
    float turn() const { return TURN*(1-T->cut); }                      // the boil aimed at, per turn

    // ---- actions, and how long they take ----
    static float gap(uint64_t a,uint64_t b){ return (b-a)/1000.f; }
    bool act(Table& t,int verb,Act a){
        if(verb==VNone || !t.can(verb)) return false;
        meas=Meas(); meas.act=a; meas.t0=now; meas.heat0=t.heat(); meas.n0=recs.size();
        t.perform(verb); acted=true; return true;
    }
    static bool toPlate(Act a){ return a==APlateHerb || a==APlateMortar; }
    static bool toPot(Act a){ return a>=APotHerb && a<=APotMortar; }
    float latIn(Act a) const { return T->latPot[a-APotHerb]; }
    Act takeAct(int i) const { int k=i<(int)slotOf.size()? slotOf[i]-7 : i; return (Act)(ATake+(k<0||k>5? 0 : k)); }
    void measure(Table& t,bool busy){
        if(meas.act<0) return;
        if(dry){ meas.act=-1; return; }
        float e=gap(meas.t0,now);
        if(!meas.effect){
            if(toPot((Act)meas.act) && recs.size()>meas.n0){ T->latPot[meas.act-APotHerb]=e; meas.effect=true; }
            if(meas.act==ALift && t.moving()){ T->latLift=e; meas.effect=true; }
            if(meas.act==ALower && t.onFire() && !t.moving()){ T->latLand=e; meas.effect=true; }
            if(meas.act==ABellows && t.heat()>1.5f && t.heat()>meas.heat0+0.05f){ T->latBellows=e; meas.effect=true; }
        }
        if(busy) meas.wasBusy=true;
        else if(meas.wasBusy){ T->learn(meas.act,e); meas.act=-1; }
        else if(e>1.f) meas.act=-1;
    }
    bool movePot(Table& t){                                             // one swing per dispatch
        if(t.moving() || (lastMove && gap(lastMove,now)<1.5f)){ waiting=true; return true; }
        if(!act(t,VMovePot,t.onFire()? ALift : ALower)) return false;
        lastMove=now; return true;
    }

    // ---- the clock: boil seconds of each ingredient, averaged over its handfuls like the game does ----
    void track(Table&){
        for(auto& r:recs) if(!r.base && std::find(seenRecs.begin(),seenRecs.end(),r.id)==seenRecs.end()){
            seenRecs.push_back(r.id); if(!entries.empty()) entries.back().recs.push_back(r.id);
        }
    }
    float acc(int i,bool strong) const {
        float sum=0; int n=0;
        for(auto& e:entries){
            int k=(int)std::count(e.units.begin(),e.units.end(),i); if(!k) continue;
            float s=0; int m=0; for(auto* id:e.recs) for(auto& r:recs) if(r.id==id){ s+=strong? r.strong : r.weak; m++; }
            sum+=k*(m? s/m : 0.f); n+=k;
        }
        return n? sum/n : 0.f;
    }
    // Boil seconds still to go for what is in the pot: until the one furthest behind has its (shortened) time.
    // The others may run past theirs by as much as the shortening; beyond that, the smallest worst error.
    float left(bool strong) const {
        float lo=-1e9f, hi=1e9f; bool any=false;
        for(auto& e:entries) for(int i:e.units){
            int n=strong? ing[i].s : ing[i].w; if(n<=0) continue;
            float a=acc(i,strong); any=true; lo=std::max(lo,n*turn()-a); hi=std::min(hi,n*TURN*(1+T->cut)-a);
        }
        if(!any) return strong? S*turn() : 0.f;
        return lo<=hi? lo : (lo+hi)/2;
    }
    // How many seconds longer than planned the weak boil may last without spoiling what is in the pot.
    float slack() const {
        float m=1e9f; for(auto& e:entries) for(int i:e.units) if(ing[i].w>0) m=std::min(m,ing[i].w*TURN*(1+T->cut)-acc(i,false));
        return m>1e8f? 0.f : std::max(0.f,P.over*(m-left(false)))+(dry? 0.f : 0.4f);    // the real brew may be a little later than the rehearsal
    }

    // ---- preparing ----
    bool done(const Load& l) const { for(auto& p:l.p) if(p.loc!=InPot) return false; return true; }
    bool anyOnPlate(const Load& l) const { for(auto& p:l.p) if(p.loc==Plate) return true; return false; }
    bool allOnPlate(const Load& l) const { for(auto& p:l.p) if(p.loc!=Plate) return false; return true; }
    bool usePlate(const Load& l) const { return l.plate && !T->noPlate; }
    bool plateFree(int li) const { for(int i=0;i<(int)loads.size();i++) if(i!=li && anyOnPlate(loads[i])) return false; return true; }
    bool mortarFree(int li,int pi) const {
        for(int i=0;i<(int)loads.size();i++) for(int j=0;j<(int)loads[i].p.size();j++)
            if((i!=li||j!=pi) && loads[i].p[j].loc==Mortar) return false;
        return true;
    }
    float portionTime(const Load& l,const Portion& p) const {          // to the plate, or into the hand
        if(p.loc==Plate || p.loc==InPot) return 0;
        float t=usePlate(l)? T->dur[p.mill? APlateMortar : APlateHerb] : 0;
        if(!p.mill) return t+T->dur[takeAct(p.units[0])];
        for(size_t k=p.placed;k<p.units.size();k++) t+=T->dur[takeAct(p.units[k])]+T->dur[AMortar];
        return t+T->dur[AGrind];
    }
    Act dropAct(const Load& l) const { return usePlate(l)? APotPlate : l.p[0].mill? APotMortar : APotHerb; }
    float prepTime(const Load& l) const {                               // until everything of the load is ready to drop
        float t=0; for(auto& p:l.p) t+=portionTime(l,p);
        if(!usePlate(l) && l.p.size()>1) for(auto& p:l.p) if(p.loc!=InPot) t+=T->dur[p.mill? APotMortar : APotHerb];
        return usePlate(l) && !done(l)? t+T->dur[ATakePlate] : t;
    }
    static float pad(float t){ return t*1.02f+0.1f; }
    float chainTime(const Chain& c) const { return T->dur[c.a]+T->dur[c.b]; }
    // Next pair of actions for a load.  drop = into the pot as soon as it is in hand; otherwise the plate if the load uses it.
    bool next(int li,bool drop,Chain& c) const {
        const Load& l=loads[li]; bool plate=usePlate(l) && !drop;
        for(int j=0;j<(int)l.p.size();j++){
            const Portion& p=l.p[j]; if(p.loc==Plate || p.loc==InPot) continue;
            c=Chain(); c.load=li; c.portion=j;
            if(p.mill && p.placed<p.units.size()){ if(!mortarFree(li,j)) continue; c.a=takeAct(p.units[p.placed]); c.b=AMortar; return true; }
            if(plate && !plateFree(li)) continue;
            c.a=p.mill? AGrind : takeAct(p.units[0]); c.b=plate? (p.mill? APlateMortar : APlateHerb) : (p.mill? APotMortar : APotHerb); return true;
        }
        if(anyOnPlate(l)){ c=Chain(); c.load=li; c.portion=-1; c.a=ATakePlate; c.b=APotPlate; return true; }
        return false;
    }
    bool start(Table& t,const Chain& c){
        const Portion* p = c.portion>=0? &loads[c.load].p[c.portion] : nullptr;
        int v = c.a<AMortar? t.takeVerb(p->units[p->mill? p->placed : 0]) : c.a==AGrind? (int)VMortar : (int)VBowl;
        if(!act(t,v,c.a)) return false;
        hand=c; hand.active=true; return true;
    }
    // Second half of the pair.  Hands are full until it is done.
    void put(Table& t){
        Load& l=loads[hand.load]; Portion* p=hand.portion>=0? &l.p[hand.portion] : nullptr;
        if(hand.b==AMortar){ if(act(t,VMortar,AMortar)){ p->placed++; p->loc=Mortar; hand.active=false; } return; }
        if(toPlate(hand.b)){
            if(act(t,VBowl,hand.b)){ p->loc=Plate; hand.active=false; return; }
            if(blockS<1.5f) return;                                    // refused: put it back and go on without the plate
            T->noPlate=true; t.log("the plate cannot be used here - brewing without it");
            int st=t.state();
            if(st!=ST_IDLE && act(t,st,ATake)){ if(!p->mill) p->loc=Shelf; meas.act=-1; hand.active=false; }
            else hand.b=p->mill? APotMortar : APotHerb;
            return;
        }
        if(l.kind==Timed && phase==Weak && pausedFor<0 && left(false) > l.w*turn()+latIn(hand.b)){ waiting=true; return; }   // not yet
        if(!act(t,VPot,hand.b)) return;
        Entry e;
        if(p){ e.units=p->units; p->loc=InPot; }
        else for(auto& q:l.p) if(q.loc==Plate){ e.units.insert(e.units.end(),q.units.begin(),q.units.end()); q.loc=InPot; }
        entries.push_back(e); hand.active=false;
    }

    // ---- before the clock runs ----
    // Can a herb be dropped into the strong boil and the bellows worked again before the heat is gone?
    bool strongDrop(const Load& l) const {
        return T->dur[usePlate(l)? ATakePlate : takeAct(l.p[0].units[0])]+T->dur[dropAct(l)]+T->latBellows <= CHARGE-(T->dur[ABellows]-T->latBellows);
    }
    int firstIn() const { int n=0; for(auto& p:loads[0].p) n+=p.loc==InPot; return n; }
    // The next preparation worth a head start.  Only what can wait: in the mortar, on the plate, or in the pot if its boil time is free.
    bool headStart(Chain& c){
        bool firstMill=false; for(auto& p:loads[0].p) if(p.mill && p.loc!=InPot) firstMill=true;
        int n=(int)loads.size();
        for(int k=1;k<n;k++){
            int i=P.lastFirst? n-k : k; Load& l=loads[i]; if(done(l)) continue;
            if(l.kind==Free){ if(next(i,true,c) && !(firstMill && c.b==AMortar)) return true; continue; }
            Chain q; if(!next(i,false,q) || q.a==ATakePlate) continue;
            if(q.b==AMortar){ if(firstMill) continue; c=q; return true; }
            if(toPot(q.b)){ if(!l.p[q.portion].mill || T->noPlate || !plateFree(i)) continue; l.plate=true; if(!next(i,false,q)) continue; }
            c=q; return true;
        }
        return false;
    }

    // ---- the decision, once per frame while no action plays ----
    Result decide(Table& t){
        if(phase!=Pour && phase!=Finish && hand.active){ put(t); return Running; }
        switch(phase){
        case Pour:
            if(act(t,baseVerb,APotHerb)){ meas.act=-1; phase=Loading; }
            return Running;
        case Loading: {
            if(!hasBase()){ return Running; }
            Chain c; int in=firstIn(); bool boil=W>0 || S>0;
            if(boil && in>=P.lowerAt && P.lowerAt==0 && !t.onFire() && !mustFire){ if(!movePot(t) && blockS>1.5f) mustFire=true; return Running; }   // refused: load first
            if(in>=P.lowerAt && headLeft>0){ if(headStart(c)){ if(start(t,c)) headLeft--; return Running; } headLeft=0; }
            if(!done(loads[0])){
                if(boil && in>=P.lowerAt && !t.onFire() && !mustFire){ if(!movePot(t) && blockS>1.5f) mustFire=true; return Running; }
                if(P.boost && t.onFire() && !boosted && boost(t)) return Running;
                if(next(0,true,c)) start(t,c); else clearMortar(t);
                return Running;
            }
            if(W<=0 && S<=0){ phase=Tail; waiting=true; return Running; }
            if(!t.onFire()){ movePot(t); return Running; }
            phase = W>0? Weak : StrongBoil; waiting=true; return Running; }
        case Weak: return weak(t);
        case StrongBoil: return strong(t);
        case Lift:
            if(t.onFire()){ movePot(t); return Running; }
            if(t.moving()){ waiting=true; return Running; }
            phase=Tail; waiting=true; return Running;
        case Tail:
            for(int i=0;i<(int)loads.size();i++) if(!done(loads[i])){ Chain c; if(next(i,true,c)) start(t,c); else clearMortar(t); return Running; }
            phase=Finish; waiting=true; return Running;
        case Finish:
            if(finishVerb!=VMortar && t.state()==ST_IDLE){ act(t,VTakePot,ALift); meas.act=-1; return Running; }
            if(act(t,finishVerb,APotHerb)){ meas.act=-1; return Done; }
            return Running;
        }
        return Running;
    }
    bool hasBase() const { for(auto& r:recs) if(r.base) return true; return false; }

    // The next load needs the mortar but another one's herbs are in it: finish those onto the plate (or into the pot).
    bool clearMortar(Table& t){
        for(int i=0;i<(int)loads.size();i++) for(auto& p:loads[i].p) if(p.loc==Mortar){
            if(i>0 && loads[i].kind!=Free && !T->noPlate && plateFree(i)) loads[i].plate=true;
            Chain c; if(next(i,false,c) && c.a!=ATakePlate) return start(t,c);
        }
        return false;
    }
    // Prepare something for later if it is finished within `room` seconds.  before = the load that needs the mortar next (-1 = none).
    bool filler(Table& t,int from,float room,int before){
        for(int i=from;i<(int)loads.size();i++){
            Load& l=loads[i]; if(done(l) || !usePlate(l)) continue;
            Chain c; if(!next(i,false,c) || c.a==ATakePlate) continue;
            float need=chainTime(c); bool timed=l.kind==Timed;         // a later load must not take the plate before this one
            if(before>=0){                                              // must be clear of the plate and mortar the next load needs
                if(usePlate(loads[before])) return false;
                if(c.b==AMortar || c.a==AGrind){
                    bool wants=false; for(auto& p:loads[before].p) wants|=p.mill && p.loc!=InPot;
                    if(wants) need=portionTime(l,l.p[c.portion]);
                }
            }
            if(pad(need)<=room) return start(t,c);
            if(timed) return false;
        }
        return false;
    }

    Result weak(Table& t){
        if(!entries.empty() && entries.back().recs.empty() ){ return Running; }    // the drop has not arrived (12 s limit)
        int li=-1; for(int i=1;i<(int)loads.size() && li<0;i++) if((loads[i].kind==Timed||loads[i].kind==Free) && !done(loads[i])) li=i;
        Chain c;
        if(pausedFor>=0){                                               // pot lifted because something was late
            if(!done(loads[pausedFor])){
                if(t.onFire()){ movePot(t); return Running; }
                if(t.moving()){ waiting=true; return Running; }
                if(next(pausedFor,true,c)) start(t,c); else clearMortar(t);
                return Running;
            }
            if(loads[pausedFor].kind==Strong){ phase=StrongBoil; pausedFor=-1; waiting=true; return Running; }
            if(!t.onFire()){ movePot(t); return Running; }
            pausedFor=-1;
        }
        if(!t.onFire()){ movePot(t); return Running; }
        if(P.boost && !boosted && boost(t)) return Running;
        float r=left(false);
        if(li>=0){
            Load& l=loads[li]; bool timed=l.kind==Timed;
            float prep=prepTime(l), due = timed? l.w*turn()+latIn(dropAct(l)) : (strongLast()? T->latBellows : T->latLift)+T->dur[dropAct(l)];
            float room=r+notYet(t)-due;                                           // seconds until it has to go in
            if(timed && T->noPlate && l.p.size()>1){                    // cannot go in together: stop the clock for it
                if(r<=l.w*turn()+T->latLift) return pause(t,li);
                waiting=true; return Running;
            }
            if(prep-room > std::max(0.2f,slack())){                     // cannot be ready in time
                if(!timed) return pause(t,li);
                if(next(li,false,c) && !toPot(c.b) && pad(chainTime(c))<=room){ start(t,c); return Running; }
                if(r<=l.w*turn()+T->latLift) return pause(t,li);        // it is due: stop the clock while the rest is done
                waiting=true; return Running;
            }
            if(timed && room>pad(prep) && filler(t,li+1,room-pad(prep),li)) return Running;
            if(next(li,!timed,c)) start(t,c); else clearMortar(t);
            return Running;
        }
        // Everything for the weak boil is in.
        int si=-1; for(int i=0;i<(int)loads.size();i++) if(loads[i].kind==Strong) si=i;
        bool ready = si<0 || (loads[si].p.size()==1 && !loads[si].p[0].mill) || (usePlate(loads[si]) && allOnPlate(loads[si]));
        bool offFire = si>=0 && (!ready || !strongDrop(loads[si]));     // add it with the pot lifted, then straight to the strong boil
        float lead = strongLast() && !offFire? T->latBellows : T->latLift;
        if(r<=lead){
            if(!strongLast()){ phase=Lift; movePot(t); return Running; }
            if(offFire) return pause(t,si);
            if(act(t,VBellows,ABellows)) phase=StrongBoil;
            return Running;
        }
        if(!filler(t,1,r+notYet(t)-lead+slack(),-1)) waiting=true;
        return Running;
    }
    // Seconds until the weak boil starts (heating up, or a strong boil dying down).
    float notYet(Table& t) const { float x=t.heat(); return x<1? 3*(1-x) : (x-1)*CHARGE; }
    // Strong boil first.  The heat of the last squeeze runs out just when the strong boil is long enough.
    bool boost(Table& t){                                               // false = Henry is free for something else
        float need=left(true), charge=std::max(0.f,(t.heat()-1)*CHARGE);
        if(squeezes && charge>=need-0.1f){ boosted=true; return false; }
        if(!squeezes || need-T->latBellows<=CHARGE+0.05f || charge<=T->latBellows+0.5f){ if(act(t,VBellows,ABellows)) squeezes++; return true; }
        waiting=true; return true;
    }
    Result pause(Table& t,int li){ if(movePot(t)) pausedFor=li; return Running; }

    Result strong(Table& t){
        if(!entries.empty() && entries.back().recs.empty()) return Running;
        if(!t.onFire()){ movePot(t); return Running; }
        float charge=std::max(0.f,(t.heat()-1.f)*CHARGE), again=std::max(T->latBellows+0.7f,T->dur[ABellows]+T->latLift+0.2f);
        for(int i=0;i<(int)loads.size();i++) if(loads[i].kind==Strong && !done(loads[i])){          // drop it into the strong boil
            Chain c; if(!next(i,true,c)) return Running;
            if(charge < pad(T->dur[c.a])+latIn(c.b)+0.3f){ act(t,VBellows,ABellows); return Running; }
            start(t,c); return Running;
        }
        float r=left(true);
        if(r<=T->latLift){ phase=Lift; movePot(t); return Running; }
        bool more=charge<r;                                             // another squeeze is needed before the end
        if(more && charge<=again){ act(t,VBellows,ABellows); return Running; }
        float room=r-T->latLift; if(more) room=std::min(room,charge-again);
        if(!filler(t,1,room,-1)) waiting=true;
        return Running;
    }
};

// The alchemy table as the rehearsal sees it: the game's boiling rules and the measured action lengths.
struct Model : Table {
    struct Rec { int ing; bool milled; float weak, strong; };
    const Timing* T=nullptr; std::vector<int> stock, slot; std::vector<Rec> store; std::vector<int> potV, mortar, plate, held;
    int st=ST_IDLE; bool fire=false, mov=false, done=false; float X=0.01f, clock=0;
    int what=0, verb=0; float at=0, len=0, fx=0; bool on=false, fired=false;
    enum { None, Take, Grind, TakeP, Move, Squeeze, TakeK, Base, ToPot, ToMortar, ToPlate, End };
    void init(const std::vector<Ing>& ings,const std::vector<int>& slots,const Timing* t){ T=t; slot=slots; store.reserve(32); for(auto& i:ings) stock.push_back(i.qty); }
    int meaning(int v) const {
        if(st==ST_IDLE){
            for(size_t i=0;i<slot.size();i++) if(slot[i]==v) return stock[i]>0? Take : None;
            if(v==VMortar) return mortar.empty()? (potV.size()>1? End : None) : Grind;
            if(v==VBowl) return plate.empty()? None : TakeP;
            if(v==VMovePot) return Move;
            if(v==VBellows) return Squeeze;
            if(v==VTakePot) return potV.size()>1 && !fire? TakeK : None;
            return v>=VPourBase && v<VPourBase+4 && potV.empty()? Base : None;
        }
        if(st==ST_HOLDPOT) return v==VPot || v==VDistill? End : None;
        if(v==VPot) return ToPot;
        if(st>=7 && v==VMortar) return ToMortar;
        return v==VBowl && st!=0 && !T->noPlate? ToPlate : None;
    }
    bool can(int v) override { return !on && meaning(v)!=None; }
    void perform(int v) override {
        what=meaning(v); verb=v; on=true; fired=false; at=0; const float* d=T->dur;
        switch(what){
        case Take: len=d[v>=7&&v<13? v-7 : 0]; fx=len*.5f; break;   case Grind: len=d[AGrind]; fx=len*.7f; break;
        case TakeP: len=d[ATakePlate]; fx=len*.5f; break;            case Move: len=d[fire? ALift : ALower]; fx=fire? T->latLift : 0.3f; break;
        case Squeeze: len=d[ABellows]; fx=T->latBellows; break;      case TakeK: len=3.3f; fx=1; break;   case Base: len=6.4f; fx=4; break;
        case ToPot: { int k=st==0? 1 : st==2? 2 : 0; len=d[APotHerb+k]; fx=T->latPot[k]; break; }
        case ToMortar: len=d[AMortar]; fx=len*.5f; break;            case ToPlate: len=d[st==2? APlateMortar : APlateHerb]; fx=len*.4f; break;
        default: len=fx=0; done=true;
        }
    }
    void effect(){
        switch(what){
        case Take: for(size_t i=0;i<slot.size();i++) if(slot[i]==verb){ stock[i]--; store.push_back({(int)i,false,0,0}); held.assign(1,(int)store.size()-1); break; } st=verb; break;
        case Grind: held=mortar; mortar.clear(); st=2; break;       case TakeP: held=plate; plate.clear(); st=0; break;
        case Move: mov=true; break;                                  case Squeeze: if(fire && !mov) X=2; break;
        case TakeK: st=ST_HOLDPOT; break;                            case Base: store.push_back({-1,false,0,0}); potV.push_back((int)store.size()-1); break;
        case ToPot: case ToMortar: case ToPlate: { auto& v=what==ToPot? potV : what==ToMortar? mortar : plate; v.insert(v.end(),held.begin(),held.end()); held.clear(); st=ST_IDLE; break; }
        default: break;
        }
    }
    void step(float dt){
        clock+=dt;
        if(on){
            at+=dt; if(!fired && at>=fx){ fired=true; effect(); }
            if(what==Move && mov && at>=(fire? len*.85f : T->latLand)){ mov=false; fire=!fire; }
            if(at>=len) on=false;
        }
        if(fire && !mov && !potV.empty()){
            X = X<1? std::min(1.f,X+dt/3) : std::max(1.f,X-dt/CHARGE);
            for(int i:potV){ if(X>1) store[i].strong+=dt; else if(X>=1) store[i].weak+=dt; }
        } else X=std::max(0.01f,X-dt/3);
    }
    int state() override { return st; }   bool busy() override { return on; }   bool onFire() override { return fire; }   bool moving() override { return mov; }
    float heat() override { return X; }   int takeVerb(int i) override { return slot[i]; }   void log(const char*) override {}
    void pot(std::vector<PotRec>& o) override { o.clear(); for(int i:potV) o.push_back({&store[i],store[i].weak,store[i].strong,store[i].ing<0}); }
};

// What alchemy.cpp uses: rehearses the recipe a few ways per frame while Henry pours the base, then brews it the best way.
class AutoBrewer {
public:
    bool plan(const std::vector<Ing>& ings, int base, bool distill, bool resultMilled, Timing* timing){
        ing=ings; bs=base; di=distill; rm=resultMilled; T=timing; tries.clear(); at=0; best=Policy(); bestScore=1e9f; bestTime=bestErr=0; chosen=false; slots.clear();
        if(!live.plan(ings,base,distill,resultMilled,timing)) return false;
        int heads=std::min(live.laterChains(),6);
        for(int bo=0;bo<2;bo++) for(int over=0;over<3;over++) for(int pl=0;pl<=(live.hasTimedGrind()? 1:0);pl++) for(int lf=0;lf<=(live.laterLoads()>1? 1:0);lf++)
            for(int lo=0;lo<=live.firstPortions()+bo;lo++) for(int h=lf;h<=heads;h++){
                Policy p; p.lowerAt=lo; p.head=h; p.lastFirst=lf!=0; p.platter=pl!=0; p.over=over*.5f; p.boost=bo!=0;
                Brewer b; if(bo && !b.plan(ing,base,distill,resultMilled,T,p,true)) continue;
                tries.push_back(p);
            }
        return true;
    }
    Brewer::Result tick(Table& t,uint64_t nowMs,int perFrame=3){
        if(slots.empty()) for(int i=0;i<(int)ing.size();i++){ int v=t.takeVerb(i); slots.push_back(v==VNone? 7+i : v); }
        if(!chosen && !live.pouring()){                                 // the pour takes about 6 s: plenty
            for(int k=0;k<perFrame && at<tries.size();k++) rehearse(tries[at++]);
            if(at>=tries.size()){ chosen=true; live.choose(best); }
            else if(!t.busy()) return Brewer::Running;
        }
        return live.tick(t,nowMs);
    }
    void report(char* out,size_t cap){ live.report(out,cap); }
    void describe(char* out,size_t cap) const {
        snprintf(out,cap,"plan: %d before the pot goes down, %d prepared early%s%s%s; %.1f s and %.1f%% boil error expected (%d ways tried)",
            best.lowerAt,best.head,best.lastFirst?" (last herb first)":"",best.platter?", via the plate":"",best.boost?", strong boil first":"",bestTime,bestErr*100,(int)tries.size());
    }
    bool planned() const { return chosen; }
    float seconds() const { return live.seconds(); }
    float idleSeconds() const { return live.idleSeconds(); }
    const char* phaseName() const { return live.phaseName(); }
    const char* error() const { return live.error; }
    const Policy& policy() const { return best; }

private:
    void rehearse(const Policy& p){
        Timing tm=*T; Model m; m.init(ing,slots,&tm); Brewer b;
        if(!b.plan(ing,bs,di,rm,&tm,p,true)) return;
        Brewer::Result r=Brewer::Running; const float DT=0.02f;
        for(int n=0; r==Brewer::Running && m.clock<bestTime*(bestScore<1e8f? 1:0)+(bestScore<1e8f? 1.f:300.f); n++){
            if(m.on){ while(m.on) m.step(DT); }
            r=b.tick(m,1000+(uint64_t)(m.clock*1000+.5f)); if(r==Brewer::Running) m.step(DT);
        }
        if(r!=Brewer::Done || tm.noPlate!=T->noPlate) return;
        float err,zero; b.errors(err,zero);
        float worst=T->cut+MAXERR, score=m.clock+10*std::max(0.f,err-T->cut)+(err>worst? 1000*err : 0)+(zero>0.3f? 100*zero : 0);
        if(score<bestScore-0.05f){ bestScore=score; best=p; bestTime=m.clock; bestErr=err; }
    }
    static constexpr float MAXERR=0.02f;                               // boil error accepted on top of Timing::cut
    Brewer live; Timing* T=nullptr; std::vector<Ing> ing; std::vector<int> slots; int bs=0; bool di=false, rm=false, chosen=false;
    std::vector<Policy> tries; size_t at=0; Policy best; float bestScore=1e9f, bestTime=0, bestErr=0;
};

}  // namespace brew
