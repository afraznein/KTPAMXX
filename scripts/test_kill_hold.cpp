// Exercises KTPKillHold -- the Damage-hook kill that waits for DeathMsg to name the
// weapon the engine logged. Built and run by ci.yml twice: once with -DNEGATIVE_CONTROL,
// which must FAIL, and once without, which must pass.
//
// The negative control is the pre-fix flow, not a planted assert: the Damage hook
// reports at once with the held weapon. The Lane B pairs below (mp44 against kar,
// scopedkar against kar, bar against garandbutt) are the ones that failed the nightly
// frag-context join, so this harness fails on exactly the bug it exists for.
//
// The driver mirrors the call order in modules/dod/dodx/usermsg.cpp: Client_Health_End
// holds, Client_DeathMsg resolves, CPlayer::PreThink expires, Disconnect forces.
//
// DeathMsg's weapon reaches the handler as the core delivers it, a pointer to the int
// holding the message's BYTE, and is decoded by the same call usermsg.cpp makes. The
// second negative control, -DNEGATIVE_CONTROL_STRING_DECODE, is the old handler that
// read that pointer as a logname string: it never resolves, so the held read leaks.
// The third, -DNEGATIVE_CONTROL_IDENTITY_DECODE, takes every byte below the custom slots
// as a weaponData index. That is wrong from 32 up, where DeathNotice numbers the weapons
// it renames in its own order: Lane B run 49989218375 logged a bayonet kill (byte 37)
// that this decode filed as brit_knife (weaponData 37).
#include <stdio.h>
#include <string.h>
#include "KTPKillHold.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

// weaponData indices (modules/dod/dodx/Utils.cpp). Below 32 these are also DoD's
// DeathMsg ids.
enum { W_AMERKNIFE = 1, W_GARAND = 5, W_SCOPEDKAR = 6, W_THOMPSON = 7,
       W_MP44 = 8, W_KAR = 10, W_BAR = 11, W_MP40 = 12, W_GRENADE = 13, W_GRENADE2 = 14,
       W_M1CARBINE = 20, W_FG42 = 23, W_K43 = 24, W_ENFIELD = 25, W_BAZOOKA = 29,
       W_PSCHRECK = 30, W_PIAT = 31, W_SCOPED_FG42 = 32, W_FCARBINE = 33, W_BAYONET = 34,
       W_SCOPED_ENFIELD = 35, W_MILLS_BOMB = 36, W_BRIT_KNIFE = 37, W_GARANDBUTT = 38,
       W_ENF_BAYONET = 39, W_MORTAR = 40, W_K43BUTT = 41 };

// The bytes CDoDTeamPlay::DeathNotice writes for the names it renames, read out of
// dod_i386.so md5 4f4727b2... (the fleet build). Both butts are 42.
enum { DM_MORTAR = 32, DM_SCOPED_FG42 = 35, DM_FCARBINE = 36, DM_BAYONET = 37,
       DM_SCOPED_ENFIELD = 38, DM_MILLS_BOMB = 39, DM_BRIT_KNIFE = 40, DM_BUTT = 42,
       DM_ENF_BAYONET = 43 };

// DODMAX_WEAPONS - DODMAX_CUSTOMWPNS (modules/dod/dodx/CMisc.h).
static const int kStockWeapons = 42;

static int DecodeDeathMsgWeapon(int messageByte, int killerWeapon = 0)
{
    int iValue = messageByte;
    const void *mValue = &iValue;
#ifdef NEGATIVE_CONTROL_STRING_DECODE
    static const char *const lognames[] = { "mortar", "amerknife", "gerknife", "colt",
        "luger", "garand", "scopedkar", "thompson", "mp44", "spring", "kar", "bar", "mp40" };
    const char *name = (const char *)mValue;
    for (int i = 0; i < (int)(sizeof(lognames) / sizeof(lognames[0])); i++)
        if (name[0] && strcmp(name, lognames[i]) == 0)
            return i;
    (void)killerWeapon;
    return 0;
#elif defined(NEGATIVE_CONTROL_IDENTITY_DECODE)
    (void)killerWeapon;
    int id = *(const int *)mValue;
    return (id > 0 && id < kStockWeapons) ? id : 0;
#else
    return KTPKillHold::deathMsgWeapon(mValue, kStockWeapons, killerWeapon);
#endif
}

static const float kWindow = 0.033f;

struct Report { int attacker, victim, weapon, aim, TA; };
static Report reports[16];
static int nReports = 0;

static void Report_(int attacker, int victim, int weapon, int aim, int TA)
{
    if (nReports < 16)
        reports[nReports] = Report{ attacker, victim, weapon, aim, TA };
    nReports++;
}

static KTPKillHold hold;

static void Fresh()
{
    // Garbage first, so a slot that reads active without a hold() is caught. The byte is
    // odd so the garbage bool reads true however the compiler tests it; 0x5a read false
    // in one inlined test and true in another under newer GCC at -O1 and up.
    memset((void *)&hold, 0x5b, sizeof(hold));
    for (int v = 0; v < KTPKillHold::kSlots; v++)
    {
        KTPHeldKill drop;
        hold.expire(v, 1e9f, true, kWindow, drop);
    }
    nReports = 0;
}

static void DamageDeath(int victim, int attacker, int heldWeapon, int aim, int TA, float now)
{
#ifdef NEGATIVE_CONTROL
    (void)now;
    Report_(attacker, victim, heldWeapon, aim, TA);
#else
    KTPHeldKill k;
    if (hold.expire(victim, now, true, kWindow, k))
        Report_(k.attacker, victim, k.weapon, k.aim, k.TA);
    hold.hold(victim, attacker, heldWeapon, aim, TA, now);
#endif
}

static void DeathMsg(int killer, int victim, int messageByte, int killerWeapon = 0)
{
    KTPHeldKill k;
    if (hold.resolve(victim, killer, DecodeDeathMsgWeapon(messageByte, killerWeapon), k))
        Report_(k.attacker, victim, k.weapon, k.aim, k.TA);
}

static void Think(int victim, float now, bool force = false)
{
    KTPHeldKill k;
    if (hold.expire(victim, now, force, kWindow, k))
        Report_(k.attacker, victim, k.weapon, k.aim, k.TA);
}

// messageByte is what DeathMsg carries; engineWeapon is the weaponData index for the
// name the engine logged. killerWeapon is the killer's CurWeapon id at DeathMsg.
static void EngineNamesTheKill(const char *what, int heldWeapon, int messageByte,
    int engineWeapon, int aim, int killerWeapon = 0)
{
    Fresh();
    DamageDeath(5, 11, heldWeapon, aim, 0, 246.90f);
    DeathMsg(11, 5, messageByte, killerWeapon);
    Think(5, 247.00f);
    char msg[160];
    snprintf(msg, sizeof(msg), "%s: exactly one report", what);
    CHECK(nReports == 1, msg);
    snprintf(msg, sizeof(msg), "%s: reported under the engine's weapon", what);
    CHECK(nReports >= 1 && reports[0].weapon == engineWeapon, msg);
    snprintf(msg, sizeof(msg), "%s: hitplace survives the hold", what);
    CHECK(nReports >= 1 && reports[0].aim == aim, msg);
    snprintf(msg, sizeof(msg), "%s: killer and victim unchanged", what);
    CHECK(nReports >= 1 && reports[0].attacker == 11 && reports[0].victim == 5, msg);
}

int main()
{
    // ---------------- the Lane B disagreements ----------------
    // Run 42970288647: held mp44 against engine kar on a headshot (which is also the
    // headshot 11-vs-10 shortfall), and held scopedkar against engine kar.
    EngineNamesTheKill("mp44 held, kar logged, headshot", W_MP44, W_KAR, W_KAR, 1);
    EngineNamesTheKill("scopedkar held, kar logged", W_SCOPEDKAR, W_KAR, W_KAR, 0);
    // Run 40907170635: a butt kill. The killer still holds the bar as far as CurWeapon
    // knows, so the shared butt byte falls to garandbutt.
    EngineNamesTheKill("bar held, garandbutt logged", W_BAR, DM_BUTT, W_GARANDBUTT, 0, W_BAR);
    EngineNamesTheKill("garand held, garandbutt logged", W_GARAND, DM_BUTT, W_GARANDBUTT, 0, W_GARAND);
    EngineNamesTheKill("k43 held, k43butt logged", W_K43, DM_BUTT, W_K43BUTT, 0, W_K43);

    // Run 49989218375: an Axis kar bayonet kill. DeathMsg sent 37, which is brit_knife
    // in weaponData, so the identity decode filed it as a knife.
    EngineNamesTheKill("bayonet held, bayonet logged, headshot", W_BAYONET, DM_BAYONET,
        W_BAYONET, 1, W_KAR);
    EngineNamesTheKill("kar held, bayonet logged", W_KAR, DM_BAYONET, W_BAYONET, 0, W_KAR);
    EngineNamesTheKill("amerknife held, brit_knife logged", W_AMERKNIFE, DM_BRIT_KNIFE,
        W_BRIT_KNIFE, 0, W_AMERKNIFE);
    EngineNamesTheKill("enfield held, enf_bayonet logged", W_ENFIELD, DM_ENF_BAYONET,
        W_ENF_BAYONET, 0, W_ENFIELD);

    // Run 43166041981, on a build carrying the hold: each a bot's first kill after a
    // round-freeze respawn into a new class, so the hook still held the old class's gun.
    EngineNamesTheKill("bar held, garand logged", W_BAR, W_GARAND, W_GARAND, 0);
    EngineNamesTheKill("bar held, thompson logged, headshot", W_BAR, W_THOMPSON, W_THOMPSON, 1);
    EngineNamesTheKill("mp40 held, mp44 logged, headshot", W_MP40, W_MP44, W_MP44, 1);

    // ---------------- DeathMsg's weapon byte ----------------
    CHECK(DecodeDeathMsgWeapon(W_KAR) == W_KAR, "a weapon's own id decodes to itself");
    CHECK(DecodeDeathMsgWeapon(W_PIAT) == W_PIAT, "the last own id decodes to itself");
    CHECK(DecodeDeathMsgWeapon(W_GRENADE) == W_GRENADE, "grenade decodes");
    CHECK(DecodeDeathMsgWeapon(W_GRENADE2) == W_GRENADE2, "grenade2 decodes");
    CHECK(DecodeDeathMsgWeapon(W_BAZOOKA) == W_BAZOOKA, "bazooka decodes");
    CHECK(DecodeDeathMsgWeapon(W_PSCHRECK) == W_PSCHRECK, "pschreck decodes");

    // Every renamed variant DeathNotice writes.
    CHECK(DecodeDeathMsgWeapon(DM_MORTAR) == W_MORTAR, "mortar's byte is weaponData mortar");
    CHECK(DecodeDeathMsgWeapon(DM_SCOPED_FG42, W_FG42) == W_SCOPED_FG42, "scoped_fg42 decodes");
    CHECK(DecodeDeathMsgWeapon(DM_FCARBINE, W_M1CARBINE) == W_FCARBINE, "fcarbine decodes");
    CHECK(DecodeDeathMsgWeapon(DM_BAYONET, W_KAR) == W_BAYONET, "bayonet is not brit_knife");
    CHECK(DecodeDeathMsgWeapon(DM_SCOPED_ENFIELD, W_ENFIELD) == W_SCOPED_ENFIELD,
        "scoped_enfield is not garandbutt");
    CHECK(DecodeDeathMsgWeapon(DM_MILLS_BOMB, W_GRENADE) == W_MILLS_BOMB,
        "mills_bomb is not enf_bayonet");
    CHECK(DecodeDeathMsgWeapon(DM_BRIT_KNIFE, W_AMERKNIFE) == W_BRIT_KNIFE,
        "brit_knife is not mortar");
    CHECK(DecodeDeathMsgWeapon(DM_ENF_BAYONET, W_ENFIELD) == W_ENF_BAYONET, "enf_bayonet decodes");
    CHECK(DecodeDeathMsgWeapon(DM_BUTT, W_GARAND) == W_GARANDBUTT, "butt with a garand");
    CHECK(DecodeDeathMsgWeapon(DM_BUTT, W_GARANDBUTT) == W_GARANDBUTT, "butt with garandbutt");
    CHECK(DecodeDeathMsgWeapon(DM_BUTT, W_K43) == W_K43BUTT, "butt with a k43");
    CHECK(DecodeDeathMsgWeapon(DM_BUTT, W_K43BUTT) == W_K43BUTT, "butt with k43butt");
    CHECK(DecodeDeathMsgWeapon(DM_BUTT, 0) == W_GARANDBUTT, "butt with no killer weapon");
    CHECK(DecodeDeathMsgWeapon(33) == 0, "33 is never sent");
    CHECK(DecodeDeathMsgWeapon(34) == 0, "34 is never sent");
    CHECK(DecodeDeathMsgWeapon(41) == 0, "41 is never sent");
    CHECK(DecodeDeathMsgWeapon(44) == 0, "past the variants is unresolved");
    CHECK(DecodeDeathMsgWeapon(0) == 0, "id 0 stays the unresolved slot");
    {
        int bayonet = DM_BAYONET;
        CHECK(KTPKillHold::deathMsgWeapon(&bayonet, W_BAYONET, W_KAR) == 0,
            "a translated index outside the table is unresolved");
    }
    CHECK(DecodeDeathMsgWeapon(255) == 0, "an out-of-table byte is unresolved");
    CHECK(DecodeDeathMsgWeapon(-1) == 0, "a negative value is unresolved");
    CHECK(KTPKillHold::deathMsgWeapon(0, kStockWeapons, 0) == 0, "no parameter is unresolved");

    // ---------------- agreement is unchanged ----------------
    EngineNamesTheKill("kar held, kar logged", W_KAR, W_KAR, W_KAR, 2);

    // ---------------- the engine's name is not always usable ----------------
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        DeathMsg(7, 5, W_KAR);
        CHECK(nReports == 1, "a different killer still releases the held kill");
        CHECK(nReports == 1 && reports[0].weapon == W_MP44,
            "a name for a different killer is not this killer's weapon");
        CHECK(nReports == 1 && reports[0].attacker == 11,
            "the hook's attacker stands; DeathMsg only supplies a weapon");
    }
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        DeathMsg(11, 5, 0);
        CHECK(nReports == 1 && reports[0].weapon == W_MP44,
            "an unresolved logname (index 0) keeps the held read");
    }
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 1, 10.0f);
        DeathMsg(11, 5, W_KAR);
        CHECK(nReports == 1 && reports[0].TA == 1,
            "the hook's teamkill flag survives; DeathMsg carries none");
    }

    // ---------------- DeathMsg never comes ----------------
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        Think(5, 10.0f);
        Think(5, 10.0f + kWindow * 0.5f);
        CHECK(nReports == 0, "held through the window, not reported early");
        Think(5, 10.0f + kWindow * 1.5f);
        CHECK(nReports == 1 && reports[0].weapon == W_MP44,
            "reported with the held read once the window closes");
        DeathMsg(11, 5, W_KAR);
        CHECK(nReports == 1, "a DeathMsg after expiry finds nothing to release");
    }
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        Think(5, 10.001f, true);
        CHECK(nReports == 1, "a forced flush (disconnect, stats reset) reports at once");
    }

    // ---------------- a clock restart drops, never credits ----------------
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 900.0f);
        Think(5, 1.5f);
        CHECK(nReports == 0, "a kill stamped after now predates a map change and is dropped");
        CHECK(!hold.holding(5), "and the slot is clear afterwards");
        Think(5, 1.5f, true);
        CHECK(nReports == 0, "a forced flush does not resurrect it");
    }

    // ---------------- one slot per victim ----------------
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        DamageDeath(6, 7, W_SCOPEDKAR, 0, 0, 10.0f);
        DeathMsg(7, 6, W_KAR);
        CHECK(nReports == 1 && reports[0].victim == 6 && reports[0].weapon == W_KAR,
            "one victim's DeathMsg releases only that victim");
        CHECK(hold.holding(5), "the other victim is still held");
        DeathMsg(11, 5, W_KAR);
        CHECK(nReports == 2 && reports[1].victim == 5 && reports[1].weapon == W_KAR,
            "and is released by its own DeathMsg");
    }
    {
        Fresh();
        DamageDeath(5, 11, W_MP44, 0, 0, 10.0f);
        DamageDeath(5, 12, W_KAR, 0, 0, 20.0f);
        CHECK(nReports == 1 && reports[0].attacker == 11,
            "a second hold on a slot reports the first rather than overwriting it");
    }
    {
        Fresh();
        hold.hold(0, 11, W_MP44, 0, 0, 10.0f);
        hold.hold(KTPKillHold::kSlots, 11, W_MP44, 0, 0, 10.0f);
        CHECK(!hold.holding(0) && !hold.holding(KTPKillHold::kSlots),
            "out-of-range victims hold nothing");
        KTPHeldKill k;
        CHECK(!hold.resolve(3, 11, W_KAR, k), "nothing held means nothing resolved");
    }

    if (fails)
    {
        printf("%d check(s) failed\n", fails);
        return 1;
    }
    printf("all kill-hold checks passed\n");
    return 0;
}
