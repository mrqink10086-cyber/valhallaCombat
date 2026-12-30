#include "include/executionHandler.h"
#include "include/data.h"
#include "include/settings.h"
#include "include/stunHandler.h"
#include "include/Utils.h"
#include "include/CombatTrace.h"
#include "include/EnemyClassifier.h"
#define DATA data::GetSingleton()
using namespace inlineUtils;
namespace {
void notifyExecution(const char* message)
{
    if (auto vm=RE::BSScript::Internal::VirtualMachine::GetSingleton()) {
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> result;
        vm->DispatchStaticCall("Debug","Notification",RE::MakeFunctionArguments(RE::BSFixedString(message)),result);
    }
}
}
void executionHandler::tryPcExecution() {
	if (!CombatRuntime::get().ready()) return;
	auto player=RE::PlayerCharacter::GetSingleton();
	auto target=selectTarget(player).get();
	if (target) attemptExecute(player,target.get());
	else {
		report("No eligible target in front: check health/stun, range, protection and weapon support");
		notifyExecution(settings::bMenuChinese ? "前方没有可处决目标，请检查血量、破防、距离与动作支持" : "No eligible execution target in front");
	}
}
executionHandler::Eligibility executionHandler::evaluate(RE::Actor* executor,RE::Actor* victim,bool checkPending)
{
    if (!CombatRuntime::get().ready() || !settings::bStunToggle || !executor || !victim || executor==victim)
        return {false,"Execution disabled or no target"};
    if (executor->IsDeleted() || victim->IsDeleted() || executor->IsDisabled() || victim->IsDisabled() ||
        !Utils::Actor::isHumanoid(executor) || Utils::Actor::isDead(executor) || Utils::Actor::isDead(victim) ||
        !executor->Is3DLoaded() || !victim->Is3DLoaded() || executor->IsInKillMove() || victim->IsInKillMove() ||
        executor->IsOnMount() || victim->IsOnMount()) return {false,"Actor state prevents execution"};
    if (victim->IsPlayerRef() || victim->IsPlayerTeammate() || victim->IsEssential() ||
        (victim->IsProtected() && !executor->IsPlayerRef()) || victim->IsChild()) return {false,"Protected target"};
    if (!executor->IsHostileToActor(victim)) return {false,"Target is not hostile"};
    if (checkPending && (pending.contains(executor->GetHandle()) || pending.contains(victim->GetHandle())))
        return {false,"Execution already pending"};
    auto magic=victim->AsMagicTarget();
    if (!magic || magic->HasEffectWithArchetype(RE::MagicTarget::Archetype::kParalysis)) return {false,"Target is paralyzed"};
    auto a=executor->GetActorRuntimeData().currentProcess, b=victim->GetActorRuntimeData().currentProcess;
    if (!a || !b || !a->InHighProcess() || !b->InHighProcess()) return {false,"Actors not in high process"};
    const float distance=executor->GetPosition().GetDistance(victim->GetPosition());
    const float angle=executor->GetHeadingAngle(victim->GetPosition(),true);
    if (!std::isfinite(distance) || !std::isfinite(angle) || distance>=250 || std::abs(angle)>70)
        return {false,"Target out of range or behind executor"};
    if (combat::inIFrame(executor) || combat::inIFrame(victim)) return {false,"Dodge in progress"};
    bool unknown=false;
    if (!executor->HasLineOfSight(victim,unknown)) return {false,"No line of sight"};
    const auto tier=encounters::classify(victim).tier;
    const float maximum=victim->GetActorValueMax(RE::ActorValue::kHealth);
    auto values=victim->AsActorValueOwner();
    if (!values) return {false,"Missing health data"};
    const float health=values->GetActorValue(RE::ActorValue::kHealth);
    if (!std::isfinite(health) || health<=0 || !std::isfinite(maximum) || maximum<=0) return {false,"Invalid health"};
    const float fraction=maximum>0 && std::isfinite(maximum) ? health/maximum : 2.0f;
    if (!encounters::canFinish(tier,stunHandler::GetSingleton()->getIsStunBroken(victim),fraction,settings::fExecutionHealthThreshold))
        return {false,tier==encounters::Tier::normal ? "Requires broken stun or low health" : "Elite/boss requires low health"};
    const auto idles=idlesFor(executor,victim);
    if (!idles || std::none_of(idles->begin(),idles->end(),[](auto idle) { return idle!=nullptr; }))
        return {false,"No supported idle for this race and weapon"};
    return {true,"Ready for execution"};
}
bool executionHandler::attemptExecute(RE::Actor* executor,RE::Actor* victim,bool automatic)
{
    if (!executor || !victim || !CombatRuntime::get().ready()) return false;
    combat::ActorPin actor(executor), target(victim);
    if (!actor.current() || !target.current()) return false;
    const auto eligibility=evaluate(executor,victim);
    report(eligibility.reason);
    if (!eligibility.allowed || !actor.current() || !target.current()) return false;
    const auto before=queued;
    const auto* idles=idlesFor(executor,victim);
    if (!idles) return false;
    queueExecutionIdle(executor,victim,*idles,automatic);
    return queued!=before;
}
bool executionHandler::canAutomate(RE::Actor* executor)
{
    return executor && (executor->IsPlayerRef() ? settings::bAutoExecution :
        executor->IsPlayerTeammate() && settings::bFollowerAutoExecution);
}
bool executionHandler::tryAutomatic(RE::Actor* executor,RE::Actor* victim)
{
    return CombatRuntime::get().ready() && canAutomate(executor) && attemptExecute(executor,victim,true);
}
float executionHandler::openingDamageMultiplier(RE::Actor* victim)
{
    return settings::bStunToggle && stunHandler::GetSingleton()->getIsStunBroken(victim) &&
        encounters::classify(victim).tier!=encounters::Tier::normal ? settings::fBossOpeningDamageMult : 1.0f;
}
RE::ActorHandle executionHandler::selectTarget(RE::Actor* player)
{
    if (!player) return {};
    if (auto crosshair=RE::CrosshairPickData::GetSingleton()) {
        auto reference=crosshair->GetActiveTarget().get();
        auto actor=reference ? reference->As<RE::Actor>() : nullptr;
        if (evaluate(player,actor).allowed) return actor->GetHandle();
    }
    RE::ActorHandle selected{};
    float best=std::numeric_limits<float>::max();
    if (auto processes=RE::ProcessLists::GetSingleton()) processes->ForEachHighActor([&](RE::Actor* actor) {
        if (evaluate(player,actor).allowed) {
            const float score=std::abs(player->GetHeadingAngle(actor->GetPosition(),true))*4+
                player->GetPosition().GetDistance(actor->GetPosition());
            if (score<best) { best=score; selected=actor->GetHandle(); }
        }
        return RE::BSContainer::ForEachResult::kContinue;
    });
    return selected;
}
void executionHandler::updatePrompt(float delta)
{
    promptCountdown-=delta;
    if (promptCountdown>0) return;
    promptCountdown=0.25f;
    auto player=RE::PlayerCharacter::GetSingleton();
    auto eligible=selectTarget(player).get();
    auto diagnostic=eligible;
    if (!diagnostic) if (auto crosshair=RE::CrosshairPickData::GetSingleton()) {
        auto reference=crosshair->GetActiveTarget().get();
        if (auto* actor=reference ? reference->As<RE::Actor>() : nullptr)
            diagnostic=actor->GetHandle().get();
    }
    std::string info="No target";
    if (diagnostic && !diagnostic->IsDeleted() && !diagnostic->IsDisabled() && diagnostic->Is3DLoaded()) {
        const auto* name=diagnostic->GetName();
        const std::string label=name ? name : "";
        const auto tier=encounters::classify(diagnostic.get());
        info=fmt::format("{}: {} / {}",label.c_str(),encounters::describe(tier),evaluate(player,diagnostic.get()).reason);
    }
    { std::lock_guard lock(statusMutex); targetInfo=std::move(info); }
    const auto handle=eligible ? eligible->GetHandle() : RE::ActorHandle{};
    if (eligible && handle!=promptTarget && settings::bExecutionPrompt) {
        const char* hint=settings::iExecutionKey<0 ?
            (settings::bMenuChinese ? "可处决：请在设置中绑定处决键" : "Execution available: bind the execution key in settings") :
            (settings::bMenuChinese ? "可处决：按已绑定的处决键" : "Execution available: press your execution key");
        notifyExecution(hint);
    }
    promptTarget=handle;
}

void executionHandler::queueExecutionIdle(RE::Actor* executor, RE::Actor* victim, RE::TESIdleForm* idle, bool automatic)
{
	if (!idle || !evaluate(executor,victim).allowed) return;
	const auto a = executor->GetHandle(), b = victim->GetHandle();
	if (pending.contains(a) || pending.contains(b)) return;
	const auto race = victim->GetRace();
	const auto weapon = Utils::Actor::getWieldingWeapon(executor);
	const auto weaponID = weapon ? weapon->GetFormID() : 0;
	pending.insert(a); pending.insert(b);
	const auto session = CombatRuntime::get().session();
	const auto ticket = CombatRuntime::get().schedule(0, [this, a, b, idleID=idle->GetFormID(), race, weaponID, session, automatic] {
		if (session != CombatRuntime::get().session()) return;
		auto attacker = a.get(); auto target = b.get();
		bool keepPending=false;
		const auto release=std::unique_ptr<executionHandler,std::function<void(executionHandler*)>>(this,[&keepPending,a,b,session](executionHandler* self) {
			if (!keepPending && session == CombatRuntime::get().session()) { self->pending.erase(a); self->pending.erase(b); }
		});
		const auto current = [&] {
			if (!CombatRuntime::get().ready() || session != CombatRuntime::get().session()) return false;
			auto x=a.get(), y=b.get();
			return x && y && x.get()==attacker.get() && y.get()==target.get() &&
				!x->IsDeleted() && !y->IsDeleted() && !x->IsDisabled() && !y->IsDisabled() &&
				x->Is3DLoaded() && y->Is3DLoaded();
		};
		report("Cancelled: execution preconditions changed before playback");
		if (!current() || !evaluate(attacker.get(),target.get(),false).allowed || !current() || target->GetRace()!=race) return;
		auto currentWeapon = Utils::Actor::getWieldingWeapon(attacker.get());
		if ((currentWeapon ? currentWeapon->GetFormID() : 0) != weaponID || !current()) return;
		if (automatic && !canAutomate(attacker.get())) return;
		const auto pool=idlesFor(attacker.get(),target.get());
		auto selected=RE::TESForm::LookupByID<RE::TESIdleForm>(idleID);
		if (!selected || !pool || std::find(pool->begin(),pool->end(),selected)==pool->end() || !current()) return;
		auto process = attacker->GetActorRuntimeData().currentProcess;
		auto targetProcess = target->GetActorRuntimeData().currentProcess;
		if (!process || !process->InHighProcess() || !targetProcess || !targetProcess->InHighProcess()) return;
		const bool accepted = RE::Offset::playPairedIdle(process, attacker.get(), RE::DEFAULT_OBJECT::kActionIdle, selected, true, false, target.get());
		if (!current()) return;
		logger::debug("Execution {} -> {} engine accepted={}", attacker->GetFormID(), target->GetFormID(), accepted);
		report(accepted?"Execution accepted by engine":"Execution rejected by engine");
		if (accepted) {
			keepPending=CombatRuntime::get().schedule(0.5f, [this, a, b, session] {
				monitorPlayback(a,b,session,0);
			})!=0;
		}
	});
	if (ticket) { ++queued; report("Execution queued; playback not yet confirmed"); } else { pending.erase(a); pending.erase(b); report("Execution request cancelled with session"); }
}
void executionHandler::monitorPlayback(RE::ActorHandle a, RE::ActorHandle b, std::uint64_t session, unsigned poll)
{
	if (session!=CombatRuntime::get().session() || !pending.contains(a) || !pending.contains(b)) return;
	auto x=a.get(), y=b.get();
	const auto loaded=[](const auto& actor) {
		return actor && !actor->IsDeleted() && !actor->IsDisabled() && actor->Is3DLoaded();
	};
	// Only release our own reservation. Another mod may own the animation or controls.
	if (poll<58 && loaded(x) && loaded(y) && (x->IsInKillMove() || y->IsInKillMove()) &&
		CombatRuntime::get().schedule(0.25f,[this,a,b,session,poll]{ monitorPlayback(a,b,session,poll+1); })) return;
	if (session==CombatRuntime::get().session()) { pending.erase(a); pending.erase(b); }
}

void executionHandler::queueExecutionIdle(RE::Actor* executor, RE::Actor* victim, std::vector<RE::TESIdleForm*> idles, bool automatic)
{
	std::erase(idles, nullptr);
	if (idles.empty()) { logger::warn("No execution idle for this race/weapon combination"); return; }
	queueExecutionIdle(executor, victim, *inlineUtils::select_randomly(idles.begin(), idles.end()), automatic);
}

const std::vector<RE::TESIdleForm*>* executionHandler::idlesFor(RE::Actor* executor,RE::Actor* victim)
{
    const auto found=data::raceMapping.find(victim->GetRace());
    if (found==data::raceMapping.end()) return nullptr;
    auto weapon=Utils::Actor::getWieldingWeapon(executor);
    if (weapon && !weapon->IsMelee()) return nullptr;
    const auto type=weapon ? weapon->GetWeaponType() : RE::WEAPON_TYPE::kHandToHandMelee;
    if (type==RE::WEAPON_TYPE::kBow || type==RE::WEAPON_TYPE::kCrossbow) return nullptr;
    using W=RE::WEAPON_TYPE;
    if (found->second==data::Humanoid) {
        if (Utils::Actor::isDualWielding(executor)) return &data::KM_Humanoid_DW;
        if (Utils::Actor::isBackFacing(victim,executor)) {
            switch (type) {
            case W::kTwoHandAxe: return &data::KM_Humanoid_2hw_Back;
            case W::kTwoHandSword: return &data::KM_Humanoid_2hm_Back;
            case W::kHandToHandMelee: return &data::KM_Humanoid_H2H_Back;
            default: return &data::KM_Humanoid_1hm_Back;
            }
        }
        switch (type) {
        case W::kOneHandSword: return &data::KM_Humanoid_Sword;
        case W::kOneHandDagger: return &data::KM_Humanoid_Dagger;
        case W::kOneHandAxe: return &data::KM_Humanoid_Axe;
        case W::kOneHandMace: return &data::KM_Humanoid_Mace;
        case W::kTwoHandAxe: return &data::KM_Humanoid_2hw;
        case W::kTwoHandSword: return &data::KM_Humanoid_GreatSword;
        case W::kHandToHandMelee: return &data::KM_Humanoid_H2H;
        default: return nullptr;
        }
    }
    if (type==W::kHandToHandMelee) return nullptr;
#define VC_IDLE_POOL(race,prefix) case data::race: return type==W::kTwoHandAxe ? &data::prefix##_2hw : type==W::kTwoHandSword ? &data::prefix##_2hm : &data::prefix##_1hm;
    switch (found->second) {
    VC_IDLE_POOL(Undead,KM_Undead)
    VC_IDLE_POOL(Falmer,KM_Falmer)
    VC_IDLE_POOL(Spider,KM_Spider)
    VC_IDLE_POOL(Gargoyle,KM_Gargoyle)
    VC_IDLE_POOL(Giant,KM_Giant)
    VC_IDLE_POOL(Bear,KM_Bear)
    VC_IDLE_POOL(SabreCat,KM_SabreCat)
    VC_IDLE_POOL(Wolf,KM_Wolf)
    VC_IDLE_POOL(Troll,KM_Troll)
    VC_IDLE_POOL(Hagraven,KM_Hagraven)
    VC_IDLE_POOL(Spriggan,KM_Spriggan)
    VC_IDLE_POOL(Boar,KM_Boar)
    VC_IDLE_POOL(Riekling,KM_Riekling)
    VC_IDLE_POOL(AshHopper,KM_AshHopper)
    VC_IDLE_POOL(SteamCenturion,KM_Centurion)
    VC_IDLE_POOL(DwarvenBallista,KM_Ballista)
    VC_IDLE_POOL(ChaurusFlyer,KM_ChaurusFlyer)
    VC_IDLE_POOL(Lurker,KM_Lurker)
    VC_IDLE_POOL(Dragon,KM_Dragon)
    default: return nullptr;
    }
#undef VC_IDLE_POOL
}
