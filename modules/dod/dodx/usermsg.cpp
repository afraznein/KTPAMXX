// vim: set ts=4 sw=4 tw=99 noet:
//
// AMX Mod X, based on AMX Mod by Aleksander Naszko ("OLO").
// Copyright (C) The AMX Mod X Development Team.
// Copyright (C) 2004 Lukasz Wlasinski.
//
// This software is licensed under the GNU General Public License, version 3 or higher.
// Additional exceptions apply. For full license details, see LICENSE.txt or visit:
//     https://alliedmods.net/amxmodx-license

//
// DODX Module
//

#include "amxxmodule.h"
#include "dodx.h"
#include "KTPKillHold.h"
#include "KTPCurWeapon.h"
#include <string.h>

// KTP: Per-victim "client_death already fired this frame" gate.
// The Damage hook fires iFDeath when a tracked attacker damages a victim to <=0 HP.
// DeathMsg always fires (incl. suicide / world-kill / fall). We need DeathMsg to
// cover the no-Damage cases without double-firing for the normal kill flow.
static float g_lastDeathReportTime[33] = {0};
static const float kDeathReportWindow = 0.033f;

// KTP 2026-05-21: per-player observed deaths counter for the score/deaths
// offset validation gate. Ticks once per death event (any cause — frags,
// suicides, world damage, kill console command). Reset in player Init,
// Disconnect, and dodx_reset_all_stats (the Connect path is unreachable in
// extension mode). Exposed via dodx_get_observed_deaths native in NBase.cpp.
//
// NOT a replacement for life.deaths / round.deaths — those are stats counters
// driven through saveKill() and have different semantics (reset on round
// start, only count damage-flow deaths). This counter is purely for the
// pdata-offset validation gate.
int g_observedDeaths[33] = {0};

// Per-life gate for the counter above.
// INVARIANT: a victim dies at most once per life, so g_observedDeaths[i]
// increments at most once between consecutive life starts. The flag is set
// by the first counted death of a life and cleared only at points that
// begin a new life or a new tracking epoch: spawn (PStatus / ResetHUD),
// PreThink observing the player alive, CPlayer Init/Connect/Disconnect,
// and dodx_reset_all_stats. This makes the counter immune to the
// Damage-hook/DeathMsg double-report race regardless of timing; the 33ms
// g_lastDeathReportTime window above stays as the dedup for saveKill()
// and the iFDeath forward (HLStatsX kill-log semantics unchanged).
bool g_deathCountedThisLife[33] = {false};

// Count a death exactly once per life. Both death-report paths call this
// instead of touching g_observedDeaths directly.
static void countObservedDeath(int victimIdx)
{
	if (victimIdx < 1 || victimIdx >= 33)
		return;
	if (g_deathCountedThisLife[victimIdx])
		return;
	g_deathCountedThisLife[victimIdx] = true;
	g_observedDeaths[victimIdx]++;
}

// The Damage hook sees the attacker's HELD weapon a usercmd after the kill, so it
// can name a weapon the engine never logged. The read is gated on the per-life
// death flag and destructive, so no record outlives the death it belongs to.
static int g_engineDeathWeapon[33] = {0};
static int g_engineDeathTally[33] = {0};

// Index 0 is weaponData's mortar entry AND the unknown bucket, so an unresolved
// logname is not separable from a real mortar -- and 0 is where saveKill books an
// unknown weapon anyway, so recording nothing leaves the caller its own read.
static void noteEngineDeathWeapon(int victimIdx, int weapon)
{
	if (victimIdx < 1 || victimIdx >= 33 || weapon <= 0)
		return;
	g_engineDeathWeapon[victimIdx] = weapon;
	g_engineDeathTally[victimIdx] = g_observedDeaths[victimIdx];
}

static int takeEngineDeathWeapon(int victimIdx)
{
	if (victimIdx < 1 || victimIdx >= 33)
		return -1;
	// False until a death in THIS life has been reported, so a record left from an
	// earlier life cannot be picked up by the next one.
	if (!g_deathCountedThisLife[victimIdx])
		return -1;
	if (g_engineDeathWeapon[victimIdx] <= 0)
		return -1;
	if (g_engineDeathTally[victimIdx] != g_observedDeaths[victimIdx])
		return -1;

	int weapon = g_engineDeathWeapon[victimIdx];
	g_engineDeathWeapon[victimIdx] = 0;
	return weapon;
}

static void reportKill(int attackerIdx, int victimIdx, int weapon, int aim, int TA, float reportTime)
{
	CPlayer* pAttacker = GET_PLAYER_POINTER_I(attackerIdx);
	CPlayer* pVictim = GET_PLAYER_POINTER_I(victimIdx);

	pAttacker->saveKill(pVictim, weapon, (aim == 1) ? 1 : 0, TA);
	MF_ExecuteForward(iFDeath, attackerIdx, victimIdx, weapon, aim, TA);
	g_lastDeathReportTime[victimIdx] = reportTime;
	countObservedDeath(victimIdx);
}

static KTPKillHold g_killHold;

// A held kill whose DeathMsg never came is reported with the hook's own read.
void DODX_FlushPendingKill(int victimIdx, bool force)
{
	KTPHeldKill k;
	if (g_killHold.expire(victimIdx, gpGlobals ? gpGlobals->time : 0.0f, force, kDeathReportWindow, k))
		reportKill(k.attacker, victimIdx, k.weapon, k.aim, k.TA, k.time);
}

void DODX_FlushAllPendingKills()
{
	for (int i = 1; i < 33; i++)
		DODX_FlushPendingKill(i, true);
}

void Client_ResetHUD_End(void* mValue)
{
	if (!mPlayer)
		return;
	mPlayer->clearStats = gpGlobals->time + 0.25f;
	// ResetHUD also marks a spawn — second re-arm point for the
	// observed-deaths per-life gate (see g_deathCountedThisLife).
	if (mPlayer->index >= 1 && mPlayer->index < 33)
		g_deathCountedThisLife[mPlayer->index] = false;
}

void Client_RoundState(void* mValue)
{
	if ( mPlayer ) return;

	// KTP: Safety check - gpGlobals must be valid
	if (!gpGlobals)
		return;

	int result = *(int*)mValue;
	if ( result == 1 )
	{
		// KTP: Use cached maxClients value for safety
		int maxClients = gpGlobals->maxClients;
		if (maxClients < 1 || maxClients > 32)
			return;  // Sanity check

		for (int i=1;i<=maxClients;i++)
		{
			CPlayer *pPlayer = GET_PLAYER_POINTER_I(i);
			if (pPlayer && pPlayer->ingame)
			{
				pPlayer->clearRound = gpGlobals->time + 0.25f;
			}
		}
	}
}

void Client_TeamScore(void* mValue)
{
	static int index;

	switch(mState++)
	{
	case 0:
		index = *(int*)mValue;
		break;
	case 1:
		switch (index)
		{
		case 1:
			AlliesScore = *(int*)mValue;
			break;
		case 2:
			AxisScore = *(int*)mValue;
			break;
		}
		break;
	}
}

void Client_ObjScore(void* mValue)
{
	static CPlayer *pPlayer;
	static int score;
	static int playerIdx;

	switch(mState++)
	{
	case 0:
		// KTP: Safety check - gpGlobals must be valid
		if (!gpGlobals)
		{
			pPlayer = NULL;
			break;
		}
		playerIdx = *(int*)mValue;
		if (playerIdx < 1 || playerIdx > gpGlobals->maxClients)
			pPlayer = NULL;
		else
			pPlayer = GET_PLAYER_POINTER_I(playerIdx);
		break;
	case 1:
		// KTP fix: revalidate player pointer - edict could have been freed
		// between case 0 and case 1 if a callback triggered during message dispatch
		if (!pPlayer || !pPlayer->ingame || !pPlayer->pEdict || pPlayer->pEdict->free)
			break;
		score = *(int*)mValue;
		if ( (pPlayer->lastScore = score - (int)(pPlayer->savedScore)) && isModuleActive() )
		{
			pPlayer->updateScore(pPlayer->current,pPlayer->lastScore);
			pPlayer->sendScore = gpGlobals->time + 0.25f;
			// KTP: Mark as pending CP resolution. ObjScore fires BEFORE SetObj in DoD,
			// so g_lastCapturedCP isn't set yet. The CP index will be resolved in
			// PreThink when sendScore fires (~0.2s later, after SetObj has arrived).
			pPlayer->lastScoreCP = -2;  // -2 = pending resolution
		}
		pPlayer->savedScore = score;
		break;
	}
}

void Client_CurWeapon(void* mValue)
{
	static int iState;
	static int iId;

	switch (mState++)
	{
		case 0:
			iState = *(int*)mValue;
			break;

		case 1:
			if (!iState)
				break;

			iId = *(int*)mValue;
			break;

		case 2:
			// KTP: no isModuleActive() gate here. A pause stops the shot count, not the
			// in-hand weapon; see KTPCurWeapon.h.
			if(!iState || !mPlayer)
				break;

			// KTP: Safety check - mPlayer->pEdict must be valid
			if (!mPlayer->pEdict || mPlayer->pEdict->free)
				break;

			// KTP: Bounds check - iId must be a valid weapon index
			if (iId < 0 || iId >= DODMAX_WEAPONS)
				break;

			KTPApplyCurWeapon(*mPlayer, iId, *(int*)mValue, weaponData[iId].needcheck,
				isModuleActive(), [](CPlayer &p) { return get_weaponid(&p); });
			mCurWpnEnd = 1;
			break;
	};
}

void Client_CurWeapon_End(void*)
{
	if(mCurWpnEnd == 1 && mPlayer && mPlayer->index && mPlayer->current && mPlayer->old && (mPlayer->current != mPlayer->old))
		MF_ExecuteForward(iFCurWpnForward, mPlayer->index, mPlayer->current, mPlayer->old);

	mCurWpnEnd = 0;
}


/*
Nie ma damage event ...
*/
void Client_Health_End(void* mValue)
{
	// dod_damage_pre changes gameplay, so it runs while stats are paused; only the stats writes wait.
	const bool statsActive = isModuleActive();

	if (!mPlayer)
		return;

	// KTP: Check pEdict is valid before accessing
	if (!mPlayer->pEdict || mPlayer->pEdict->free)
		return;

	edict_t *enemy = mPlayer->pEdict->v.dmg_inflictor;
	int damage = (int)mPlayer->pEdict->v.dmg_take;

	// KTP: Check if we have valid damage and enemy pointer
	// NOTE: We do NOT check enemy->free here because grenade entities can be freed
	// after damaging the first victim but before processing subsequent victims.
	// We'll handle freed entities by falling back to self-damage below.
	if (!damage || !enemy)
		return;

	int weapon = 0;
	int aim = 0;

	mPlayer->pEdict->v.dmg_take = 0.0;

	CPlayer* pAttacker = NULL;

	// KTP: If enemy entity is freed, skip directly to grenade lookup
	// This happens when a grenade damages multiple victims - the entity
	// may be freed after the first victim but before subsequent ones
	if (enemy->free)
	{
		g_grenades.find(enemy, &pAttacker, weapon);
	}
	// KTP: Extra safety check for enemy edict validity before accessing flags
	else if((enemy->v.flags & (FL_CLIENT | FL_FAKECLIENT)))
	{
		// KTP: Validate enemy player index is in range
		int enemyIdx = ENTINDEX_SAFE(enemy);
		if (enemyIdx < 1 || enemyIdx > gpGlobals->maxClients)
		{
			pAttacker = mPlayer;  // Fall back to self-damage
		}
		else
		{
			pAttacker = GET_PLAYER_POINTER_I(enemyIdx);

			// KTP: Check attacker is valid and ingame
			if (!pAttacker->ingame || !pAttacker->pEdict || pAttacker->pEdict->free)
			{
				pAttacker = mPlayer;
			}
			else
			{
				weapon = pAttacker->current;

				// KTP: Bounds check for weapon array
				if (weapon >= 0 && weapon < DODMAX_WEAPONS)
				{
					if ( weaponData[weapon].needcheck )
						weapon = get_weaponid(pAttacker);

					aim = pAttacker->aiming;

					if ( statsActive && weaponData[weapon].melee )
						pAttacker->saveShot(weapon);
				}
			}
		}
	}
	else
	{
		g_grenades.find(enemy, &pAttacker, weapon);
	}

	int TA = 0;

	if ( !pAttacker )
		pAttacker = mPlayer;

	if ( pAttacker->index != mPlayer->index )
	{
		// KTP: Check pEdict is valid before accessing for team comparison
		if ( pAttacker->pEdict && !pAttacker->pEdict->free &&
		     mPlayer->pEdict->v.team == pAttacker->pEdict->v.team )
			TA = 1;
	}

	// KTP: Fire pre-damage forward to allow damage modification
	// Plugins can return a modified damage value (lower to reduce, 0 to block)
	int effectiveDamage = damage;
	if (iFDamagePre >= 0)
	{
		cell result = MF_ExecuteForward(iFDamagePre, pAttacker->index, mPlayer->index, damage, weapon, aim, TA);

		// If plugin returned a different damage value, apply the reduction
		if (result >= 0 && result < damage)
		{
			int reduction = damage - result;
			effectiveDamage = result;

			// Heal the player by the reduction amount (effectively reducing the damage taken)
			// Only heal if player is still alive and reduction is meaningful
			if (mPlayer->IsAlive() && reduction > 0)
			{
				float newHealth = mPlayer->pEdict->v.health + (float)reduction;
				// Cap at max health (100 for DoD, could be higher with other mods)
				if (newHealth > 100.0f)
					newHealth = 100.0f;
				mPlayer->pEdict->v.health = newHealth;

				// KTP: Send Health message to update client HUD
				// The game already sent the Health message with the reduced value,
				// so we need to send another one with the correct value after heal-back
				// gmsgHealth is 0 until captured; type-0 is Sys_Error. Skipping
				// only loses the heal-back HUD correction, never the health change.
				if (gmsgHealth > 0)
				{
				MESSAGE_BEGIN(MSG_ONE, gmsgHealth, NULL, mPlayer->pEdict);
				WRITE_BYTE((int)newHealth);
				MESSAGE_END();
				}
			}
		}
	}

	if ( !statsActive )
		return;

	// Use effective damage for stats tracking
	if ( pAttacker->index != mPlayer->index )
	{
		pAttacker->saveHit( mPlayer , weapon , effectiveDamage, aim );
	}

	MF_ExecuteForward( iFDamage, pAttacker->index, mPlayer->index, effectiveDamage, weapon, aim, TA );

	if ( !mPlayer->IsAlive() )
	{
		// Symmetric side of the DeathMsg dedup: if DeathMsg already reported
		// this victim's death inside the window, firing here again would
		// double-log the kill in HLStatsX. (The observed-deaths counter has
		// its own per-life gate and doesn't rely on this window.)
		// Negative delta = server time restarted (map change), not a dup.
		if (mPlayer->index >= 1 && mPlayer->index < 33 && gpGlobals)
		{
			float delta = gpGlobals->time - g_lastDeathReportTime[mPlayer->index];
			if (delta >= 0.0f && delta < kDeathReportWindow)
				return;
		}

		int victimIdx = mPlayer->index;
		float now = gpGlobals ? gpGlobals->time : 0.0f;

		// HLStatsX joins the frag marker to the stock kill line on the weapon, and
		// the engine's own name for it carries the melee and butt variants a
		// held-weapon read gets wrong.
		int killWeapon = takeEngineDeathWeapon(victimIdx);
		if (killWeapon >= 0)
		{
			reportKill(pAttacker->index, victimIdx, killWeapon, aim, TA, now);
			return;
		}

		if (!KTPKillHold::validSlot(victimIdx))
		{
			pAttacker->saveKill(mPlayer, weapon, (aim == 1) ? 1 : 0, TA);
			MF_ExecuteForward(iFDeath, pAttacker->index, victimIdx, weapon, aim, TA);
			return;
		}

		DODX_FlushPendingKill(victimIdx, true);
		g_killHold.hold(victimIdx, pAttacker->index, weapon, aim, TA, now);
		// Stamped now, not at report time, so a duplicate Health inside the window is
		// still dropped exactly as it was when this hook reported immediately.
		g_lastDeathReportTime[victimIdx] = now;
	}
}

// KTP: DoD's WeaponList carries no weapon-name string. Fields, read out of
// CBasePlayer::UpdateClientData in dod_i386.so md5 4f4727b2...: ammo1 index,
// max ammo1, ammo2 index, max ammo2, slot, position, SHORT weapon id, flags,
// clip. Field 0 is the DLL's own GetAmmoIndex(pszAmmo1) — this map's live
// m_rgAmmo slot — and field 6 is the DODW_* id.
void Client_WeaponList(void* mValue)
{
  static int iAmmoIndex = -1;

  int field = mState++;

  // mState is only ours if DODX_OnMsgBegin actually ran for this message; when
  // it bails the field counter is the previous message's, and misreading it here
  // would file a bogus slot for a bogus weapon.
  if (!g_bServerActive)
    return;

  switch (field)
  {
  case 0:
    iAmmoIndex = *(int*)mValue;
    break;

  case 6:
    {
      int wpnId = *(int*)mValue;
      if (wpnId > 0 && wpnId < DODMAX_WEAPONS &&
          iAmmoIndex >= 0 && iAmmoIndex < DODX_MAX_AMMO_SLOTS)
      {
        g_ammoIndexByWeapon[wpnId] = iAmmoIndex;
        DODX_CheckAmmoIndexDrift(wpnId, iAmmoIndex);
        DODX_NoteGrenadeSlotSource(wpnId, DODX_SLOT_SRC_WEAPONLIST);
      }
      // Consumed: a later id must not pair with this weapon's index.
      iAmmoIndex = -1;
    }
    break;
  }
}

void Client_AmmoX(void* mValue)
{
  static int iAmmo;

  switch (mState++)
  {
  case 0:
    iAmmo = *(int*)mValue;
    break;
  case 1:
	if (!mPlayer ) 
		break;
    for(int i = 1; i < DODMAX_WEAPONS ; ++i)
	{
      if (iAmmo == weaponData[i].ammoSlot)
        mPlayer->weapons[i].ammo = *(int*)mValue;
	}
  }
}

void Client_AmmoShort(void* mValue)
{
  static int iAmmo;

  switch (mState++)
  {
  case 0:
    iAmmo = *(int*)mValue;
    break;

  case 1:
	if(!mPlayer ) 
		break;

    for(int i = 1; i < DODMAX_WEAPONS ; ++i) 
	{
      if (iAmmo == weaponData[i].ammoSlot)
		  mPlayer->weapons[i].ammo = *(int*)mValue;
	}
  }
}

// Called with a value of 90 at start 20 when someone scopes in and 0 when they scope out
void Client_SetFOV(void* mValue)
{
	if(!mPlayer)
		return;

	mPlayer->Scoping(*(int*)mValue);
}

void Client_SetFOV_End(void* mValue)
{
	if(!mPlayer)
		return;

	mPlayer->ScopingCheck();
}

void Client_Object(void* mValue)
{
	if(!mPlayer)
		return;

	// KTP: Check pEdict is valid before accessing
	if (!mPlayer->pEdict || mPlayer->pEdict->free)
		return;

	// First need to find out what was picked up
	const char *classname;
	edict_t* pObject = NULL;

	//const char* value;

	//if(mValue)
	//{
	//	value = (char*)mValue;
	//}

	if(!mPlayer->object.carrying)
	{
		// We grab the first object within the sphere of our player
		pObject = FindEntityInSphere(mPlayer->pEdict, mPlayer->pEdict, 50.0);

		// The loop through all the objects within the sphere
		while(pObject && !FNullEnt(pObject))
		{
			classname = STRING(pObject->v.classname);

			if(strcmp(classname, "dod_object") == 0)
			{
				mPlayer->object.pEdict = pObject;
				mPlayer->object.do_forward = true;
				return;
			}

			pObject = FindEntityInSphere(pObject, mPlayer->pEdict, 50.0);
		}
	}

	else
	{
		mPlayer->object.do_forward = true;
	}
}

void Client_Object_End(void* mValue)
{
	if(!mPlayer)
		return;

	float fposition[3];

	if(mPlayer->object.do_forward)
	{
		mPlayer->object.do_forward = (mPlayer->object.do_forward) ? false : true;
		mPlayer->object.carrying = (mPlayer->object.carrying) ? false : true;

		if (mPlayer->object.pEdict && !FNullEnt(mPlayer->object.pEdict))
		{
			mPlayer->object.pEdict->v.origin.CopyToArray(fposition);
			cell position[3];
			position[0] = amx_ftoc(fposition[0]);
			position[1] = amx_ftoc(fposition[1]);
			position[2] = amx_ftoc(fposition[2]);
			cell pos = MF_PrepareCellArray(position, 3);
			// KTP: Use ENTINDEX_SAFE to avoid crash in extension mode
			MF_ExecuteForward(iFObjectTouched, mPlayer->index, ENTINDEX_SAFE(mPlayer->object.pEdict), pos, mPlayer->object.carrying);
		}

		if(!mPlayer->object.carrying)
			mPlayer->object.pEdict = NULL;
	}
}

// KTP: Control Point tracking - ported from dodfun module
// Parses InitObj message containing all CP data for the map.
//
// Two modes of operation, decided in case 0:
//   1. mObjects.count == 0 — Metamod path. Use InitObj as the sole source.
//   2. mObjects.count > 0  — Extension-mode path. The entity scan ran first and
//      populated mObjects, and DODX_ResolveCPIdentityFromDLL owns the ordering
//      from there. InitObj is read-only in this mode.
//
// This used to reorder mObjects from a matching InitObj, and that is issue #11:
// message field 3 is the DLL's *current* team, not the default owner, and the DLL
// has not applied default ownership when it sends this — measured on dod_jagd, where
// pdata m_iDefaultOwner reads 1/1/2 while field 3 arrives as 0 for all three. The
// parser wrote that 0 into default_owner AND owner, so every CP went neutral until
// the first capture, wiping the BSP-seeded defaults. Reordering here also could not
// be relied on: it needs newCount == mObjects.count, which fails on dod_merderet
// (six entities, five claimed), and on dod_saints2_b3e the parse desynchronises and
// reads a CP's icon field as the count. Resolving against CControlPointMaster has
// none of those problems and covers every map, so this path is gone rather than fixed.

void Client_InitObj(void* mValue)
{
	static int num;

	// No mDest filter — accept InitObj from any source:
	// MSG_BROADCAST (0) during ServerActivate, MSG_ONE (1) on player connect,
	// MSG_ALL (2) in some configurations. InitObj is global CP data that
	// doesn't depend on the target player context.

	switch (mState++)
	{
	case 0:
		num = 0;
		{
			int newCount = *(int*)mValue;
#ifdef DODX_DEBUG_CP_INIT
			MF_Log("[DODX] InitObj case 0: newCount=%d mObjects.count=%d finalized=%d",
				newCount, mObjects.count, g_cpOrderingFinalized ? 1 : 0);
#endif

			// Anything already scanned wins: the entity scan plus the DLL-master
			// resolve is strictly better information than this message.
			if (mObjects.count > 0 || g_cpOrderingFinalized)
			{
				mState = 999;
				return;
			}

			mObjects.count = newCount;
		}
		if (mObjects.count == 0)
			mObjects.Clear();
		if (mObjects.count > 12)
			mObjects.count = 12;
		break;
	case 1:
		if (num < 12)
			mObjects.obj[num].pEdict = GETEDICT(*(int*)mValue);
		break;
	case 2:
		if (num < 12)
			mObjects.obj[num].index = *(int*)mValue;
		break;
	case 3:
		// The DLL writes m_iTeam here — current owner, not the default. Only the
		// Metamod path reaches this, where nothing else supplies either field, so
		// both are set from it; do not copy this pattern anywhere that has a BSP seed.
		if (num < 12)
		{
			mObjects.obj[num].owner = *(int*)mValue;
			mObjects.obj[num].default_owner = mObjects.obj[num].owner;
		}
		break;
	case 4:
		if (num < 12)
			mObjects.obj[num].visible = *(int*)mValue;
		break;
	case 5:
		if (num < 12)
			mObjects.obj[num].icon_neutral = *(int*)mValue;
		break;
	case 6:
		if (num < 12)
			mObjects.obj[num].icon_allies = *(int*)mValue;
		break;
	case 7:
		if (num < 12)
			mObjects.obj[num].icon_axis = *(int*)mValue;
		break;
	case 8:
		if (num < 12)
			mObjects.obj[num].origin_x = *(float*)mValue;
		break;
	case 9:
		if (num < 12)
			mObjects.obj[num].origin_y = *(float*)mValue;
		mState = 1;
		num++;
		if (num == mObjects.count)
		{
			MF_Log("[DODX] InitObj: parsed %d control points from message", mObjects.count);

			if (iFInitCP >= 0)
				MF_ExecuteForward(iFInitCP);
		}
		break;
	}
}

// KTP: Control Point ownership change - ported from dodfun module
// Parses SetObj message (cp_index, new_owner, unused_byte)
void Client_SetObj(void* mValue)
{
	static int id;

	switch (mState++)
	{
	case 0:
		id = *(int*)mValue;
		break;
	case 1:
	{
		int newOwner = *(int*)mValue;
		if (id >= 0 && id < mObjects.count)
		{
			int oldOwner = mObjects.obj[id].owner;
			mObjects.obj[id].owner = newOwner;
			// Track last CP capture for ObjScore correlation
			if (newOwner != oldOwner)
			{
				g_lastCapturedCP = id;
				g_lastCapturedTime = gpGlobals->time;

				// Claim the scores waiting on this flip now; read from the global at send
				// time, a second flip inside the 0.25 s deferral would take them too.
				for (int i = 1; i <= gpGlobals->maxClients; ++i)
				{
					CPlayer *pScorer = GET_PLAYER_POINTER_I(i);
					if (pScorer->lastScoreCP == -2)
						pScorer->lastScoreCP = id;
				}
				if (iFCPCaptured >= 0)
					MF_ExecuteForward(iFCPCaptured, id, newOwner, oldOwner);
			}
		}
		break;
	}
	}
}

// This seems to be only called when the player spawns
void Client_PStatus(void* mValue)
{
	switch(mState++)
	{
		case 0:
		{
			// KTP: Safety check - gpGlobals must be valid
			if (!gpGlobals)
				break;

			int playerIdx = *(int*)mValue;

			// KTP: Safety check - validate maxClients before using
			int maxClients = gpGlobals->maxClients;
			if (maxClients < 1 || maxClients > 32)
				break;

			if (playerIdx >= 1 && playerIdx <= maxClients)
			{
				// New life begins — re-arm the observed-deaths per-life gate.
				// PStatus is not stats-pause gated, so this stays reliable
				// through round-freeze pauses (PreThink does not run then).
				if (playerIdx < 33)
					g_deathCountedThisLife[playerIdx] = false;
				MF_ExecuteForward(iFSpawnForward, playerIdx);
			}
			break;
		}
	}
}

// KTP: DeathMsg user message handler.
// Format: BYTE killer_index, BYTE victim_index, BYTE weapon id (see KTPKillHold::deathMsgWeapon).
// DeathMsg fires for every death — including suicides via "kill" console,
// world deaths (fall, drown, kill triggers) where no Damage message is sent.
// A kill the Damage hook is holding is reported here with this message's weapon;
// otherwise dedup against g_lastDeathReportTime so one death fires once.
void Client_DeathMsg(void* mValue)
{
	static int killerIdx;
	static int victimIdx;

	switch (mState++)
	{
	case 0:
		killerIdx = *(int*)mValue;
		break;
	case 1:
		victimIdx = *(int*)mValue;
		break;
	case 2:
	{
		if (!gpGlobals) break;

		int maxClients = gpGlobals->maxClients;
		if (maxClients < 1 || maxClients > 32) break;

		if (victimIdx < 1 || victimIdx > maxClients) break;

		float now = gpGlobals->time;

		// killer 0 (world) is left as-is; the SMA already remaps killer<1 to victim
		// to mark it as a suicide.
		if (killerIdx < 0) killerIdx = 0;
		if (killerIdx > maxClients) killerIdx = 0;

		int killerWeapon = (killerIdx >= 1) ? GET_PLAYER_POINTER_I(killerIdx)->current : 0;
		int weapon = KTPKillHold::deathMsgWeapon(mValue, DODMAX_WEAPONS - DODMAX_CUSTOMWPNS, killerWeapon);

		// The Damage hook got here first and is holding its report for this name.
		KTPHeldKill held;
		if (g_killHold.resolve(victimIdx, killerIdx, weapon, held))
		{
			reportKill(held.attacker, victimIdx, held.weapon, held.aim, held.TA, held.time);
			// Must follow reportKill's countObservedDeath: the tally is this record's key.
			noteEngineDeathWeapon(victimIdx, weapon);
			break;
		}

		// Dedup: skip if Damage hook already fired iFDeath for this victim
		// in the current or last few frames. Damage and DeathMsg normally ship
		// in the same server frame (both generated during the same SV_RunCmd
		// pass), so well under 1ms apart. A 33ms window (~4 frames at
		// sv_maxupdaterate 120) is comfortably beyond expected engine timing
		// jitter while minimizing the chance of suppressing a legitimate
		// quick re-death.
		//
		// KNOWN LIMITATION: If a damage message races the DeathMsg by >33ms
		// (e.g. under a server FPS dip), DeathMsg fires first with TA=0 and
		// the Damage hook's subsequent fire gets suppressed by this guard.
		// A real teamkill via a world-damage source (grenade, trigger_hurt)
		// could then be logged as non-TK in HLStatsX. Narrow edge case —
		// the Damage hook owns real-time TK detection for the >99% normal
		// kill path. Revisit if stats regressions surface.
		// Negative delta = server time restarted (map change), not a dup.
		float delta = now - g_lastDeathReportTime[victimIdx];
		if (delta >= 0.0f && delta < kDeathReportWindow)
			break;

		int aim = 0;   // No hitplace info on DeathMsg
		int TA = 0;    // Teamkill flag — Damage hook owns the proper detection
		MF_ExecuteForward(iFDeath, killerIdx, victimIdx, weapon, aim, TA);
		g_lastDeathReportTime[victimIdx] = now;
		countObservedDeath(victimIdx);
		// Must follow countObservedDeath: the tally is this record's key.
		noteEngineDeathWeapon(victimIdx, weapon);
		break;
	}
	}
}

