#include "include/blockHandler.h"
#include "include/OwnedEffects.h"
#include "include/CombatTrace.h"
#include "include/data.h"
#include "include/settings.h"
#include "include/Utils.h"
#include "include/stunHandler.h"
#include "include/balanceHandler.h"
#include "include/reactionHandler.h"
#include "include/AI.h"
#include "include/lib/BlockSpark.h"
#include "include/offsets.h"
#include "include/staminaHandler.h"
#include "ValhallaCombat.hpp"


using HITFLAG = RE::HitData::Flag;
namespace {
	// Keep the original actor alive, but re-resolve identity and gameplay state
	// after calls that can reenter the game or another plugin.
	struct BlockActor {
		explicit BlockActor(RE::Actor* actor) :
			handle(actor ? actor->GetHandle() : RE::ActorHandle{}), pinned(handle.get()) {}

		bool current(RE::Actor* expected) const {
			if (!expected || pinned.get() != expected || !CombatRuntime::get().ready() ||
				session != CombatRuntime::get().session()) return false;
			auto actor = handle.get();
			return actor.get() == expected && !actor->IsDeleted() && !actor->IsDisabled() &&
				actor->Is3DLoaded() && !Utils::Actor::isDead(actor.get());
		}

		std::uint64_t session{CombatRuntime::get().session()};
		RE::ActorHandle handle;
		RE::NiPointer<RE::Actor> pinned;
	};
}
void blockHandler::init()
{
	this->pcPerfectBlockCountdown = settings::uPerfectBlockAccum;
}
void blockHandler::reset()
{
	pendingProjectiles.clear();
	++projectileGeneration;
	++blockGeneration;
	isBlockButtonPressed = isPcTimedBlocking = isPcBlockingCoolDown = isPcTimedBlockSuccess = false;
	isPcTackling = isPcTackleCooldown = isPcHot = false;
	pcTimedBlockTimer = pcTimedBlockCooldownTimer = pcTackleTimer = pcTackleCooldownTimer = 0;
	pcHotTimer = 3;
	pcBlockWindowPenalty = none;
	init();
	ValhallaCombat::GetSingleton()->deactivateUpdate(ValhallaCombat::HANDLER::blockHandler);
}
/*Called every frame.
Decrement the timer for actors either perfect blocking or cooling down.*/
void blockHandler::update() {
	const float delta = std::max(0.0f, *RE::Offset::g_deltaTime);
	float blockCooldownDelta = delta;
	float tackleCooldownDelta = delta;
	if (isPcTimedBlocking) {
		pcTimedBlockTimer -= delta;
		if (pcTimedBlockTimer <= 0) {
			blockCooldownDelta = -pcTimedBlockTimer;
			onPcTimedBlockEnd();
		}
	}
	if (isPcBlockingCoolDown) {
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (pc && !pc->IsBlocking()) {
			pcTimedBlockCooldownTimer -= blockCooldownDelta;
			while (pcTimedBlockCooldownTimer <= 0 && pcBlockWindowPenalty != none) {
				pcBlockWindowPenalty_update(pcBlockWindowPenalty, false);
				pcTimedBlockCooldownTimer += settings::fTimedBlockCooldownTime;
			}
			if (pcBlockWindowPenalty == none) isPcBlockingCoolDown = false;
		}
	}
	if (isPcHot) {
		pcHotTimer -= delta;
		if (pcHotTimer <= 0) {
			isPcHot = false;
			pcHotTimer = 3.f;
			pcPerfectBlockCountdown = settings::uPerfectBlockAccum;
		}
	}


	if (isPcTackling) {
		pcTackleTimer -= delta;
		if (pcTackleTimer <= 0) {
			tackleCooldownDelta = -pcTackleTimer;
			isPcTackling = false;
			isPcTackleCooldown = true;
			pcTackleCooldownTimer = settings::fTackleCooldownTime;
		}
	}

	if (isPcTackleCooldown) {
		pcTackleCooldownTimer -= tackleCooldownDelta;
		if (pcTackleCooldownTimer <= 0) {
			isPcTackleCooldown = false;
		}
	}
	if (!isPcTimedBlocking && !isPcBlockingCoolDown && !isPcHot && !isPcTackling && !isPcTackleCooldown)
		ValhallaCombat::GetSingleton()->deactivateUpdate(ValhallaCombat::HANDLER::blockHandler);
}
void blockHandler::onPcTimedBlockEnd() {
	if (!isPcTimedBlockSuccess) {//apply penalty only if the current block is not a successful timed block.
		isPcBlockingCoolDown = true; //not a successful timed block, start penalty cool down.
		pcTimedBlockCooldownTimer = settings::fTimedBlockCooldownTime;
		//increment penalty.
		pcBlockWindowPenalty_update(pcBlockWindowPenalty, true);
		ValhallaCombat::GetSingleton()->activateUpdate(ValhallaCombat::HANDLER::blockHandler);

	}
	else {//previous timed block is successful
		isPcTimedBlockSuccess = false; //reset success state.
	}
	isPcTimedBlocking = false;
}

inline void blockHandler::pcBlockWindowPenalty_update(blockWindowPenaltyLevel& a_penaltyLevel, bool increase)
{
	if (increase) {
		switch (a_penaltyLevel) {
		case blockWindowPenaltyLevel::none:
			a_penaltyLevel = light;
			break;
		case blockWindowPenaltyLevel::light:
			a_penaltyLevel = medium;
			break;
		case blockWindowPenaltyLevel::medium:
			a_penaltyLevel = heavy;
			break;
		}
	} else {
		switch (a_penaltyLevel) {
		case blockWindowPenaltyLevel::light:
			a_penaltyLevel = none;
			break;
		case blockWindowPenaltyLevel::medium:
			a_penaltyLevel = light;
			break;
		case blockWindowPenaltyLevel::heavy:
			a_penaltyLevel = medium;
			break;
		}
	}
}

inline bool blockHandler::isTimedBlockElapsedTimeLessThan(float a_in)
{
	return settings::fTimedBlockWindow - pcTimedBlockTimer <= a_in;
}

void blockHandler::onBlockKeyDown() {
	if (!isBlockButtonPressed) {
		++blockGeneration;
	}
	isBlockButtonPressed = true;
	if (!settings::bTimedBlockToggle && !settings::bTimedBlockProjectileToggle) {
		return;
	}
	RE::PlayerCharacter* pc = RE::PlayerCharacter::GetSingleton();
	if (!pc || !Utils::Actor::canBlock(pc)) {
		return;
	}
	if (isPcTimedBlocking) {
		// onBlockKeyDown is reachable from two independent paths: the AttackBlockHandler::
		// ProcessButton hook (automatic block detection) and the Alt Block Key input handler.
		// When both fire for the same block, the second call used to run onPcTimedBlockEnd()
		// below and cancel the timed-block window that had just been opened - which is why
		// binding the Alt Block Key "broke" perfect block for keyboard/mouse users. If a window
		// is still open, treat the second call as a duplicate and keep the existing window.
		if (pcTimedBlockTimer > 0.f) {
			return;
		}
		onPcTimedBlockEnd();
	}

	isPcTimedBlocking = true;
	isBlockButtonPressed = true;
	isPcTimedBlockSuccess = false; //reset success state
	float blockWindow = settings::fTimedBlockWindow;
	
	switch (pcBlockWindowPenalty) {
	case blockWindowPenaltyLevel::none: break;
	case blockWindowPenaltyLevel::light: blockWindow *= 0.8f; break;
	case blockWindowPenaltyLevel::medium: blockWindow *= 0.5; break;
	case blockWindowPenaltyLevel::heavy: blockWindow *= 0.3f; break;
	}
	pcTimedBlockTimer = blockWindow;
	ValhallaCombat::GetSingleton()->activateUpdate(ValhallaCombat::HANDLER::blockHandler);
}

void blockHandler::onTackleKeyDown() {
	if (!settings::bTackleToggle) {
		return;
	}
	auto pc = RE::PlayerCharacter::GetSingleton();
	if (!pc || !Utils::Actor::isPowerAttacking(pc)) {
		return;
	}
	if (isPcTackling || isPcTackleCooldown) {
		return;
	}
	isPcTackling = true;
	pcTackleTimer = settings::fTackleWindow;
	ValhallaUtils::playSound(pc, data::soundTackleStart);
	ValhallaCombat::GetSingleton()->activateUpdate(ValhallaCombat::HANDLER::blockHandler);
}

void blockHandler::onBlockKeyUp()
{
	isBlockButtonPressed = false;
}

bool blockHandler::isBlockKeyHeld()
{
	return isBlockButtonPressed;
}


void blockHandler::onBlockStop() {
	onPcTimedBlockEnd();
}

void blockHandler::OnPcSuccessfulTimedBlock() {
	isPcTimedBlockSuccess = true;
	pcBlockWindowPenalty = blockWindowPenaltyLevel::none;
}

bool blockHandler::isInBlockAngle(RE::Actor* blocker, RE::TESObjectREFR* a_obj) 
{
	auto angle = blocker->GetHeadingAngle(a_obj->GetPosition(), false);
	return (angle <= data::fCombatHitConeAngle && angle >= -data::fCombatHitConeAngle);
}

bool blockHandler::processProjectileBlock(RE::Actor* actor, RE::Projectile* projectile, bool missile)
{
	if (!actor || !projectile || !CombatRuntime::get().ready() ||
		(!settings::bTimedBlockProjectileToggle && !settings::bBlockProjectileToggle)) return false;
	const auto handle=projectile->GetHandle();
	const auto blocker=actor->GetHandle();
	auto pinned=handle.get();
	auto owner=blocker.get();
	if (!pinned || pinned->AsProjectile()!=projectile || owner.get()!=actor) return false;
	const auto generation=projectileGeneration;
	if (auto [it,inserted]=pendingProjectiles.emplace(handle,blocker); !inserted)
		return it->second==blocker;
	struct Reservation {
		blockHandler& self;
		RE::ObjectRefHandle handle;
		std::uint64_t generation;
		bool accepted{};
		~Reservation() {
			if (!accepted && self.projectileGeneration==generation) self.pendingProjectiles.erase(handle);
		}
	} reservation{*this,handle,generation};
	const auto current=[&] {
		auto ref=handle.get();
		if (generation!=projectileGeneration || !CombatRuntime::get().ready() ||
			!ref || ref->AsProjectile()!=projectile || blocker.get().get()!=actor ||
			actor->IsDeleted() || actor->IsDisabled() || !actor->Is3DLoaded() || Utils::Actor::isDead(actor) ||
			projectile->IsDeleted() || projectile->IsDisabled()) return false;
		const auto& rt=projectile->GetProjectileRuntimeData();
		return !rt.flags.any(RE::Projectile::Flags::kDestroyed) && !rt.flags.any(RE::Projectile::Flags::kFading)
			&& rt.shooter.get().get()!=actor;
	};
	if (!current() || combat::inIFrame(actor) || !current()) return false;
	const bool player=actor->IsPlayerRef();
	const bool forced=getIsForcedTimedBlocking(actor) || getIsForcedPerfectBlocking(actor);
	if (!current() || (!forced && (!player || !actor->IsBlocking() || !isInBlockAngle(actor,projectile)))) return false;
	const bool parry=settings::bTimedBlockProjectileToggle && (forced || getIsPcTimedBlocking());
	if (!parry && !settings::bBlockProjectileToggle) return false;
	const auto& rt=projectile->GetProjectileRuntimeData();
	float cost=0;
	if (missile) {
		if (!rt.spell) return false;
		if (!forced) cost=rt.spell->CalculateMagickaCost(actor);
	} else {
		if (!rt.weaponSource && !rt.ammoSource) return false;
		if (!forced && rt.weaponSource) cost+=rt.weaponSource->GetAttackDamage();
		if (!forced && rt.ammoSource) cost+=rt.ammoSource->data.damage;
	}
	if (!std::isfinite(cost) || cost<0 || !current()) return false;
	auto values=actor->AsActorValueOwner();
	if (!values) return false;
	const float pool=cost>0 ? values->GetActorValue(RE::ActorValue::kMagicka) : 0;
	if (!std::isfinite(pool) || !current()) return false;
	const bool affordable=pool>=cost;
	// A timed block without enough magicka absorbs the projectile without reflecting it.
	if (!affordable && !parry) return false;
	const float xp=parry ? settings::fTimedBlockProjectileExp : settings::fBlockProjectileExp;
	if (!queueProjectileBlock(actor,projectile,parry && affordable,xp)) return false;
	reservation.accepted=true;
	if (affordable && cost>0) Utils::Actor::damageav(actor,RE::ActorValue::kMagicka,cost);
	if (player && parry && current()) OnPcSuccessfulTimedBlock();
	return true;
}

bool blockHandler::queueProjectileBlock(RE::Actor* actor, RE::Projectile* projectile, bool deflect, float experience)
{
	if (!actor || !projectile) return false;
	// Havok still owns the collision collector on this stack; mutate projectiles after returning to the owner update.
	const auto projectileHandle = projectile->GetHandle();
	const auto originalShooter=projectile->GetProjectileRuntimeData().shooter;
	return CombatRuntime::get().schedule(0,[this,projectileHandle,actorHandle=actor->GetHandle(),originalShooter,deflect,experience,generation=projectileGeneration] {
#if VC_COMBAT_TRACE
		VC_TRACE_SCOPE(CombatTrace::EventKind::ProjectileApply, 0, CombatRuntime::get().session());
#endif
		if (generation != projectileGeneration) return;
		struct Cleanup {
			blockHandler& owner; RE::ObjectRefHandle handle; std::uint64_t generation;
			~Cleanup() { if (generation == owner.projectileGeneration) owner.pendingProjectiles.erase(handle); }
		} cleanup{*this,projectileHandle,generation};
		auto projectileRef = projectileHandle.get();
		auto actorRef = actorHandle.get();
		const auto actorCurrent = [&] {
			if (generation != projectileGeneration || !actorRef) return false;
			auto current = actorHandle.get();
			return current && current.get() == actorRef.get() && !current->IsDeleted() &&
				!current->IsDisabled() && current->Is3DLoaded() && !Utils::Actor::isDead(current.get());
		};
		auto* target = projectileRef ? projectileRef->AsProjectile() : nullptr;
		if (!actorCurrent() || !target || target->IsDeleted() || target->IsDisabled()) return;
		if (target->GetProjectileRuntimeData().flags.any(RE::Projectile::Flags::kDestroyed) ||
			target->GetProjectileRuntimeData().flags.any(RE::Projectile::Flags::kFading)) return;
		if (!target->Is3DLoaded() || target->GetProjectileRuntimeData().shooter!=originalShooter) return;
		if (!deflect || !combat::validVelocity(target->GetProjectileRuntimeData().linearVelocity)) {
			RE::Offset::destroyProjectile(target);
		} else {
			if (!ValhallaUtils::resetProjectileOwner(target,actorRef.get())) return;
			auto current = projectileHandle.get();
			if (!actorCurrent() || !current || current->AsProjectile()!=target || target->IsDeleted() ||
				target->IsDisabled() || !target->Is3DLoaded()) return;
			const auto& flags = target->GetProjectileRuntimeData().flags;
			if (flags.any(RE::Projectile::Flags::kDestroyed) || flags.any(RE::Projectile::Flags::kFading)) return;
			auto shooter=originalShooter.get();
			if (shooter && !shooter->IsDeleted() && !shooter->IsDisabled() && shooter->Is3DLoaded())
				ValhallaUtils::RetargetProjectile(target,shooter.get());
			else ValhallaUtils::ReflectProjectile(target);
		}
		if (!actorCurrent()) return;
		if (actorRef->IsPlayerRef()) if (auto player=RE::PlayerCharacter::GetSingleton()) player->AddSkillExperience(RE::ActorValue::kBlock,experience);
		if (!actorCurrent()) return;
		if (actorRef->IsBlocking()) actorRef->NotifyAnimationGraph("BlockHitStart");
		if (!actorCurrent()) return;
		playBlockEffects(actorRef.get(),nullptr,blockType::timed);
	}) != 0;
}

#pragma region Process Block
void blockHandler::processPhysicalBlock(RE::Actor* blocker, RE::Actor* aggressor, REX::EnumSet<RE::HitData::Flag, std::uint32_t> a_hitFlag, RE::HitData& hitData)
{
	if (settings::bBlockStaminaToggle) {
		processStaminaBlock(blocker, aggressor, a_hitFlag, hitData);
	}
}


/// <returns>The stamina cost multiplier for a stamina block, based on the plugin settings.</returns>
inline float getBlockStaminaCostMult(RE::Actor* blocker, RE::Actor* aggressor, REX::EnumSet<RE::HitData::Flag, std::uint32_t> a_hitFlag)
{

	if (a_hitFlag.any(HITFLAG::kBlockWithWeapon)) {
		//DEBUG("hit blocked with weapon");
		if (blocker->IsPlayerRef()) {
			return settings::fBckWpnStaminaMult_PC_Block_NPC;
		}
		else {
			if (aggressor->IsPlayerRef()) {
				return settings::fBckWpnStaminaMult_NPC_Block_PC;
			}
			else {
				return settings::fBckWpnStaminaMult_NPC_Block_NPC;
			}
		}
	}
	else {
		//DEBUG("hit blocked with shield");
		if (blocker->IsPlayerRef()) {
			return settings::fBckShdStaminaMult_PC_Block_NPC;
		}
		else {
			if (aggressor->IsPlayerRef()) {
				return settings::fBckShdStaminaMult_NPC_Block_PC;
			}
			else {
				return settings::fBckShdStaminaMult_NPC_Block_NPC;
			}
		}
	}
}

void blockHandler::processStaminaBlock(RE::Actor* a_blocker, RE::Actor* a_aggressor, REX::EnumSet<RE::HitData::Flag, std::uint32_t> a_hitFlag, RE::HitData& a_hitData)
{
	using HITFLAG = RE::HitData::Flag;	
	float staminaDamage = a_hitData.totalDamage;

	inlineUtils::offsetRealDamage(staminaDamage, a_aggressor, a_blocker);
	float staminaDamageMult = getBlockStaminaCostMult(a_blocker, a_aggressor, a_hitFlag);
	staminaDamage *= staminaDamageMult;
	float targetStamina = a_blocker->AsActorValueOwner()->GetActorValue(RE::ActorValue::kStamina);

	//check whether there's enough stamina to block incoming attack
	if (targetStamina < staminaDamage) {
		if (settings::bGuardBreak) {
			if (a_hitFlag.any(HITFLAG::kPowerAttack)) {
				reactionHandler::triggerStagger(a_aggressor, a_blocker, reactionHandler::kLarge);
			}
			else {
				reactionHandler::triggerStagger(a_aggressor, a_blocker, reactionHandler::kMedium);
			}
		}
			a_hitData.totalDamage *= staminaDamage > 0 ? 1.0f - std::clamp(targetStamina / staminaDamage, 0.0f, 1.0f) : 0.0f;
		
		Utils::Actor::damageav(a_blocker, RE::ActorValue::kStamina,targetStamina);
		debuffHandler::GetSingleton()->initStaminaDebuff(a_blocker); //initialize debuff for the failed blocking attempt
	}
	else {
		a_hitData.totalDamage = 0;
		Utils::Actor::damageav(a_blocker, RE::ActorValue::kStamina,
			staminaDamage);
	}
		staminaHandler::checkStamina(a_blocker);
}
bool blockHandler::getIsPcTimedBlocking() {
	return isPcTimedBlocking;
}

bool blockHandler::getIsPcPerfectBlocking() {
	//bool ret = isTimedBlockElapsedTimeLessThan(settings::uPerfectBlockAccum);
	//return ret;
	return isPcHot && pcPerfectBlockCountdown == 0;
}

void blockHandler::resetPcPerfectBlockCountdown() {
	pcPerfectBlockCountdown = settings::uPerfectBlockAccum;
}

bool blockHandler::getIsForcedTimedBlocking(RE::Actor* a_actor)
{
	bool ret = false;
	return (Utils::Actor::getGraphVariable(ret, a_actor, gv_bool_force_timed_blocking) && ret);
}

bool blockHandler::getIsForcedPerfectBlocking(RE::Actor* a_actor)
{
	bool ret = false;
	return (Utils::Actor::getGraphVariable(ret, a_actor, gv_bool_force_perfect_blocking) && ret);
}


bool blockHandler::processMeleeTimedBlock(RE::Actor* a_blocker, RE::Actor* a_attacker, bool a_forced, bool a_forcedPerfect) {
#if VC_COMBAT_TRACE
	VC_TRACE_SCOPE(CombatTrace::EventKind::TimedBlock, 0, CombatRuntime::get().session());
#endif
	const BlockActor blocker(a_blocker), attacker(a_attacker);
	const auto current = [&] { return blocker.current(a_blocker) && attacker.current(a_attacker); };
	if (!current() || !isInBlockAngle(a_blocker, a_attacker)) return false;

	if (!a_forced && !a_forcedPerfect) { // perform checks if it's not forced
		if (!a_blocker->IsPlayerRef()) return false;
		if (!getIsPcTimedBlocking()) return false;
		if (!Utils::Actor::canBlock(a_blocker)) return false;
	}

	if (ValorCompatibility::get_perilous_state(a_attacker) > ValorCompatibility::PERILOUS_TYPE::yellow) {
		return false;
	}

	if (!current()) return true;
	bool isPerfectblock = a_forcedPerfect || (a_blocker->IsPlayerRef() && this->getIsPcPerfectBlocking());

	if (a_blocker->IsPlayerRef()) {
		if (isPerfectblock) {
			resetPcPerfectBlockCountdown();
		}
		else {
			if (pcPerfectBlockCountdown > 0) --pcPerfectBlockCountdown;
			isPcHot = true;
			pcHotTimer = 3.f;
		}
		OnPcSuccessfulTimedBlock();
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (pc) {
			pc->AddSkillExperience(RE::ActorValue::kBlock, settings::fTimedBlockMeleeExp);
		}
	}
	
	float reflectedDamage = 0;
	if (!current()) return true;
	auto blockerWeapon = Utils::Actor::getWieldingWeapon(a_blocker);
	if (blockerWeapon) {
		reflectedDamage = blockerWeapon->GetAttackDamage();//get attack damage of blocker's weapon
	} else {
		reflectedDamage = a_blocker->CalcUnarmedDamage();
	}
	inlineUtils::offsetRealDamage(reflectedDamage, a_blocker, a_attacker);
	float stunDmg = reflectedDamage;
	stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::timedBlock, nullptr, a_blocker, a_attacker, stunDmg);
	if (!current()) return true;


	if (isPerfectblock) {
		playBlockEffects(a_blocker, a_attacker, blockType::perfect);
	} else {
		playBlockEffects(a_blocker, a_attacker, blockType::timed);
	}

	if (!current()) return true;
	if (isPerfectblock) {//stagger opponent immediately on perfect block.
		//reactionHandler::triggerRecoil(a_attacker, reactionHandler::reactionType::kLarge);
		reactionHandler::triggerStagger(a_blocker, a_attacker, reactionHandler::reactionType::kMedium);
		if (!blocker.current(a_blocker)) return true;
		debuffHandler::GetSingleton()->stopDebuff(a_blocker);
		if (!blocker.current(a_blocker)) return true;
		Utils::Actor::refillActorValue(a_blocker, RE::ActorValue::kStamina); //perfect blocking completely restores actor value.
	}
	else {
		RE::HitData hitData;
		RE::InventoryEntryData* attackerWeapon = a_attacker->GetAttackingWeapon();
		
		hitData.Populate(a_attacker, a_blocker, attackerWeapon);
		if (!current()) return true;
		Utils::Actor::damageav(a_blocker, RE::ActorValue::kStamina,
			hitData.totalDamage * getBlockStaminaCostMult(a_blocker, a_attacker, hitData.flags) * settings::fTimedBlockStaminaCostMult);
		if (!blocker.current(a_blocker)) return true;
		staminaHandler::checkStamina(a_blocker);
		
	}

	if (!blocker.current(a_blocker)) return true;
	if (EldenCounterCompatibility::on) {
		EldenCounterCompatibility::triggerCounter(a_blocker);
	}
	
	if (blocker.current(a_blocker)) a_blocker->NotifyAnimationGraph("BlockHitStart");

	return true;
}
bool blockHandler::processMeleeTackle(RE::Actor* a_tackler, RE::Actor* a_attacker) {
#if VC_COMBAT_TRACE
	VC_TRACE_SCOPE(CombatTrace::EventKind::Tackle, 0, CombatRuntime::get().session());
#endif
	if (!a_tackler || !a_attacker || !a_tackler->IsPlayerRef()) {
		return false;
	}

	if (!isPcTackling) {
		return false;
	}
	
	if (!Utils::Actor::isPowerAttacking(a_tackler)) { //tackle only happens in power attacks.
		return false;
	}

	const BlockActor tackler(a_tackler), attacker(a_attacker);
	if (!tackler.current(a_tackler) || !attacker.current(a_attacker)) return false;
	a_attacker->NotifyAnimationGraph("recoillargestart");
	if (tackler.current(a_tackler) && attacker.current(a_attacker))
		playBlockEffects(a_tackler, a_attacker, blockHandler::tackle);
	
	return true;
}
PRECISION_API::PreHitCallbackReturn blockHandler::precisionPrehitCallbackFunc(const PRECISION_API::PrecisionHitData& a_precisionHitData) {
#if VC_COMBAT_TRACE
	VC_TRACE_SCOPE(CombatTrace::EventKind::PrecisionPreHit, 0, CombatRuntime::get().session());
#endif
	PRECISION_API::PreHitCallbackReturn ret;
		if (!CombatRuntime::get().ready() || (!settings::bTimedBlockToggle && !settings::bTackleToggle)) {
		return ret;
	}
	auto attacker = a_precisionHitData.attacker;
	if (!attacker) {
		return ret;
	}
	auto target = a_precisionHitData.target;
	if (!target) {
		return ret;
	}
	if (target->GetFormType() != RE::FormType::ActorCharacter) {
		return ret;
	}

	RE::Actor* targetActor = target->As<RE::Actor>();
	if (!targetActor || attacker==targetActor) return ret;
	combat::MeleeContact contact(attacker,targetActor);
	if (contact.duplicate) { ret.bIgnoreHit=true; return ret; }
	combat::ActorPin source(attacker), victim(targetActor);
	if (!source.current() || !victim.current() || combat::inIFrame(targetActor)) return ret;

	if (settings::bTimedBlockToggle 
		&& blockHandler::GetSingleton()
		->processMeleeTimedBlock(targetActor, attacker, 
			blockHandler::GetSingleton()->getIsForcedTimedBlocking(targetActor), 
			blockHandler::GetSingleton()->getIsForcedPerfectBlocking(targetActor))) {
		ret.bIgnoreHit = true;
		return ret;
	}
	if (settings::bTackleToggle && source.current() && victim.current() && targetActor->AsActorState()
		&& targetActor->AsActorState()->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone) {
		if (blockHandler::GetSingleton()->processMeleeTackle(targetActor, attacker)) {
			ret.bIgnoreHit = true;
		}
	} 

	return ret;
}
#pragma endregion

void blockHandler::playBlockSFX(RE::Actor* blocker, blockType blockType, bool blockedWithWeapon) {
	if (blockedWithWeapon) {
		switch (blockType) {
		case blockType::guardBreaking:
			ValhallaUtils::playSound(blocker, data::soundParryWeapon_gb, settings::fTimedBlockSFXVolume);
			break;
		case blockType::perfect:
			ValhallaUtils::playSound(blocker, data::soundParryWeapon_perfect, settings::fTimedBlockSFXVolume);
			break;
		case blockType::timed:
			ValhallaUtils::playSound(blocker, data::soundParryWeapon, settings::fTimedBlockSFXVolume);
			break;
		case blockType::tackle:
			ValhallaUtils::playSound(blocker, data::soundParryWeapon, settings::fTimedBlockSFXVolume);
			break;
		}
	}
	else {
		switch (blockType) {
		case blockType::guardBreaking:
			ValhallaUtils::playSound(blocker, data::soundParryShield_gb, settings::fTimedBlockSFXVolume);
			break;
		case blockType::perfect:
			ValhallaUtils::playSound(blocker, data::soundParryShield_perfect, settings::fTimedBlockSFXVolume);
			break;
		case blockType::timed:
			ValhallaUtils::playSound(blocker, data::soundParryShield, settings::fTimedBlockSFXVolume);
			break;
		case blockType::tackle:
			ValhallaUtils::playSound(blocker, data::soundParryWeapon, settings::fTimedBlockSFXVolume);
			break;
		}
	}
}
void blockHandler::playBlockVFX(RE::Actor* blocker, blockType blockType, bool blockedWithWeapon){
	const BlockActor owner(blocker);
	if (!owner.current(blocker) || !data::BlockFX) return;
	auto blockFXNode = RE::Offset::PlaceAtMe(blocker, data::BlockFX, 1, false, false);
	if (!blockFXNode || owner.session != CombatRuntime::get().session()) return;
	const auto handle = blockFXNode->GetHandle();
	const auto anchor = handle.get();
	const auto current = [&] {
		return owner.session == CombatRuntime::get().session() && anchor.get() == blockFXNode &&
			handle.get().get() == blockFXNode && !anchor->IsDeleted();
	};
	if (!current()) return;
	std::string node;
	if (blockedWithWeapon) {
		node = "WEAPON";
	} else {
		node = "SHIELD";
	}
	if (owner.current(blocker) && anchor->MoveToNode(blocker, node)) {
		auto spawn = [&](RE::TESForm* effect) {
			if (effect && current() && owner.current(blocker))
				RE::Offset::PlaceAtMe(anchor.get(), effect, 1, false, false);
		};
		spawn(data::BlockSpark);
		spawn(data::BlockSparkFlare);
		if (blockType == blockType::guardBreaking || blockType == blockType::perfect)
			spawn(data::BlockSparkRing);
	}
	if (current()) anchor->SetDelete(true);
}
void blockHandler::playBlockScreenShake(RE::Actor* blocker, blockType blockType) {
	auto* player = RE::PlayerCharacter::GetSingleton();
	if (!player) return;
	switch (blockType) {
	case blockType::guardBreaking:RE::Offset::shakeCamera(1.7, player->GetPosition(), 0.8f); break;
	case blockType::timed: RE::Offset::shakeCamera(1.5, player->GetPosition(), 0.3f); break;
	case blockType::perfect: RE::Offset::shakeCamera(1.5, player->GetPosition(), 0.4f); break;
	}
}

void blockHandler::playBlockSlowTime(blockType blockType) {
	float slowDuration = 0.0f;
	switch (blockType) {
	case blockType::timed:
	case blockType::tackle:
		slowDuration = settings::fTimedBlockSlowTime_Timed;
		break;
	case blockType::guardBreaking:
	case blockType::perfect:
		slowDuration = settings::fTimedBlockSlowTime_Perfect;
		break;
	}
	if (slowDuration == 0) {
		return;
	}
	inlineUtils::slowTime(slowDuration, 0.1f);
}

void blockHandler::playBlockEffects(RE::Actor* blocker, RE::Actor* attacker, blockType blockType) {
	const BlockActor owner(blocker), opponent(attacker);
	const auto current = [&] { return owner.current(blocker) && (!attacker || opponent.current(attacker)); };
	if (!current()) return;
	bool shieldEquipped = RE::Offset::getEquippedShield(blocker);
	if (settings::bTimeBlockSFX) {
		playBlockSFX(blocker, blockType, !shieldEquipped);
		if (!current()) return;
	}
	if (settings::bTimedBlockScreenShake
		&&(blocker->IsPlayerRef() || (attacker && attacker->IsPlayerRef()))) {
		playBlockScreenShake(blocker, blockType);
		if (!current()) return;
	}

	if (settings::bTimedBlockSlowTime
		&&((attacker && attacker->IsPlayerRef()) || blocker->IsPlayerRef())) {
		playBlockSlowTime(blockType);
		if (!current()) return;
	}
	switch (settings::uTimedBlockSparkType) {
	case 0:
		if (blockType == blockType::tackle) {
			playBlockVFX(attacker, blockType, true);
		} else {
			playBlockVFX(blocker, blockType, !shieldEquipped);
		}
		break;
	case 1:
		if (blockType == blockType::tackle) {
			MaxsuBlockSpark::blockSpark::playPerfectBlockSpark(attacker);
		} else {
			MaxsuBlockSpark::blockSpark::playPerfectBlockSpark(blocker);
		}
		break;
	}
}

void blockHandler::EldenCounterCompatibility::attemptInit()
{
	logger::info("Initializing Elden Counter compatibility");
	ec_triggerSpell = RE::TESDataHandler::GetSingleton()->LookupForm<RE::SpellItem>(0x801, "EldenCounter.esp");
	if (!ec_triggerSpell) {
		logger::info("EldenCounter.esp not found");
		on = false;
	} else {
		logger::info("found Elden Counter plugin; compatibility enabled.");
		EldenCounterCompatibility::readSettings();
		on = true;
	}
}

inline void blockHandler::EldenCounterCompatibility::triggerCounter(RE::Actor* a_actor)
{
	if (!a_actor || !ec_triggerSpell || !CombatRuntime::get().ready() || a_actor->HasSpell(ec_triggerSpell)) {
		return;
	}
	if (!a_actor->AddSpell(ec_triggerSpell)) return;
	OwnedEffects::add(a_actor,OwnedEffects::counter);
	ownedActors[a_actor->GetHandle()]=++generation;
	async_removeECTriggerSpell(a_actor);
}

void blockHandler::EldenCounterCompatibility::async_removeECTriggerSpell(RE::Actor* a_actor)
{
	if (!a_actor) return;
	const auto handle=a_actor->GetHandle();
	const auto instance=ownedActors.at(handle);
	CombatRuntime::get().schedule(ec_Time, [handle,instance] {
		const auto it=ownedActors.find(handle);
		if (it==ownedActors.end() || it->second!=instance) return;
		ownedActors.erase(it);
		auto actor = handle.get();
		if (actor && ec_triggerSpell) { actor->RemoveSpell(ec_triggerSpell); OwnedEffects::remove(actor.get(),OwnedEffects::counter); }
	});
	
}

void blockHandler::EldenCounterCompatibility::reset()
{
	const auto pending=std::exchange(ownedActors,{});
	for (const auto& [handle,instance] : pending) { auto actor = handle.get(); if (actor && ec_triggerSpell) { actor->RemoveSpell(ec_triggerSpell); OwnedEffects::remove(actor.get(),OwnedEffects::counter); } }
}

void blockHandler::EldenCounterCompatibility::readSettings()
{
	logger::info("EldenCounter compatibility: reading settings...");
	CSimpleIniA ini;
#define SETTINGFILE_PATH "Data\\SKSE\\Plugins\\EldenCounter.ini"
	ini.LoadFile(SETTINGFILE_PATH);
		const auto seconds = ini.GetDoubleValue("General", "Time", 0.5);
		ec_Time = std::isfinite(seconds) ? static_cast<float>(std::clamp(seconds, 0.0, 60.0)) : 0.5f;
	logger::info("EldenCounter compatibilty: settings loaded.");
}

/// <summary>
/// Get the Valor perilous state of A_ACTOR. This function may be called even when Valor isn't enabled, which will
/// result in a return value of 0.
/// </summary>
blockHandler::ValorCompatibility::PERILOUS_TYPE blockHandler::ValorCompatibility::get_perilous_state(RE::Actor* a_actor)
{
	int gv;
	if (a_actor->GetGraphVariableInt(gv_int_perilous_attack_type, gv)) {
		return static_cast<PERILOUS_TYPE>(gv);
	}
	return PERILOUS_TYPE::none;
}
