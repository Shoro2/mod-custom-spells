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
#include "SpellHistory.h"

// ============================================================
//  SPELL 900106: Paragon Strike (SpellScript)
//  Overrides the School Damage effect with custom calculation:
//  - Base damage: 666
//  - Bonus: 66% Attack Power
//  - +1% total damage per Paragon level (true level via GetParagonLevel)
// ============================================================
class spell_custom_paragon_strike : public SpellScript
{
    PrepareSpellScript(spell_custom_paragon_strike);

    void HandleDamage(SpellEffIndex /*effIndex*/)
    {
        Unit* caster = GetCaster();
        Unit* target = GetHitUnit();
        if (!caster || !target)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        // 66% of melee attack power
        float ap = player->GetTotalAttackPowerValue(BASE_ATTACK);
        float bonusDmg = ap * CUSTOM_AP_COEFF;

        // True Paragon level from mod-paragon (the marker aura 100000 stack
        // caps at 255, so GetAuraCount would be wrong above level 255).
        uint32 paragonLevel = GetParagonLevel(player);
        float paragonMult = 1.0f + (paragonLevel * CUSTOM_PARAGON_BONUS);

        // Final damage = (base + AP bonus) * paragon multiplier
        int32 totalDmg = static_cast<int32>(
            (CUSTOM_BASE_DAMAGE + bonusDmg) * paragonMult);

        SetHitDamage(totalDmg);

        LOG_INFO("module", "mod-custom-spells: Player {} -> "
            "Paragon Strike {} dmg on {} "
            "(AP: {:.0f}, Paragon Lv: {}, Mult: {:.2f})",
            player->GetName(), totalDmg, target->GetName(),
            ap, paragonLevel, paragonMult);
    }

    void Register() override
    {
        OnEffectHitTarget += SpellEffectFn(
            spell_custom_paragon_strike::HandleDamage,
            EFFECT_0, SPELL_EFFECT_SCHOOL_DAMAGE);
    }
};

// ============================================================
//  SPELL 900107: Bladestorm CD Reduction (AuraScript)
//  Passive proc aura: on melee damage dealt, reduces the
//  cooldown of Bladestorm (46924) by 0.5s.
//  DBC: EFFECT_0 = SPELL_EFFECT_APPLY_AURA / SPELL_AURA_DUMMY
//  Proc filtering via spell_proc table (ProcFlags=0x14).
// ============================================================
class spell_custom_bladestorm_cd_reduce : public AuraScript
{
    PrepareAuraScript(spell_custom_bladestorm_cd_reduce);

    bool CheckProc(ProcEventInfo& /*eventInfo*/)
    {
        // Only proc when Bladestorm is actually on cooldown
        Player* player = GetTarget()->ToPlayer();
        return player && player->GetSpellHistory()->HasCooldown(SPELL_BLADESTORM);
    }

    void HandleProc(ProcEventInfo& /*eventInfo*/)
    {
        PreventDefaultAction();

        Unit* target = GetTarget();
        if (!target)
            return;

        Player* player = target->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        player->GetSpellHistory()->ModifyCooldown(SPELL_BLADESTORM, BLADESTORM_CD_REDUCE_MS);
    }

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(
            spell_custom_bladestorm_cd_reduce::CheckProc);
        OnProc += AuraProcFn(
            spell_custom_bladestorm_cd_reduce::HandleProc);
    }
};

// ============================================================
//  SPELLS 900117 / 900118 / 900119: Whirlwind combos (SpellScript)
//  Hooked on Whirlwind (1680). The three Fury passives are dummy
//  auras of the manually made Spell.dbc block 900108-900121; this
//  script is their only consumer:
//  - 900117 Speedy Bloodthirst: Whirlwind resets Bloodthirst.
//  - 900118 Whirlwind: Overpower: a Whirlwind that hits exactly one
//    enemy casts a free Overpower (900120) at it.
//  - 900119 Whirlwind: Bloodthirst: likewise a free Bloodthirst
//    (900121).
//  The other Fury passives work through their own Spell.dbc data
//  (spell modifiers, 900114/900116 proc triggers, spell_proc).
// ============================================================
class spell_custom_warr_whirlwind_combo : public SpellScript
{
    PrepareSpellScript(spell_custom_warr_whirlwind_combo);

    ObjectGuid _singleTarget;
    uint32 _targetCount = 0;

    void CountTargets(std::list<WorldObject*>& targets)
    {
        _targetCount = uint32(targets.size());
        if (_targetCount == 1)
            _singleTarget = targets.front()->GetGUID();
    }

    void HandleAfterCast()
    {
        Player* player = GetCaster() ? GetCaster()->ToPlayer() : nullptr;
        if (!player || !g_CustomSpellsEnabled)
            return;

        if (player->HasAura(SPELL_FURY_WW_RESETS_BT_PASSIVE))
            player->GetSpellHistory()->ResetCooldown(SPELL_BLOODTHIRST, true);

        if (_targetCount != 1)
            return;

        Unit* target = ObjectAccessor::GetUnit(*player, _singleTarget);
        if (!target || !target->IsAlive()
            || !player->IsValidAttackTarget(target))
            return;

        if (player->HasAura(SPELL_FURY_WW_OVERPOWER_PASSIVE))
            player->CastSpell(target, SPELL_FURY_WW_OVERPOWER_STRIKE, true);
        if (player->HasAura(SPELL_FURY_WW_BLOODTHIRST_PASSIVE))
            player->CastSpell(target, SPELL_FURY_WW_BLOODTHIRST_STRIKE, true);
    }

    void Register() override
    {
        OnObjectAreaTargetSelect += SpellObjectAreaTargetSelectFn(
            spell_custom_warr_whirlwind_combo::CountTargets,
            EFFECT_0, TARGET_UNIT_SRC_AREA_ENEMY);
        AfterCast += SpellCastFn(
            spell_custom_warr_whirlwind_combo::HandleAfterCast);
    }
};

// ============================================================
//  SPELL 900169: Revenge Unlimited Targets (SpellScript)
//  Hooked on Revenge (57823). After hitting the primary target,
//  deals the same damage to all enemies within 8yd of caster.
//  Only active when player has passive aura 900169.
// ============================================================
class spell_custom_prot_revenge_aoe : public SpellScript
{
    PrepareSpellScript(spell_custom_prot_revenge_aoe);

    void HandleAfterHit()
    {
        Unit* caster = GetCaster();
        Unit* mainTarget = GetHitUnit();
        if (!caster || !mainTarget)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!player->HasAura(SPELL_PROT_REVENGE_AOE_PASSIVE))
            return;

        if (!g_CustomSpellsEnabled)
            return;

        int32 damage = GetHitDamage();
        if (damage <= 0)
            return;

        std::list<Unit*> targets;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(caster, caster, 8.0f);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck>
            searcher(caster, targets, check);
        Cell::VisitObjects(caster, searcher, 8.0f);
        targets.remove(mainTarget);

        SpellInfo const* spellInfo = GetSpellInfo();

        for (Unit* target : targets)
        {
            if (!target->IsAlive() || !caster->IsValidAttackTarget(target))
                continue;

            SpellNonMeleeDamage dmgInfo(caster, target, spellInfo, spellInfo->GetSchoolMask());
            dmgInfo.damage = damage;
            caster->DealSpellDamage(&dmgInfo, true);
            caster->SendSpellNonMeleeDamageLog(&dmgInfo);

            LOG_INFO("module",
                "mod-custom-spells: Player {} -> Revenge AoE {} dmg on {}",
                player->GetName(), damage, target->GetName());
        }
    }

    void Register() override
    {
        AfterHit += SpellHitFn(spell_custom_prot_revenge_aoe::HandleAfterHit);
    }
};

// ============================================================
//  SPELL 900170: Thunderclap â†’ Rend + 5Ã— Sunder Armor
//  Hooked on Thunderclap (47502). After hitting each target,
//  applies Rend and 1 stack of Sunder Armor (5 until 2026-10-31).
//  Only active when player has passive aura 900170.
// ============================================================
class spell_custom_prot_tc_rend_sunder : public SpellScript
{
    PrepareSpellScript(spell_custom_prot_tc_rend_sunder);

    void HandleAfterHit()
    {
        Unit* caster = GetCaster();
        Unit* target = GetHitUnit();
        if (!caster || !target)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!player->HasAura(SPELL_PROT_TC_REND_SUNDER_PASSIVE))
            return;

        if (!g_CustomSpellsEnabled)
            return;

        // AddAura, not CastSpell: Rend and Sunder Armor are melee
        // abilities that a cast only lands on enemies in front of the
        // warrior, while Thunder Clap hits all around (2026-10-08 bot run:
        // only the enemies in front got them)
        caster->AddAura(SPELL_REND_R10, target);
        // one application of Sunder Armor per Thunder Clap (third concept
        // list 2026-10-31; it was 5): AddAura on an existing Sunder adds a stack
        caster->AddAura(SPELL_SUNDER_ARMOR, target);

        LOG_INFO("module",
            "mod-custom-spells: Player {} -> TC applied Rend + Sunder on {}",
            player->GetName(), target->GetName());
    }

    void Register() override
    {
        AfterHit += SpellHitFn(spell_custom_prot_tc_rend_sunder::HandleAfterHit);
    }
};

// ============================================================
//  SPELL 900172: Devastate Lightning (SpellScript)
//  Hooked on Devastate (all ranks via -20243). When the struck
//  target carries 5 stacks of Sunder Armor (58567), calls down
//  a lightning strike (900174): 666 + 5/Paragon level nature
//  damage to the target and all enemies within 10yd.
//  Per-target 5s cooldown, tracked on the player.
//  Only active when player has passive aura 900172.
// ============================================================
class DevastateLightningCd : public DataMap::Base
{
public:
    std::unordered_map<ObjectGuid, uint64> NextAllowedMs;
};

class spell_custom_prot_devastate_lightning : public SpellScript
{
    PrepareSpellScript(spell_custom_prot_devastate_lightning);

    void HandleAfterHit()
    {
        Unit* caster = GetCaster();
        Unit* target = GetHitUnit();
        if (!caster || !target)
            return;

        Player* player = caster->ToPlayer();
        if (!player)
            return;

        if (!player->HasAura(SPELL_PROT_DEVASTATE_LIGHT_PASSIVE))
            return;

        if (!g_CustomSpellsEnabled)
            return;

        // Missed/dodged/parried Devastates deal no damage - no trigger
        if (GetHitDamage() <= 0)
            return;

        Aura const* sunder = target->GetAura(SPELL_SUNDER_ARMOR);
        if (!sunder || sunder->GetStackAmount() < DEVASTATE_LIGHTNING_STACKS)
            return;

        uint64 now = static_cast<uint64>(GameTime::GetGameTimeMS().count());
        DevastateLightningCd* cd =
            player->CustomData.GetDefault<DevastateLightningCd>(
                "mod_custom_spells_devastate_lightning");

        auto it = cd->NextAllowedMs.find(target->GetGUID());
        if (it != cd->NextAllowedMs.end() && now < it->second)
            return;

        // Drop expired per-target cooldowns before adding the new one
        for (auto iter = cd->NextAllowedMs.begin();
            iter != cd->NextAllowedMs.end();)
        {
            if (iter->second <= now)
                iter = cd->NextAllowedMs.erase(iter);
            else
                ++iter;
        }
        cd->NextAllowedMs[target->GetGUID()] = now + DEVASTATE_LIGHTNING_CD_MS;

        int32 damage = DEVASTATE_LIGHTNING_BASE
            + static_cast<int32>(GetParagonLevel(player))
            * DEVASTATE_LIGHTNING_PER_LEVEL;

        caster->CastCustomSpell(target, SPELL_PROT_LIGHTNING_STRIKE_DMG,
            &damage, nullptr, nullptr, true);

        LOG_INFO("module",
            "mod-custom-spells: Player {} -> Devastate Lightning {} dmg at {}",
            player->GetName(), damage, target->GetName());
    }

    void Register() override
    {
        AfterHit += SpellHitFn(
            spell_custom_prot_devastate_lightning::HandleAfterHit);
    }
};

// ============================================================
//  SPELL 900173: 10% Block â†’ Enhanced Thunderclap (AuraScript)
//  Passive proc aura: when the warrior blocks an attack,
//  10% chance to cast Enhanced Thunderclap (900175).
// ============================================================
class spell_custom_prot_block_tc : public AuraScript
{
    PrepareAuraScript(spell_custom_prot_block_tc);

    void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();

        Unit* target = GetTarget();
        if (!target)
            return;

        Player* player = target->ToPlayer();
        if (!player)
            return;

        if (!g_CustomSpellsEnabled)
            return;

        if (!(eventInfo.GetHitMask() & PROC_HIT_BLOCK))
            return;

        player->CastSpell(player, SPELL_PROT_ENHANCED_THUNDERCLAP, true);

        LOG_INFO("module",
            "mod-custom-spells: Player {} -> Block -> Enhanced TC triggered",
            player->GetName());
    }

    void Register() override
    {
        OnEffectProc += AuraEffectProcFn(
            spell_custom_prot_block_tc::HandleProc,
            EFFECT_0, SPELL_AURA_DUMMY);
    }
};

void AddWarriorSpellsScripts()
{
    RegisterSpellScript(spell_custom_paragon_strike);
    RegisterSpellScript(spell_custom_bladestorm_cd_reduce);

    // Warrior Fury
    RegisterSpellScript(spell_custom_warr_whirlwind_combo);

    // Warrior Prot
    RegisterSpellScript(spell_custom_prot_revenge_aoe);
    RegisterSpellScript(spell_custom_prot_tc_rend_sunder);
    RegisterSpellScript(spell_custom_prot_devastate_lightning);
    RegisterSpellScript(spell_custom_prot_block_tc);
}
