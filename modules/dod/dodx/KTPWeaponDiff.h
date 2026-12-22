// KTP: pev->weapons followed between usercmds, and its changes reported as pickups and drops.
//
// The baseline moves on every usercmd, paused or not; only the report waits for stats to
// be live. A round restart strips and respawns everyone while stats are paused, and a
// baseline left on the last round's guns made the first live usercmd report the new
// loadout as a pickup and the old gun as a drop.
//
// Templated on the report so scripts/test_weapon_diff.cpp can drive it with a fake.

#ifndef KTP_WEAPON_DIFF_H
#define KTP_WEAPON_DIFF_H

// Bit 31 is the suit. Grenades come and go with every throw, so they are never reported.
static const int KTP_WEAPONBITS_ALL = 0x7fffffff;
static const int KTP_WEAPONBITS_GRENADES = (1<<13) | (1<<14) | (1<<15) | (1<<16);

// Changes to or from an empty set are a death or a spawn, not a pickup or a drop.
// `weapons` is a reference on purpose: a plugin may strip the player inside `report`,
// and the baseline has to end up on what the player holds afterwards.
template <typename Report>
inline void KTPFollowWeapons(int &baseline, const int &weapons, bool live, Report report)
{
	if (live && baseline != 0 && weapons != 0)
	{
		const int now = weapons & KTP_WEAPONBITS_ALL;
		int changed = (baseline ^ now) & ~KTP_WEAPONBITS_GRENADES;
		while (changed)
		{
			const int i = __builtin_ctz(changed);
			changed &= changed - 1;
			if (i >= 1)
				report(i, (now & (1 << i)) ? 1 : 0);
		}
	}

	baseline = weapons & KTP_WEAPONBITS_ALL;
}

#endif // KTP_WEAPON_DIFF_H
