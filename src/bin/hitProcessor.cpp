#include "include/hitProcessor.h"
#include "include/attackHandler.h"
#include "include/stunHandler.h"
#include "include/balanceHandler.h"
#include "include/executionHandler.h"
#include "include/settings.h"
#include "include/reactionHandler.h"
#include "include/AI.h"
#include "include/Utils.h"
#include "include/events.h"
#include "include/CombatTrace.h"
void hitProcessor::processHit(RE::Actor* a_aggressor, RE::Actor* a_victim, RE::HitData& a_hitData) {
	if (!a_aggressor || !a_victim || !CombatRuntime::get().ready()) return;
	const auto session=CombatRuntime::get().session();
	combat::ActorPin attacker(a_aggressor), victim(a_victim);
	const auto current=[&] {
		return session==CombatRuntime::get().session() && attacker.current() && victim.current();
	};
	if (!current() || combat::inIFrame(a_victim)) return;
#if VC_COMBAT_TRACE
	VC_TRACE_SCOPE(CombatTrace::EventKind::HitProcessing, a_aggressor->GetHandle().native_handle(), CombatRuntime::get().session());
	VC_TRACE_EVENT(CombatTrace::EventKind::Hit, a_aggressor->GetHandle().native_handle(), CombatRuntime::get().session());
#endif
	animEventHandler::flush();
	if (!current() || (a_hitData.weapon && !a_hitData.weapon->IsMelee() &&
		!a_hitData.flags.any(RE::HitData::Flag::kBash))) return;
	//offset damage from hitdata, based on player difficulty setting.
	float realDamage = a_hitData.totalDamage;
	inlineUtils::offsetRealDamage(realDamage, a_aggressor, a_victim);
	auto hitFlag = a_hitData.flags;
	using HITFLAG = RE::HitData::Flag;
	const bool victimExhausted = attackHandler::enabledFor(a_victim) && debuffHandler::GetSingleton()->isInDebuff(a_victim);
	if (victimExhausted) reactionHandler::triggerStagger(a_aggressor, a_victim, reactionHandler::kLargest);
	if (!current()) return;
	if (hitFlag.any(HITFLAG::kBlocked)) {
		blockHandler::GetSingleton()->processPhysicalBlock(a_victim, a_aggressor, hitFlag, a_hitData);
		if (current() && settings::bBlockedHitRegenStamina && attackHandler::enabledFor(a_aggressor)) {
			if (!hitFlag.any(HITFLAG::kBash) && !hitFlag.any(HITFLAG::kPowerAttack)) {
				attackHandler::GetSingleton()->OnLightHit(a_aggressor);
			}
		}
		return;
	}
	if ((!a_hitData.weapon || a_hitData.weapon->IsMelee()) && std::isfinite(a_hitData.totalDamage) && a_hitData.totalDamage>0)
		a_hitData.totalDamage*=executionHandler::GetSingleton()->openingDamageMultiplier(a_victim);

	//bash hit
	if (hitFlag.any(HITFLAG::kBash)) {
		if (hitFlag.any(HITFLAG::kPowerAttack)) {
			stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::powerBash, nullptr, a_aggressor, a_victim, 0);
		}
		else {
			stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::bash, nullptr, a_aggressor, a_victim, 0);
		}
		return;
	}

	//from this point on the hit can only be unblocked melee hit.
	if (attackHandler::enabledFor(a_aggressor) && !hitFlag.any(HITFLAG::kPowerAttack)) {
		attackHandler::GetSingleton()->OnLightHit(a_aggressor);
	}
	if (!current()) return;
	if (victimExhausted) {
		Utils::Actor::restoreav(a_victim, RE::ActorValue::kStamina, a_victim->AsActorValueOwner()->GetPermanentActorValue(RE::ActorValue::kStamina) * settings::fMeleeRewardLightHit_Percent);
	}

	if (!current()) return;
	if (hitFlag.any(HITFLAG::kPowerAttack)) {
		bool b;
		//TODO:redo stun damage for elden counter
		if (a_aggressor->GetGraphVariableBool(data::GraphBool_IsGuardCountering, b) && b) {
			stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::counterAttack, a_hitData.weapon, a_aggressor, a_victim, realDamage);
		} else {
			stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::powerAttack, a_hitData.weapon, a_aggressor, a_victim, realDamage);
		}
	}
	else {
		stunHandler::GetSingleton()->processStunDamage(stunHandler::STUNSOURCE::lightAttack, a_hitData.weapon, a_aggressor, a_victim, realDamage);
	}
	if (current() && std::isfinite(realDamage) && realDamage>0)
		executionHandler::GetSingleton()->tryAutomatic(a_aggressor,a_victim);

}
