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
//   * every action is timed as it plays, so the lead times fit the real animations after a brew or two.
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

// Action durations and the delay from starting an action to its effect, in seconds.  The defaults are
// deliberately long; each one is replaced by what is measured in game.
enum Act { ATake, AMortar, AGrind, ABowl, APot, ATakeBowl, AMove, ABellows, ACount };
struct Timing {
    float dur[ACount] = { 2.0f, 1.8f, 5.0f, 2.0f, 2.2f, 1.7f, 2.0f, 2.0f };
    float latPot=1.0f, latLift=0.5f, latBellows=1.5f;
    bool  seen[ACount] = {};
    bool  noPlate=false;                    // the plate refused something: do without it
    void learn(int a, float t){
        if(t<0.05f || t>20.f) return;
        dur[a] = seen[a]? std::max(t, 0.7f*dur[a]+0.3f*t) : t; seen[a]=true;
    }
};

class Brewer {
public:
    enum Result { Running, Done, Failed };
    const char* error = "";

    // false = the recipe has a boil order this scheduler cannot do.
    bool plan(const std::vector<Ing>& ings, int base, bool distill, bool resultMilled, Timing* timing){
        ing=ings; T=timing; baseVerb=VPourBase+base; finishVerb = resultMilled? VMortar : distill? VDistill : VPot;
        loads.clear(); entries.clear(); seenRecs.clear(); hand=Chain(); phase=Pour; pausedFor=-1; meas=Meas(); boilS=blockS=0; clock=0; now=1000; lastMove=0; mustFire=false;
        if(distill && resultMilled) return false;
        W=0; S=0; bool weakHasStrong=false;
        for(auto& i:ing){ W=std::max(W,i.w); S=std::max(S,i.s); }
        for(auto& i:ing){
            if(i.s>0 && i.s!=S) return false;                          // only one strong boil, at the end
            if(i.w>0 && i.s==0 && S>0) return false;
            if(i.w!=0 && i.s>0) weakHasStrong=true;
        }
        add(First, W, [&](const Ing& i){ return W>0? i.w==W : (i.w<0 || i.s>0); });
        for(int w=W-1;w>0;w--) add(Timed, w, [&](const Ing& i){ return i.w==w; });
        if(W>0) add(Free, 0, [&](const Ing& i){ return i.w<0; });
        if(W>0) add(Strong, 0, [&](const Ing& i){ return i.w==0 && i.s>0; });
        add(After, 0, [&](const Ing& i){ return i.w==0 && i.s<=0; });
        for(auto& l:loads) if(l.kind==Strong && weakHasStrong) return false;   // the others must not get extra strong boil
        return !loads.empty();
    }

    Result tick(Table& t, uint64_t nowMs){
        uint64_t step = clock? std::min<uint64_t>(nowMs-clock,250) : 0;    // a paused game does not count
        clock=nowMs; now+=step; float dt=step/1000.f;
        t.pot(recs); track(t);
        bool busy=t.busy();
        measure(t,busy);
        if(busy){ blockS=0; return Running; }
        acted=false; waiting=false;
        Result r=decide(t);
        if(r!=Running) return r;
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
    const char* phaseName() const { static const char* n[]={"pour","load","weak boil","strong boil","lift","last ingredients","finish"}; return n[phase]; }

private:
    enum Phase { Pour, Loading, Weak, StrongBoil, Lift, Tail, Finish };
    enum Kind { First, Timed, Free, Strong, After };
    enum Loc { Shelf, Mortar, Plate, InPot };
    struct Portion { std::vector<int> units; bool mill=false; size_t placed=0; Loc loc=Shelf; };   // one raw handful, or one mortar batch
    struct Load { Kind kind; int w; std::vector<Portion> p; bool plate=false; };
    struct Chain { int load=-1, portion=-1; Act a=ATake, b=APot; bool active=false; };             // two actions, hands empty before and after
    struct Entry { std::vector<int> units; std::vector<const void*> recs; };                       // one drop into the pot
    struct Meas { int act=-1; uint64_t t0=0; bool wasBusy=false, effect=false; float heat0=0; size_t n0=0; };

    std::vector<Ing> ing; std::vector<Load> loads; std::vector<Entry> entries; std::vector<const void*> seenRecs; std::vector<PotRec> recs;
    Timing* T=nullptr; Chain hand; Meas meas; Phase phase=Pour;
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

    // ---- actions, and how long they take ----
    static float gap(uint64_t a,uint64_t b){ return (b-a)/1000.f; }
    bool act(Table& t,int verb,Act a){
        if(verb==VNone || !t.can(verb)) return false;
        meas=Meas(); meas.act=a; meas.t0=now; meas.heat0=t.heat(); meas.n0=recs.size();
        t.perform(verb); acted=true; return true;
    }
    void measure(Table& t,bool busy){
        if(meas.act<0) return;
        float e=gap(meas.t0,now);
        if(!meas.effect){
            if(meas.act==APot && recs.size()>meas.n0){ T->latPot=e; meas.effect=true; }
            if(meas.act==AMove && t.moving()){ if(phase==Lift || pausedFor>=0) T->latLift=e; meas.effect=true; }
            if(meas.act==ABellows && t.heat()>1.5f && t.heat()>meas.heat0+0.05f){ T->latBellows=e; meas.effect=true; }
        }
        if(busy) meas.wasBusy=true;
        else if(meas.wasBusy){ T->learn(meas.act,e); meas.act=-1; }
        else if(e>1.f) meas.act=-1;
    }
    bool movePot(Table& t){                                             // one swing per dispatch
        if(t.moving() || (lastMove && gap(lastMove,now)<1.5f)){ waiting=true; return true; }
        if(!act(t,VMovePot,AMove)) return false;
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
    // Boil seconds still to go for what is in the pot: the moment with the smallest worst relative error.
    float left(bool strong) const {
        std::vector<std::pair<float,float>> v;                          // (seconds left, target)
        for(auto& e:entries) for(int i:e.units){ int n=strong? ing[i].s : ing[i].w; if(n>0) v.push_back({n*TURN-acc(i,strong),n*TURN}); }
        if(v.empty()) return strong? S*TURN : 0.f;
        float best=v[0].first, bestErr=1e9f;
        for(auto& a:v) for(auto& b:v){
            float x=(a.first*b.second+b.first*a.second)/(a.second+b.second), err=0;
            for(auto& c:v) err=std::max(err,std::fabs(x-c.first)/c.second);
            if(err<bestErr-1e-6f){ bestErr=err; best=x; }
        }
        return best;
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
        float t=usePlate(l)? T->dur[ABowl] : 0;
        return p.mill? t+(p.units.size()-p.placed)*(T->dur[ATake]+T->dur[AMortar])+T->dur[AGrind] : t+T->dur[ATake];
    }
    float prepTime(const Load& l) const {                               // until everything of the load is ready to drop
        float t=0; for(auto& p:l.p) t+=portionTime(l,p);
        if(!usePlate(l) && l.p.size()>1) for(auto& p:l.p) if(p.loc!=InPot) t+=T->dur[APot];
        return usePlate(l) && !done(l)? t+T->dur[ATakeBowl] : t;
    }
    static float pad(float t){ return t*1.1f+0.3f; }
    float chainTime(const Chain& c) const { return T->dur[c.a]+T->dur[c.b]; }
    // Next pair of actions for a load.  toPot = drop it as soon as it is in hand; otherwise the plate if the load uses it.
    bool next(int li,bool toPot,Chain& c) const {
        const Load& l=loads[li]; bool plate=usePlate(l) && !toPot;
        for(int j=0;j<(int)l.p.size();j++){
            const Portion& p=l.p[j]; if(p.loc==Plate || p.loc==InPot) continue;
            c=Chain(); c.load=li; c.portion=j;
            if(p.mill && p.placed<p.units.size()){ if(!mortarFree(li,j)) continue; c.a=ATake; c.b=AMortar; return true; }
            if(plate && !plateFree(li)) continue;
            c.a=p.mill? AGrind : ATake; c.b=plate? ABowl : APot; return true;
        }
        if(anyOnPlate(l)){ c=Chain(); c.load=li; c.portion=-1; c.a=ATakeBowl; c.b=APot; return true; }
        return false;
    }
    bool start(Table& t,const Chain& c){
        const Portion* p = c.portion>=0? &loads[c.load].p[c.portion] : nullptr;
        int v = c.a==ATake? t.takeVerb(p->units[p->mill? p->placed : 0]) : c.a==AGrind? (int)VMortar : (int)VBowl;
        if(!act(t,v,c.a)) return false;
        hand=c; hand.active=true; return true;
    }
    // Second half of the pair.  Hands are full until it is done.
    void put(Table& t){
        Load& l=loads[hand.load]; Portion* p=hand.portion>=0? &l.p[hand.portion] : nullptr;
        if(hand.b==AMortar){ if(act(t,VMortar,AMortar)){ p->placed++; p->loc=Mortar; hand.active=false; } return; }
        if(hand.b==ABowl){
            if(act(t,VBowl,ABowl)){ p->loc=Plate; hand.active=false; return; }
            if(blockS<1.5f) return;                                    // refused: put it back and go on without the plate
            T->noPlate=true; t.log("the plate cannot be used here - brewing without it");
            int st=t.state();
            if(st!=ST_IDLE && act(t,st,ATake)){ if(!p->mill) p->loc=Shelf; meas.act=-1; hand.active=false; }
            else hand.b=APot;
            return;
        }
        if(l.kind==Timed && phase==Weak && pausedFor<0 && left(false) > l.w*TURN+T->latPot){ waiting=true; return; }   // not yet
        if(!act(t,VPot,APot)) return;
        Entry e;
        if(p){ e.units=p->units; p->loc=InPot; }
        else for(auto& q:l.p) if(q.loc==Plate){ e.units.insert(e.units.end(),q.units.begin(),q.units.end()); q.loc=InPot; }
        entries.push_back(e); hand.active=false;
    }

    // ---- before the clock runs ----
    // One drop, or handfuls of one herb (the game averages those): heat the base while they are fetched.
    bool preheat() const {
        if(W<=0) return false; if(loads[0].p.size()==1) return true;
        for(auto& p:loads[0].p) if(p.mill || p.units[0]!=loads[0].p[0].units[0]) return false;
        return true;
    }
    // Can a herb be dropped into the strong boil and the bellows worked again before the heat is gone?
    bool strongDrop(const Load& l) const {
        return T->dur[usePlate(l)? ATakeBowl : ATake]+T->dur[APot]+T->latBellows <= CHARGE-(T->dur[ABellows]-T->latBellows);
    }
    // Anything that would not be ready in time if it were only started once the pot boils?
    bool headStart(Chain& c){
        if(W<=0) return false;
        float t=T->dur[APot]; bool late=false;
        for(auto& l:loads) if((l.kind==Timed||l.kind==Free) && !done(l)){
            t+=pad(prepTime(l)); float avail=(W-l.w)*TURN-T->latPot;
            if(t>avail) late=true;
            t=std::max(t,avail)*(l.kind==Timed) + t*(l.kind!=Timed) + T->dur[APot];
        }
        if(!late) return false;
        bool firstMill=false; for(auto& p:loads[0].p) if(p.mill && p.loc!=InPot) firstMill=true;
        for(int i=1;i<(int)loads.size();i++){
            Load& l=loads[i]; if(l.kind!=Timed && l.kind!=Free) break;
            if(l.kind==Free){ if(next(i,true,c) && !(firstMill && c.b==AMortar)) return true; continue; }
            if(allOnPlate(l)) continue;
            Chain k; if(!next(i,false,k) || k.a==ATakeBowl) continue;
            if(k.b==AMortar && firstMill && !(T->noPlate) && plateFree(i)) l.plate=true;      // must be out of the mortar again
            else if(k.b==AMortar && firstMill) continue;
            if(k.b==APot){ if(T->noPlate || !plateFree(i)) continue; l.plate=true; if(!next(i,false,k)) continue; }
            c=k; return true;
        }
        return false;
    }

    // ---- the decision, once per frame while no action plays ----
    Result decide(Table& t){
        if(phase!=Pour && phase!=Finish && hand.active){ put(t); return Running; }
        switch(phase){
        case Pour:
            if(act(t,baseVerb,APot)){ meas.act=-1; phase=Loading; }
            return Running;
        case Loading: {
            if(!hasBase()){ return Running; }
            if(preheat() && !t.onFire() && !mustFire){ if(!movePot(t) && blockS>1.5f) mustFire=true; return Running; }   // refused: load first
            Chain c;
            if(!done(loads[0])){
                bool swap=loads[0].p[0].mill && loads[0].p[0].loc==Mortar;       // finish what is in the mortar first
                if(!swap && headStart(c)){ start(t,c); return Running; }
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
            if(finishVerb!=VMortar && t.state()==ST_IDLE){ act(t,VTakePot,ATake); meas.act=-1; return Running; }
            if(act(t,finishVerb,APot)){ meas.act=-1; return Done; }
            return Running;
        }
        return Running;
    }
    bool hasBase() const { for(auto& r:recs) if(r.base) return true; return false; }

    // The next load needs the mortar but another one's herbs are in it: finish those onto the plate (or into the pot).
    bool clearMortar(Table& t){
        for(int i=0;i<(int)loads.size();i++) for(auto& p:loads[i].p) if(p.loc==Mortar){
            Chain c; if(next(i,false,c) && c.a!=ATakeBowl) return start(t,c);
        }
        return false;
    }
    // Prepare something for later if it is finished within `room` seconds.  before = the load that needs the mortar next (-1 = none).
    bool filler(Table& t,int from,float room,int before){
        for(int i=from;i<(int)loads.size();i++){
            Load& l=loads[i]; if(done(l) || !usePlate(l)) continue;
            Chain c; if(!next(i,false,c) || c.a==ATakeBowl) continue;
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
        float r=left(false);
        if(li>=0){
            Load& l=loads[li]; bool timed=l.kind==Timed;
            float prep=prepTime(l), due = timed? l.w*TURN+T->latPot : (S>0? T->latBellows : T->latLift)+T->dur[APot];
            float room=r-due;                                           // seconds until it has to go in
            if(timed && T->noPlate && l.p.size()>1){                    // cannot go in together: stop the clock for it
                if(room<=T->latLift-T->latPot) return pause(t,li);
                waiting=true; return Running;
            }
            if(prep-room > (timed? 0.06f*l.w*TURN : 0.3f)) return pause(t,li);
            if(timed && room>pad(prep) && filler(t,li+1,room-pad(prep),li)) return Running;
            if(next(li,!timed,c)) start(t,c); else clearMortar(t);
            return Running;
        }
        // Everything for the weak boil is in.
        int si=-1; for(int i=0;i<(int)loads.size();i++) if(loads[i].kind==Strong) si=i;
        bool ready = si<0 || (loads[si].p.size()==1 && !loads[si].p[0].mill) || (usePlate(loads[si]) && allOnPlate(loads[si]));
        bool offFire = si>=0 && (!ready || !strongDrop(loads[si]));     // add it with the pot lifted, then straight to the strong boil
        float lead = S>0 && !offFire? T->latBellows : T->latLift;
        if(r<=lead){
            if(S<=0){ phase=Lift; movePot(t); return Running; }
            if(offFire) return pause(t,si);
            if(act(t,VBellows,ABellows)) phase=StrongBoil;
            return Running;
        }
        if(!filler(t,1,r-lead,-1)) waiting=true;
        return Running;
    }
    Result pause(Table& t,int li){ if(movePot(t)) pausedFor=li; return Running; }

    Result strong(Table& t){
        if(!entries.empty() && entries.back().recs.empty()) return Running;
        if(!t.onFire()){ movePot(t); return Running; }
        float charge=std::max(0.f,(t.heat()-1.f)*CHARGE), again=std::max(T->latBellows+0.7f,T->dur[ABellows]+T->latLift+0.2f);
        for(int i=0;i<(int)loads.size();i++) if(loads[i].kind==Strong && !done(loads[i])){          // drop it into the strong boil
            Chain c; if(!next(i,true,c)) return Running;
            if(charge < pad(T->dur[c.a])+T->latPot+0.3f){ act(t,VBellows,ABellows); return Running; }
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

}  // namespace brew
