// KTP: per-shot aim geometry, captured inside the lag-compensation window.
//
// SENSOR, NOT DETECTOR. It reports the geometry of a shot and applies no threshold,
// computes no ratio, and reaches no conclusion. This repo is public; a threshold here
// would be a published evasion recipe. Judgement lives in the private consumer.
//
// WHY THE CAPTURE POINT IS FORCED. The bullet trace runs inside SV_SetupMove /
// SV_RestoreMove, so enemy origins are only the positions the shooter actually saw
// while lag compensation was applied. `dod_client_weapon_fire` fires OUTSIDE that
// window, reached from the CurWeapon clip-decrement path -- by then the world has been
// restored and the geometry is gone. So the trace captures and the forward only reads.
//
// WHAT SHIPS, AND WHY NOTHING IS REDUCED. Range and target angular velocity travel
// with every sample rather than being folded into any summary: the consumer needs the
// covariates, not a scalar, and reducing them in this layer would bake a judgement
// into a public file.
//
// THE PAIRING GUARD, AND WHY IT IS NOT A GAMETIME COMPARE. The one unforgivable
// failure is a shot whose trace never reached the capture silently inheriting the
// previous shot's numbers -- fabricated evidence attributed to a real person. An
// earlier cut of this struct guarded with gpGlobals->time equality, which fails in
// BOTH directions:
//
//   - It rejects every real shot. During a usercmd the engine sets gpGlobals->time to
//     the client's svtimebase (rehlds sv_user.cpp: SV_PlayerRunPreThink_internal, and
//     again before PostThink), and it advances per command. The fire trace runs in
//     PostThink of cmd N; the CurWeapon message that dispatches the forward is sent
//     from the game's UpdateClientData in HLSDK-lineage DLLs -- the PreThink of cmd
//     N+1. Trace time and read time are one usercmd apart, never equal.
//   - Widening it to a tolerance re-admits aliasing: any stale stash inside the
//     window becomes readable by a shot that missed.
//
// The guard here is a per-player usercmd ordinal instead. DODX's PreThink hook body
// runs AFTER the game's PreThink (it calls the chain first), so for one player the
// order per cmd is: game PreThink (forward dispatch + native read happen here) ->
// hook body (cmdSeq++) -> player Think, pmove and touch handlers -> PostThink (fire
// trace stamps geomSeq = cmdSeq). A read
// therefore sees cmdSeq still equal to the fire cmd's stamp, exactly, whether the
// game DLL sends CurWeapon from the next cmd's PreThink (HLSDK), from the same
// PostThink after firing, or from the send phase before the player's next cmd. The
// counter is per-player on purpose: other players' cmds must not advance it between
// a shooter's trace and his read.
//
// On top of the ordinal: the read is DESTRUCTIVE (a stash reports at most one shot),
// capture is first-wins within a cmd (a later same-cmd trace cannot replace the
// bullet's), and the reader must present the forward's weapon id, which has to match
// the weapon the shooter held at trace time. Every guard failure returns "no
// geometry", never a substitute value.
//
// WHAT THE GUARD DOES NOT EXCLUDE, stated rather than implied: a player-hitting
// TraceLine issued by the game DLL with the SHOOTER as ignore-entity inside his own
// cmd window -- in a cmd where his bullet hit nobody it fills the gap, and between
// the hook body and PostThink (player Think / touch handlers) it can DISPLACE the
// bullet's own capture. dod.so is closed source, so such traces cannot be enumerated
// from here; vanilla HLSDK has none on these paths. See the capture site in
// moduleconfig.cpp for the full residual list.
#ifndef KTP_SHOT_GEOM_H
#define KTP_SHOT_GEOM_H

#include <math.h>

struct KTPShotGeom
{
	// This player's usercmd ordinal. Bumped once per cmd by the PreThink hook body;
	// never reset mid-connection, so a stale stamp can only fall behind, never
	// re-match (wrap needs 2^32 cmds on one connection, and reset() zeroes cmdSeq
	// and geomSeq together, so no reset path can re-match either). 0 means no cmd
	// has run yet, and capture refuses it.
	unsigned int cmdSeq;

	// The stash: one attack trace's geometry. geomSeq is the cmd it was captured
	// in; 0 means empty or already consumed, which is how "no geometry for this
	// shot" and "geometry for this shot" stay impossible to confuse.
	unsigned int geomSeq;
	int geomWeapon;     // shooter's in-hand weapon id at trace time (CPlayer::current)
	int errUdeg;        // angle between the traced ray and the line to target centre, micro-deg
	int rangeUnits;     // trace start to target centre, world units
	int tgtAngVelMdps;  // target bearing rate across the shooter's view, milli-deg/s; -1 = no prior sighting
	int sightGapMs;     // time the bearing rate is averaged over, ms; -1 when tgtAngVelMdps is -1
	int hitgroup;       // free: ReHLDS already traces real studio hitboxes
	// Trace start's distance from the shooter's view origin, world units. Meant to
	// mark a penetration continuation (which would start at the wall exit), but it
	// is 0 on every sample the fleet has stored: no trace starting anywhere but the
	// eye has ever reached the capture. It cannot split penetration shots out.
	int startOffUnits;

	// The target's own state at trace time, in a SEPARATE one-shot stash from the
	// geometry above. Two stashes, not one widened payload, because
	// dodx_get_shot_geom's read is destructive and has exactly one consumer
	// (KTPMatchHandler, feeding ktp_ac_weapon_fires). A second consumer sharing
	// that stash would silently starve whichever one read second; widening its
	// out[] array instead would overflow the caller's fixed geom[6]. An
	// independent seq/consume pair leaves that contract byte-identical.
	//
	// WHY THIS EXISTS. A trace that hit a real studio hitbox but produced no
	// damage row has three candidate explanations that only the target's own
	// state can separate: it was already dead (another shot resolved first in the
	// same instant), it was a teammate (friendly fire the game DLL zeroed before
	// the damage hook), or neither -- which is the only one that means damage is
	// genuinely going missing. Inferring that after the fact from two
	// independently-ingested tables cannot distinguish them; reading v.health /
	// v.deadflag / v.team here, at the instant the trace resolved, can.
	unsigned int tgtSeq;   // cmd this target sample belongs to; 0 = empty/consumed
	int tgtEntIndex;       // ENTINDEX of the player the trace hit
	int tgtHealth;         // v.health at trace time; <=0 with deadflag clear is a same-tick kill
	int tgtDead;           // 1 when v.deadflag != DEAD_NO at trace time
	int tgtTeam;           // v.team at trace time; compare against the shooter's
	int tgtShooterTeam;    // shipped alongside so the consumer needs no roster join

	// The shooter's measured ping and loss at trace time. The one field that can
	// separate a network-caused miss from a server-side one, and it has to be read
	// HERE: by the time any consumer runs, the shooter's ping has moved, and a
	// session-average ping (which is all hlstats_Events_StatsmeLatency keeps)
	// cannot say what it was for one shot.
	int tgtPing;
	int tgtLoss;

	// How many player-hitting traces this shooter's cmd produced, and whether the
	// captured one was the first.
	//
	// WHY THIS IS NOT OPTIONAL. The stash is first-wins within a cmd, and the
	// header above admits what that cannot exclude: a shooter-owned player-hitting
	// trace that is NOT the bullet -- fired from player Think or a touch handler
	// between the PreThink hook body and PostThink -- reaches the capture first and
	// DISPLACES the bullet's own. Such a sample reports a hitgroup, applies no
	// damage, and leaves the target's health untouched, which is exactly the
	// signature of the case we are trying to count as "damage went missing".
	//
	// Without this counter the two are indistinguishable and every ratio built on
	// "confirmed hit" is uninterpretable. With it, a consumer can ask whether the
	// unexplained samples are the ones from cmds that fired more than one
	// player-hitting trace -- measured, not assumed. Measured on a bot match
	// 2026-09-12: 41.7% of confirmed live-enemy hits had no damage row and 100% of
	// those left health flat, which both hypotheses predict equally.
	//
	// The count is NOT stamped at capture time: under first-wins the captured
	// sample is always the cmd's first, so a "was I first" flag would be
	// tautologically 1 and measure nothing. It is accumulated across the whole cmd
	// and read afterwards -- the read runs in the next cmd's PreThink, before the
	// hook body advances cmdSeq, so the counter is still the capture cmd's when a
	// consumer asks. traceSeq keys it to that cmd so a stale count can never be
	// reported against a newer sample.
	unsigned int traceSeq; // cmd traceCount belongs to
	int traceCount;        // player-hitting traces this shooter produced that cmd

	// Mechanics of the trace itself, and the victim's capacity to be damaged at
	// all. Both answer "was this a hit that COULD have applied damage" without
	// inferring it from whether damage later appeared.
	//
	// traceFrac is flFraction x10000: how far along the ray the trace stopped.
	// traceFlags is a bitfield rather than four columns because the wire line is
	// already near its budget and these are all booleans:
	//   bit0 fStartSolid -- the trace STARTED inside solid geometry. A known
	//        GoldSrc failure mode that silently eats hits, and nothing in this
	//        stack has ever recorded it.
	//   bit1 fAllSolid   -- the whole trace was in solid.
	//   bit2 target was SOLID_NOT at trace time.
	//   bit3 target had takedamage == DAMAGE_NO at trace time -- an invulnerable
	//        or not-yet-damageable victim (spawn protection, warmup) explains a
	//        hit with no damage outright, and is invisible after the fact.
	int traceFrac;
	int traceFlags;

	// allTraceCount counts EVERY trace this shooter owned in the cmd, not just
	// the player-hitting ones traceCount sees. The difference is the whole point:
	// a wall-hitting trace never reaches the capture, so traceCount cannot see
	// the initial trace of a penetration chain, only its continuation.
	//
	// WHY IT MATTERS. fStartSolid on its own is ambiguous. DoD penetrates walls
	// by re-tracing from the wall, so a continuation trace legitimately starts
	// inside solid and legitimately applies no damage when the bullet fails to
	// exit -- benign, and indistinguishable from the shooter's own eye being
	// stuck in geometry, which is not. What separates them is that a continuation
	// implies the cmd carried an earlier trace this counter can see. startOffUnits
	// was meant as a second signal but reads 0 on every stored sample (see it above).
	unsigned int allTraceSeq;
	int allTraceCount;

	// Distance from the shooter's view origin to where the captured trace
	// STARTED; same value as startOffUnits, and 0 in practice for the same reason.
	// Does not identify a penetration continuation.
	int tgtStartOff;

	// The shooter's own command stream, sampled where the engine establishes the
	// time base for a packet's worth of usercmds. This is the client-side half of
	// the picture and nothing else in the stack records it per shot.
	//
	// netLerpMsec is the client's ex_interp in ms -- how far into the past it is
	// rendering. A client interpolating further back aims at an older world than
	// the one lag compensation rewinds to, which is exactly the mismatch a
	// registration complaint describes.
	//
	// netDropped is how many commands the engine never received for this client.
	// Above MAX_DROPPED_CMDS the engine REPLAYS lastcmd to fill the gap
	// (sv_user.cpp:1798-1813) -- fabricated input that nothing counts today, and
	// a shot resolved against a fabricated command is not a shot the player
	// actually took at that moment.
	//
	// Bots never carry any of this: they have no packets, so these stay 0 and
	// the whole dimension is unexercisable in a bot lane by construction.
	unsigned int netSeq;   // cmd ordinal these were sampled against, once claimed
	// Set by the packet hook, cleared by the next PreThink that claims the sample.
	// The packet hook cannot compute netSeq itself: with dropped commands the
	// engine replays lastcmd first and each replay bumps cmdSeq, so any prediction
	// lands on a replayed cmd instead of the real one.
	int netPending;
	int netLerpMsec;
	int netDropped;
	int netBackup;
	int netCmds;

	// The SHOOTER's own stance and movement at trace time -- not the target's,
	// and not redundant with `prone` on the wire (that already comes from
	// dod_get_pronestate at the Pawn layer). These answer a different
	// question: was this shooter in a state DoD's own accuracy model
	// penalizes, at the exact instant the trace fired.
	//
	// WHY. errUdeg already reports the resolved miss angle, but not WHY it
	// was wide. DoD applies real accuracy penalties for movement and stance
	// that the traced ray already reflects, so a shooter moving fast, mid-
	// air, or hip-firing a bipod weapon explains a wide miss without any
	// pipeline defect -- while the same wide miss from a stationary, prone,
	// deployed shooter does not. Bucketing the still-open MP40 low-vs-high
	// trace_frac split (bot lane: 50% vs 100% registration, n=37) by these
	// fields is the first thing worth trying once real match data exists.
	//
	// Same stash, same lifecycle as the target group above: sampled once at
	// trace resolve, from pPlayer's own edict, which by construction is
	// exactly this shot's shooter.
	//
	// shooterFlags packs three booleans (same reasoning as traceFlags: the
	// wire line is close to its budget and these are all one bit each):
	//   bit0 FL_ONGROUND at trace time.
	//   bit1 FL_DUCKING at trace time.
	//   bit2 IN_ATTACK2 held at trace time. A raw button read, NOT a
	//        confirmed deploy/scope-state proxy: DoD's bipod and scope
	//        deploy are widely believed to be TOGGLES (press once, then
	//        fire on +attack1), which would read this bit as 0 on
	//        essentially every shot regardless of deploy state. dod.so is
	//        closed source and this stack cannot confirm either way from
	//        here -- treat this as exactly what it measures until real
	//        data says otherwise, not as evidence about deploy state.
	int shooterFlags;
	// v.punchangle at trace time, centidegrees (x100, matching traceFrac's
	// style of a fixed-point int rather than a float on the wire). Recoil
	// that has not settled between shots pushes the NEXT shot's aim off by
	// exactly this much, and nothing else in this stack has ever recorded
	// it. Pitch and yaw only -- roll is not meaningful for aim in this
	// engine's weapon-fire path.
	int shooterPunchPitch;
	int shooterPunchYaw;
	// Speed magnitude of v.velocity, world units/sec. Not a vector: the
	// consumer wants "was this shooter moving fast", not the direction,
	// and a direction would cost two more fields on an already-tight wire
	// for a question this doesn't answer.
	int shooterSpeedUnits;
	// v.fuser4 -- DoD's stamina gauge, exhaustion penalizes accuracy the
	// same way movement does. Raw int, unscaled. dodfun's moduleconfig.cpp
	// clamps this to a default 0-100 (staminaMin/Max) ONLY when a plugin has
	// called its stamina-limit native to opt in (staminaSet) -- this stack
	// never does, so the real live range here is whatever DoD's own internal
	// stamina logic produces, believed but not confirmed to be 0-100. Ships
	// unscaled rather than assuming that belief is exactly right.
	int shooterStamina;

	// Previous captured sighting of THIS target, for the bearing rate above.
	// Per-target, not global: a shooter switching between two enemies would
	// otherwise read the angle between two different people as one target's
	// movement. prevTime is double so the subtraction does not add its own ulp
	// error on top of the float quantisation gpGlobals->time already arrives with.
	int    prevTarget;
	double prevTime;
	float  prevDir[3];

	// The hitgroup the target stash's trace resolved on, stamped with the target
	// group; -1 outside 0-99 so the wire bound is provable without inventing one.
	int tgtHitgroup;

	// How far the shooter's rewind had moved the target from where it really was
	// (engine ktp_rewind_shift_v1), stamped with the target group: the victim's
	// "shot behind the wall", in units. -1 on an engine without the API or for a
	// trace outside the shooter's rewind window; clamped 0-9999 like the ms fields.
	int tgtShiftUnits;

	// The rewind lag compensation set up for this cmd's packet, from the engine's
	// ktp_rewind_v1 record. Stamped for EVERY cmd, not only player-hitting traces,
	// because a miss has a rewind too. Its own seq/consume pair: a miss has no
	// target state, so it cannot ride tgtSeq. Read at fire time it is still the
	// fire cmd's, by the same ordering the other stashes rely on; read later it
	// would be the next packet's.
	unsigned int rwSeq;    // cmd this record belongs to; 0 = none/consumed
	int rwFlags;           // ktp_rewind flag bits, 7 of them
	int rwDepthMs;         // 0-9999
	int rwWantMs;          // 0-9999
	// realtime - oldrealtime of the server frame that ran this packet (engine
	// ktp_rewind_frame_v1), 0-999999 us; -1 on an engine without that API.
	int rwFrameGapUs;

	// THE RAY OF THE CMD'S FIRST SHOOTER-OWNED TRACE, stashed RAW.
	//
	// WHAT IT IS FOR. Everything above needs a target: the geometry stash is
	// stamped only from inside the player-hit filter, so a cmd whose trace resolved
	// against the world leaves no ray, no angle and no endpoint behind.
	// allTraceCount survives that cmd (readAllTraces), but a count is not a shot --
	// the counterfactual question is where the ray went, and nothing in this stack
	// has ever kept it for a shot that hit nobody.
	//
	// WHY IT SITS IN THE SHOOTER-ONLY BRANCH. That branch runs ahead of the
	// player-hit filter and already has v1, v2 and ptr in hand; the filter below it
	// is what discards them.
	//
	// FIRST-WINS, AND WHAT THAT COSTS. The branch runs per TRACE, not at shot rate,
	// so the common path has to stay one compare, and first-wins makes it exactly
	// that once the cmd is stamped. The cost is stated rather than hidden: by the
	// ordering in this file's header the bullet's trace runs in PostThink, and a
	// shooter-owned trace from player Think or a touch handler runs BEFORE it -- so
	// the sample is the cmd's FIRST shooter-owned trace, which is not provably the
	// bullet's. readAllTraces is the control: a cmd whose count is 1 produced only
	// this trace, and a count above 1 says the sample is one of several. Last-wins
	// would answer that by writing nine floats on every trace of every cmd, which is
	// the per-trace cost this branch exists to avoid.
	//
	// NOTHING HERE IS DERIVED, DELIBERATELY. No sqrt, no acos, no engine call: all
	// of those run at shot rate elsewhere in this file and would run at trace rate
	// here. The coordinates are copied verbatim from the TraceLine arguments, in
	// engine world units, on no clock at all -- the pairing key is cmdSeq like every
	// sibling stash, and there is no time field.
	//
	// missFrac IS NOT traceFrac. Same unit (flFraction x10000) and a different
	// sample: traceFrac is the player-hitting trace the geometry stash captured,
	// missFrac is the cmd's first shooter-owned trace. On a cmd that produced both
	// they can disagree, and reading one as the other would re-express a measurement
	// under a name that already means something else.
	unsigned int missSeq;    // cmd this ray belongs to; 0 = none/consumed
	float missStart[3];      // v1 verbatim: where the trace started
	float missEnd[3];        // v2 verbatim: where it was AIMED, not where it stopped
	float missImpact[3];     // ptr->vecEndPos verbatim: where it stopped
	int missFrac;            // ptr->flFraction x10000, clamped at the stamp
	int missWeapon;          // CPlayer::current at trace time -- DATA, not a key
	int missHitEnt;          // ENTINDEX of ptr->pHit; 0 is worldspawn, -1 is no edict
	// Its OWN bit layout. The positions deliberately do NOT mirror traceFlags:
	// that field's bits 2 and 3 read the HIT ENTITY's solid and takedamage fields,
	// which on a trace that resolved against the world describe worldspawn, so
	// reusing those positions would leave two bits that look like data and measure
	// nothing.
	//   bit0 0x1 fStartSolid -- the trace STARTED inside solid geometry.
	//   bit1 0x2 fAllSolid   -- the whole trace was in solid.
	//   bit2 0x4 flFraction >= 1 -- the ray ran its full length and stopped on
	//        nothing, which is the only case where missImpact equals missEnd by
	//        construction rather than by coincidence.
	//   bit3 0x8 ptr->pHit carried FL_CLIENT|FL_FAKECLIENT -- this trace DID hit a
	//        player, so the cmd's first trace was not a miss at all. Read off the
	//        edict at trace time, not inferred from missHitEnt's slot range, which
	//        would need a maxClients the sample does not carry.
	// Bits 4-7 are free.
	int missFlags;

	// First-wins within the cmd, and refuses a cmd that has not started. Takes the
	// trace verbatim: the caller passes what TraceLine was given, and the only
	// arithmetic is the fraction's fixed-point clamp, which is one multiply.
	//
	// hitEnt and hitIsPlayer are passed in rather than read from a TraceResult here
	// because resolving an edict to an index needs the module's own ENTINDEX_SAFE,
	// which this header deliberately does not depend on.
	void stampMiss(const float *v1, const float *v2, const float *impact,
	               float frac, bool startSolid, bool allSolid,
	               int hitEnt, bool hitIsPlayer, int weapon)
	{
		if (cmdSeq == 0 || missSeq == cmdSeq)
			return;

		missSeq = cmdSeq;
		missStart[0] = v1[0]; missStart[1] = v1[1]; missStart[2] = v1[2];
		missEnd[0]   = v2[0]; missEnd[1]   = v2[1]; missEnd[2]   = v2[2];
		missImpact[0] = impact[0]; missImpact[1] = impact[1]; missImpact[2] = impact[2];

		// Clamped at the stamp, not at the read: the read is a pure projection of
		// what is stored, so a value the wire cannot carry must never be stored.
		float f = frac;
		if (!(f > 0.0f)) f = 0.0f;      // also catches NaN
		if (f > 1.0f)    f = 1.0f;
		missFrac = (int)(f * 10000.0f + 0.5f);

		int flags = 0;
		if (startSolid)  flags |= 0x1;
		if (allSolid)    flags |= 0x2;
		if (frac >= 1.0f) flags |= 0x4;
		if (hitIsPlayer) flags |= 0x8;
		missFlags = flags;

		missWeapon = weapon;
		missHitEnt = hitEnt;
	}

	// have == false (bot, engine without the API, record not this slot's) leaves
	// no record for the cmd, never the previous cmd's.
	// frameGapUs < 0 is "no frame gap" (an engine with the record but not the gap API).
	void stampRewind(bool have, unsigned int flags, float depthMs, float wantMs, float frameGapUs)
	{
		if (!have || cmdSeq == 0)
		{
			rwSeq = 0;
			return;
		}
		rwSeq = cmdSeq;
		rwFlags = (int)(flags & 0x7fu);
		rwDepthMs = clampMs(depthMs);
		rwWantMs = clampMs(wantMs);
		rwFrameGapUs = (frameGapUs < 0.0f) ? -1 : clampUs(frameGapUs);
	}

	// Keyed on the CMD, not on the target stash. A shot that hit nobody stamps no
	// tgtSeq, so every target native refuses before reading and the count this
	// cmd already collected is discarded -- as a well-formed 0, indistinguishable
	// from one trace with nothing to report.
	//
	// allTraceSeq == 0 is checked explicitly: cmdSeq is 0 before the first cmd,
	// and 0 == 0 would report the uninitialised counter as this cmd's.
	//
	// Not destructive. The counter is still accumulating inside the cmd, so
	// clearing it would restart the count at the next trace, and the target
	// natives read the same field without consuming it.
	bool readAllTraces(int &out) const
	{
		if (allTraceSeq == 0 || allTraceSeq != cmdSeq)
			return false;
		out = allTraceCount;
		return true;
	}

	// Destructive, cmd-paired: true only for the calling cmd's own record.
	bool readRewind(int out[4])
	{
		if (rwSeq == 0 || rwSeq != cmdSeq)
		{
			rwSeq = 0;
			return false;
		}
		out[0] = rwFlags;
		out[1] = rwDepthMs;
		out[2] = rwWantMs;
		out[3] = rwFrameGapUs;
		rwSeq = 0;
		return true;
	}

	// Destructive and cmd-paired, like readRewind and unlike readAllTraces: the ray
	// is first-wins, so it is not still changing inside the cmd and a stash reports
	// at most one shot. missSeq == 0 is checked explicitly for the same reason
	// readRewind checks rwSeq -- cmdSeq is 0 before the first cmd, and 0 == 0 would
	// report an uninitialised stash as this cmd's.
	//
	// Projection only: nothing here recomputes, so what a consumer reads is what the
	// trace handed the stamp.
	bool readMiss(int ints[4], float start[3], float end[3], float impact[3])
	{
		if (missSeq == 0 || missSeq != cmdSeq)
		{
			missSeq = 0;
			return false;
		}
		ints[0] = missFrac;
		ints[1] = missFlags;
		ints[2] = missHitEnt;
		ints[3] = missWeapon;
		for (int i = 0; i < 3; i++)
		{
			start[i]  = missStart[i];
			end[i]    = missEnd[i];
			impact[i] = missImpact[i];
		}
		missSeq = 0;
		return true;
	}

	static int clampHitgroup(int hitgroup)
	{
		return (hitgroup >= 0 && hitgroup <= 99) ? hitgroup : -1;
	}

	// The real maximum is about 1.6 s (the 1.5 s cap plus 0.1 s of interp); the
	// clamp is what makes the 4-digit wire bound provable rather than assumed.
	static int clampMs(float ms)
	{
		if (!(ms > 0.0f)) return 0;
		if (ms >= 9999.0f) return 9999;
		return (int)(ms + 0.5f);
	}

	// A second of frame gap is a hitch, not a frame; the clamp keeps the wire bound at 6 digits.
	static int clampUs(float us)
	{
		if (!(us > 0.0f)) return 0;
		if (us >= 999999.0f) return 999999;
		return (int)(us + 0.5f);
	}

	void reset()
	{
		cmdSeq = 0;
		geomSeq = 0;
		geomWeapon = 0;
		errUdeg = rangeUnits = hitgroup = 0;
		startOffUnits = 0;
		tgtAngVelMdps = sightGapMs = -1;
		prevTarget = 0;
		prevTime = 0.0;
		prevDir[0] = prevDir[1] = prevDir[2] = 0.0f;
		rwSeq = 0;
		rwFlags = rwDepthMs = rwWantMs = rwFrameGapUs = -1;
		// Cleared here and NOT in resetTarget(): the ray is target-independent by
		// construction, so a target stash being reset must not take with it the one
		// record a shot with no target has. cmdSeq is what keeps a stale ray
		// unreadable, and it only grows.
		missSeq = 0;
		missFrac = missFlags = 0;
		missWeapon = 0;
		missHitEnt = -1;
		for (int i = 0; i < 3; i++)
			missStart[i] = missEnd[i] = missImpact[i] = 0.0f;
		resetTarget();
	}

	void resetTarget()
	{
		tgtSeq = 0;
		tgtEntIndex = 0;
		tgtHealth = 0;
		tgtDead = 0;
		tgtTeam = 0;
		tgtShooterTeam = 0;
		tgtPing = 0;
		tgtLoss = 0;
		traceSeq = 0;
		traceCount = 0;
		traceFrac = 0;
		traceFlags = 0;
		allTraceSeq = 0;
		allTraceCount = 0;
		tgtStartOff = 0;
		netSeq = 0;
		netPending = 0;
		netLerpMsec = -1;
		netDropped = -1;
		netBackup = -1;
		netCmds = -1;
		shooterFlags = 0;
		shooterPunchPitch = 0;
		shooterPunchYaw = 0;
		shooterSpeedUnits = 0;
		shooterStamina = 0;
		tgtHitgroup = -1;
		tgtShiftUnits = -1;
	}

	void consume()
	{
		geomSeq = 0;
	}

	void consumeTarget()
	{
		tgtSeq = 0;
	}
};

namespace ktpshot
{
	inline float dot3(const float *a, const float *b)
	{
		return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
	}

	// Returns the length, 0.0f for a degenerate vector rather than normalising to
	// garbage. Zero length means the two points coincide, which is not a shot with
	// an angle -- and the caller wants the length anyway (range).
	inline float normalize3(const float *v, float *out)
	{
		float len = sqrtf(dot3(v, v));
		if (len < 1e-6f) return 0.0f;
		out[0] = v[0]/len; out[1] = v[1]/len; out[2] = v[2]/len;
		return len;
	}

	// Angle between two unit vectors, in micro-degrees.
	//
	// acosf, not the cheaper small-angle approximation. The approximation is excellent
	// near zero and wrong exactly where a human's error lives, and this runs at shot
	// rate, not usercmd rate -- the per-usercmd budget that forbids trigonometry does
	// not apply at 1/1500th the frequency.
	inline int angleUdeg(const float *a, const float *b)
	{
		float c = dot3(a, b);
		// Clamp: rounding can push a legitimate dot product outside [-1,1] and acosf
		// would return NaN, which becomes a meaningless int and reads as a measurement.
		if (c > 1.0f) c = 1.0f;
		else if (c < -1.0f) c = -1.0f;
		double deg = acos((double)c) * (180.0 / 3.14159265358979323846);
		double u = deg * 1e6;
		if (u < 0.0) u = 0.0;
		if (u > 2147483000.0) u = 2147483000.0;  // int32 headroom, not a threshold
		return (int)u;
	}
}

#endif // KTP_SHOT_GEOM_H
