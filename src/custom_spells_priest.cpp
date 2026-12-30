/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "custom_spells_common.h"
#include "Containers.h"
#include "TemporarySummon.h"
#include "AllCreatureScript.h"

// ============================================================
//  Concept revision of 2026-10-08 (share-public custom-spells/09):
//  the ids of the new priest spells and creatures. File-local on
//  purpose - custom_spells_common.h is not touched in this round.
// ============================================================
namespace
{
    // Holy
    constexpr uint32 SPELL_PRI_HOLY_REDEMPTION        = 900938; // marker
    constexpr uint32 SPELL_PRI_HOLY_REDEMPTION_BUFF   = 900939; // +50 % x3
    constexpr uint32 SPELL_PRI_HOLY_REDEMPTION_CD     = 900940; // 5 min
    constexpr uint32 SPELL_PRI_HOLY_NOVA_KINDLE       = 900942; // marker
    constexpr uint32 SPELL_PRI_HOLY_KINDLED_FIRE      = 900943; // +50 % / stack
    constexpr uint32 NPC_REDEMPTION_GUARDIAN          = 900964;

    // Shadow
    constexpr uint32 SPELL_PRI_SHADOW_SOUL_FEAST      = 900972; // marker
    constexpr uint32 SPELL_PRI_SHADOW_SOUL_FEAST_BUFF = 900973; // +1 % Shadow
    constexpr uint32 SPELL_PRI_SHADOW_FREE_FLAY       = 900974;
    constexpr uint32 SPELL_PRI_SHADOW_TENTACLES       = 900975; // marker
    constexpr uint32 SPELL_PRI_SHADOW_TENTACLE_LASH   = 900976;
    constexpr uint32 NPC_LESSER_TENTACLE              = 900999;

    // stock spells
    constexpr uint32 SPELL_SHADOWFORM                 = 15473;
    constexpr uint32 SPELL_SOR_IMMUNITY               = 62371; // see 27795
    constexpr uint32 SPELL_LIGHTWELL_CHARGES          = 59907;
    constexpr uint32 SPELL_LIGHTWELL_RENEW_R1         = 7001;

    // "dmg dependent on paragon lvl": the DK concept's formula
    constexpr int32 PARAGON_DAMAGE_BASE               = 666;
    constexpr int32 PARAGON_DAMAGE_PER_LEVEL          = 5;

    constexpr float HOLY_FIRE_PROC_RANGE              = 30.0f;
    constexpr float ATONEMENT_RANGE                   = 30.0f;
    constexpr uint32 ATONEMENT_PCT                    = 10;
    constexpr float LIGHTWELL_RANGE                   = 20.0f;
    constexpr float LIGHTWELL_HEAL_BELOW_PCT          = 90.0f;
    constexpr int32 REDEMPTION_EXTRA_MS               = 10000;
    constexpr uint32 REDEMPTION_GUARDIAN_GRACE_MS     = 1000;
    constexpr int32 REDEMPTION_HEALTH_PCT             = 50;
    constexpr uint32 REDEMPTION_MANA_PCT              = 50;
    constexpr uint8 SOUL_FEAST_MAX_STACKS             = 30; // the aura's CumulativeAura
    constexpr float FREE_FLAY_RANGE                   = 30.0f;
    constexpr uint32 TENTACLE_LIFETIME_MS             = 15000;
    constexpr uint32 TENTACLE_LIMIT                   = 10;
    constexpr uint32 TENTACLE_FIRST_LASH_MS           = 500;
    constexpr uint32 TENTACLE_LASH_INTERVAL_MS        = 2000;
    constexpr float TENTACLE_LASH_RANGE               = 15.0f;

    int32 ParagonDamage(Player* player)
    {
        return PARAGON_DAMAGE_BASE
            + PARAGON_DAMAGE_PER_LEVEL * int32(GetParagonLevel(player));
    }

    // A random living enemy within `range` of `origin` that is already in
    // combat (an idle mob is never pulled), that the player may attack and
    // sees.
    Unit* SelectRandomEngagedEnemy(WorldObject* origin, Player* player,
        float range)
    {
        std::list<Unit*> enemies;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(origin, player, range);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(origin, enemies, check);
        Cell::VisitObjects(origin, searcher, range);

        enemies.remove_if([player](Unit* enemy)
        {
            return !enemy->IsAlive() || !enemy->IsInCombat()
                || !player->IsValidAttackTarget(enemy)
                || !player->IsWithinLOSInMap(enemy);
        });

        if (enemies.empty())
            return nullptr;

        return Acore::Containers::SelectRandomContainerElement(enemies);
    }

    // The priest and the players of his group, each once.
    std::vector<Player*> PriestAndGroup(Player* priest)
    {
        std::vector<Player*> players = { priest };
        if (Group* group = priest->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref;
                ref = ref->next())
                if (Player* member = ref->GetSource())
                    if (member != priest)
                        players.push_back(member);
        return players;
    }

    // The Lightwell Renew rank of a Lightwell (spell_pri_lightwell), or 0.
    uint32 LightwellRenewFor(uint32 entry)
    {
        switch (entry)
        {
            case 31897: return 7001;    // Lightwell rank 1
            case 31896: return 27873;
            case 31895: return 27874;
            case 31894: return 28276;
            case 31893: return 48084;
            case 31883: return 48085;   // rank 6
            default:    return 0;
        }
    }

    // Spirit of Redemption (900938) between the death and the end of the
    // spirit form, per priest.
    class RedemptionState : public DataMap::Base
    {
    public:
        GuidVector Enemies;     // fought the priest when he died
        ObjectGuid Guardian;
        bool Empowered = false; // this spirit form is the passive's
        bool Resurrect = false; // it ran out: no death, the priest returns
    };

    RedemptionState* GetRedemption(Player* priest)
    {
        return priest->CustomData.GetDefault<RedemptionState>(
            "mod_custom_spells_redemption");
    }
}

// ============================================================
//  PRIEST DISCIPLINE
// ============================================================

// ============================================================
//  900900: Shields explode on breaking/fading
//  Hooked on Power Word: Shield (all ranks via -17).
//  AfterEffectRemove: if the shield expires (fade) or is consumed
//  by damage, the explosion 900903 goes off at the shielded unit's
//  spot. Concept revision 2026-10-08 ("dmg depended on paragon
//  lvl"): the explosion deals 666 + 5 x the priest's Paragon level
//  Holy damage to every enemy within 10 yd (was: the shield's
//  absorption, dealt directly), broken or faded alike.
// ============================================================
class spell_custom_pri_shield_explode : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_shield_explode);

    void HandleRemove(AuraEffect const* /*aurEff*/, AuraEffectHandleModes /*mode*/)
    {
        Unit* target = GetTarget();
        if (!target)
            return;

        Unit* caster = GetCaster();
        if (!caster)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!player->HasAura(SPELL_PRI_DISC_SHIELD_EXPLODE))
            return;

        if (!g_CustomSpellsEnabled)
            return;

        AuraRemoveMode removeMode = GetTargetApplication()->GetRemoveMode();

        // Only explode on expire (fade) or absorb-depleted (enemy spell broke it)
        if (removeMode != AURA_REMOVE_BY_EXPIRE &&
            removeMode != AURA_REMOVE_BY_ENEMY_SPELL &&
            removeMode != AURA_REMOVE_BY_DEFAULT)
            return;

        SpellInfo const* explosion = sSpellMgr->GetSpellInfo(
            SPELL_PRI_DISC_EXPLODE_HELPER);
        if (!explosion)
            return;

        // dest-centred helper (10 yd), aimed at the shielded unit's spot
        SpellCastTargets targets;
        targets.SetDst(*target);
        CustomSpellValues values;
        values.AddSpellMod(SPELLVALUE_BASE_POINT0, ParagonDamage(player));
        player->CastSpell(targets, explosion, &values, TRIGGERED_FULL_MASK);
    }

    void Register() override
    {
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_shield_explode::HandleRemove,
            EFFECT_0, SPELL_AURA_SCHOOL_ABSORB, AURA_EFFECT_HANDLE_REAL);
    }
};

// ============================================================
//  900902: Weakened Soul lasts only 5 sec
//  Concept: "weakened soul only 5 sec cd". AuraScript on Weakened
//  Soul (6788) itself: whoever's Power Word: Shield put it on
//  whichever unit, when its caster has the passive it lasts 5 sec.
//  (The old hook halved the CASTER's own Weakened Soul after the
//  cast - a shield on anyone else kept the full 15 sec.)
// ============================================================
class spell_custom_pri_weakened_soul_cd : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_weakened_soul_cd);

    void HandleApply(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Unit* caster = GetCaster();
        if (!caster || !g_CustomSpellsEnabled
            || !caster->HasAura(SPELL_PRI_DISC_WEAKENED_SOUL_CD))
            return;

        Aura* weakenedSoul = GetAura();
        if (weakenedSoul->GetMaxDuration() > WEAKENED_SOUL_SHORT_MS)
        {
            weakenedSoul->SetMaxDuration(WEAKENED_SOUL_SHORT_MS);
            weakenedSoul->SetDuration(WEAKENED_SOUL_SHORT_MS);
        }
    }

    void Register() override
    {
        AfterEffectApply += AuraEffectApplyFn(
            spell_custom_pri_weakened_soul_cd::HandleApply, EFFECT_0,
            SPELL_AURA_MECHANIC_IMMUNITY, AURA_EFFECT_HANDLE_REAL);
    }
};

// ============================================================
//  900904: Atonement (2026-10-08)
//  Concept: "heals the lowest % health ally in 30y range by 10% of
//  your damage"; the third list (2026-10-31) says "of your holy
//  damage". Proc aura (spell_proc: melee, ranged, spell and periodic
//  damage done, triggered damage included, Holy school only): 10 % of each hit
//  (after absorbs) heals the injured player of the priest's group -
//  the priest included - with the lowest health percentage within
//  30 yd of the priest. Logged under 900904, no healing bonuses on
//  top; nobody injured, no heal.
// ============================================================
class spell_custom_pri_atonement : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_atonement);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Player* priest = GetTarget()->ToPlayer();
        DamageInfo* damageInfo = eventInfo.GetDamageInfo();
        if (!priest || !priest->IsAlive() || !damageInfo
            || !g_CustomSpellsEnabled)
            return;

        uint32 const heal = CalculatePct(damageInfo->GetDamage(), ATONEMENT_PCT);
        if (!heal)
            return;

        Player* lowest = nullptr;
        for (Player* ally : PriestAndGroup(priest))
        {
            if (!ally->IsAlive() || ally->IsFullHealth()
                || !priest->IsWithinDistInMap(ally, ATONEMENT_RANGE))
                continue;

            if (!lowest || ally->GetHealthPct() < lowest->GetHealthPct())
                lowest = ally;
        }

        if (!lowest)
            return;

        HealInfo healInfo(priest, lowest, heal, GetSpellInfo(),
            SPELL_SCHOOL_MASK_HOLY);
        priest->HealBySpell(healInfo);
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(spell_custom_pri_atonement::HandleProc,
            EFFECT_0, SPELL_AURA_DUMMY);
    }
};

// ============================================================
//  End Priest Discipline section
// ============================================================

// ============================================================
//  PRIEST HOLY
// ============================================================

// ============================================================
//  900933: Direct heals have a chance to cast Holy Fire
//  Proc aura (spell_proc: direct priest heals, 50 %, no cooldown):
//  Holy Fire (900934, no facing rule, any range) on ONE random enemy
//  within 30 yd of the healed unit. Concept revision 2026-10-08 (was
//  20 %, every enemy within 10 yd, 3 sec cooldown). Only enemies
//  already in combat are picked: a heal out of combat never pulls an
//  idle mob. No internal cooldown - one heal sets off one Holy Fire
//  at most, so even a Circle of Healing on five allies adds about
//  2.5 casts.
// ============================================================
class spell_custom_pri_heal_fire : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_heal_fire);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Unit* caster = GetTarget();
        if (!caster)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        // Must be a Priest spell (SpellFamilyName = 6)
        SpellInfo const* procSpell = eventInfo.GetSpellInfo();
        if (!procSpell || procSpell->SpellFamilyName != SPELLFAMILY_PRIEST_ID)
            return;

        // Filter: only direct heals (not periodic/HoTs)
        // Check that it's a healing spell with direct component
        bool isDirect = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (procSpell->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                procSpell->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT)
            {
                isDirect = true;
                break;
            }
        }
        if (!isDirect)
            return;

        Unit* healTarget = eventInfo.GetActionTarget();
        if (!healTarget)
            return;

        // 900934 = Holy Fire without its facing rule and range, so
        // enemies behind the priest are reached too (bot run 411)
        if (Unit* enemy = SelectRandomEngagedEnemy(healTarget, player,
            HOLY_FIRE_PROC_RANGE))
            player->CastSpell(enemy, SPELL_PRI_HOLY_FIRE_HELPER, true);
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(spell_custom_pri_heal_fire::HandleProc,
            EFFECT_0, SPELL_AURA_DUMMY);
    }
};

// ============================================================
//  900937: Lightwell: Auto Renew (2026-10-08)
//  Concept: "your well of light auto heals allies players around
//  it". The passive's 1-s pulse: each Lightwell of the priest gives
//  its Lightwell Renew to the most injured player of the priest's
//  group (the priest included) within 20 yd of the well and in its
//  sight who is below 90 % health and has no Lightwell Renew of this
//  priest - one renew per well and pulse, one charge each, exactly
//  what a click does (spell_pri_lightwell: the renew is the priest's
//  aura, the well unsummons at 0 charges), without the click's 5-yd
//  reach. Clicking still works.
// ============================================================
class spell_custom_pri_lightwell_auto : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_lightwell_auto);

    void HandlePeriodic(AuraEffect const* /*aurEff*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !g_CustomSpellsEnabled)
            return;

        // a copy: a well that runs out of charges leaves m_Controlled
        std::vector<Creature*> wells;
        for (Unit* controlled : priest->m_Controlled)
            if (controlled->IsAlive() && controlled->IsCreature()
                && LightwellRenewFor(controlled->GetEntry()))
                wells.push_back(controlled->ToCreature());

        for (Creature* well : wells)
            Pulse(priest, well);
    }

    void Pulse(Player* priest, Creature* well)
    {
        Aura* charges = well->GetAura(SPELL_LIGHTWELL_CHARGES);
        uint32 const renew = LightwellRenewFor(well->GetEntry());
        if (!charges || !renew)
            return;

        Player* patient = nullptr;
        for (Player* ally : PriestAndGroup(priest))
        {
            if (!ally->IsAlive() || !ally->IsInMap(well)
                || ally->GetHealthPct() >= LIGHTWELL_HEAL_BELOW_PCT
                || !well->IsWithinDistInMap(ally, LIGHTWELL_RANGE)
                || !well->IsWithinLOSInMap(ally)
                || ally->GetAuraOfRankedSpell(SPELL_LIGHTWELL_RENEW_R1,
                    priest->GetGUID()))
                continue;

            if (!patient || ally->GetHealthPct() < patient->GetHealthPct())
                patient = ally;
        }

        if (!patient)
            return;

        priest->AddAura(renew, patient);
        if (charges->ModCharges(-1))
            if (TempSummon* summon = well->ToTempSummon())
                summon->UnSummon();
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_lightwell_auto::HandlePeriodic, EFFECT_0,
            SPELL_AURA_PERIODIC_DUMMY);
    }
};

// ============================================================
//  900938: Spirit of Redemption: Guardian (2026-10-08)
//  Concept: "on death, summon a guardian that keeps mobs in combat. in
//  your spirit of redemption form, you get +50% haste +50% damage and
//  healing. its duration is extended by 10 seconds. [when] spirit of
//  redemption [ends] you are rezzed and the summon npc despawns (5min
//  cd)". Builds on the core's Spirit of Redemption (talent 20711,
//  Unit::Kill): on a lethal blow the priest becomes the spirit (27827,
//  15 sec) instead of dying, and dies when its aura 176 (27795) ends.
//  With the passive and without the 5-min cooldown 900940:
//  - the passive's death proc (PROC_FLAG_DEATH, before the core's
//    CombatStop) remembers the creatures fighting the priest;
//  - when 27827 lands: +10 sec (25 sec), 900939 (+50 % casting speed,
//    damage and healing) for that time, 900940 (5 min, survives
//    death), and the Redemption Guardian (NPC 900964, a passive decoy
//    with three times a level-80 mob's health) at the priest's spot:
//    every remembered creature is engaged with it, so none resets;
//  - when 27827 runs out the death of 27795 is skipped: the priest
//    stays alive with 50 % health and at least 50 % mana, whatever
//    fought the guardian turns to him, and the guardian despawns.
//  Without the talent nothing happens. A spirit form that ends any
//  other way (logout, .revive) kills as before; the guardian goes.
// ============================================================
class spell_custom_pri_redemption_death : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_redemption_death);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& /*eventInfo*/)
    {
        PreventDefaultAction();

        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !g_CustomSpellsEnabled
            || priest->HasAura(SPELL_PRI_HOLY_REDEMPTION_CD))
            return;

        RedemptionState* state = GetRedemption(priest);
        state->Enemies.clear();
        for (auto const& entry : priest->GetCombatManager().GetPvECombatRefs())
            if (Unit* enemy = entry.second->GetOther(priest))
                if (enemy->IsAlive() && enemy->IsCreature())
                    state->Enemies.push_back(enemy->GetGUID());
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(
            spell_custom_pri_redemption_death::HandleProc, EFFECT_0,
            SPELL_AURA_DUMMY);
    }
};

class spell_custom_pri_redemption_form : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_redemption_form);

    void HandleApply(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest)
            return;

        RedemptionState* state = GetRedemption(priest);
        GuidVector enemies;
        enemies.swap(state->Enemies);   // the capture belongs to this death
        if (!g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_HOLY_REDEMPTION)
            || priest->HasAura(SPELL_PRI_HOLY_REDEMPTION_CD))
            return;

        Aura* form = GetAura();
        int32 const duration = form->GetMaxDuration() + REDEMPTION_EXTRA_MS;
        form->SetMaxDuration(duration);
        form->SetDuration(duration);

        if (Aura* empowered = priest->AddAura(SPELL_PRI_HOLY_REDEMPTION_BUFF,
            priest))
        {
            empowered->SetMaxDuration(duration);
            empowered->SetDuration(duration);
        }
        priest->AddAura(SPELL_PRI_HOLY_REDEMPTION_CD, priest);

        state->Empowered = true;
        state->Resurrect = false;
        state->Guardian.Clear();

        TempSummon* guardian = priest->SummonCreature(NPC_REDEMPTION_GUARDIAN,
            *priest, TEMPSUMMON_TIMED_DESPAWN,
            uint32(duration) + REDEMPTION_GUARDIAN_GRACE_MS);
        if (!guardian)
            return;

        guardian->SetCreatorGUID(priest->GetGUID());
        guardian->SetFaction(priest->GetFaction());
        // a player's unit, as the tentacle below: without the flag only a
        // mob hostile to the priest's faction may fight it (the
        // creature-vs-creature rule of Unit::_IsValidAttackTarget), and a
        // neutral mob that fought the priest would reset
        guardian->SetUnitFlag(UNIT_FLAG_PLAYER_CONTROLLED);
        state->Guardian = guardian->GetGUID();

        for (ObjectGuid const& guid : enemies)
        {
            Creature* enemy = ObjectAccessor::GetCreature(*priest, guid);
            if (!enemy || !enemy->IsAlive() || !enemy->IsInMap(priest)
                || !enemy->IsValidAttackTarget(guardian))
                continue;

            enemy->EngageWithTarget(guardian);
            if (enemy->IsAIEnabled && !enemy->GetVictim())
                enemy->AI()->AttackStart(guardian);
        }
    }

    // runs before the core's shapeshift handler takes 27795 away
    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest)
            return;

        RedemptionState* state = GetRedemption(priest);
        if (state->Empowered && priest->IsAlive()
            && GetTargetApplication()->GetRemoveMode() == AURA_REMOVE_BY_EXPIRE)
            state->Resurrect = true;
    }

    void HandleAfterRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest)
            return;

        RedemptionState* state = GetRedemption(priest);
        if (!state->Empowered)
            return;

        bool const resurrect = state->Resurrect;
        state->Empowered = false;
        state->Resurrect = false;
        priest->RemoveAurasDueToSpell(SPELL_PRI_HOLY_REDEMPTION_BUFF);

        Creature* guardian = ObjectAccessor::GetCreature(*priest,
            state->Guardian);
        state->Guardian.Clear();

        if (resurrect && priest->IsAlive())
        {
            // what the skipped end of 27795 would have removed
            priest->RemoveAurasDueToSpell(SPELL_SOR_IMMUNITY);
            priest->SetHealth(priest->CountPctFromMaxHealth(
                REDEMPTION_HEALTH_PCT));
            if (uint32 const maxMana = priest->GetMaxPower(POWER_MANA))
            {
                uint32 const floor = CalculatePct(maxMana, REDEMPTION_MANA_PCT);
                if (priest->GetPower(POWER_MANA) < floor)
                    priest->SetPower(POWER_MANA, floor);
            }

            // the fight goes on: what the guardian held turns to the priest
            if (guardian)
                for (auto const& entry
                    : guardian->GetCombatManager().GetPvECombatRefs())
                    if (Unit* enemy = entry.second->GetOther(guardian))
                        if (enemy->IsAlive() && enemy->IsValidAttackTarget(priest))
                            enemy->EngageWithTarget(priest);
        }

        if (guardian)
            guardian->DespawnOrUnsummon();
    }

    void Register() override
    {
        AfterEffectApply += AuraEffectApplyFn(
            spell_custom_pri_redemption_form::HandleApply, EFFECT_2,
            SPELL_AURA_MOD_SHAPESHIFT, AURA_EFFECT_HANDLE_REAL);
        OnEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_redemption_form::HandleRemove, EFFECT_2,
            SPELL_AURA_MOD_SHAPESHIFT, AURA_EFFECT_HANDLE_REAL);
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_redemption_form::HandleAfterRemove, EFFECT_2,
            SPELL_AURA_MOD_SHAPESHIFT, AURA_EFFECT_HANDLE_REAL);
    }
};

// 27795, the spirit's aura 176: its end kills the priest
// (AuraEffect::HandleSpiritOfRedemption) - skipped for a resurrection
class spell_custom_pri_redemption_no_death : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_redemption_no_death);

    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (priest && GetRedemption(priest)->Resurrect)
            PreventDefaultAction();
    }

    void Register() override
    {
        OnEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_redemption_no_death::HandleRemove, EFFECT_1,
            SPELL_AURA_SPIRIT_OF_REDEMPTION, AURA_EFFECT_HANDLE_REAL);
    }
};

// ============================================================
//  900942: Holy Nova: Kindled Fire (2026-10-08)
//  Concept: "casting holy nova increases the damage of your next
//  holy fire by 50% (stacks 10 times)". Holy Nova (-15237) adds a
//  stack of 900943 (aura 108 SPELLMOD_DAMAGE +50 % on Holy Fire,
//  10 stacks, 30 s); the next Holy Fire (-14914) takes them all and
//  removes them after its cast (its hits are done by then: Holy Fire
//  has no travel time). The direct damage only - the DoT part is
//  "Holy Fire +50 %" (900936).
// ============================================================
class spell_custom_pri_nova_kindle : public SpellScript
{
    PrepareSpellScript(spell_custom_pri_nova_kindle);

    void HandleAfterCast()
    {
        Player* priest = GetCaster() ? GetCaster()->ToPlayer() : nullptr;
        if (!priest || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_HOLY_NOVA_KINDLE))
            return;

        if (Aura* kindled = priest->GetAura(SPELL_PRI_HOLY_KINDLED_FIRE))
            kindled->ModStackAmount(1);
        else
            priest->AddAura(SPELL_PRI_HOLY_KINDLED_FIRE, priest);
    }

    void Register() override
    {
        AfterCast += SpellCastFn(spell_custom_pri_nova_kindle::HandleAfterCast);
    }
};

class spell_custom_pri_holy_fire_consume : public SpellScript
{
    PrepareSpellScript(spell_custom_pri_holy_fire_consume);

    void HandleAfterCast()
    {
        Unit* caster = GetCaster();
        if (caster && caster->HasAura(SPELL_PRI_HOLY_KINDLED_FIRE))
            caster->RemoveAurasDueToSpell(SPELL_PRI_HOLY_KINDLED_FIRE);
    }

    void Register() override
    {
        AfterCast += SpellCastFn(
            spell_custom_pri_holy_fire_consume::HandleAfterCast);
    }
};

// ============================================================
//  End Priest Holy section
// ============================================================

// ============================================================
//  PRIEST SHADOW
// ============================================================

// ============================================================
//  900966: DoT ticks deal Shadow AoE (same pattern as Warlock
//  900800). Proc aura: on periodic damage tick from Priest
//  DoTs, 20% chance to cast Shadow AoE helper (900968)
//  centered on the DoT target. 2s ICD.
//  Concept revision 2026-10-08: the eruption deals 666 + 5 x the
//  priest's Paragon level Shadow damage (was 801-1,000 fixed).
// ============================================================
class spell_custom_pri_dot_aoe : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_dot_aoe);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Unit* caster = GetTarget();
        if (!caster)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        Unit* target = eventInfo.GetActionTarget();
        if (!target || !target->IsAlive())
            return;

        // Shadow AoE centered on the DoT target, Paragon damage
        CastAnchoredBurst(player, target, SPELL_PRI_SHADOW_AOE_HELPER,
            ParagonDamage(player));
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(spell_custom_pri_dot_aoe::HandleProc,
            EFFECT_0, SPELL_AURA_DUMMY);
    }
};

// ============================================================
//  900967: DoT ticks spread to 2 additional targets
//  (same pattern as Warlock 900802). On periodic damage tick,
//  15% chance to copy the ticking DoT to up to 2 nearby
//  enemies that don't already have it. 3s ICD.
// ============================================================
class spell_custom_pri_dot_spread : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_dot_spread);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Unit* caster = GetTarget();
        if (!caster)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        Unit* target = eventInfo.GetActionTarget();
        if (!target || !target->IsAlive())
            return;

        SpellInfo const* procSpell = eventInfo.GetSpellInfo();
        if (!procSpell)
            return;

        uint32 dotSpellId = procSpell->Id;

        // Only spread Priest DoTs (SpellFamilyName = 6)
        if (procSpell->SpellFamilyName != SPELLFAMILY_PRIEST_ID)
            return;

        // Find up to 2 nearby enemies that don't have this DoT
        std::list<Unit*> targets;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(target, player, 10.0f);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(target, targets, check);
        Cell::VisitObjects(target, searcher, 10.0f);
        targets.remove(target);

        uint32 count = 0;
        for (Unit* spreadTarget : targets)
        {
            if (count >= 2)
                break;
            if (!spreadTarget->IsAlive() || !player->IsValidAttackTarget(spreadTarget))
                continue;

            if (spreadTarget->HasAura(dotSpellId, player->GetGUID()))
                continue;

            player->CastSpell(spreadTarget, dotSpellId, true);
            ++count;
        }
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(spell_custom_pri_dot_spread::HandleProc,
            EFFECT_0, SPELL_AURA_DUMMY);
    }
};

// ============================================================
//  900972 Shadowform: Soul Feast, 900975 Shadowform: Lesser
//  Tentacles (2026-10-08)
//  Concept: "killing an enemy in shadow form infuses his soul an
//  increases your shadow damage by 1% (30 stacks). At 30 stacks auto
//  cast mind flay on a random target every 5 seconds (the triggered
//  cast is not interruptible and doesnt affect the players normal
//  cast during that time)" and "killing an enemy while in shadowform
//  spawns a lesser tentacle on its position (doesnt move, hits
//  small-medium)".
//  The kill (the priest's own killing blow, a creature or a player;
//  no critters or totems) in Shadowform:
//  - Soul Feast: a stack of 900973 (aura 79 +1 % Shadow damage,
//    30 stacks, 60 s, refreshed by each kill). The passive's 5-s
//    pulse: at 30 stacks a random enemy in combat within 30 yd gets
//    900974 - Mind Flay's damage (196 a second for 3 sec, 0.257 spell
//    power, Mind Flay's damage family flags) and its 50 % slow as an
//    aura on the enemy, not a channel: no cast bar, nothing to
//    interrupt, the priest's own casts go on.
//  - Lesser Tentacles: NPC 900999 rises where the enemy fell for
//    15 sec, rooted, and every 2 sec lashes the nearest enemy in combat
//    within 15 yd (900976, 401-600 Shadow). At most 10 at a time per
//    priest. A tentacle's own kills are no kills of the priest (the
//    hook needs the priest's killing blow): no chain of tentacles.
// ============================================================
class custom_pri_shadow_kill_playerscript : public PlayerScript
{
public:
    custom_pri_shadow_kill_playerscript()
        : PlayerScript("custom_pri_shadow_kill_playerscript",
            { PLAYERHOOK_ON_CREATURE_KILL, PLAYERHOOK_ON_PVP_KILL }) { }

    void OnPlayerCreatureKill(Player* killer, Creature* killed) override
    {
        if (killed && !killed->IsTotem() && !killed->IsCritter())
            HandleShadowKill(killer, killed);
    }

    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        HandleShadowKill(killer, killed);
    }

private:
    static void HandleShadowKill(Player* priest, Unit* victim)
    {
        if (!priest || !victim || !priest->IsAlive() || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_SHADOWFORM))
            return;

        if (priest->HasAura(SPELL_PRI_SHADOW_SOUL_FEAST))
        {
            if (Aura* feast = priest->GetAura(SPELL_PRI_SHADOW_SOUL_FEAST_BUFF))
                feast->ModStackAmount(1);
            else
                priest->AddAura(SPELL_PRI_SHADOW_SOUL_FEAST_BUFF, priest);
        }

        if (priest->HasAura(SPELL_PRI_SHADOW_TENTACLES))
            SpawnTentacle(priest, victim);
    }

    static void SpawnTentacle(Player* priest, Unit* victim)
    {
        std::list<Creature*> tentacles;
        priest->GetCreatureListWithEntryInGrid(tentacles, NPC_LESSER_TENTACLE,
            100.0f);
        uint32 mine = 0;
        for (Creature* tentacle : tentacles)
            if (tentacle->IsAlive()
                && tentacle->GetCreatorGUID() == priest->GetGUID())
                ++mine;
        if (mine >= TENTACLE_LIMIT)
            return;

        if (TempSummon* tentacle = priest->SummonCreature(NPC_LESSER_TENTACLE,
            *victim, TEMPSUMMON_TIMED_DESPAWN, TENTACLE_LIFETIME_MS))
        {
            // owner: its hits count for the priest (loot, the meters)
            tentacle->SetOwnerGUID(priest->GetGUID());
            tentacle->SetCreatorGUID(priest->GetGUID());
            tentacle->SetFaction(priest->GetFaction());
            // a player's unit: it may attack what the priest may attack.
            // A plain summon is a creature, and Unit::_IsValidAttackTarget
            // lets two creatures fight only when one is hostile to the
            // other - a neutral mob the priest fights (the FL dummies,
            // faction 7) was no target, the tentacle never lashed (bot
            // run 479)
            tentacle->SetUnitFlag(UNIT_FLAG_PLAYER_CONTROLLED);
        }
    }
};

class spell_custom_pri_soul_feast : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_soul_feast);

    void HandlePeriodic(AuraEffect const* /*aurEff*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !priest->IsAlive() || !g_CustomSpellsEnabled)
            return;

        Aura* feast = priest->GetAura(SPELL_PRI_SHADOW_SOUL_FEAST_BUFF);
        if (!feast || feast->GetStackAmount() < SOUL_FEAST_MAX_STACKS)
            return;

        if (Unit* enemy = SelectRandomEngagedEnemy(priest, priest,
            FREE_FLAY_RANGE))
            priest->CastSpell(enemy, SPELL_PRI_SHADOW_FREE_FLAY, true);
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_soul_feast::HandlePeriodic, EFFECT_0,
            SPELL_AURA_PERIODIC_DUMMY);
    }
};

// NPC 900999: rooted, no melee, no chase, no evade; lashes every 2 sec
struct npc_custom_lesser_tentacle : public ScriptedAI
{
    npc_custom_lesser_tentacle(Creature* creature) : ScriptedAI(creature) { }

    void InitializeAI() override
    {
        ScriptedAI::InitializeAI();
        me->SetReactState(REACT_PASSIVE);
        me->SetControlled(true, UNIT_STATE_ROOT);
    }

    void AttackStart(Unit* /*who*/) override { }
    void MoveInLineOfSight(Unit* /*who*/) override { }
    void EnterEvadeMode(EvadeReason /*why*/) override { }

    void UpdateAI(uint32 diff) override
    {
        if (_lashTimer > diff)
        {
            _lashTimer -= diff;
            return;
        }
        _lashTimer = TENTACLE_LASH_INTERVAL_MS;

        if (Unit* target = SelectLashTarget())
        {
            me->SetFacingToObject(target);
            me->CastSpell(target, SPELL_PRI_SHADOW_TENTACLE_LASH, true);
        }
    }

private:
    // the nearest enemy within 15 yd that is already in combat
    Unit* SelectLashTarget() const
    {
        std::list<Unit*> enemies;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(me, me,
            TENTACLE_LASH_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(me, enemies, check);
        Cell::VisitObjects(me, searcher, TENTACLE_LASH_RANGE);

        Unit* nearest = nullptr;
        float nearestDist = 0.0f;
        for (Unit* enemy : enemies)
        {
            if (!enemy->IsAlive() || !enemy->IsInCombat()
                || !me->IsValidAttackTarget(enemy)
                || !me->IsWithinLOSInMap(enemy))
                continue;

            float const dist = me->GetDistance(enemy);
            if (!nearest || dist < nearestDist)
            {
                nearest = enemy;
                nearestDist = dist;
            }
        }
        return nearest;
    }

    uint32 _lashTimer = TENTACLE_FIRST_LASH_MS;
};

// ============================================================
//  End Priest Shadow section
// ============================================================

// ============================================================
//  THIRD CONCEPT LIST, WAVE 2 (2026-10-31): procs and stacking buffs
//  Plan: share-public custom-spells/records/2026-10-31-third-concept-list.md
// ============================================================
namespace
{
    constexpr float MANA_BURN_SHIELD_RANGE    = 30.0f;  // the priest's party
    constexpr float SEAR_EXTRA_RANGE          = 15.0f;  // around the channel target
    constexpr uint32 SEAR_EXTRA_TICKS         = 3;

    // 900911: +1 % healing done per Inner Fire charge. The aura's amount is
    // the charge count; it is made with the Inner Fire and refreshed after
    // every charge spent.
    void SyncInnerFireHealing(Unit* priest, Aura const* innerFire)
    {
        uint32 const charges = innerFire ? innerFire->GetCharges() : 0;
        if (!charges)
        {
            priest->RemoveAurasDueToSpell(SPELL_PRI_DISC_INNERFIRE_HEAL);
            return;
        }

        Aura* bonus = priest->GetAura(SPELL_PRI_DISC_INNERFIRE_HEAL);
        if (!bonus)
            bonus = priest->AddAura(SPELL_PRI_DISC_INNERFIRE_HEAL, priest);
        if (bonus)
            if (AuraEffect* effect = bonus->GetEffect(EFFECT_0))
                effect->ChangeAmount(int32(charges));
    }

    bool IsInnerFireSpell(SpellInfo const* spell)
    {
        return spell && spell->SpellFamilyName == SPELLFAMILY_PRIEST_ID
            && (spell->SpellFamilyFlags[0] & SPELLFAMILYFLAG_PRIEST_INNER_FIRE);
    }
}

// ============================================================
//  900908 / 900909 Mana Burn: Burnt Reserve (Discipline)
//  List: "mana burnt by mana burn transforms into a shiel for nearby
//  allies (of the priest)".
//  Mana Burn (-8129) is hooked around its hit: the target's mana before
//  and after is the mana actually burnt (a target without mana, or one
//  already empty, burns nothing and gives nothing). After the hit every
//  player of the priest's party or raid within 30 yd of the priest - the
//  priest included - gets a Burnt Reserve (900909, a Holy absorb aura,
//  15 s) of the FULL burnt amount each (decision: not split; the list says
//  "a shield", the full amount is the generous reading).
// ============================================================
class spell_custom_pri_manaburn_shield : public SpellScript
{
    PrepareSpellScript(spell_custom_pri_manaburn_shield);

    void HandleBeforeHit(SpellMissInfo /*missInfo*/)
    {
        Unit* target = GetHitUnit();
        _manaBefore = target ? target->GetPower(POWER_MANA) : 0;
    }

    void HandleAfterHit()
    {
        Player* priest = GetCaster() ? GetCaster()->ToPlayer() : nullptr;
        Unit* target = GetHitUnit();
        if (!priest || !target || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_DISC_MANABURN_PASSIVE))
            return;

        uint32 const manaAfter = target->GetPower(POWER_MANA);
        if (_manaBefore <= manaAfter)
            return;

        int32 const burnt = int32(_manaBefore - manaAfter);
        for (Player* ally : PriestAndGroup(priest))
        {
            if (!ally->IsAlive()
                || !priest->IsWithinDistInMap(ally, MANA_BURN_SHIELD_RANGE))
                continue;

            int32 points = burnt;
            priest->CastCustomSpell(ally, SPELL_PRI_DISC_MANABURN_SHIELD,
                &points, nullptr, nullptr, true);
        }
    }

    void Register() override
    {
        BeforeHit += BeforeSpellHitFn(spell_custom_pri_manaburn_shield::HandleBeforeHit);
        AfterHit += SpellHitFn(spell_custom_pri_manaburn_shield::HandleAfterHit);
    }

private:
    uint32 _manaBefore = 0;
};

// ============================================================
//  900910 / 900911 Inner Fire: Fifty Stacks (Discipline)
//  List: "inner fire also increases healing done by 1% per stack. max
//  stacks increased to 50 but you loose 1 stack for every cast" -
//  operator answer 8 a: stacks are lost ONLY per cast, not when hit.
//  Inner Fire's "stacks" are its 20 proc charges, spent when the priest
//  is hit (DBC ProcFlags 0x2a8, ProcCharges 20). With the passive:
//  - max 50: effect 0 of the marker is aura 107 SPELLMOD_CHARGES +30 on
//    Inner Fire's family flag 0x2 - the core (Aura::CalcMaxCharges) gives
//    the new aura 20 + 30 charges, a recast refreshes to 50;
//  - no loss when hit: the Inner Fire aura (spell_custom_pri_inner_fire,
//    every rank) refuses its proc while the priest has the passive;
//  - minus one per cast: the marker's second effect is a proc aura (spell
//    cast phase of every non-triggered spell the priest casts, except
//    Inner Fire itself) that takes one charge; the aura goes at 0;
//  - +1 % healing done per charge: 900911 (aura 136) sits on the priest
//    while Inner Fire does, its amount = the charge count.
// ============================================================
class spell_custom_pri_inner_fire : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_inner_fire);

    bool CheckProc(ProcEventInfo& /*eventInfo*/)
    {
        Unit* priest = GetTarget();
        return !(priest && g_CustomSpellsEnabled
            && priest->HasAura(SPELL_PRI_DISC_INNERFIRE_PASSIVE));
    }

    void HandleApply(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Unit* priest = GetTarget();
        if (priest && g_CustomSpellsEnabled
            && priest->HasAura(SPELL_PRI_DISC_INNERFIRE_PASSIVE))
            SyncInnerFireHealing(priest, GetAura());
    }

    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        if (Unit* priest = GetTarget())
            priest->RemoveAurasDueToSpell(SPELL_PRI_DISC_INNERFIRE_HEAL);
    }

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(spell_custom_pri_inner_fire::CheckProc);
        AfterEffectApply += AuraEffectApplyFn(
            spell_custom_pri_inner_fire::HandleApply, EFFECT_0,
            SPELL_AURA_MOD_RESISTANCE, AURA_EFFECT_HANDLE_REAL);
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_inner_fire::HandleRemove, EFFECT_0,
            SPELL_AURA_MOD_RESISTANCE, AURA_EFFECT_HANDLE_REAL);
    }
};

class spell_custom_pri_inner_fire_cast : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_inner_fire_cast);

    bool CheckProc(ProcEventInfo& eventInfo)
    {
        Unit* priest = GetTarget();
        if (!priest || !g_CustomSpellsEnabled)
            return false;

        SpellInfo const* spell = eventInfo.GetSpellInfo();
        if (!spell || IsInnerFireSpell(spell))
            return false;

        return priest->GetAuraOfRankedSpell(SPELL_PRI_INNER_FIRE_R1,
            priest->GetGUID()) != nullptr;
    }

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& /*eventInfo*/)
    {
        PreventDefaultAction();

        Unit* priest = GetTarget();
        Aura* fire = priest->GetAuraOfRankedSpell(SPELL_PRI_INNER_FIRE_R1,
            priest->GetGUID());
        if (!fire)
            return;

        // true = the last charge went and the aura with it (its removal
        // takes 900911 along)
        if (!fire->ModCharges(-1))
            SyncInnerFireHealing(priest, fire);
    }

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(spell_custom_pri_inner_fire_cast::CheckProc);
        OnEffectProc += AuraEffectProcFn(
            spell_custom_pri_inner_fire_cast::HandleProc, EFFECT_1,
            SPELL_AURA_DUMMY);
    }
};

// ============================================================
//  900946 Prayer of Mending: Second Jump (Holy)
//  List: "prayer of mending healing +50% and it jumps to 2 allies (only
//  if they dont have the buff yet)". The +50 % healing is 900945 (a
//  plain modifier on the heal 33110). This is the jump: the stock
//  Prayer of Mending (the three aura ranks 41635 / 48110 / 48111)
//  jumps to the group member with the most health missing; right after
//  that jump a second ally - the lowest health percentage among the
//  priest's party and raid within the jump radius of the holder who does
//  not carry this priest's Prayer of Mending yet (the one the core just
//  chose does, so it is never taken twice) - gets the same aura with the
//  same value and the same remaining jumps.
// ============================================================
class spell_custom_pri_pom_second_jump : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_pom_second_jump);

    // before the core's own handler spends the charges
    void HandleBeforeProc(AuraEffect const* /*aurEff*/, ProcEventInfo& /*eventInfo*/)
    {
        _jumps = GetAura()->GetCharges();
    }

    void HandleAfterProc(AuraEffect const* aurEff, ProcEventInfo& /*eventInfo*/)
    {
        uint32 const jumps = _jumps;
        _jumps = 0;

        Unit* holder = GetTarget();
        Unit* casterUnit = GetCaster();
        Player* priest = casterUnit ? casterUnit->ToPlayer() : nullptr;
        if (!jumps || !holder || !priest || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_HOLY_POM_JUMP_PASSIVE))
            return;

        float const radius = aurEff->GetSpellInfo()->Effects[
            aurEff->GetEffIndex()].CalcRadius(priest);

        Player* second = nullptr;
        for (Player* ally : PriestAndGroup(priest))
        {
            if (!ally->IsAlive() || ally == holder || !ally->IsInMap(holder)
                || !holder->IsWithinDistInMap(ally, radius)
                || ally->HasAura(GetId(), priest->GetGUID()))
                continue;

            if (!second || ally->GetHealthPct() < second->GetHealthPct())
                second = ally;
        }

        if (!second)
            return;

        // Prayer of Mending is a single-target aura (SPELL_ATTR5_LIMIT_N):
        // making the second one would remove the one the core just made. Let
        // the earlier ones of this priest go untracked first - they live on
        // and jump on their own, only a later NEW cast of the priest ends
        // the tracked one.
        for (Player* ally : PriestAndGroup(priest))
            if (ally != holder)
                if (Aura* earlier = ally->GetAura(GetId(), priest->GetGUID()))
                    if (earlier->IsSingleTarget())
                        earlier->UnregisterSingleTarget();

        int32 value = aurEff->GetAmount();
        holder->CastSpell(second, SPELL_PRI_POM_VISUAL, true);
        holder->CastCustomSpell(second, GetId(), &value, nullptr, nullptr,
            true, nullptr, aurEff, priest->GetGUID());
        if (Aura* mending = second->GetAura(GetId(), priest->GetGUID()))
            mending->SetCharges(uint8(jumps));
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(
            spell_custom_pri_pom_second_jump::HandleBeforeProc, EFFECT_0,
            SPELL_AURA_RAID_PROC_FROM_CHARGE_WITH_VALUE);
        AfterEffectProc += AuraEffectProcFn(
            spell_custom_pri_pom_second_jump::HandleAfterProc, EFFECT_0,
            SPELL_AURA_RAID_PROC_FROM_CHARGE_WITH_VALUE);
    }

private:
    uint32 _jumps = 0;
};

// ============================================================
//  900947 / 900948 Divine Hymn: Waves of Light (Holy)
//  List: "divine hymn also unleases holy waves of light damaging all
//  enemies in range dependent on paragon level".
//  Divine Hymn (64843) is a self aura whose tick every 2 s casts the
//  heal 64844. With the passive each tick also casts 900948 at the
//  priest's spot: 666 + 5 x the priest's Paragon level Holy damage to
//  every enemy within 40 yd (Divine Hymn's own range) that is already in
//  combat - the wave never pulls an idle mob (decision, as for the
//  Holy Fire heals: the priest heals in a fight).
// ============================================================
class spell_custom_pri_hymn_waves : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_hymn_waves);

    void HandlePeriodic(AuraEffect const* /*aurEff*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !priest->IsAlive() || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_HOLY_HYMN_PASSIVE))
            return;

        SpellInfo const* wave = sSpellMgr->GetSpellInfo(SPELL_PRI_HOLY_HYMN_WAVE);
        if (!wave)
            return;

        // dest-centred helper (40 yd), aimed at the priest's spot
        SpellCastTargets targets;
        targets.SetDst(*priest);
        CustomSpellValues values;
        values.AddSpellMod(SPELLVALUE_BASE_POINT0, ParagonDamage(priest));
        priest->CastSpell(targets, wave, &values, TRIGGERED_FULL_MASK);
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_hymn_waves::HandlePeriodic, EFFECT_0,
            SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    }
};

// the wave leaves out enemies that are not in combat
class spell_custom_pri_hymn_wave_filter : public SpellScript
{
    PrepareSpellScript(spell_custom_pri_hymn_wave_filter);

    void FilterTargets(std::list<WorldObject*>& targets)
    {
        targets.remove_if([](WorldObject* target)
        {
            Unit* unit = target->ToUnit();
            return !unit || !unit->IsInCombat();
        });
    }

    void Register() override
    {
        OnObjectAreaTargetSelect += SpellObjectAreaTargetSelectFn(
            spell_custom_pri_hymn_wave_filter::FilterTargets,
            EFFECT_0, TARGET_UNIT_DEST_AREA_ENEMY);
    }
};

// ============================================================
//  900978 / 900979 Mind Flay: Quickened Flay (Shadow)
//  List: "casting mind flay increases the damage and speed of the next
//  mind flay by 25%. stacks 2 times. 10sec duration".
//  When a Mind Flay (-15407, every rank) channel ends - finished or
//  broken - the priest gets a stack of 900979 (10 s, 2 stacks): aura 108
//  +25 % damage on the tick spell 58381 (flags0 0x800000, op 0), -17 %
//  tick period (op 19) and -17 % channel and aura duration (op 1) on
//  Mind Flay itself (flags2 0x40; the three ticks of a Mind Flay come
//  in 0.66 of the time with 2 stacks, 0.83 with one: about +25 % speed
//  per stack). The channel that grants the stack at its end never has it
//  itself: the buff is "for the next Mind Flay".
//  DECISION (the brief said "consumed by the next Mind Flay"): the stacks
//  are NOT consumed. A Mind Flay that used up the stacks and granted one
//  would leave one stack at most, and "stacks 2 times" could never happen;
//  so the buff is a ramp - each Mind Flay adds a stack (to 2) and
//  refreshes the 10 s, every Mind Flay inside the window is stronger
//  and faster, and it ends 10 s after the last one.
// ============================================================
class spell_custom_pri_flay_stack : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_flay_stack);

    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_SHADOW_FLAY_PASSIVE))
            return;

        if (Aura* flay = priest->GetAura(SPELL_PRI_SHADOW_FLAY_BUFF))
            flay->ModStackAmount(1);
        else
            priest->AddAura(SPELL_PRI_SHADOW_FLAY_BUFF, priest);
    }

    void Register() override
    {
        // effect 2 of Mind Flay is the aura on the priest (the tick trigger
        // with value); the enemy's aura carries effects 0 and 1 only
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_flay_stack::HandleRemove, EFFECT_2,
            SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE,
            AURA_EFFECT_HANDLE_REAL);
    }
};

// ============================================================
//  900980 Mind Sear: Three More (Shadow)
//  List: "mind sear +3 targets" - operator answer 5 a: three more Mind
//  Sears on enemies near the target, script-driven, no extra channels.
//  Every tick of the real channel (the aura on the channel target,
//  -48045 every rank) also casts the same rank's tick spell - Mind
//  Sear's damage burst, centred on its target - at up to three other
//  enemies within 15 yd of the channel target, the nearest first. Each
//  one is a full tick round its own spot (10 yd), so the sear reaches
//  further than its own radius and hits what stands where two of them
//  overlap more than once.
// ============================================================
class spell_custom_pri_sear_plus3 : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_sear_plus3);

    void HandlePeriodic(AuraEffect const* aurEff)
    {
        Unit* casterUnit = GetCaster();
        Player* priest = casterUnit ? casterUnit->ToPlayer() : nullptr;
        Unit* anchor = GetTarget();
        if (!priest || !anchor || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_SHADOW_SEAR_PLUS3_PASSIVE))
            return;

        uint32 const tick = aurEff->GetSpellInfo()->Effects[
            aurEff->GetEffIndex()].TriggerSpell;
        if (!tick)
            return;

        std::list<Unit*> enemies;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(anchor, priest,
            SEAR_EXTRA_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(anchor, enemies, check);
        Cell::VisitObjects(anchor, searcher, SEAR_EXTRA_RANGE);

        enemies.remove_if([priest, anchor](Unit* enemy)
        {
            return enemy == anchor || !enemy->IsAlive()
                || !priest->IsValidAttackTarget(enemy);
        });
        enemies.sort([anchor](Unit* a, Unit* b)
        {
            return anchor->GetDistance(a) < anchor->GetDistance(b);
        });

        uint32 count = 0;
        for (Unit* enemy : enemies)
        {
            if (count++ >= SEAR_EXTRA_TICKS)
                break;

            priest->CastSpell(enemy, tick, true);
        }
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_sear_plus3::HandlePeriodic, EFFECT_0,
            SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    }
};

// ============================================================
//  THIRD CONCEPT LIST, WAVE 3 (2026-10-31): the large Priest items
//  Plan: share-public custom-spells/records/2026-10-31-third-concept-list.md
// ============================================================
namespace
{
    constexpr uint32 PENANCE_EXTRA_TARGETS      = 4;       // 900912 "penance +4 targets"
    constexpr float  PENANCE_EXTRA_RANGE        = 15.0f;   // round the channel's target
    constexpr float  SHADOWFIEND_PULL_RANGE     = 10.0f;   // 900981 "pulls enemies within 10y"
    constexpr float  SHADOWFIEND_PULL_MIN_DIST  = 3.5f;    // nearer than this: already there
    constexpr uint32 SHADOWFIEND_FALLBACK_MS    = 14700;   // fuse when the summon's clock is unknown (15 s - 0.3 s)
    constexpr uint32 SPELL_PRI_DEATH_GRIP_JUMP  = 49575;   // only read: the grip effect's immunity (SPELL_EFFECT_JUMP)
}

// ============================================================
//  900912 Discipline: Penance +4 targets
//  List: "penance +4 targets" - script-driven copies of the ticks, not real
//  channels (plan section 5, engine risk 3; the 900980 Mind Sear +3 pattern).
//  Penance (47540 and ranks) is a dummy that casts the channel (47758 damage /
//  47757 heal and ranks, spell_pri_penance): effect 0 an aura on the target,
//  effect 1 a periodic trigger aura on the PRIEST (TargetA 1) that casts the
//  tick spell (47666 / 47750 and ranks) every second at the channel target
//  (TARGET_UNIT_CHANNEL_TARGET). This hook is on that periodic effect. With
//  the passive, each tick of the real channel also casts the same tick spell,
//  triggered, at up to four more units near the channel target: other
//  enemies within 15 yd (damage Penance, nearest first) or other injured
//  players of the priest's group within 15 yd (healing Penance, lowest health
//  percentage first). A tick spell whose target is the channel target takes
//  its target from the cast's channel data, not from the unit target
//  (Spell::SelectImplicitChannelTargets, Spell.cpp), so each copy is cast
//  with SpellCastTargets that carry the extra unit as BOTH the unit target and
//  the channel object (SpellCastTargets::SetObjectTargetChannel).
// ============================================================
class spell_custom_pri_penance_plus4 : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_penance_plus4);

    void HandlePeriodic(AuraEffect const* aurEff)
    {
        Unit* casterUnit = GetCaster();
        Player* priest = casterUnit ? casterUnit->ToPlayer() : nullptr;
        if (!priest || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_DISC_PENANCE_PLUS4_PASSIVE))
            return;

        Unit* anchor = ObjectAccessor::GetUnit(*priest,
            priest->GetGuidValue(UNIT_FIELD_CHANNEL_OBJECT));
        if (!anchor)
            return;

        SpellInfo const* tick = sSpellMgr->GetSpellInfo(
            aurEff->GetSpellInfo()->Effects[aurEff->GetEffIndex()].TriggerSpell);
        if (!tick)
            return;

        std::vector<Unit*> extras;
        if (priest->IsFriendlyTo(anchor))
        {
            for (Player* ally : PriestAndGroup(priest))
                if (ally != anchor && ally->IsAlive() && !ally->IsFullHealth()
                    && ally->IsInMap(anchor)
                    && anchor->IsWithinDistInMap(ally, PENANCE_EXTRA_RANGE)
                    && priest->IsWithinLOSInMap(ally))
                    extras.push_back(ally);
            std::sort(extras.begin(), extras.end(), [](Unit* a, Unit* b)
            {
                return a->GetHealthPct() < b->GetHealthPct();
            });
        }
        else
        {
            std::list<Unit*> enemies;
            Acore::AnyUnfriendlyUnitInObjectRangeCheck check(anchor, priest,
                PENANCE_EXTRA_RANGE);
            Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
                searcher(anchor, enemies, check);
            Cell::VisitObjects(anchor, searcher, PENANCE_EXTRA_RANGE);

            for (Unit* enemy : enemies)
                if (enemy != anchor && enemy->IsAlive()
                    && priest->IsValidAttackTarget(enemy)
                    && priest->IsWithinLOSInMap(enemy))
                    extras.push_back(enemy);
            std::sort(extras.begin(), extras.end(), [anchor](Unit* a, Unit* b)
            {
                return anchor->GetDistance(a) < anchor->GetDistance(b);
            });
        }

        if (extras.size() > PENANCE_EXTRA_TARGETS)
            extras.resize(PENANCE_EXTRA_TARGETS);

        CustomSpellValues values;    // none: the tick's own values
        for (Unit* extra : extras)
        {
            SpellCastTargets targets;
            targets.SetUnitTarget(extra);
            targets.SetObjectTargetChannel(extra->GetGUID());
            priest->CastSpell(targets, tick, &values, TRIGGERED_FULL_MASK);
        }
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_penance_plus4::HandlePeriodic, EFFECT_1,
            SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    }
};

// ============================================================
//  900949 / 900950 Holy: damaging spells in Spirit of Redemption
//  List: "you can now cast damaging spells in spirit of redemption form".
//  WHAT BLOCKS THEM (checked in the sources, 2026-10-31):
//  SERVER - Spell::CheckCast (Spell.cpp:6029-6060) asks
//  SpellInfo::CheckShapeshift (SpellInfo.cpp:1741) for the caster's form.
//  The spirit form (shapeshift 32, SpellShapeshiftForm.dbc flags1 0x4100 -
//  no SHAPESHIFT_FLAG_STANCE) counts as a shape "acting as shifted": a spell
//  with a stance requirement (Spell.dbc Stances != 0) that does not name
//  form 32 fails with SPELL_FAILED_ONLY_SHAPESHIFT (SpellInfo.cpp:1774).
//  Every heal names form 32 (Stances 0x80000000); the Shadow damage spells
//  (Mind Blast, Shadow Word: Pain / Death, Mind Flay, Vampiric Touch,
//  Devouring Plague, Mind Sear, Shadowfiend) name Shadowform only and fail
//  there; Smite, Holy Fire, Penance and Holy Nova carry no stance and pass
//  the server. Nothing else in the core stops the spirit from casting: only
//  melee is refused (Unit.cpp:7546, "Unit with SPELL_AURA_SPIRIT_OF_REDEMPTION
//  can not attack").
//  CLIENT - the 3.3.5a client refuses before it sends anything:
//  CGUnit_C::CheckShapeshiftRules (wowdecomp Unit_C.cpp:17385, called from
//  Spell_C.cpp:7706 and Unit_C.cpp:16089) fails a spell in a form without
//  SHAPESHIFT_FLAG_STANCE when the spell has Attributes bit 0x10000 (every
//  damage spell and most others) or a stance mask that does not name the
//  form - unless the unit carries an aura type 275 (SPELL_AURA_MOD_IGNORE_
//  SHAPESHIFT) whose class mask overlaps the spell's (AffectedByAura(275,
//  spell) -> SpellRec::IsAffectedBy: same class set, mask & mask != 0 - an
//  EMPTY mask matches nothing on the client). The server honours the very
//  same aura (Spell.cpp:6035-6044: checkForm = false for a spell that
//  IsAffectedOnSpell).
//  SO ONE MECHANISM SERVES BOTH HALVES: 900950 is an aura 275 with the
//  priest class set and a class mask of all ones in the three words. The
//  priest carries it only while he is the Spirit of Redemption (this script
//  adds it when 27827 lands and removes it when 27827 ends), so Shadowform
//  keeps its holy-spell lockout and nothing changes outside the spirit form.
//  Server half: complete with the SQL rows. Client half: needs the client
//  spell record of 900950 (aura 275, class set 6, masks 0xFFFFFFFF x3) from
//  wave 4's client_spell_sync - without it the client still refuses and only
//  the server half works (a spell cast by .cast or a bot goes through).
// ============================================================
class spell_custom_pri_sor_spells : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_sor_spells);

    void HandleApply(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        Player* priest = GetTarget()->ToPlayer();
        if (!priest || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_HOLY_SOR_SPELLS_PASSIVE))
            return;

        priest->AddAura(SPELL_PRI_HOLY_SOR_SPELLS_AURA, priest);
    }

    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        GetTarget()->RemoveAurasDueToSpell(SPELL_PRI_HOLY_SOR_SPELLS_AURA);
    }

    void Register() override
    {
        AfterEffectApply += AuraEffectApplyFn(
            spell_custom_pri_sor_spells::HandleApply, EFFECT_2,
            SPELL_AURA_MOD_SHAPESHIFT, AURA_EFFECT_HANDLE_REAL);
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_sor_spells::HandleRemove, EFFECT_2,
            SPELL_AURA_MOD_SHAPESHIFT, AURA_EFFECT_HANDLE_REAL);
    }
};

// ============================================================
//  900981 / 900982 / 900983 Shadow: a stronger Shadowfiend
//  List: "your shadow fiend has +500% hp and pulls enies in 10y every 5
//  seconds to him. when it dies it explodes and deals shadown damage aoe
//  based on paragon level".
//  The Shadowfiend (spell 34433) summons NPC 19668 as the priest's guardian
//  (summon properties 1561, 15 s). When it enters the world (the bloodworm
//  hook's pattern: OnCreatureAddWorld, the owner already set by
//  TempSummon::InitStats) of a priest with the passive 900981 it gets the
//  hidden aura 900982 (not passive, so the core removes it with
//  AURA_REMOVE_BY_DEATH when the fiend dies, Unit.cpp:5808):
//  - effect 0: aura 133, +500 % maximum health, the current health keeps its
//    percentage (AuraEffect::HandleAuraModIncreaseHealthPercent);
//  - effect 1: a 5-s periodic dummy: every enemy of the priest within 10 yd
//    of the fiend that is more than 3.5 yd away jumps next to the fiend
//    (MotionMaster::MoveJump, the Death Grip's move) - hostile units and
//    units in combat; one that is immune to the grip effect stays;
//  - the aura's duration is set to the summon's remaining clock minus 0.3 s,
//    so it ends just before the fiend despawns. Its end by expiry or by the
//    fiend's death sets off 900983 (Shadow, 10 yd round the fiend, 666 + 5 x
//    the priest's Paragon level, the priest's spell). Any other removal (the
//    priest dismisses or loses the fiend, unsummon) stays quiet.
// ============================================================
class custom_pri_shadowfiend_creature : public AllCreatureScript
{
public:
    custom_pri_shadowfiend_creature()
        : AllCreatureScript("custom_pri_shadowfiend_creature") { }

    void OnCreatureAddWorld(Creature* creature) override
    {
        if (creature->GetEntry() != NPC_PRI_SHADOWFIEND || !g_CustomSpellsEnabled)
            return;

        Player* priest = creature->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!priest || !priest->HasAura(SPELL_PRI_SHADOW_FIEND_PASSIVE)
            || creature->HasAura(SPELL_PRI_SHADOW_FIEND_AURA))
            return;

        Aura* fiend = creature->AddAura(SPELL_PRI_SHADOW_FIEND_AURA, creature);
        if (!fiend)
            return;

        uint32 left = SHADOWFIEND_FALLBACK_MS + 300;
        if (TempSummon* summon = creature->ToTempSummon())
            if (summon->GetTimer() > 1000)
                left = summon->GetTimer();
        fiend->SetMaxDuration(int32(left - 300));
        fiend->SetDuration(int32(left - 300));
    }
};

class spell_custom_pri_shadowfiend_aura : public AuraScript
{
    PrepareAuraScript(spell_custom_pri_shadowfiend_aura);

    void HandlePeriodic(AuraEffect const* /*aurEff*/)
    {
        Unit* fiend = GetTarget();
        Player* priest = fiend->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!fiend->IsAlive() || !priest || !priest->IsInMap(fiend)
            || !g_CustomSpellsEnabled)
            return;

        SpellInfo const* grip = sSpellMgr->GetSpellInfo(SPELL_PRI_DEATH_GRIP_JUMP);

        std::list<Unit*> enemies;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(fiend, priest,
            SHADOWFIEND_PULL_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(fiend, enemies, check);
        Cell::VisitObjects(fiend, searcher, SHADOWFIEND_PULL_RANGE);

        for (Unit* enemy : enemies)
        {
            if (!enemy->IsAlive() || !priest->IsValidAttackTarget(enemy)
                || (!enemy->IsInCombat() && !priest->IsHostileTo(enemy))
                || fiend->GetDistance(enemy) <= SHADOWFIEND_PULL_MIN_DIST
                || (grip && enemy->IsImmunedToSpellEffect(grip, EFFECT_0)))
                continue;

            Position const spot = fiend->GetNearPosition(2.0f,
                fiend->GetRelativeAngle(enemy));
            enemy->GetMotionMaster()->MoveJump(spot.GetPositionX(),
                spot.GetPositionY(), spot.GetPositionZ(), 25.0f, 7.0f);
        }
    }

    void HandleRemove(AuraEffect const* /*aurEff*/,
        AuraEffectHandleModes /*mode*/)
    {
        AuraRemoveMode const mode = GetTargetApplication()->GetRemoveMode();
        if (mode != AURA_REMOVE_BY_EXPIRE && mode != AURA_REMOVE_BY_DEATH)
            return;

        Unit* fiend = GetTarget();
        Player* priest = fiend->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!priest || !priest->IsInMap(fiend) || !g_CustomSpellsEnabled
            || !priest->HasAura(SPELL_PRI_SHADOW_FIEND_PASSIVE))
            return;

        SpellInfo const* burst = sSpellMgr->GetSpellInfo(SPELL_PRI_SHADOW_FIEND_BURST);
        if (!burst)
            return;

        // the fiend may already be dead: aim at its spot, not at the unit
        SpellCastTargets targets;
        targets.SetDst(*fiend);
        CustomSpellValues values;
        values.AddSpellMod(SPELLVALUE_BASE_POINT0, ParagonDamage(priest));
        priest->CastSpell(targets, burst, &values, TRIGGERED_FULL_MASK);
    }

    void Register() override
    {
        OnEffectPeriodic += AuraEffectPeriodicFn(
            spell_custom_pri_shadowfiend_aura::HandlePeriodic, EFFECT_1,
            SPELL_AURA_PERIODIC_DUMMY);
        AfterEffectRemove += AuraEffectRemoveFn(
            spell_custom_pri_shadowfiend_aura::HandleRemove, EFFECT_1,
            SPELL_AURA_PERIODIC_DUMMY, AURA_EFFECT_HANDLE_REAL);
    }
};

void AddPriestSpellsScripts()
{
    // Priest Discipline
    RegisterSpellScript(spell_custom_pri_shield_explode);
    RegisterSpellScript(spell_custom_pri_weakened_soul_cd);
    RegisterSpellScript(spell_custom_pri_atonement);
    RegisterSpellScript(spell_custom_pri_manaburn_shield);
    RegisterSpellScript(spell_custom_pri_inner_fire);
    RegisterSpellScript(spell_custom_pri_inner_fire_cast);
    RegisterSpellScript(spell_custom_pri_penance_plus4);

    // Priest Holy
    RegisterSpellScript(spell_custom_pri_heal_fire);
    RegisterSpellScript(spell_custom_pri_lightwell_auto);
    RegisterSpellScript(spell_custom_pri_redemption_death);
    RegisterSpellScript(spell_custom_pri_redemption_form);
    RegisterSpellScript(spell_custom_pri_redemption_no_death);
    RegisterSpellScript(spell_custom_pri_nova_kindle);
    RegisterSpellScript(spell_custom_pri_holy_fire_consume);
    RegisterSpellScript(spell_custom_pri_pom_second_jump);
    RegisterSpellScript(spell_custom_pri_hymn_waves);
    RegisterSpellScript(spell_custom_pri_hymn_wave_filter);
    RegisterSpellScript(spell_custom_pri_sor_spells);

    // Priest Shadow
    RegisterSpellScript(spell_custom_pri_dot_aoe);
    RegisterSpellScript(spell_custom_pri_dot_spread);
    new custom_pri_shadow_kill_playerscript();
    RegisterSpellScript(spell_custom_pri_soul_feast);
    RegisterCreatureAI(npc_custom_lesser_tentacle);
    RegisterSpellScript(spell_custom_pri_flay_stack);
    RegisterSpellScript(spell_custom_pri_sear_plus3);
    new custom_pri_shadowfiend_creature();
    RegisterSpellScript(spell_custom_pri_shadowfiend_aura);
}
