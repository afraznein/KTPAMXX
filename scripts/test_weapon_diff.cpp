// Exercises KTPFollowWeapons -- dod_client_weaponpickup across a stats pause.
// Built and run by ci.yml twice: once with -DNEGATIVE_CONTROL, which must FAIL, and
// once without, which must pass.
//
// The negative control is the pre-fix hook: a paused usercmd returned before the weapon
// baseline moved, so the first live usercmd compared the new loadout with last round's.
//
// Usercmd() mirrors DODX_OnPlayerPreThink in modules/dod/dodx/moduleconfig.cpp.
#include <stdio.h>
#include <vector>
#include "KTPWeaponDiff.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

// weaponData indices (modules/dod/dodx/Utils.cpp).
enum { W_AMERKNIFE = 1, W_COLT = 3, W_GARAND = 5, W_KAR = 10, W_BAR = 11, W_HANDGRENADE = 13 };
enum { SUIT = (int)0x80000000 };

static int Bits(int gun) { return SUIT | (1 << W_AMERKNIFE) | (1 << W_COLT) | (1 << gun); }

struct Event { int weapon, value; };

struct FakePlayer
{
	int weapons = 0;
	int baseline = 0;
	bool paused = false;
	std::vector<Event> events;

	void Usercmd()
	{
#ifdef NEGATIVE_CONTROL
		if (paused)
			return;
#endif
		KTPFollowWeapons(baseline, weapons, !paused,
			[this](int weapon, int value) { events.push_back({ weapon, value }); });
	}

	void Hold(int bits) { weapons = bits; Usercmd(); Usercmd(); }

	bool Saw(int weapon, int value) const
	{
		for (const Event &e : events)
			if (e.weapon == weapon && e.value == value)
				return true;
		return false;
	}
};

// Alive on `before` when the round ends, respawned on `after` in the freeze, then live.
static void RoundRestart(FakePlayer &p, int before, int after)
{
	p.Hold(Bits(before));
	p.paused = true;
	p.Usercmd();
	p.Hold(0);
	p.Hold(Bits(after));
	p.events.clear();
	p.paused = false;
	p.Usercmd();
}

int main()
{
	{
		FakePlayer p;
		RoundRestart(p, W_BAR, W_GARAND);
		CHECK(!p.Saw(W_GARAND, 1), "the restart loadout is not a pickup");
		CHECK(!p.Saw(W_BAR, 0), "last round's gun is not a drop at the new spawn");
		CHECK(p.events.empty(), "round-live after a gun change reports nothing");

		// A genuine swap in the first live usercmds of that life still reports.
		p.Hold(Bits(W_GARAND) & ~(1 << W_GARAND));
		CHECK(p.events.size() == 1 && p.Saw(W_GARAND, 0), "a drop straight after round-live is reported once");
		p.Hold(Bits(W_KAR));
		CHECK(p.events.size() == 2 && p.Saw(W_KAR, 1), "a pickup straight after round-live is reported once");
	}
	{
		FakePlayer p;
		RoundRestart(p, W_GARAND, W_GARAND);
		CHECK(p.events.empty(), "round-live on the same gun reports nothing");
	}
	{
		// The respawn can reach the hook with no empty usercmd in between.
		FakePlayer p;
		p.Hold(Bits(W_KAR));
		p.paused = true;
		p.Hold(Bits(W_GARAND));
		p.paused = false;
		p.Usercmd();
		CHECK(p.events.empty(), "a strip and re-equip inside one usercmd of the freeze reports nothing");
	}
	{
		// Unpaused behaviour: silent at spawn and death, drops and pickups once each.
		FakePlayer p;
		p.Hold(Bits(W_GARAND));
		CHECK(p.events.empty(), "a spawn reports nothing");
		p.Hold(Bits(W_KAR));
		CHECK(p.events.size() == 2 && p.Saw(W_GARAND, 0) && p.Saw(W_KAR, 1), "a swap is one drop and one pickup");
		p.events.clear();
		p.Hold(Bits(W_KAR) | (1 << W_HANDGRENADE));
		p.Hold(Bits(W_KAR));
		CHECK(p.events.empty(), "grenades are not reported");
		p.Hold(Bits(W_KAR) & ~SUIT);
		CHECK(p.events.empty(), "the suit bit is not reported");
		p.Hold(0);
		CHECK(p.events.empty(), "a death reports nothing");
	}
	{
		// A plugin that strips the player from inside the forward.
		int weapons = Bits(W_KAR), baseline = Bits(W_GARAND) & KTP_WEAPONBITS_ALL;
		KTPFollowWeapons(baseline, weapons, true, [&](int, int) { weapons = 0; });
		CHECK(baseline == 0, "the baseline follows a change made inside the forward");
	}

	if (fails)
	{
		printf("%d check(s) failed\n", fails);
		return 1;
	}
	printf("all weapon-diff checks passed\n");
	return 0;
}
