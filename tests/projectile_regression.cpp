#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <unordered_map>
#include <cmath>
#include "../src/include/CombatGuards.h"
#include "../src/include/ProjectileAim.h"
#include <utility>
#include <vector>

static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
namespace RE {
enum class ActorValue { kBlock,kMagicka };
template<class T> struct Ptr {
    T* value{};
    explicit operator bool() const { return value != nullptr; }
    T* get() const { return value; }
    T* operator->() const { return value; }
};
struct Actor;
struct Projectile;
struct ActorHandle { Actor* value{}; Ptr<Actor> get() const; bool operator==(const ActorHandle&) const=default; };
struct ObjectRefHandle {
    Projectile* value{};
    Ptr<Projectile> get() const;
    bool operator==(const ObjectRefHandle&) const = default;
};
struct Actor {
    bool dodge{};
    float magicka{100};
    Actor* AsActorValueOwner() { return this; }
    float GetActorValue(ActorValue) { return magicka; }
    bool GetGraphVariableBool(const char*,bool& flag) { flag=dodge; return true; }
    bool live{true}, loaded{true}, dead{false}, player{true}, blocking{true};
    int animations{};
    ActorHandle GetHandle() { return {this}; }
    bool Is3DLoaded() const { return loaded; }
    bool IsPlayerRef() const { return player; }
    bool IsBlocking() const { return blocking; }
    bool IsDeleted() const { return !live; }
    bool IsDisabled() const { return false; }
    std::function<void()> onNotify;
    void NotifyAnimationGraph(const char*) { ++animations; if (onNotify) onNotify(); }
};
struct Projectile {
    enum class Flags { kDestroyed=1, kFading=2 };
    struct FlagSet { int bits{}; bool any(Flags f) const { return (bits & static_cast<int>(f)) != 0; } };
    struct Source {
        struct { float damage=20; } data;
        float GetAttackDamage() { return 10; }
        float CalculateMagickaCost(Actor*) { return 15; }
    };
    struct Runtime { FlagSet flags; ActorHandle shooter; Source *spell{}, *ammoSource{}, *weaponSource{};
        struct { float x=1,y=0,z=0; } linearVelocity;
    } runtime;
    bool live{true}, loaded{true};
    ObjectRefHandle GetHandle() { return {this}; }
    Projectile* AsProjectile() { return this; }
    bool IsDeleted() const { return !live; }
    bool IsDisabled() const { return false; }
    bool Is3DLoaded() const { return loaded; }
    Runtime& GetProjectileRuntimeData() { return runtime; }
};
Ptr<Actor> ActorHandle::get() const { return {value && value->live ? value : nullptr}; }
Ptr<Projectile> ObjectRefHandle::get() const { return {value && value->live ? value : nullptr}; }
struct PlayerCharacter {
    static PlayerCharacter* GetSingleton() { static PlayerCharacter player; return &player; }
    float experience{};
    void AddSkillExperience(ActorValue, float amount) { experience+=amount; }
};
namespace Offset {
int destroyed{};
std::function<void()> onDestroy;
void destroyProjectile(Projectile*) { ++destroyed; if (onDestroy) onDestroy(); }
}
}
template<> struct std::hash<RE::ObjectRefHandle> {
    std::size_t operator()(RE::ObjectRefHandle h) const { return std::hash<void*>{}(h.value); }
};
namespace Utils::Actor { bool isDead(RE::Actor* actor) { return actor->dead; } }
namespace Utils::Actor {
std::function<void()> onCharge;
void damageav(RE::Actor* a,RE::ActorValue,float amount) { a->magicka-=amount; if (onCharge) onCharge(); }
}
namespace settings {
bool bTimedBlockProjectileToggle=true,bBlockProjectileToggle=true;
float fTimedBlockProjectileExp=5,fBlockProjectileExp=3;
}
namespace ValhallaUtils {
int owners{}, retargeted{}, reflected{};
std::function<void()> onOwner;
bool resetProjectileOwner(RE::Projectile*, RE::Actor*) { ++owners; if (onOwner) onOwner(); return true; }
void RetargetProjectile(RE::Projectile*, RE::Actor*) { ++retargeted; }
void ReflectProjectile(RE::Projectile*) { ++reflected; }
}
class CombatRuntime {
public:
    bool active{true};
    bool ready() const { return true; }
    std::vector<std::function<void()>> work;
    static CombatRuntime& get() { static CombatRuntime runtime; return runtime; }
    std::uint64_t schedule(float, std::function<void()> task) {
        if (!active) return 0;
        work.push_back(std::move(task)); return work.size();
    }
    void drain() { auto batch=std::move(work); work.clear(); for (auto& task : batch) task(); }
};
class blockHandler {
public:
    enum class blockType { timed };
    std::uint64_t projectileGeneration{};
    std::unordered_map<RE::ObjectRefHandle,RE::ActorHandle> pendingProjectiles;
    int successes{};
    bool processProjectileBlock(RE::Actor*,RE::Projectile*,bool);
    bool getIsForcedTimedBlocking(RE::Actor*) { return false; }
    bool getIsForcedPerfectBlocking(RE::Actor*) { return false; }
    bool getIsPcTimedBlocking() { return true; }
    bool isInBlockAngle(RE::Actor*,RE::Projectile*) { return true; }
    void OnPcSuccessfulTimedBlock() { ++successes; }
    int effects{};
    void playBlockEffects(RE::Actor*, RE::Actor*, blockType) { ++effects; }
    bool queueProjectileBlock(RE::Actor*, RE::Projectile*, bool, float);
};
#include "projectile.inc"

int main()
{
    try {
        auto& runtime=CombatRuntime::get();
        struct Point { float x{},y{},z{}; };
        Point v{10,0,0};
        check(!combat::predictAim({}, {10,0,0}, {10,0,0},0,v) && v.x==10,"equal speed retreat");
        check(!combat::predictAim({}, {10,0,0}, {0,11,0},0,v) && v.x==10,"impossible intercept leaves input");
        check(!combat::predictAim({}, {NAN,0,0}, {},0,v) && v.x==10,"nonfinite target");
        check(combat::predictAim({}, {0,10,0}, {0,-10,0},0,v) && v.y==10,"equal speed approach");
        check(combat::predictAim({}, {10,0,0}, {0,6,0},0,v) && v.x==8 && v.y==6,"lateral intercept");
        check(combat::predictAim({}, {5,0,0}, {},10,v) && v.z>0 && std::abs(v.x*v.x+v.z*v.z-100)<.001f,"gravity conserves speed");
        check(!combat::predictAim({}, {1000,0,0}, {},10,v),"out of range");
        auto* player=RE::PlayerCharacter::GetSingleton();
        blockHandler block;
        RE::Actor actor, shooter;
        RE::Projectile projectile;
        projectile.runtime.shooter={&shooter};
        auto submit=[&](bool deflect) {
            check(block.queueProjectileBlock(&actor,&projectile,deflect,3),"schedule accepted");
            block.pendingProjectiles.emplace(projectile.GetHandle(),actor.GetHandle());
            check(runtime.work.size()==1,"one task per projectile");
        };
        submit(true);
        check(ValhallaUtils::owners==0 && block.effects==0,"collision stack does not mutate engine");
        runtime.drain();
        check(ValhallaUtils::owners==1 && ValhallaUtils::retargeted==1,"retarget valid shooter");
        check(block.effects==1 && actor.animations==1 && player->experience==3,"effects and experience");
        check(block.pendingProjectiles.empty(),"cleanup after deflection");

        shooter.live=false;
        submit(true); runtime.drain();
        check(ValhallaUtils::reflected==1,"missing shooter reflects");

        submit(false); runtime.drain();
        check(RE::Offset::destroyed==1 && block.effects==3,"destroy and effects share one task");

        submit(false); ++block.projectileGeneration; block.pendingProjectiles.clear(); runtime.drain();
        check(RE::Offset::destroyed==1 && block.effects==3,"reset cancels stale engine command");

        submit(false); projectile.live=false; runtime.drain();
        check(RE::Offset::destroyed==1 && block.effects==3 && block.pendingProjectiles.empty(),"expired projectile drops effects and clears dedup");
        projectile.live=true;

        submit(true); actor.live=false; runtime.drain();
        check(ValhallaUtils::owners==2 && block.effects==3 && block.pendingProjectiles.empty(),"expired blocker drops deflection and effects");
        actor.live=true;

        projectile.runtime.flags.bits=static_cast<int>(RE::Projectile::Flags::kDestroyed);
        submit(false); runtime.drain();
        check(RE::Offset::destroyed==1 && block.pendingProjectiles.empty(),"already destroyed projectile ignored");
        projectile.runtime.flags.bits=0;

        RE::Offset::onDestroy=[] { throw 7; };
        submit(false);
        try { runtime.drain(); } catch (int) {}
        check(block.pendingProjectiles.empty(),"exception cleans pending handle");
        RE::Offset::onDestroy={};

        check(!block.queueProjectileBlock(nullptr,&projectile,true,3),"reject missing blocker");
        check(!block.queueProjectileBlock(&actor,nullptr,true,3),"reject missing projectile");
        const int effectsBefore=block.effects, ownersBefore=ValhallaUtils::owners;
        submit(true); actor.loaded=false; runtime.drain();
        actor.loaded=true;
        submit(true); actor.dead=true; runtime.drain();
        actor.dead=false;
        check(block.effects==effectsBefore && ValhallaUtils::owners==ownersBefore &&
            block.pendingProjectiles.empty(),"unloaded or dead blocker cannot own projectile");
        const auto reflections=ValhallaUtils::reflected;
        ValhallaUtils::onOwner=[&]{ projectile.live=false; };
        submit(true); runtime.drain();
        check(ValhallaUtils::reflected==reflections && block.pendingProjectiles.empty(),"owner callback retired projectile");
        ValhallaUtils::onOwner={}; projectile.live=true;
        actor.onNotify=[&]{ actor.live=false; };
        submit(false); runtime.drain();
        check(block.effects==effectsBefore && block.pendingProjectiles.empty(),"animation callback retired blocker");
        actor.onNotify={}; actor.live=true;
        runtime.active=false;
        check(!block.queueProjectileBlock(&actor,&projectile,false,3),"rejected scheduling reported");
        check(runtime.work.empty(),"no rejected command retained");
        RE::Projectile::Source source;
        auto hit=[&](bool magic=false){ return block.processProjectileBlock(&actor,&projectile,magic); };
        projectile.runtime.ammoSource=&source;
        check(!hit() && actor.magicka==100 && !block.successes && block.pendingProjectiles.empty(),"queue failure is free");
        runtime.active=true;
        check(!hit(true),"missile missing spell");
        projectile.runtime.ammoSource=nullptr;
        check(!hit(),"arrow missing damage sources");
        projectile.runtime.ammoSource=projectile.runtime.spell=&source;
        actor.dodge=true;
        check(!hit() && !hit(true) && runtime.work.empty(),"dodge bypasses both projectile types");
        actor.dodge=false;
        Utils::Actor::onCharge=[&]{ check(hit(),"nested duplicate"); };
        RE::Actor other;
        check(hit() && !block.processProjectileBlock(&other,&projectile,false) && actor.magicka==80 &&
            runtime.work.size()==1 && block.successes==1,"one charge and one blocker per arrow");
        Utils::Actor::onCharge={}; runtime.drain();
        check(hit(true) && actor.magicka==65,"spell uses magic cost"); runtime.drain();
        actor.magicka=1; settings::bTimedBlockProjectileToggle=false;
        check(!hit(),"regular block requires resources");
        settings::bTimedBlockProjectileToggle=true;
        const auto destroyed=RE::Offset::destroyed;
        check(hit(),"timed absorption"); runtime.drain();
        check(actor.magicka==1 && RE::Offset::destroyed==destroyed+1,"no unaffordable deflection");
        std::cout << "projectile regressions passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
