// KTP Stats Capture -- extra per-match stats logged for KTPHLStatsX.
//
// Scope today: assists, durable private life boundaries, cap breaks,
// assist/break positions, frag context
// (prone/scope/ammo/headshot at kill), the per-hit damage ledger, static
// flag positions, flag-ownership changes, factual objective-attempt and
// grenade-entity lifecycles, break context
// (contester count/time remaining/capout),
// last-flag-defense (kill-position-based, not break-queue-based), a
// periodic roster-position broadcast for positional/"holding" stats, and
// voice-menu commands and hand signals as generic player actions.
//
// Cap-break attribution reads bounding boxes through dodx natives, NOT fakemeta:
// `fakemeta.inc` carries `#pragma reqlib fakemeta`, and this fleet's modules.ini
// lists only amxxcurl/reapi/dodx -- a plugin including it does not LOAD.
// reapi is in that list, and is used for one thing: reading weapon entities.
//
// SELF-CONTAINED BY DESIGN. Everything below declares its own state and reads
// nothing from stats_logging.sma's globals -- deliberately unlike
// ktp_matchhandler_discord.inc, whose header notes it depends on its parent's.
// Keeping that boundary clean is what makes a later lift into a standalone
// plugin a file move instead of an untangling job.
//
// Frame safety: client_damage and client_death run inside SV_RunCmd postthink,
// where synchronous log I/O stalls the whole frame (26-122ms measured on this
// stack). Everything here buffers and flushes from a task with its OWN buffer,
// so a burst of capture traffic can never force a mid-frame flush of the stock
// plugin's own buffered logging.
//
// The "frag_context" line (below) retired stats_logging.sma's old dedicated
// headshot_kill marker: both used the identical technique -- buffer a marker
// after the kill line, then have the daemon flush and UPDATE the just-inserted
// Frags row by (killerId, victimId, weapon) ORDER BY id DESC LIMIT 1 -- so
// firing it for each non-teamkill frag with headshot as one more property is
// one queued line and one daemon UPDATE per Frags row instead of two.
//
// Most lines intentionally omit a match id. hlstats.pl's recordEvent() injects
// match_id server-side and gates it on its KTP_ROUND_LIVE/FREEZE state. The one
// exception is `life_boundary`: it is a private standalone ledger whose markers
// can sit in this five-second buffer across a context transition, so each line
// carries its own matchid. Freeze-time boundaries are retained rather than
// silently dropped. Their precise live/freeze state is deliberately not stamped:
// MatchHandler's dodx_set_stats_paused() state is private to DODX, and the public
// dodstats_pause cvar is not an authoritative mirror of it.

#if defined _ktp_stats_capture_included
	#endinput
#endif
#define _ktp_stats_capture_included

// Enemy damage a third party must have dealt to a victim, since that victim's
// last spawn, to be credited an assist when they die.
#define KSC_ASSIST_DAMAGE_MIN 50

// A player's HP pool is 0-100; DoD's raw per-hit damage value is the nominal
// weapon value with multipliers applied (headshot, wallbang) and is NOT
// clamped to what a body could actually lose -- a single hit can log 400+.
// Un-capped, that number measures "how strong this weapon+hitzone combo is
// on paper", not "how much this hit mattered", which is the wrong quantity
// for a per-player stat. Same convention CS2 uses. The raw value is still
// captured alongside this -- see ksc_emit_damage -- so nothing is lost, but
// any KTPR-facing consumer should read the capped value, not the raw one.
#define KSC_DAMAGE_CAP 100

// DoD team ids, as reported by get_user_team() and by the CA_* area reads
// (dodx.inc documents m_nCapturingTeam as 1=allies, 2=axis, 0=none).
#define KSC_TEAM_ALLIES 1
#define KSC_TEAM_AXIS   2

#define KSC_MAX_FLAGS       32
#define KSC_ZONE_POLL_SECS  0.5
#define KSC_BREAK_QUEUE_MAX 6   // concurrent pending killers per flag
#define KSC_BREAK_WINDOW    5   // polls a candidate stays live (~2.5s)
#define KSC_ROUND_REBASE_EPSILON 0.01

// Consecutive polls (KSC_ZONE_POLL_SECS apart) the round clock may read
// unavailable before the fail-closed suppression is worth announcing. The
// clock is legitimately unavailable in short bursts around gamerules setup;
// ten seconds of it means a standing condition (mp_timelimit 0 being the
// reachable one -- dodx_get_round_time() documents "no time limit" as -1.0).
#define KSC_ROUND_CLOCK_WARN_POLLS 20

// Roster-position broadcast for positional/"holding" stats (map presence
// beyond a discrete capture event) and, later, ninja-cap detection -- both
// deferred items that need the exact same underlying data (see
// tests/e2e_stats/NEXT_PHASES.md "Ninja-cap detection" in KTPInfrastructure).
//
// Denver 4's four audited 12-mans produced 18,943 rows at the old five-second
// cadence. Two seconds projects to about 47,358 rows across the same matches
// (~4.9 inserts/s/match) while retaining useful buffer headroom. One second is
// deliberately deferred until a soak proves it does not produce drops. The
// alive-and-connected filter below, five-second flush, and 128-entry buffer are
// unchanged; verify the health/drop counters on Lane B before production.
#define KSC_POSITION_BROADCAST_SECS 2.0

// Move census cadence. One row per moving player per window, so this is two
// orders of magnitude below the position stream -- the interval is set by what
// makes a rate readable, not by volume. Thirty seconds matches the aim-geometry
// flush, which keeps the two movement views describing the same spans.
//
// The window bounds the module's counters, which is what keeps every field on
// the wire inside its rendered width -- so a longer interval is not free.
#define KSC_MOVE_FLUSH_SECS 30.0

// Aim-vs-transmission cadence. On the same thirty seconds as the move census and
// the aim-geometry flush, so the three views describe the same spans. Volume sits
// below the census: a row needs the player to have aimed at a live enemy at all,
// where the census charges standing still.
#define KSC_AIM_VIS_FLUSH_SECS 30.0

// Bumped 48 -> 128 for the damage ledger: ~1,100-1,500 hits/match (measured
// on a prior live audit) dwarfs the ~150-400 kills/match that sized this
// buffer before. Client_damage can fire many times per second in a heavy
// fight, all sharing this one buffer with assists/breaks/frag_context, so
// headroom matters more here than line length does. Validate empirically via
// a Lane B run -- watch for `[KTP-STATS] dropped` lines -- rather than trust
// this number; the same rule the line-length budget below already follows.
#define KSC_BUF_MAX_ENTRIES 128
// Sized for the longest line we emit (frag_context). A truncated line does not
// fail loudly; it silently loses trailing clocks.
#define KSC_BUF_LINE_LEN    1024
#define KSC_BUF_FLUSH_SECS  5.0

// Untracked lines have pools of their own, so nothing without a producer sequence can
// take a slot a tracked row needs.
#define KSC_UNTRACKED_BUF_MAX_ENTRIES 128
// Voice commands and hand signals get a fixed share per player, so one player's cannot
// take another's. dod.so plays at most one of each a second; the share is that and spare.
#define KSC_CHATTER_PER_PLAYER 12
#define KSC_CHATTER_BUF_MAX_ENTRIES (MAX_PLAYERS * KSC_CHATTER_PER_PLAYER)
#define KSC_CHATTER_LINE_LEN 192

// Life boundaries are control-plane facts. Keep them out of the high-volume
// damage/frag queue so a hit burst cannot consume their capacity. This queue
// is drained first, reports its own drops, and has a truthful bool enqueue API.
#define KSC_LIFE_BUF_MAX_ENTRIES 64
// 512, not 416. The worst-case life_boundary line -- a 95-char player string,
// a 63-char match id and every numeric field at full signed width -- is 493
// characters WITH round_live and was 476 without it. The old value truncated
// those lines silently, and what copy() drops first is the trailing
// (sequence ...) the daemon places the marker by.
//
// The contract test guarding this measured only as far as (slot ...), so it
// compared 363 characters against the limit and passed while the real line
// overran it. It now builds the whole line.
#define KSC_LIFE_BUF_LINE_LEN    512

// dod_client_weapon_fire's own queue. Measured production rate: ~2,500 shots
// per 12-player match (ktp_ac_weapon_fires, 2026-09-01..09), bursting to
// ~120/s across a fight -- an order of magnitude above what the shared
// KSC_BUF_MAX_ENTRIES buffer is sized for, and a burst here must never evict a
// damage/break/frag_context line. Own buffer, own flush cadence
// (KSC_SHOT_FLUSH_SECS, independent of KSC_BUF_FLUSH_SECS), own drop counter.
// 512 entries covers the measured burst with headroom; raise if
// KTP_CAPTURE_HEALTH's "shot" row ever shows dropped > 0.
//
// Line budget: one full ksc_player_str() token plus map, matchid and the
// position/angles/flags/clocks group dominate it. The growth history that used
// to be listed here is in git and in the CHANGELOG; every figure in it had gone
// stale against a constant two raises further on.
//
// KSC_SHOT_BUF_MAX_ENTRIES stays 512 on purpose. It was sized against the
// documented ~120 shots/s burst against a 1s flush (~4x headroom) and is pinned
// by a contract test; trading measured capacity for wire room would be undoing
// someone else's measurement to avoid paying for my own.
//
// That last measurement only holds because the diagnostic fields are CLAMPED at
// the capture site (see KTPCaptureShotGeom) rather than assumed small. A field
// bounded only by "realistically it is a small number" turns this budget into a
// guess, and the failure mode here is silent truncation of the trailing fields
// -- which are exactly the diagnostic ones. Clamp first, then count.
//
// Widening is not free and the arithmetic is easy to get wrong: a Pawn string is
// one 4-byte CELL per character, so this ring costs ENTRIES * LINE_LEN * 4
// bytes. 640 -> 768 measures +262KB of plugin data size, not the +64KB a
// byte-per-char reading predicts. Measure the worst case against the budget
// before raising it -- an earlier pass raised this on an assumed overflow that
// re-measurement showed was still 29B inside the old budget.
#define KSC_SHOT_BUF_MAX_ENTRIES 512
// Read the worst case from test_shot_wire_line_fits_shot_buffer, never from a
// figure written here: it derives the bound from the live format string using
// each field's PROVABLE bound, so it re-measures when a field moves and a
// number in this comment does not. Every figure this block used to carry had
// rotted, and one of them (936, with "34 free") was quoted to a collaborator as
// headroom when it came from a projection that was OVER the ceiling.
//
// TWO ceilings bind, and this one is the lower: ksc_shot_buffer() copies at
// LINE_LEN - 1, so a longer line is silently truncated here; separately,
// log_message() reaches ReHLDS's Log_Printf, a hardcoded 1024-byte buffer that
// always prepends a ~25-byte timestamp, which the test pins at 970. So raising
// this constant past ~965 buys nothing real, and the headroom between the live
// worst case and LINE_LEN - 1 is the only budget there is.
//
// The zero-spread counterfactual (spread_x / spread_y / spread_class at x10000)
// is the standing claim on that budget -- see infra-shot-attribution -- and it
// does NOT fit at 960: raising this constant is part of landing it, not a
// separate tidy-up. Anything else spending the headroom first should say so:
// frame_gap (stats_logging 1.40.0, up to 21 B) does.
#define KSC_SHOT_BUF_LINE_LEN    960
#define KSC_SHOT_FLUSH_SECS      1.0

// The shot row's sibling, for the one thing that row structurally cannot
// carry: a shot that hit nobody. dodx_get_shot_target4 is stamped from inside
// the player-hit filter, so every diagnostic field on the shot line is a
// sentinel on a miss -- which is the population the counterfactual work needs
// most.
//
// A SECOND MARKER RATHER THAN MORE FIELDS, and that was measured rather than
// preferred: test_shot_wire_line_fits_shot_buffer puts the shot line's worst
// case under fifty characters below the ceiling where ReHLDS's Log_Printf
// truncates it, and the ray alone is three coordinate triples. No version of
// this fits on that line.
//
// Its own ring, for the same reason the shot ring exists at all:
// KSC_SHOT_BUF_MAX_ENTRIES was sized against a measured burst, and a second
// line per actuation would halve that margin without re-measuring it.
//
// Entries match the shot ring because the rate does -- at most one of these
// per actuation -- so the same burst and the same 1s flush bound both.
// ⚠️ A ring costs ENTRIES * LINE_LEN * 4 bytes, one 4-byte cell per
// character, so this is MEGABYTES, not kilobytes -- adding this stream
// measured +1.3 MB of stats_logging data size against the same amxxpc, about a
// third again on top of what the plugin already carries. That is the price of
// the second marker and it is paid at load on all 24. Read the LINE worst case
// from test_shot_miss_wire_line_fits_buffer, never from a figure here.
#define KSC_SHOT_MISS_BUF_MAX_ENTRIES 512
#define KSC_SHOT_MISS_BUF_LINE_LEN    640
#define KSC_SHOT_MISS_FLUSH_SECS      1.0
// Coordinates are clamped to the GoldSrc world bound before they print, so the
// field has a PROVABLE width rather than a plausible one -- the discipline the
// shot line's budget comment demands. A ray past it is not geometry any more.
#define KSC_RAY_COORD_MAX 32768.0

// Allocation-free owner cache for grenade lifecycle identity. This is double
// the existing DODX damage-attribution grenade pool and comfortably above a
// legal match's plausible concurrent grenade count.
#define KSC_GRENADE_CACHE_MAX 64

// Buckets this file reserves for one move-census histogram, and the characters its
// rendered field needs. NOT the module's bucket count -- dodx_get_move_hist reports
// that and bounds its own write by the size it is given.
//
// ⚠️ THIS IS A LINE-BUDGET CONSTANT, not free headroom. Every bucket costs a
// full-width number plus a separator in EACH rendered histogram, so raising it by
// one widens the worst-case marker by that times the number of histograms -- and
// not far past this the line stops fitting KSC_BUF_LINE_LEN, where ksc_buffer
// truncates it. Re-derive the worst case before touching this and raise the buffer
// with it; KTPHLStatsX's selftest asserts the worst-case width against this number,
// so it fails there rather than on the wire.
//
// A module that outgrows it truncates here and is then REJECTED by the daemon rather
// than stored short: the bucket count travels on the wire, so a field carrying fewer
// values than it claims fails the count check. Loud, which is the direction we want.
// Re-derived 2026-10-23 when the line grew air_ms_standing. ⚠️ The ceiling that
// binds is NOT KSC_BUF_LINE_LEN: this line leaves through log_message(), and ReHLDS's
// Log_Printf holds 1,024 bytes INCLUDING its 25-byte timestamp, so 997 characters is
// the most that arrives whole. The 2026-10-20 derivation ("999 fits") measured against
// the wrong ceiling and sat 2 over the real one at worst case. Room was made by
// bounding every wired counter at five digits (KTPMove::WIRE_MAX) and by pinning the
// player string at the engine's own name limit instead of the buffer size; KTPHLStatsX's
// selftest-move-census.pl carries the derivation and the 997 pin and fails first. The
// line is now FULL for practical purposes: the next field needs a second marker.
#define KSC_MOVE_MAX_BUCKETS 6
// Six digits plus a separator per bucket; the last needs no separator, so this is
// one character of slack plus the terminator.
#define KSC_MOVE_FIELD_LEN   (KSC_MOVE_MAX_BUCKETS * 7)

// Increment when the producer/daemon storage contract changes. This is
// emitted in every per-half manifest so mixed fleet deployments are visible
// without reverse-engineering them from which rows happened to arrive.
// ⚠️ NOT bumped for the move census, deliberately. A stream is gated by its
// CAPABILITY bit, not by the schema ordinal -- the daemon authorizes on
// schema >= 23 AND the per-event bit -- and the capability list is a MINIMUM on
// the daemon side, so an extra name in it validates against a receiver that has
// never heard of that stream.
//
// That turns the deploy hazard from fatal into local. A producer ahead of its
// daemon has its whole MANIFEST refused when it announces an unknown schema,
// which takes every other capture stream down with it for that half; announcing
// an unknown capability instead loses only the stream the daemon cannot read.
//
// Bump this only for a change that really alters the storage contract, and
// check what the next ordinal is already promised to before taking it.
#define KSC_SCHEMA_CONTRACT 26
#define KSC_CAPABILITIES "frag_context,damage,position,assist,life,break,flag_state,flag_position,objective_attempt,team_membership,grenade_entity,shot,score,duel,player_state,grenade_throw,position_state,map_revision,sequence,health,move,aim_vis,shot_miss"

enum {
	KSC_EVENT_LIFE = 0,
	KSC_EVENT_DAMAGE,
	KSC_EVENT_POSITION,
	KSC_EVENT_FRAG,
	KSC_EVENT_ASSIST,
	KSC_EVENT_BREAK,
	KSC_EVENT_FLAG_STATE,
	KSC_EVENT_FLAG_POSITION,
	KSC_EVENT_OBJECTIVE_ATTEMPT,
	// Keep membership before grenade_entity: schema-22/23 health finalizes after
	// grenade_entity, so every stream is reconciled before state is cleared.
	KSC_EVENT_TEAM_MEMBERSHIP,
	KSC_EVENT_GRENADE_ENTITY,
	// Own buffer (KSC_SHOT_BUF_*), but health is tracked the same generic way
	// as every other type -- appended last so no existing index shifts.
	KSC_EVENT_SHOT,
	// Expansion wave 2 (ENGINE_STATS_EXPANSION_PLAN_20260909.md §3.2, 3.5,
	// 3.7): three low-volume streams, appended so no existing index shifts.
	KSC_EVENT_SCORE,
	KSC_EVENT_DUEL,
	KSC_EVENT_PLAYER_STATE,
	// Grenade throw (the burst is already the `tracked` lifecycle row).
	KSC_EVENT_GRENADE_THROW,
	// Crouch-input and footstep-emission census, appended so no index shifts.
	KSC_EVENT_MOVE,
	// Aim-vs-transmission census (tier 2.7), appended for the same reason.
	KSC_EVENT_AIM_VIS,
	// The shot row's miss sibling (own ring, KSC_SHOT_MISS_BUF_*), appended so
	// no existing index shifts.
	KSC_EVENT_SHOT_MISS,
	KSC_EVENT_COUNT
}

#define KSC_EVENT_UNTRACKED -1

// Distinct from stats_logging.sma's own flush task, which registers with the
// default id -- sharing an id would make one remove_task() cancel both.
#define KSC_TASK_FLUSH          88010
#define KSC_TASK_ZONES          88011
#define KSC_TASK_POSITIONS      88012
#define KSC_TASK_FLAG_POSITIONS 88013
#define KSC_TASK_FLAG_POSITIONS_RETRY 88015
#define KSC_FLAG_POS_RETRY_SECS 6.0
#define KSC_TASK_SHOT_FLUSH     88014
// 88015 is the flag-position retry, which is why this is not it -- that pair
// collided once already and the symptom was a silently cancelled flush.
#define KSC_TASK_MOVE           88016
#define KSC_TASK_AIM_VIS        88017
#define KSC_TASK_SHOT_MISS_FLUSH 88018

new g_kscBuffer[KSC_BUF_MAX_ENTRIES][KSC_BUF_LINE_LEN]
new g_kscBufferType[KSC_BUF_MAX_ENTRIES]
new g_kscBufferOrder[KSC_BUF_MAX_ENTRIES]
new g_kscBufferCount = 0
new g_kscUntrackedBuffer[KSC_UNTRACKED_BUF_MAX_ENTRIES][KSC_BUF_LINE_LEN]
new g_kscUntrackedOrder[KSC_UNTRACKED_BUF_MAX_ENTRIES]
new g_kscUntrackedCount = 0
new g_kscChatterBuffer[KSC_CHATTER_BUF_MAX_ENTRIES][KSC_CHATTER_LINE_LEN]
new g_kscChatterOrder[KSC_CHATTER_BUF_MAX_ENTRIES]
new g_kscChatterCount = 0
new g_kscChatterUsed[MAX_PLAYERS + 1]
new g_kscChatterSkipped = 0
new g_kscDropped = 0
// Console-only running total, same lifecycle as g_kscDropped (reset every
// flush) -- not part of the KTP_CAPTURE_HEALTH schema, so adding it needed
// no KSC_SCHEMA_CONTRACT bump or daemon-side change.
new g_kscTruncated = 0
new g_kscLifeBuffer[KSC_LIFE_BUF_MAX_ENTRIES][KSC_LIFE_BUF_LINE_LEN]
new g_kscLifeBufferType[KSC_LIFE_BUF_MAX_ENTRIES]
new g_kscLifeBufferOrder[KSC_LIFE_BUF_MAX_ENTRIES]
new g_kscLifeBufferCount = 0
new g_kscLifeDropped = 0
// The shared buffer has counted its truncations since it was written; this
// one never did, so the only symptom of an over-long life line was a marker
// the daemon's regex quietly stopped matching.
new g_kscLifeTruncated = 0
// Independent ring: own capacity, own flush task (KSC_SHOT_FLUSH_SECS), never
// merged into ksc_flush()'s order-interleave. A shot burst has no ordering
// relationship to worry about with life/data markers -- each row is
// self-contained and carries its own game_time/event_epoch/sequence.
new g_kscShotBuffer[KSC_SHOT_BUF_MAX_ENTRIES][KSC_SHOT_BUF_LINE_LEN]
new g_kscShotBufferCount = 0
new g_kscShotDropped = 0
new g_kscShotTruncated = 0
// Sibling ring for the miss marker -- separate from the shot ring on purpose,
// see KSC_SHOT_MISS_BUF_MAX_ENTRIES.
new g_kscShotMissBuffer[KSC_SHOT_MISS_BUF_MAX_ENTRIES][KSC_SHOT_MISS_BUF_LINE_LEN]
new g_kscShotMissBufferCount = 0
new g_kscShotMissDropped = 0
new g_kscShotMissTruncated = 0
new g_kscBufferOrderNext = 0
new g_kscAttempted[KSC_EVENT_COUNT]
new g_kscEnqueued[KSC_EVENT_COUNT]
new g_kscDroppedByType[KSC_EVENT_COUNT]
new g_kscEmitted[KSC_EVENT_COUNT]
new g_kscSequence = 0
// One counter per event type, not the shared g_kscSequence above. The daemon
// (KTPHLStatsX fix/shot-sequence-isolation, hlstats.pl ktpObserveCaptureMarker)
// now tracks continuity per event type, but a per-type high-water mark is only
// meaningful against a per-type-contiguous sequence: feeding it g_kscSequence
// (one number shared by all twelve streams) makes every type's "gap" measure
// how many OTHER types' markers landed in between, which is not a loss signal
// at all -- confirmed 2026-09-12 against Lane B run 34665541191, where every
// type's reported gap tracked (total match events - that type's own count).
// manifest/health keep using g_kscSequence: they are metadata about the
// streams, not a stream of their own, and ktpObserveCaptureMarker excludes
// both from per-type slot allocation.
new g_kscTypeSequence[KSC_EVENT_COUNT]
// The (match, half) the per-type sequence space currently belongs to. The
// daemon keys its gap tracking by (server, match, half), so the producer's
// sequence space has to have the SAME scope or the two disagree.
new g_kscSeqMatchId[64]
new g_kscSeqHalf = 0
new const g_kscEventNames[KSC_EVENT_COUNT][] = {
	"life", "damage", "position", "frag", "assist", "break",
	"flag_state", "flag_position", "objective_attempt", "team_membership",
	"grenade_entity", "shot", "score", "duel", "player_state", "grenade_throw",
	"move", "aim_vis", "shot_miss"
}

// [victim][attacker] -- enemy damage dealt to victim since their last spawn.
new g_kscDmgTaken[MAX_PLAYERS + 1][MAX_PLAYERS + 1]

// Most recent enemy attacker for each victim. DODX's client_death killer can
// be missing or degraded for projectile kills, while client_damage still has
// the authoritative final attacker. Keep that attacker out of the assist set.
new g_kscLastEnemyAttacker[MAX_PLAYERS + 1]

// Live scope state per player, tracked from the dod_client_scope forward
// (DODX has no getter -- the forward is the only way to know). 0/1, matching
// the forward's own "value" parameter (1 = scope up, 0 = scope down); starts
// at 0, which is correct for anyone who has never scoped this life.
new g_kscScoped[MAX_PLAYERS + 1]

// Durable life-boundary capture. `g_kscLifePhysicalAlive` follows the actual
// spawn/death lifecycle even outside a match context, so an alive player who
// disconnects just after context becomes available still gets a physical end
// marker. `g_kscLifeOpen` means this match context already has a start marker
// for the slot; it prevents the periodic context baseline from duplicating a
// spawn marker that raced just ahead of the next poll.
new bool:g_kscLifePhysicalAlive[MAX_PLAYERS + 1]
new bool:g_kscLifeOpen[MAX_PLAYERS + 1]
new g_kscLifeMatchId[64]
new bool:g_kscLifeBaselinePending = true

// Authoritative producer context comes from KTPMatchHandler's AMXX
// multi-forwards, not from receipt-time daemon memory. DODX's match id must
// agree before any event is stamped; half 101+ is normalized to DB half 3+.
new g_kscProducerMatchId[64]
new g_kscProducerHalf = 0
new bool:g_kscProducerContextConfirmed = false
new bool:g_kscAllowUntrackedEvents = true
new g_kscMapRevision[65]
new bool:g_kscMapRevisionReady = false

new g_kscCvarEnabled
// Operational kill switch for the shot-context stream specifically, separate
// from g_kscCvarEnabled. Default on -- this is production data, not a soak
// trial -- but the one stream in this plugin sized for a burst large enough
// to be worth a same-server off switch that needs no redeploy.
new g_kscCvarShots
new g_kscCvarShotDetail

// ---- Cap-break state, all in dodx objective/area index space ----
new g_kscFlagCount = 0
new g_kscFlagName[KSC_MAX_FLAGS][32]

// Latched by controlpoints_init, cleared once the positions actually reach the
// log. Two independent callers arm the emit task and either may be the one that
// survives, so the flag is what keeps it to one emit per cache refresh.
new bool:g_kscFlagPosPending = false

new g_kscCapTeam[KSC_MAX_FLAGS]     // team currently capturing this point, 0 = none
new g_kscOwner[KSC_MAX_FLAGS]       // last seen CP_owner, to spot a completed cap
// The map's AUTHORED owner per flag, read once from CP_default_owner. dodx
// seeds this from the BSP's point_default_owner key at map load; it is 0 on
// every flag of a genuinely neutral map, and 0 everywhere on a module older
// than the BSP default-owner seed (KTPAMXX #9) -- in which case every use of
// it below degrades to exactly the pre-fix behaviour.
new g_kscFlagDefaultOwner[KSC_MAX_FLAGS]
// Has CP_owner ever read a real team for this flag since the current baseline
// was armed? Gates the default-owner fallback in ksc_read_owner: once the
// engine has reported an actual holder, its reading is authoritative from then
// on, including a later drop back to neutral.
new bool:g_kscFlagOwnerSeen[KSC_MAX_FLAGS]
new bool:g_kscOwnershipBaselinePending = true
// Armed while a restart/countdown is in progress, consumed on the first poll
// after it ends. Authored ownership is not readable until the restart cascade
// restores defaults, so the pre-restart baseline is necessarily neutral.
new bool:g_kscOwnershipRebaselineArmed = false
new g_kscOwnershipMatchId[64]
new g_kscPrevAllies[KSC_MAX_FLAGS]  // in-zone counts as of the previous poll
new g_kscPrevAxis[KSC_MAX_FLAGS]

// Factual objective-attempt lifecycle from the existing DODX capture-area
// state. attempt_id is the start marker's producer sequence and is scoped by
// that marker's explicit (matchid, half).
new bool:g_kscAttemptActive[KSC_MAX_FLAGS]
new g_kscAttemptId[KSC_MAX_FLAGS]
new g_kscAttemptTeam[KSC_MAX_FLAGS]
new g_kscAttemptOwnerBefore[KSC_MAX_FLAGS]
new g_kscAttemptAllies[KSC_MAX_FLAGS]
new g_kscAttemptAxis[KSC_MAX_FLAGS]
new g_kscAttemptMatchId[KSC_MAX_FLAGS][64]
new g_kscAttemptHalf[KSC_MAX_FLAGS]
new g_kscAttemptPeak[KSC_MAX_FLAGS]  // highest cap progress % seen this attempt

// Wave 1 (ENGINE_STATS_EXPANSION_PLAN §3.6a): per-life shot counters, reset
// on every life start, emitted on every life boundary (meaningful on "end").
new g_kscLifeShots[MAX_PLAYERS + 1]
new g_kscLifeShotsHitscan[MAX_PLAYERS + 1]
new Float:g_kscLifeSpawnTime[MAX_PLAYERS + 1]
new Float:g_kscLifeFirstShot[MAX_PLAYERS + 1]  // -1.0 until the first shot

// Wave 2 (§3.5): per-pair dodx vstats at half activation. The module's
// counters are session-scoped, so a half's duel row is the delta from here.
// [attacker][victim][DODX_MAX_STATS stats, then MAX_BODYHITS body hits]
#define KSC_DUEL_CELLS (DODX_MAX_STATS + MAX_BODYHITS)
// dodx clears victims[] in restartStats(false) -- the PER-LIFE reset -- so
// get_user_vstats is this life only, not the session the plan assumed. The
// first human half (1.3-6845-NY1 h1, 2026-09-18) produced 12 rows, one death
// each: the last life of whoever was alive at the flush. Each life is added
// here when it ends; the flush adds the live life of anyone not yet taken.
// ...and the reset is set from ResetHUD (usermsg.cpp:65), which fake clients
// never receive: a bot's victims[] is session-scoped, a human's is per-life.
// Lane B 35393677016 (all bots) summed 305 kills from 53 frags by re-adding
// the running total at every death. So: keep the last read per pair and add
// only the movement since it; a counter that went DOWN means the module reset
// between reads and the new value is the movement.
new g_kscDuelAcc[MAX_PLAYERS + 1][MAX_PLAYERS + 1][KSC_DUEL_CELLS]
new g_kscDuelLast[MAX_PLAYERS + 1][MAX_PLAYERS + 1][KSC_DUEL_CELLS]
new bool:g_kscDuelBaseValid = false
// KTPMatchHandler flushes (dod_stats_flush per player) and then CLEARS the
// module's per-player stats BEFORE KTP_MATCH_END / ktp_half_end, so a delta
// taken at half close reads zero. Each attacker's rows are emitted from its
// own flush instead; the close only covers whoever was not flushed.
new bool:g_kscDuelFlushed[MAX_PLAYERS + 1]
// Wave 2 (§3.7): last polled bipod-deploy state, so the 0.5s poll emits edges.
new g_kscDeployed[MAX_PLAYERS + 1]
// Grenade throw detection: last seen AmmoX amount per grenade ammo channel.
// A one-step decrease on a live player is the throw. Nothing else in
// the module fires at the throw -- dod_client_weapon_fire for grenades runs
// from the Detonate TraceLine, i.e. at the burst, same as `tracked`.
#define KSC_AMMO_GREN_HAND  9
#define KSC_AMMO_GREN_STICK 11
new g_kscGrenAmmo[MAX_PLAYERS + 1][2]
// A throw is held for one task tick so a respawn in the same frame can withdraw it.
#define KSC_TASK_THROW_BASE  88100
#define KSC_THROW_HOLD_SECS  0.1
new bool:g_kscThrowPending[MAX_PLAYERS + 1]
new g_kscThrowLine[MAX_PLAYERS + 1][KSC_BUF_LINE_LEN]
// Gap repair: every emitted data line is retained here so the daemon can ask
// for it again by (stream, sequence) when its per-type sequence shows a hole
// -- the transport is one-way UDP and loses ~0.1% in transit. The daemon asks
// within a few seconds; at a fleet-peak ~20 lines/s this ring holds ~13 s.
#define KSC_RETAIN_MAX 256
new g_kscRetain[KSC_RETAIN_MAX][KSC_BUF_LINE_LEN]
new g_kscRetainType[KSC_RETAIN_MAX]
new g_kscRetainSeq[KSC_RETAIN_MAX]
new g_kscRetainNext = 0
new g_kscResent = 0
// The manifest is one UDP line sent once at activation. Lose that one packet
// and the daemon never allocates the half's state: every authorized stream
// (shot, objective_attempt, grenade_entity, position, team_membership) is
// dropped for the whole half and the rest go unobserved. Two of ~150 S10
// halves so far (1789589746-NY2 h1, 1.3-6848-NY1 h2). The exact line is
// kept and re-logged every other flush while the half is live; the daemon
// treats an exact replay as idempotent (fingerprint + upsert).
#define KSC_MANIFEST_REPEAT_TICKS 2
new g_kscManifestLine[KSC_BUF_LINE_LEN]
new g_kscManifestRepeatTick = 0

// Wave 1 (§3.4): last known health per victim, so a hit can report applied
// damage (health actually removed) next to raw damage. Seeded on spawn, kept
// current after every hit. DoD has no regen, so it only drifts on non-hit
// damage (falls, world) -- re-seeded on every life start.
new g_kscHealth[MAX_PLAYERS + 1]

// Owner identity must survive a disconnect between the tracked and removed
// forwards. Edict indices are reused, so index+serial is the cache key.
new bool:g_kscGrenadeCacheActive[KSC_GRENADE_CACHE_MAX]
new g_kscGrenadeCacheEntindex[KSC_GRENADE_CACHE_MAX]
new g_kscGrenadeCacheSerial[KSC_GRENADE_CACHE_MAX]
new g_kscGrenadeCacheWeapon[KSC_GRENADE_CACHE_MAX]
new g_kscGrenadeCacheOwner[KSC_GRENADE_CACHE_MAX][96]

new g_kscBreakQ[KSC_MAX_FLAGS][KSC_BREAK_QUEUE_MAX]    // FIFO of candidate killers
new g_kscBreakVictim[KSC_MAX_FLAGS][KSC_BREAK_QUEUE_MAX]
new g_kscBreakTtl[KSC_MAX_FLAGS][KSC_BREAK_QUEUE_MAX]  // polls left before expiry
new g_kscBreakCount[KSC_MAX_FLAGS]
new g_kscBreakTeam[KSC_MAX_FLAGS]   // team being broken, latched with the first candidate
new g_kscBreakBase[KSC_MAX_FLAGS]   // rolling in-zone baseline to measure drops against
new Float:g_kscLastRoundTime = -1.0
new bool:g_kscBreakBaselineSuppressed = true
new g_kscCvarTimelimit
new g_kscCvarMaxunlag
new g_kscRoundClockUnavailPolls = 0  // consecutive unavailable polls; -1 once warned

// Defined up here only because Pawn resolves stocks in declaration order and
// ksc_cfg() below needs it.
stock ksc_arm_flag_positions() {
	remove_task(KSC_TASK_FLAG_POSITIONS)
	set_task(1.0, "ksc_flag_positions_task", KSC_TASK_FLAG_POSITIONS)
}

stock ksc_init() {
	// Runtime kill switch, so new capture can be shut off on a live server
	// without a redeploy. Mirrors the dodstats_pause/isDSMActive() gate this
	// plugin already uses for its stock output.
	g_kscCvarEnabled = register_cvar("ktp_stats_capture", "1")
	g_kscCvarShots = register_cvar("ktp_stats_shots", "1")
	g_kscCvarShotDetail = register_cvar("ktp_stats_shot_detail", "0")
	g_kscCvarTimelimit = get_cvar_pointer("mp_timelimit")
	g_kscCvarMaxunlag = get_cvar_pointer("sv_maxunlag")
	// "b": AmmoX is sent to one client, and the handler gets that client's id.
	if (get_user_msgid("AmmoX") > 0)
		register_event("AmmoX", "ksc_evt_ammox", "b")
	// rcon-only: the daemon's gap repair. "ktp_capture_resend <stream> <seq>[,<seq>...]"
	register_srvcmd("ktp_capture_resend", "ksc_cmd_resend")
	ksc_gun_init()
}

// Shot-registration diagnostics are a separate, sampled tier from the shot
// stream itself, because their costs are nothing alike: the base row is already
// being written either way, while the diagnostic fields cost a native call into
// DODX on every actuation and widen the wire line by ~230B.
//
// 0 = off, and the DEFAULT. The shot row still lands; every diagnostic field
//     is NULL. Production stays here unless a match type is deliberately opted in.
// 1 = per-shot diagnostics (target state, ping/loss, trace mechanics).
//
// Intended policy is 12-mans only, with this flag as the opt-in for anything
// else -- deliberately NOT hardcoded to a match type here: DODX exposes
// dodx_set_match_id/dodx_get_match_id and no match TYPE at all, so a plugin-side
// type gate would have to invent a signal that does not exist. Whoever knows the
// type (KTPMatchHandler, which drives match setup) sets this cvar per match, and
// the policy lives with the thing that knows the answer.
//
// ⚠️ Sample the SHOT stream and the HITS stream together or not at all. The
// shot stream is the accuracy denominator: sampling it while hits stay complete
// makes computed accuracy go UP, which is the accusing direction, and nothing
// in the data would say so.
stock bool:ksc_shot_detail_enabled() {
	return ksc_shots_enabled() && get_pcvar_num(g_kscCvarShotDetail) != 0
}

stock bool:ksc_shots_enabled() {
	return ksc_enabled() && get_pcvar_num(g_kscCvarShots) != 0
}

stock ksc_cfg() {
	// plugin_cfg, not plugin_init: in extension mode plugin_init runs inside a
	// hookchain handler, where a repeating set_task intermittently fails to
	// register.
	set_task(KSC_BUF_FLUSH_SECS, "ksc_flush_task", KSC_TASK_FLUSH, .flags="b")
	set_task(KSC_ZONE_POLL_SECS, "ksc_zone_poll_task", KSC_TASK_ZONES, .flags="b")
	set_task(KSC_POSITION_BROADCAST_SECS, "ksc_position_broadcast_task", KSC_TASK_POSITIONS, .flags="b")
	set_task(KSC_SHOT_FLUSH_SECS, "ksc_shot_flush_task", KSC_TASK_SHOT_FLUSH, .flags="b")
	set_task(KSC_MOVE_FLUSH_SECS, "ksc_move_flush_task", KSC_TASK_MOVE, .flags="b")
	set_task(KSC_AIM_VIS_FLUSH_SECS, "ksc_aim_vis_flush_task", KSC_TASK_AIM_VIS, .flags="b")
	set_task(KSC_SHOT_MISS_FLUSH_SECS, "ksc_shot_miss_flush_task", KSC_TASK_SHOT_MISS_FLUSH, .flags="b")
	ksc_capture_map_revision()

	// The map-change task clear runs before both this and controlpoints_init,
	// so both arms survive into the map. ksc_arm_flag_positions() removes before
	// it sets, which keeps the pair to one task.
	ksc_arm_flag_positions()
}

// Capture the exact BSP bytes used by this server, once per map. A schema-23
// stream is never authorized without this value: map name alone cannot prove
// that the reviewed spatial definition matches the running map revision.
stock bool:ksc_capture_map_revision() {
	new mapname[32], map_path[64]
	get_mapname(mapname, charsmax(mapname))
	formatex(map_path, charsmax(map_path), "maps/%s.bsp", mapname)
	g_kscMapRevision[0] = 0
	g_kscMapRevisionReady = false

	if (!file_exists(map_path)) {
		log_amx("[KTP-STATS] schema-23 disabled: map BSP unavailable for revision capture: %s", map_path)
		return false
	}
	if (hash_file(map_path, Hash_Sha256, g_kscMapRevision, charsmax(g_kscMapRevision)) != 64) {
		g_kscMapRevision[0] = 0
		log_amx("[KTP-STATS] schema-23 disabled: SHA-256 capture failed for %s", map_path)
		return false
	}

	g_kscMapRevisionReady = true
	return true
}

stock bool:ksc_enabled() {
	// Explicit true/false returns rather than returning the comparison, to keep
	// the bool: tag unambiguous for the compiler.
	if (!g_kscCvarEnabled)
		return false
	if (get_pcvar_num(g_kscCvarEnabled) == 0)
		return false

	return true
}

stock ksc_next_sequence() {
	g_kscSequence++
	return g_kscSequence
}

stock ksc_next_type_sequence(event_type) {
	g_kscTypeSequence[event_type]++
	return g_kscTypeSequence[event_type]
}

stock ksc_next_buffer_order() {
	g_kscBufferOrderNext++
	return g_kscBufferOrderNext
}

stock ksc_reset_health() {
	g_kscSequence = 0
	g_kscBufferOrderNext = 0
	// The health counters are per-activation accounting and reset every time.
	// The SEQUENCE space must not: it is keyed to (match, half), because that is
	// what the daemon keys gap tracking by, and because migrate_028 made
	// producer_sequence part of a UNIQUE key. A context that closes and
	// re-activates inside the same half -- which a DODX match-id mismatch can
	// cause -- would restart sequences at 1, and the daemon's
	// ON DUPLICATE KEY UPDATE would then swallow every genuinely new shot as a
	// retried resend. Before the dedup guard that produced visible duplicates;
	// after it, it would be silent loss, which is strictly worse.
	new bool:new_stream = (g_kscProducerHalf != g_kscSeqHalf ||
		!equal(g_kscProducerMatchId, g_kscSeqMatchId))
	for (new i = 0; i < KSC_EVENT_COUNT; i++) {
		g_kscAttempted[i] = 0
		g_kscEnqueued[i] = 0
		g_kscDroppedByType[i] = 0
		g_kscEmitted[i] = 0
		if (new_stream)
			g_kscTypeSequence[i] = 0
	}
	if (new_stream) {
		copy(g_kscSeqMatchId, charsmax(g_kscSeqMatchId), g_kscProducerMatchId)
		g_kscSeqHalf = g_kscProducerHalf
	}
}

stock ksc_emit_manifest(const matchid[], half) {
	new mapname[32]
	get_mapname(mapname, charsmax(mapname))
	new sequence = ksc_next_sequence()
	formatex(g_kscManifestLine, charsmax(g_kscManifestLine),
		"KTP_CAPTURE_MANIFEST (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (producer ^"stats_logging^") (producer_version ^"%s^") (schema ^"%d^") (capabilities ^"%s^") (position_interval ^"%.1f^") (buffer_entries ^"%d^") (life_buffer_entries ^"%d^") (map_revision_algorithm ^"sha256^") (map_revision ^"%s^") (sv_maxunlag ^"%.3f^") (sequence ^"%d^") (event_epoch ^"%d^")",
		matchid, half, mapname, PLUGIN_VERSION, KSC_SCHEMA_CONTRACT,
		KSC_CAPABILITIES, KSC_POSITION_BROADCAST_SECS,
		KSC_BUF_MAX_ENTRIES, KSC_LIFE_BUF_MAX_ENTRIES, g_kscMapRevision,
		// The ceiling in force for the half, so a per-shot clamp needs no config join.
		g_kscCvarMaxunlag ? get_pcvar_float(g_kscCvarMaxunlag) : -1.0,
		sequence, get_systime())
	log_message("%s", g_kscManifestLine)
	g_kscManifestRepeatTick = 0
}

// Same bytes, same sequence, same epoch: the daemon's fingerprint says
// "already accepted" and its upsert keeps one row. Only while confirmed --
// a replay after close would re-authorize a finished half.
stock ksc_manifest_repeat() {
	if (!g_kscProducerContextConfirmed || !g_kscManifestLine[0])
		return
	if (++g_kscManifestRepeatTick < KSC_MANIFEST_REPEAT_TICKS)
		return
	g_kscManifestRepeatTick = 0
	log_message("%s", g_kscManifestLine)
}

stock ksc_emit_health(const matchid[], half) {
	new last_data_sequence = g_kscSequence
	for (new event_type = 0; event_type < KSC_EVENT_COUNT; event_type++) {
		new sequence = ksc_next_sequence()
		log_message("KTP_CAPTURE_HEALTH (matchid ^"%s^") (half ^"%d^") (event_type ^"%s^") (attempted ^"%d^") (enqueued ^"%d^") (dropped ^"%d^") (emitted ^"%d^") (sequence_first ^"1^") (sequence_last ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^")",
			matchid, half, g_kscEventNames[event_type],
			g_kscAttempted[event_type], g_kscEnqueued[event_type],
			g_kscDroppedByType[event_type], g_kscEmitted[event_type],
			last_data_sequence, sequence, get_systime())
	}
}

stock bool:ksc_buffer(const line[], event_type) {
	g_kscAttempted[event_type]++
	if (g_kscBufferCount >= KSC_BUF_MAX_ENTRIES) {
		// Deliberately NOT an inline flush: this runs in postthink, and a synchronous write here
		// is precisely the frame stall the buffering exists to prevent. Drop and
		// count instead -- the task drains within KSC_BUF_FLUSH_SECS, and a
		// non-zero counter in the logs is the signal to raise the size.
		g_kscDropped++
		g_kscDroppedByType[event_type]++
		return false
	}

	// copy() below silently drops anything past KSC_BUF_LINE_LEN - 1 -- a
	// truncated line doesn't fail loudly, it just stops matching the daemon's
	// regex. Still enqueue it (partial data beats none), but count it so a
	// truncation shows up the same way a full-buffer drop already does.
	if (strlen(line) >= KSC_BUF_LINE_LEN - 1) {
		g_kscTruncated++
	}

	copy(g_kscBuffer[g_kscBufferCount], KSC_BUF_LINE_LEN - 1, line)
	g_kscBufferType[g_kscBufferCount] = event_type
	g_kscBufferOrder[g_kscBufferCount] = ksc_next_buffer_order()
	g_kscBufferCount++
	g_kscEnqueued[event_type]++
	return true
}

// Damage/frag/assist/break markers remain useful factual diagnostics when the
// MatchHandler start forward has fired but DODX has not confirmed the same id.
// Those explicit matchid="-" / half=0 records get no producer sequence, no health
// counter and no slot in the tracked ring.
stock bool:ksc_untracked_buffer(const line[]) {
	if (g_kscUntrackedCount >= KSC_UNTRACKED_BUF_MAX_ENTRIES) {
		g_kscDropped++
		return false
	}

	copy(g_kscUntrackedBuffer[g_kscUntrackedCount], KSC_BUF_LINE_LEN - 1, line)
	g_kscUntrackedOrder[g_kscUntrackedCount] = ksc_next_buffer_order()
	g_kscUntrackedCount++
	return true
}

stock bool:ksc_buffer_event(const line[], event_type, bool:tracked) {
	if (tracked)
		return ksc_buffer(line, event_type)

	return ksc_untracked_buffer(line)
}

stock ksc_normalize_match_half(half) {
	if (half == 1 || half == 2)
		return half
	if (half >= 101 && half <= 353)
		return half - 98
	return 0
}

stock ksc_close_producer_context() {
	// Close cached old-context facts before clearing the candidate. A start can
	// be the only boundary delivered after an abandon/reset, so it must finish a
	// previously confirmed stream rather than silently overwrite its health.
	ksc_grenade_throw_commit_all()
	ksc_objective_reset_all(true)
	ksc_grenade_cache_clear_all()
	ksc_break_reset_boundary()
	// The census window closes on the half, not on its own timer. The tick after
	// this one finds no context, so without this the half's last partial window
	// would be emitted as untracked play.
	if (g_kscProducerContextConfirmed && g_kscProducerMatchId[0] &&
			g_kscProducerHalf != 0)
		ksc_move_flush_window(true, g_kscProducerMatchId, g_kscProducerHalf)
	// The aim-vis window closes on the half for the same reason, and ahead of the
	// buffer drain below so its lines go out with the rest of this context.
	if (g_kscProducerContextConfirmed && g_kscProducerMatchId[0] &&
			g_kscProducerHalf != 0)
		ksc_aim_vis_flush_window(true, g_kscProducerMatchId, g_kscProducerHalf)
	// Duel deltas close with the half they were snapshotted for, before health
	// counts them. Direct log_message: up to 132 lines at a moment the server
	// is idle, and the shared ring holds fewer than that.
	if (g_kscProducerContextConfirmed && g_kscProducerMatchId[0] &&
			g_kscProducerHalf != 0)
		ksc_emit_duels(g_kscProducerMatchId, g_kscProducerHalf)
	g_kscDuelBaseValid = false
	ksc_flush()
	// The shot ring is on its own 1s timer and ksc_flush() does not touch it, so
	// it has to be drained here too -- before health, or the counters health
	// reports are taken while shots are still sitting in the ring.
	ksc_shot_flush()
	ksc_shot_miss_flush()
	if (g_kscProducerContextConfirmed && g_kscProducerMatchId[0] &&
			g_kscProducerHalf != 0)
		ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)

	g_kscProducerMatchId[0] = 0
	g_kscProducerHalf = 0
	g_kscProducerContextConfirmed = false
	g_kscManifestLine[0] = 0
	g_kscAllowUntrackedEvents = false
	g_kscLifeBaselinePending = true
	ksc_clear_open_lives()
	g_kscOwnershipMatchId[0] = 0
	g_kscOwnershipBaselinePending = true
}

stock ksc_on_match_start(const matchid[], half) {
	// KTPMatchHandler fires ktp_half_end only with half=1 and ktp_match_end
	// only at true match end, so an H2->OT or OT->OT boundary arrives ONLY as
	// this next start. Emit the outgoing half's health record before its
	// counters are reset below, or that half's record is silently lost.
	// The normal H1 end is unaffected: ktp_half_end already emitted and
	// cleared this context, so the guard is false there.
	if (g_kscProducerMatchId[0] && g_kscProducerHalf != 0) {
		ksc_grenade_throw_commit_all()
		ksc_flush()
		ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)
	}

	// A match/half boundary invalidates every observation made against the
	// previous round. Suppress one fresh zone baseline even when the clock is
	// unavailable, so a warmup candidate cannot drain into go-live counts.
	ksc_close_producer_context()

	new normalized_half = ksc_normalize_match_half(half)
	if (!matchid[0] || normalized_half == 0)
		return

	// This is only a candidate until DODX reports the exact same id. Do not
	// reset health, emit a manifest, or publish per-half metadata here: the
	// MatchHandler forward legitimately precedes DODX confirmation by frames.
	copy(g_kscProducerMatchId, charsmax(g_kscProducerMatchId), matchid)
	g_kscProducerHalf = normalized_half
	g_kscProducerContextConfirmed = false
	g_kscAllowUntrackedEvents = true
	g_kscLifeBaselinePending = true
	ksc_clear_open_lives()
	g_kscOwnershipMatchId[0] = 0
	g_kscOwnershipBaselinePending = true
}

stock ksc_on_match_context_end(const matchid[]) {
	if (!g_kscProducerMatchId[0] || !equal(matchid, g_kscProducerMatchId))
		return

	// Never-confirmed candidates have no manifest and therefore no health or
	// authorization record. Their pending sentinel facts still drain in order.
	ksc_close_producer_context()
}

// KTPMatchHandler reports a completed match on the map it was played on. Its
// abandon path fires the same forward from the NEXT map with the old map's name.
stock bool:ksc_match_end_is_clean(const map[]) {
	if (!map[0])
		return false

	new current[32]
	get_mapname(current, charsmax(current))
	if (!equali(map, current))
		return false

	return true
}

stock ksc_on_match_end(const matchid[], const map[]) {
	ksc_on_match_context_end(matchid)

	// Untracked play resumes only once the match is over and no other context is
	// held. Half ends, abandons and resets leave it closed until the next start.
	if (!g_kscProducerMatchId[0] && ksc_match_end_is_clean(map))
		g_kscAllowUntrackedEvents = true
}

stock ksc_shutdown() {
	// plugin_end is the last reliable old-map point in the Pawn lifecycle.
	// Close attempts while their cached context is still available, then drain.
	ksc_grenade_throw_commit_all()
	ksc_objective_reset_all(true)
	ksc_grenade_cache_clear_all()
	ksc_flush()
}

stock bool:ksc_activate_producer_context() {
	// The census window that ends here is warmup, so close it before go-live or the
	// match's first row carries it. Guarded on the same precondition activation is,
	// because splitting a window that stays untracked buys nothing.
	if (g_kscMapRevisionReady) {
		ksc_move_flush_window(false, "-", 0)
		ksc_aim_vis_flush_window(false, "-", 0)
	}
	// Pending matchid="-" facts are transport diagnostics, not members of the
	// candidate stream. Drain them before sequence 1 so no buffered sentinel can
	// appear after the authorization manifest on the wire.
	ksc_flush()
	ksc_reset_health()
	if (!g_kscMapRevisionReady)
		return false
	g_kscProducerContextConfirmed = true
	g_kscAllowUntrackedEvents = false
	g_kscLifeBaselinePending = true
	g_kscOwnershipMatchId[0] = 0
	g_kscOwnershipBaselinePending = true
	ksc_emit_manifest(g_kscProducerMatchId, g_kscProducerHalf)
	ksc_duel_snapshot_all()
	return true
}

// hlstats.pl joins frag_context and damage on an EXACT second via this
// context; without it the daemon falls back to a 10s receipt window and
// misses -- the KTP_NO_ROW_MATCHED flood, despite its message blaming UDP.
stock bool:ksc_event_context(matchid[], len, &half) {
	// `-` is an explicit non-context sentinel for the optional damage/frag/
	// assist/break fields. Never emit an empty quoted property: older parsers
	// could consume following fields when faced with `(matchid "")`.
	copy(matchid, len, "-")
	half = 0
	if (!g_kscProducerMatchId[0] || g_kscProducerHalf == 0)
		return false

	new dodx_matchid[64]
	dodx_get_match_id(dodx_matchid, charsmax(dodx_matchid))
	if (!dodx_matchid[0] || !equal(dodx_matchid, g_kscProducerMatchId)) {
		// Some teardown paths omit a match-end forward. DODX is the authoritative
		// invalidation edge once it has agreed. Before first agreement the producer
		// forward may legitimately precede DODX's round-live id write; keep that
		// pending context but emit nothing. Never reconstruct a half mid-match.
		if (g_kscProducerContextConfirmed) {
			// Some force-reset/abandon exits clear DODX context without firing
			// ktp_half_end/ktp_match_end. Treat that authoritative mismatch as
			// the same capture boundary so a queued break cannot drain in warmup.
			ksc_close_producer_context()
		}
		return false
	}

	if (!g_kscProducerContextConfirmed && !ksc_activate_producer_context())
		return false
	copy(matchid, len, g_kscProducerMatchId)
	half = g_kscProducerHalf
	return true
}

// Optional high-volume diagnostics retain a sentinel only while warmup or a
// new candidate is still pending. Once a stream activates, an authoritative
// mismatch closes it and later facts fail closed instead of reverting to '-'.
stock bool:ksc_optional_event_context(matchid[], len, &half, &bool:untracked) {
	if (ksc_event_context(matchid, len, half)) {
		untracked = false
		return true
	}

	untracked = g_kscAllowUntrackedEvents
	return false
}

stock bool:ksc_life_buffer(const line[]) {
	g_kscAttempted[KSC_EVENT_LIFE]++
	if (g_kscLifeBufferCount >= KSC_LIFE_BUF_MAX_ENTRIES) {
		g_kscLifeDropped++
		g_kscDroppedByType[KSC_EVENT_LIFE]++
		return false
	}

	// Same bookkeeping ksc_buffer() does: copy() drops everything past the
	// limit, and what it drops first is the trailing (sequence ...) the daemon
	// places the marker by. Enqueue it anyway -- partial beats nothing -- but
	// say so.
	if (strlen(line) >= KSC_LIFE_BUF_LINE_LEN - 1)
		g_kscLifeTruncated++

	copy(g_kscLifeBuffer[g_kscLifeBufferCount], KSC_LIFE_BUF_LINE_LEN - 1, line)
	g_kscLifeBufferType[g_kscLifeBufferCount] = KSC_EVENT_LIFE
	g_kscLifeBufferOrder[g_kscLifeBufferCount] = ksc_next_buffer_order()
	g_kscLifeBufferCount++
	g_kscEnqueued[KSC_EVENT_LIFE]++
	return true
}

public ksc_flush_task() {
	ksc_flush()
	ksc_manifest_repeat()
}

stock ksc_flush() {
	// Every pool shares one enqueue order. Merge their already ordered contents so
	// none can jump ahead of another on the wire. Separate from producer sequence:
	// untracked records have sequence=0 and belong to no match health stream.
	new data_i = 0, life_i = 0, untracked_i = 0, chatter_i = 0
	for (;;) {
		new data_at = data_i < g_kscBufferCount ? g_kscBufferOrder[data_i] : cellmax
		new life_at = life_i < g_kscLifeBufferCount ? g_kscLifeBufferOrder[life_i] : cellmax
		new untracked_at = untracked_i < g_kscUntrackedCount ? g_kscUntrackedOrder[untracked_i] : cellmax
		new chatter_at = chatter_i < g_kscChatterCount ? g_kscChatterOrder[chatter_i] : cellmax
		new next_at = min(min(data_at, life_at), min(untracked_at, chatter_at))
		if (next_at == cellmax)
			break
		if (next_at == life_at) {
			ksc_log_retain(g_kscLifeBuffer[life_i], g_kscLifeBufferType[life_i])
			g_kscEmitted[g_kscLifeBufferType[life_i]]++
			life_i++
		} else if (next_at == data_at) {
			ksc_log_retain(g_kscBuffer[data_i], g_kscBufferType[data_i])
			g_kscEmitted[g_kscBufferType[data_i]]++
			data_i++
		} else if (next_at == untracked_at) {
			ksc_log_retain(g_kscUntrackedBuffer[untracked_i], KSC_EVENT_UNTRACKED)
			untracked_i++
		} else {
			ksc_log_retain(g_kscChatterBuffer[chatter_i], KSC_EVENT_UNTRACKED)
			chatter_i++
		}
	}

	g_kscBufferCount = 0
	g_kscLifeBufferCount = 0
	g_kscUntrackedCount = 0
	g_kscChatterCount = 0
	arrayset(g_kscChatterUsed, 0, sizeof(g_kscChatterUsed))

	if (g_kscChatterSkipped > 0) {
		log_amx("[KTP-STATS] skipped %d low-priority line(s) over the per-player share", g_kscChatterSkipped)
		g_kscChatterSkipped = 0
	}
	if (g_kscDropped > 0) {
		log_amx("[KTP-STATS] dropped %d capture event(s) -- buffer/tracker capacity full", g_kscDropped)
		g_kscDropped = 0
	}
	if (g_kscTruncated > 0) {
		log_amx("[KTP-STATS] truncated %d capture line(s) -- exceeded KSC_BUF_LINE_LEN (%d), raise it", g_kscTruncated, KSC_BUF_LINE_LEN)
		g_kscTruncated = 0
	}
	if (g_kscLifeDropped > 0) {
		log_amx("[KTP-STATS] dropped %d LIFE boundary line(s) -- dedicated buffer full", g_kscLifeDropped)
		g_kscLifeDropped = 0
	}
	if (g_kscLifeTruncated > 0) {
		log_amx("[KTP-STATS] truncated %d LIFE boundary line(s) -- exceeded KSC_LIFE_BUF_LINE_LEN (%d), raise it", g_kscLifeTruncated, KSC_LIFE_BUF_LINE_LEN)
		g_kscLifeTruncated = 0
	}
}

// Quoted marker properties are parsed structurally, not as arbitrary strings.
// Replace every byte that can close/inject a property (quote, backslash, either
// parenthesis, CR/LF/control/DEL) with a visible underscore. This is deliberately
// one byte in/one byte out: it cannot expand past a caller's bounded buffer.
// Printable UTF-8 bytes and durable auth/userid punctuation remain unchanged.
stock ksc_wire_sanitize(const input[], output[], len) {
	new out_pos = 0
	for (new in_pos = 0; input[in_pos] && out_pos < len; in_pos++) {
		new ch = input[in_pos]
		if (ch < 32 || ch == 34 || ch == 40 || ch == 41 || ch == 92 || ch == 127)
			output[out_pos++] = '_'
		else
			output[out_pos++] = ch
	}
	output[out_pos] = 0
}

// Player names are the only untrusted component placed before the structural
// `<userid><auth><team>` delimiters. Strip angle brackets here, before assembly,
// so a crafted name cannot make the daemon's non-greedy identity parser select
// attacker-supplied userid/auth/team fields. Other protocol delimiters receive
// the same treatment as every quoted marker string.
stock ksc_player_name_sanitize(const input[], output[], len) {
	new out_pos = 0
	for (new in_pos = 0; input[in_pos] && out_pos < len; in_pos++) {
		new ch = input[in_pos]
		if (ch < 32 || ch == 34 || ch == 40 || ch == 41 || ch == 60 ||
			ch == 62 || ch == 92 || ch == 127)
			output[out_pos++] = '_'
		else
			output[out_pos++] = ch
	}
	output[out_pos] = 0
}

// "Name<userid><STEAM_x:y:z><Team>" -- the player string every hlstats.pl regex
// expects. Team is capitalised to match the engine's own kill lines
// (allies -> Allies); guarded on the range rather than subtracting blind, so an
// already-capitalised or empty value can't be corrupted into punctuation.
stock ksc_player_str(id, out[], len) {
	new name[MAX_NAME_LENGTH], authid[32], team[16]

	get_user_name(id, name, charsmax(name))
	get_user_authid(id, authid, charsmax(authid))
	get_user_info(id, "team", team, charsmax(team))

	if (team[0] >= 'a' && team[0] <= 'z')
		team[0] -= 32

	new safe_name[MAX_NAME_LENGTH], safe_authid[32], safe_team[16]
	ksc_player_name_sanitize(name, safe_name, charsmax(safe_name))
	ksc_wire_sanitize(authid, safe_authid, charsmax(safe_authid))
	ksc_wire_sanitize(team, safe_team, charsmax(safe_team))
	new raw[96]
	formatex(raw, charsmax(raw), "%s<%d><%s><%s>",
		safe_name, get_user_userid(id), safe_authid, safe_team)
	ksc_wire_sanitize(raw, out, len)
}

// "X Y Z" for the (position ...) family of log-line properties. hlstats.pl
// splits these on a single space and stores them in the event row's pos_x/y/z,
// so the format is fixed by the daemon, not chosen here.
//
// Rounded to integers: HL world units are already coarse relative to anything
// we would ask of this data (which flag was this near, how far was the kill),
// and it keeps the line short enough that a full assist line with two positions
// still fits the buffer.
//
// Returns false if the origin could not be read, so callers can omit the
// property entirely rather than emit a bogus "0 0 0" that looks like the map
// origin.
stock bool:ksc_origin_str(id, out[], len) {
	out[0] = 0

	if (id < 1 || id > MAX_PLAYERS)
		return false
	if (!is_user_connected(id))
		return false

	new Float:origin[3]
	if (!dodx_get_user_origin(id, origin))
		return false

	formatex(out, len, "%d %d %d",
		floatround(origin[0]), floatround(origin[1]), floatround(origin[2]))

	return true
}

// ---------------------------------------------------------------------------
// Factual grenade-entity lifecycle
//
// `removed` is intentionally generic. ED_Free proves the entity is being
// freed; it does not prove an explosion. The old dod_grenade_explosion forward
// remains a legacy damage-attribution/practice hook and is never consumed here
// as a detonation signal -- it does not need to be: the TraceLine that fires
// it (and `tracked`) is CGrenade::Detonate's own trace, so `tracked` already
// carries the burst time and position. Production: tracked->removed is 0.00 s
// on 27,827 of 27,830 S10 lifecycles (2026-09-16). The throw is what nothing
// records. Rockets, mortar entities, and every weapon outside
// 13/14/36 are rejected by both DODX and this defensive consumer gate.

stock bool:ksc_grenade_weapon_valid(wpnid) {
	return wpnid == 13 || wpnid == 14 || wpnid == 36
}

stock ksc_grenade_weapon_type(wpnid, out[], len) {
	switch (wpnid) {
		case 13: copy(out, len, "handgrenade")
		case 14: copy(out, len, "stickgrenade")
		case 36: copy(out, len, "mills_bomb")
		default: out[0] = 0
	}
}

stock ksc_grenade_cache_clear(slot) {
	g_kscGrenadeCacheActive[slot] = false
	g_kscGrenadeCacheEntindex[slot] = 0
	g_kscGrenadeCacheSerial[slot] = 0
	g_kscGrenadeCacheWeapon[slot] = 0
	g_kscGrenadeCacheOwner[slot][0] = 0
}

stock ksc_grenade_cache_clear_all() {
	for (new slot = 0; slot < KSC_GRENADE_CACHE_MAX; slot++)
		ksc_grenade_cache_clear(slot)
}

stock ksc_grenade_cache_find(entindex, serial) {
	for (new slot = 0; slot < KSC_GRENADE_CACHE_MAX; slot++) {
		if (g_kscGrenadeCacheActive[slot] &&
			g_kscGrenadeCacheEntindex[slot] == entindex &&
			g_kscGrenadeCacheSerial[slot] == serial)
			return slot
	}
	return -1
}

stock ksc_grenade_cache_allocate() {
	for (new slot = 0; slot < KSC_GRENADE_CACHE_MAX; slot++) {
		if (!g_kscGrenadeCacheActive[slot])
			return slot
	}
	return -1
}

stock ksc_grenade_record_drop() {
	g_kscAttempted[KSC_EVENT_GRENADE_ENTITY]++
	g_kscDroppedByType[KSC_EVENT_GRENADE_ENTITY]++
	g_kscDropped++
}

stock bool:ksc_emit_grenade_entity(const kind[], entindex, serial, wpnid,
		const owner_str[], const Float:pos[3], Float:game_time) {
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return false

	new weapon_type[20]
	ksc_grenade_weapon_type(wpnid, weapon_type, charsmax(weapon_type))
	if (!weapon_type[0])
		return false

	new mapname[32], position[40], line[KSC_BUF_LINE_LEN]
	get_mapname(mapname, charsmax(mapname))
	formatex(position, charsmax(position), "%d %d %d",
		floatround(pos[0]), floatround(pos[1]), floatround(pos[2]))
	new wire_kind[16], wire_matchid[64], wire_map[32]
	new wire_weapon_type[20], wire_owner[96]
	ksc_wire_sanitize(kind, wire_kind, charsmax(wire_kind))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	ksc_wire_sanitize(weapon_type, wire_weapon_type, charsmax(wire_weapon_type))
	ksc_wire_sanitize(owner_str, wire_owner, charsmax(wire_owner))
	new sequence = ksc_next_type_sequence(KSC_EVENT_GRENADE_ENTITY)

	formatex(line, charsmax(line),
		"KTP_GRENADE_ENTITY (kind ^"%s^") (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (entindex ^"%d^") (serial ^"%d^") (weapon_id ^"%d^") (weapon_type ^"%s^") (owner ^"%s^") (position ^"%s^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		wire_kind, wire_matchid, half, wire_map, entindex, serial, wpnid,
		wire_weapon_type, wire_owner, position, game_time, get_systime(), sequence)

	return ksc_buffer(line, KSC_EVENT_GRENADE_ENTITY)
}

public dod_grenade_entity_tracked(owner, entindex, serial, Float:pos[3],
		wpnid, Float:gametime) {
	if (!ksc_enabled() || !ksc_grenade_weapon_valid(wpnid))
		return
	if (owner < 1 || owner > MAX_PLAYERS || !is_user_connected(owner))
		return
	if (entindex <= 0 || serial <= 0)
		return

	// Same entity can issue many TraceLines. DODX dedupes at source; retain the
	// exact key guard here so direct-dispatch tests and future module changes
	// cannot create duplicate starts.
	if (ksc_grenade_cache_find(entindex, serial) >= 0)
		return

	new slot = ksc_grenade_cache_allocate()
	if (slot < 0) {
		ksc_grenade_record_drop()
		return
	}

	g_kscGrenadeCacheActive[slot] = true
	g_kscGrenadeCacheEntindex[slot] = entindex
	g_kscGrenadeCacheSerial[slot] = serial
	g_kscGrenadeCacheWeapon[slot] = wpnid
	ksc_player_str(owner, g_kscGrenadeCacheOwner[slot],
		charsmax(g_kscGrenadeCacheOwner[]))

	if (!ksc_emit_grenade_entity("tracked", entindex, serial, wpnid,
			g_kscGrenadeCacheOwner[slot], pos, gametime))
		ksc_grenade_cache_clear(slot)
}

public dod_grenade_entity_tracker_drop(owner, entindex, serial, wpnid,
		Float:gametime) {
	if (!ksc_enabled() || !ksc_grenade_weapon_valid(wpnid))
		return
	if (owner < 1 || owner > MAX_PLAYERS || entindex <= 0 || serial <= 0)
		return

	// Account only while an authoritative producer context is live; otherwise
	// there is no half whose health record could truthfully own this loss.
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return
	ksc_grenade_record_drop()
}

public dod_grenade_entity_removed(owner, entindex, serial, Float:pos[3],
		wpnid, Float:gametime) {
	new slot = ksc_grenade_cache_find(entindex, serial)
	if (slot < 0)
		return
	if (!ksc_enabled()) {
		ksc_grenade_cache_clear(slot)
		return
	}

	// Ignore the live owner slot and callback weapon on removal. A disconnect or
	// slot reuse may have changed them; the tracked identity is authoritative.
	ksc_emit_grenade_entity("removed", entindex, serial,
		g_kscGrenadeCacheWeapon[slot], g_kscGrenadeCacheOwner[slot], pos, gametime)
	ksc_grenade_cache_clear(slot)
}

stock ksc_clear_damage_row(victim) {
	for (new a = 0; a <= MAX_PLAYERS; a++)
		g_kscDmgTaken[victim][a] = 0

	g_kscLastEnemyAttacker[victim] = 0
}

// Break-queue slots hold raw client indices, and a candidate outlives its
// killer by up to KSC_BREAK_WINDOW polls (~2.5s) -- long enough for a
// reconnect to land in the freed slot and be credited someone else's break.
// Zero the reference rather than removing the entry: the victim's delayed
// zone decrement still consumes a queue slot, so dropping the entry would
// shift that drop onto the NEXT queued candidate instead. ksc_emit_break
// already treats an out-of-range breaker as uncreditable and skips the emit,
// and ksc_emit_break_context prints "-" for an unavailable victim.
stock ksc_break_purge_player(id) {
	for (new f = 0; f < g_kscFlagCount; f++) {
		for (new q = 0; q < g_kscBreakCount[f]; q++) {
			if (g_kscBreakQ[f][q] == id)
				g_kscBreakQ[f][q] = 0
			if (g_kscBreakVictim[f][q] == id)
				g_kscBreakVictim[f][q] = 0
		}
	}
}

// Slots get recycled. A player inheriting a disconnected one's index must not
// inherit their pending assist credit either, so clear both directions.
stock ksc_clear_player(id) {
	if (id < 1 || id > MAX_PLAYERS)
		return

	for (new i = 0; i <= MAX_PLAYERS; i++) {
		g_kscDmgTaken[id][i] = 0
		g_kscDmgTaken[i][id] = 0

		if (g_kscLastEnemyAttacker[i] == id)
			g_kscLastEnemyAttacker[i] = 0
	}

	g_kscLastEnemyAttacker[id] = 0
	g_kscScoped[id] = 0
	g_kscDeployed[id] = 0
	// A throw just before leaving was real; it must not pass to the slot's next owner.
	ksc_grenade_throw_commit(id)
	g_kscGrenAmmo[id][0] = -1
	g_kscGrenAmmo[id][1] = -1
	// Fold what the leaving player's record still holds before forgetting it.
	ksc_duel_sample(id)
	ksc_duel_clear(id)
	g_kscLifePhysicalAlive[id] = false
	g_kscLifeOpen[id] = false
	ksc_break_purge_player(id)
	ksc_gun_reset_player(id)
}

// ---------------------------------------------------------------------------
// Durable private life boundaries
//
// DoD has continuous respawns, so a half-level "survived" flag is not a
// meaningful KOST analogue. These markers expose the physical life windows
// without assigning any rating or public interpretation in the game plugin.
// The daemon stores them in a private canonical ledger; analytics can derive
// survival, per-life K/A/D, and KAT-style coverage later.

stock ksc_clear_open_lives() {
	for (new id = 1; id <= MAX_PLAYERS; id++)
		g_kscLifeOpen[id] = false
}

// Observe the match-id edge without adding a DODX/core API. The 0.5-second
// zone task supplies the normal transition baseline, while spawn/death/
// disconnect call this too so an event racing ahead of that poll is stamped
// with the correct context. Empty is a real state: remembering the gap lets
// the same match id used by the next half trigger a fresh baseline.
stock ksc_observe_life_context(const matchid[]) {
	if (!matchid[0]) {
		if (g_kscLifeMatchId[0] || !g_kscLifeBaselinePending) {
			g_kscLifeMatchId[0] = 0
			g_kscLifeBaselinePending = true
			ksc_clear_open_lives()
		}
		return
	}

	if (equal(matchid, g_kscLifeMatchId))
		return

	copy(g_kscLifeMatchId, charsmax(g_kscLifeMatchId), matchid)
	g_kscLifeBaselinePending = true
	ksc_clear_open_lives()
}

// One player-action marker per physical boundary. Explicit matchid makes the
// record self-describing even if the daemon sees it after a context transition.
// `event_epoch` is get_systime() (whole seconds) while `game_time` preserves
// intra-map ordering at sub-second precision.
// Is the round ACTUALLY running right now?
//
// The scoreboard zeroes at the round RESTART, not at the live command, and DoD
// puts several seconds between the two. Everything killed or captured in that
// gap is on our side of the line and on nobody's scoreboard -- measured across
// production, 422 frag rows in 203 matches sit there, which is why a box score
// reads quietly wrong by one rather than obviously broken.
//
// The DODX clock is the authority and needs no new hook: it projects from
// m_flRestartRoundTime the moment a clan restart is scheduled, so it reads
// ABOVE mp_timelimit for exactly the countdown and drops back under it when the
// round actually starts. ksc_break_observe_round_clock() already leans on that
// for cap-break suppression; this asks the same question without touching its
// latch.
//
// Read at emit time rather than latched on the zone poll: the restart's own
// spawn burst is the first event of the live round, and a latch refreshed every
// 0.5 s can still be reporting the countdown when those spawns fire -- which
// would put the boundary a poll late and leave the same class of hole.
//
// Returns -1 when the question is unanswerable (no clock, or mp_timelimit 0, a
// legitimate setting with no half clock to compare against). That is the
// column's documented NULL: unobservable, never a guess.
stock ksc_round_live_now() {
	new Float:current = dodx_get_round_time()
	if (current < 0.0)
		return -1

	new Float:limit = -1.0
	if (g_kscCvarTimelimit)
		limit = get_pcvar_float(g_kscCvarTimelimit) * 60.0
	if (limit <= 0.0)
		return -1

	// No tolerance, deliberately -- the same reasoning as the cap-break
	// observer: the projection stays mathematically above the limit until the
	// scheduled restart lands, and even a small epsilon calls the round live
	// before the scoreboard has zeroed.
	return (current > limit) ? 0 : 1
}

stock bool:ksc_emit_life_boundary(id, const matchid[], const kind[], const reason[], &sequence_out = 0) {
	// 0 before any early return: a caller that links to this boundary must see
	// "no parent" rather than whatever its own variable held.
	sequence_out = 0
	if (!ksc_enabled() || !matchid[0])
		return false
	if (id < 1 || id > MAX_PLAYERS)
		return false
	new producer_matchid[64], producer_half
	if (!ksc_event_context(producer_matchid, charsmax(producer_matchid), producer_half) ||
		!equal(matchid, producer_matchid))
		return false

	new player_str[96]
	ksc_player_str(id, player_str, charsmax(player_str))

	new team = get_user_team(id)
	// The engine can report spectator as team 3 during a late disconnect.
	// The durable schema uses 0 for unassigned/non-playing state and reserves
	// 1/2 for Allies/Axis, so normalize instead of emitting a marker the daemon
	// must reject.
	if (team != 1 && team != 2)
		team = 0
	new class_id = dod_get_user_class(id)
	new event_epoch = get_systime()
	new Float:game_time = get_gametime()
	new sequence = ksc_next_type_sequence(KSC_EVENT_LIFE)

	// Wave 1 (§3.6a): per-life shot counters. Same three fields on every
	// boundary; they carry meaning on "end" and are 0/0/-1 on "start".
	new Float:first_shot_delay = (g_kscLifeFirstShot[id] < 0.0) ? -1.0
		: g_kscLifeFirstShot[id] - g_kscLifeSpawnTime[id]

	// Empty, not 0, when the clock cannot answer: the daemon writes NULL for an
	// empty value and an honest NULL is the difference between "not live" and
	// "not knowable". 0 would read as a paused round that never happened.
	new round_live[4]
	new live_now = ksc_round_live_now()
	if (live_now >= 0)
		num_to_str(live_now, round_live, charsmax(round_live))
	else
		round_live[0] = 0

	new line[KSC_LIFE_BUF_LINE_LEN]
	formatex(line, charsmax(line),
		"^"%s^" triggered ^"life_boundary^" (matchid ^"%s^") (half ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^") (kind ^"%s^") (reason ^"%s^") (team ^"%d^") (class ^"%d^") (slot ^"%d^") (round_live ^"%s^") (shots ^"%d^") (shots_hitscan ^"%d^") (first_shot_delay ^"%.2f^") (sequence ^"%d^")",
		player_str, producer_matchid, producer_half, event_epoch, game_time,
		kind, reason, team, class_id, id, round_live,
		g_kscLifeShots[id], g_kscLifeShotsHitscan[id], first_shot_delay, sequence)
	new bool:queued = ksc_life_buffer(line)
	// Publish the key only once the boundary is really on the queue. A dropped
	// boundary leaves its children honestly parentless instead of pointing them
	// at an event the daemon never receives.
	if (queued)
		sequence_out = sequence
	return queued
}

stock ksc_life_start(id, const reason[]) {
	if (id < 1 || id > MAX_PLAYERS)
		return
	// A round restart respawns survivors with no life end in between, and the
	// module clears victims[] 0.25 s after this spawn (ResetHUD -> clearStats).
	// Sample now, before the clear: Lane B 35396419360 lost 11 of 64 kills --
	// the last life of every round's survivors -- without this.
	ksc_duel_sample(id)

	// Do not suppress an authoritative spawn merely because the prior start is
	// still open. That shape means its end was missed; the next start is the
	// truthful boundary that lets the derivation layer right-censor the old
	// life. Only the synthetic context baseline is duplicate-suppressed below.
	g_kscLifePhysicalAlive[id] = true
	g_kscLifeShots[id] = 0
	g_kscLifeShotsHitscan[id] = 0
	g_kscLifeSpawnTime[id] = get_gametime()
	g_kscLifeFirstShot[id] = -1.0
	g_kscHealth[id] = get_user_health(id)

	new matchid[64]
	dodx_get_match_id(matchid, charsmax(matchid))
	ksc_observe_life_context(matchid)

	if (ksc_emit_life_boundary(id, matchid, "start", reason))
		g_kscLifeOpen[id] = true
	else
		// Retry as a left-censored context baseline on the next zone poll.
		g_kscLifeBaselinePending = true
}

// DODX supplies this at the game-DLL's actual team transition. Do not infer a
// side from a later position sample: death/spectator gaps would otherwise make
// the derived interval claim a team the player no longer belonged to.
stock ksc_emit_team_membership(id, team, oldteam) {
	// ksc_buffer() already counts attempted on the path that reaches it, so only
	// the early returns count their own: pre-incrementing here as well made
	// attempted 2x enqueued and failed capture_authorization on every match.
	if (!ksc_enabled() || id < 1 || id > MAX_PLAYERS) {
		g_kscAttempted[KSC_EVENT_TEAM_MEMBERSHIP]++
		g_kscDroppedByType[KSC_EVENT_TEAM_MEMBERSHIP]++
		return
	}
	if (team == oldteam) {
		g_kscAttempted[KSC_EVENT_TEAM_MEMBERSHIP]++
		g_kscDroppedByType[KSC_EVENT_TEAM_MEMBERSHIP]++
		return
	}
	// DODX has a transient spectator value 3; the private protocol uses 0 for
	// all unassigned/non-playing states and only 1/2 for playing teams.
	if (team != 1 && team != 2)
		team = 0
	if (oldteam != 1 && oldteam != 2)
		oldteam = 0
	if (team == oldteam) {
		g_kscAttempted[KSC_EVENT_TEAM_MEMBERSHIP]++
		g_kscDroppedByType[KSC_EVENT_TEAM_MEMBERSHIP]++
		return
	}

	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half)) {
		g_kscAttempted[KSC_EVENT_TEAM_MEMBERSHIP]++
		g_kscDroppedByType[KSC_EVENT_TEAM_MEMBERSHIP]++
		return
	}
	new player_str[96]
	ksc_player_str(id, player_str, charsmax(player_str))
	new sequence = ksc_next_type_sequence(KSC_EVENT_TEAM_MEMBERSHIP)
	new Float:game_time = get_gametime()
	new line[KSC_BUF_LINE_LEN]
	formatex(line, charsmax(line),
		"^"%s^" triggered ^"team_membership^" (matchid ^"%s^") (half ^"%d^") (team ^"%d^") (old_team ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		player_str, matchid, half, team, oldteam, game_time, get_systime(), sequence)
	ksc_buffer(line, KSC_EVENT_TEAM_MEMBERSHIP)
}

public dod_client_changeteam(id, team, oldteam) {
	ksc_emit_team_membership(id, team, oldteam)
}

stock ksc_life_end(id, const reason[], &sequence_out = 0) {
	sequence_out = 0
	if (id < 1 || id > MAX_PLAYERS)
		return
	ksc_duel_sample(id)

	new matchid[64]
	dodx_get_match_id(matchid, charsmax(matchid))
	ksc_observe_life_context(matchid)

	// Emit an authoritative death even if its start raced the context baseline;
	// that is an honest left-censored life and is preferable to losing the end.
	ksc_emit_life_boundary(id, matchid, "end", reason, sequence_out)
	g_kscLifePhysicalAlive[id] = false
	g_kscLifeOpen[id] = false
}

// A context can become live after the clan-restart spawn has already fired.
// Baseline every connected+alive player exactly once on the empty->populated
// or changed-id edge. This runs even on maps with no objective entities.
stock ksc_sync_life_context() {
	new matchid[64]
	dodx_get_match_id(matchid, charsmax(matchid))
	ksc_observe_life_context(matchid)

	// Validate even on the empty-context branch below. Some teardown paths do
	// not fire match_end; this periodic check is what invalidates an already
	// confirmed producer half as soon as DODX clears or changes its id.
	if (g_kscProducerContextConfirmed) {
		new checked_matchid[64], checked_half
		ksc_event_context(checked_matchid, charsmax(checked_matchid), checked_half)
	}

	if (!matchid[0] || !g_kscLifeBaselinePending || !ksc_enabled())
		return

	new bool:all_queued = true
	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id) || !is_user_alive(id))
			continue

		g_kscLifePhysicalAlive[id] = true
		if (g_kscLifeOpen[id])
			continue

		if (ksc_emit_life_boundary(id, matchid, "start", "context_live"))
			g_kscLifeOpen[id] = true
		else
			all_queued = false
	}

	// A partial pass remains pending. Successfully queued slots are already open
	// and are skipped when the 0.5s poll retries the remainder.
	g_kscLifeBaselinePending = !all_queued
}

// Called from stats_logging.sma before recycled-slot state is cleared. AMXX's
// disconnect forward can no longer be trusted to report is_user_alive(), so
// use the spawn/death-tracked physical state instead.
stock ksc_on_disconnect(id) {
	if (id < 1 || id > MAX_PLAYERS || !g_kscLifePhysicalAlive[id])
		return

	new matchid[64]
	dodx_get_match_id(matchid, charsmax(matchid))
	ksc_observe_life_context(matchid)
	ksc_emit_life_boundary(id, matchid, "end", "disconnect")
	g_kscLifePhysicalAlive[id] = false
	g_kscLifeOpen[id] = false
}

// DODX forward. The only source for live scope state; there is no getter.
public dod_client_scope(id, value) {
	if (id < 1 || id > MAX_PLAYERS)
		return

	g_kscScoped[id] = value
}

// DODX forward. Feeds the enemy-damage matrix that ksc_on_death reads.
//
// Deliberately a separate hook from KTPMatchHandler's client_damage (which
// feeds the anti-cheat weapon timeline): stats capture must not inherit that
// system's dependency on the AC API being configured, which is known to fail on
// LAN deployments. AMXX dispatches the forward to every plugin implementing it,
// so the two coexist without interfering.
public client_damage(attacker, victim, damage, wpnindex, hitplace, TA) {
	if (!ksc_enabled())
		return

	if (attacker < 1 || attacker > MAX_PLAYERS)
		return
	if (victim < 1 || victim > MAX_PLAYERS)
		return

	// Ledger every hit -- self-damage and team hits included, unlike assist
	// attribution below. A ledger that silently dropped those couldn't answer
	// "how much friendly fire happened" or "how much self-damage from own
	// grenades", and the query layer can filter enemy-only when that's what a
	// consumer wants. attacker == victim is real (a player's own grenade).
	ksc_emit_damage(attacker, victim, damage, wpnindex, hitplace)

	// Enemy damage only from here down -- self-damage and team hits earn no
	// assist credit.
	if (attacker == victim || TA)
		return

	g_kscDmgTaken[victim][attacker] += damage
	g_kscLastEnemyAttacker[victim] = attacker
}

// DODX forward. "Since their last spawn" -- a fresh life starts from a clean
// row, so damage from a previous life can't carry over if a death was missed.
public dod_client_spawn(id) {
	ksc_clear_damage_row(id)
	g_kscDeployed[id] = 0
	// A respawn strips a held grenade through AmmoX before this forward runs,
	// which reads as a throw; withdraw it before forgetting the counts.
	ksc_grenade_throw_cancel(id)
	// Spawn resets ammo through AmmoX (an increase, never a throw); forget the
	// previous life's counts so a class change cannot read as a decrease.
	g_kscGrenAmmo[id][0] = -1
	g_kscGrenAmmo[id][1] = -1
	ksc_gun_reset_player(id)
	ksc_life_start(id, "spawn")
}

// ---------------------------------------------------------------------------
// Cap breaks
//
// A "break" is killing an enemy standing on a point their team is capturing.
// In DoD that is the only way to stop capture progress -- presence alone does
// not block a tick -- which is why it is a real skill signal worth recording.
//
// It cannot be decided at kill time. The engine applies a dead player's zone
// decrement 0.2-2.5s late (measured in production on KTPHudObserver, where an
// earlier one-shot snapshot caught under 20% of real breaks). So a kill on a
// contested point only QUEUES a candidate; the poll below credits it when the
// capping team's in-zone count actually falls.
//
// Deliberate simplification vs. KTPHudObserver: everything here stays in dodx
// objective/area index space. That plugin has to carry a DLL-index <-> dodx-
// index remap table, with hardcoded per-map exceptions, because it also
// consumes dod_control_point_captured (which reports a DLL index). Nothing
// here needs that hook -- a completed capture is detected from CA_owning_team
// changing, read in the same index space as everything else -- so the entire
// remap and its map-specific special cases drop out.

stock ksc_break_clear(f) {
	g_kscBreakCount[f] = 0
	g_kscBreakTeam[f]  = 0
	g_kscBreakBase[f]  = 0
}

stock ksc_break_clear_all() {
	for (new f = 0; f < g_kscFlagCount; f++)
		ksc_break_clear(f)
}

stock ksc_break_reset_boundary() {
	ksc_break_clear_all()
	g_kscLastRoundTime = -1.0
	g_kscBreakBaselineSuppressed = true
}

// The DODX clock projects from m_flRestartRoundTime as soon as a clan restart
// is scheduled, before the engine zeroes objective occupancies. That produces
// an authoritative upward rebase without depending on RoundState user messages
// (which are absent in all-bot Lane B). Once observed, suppress and clear break
// candidates for the whole projected countdown, then suppress one final poll
// at completion so its zeroed counts become the new baseline rather than a
// burst of phantom breaks.
stock bool:ksc_break_observe_round_clock() {
	new Float:current = dodx_get_round_time()
	if (current < 0.0) {
		// There is no safe way to distinguish an ordinary occupancy drop from
		// a round-reset collapse while the authoritative clock is unavailable.
		// Stay fail-closed on every poll, not just the first one: callers clear
		// all candidates and the per-flag loop below still refreshes the live
		// count baselines. Keeping suppression armed also makes recovery consume
		// one fresh baseline before break evaluation resumes.
		g_kscLastRoundTime = -1.0
		g_kscBreakBaselineSuppressed = true

		// Fail-closed is deliberate, but silent-forever is not: mp_timelimit 0
		// is a legitimate server setting that keeps this branch taken on every
		// poll, permanently disabling cap-break attribution with nothing in any
		// log. Announce a SUSTAINED unavailability once per episode; a valid
		// reading re-arms the diagnostic.
		if (g_kscRoundClockUnavailPolls >= 0
			&& ++g_kscRoundClockUnavailPolls >= KSC_ROUND_CLOCK_WARN_POLLS) {
			log_amx("[KTP-STATS] round clock unavailable for %d polls -- cap-break attribution is fail-closed until it returns (mp_timelimit 0 disables the half clock; see dodx_get_round_time)",
				KSC_ROUND_CLOCK_WARN_POLLS)
			g_kscRoundClockUnavailPolls = -1
		}
		return true
	}

	g_kscRoundClockUnavailPolls = 0

	new Float:limit = -1.0
	if (g_kscCvarTimelimit)
		limit = get_pcvar_float(g_kscCvarTimelimit) * 60.0

	// The native's countdown projection is mathematically above the nominal
	// limit until the scheduled restart target. Do not add a tolerance here:
	// even a small one can release suppression before objective counts reset.
	new bool:countdown = (limit > 0.0 && current > limit)
	new bool:rebased = (g_kscLastRoundTime >= 0.0 &&
		current > g_kscLastRoundTime + KSC_ROUND_REBASE_EPSILON)
	g_kscLastRoundTime = current

	if (rebased || countdown)
		g_kscBreakBaselineSuppressed = true

	new bool:suppress_now = g_kscBreakBaselineSuppressed
	if (g_kscBreakBaselineSuppressed && !countdown)
		g_kscBreakBaselineSuppressed = false

	return suppress_now
}

stock ksc_break_shift(f) {
	for (new i = 1; i < g_kscBreakCount[f]; i++) {
		g_kscBreakQ[f][i - 1]   = g_kscBreakQ[f][i]
		g_kscBreakVictim[f][i - 1] = g_kscBreakVictim[f][i]
		g_kscBreakTtl[f][i - 1] = g_kscBreakTtl[f][i]
	}

	g_kscBreakCount[f]--

	if (g_kscBreakCount[f] == 0)
		g_kscBreakTeam[f] = 0
}

// How many flags team `team` currently owns, from the same g_kscOwner[]
// state the completed-capture detector already maintains. A team reading 1
// here is one break/loss away from a capout -- the shared test behind both
// is_capout (on breaks) and is_last_flag_defense (on kills, further down).
stock ksc_team_flag_count(team) {
	new n = 0
	for (new f = 0; f < g_kscFlagCount; f++) {
		if (g_kscOwner[f] == team)
			n++
	}
	return n
}

// A team owning one flag is not enough to call a capout threat. Neutral or
// otherwise unaccounted-for flags make that inference false (observed live on
// dod_thunder2, where the old one-sided check marked every central-point break
// as a capout). Require a complete two-team partition: the defender owns this
// final flag and the attacker owns every other objective.
stock bool:ksc_is_full_capout_threat(defending_team) {
	if (g_kscFlagCount < 2)
		return false
	if (defending_team != KSC_TEAM_ALLIES && defending_team != KSC_TEAM_AXIS)
		return false

	new attacking_team = (defending_team == KSC_TEAM_ALLIES) ? KSC_TEAM_AXIS : KSC_TEAM_ALLIES
	if (ksc_team_flag_count(defending_team) != 1)
		return false
	if (ksc_team_flag_count(attacking_team) != g_kscFlagCount - 1)
		return false

	return true
}

stock ksc_normalize_owner(owner) {
	// DODX can expose an authored/unowned point as -1 during initialization.
	// The persisted contract uses the stable KTP team convention: 0=neutral,
	// 1=Allies, 2=Axis. Treat every non-team engine sentinel as neutral.
	if (owner == KSC_TEAM_ALLIES || owner == KSC_TEAM_AXIS)
		return owner
	return 0
}

stock ksc_read_owner(f) {
	// Ownership comes from the CONTROL POINT (CP_owner), not from the capture
	// area (CA_owning_team). The area is the trigger volume; its m_nOwningTeam
	// does not carry the map's authored ownership, so a flag a team holds at
	// spawn and is never forced off reads as neutral for the whole match --
	// 1,705 of 1,722 initial rows in production, and 400 of 400 on
	// dod_lennon5_b1, where the HUD reports two flags owned at spawn. That
	// understates every swing off a home flag (neutral->axis instead of
	// allies->axis), upstream of flag_swing, map_control, objective_pressure
	// and recap_speed.
	//
	// CP_owner alone is NOT enough, which is the 2026-09-10 correction to the
	// paragraph above. Measured on the first home-flag map played after the
	// #97/#99 rollout -- dod_armory_b6, match 1.3-6770-NY1 on NY SCRIM 1, a
	// server carrying both the current plugin and a 2.7.32+ module:
	//
	//   baseline half 1 @ gt=261.01   Allied First=0  Axis First=0
	//   baseline half 2 @ gt=77.00    Allied First=0  Axis First=0
	//   ... and neither flag appears in ANY transition row for the whole match
	//
	// while the map's own BSP authors point_default_owner=1 on Allied First
	// and =2 on Axis First (verified by dumping the shipped .bsp), and dodx's
	// cp_index order matches ours exactly (so this is not an index-space
	// mismatch). The two flags were never captured, and CP_owner read neutral
	// for both, start to finish.
	//
	// The engine's m_iTeam -- which CP_owner reads -- carries the CURRENT
	// holder, and is 0 for a control point that no team has taken since the
	// last reset. The map's authored owner lives in m_iDefaultOwner, which
	// dodx exposes separately as CP_default_owner. A flag that opens owned and
	// is never contested therefore reads 0 forever on CP_owner while the game
	// itself renders it owned. The same blind spot is visible in the HUD
	// observer, which reads CP_owner the same way and also reports neutral at
	// spawn on these maps.
	//
	// So: resolve the two. CP_owner wins whenever it names a real team, and
	// keeps winning once it ever has (g_kscFlagOwnerSeen) -- including a later
	// legitimate drop back to neutral, which is a real state a contested flag
	// reaches (dod_armory_b6's Warehouse does exactly that at gt=1139.56).
	// Only a flag the engine has never reported a holder for falls back to the
	// authored default, which is precisely the case CP_owner cannot express.
	new raw = ksc_normalize_owner(dodx_objective_get_data(f, CP_owner))
	if (raw != 0) {
		if (f >= 0 && f < KSC_MAX_FLAGS)
			g_kscFlagOwnerSeen[f] = true
		return raw
	}

	if (f >= 0 && f < KSC_MAX_FLAGS
		&& !g_kscFlagOwnerSeen[f]
		&& g_kscFlagDefaultOwner[f] != 0)
		return g_kscFlagDefaultOwner[f]

	return 0
}

// CP_default_owner for one flag, normalized to the KTP team convention. Read
// through the same guard as every other dodx objective read; a module without
// the BSP default-owner seed returns 0 here for every flag, which turns the
// fallback in ksc_read_owner into a no-op rather than a wrong answer.
stock ksc_read_default_owner(f) {
	return ksc_normalize_owner(dodx_objective_get_data(f, CP_default_owner))
}

// Re-read the authored defaults and drop the "engine has named a holder"
// latch. Called wherever an ownership baseline is (re-)armed: at
// controlpoints_init for a new map, and at each baseline emission, which is
// what a half boundary and a post-restart re-baseline both come through. The
// latch MUST clear there -- a flag captured in half 1 is returned to its
// authored owner by the round-restart cascade, and CP_owner goes back to
// reading 0 for it, so a latch left set from the previous half would report
// that restored flag as neutral for the whole of the next one.
stock ksc_refresh_flag_defaults() {
	for (new f = 0; f < g_kscFlagCount && f < KSC_MAX_FLAGS; f++) {
		g_kscFlagDefaultOwner[f] = ksc_read_default_owner(f)
		g_kscFlagOwnerSeen[f] = false
	}
}

// ---------------------------------------------------------------------------
// Factual objective-attempt lifecycle
//
// This is deliberately a state ledger, not a judgement. DODX exposes only
// aggregate team occupancy, so there is no participant list and no attempt to
// infer who walked off or was killed. `capture_stopped` means only that the
// area stopped reporting the same active capture. `context_reset` is reserved
// for a producer/map boundary for which the old match/half was cached safely.

stock ksc_objective_clear(f) {
	g_kscAttemptActive[f] = false
	g_kscAttemptId[f] = 0
	g_kscAttemptTeam[f] = 0
	g_kscAttemptOwnerBefore[f] = 0
	g_kscAttemptAllies[f] = 0
	g_kscAttemptAxis[f] = 0
	g_kscAttemptMatchId[f][0] = 0
	g_kscAttemptHalf[f] = 0
	g_kscAttemptPeak[f] = 0
}

// Cap progress for flag f as an integer percent of timetocap elapsed.
// progress = -1 when the point has no capture area (every CA_ read is 0 there).
stock ksc_cap_progress(f, &Float:timetocap, &progress) {
	// DODX_OnChangelevel clears the CP array before the map does, so from there
	// until the next DODX_InitCPFromEntities every index is out of range and
	// dodx_area_get_data raises a native error that halts the executing public.
	// Ask the live count, not g_kscFlagCount -- that still holds the old map's.
	if (dodx_objectives_get_num() <= 0) {
		timetocap = 0.0
		progress = -1
		return
	}
	// CA_timetocap is m_nCapTime, an int cell (unlike CA_time_remaining, which
	// the module returns through amx_ftoc). A Float: cast read the integer's
	// bits as a float and every 1.23.1 attempt row carried 0.0 / progress 0.
	timetocap = float(dodx_area_get_data(f, CA_timetocap))
	if (timetocap <= 0.0) {
		progress = -1
		return
	}
	new Float:remaining = Float:dodx_area_get_data(f, CA_time_remaining)
	if (remaining < 0.0) remaining = 0.0
	if (remaining > timetocap) remaining = timetocap
	progress = floatround(100.0 * (1.0 - remaining / timetocap))
}

stock bool:ksc_emit_objective_attempt(const kind[], f, attempt_id,
		capturing_team, owner_before, allies_in_zone, axis_in_zone,
		const stop_reason[], const matchid[], half, &event_sequence) {
	if (!matchid[0] || half <= 0)
		return false

	new mapname[32], line[KSC_BUF_LINE_LEN]
	get_mapname(mapname, charsmax(mapname))
	new wire_kind[16], wire_matchid[64], wire_map[32]
	new wire_flag_name[32], wire_stop_reason[24]
	ksc_wire_sanitize(kind, wire_kind, charsmax(wire_kind))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	ksc_wire_sanitize(g_kscFlagName[f], wire_flag_name, charsmax(wire_flag_name))
	ksc_wire_sanitize(stop_reason, wire_stop_reason, charsmax(wire_stop_reason))
	event_sequence = ksc_next_type_sequence(KSC_EVENT_OBJECTIVE_ATTEMPT)
	new wire_attempt_id = attempt_id ? attempt_id : event_sequence

	// Wave 1 (§3.1/§3.9): how far the cap got, and where the half clock was.
	// progress -1 = no capture area on this point (control points without an
	// area read 0 for every CA_ key), never 0, so "no area" and "0%" stay apart.
	new Float:timetocap, progress
	ksc_cap_progress(f, timetocap, progress)

	formatex(line, charsmax(line),
		"KTP_OBJECTIVE_ATTEMPT (kind ^"%s^") (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (attempt_id ^"%d^") (flag_index ^"%d^") (flag_name ^"%s^") (capturing_team ^"%d^") (owner_before ^"%d^") (allies_in_zone ^"%d^") (axis_in_zone ^"%d^") (stop_reason ^"%s^") (progress ^"%d^") (peak_progress ^"%d^") (timetocap ^"%.1f^") (round_time_left ^"%.1f^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		wire_kind, wire_matchid, half, wire_map, wire_attempt_id, f,
		wire_flag_name, capturing_team, owner_before,
		allies_in_zone, axis_in_zone, wire_stop_reason,
		progress, g_kscAttemptPeak[f], timetocap, dodx_get_round_time(),
		get_gametime(), get_systime(), event_sequence)

	return ksc_buffer(line, KSC_EVENT_OBJECTIVE_ATTEMPT)
}

stock ksc_objective_start(f, team, owner, allies, axis,
		const matchid[], half) {
	new sequence = 0
	if (!ksc_emit_objective_attempt("start", f, 0, team, owner,
			allies, axis, "", matchid, half, sequence))
		return

	g_kscAttemptActive[f] = true
	g_kscAttemptId[f] = sequence
	g_kscAttemptTeam[f] = team
	g_kscAttemptOwnerBefore[f] = owner
	g_kscAttemptAllies[f] = allies
	g_kscAttemptAxis[f] = axis
	copy(g_kscAttemptMatchId[f], charsmax(g_kscAttemptMatchId[]), matchid)
	g_kscAttemptHalf[f] = half
}

stock bool:ksc_objective_finish(f, const kind[], const stop_reason[], allies, axis) {
	if (!g_kscAttemptActive[f])
		return true

	new sequence = 0
	if (!ksc_emit_objective_attempt(kind, f, g_kscAttemptId[f],
			g_kscAttemptTeam[f], g_kscAttemptOwnerBefore[f], allies, axis,
			stop_reason, g_kscAttemptMatchId[f], g_kscAttemptHalf[f], sequence))
		return false

	ksc_objective_clear(f)
	return true
}

stock ksc_objective_reset_all(bool:emit_context_reset) {
	for (new f = 0; f < KSC_MAX_FLAGS; f++) {
		if (!g_kscAttemptActive[f])
			continue

		// An open attempt always cached the context that admitted its start.
		// Map-load init can run before log_message is reliable, so its caller
		// requests a silent reset instead of fabricating a terminal marker.
		if (emit_context_reset) {
			new sequence = 0
			ksc_emit_objective_attempt("stop", f, g_kscAttemptId[f],
				g_kscAttemptTeam[f], g_kscAttemptOwnerBefore[f],
				g_kscAttemptAllies[f], g_kscAttemptAxis[f], "context_reset",
				g_kscAttemptMatchId[f], g_kscAttemptHalf[f], sequence)
		}

		// A boundary is terminal even when the bounded buffer reports a drop;
		// health exposes that loss and stale state must never cross contexts.
		ksc_objective_clear(f)
	}
}

stock ksc_objective_observe(f, owner, is_capping, capturing_team, allies, axis) {
	new matchid[64], half
	new bool:have_context = ksc_event_context(matchid, charsmax(matchid), half)
	new active_occupancy = (capturing_team == KSC_TEAM_ALLIES) ? allies : axis
	new bool:valid_capture = have_context && is_capping &&
		(capturing_team == KSC_TEAM_ALLIES || capturing_team == KSC_TEAM_AXIS) &&
		capturing_team != owner && active_occupancy > 0

	if (!g_kscAttemptActive[f]) {
		if (valid_capture)
			ksc_objective_start(f, capturing_team, owner, allies, axis, matchid, half)
		return
	}

	g_kscAttemptAllies[f] = allies
	g_kscAttemptAxis[f] = axis
	if (is_capping) {
		new Float:ttc, pct
		ksc_cap_progress(f, ttc, pct)
		if (pct > g_kscAttemptPeak[f]) g_kscAttemptPeak[f] = pct
	}

	// Completion is intentionally narrow: only an ownership change to the team
	// latched by the start event qualifies.
	if (owner == g_kscAttemptTeam[f] && owner != g_kscAttemptOwnerBefore[f]) {
		ksc_objective_finish(f, "complete", "", allies, axis)
		return
	}

	if (!have_context) {
		// ksc_event_context already closes reliably stamped old context on a
		// confirmed mismatch. A never-confirmed/unstampable state is cleared
		// silently rather than assigning it to the new context.
		ksc_objective_clear(f)
		return
	}

	if (!valid_capture) {
		// An unrelated ownership flip is a reset, not evidence that the active
		// team simply stopped capturing.
		if (owner != g_kscAttemptOwnerBefore[f])
			ksc_objective_finish(f, "stop", "context_reset", allies, axis)
		else
			ksc_objective_finish(f, "stop", "capture_stopped", allies, axis)
		return
	}

	if (capturing_team != g_kscAttemptTeam[f]) {
		// Team flip is two factual edges in order: stop old, then start new.
		if (ksc_objective_finish(f, "stop", "capture_stopped", allies, axis))
			ksc_objective_start(f, capturing_team, owner, allies, axis, matchid, half)
	}
}

// Compact ownership timeline. One baseline row per flag when a KTP match
// context first becomes available, then one row only when the owner changes.
// This makes hold intervals reconstructable without polling ownership into
// the database every five seconds. Positions remain the independently sampled
// stream that is joined to these intervals in the analytics layer.
stock ksc_emit_flag_state(f, owner, is_initial) {
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return

	new mapname[32]
	get_mapname(mapname, charsmax(mapname))

	// Direct from the repeating zone task, not a player postthink callback.
	// These lines are rare and their ordering relative to KTP_MATCH_START /
	// KTP_ROUND_FREEZE matters, so do not hold them in the five-second buffer.
	ksc_flush()
	new sequence = ksc_next_type_sequence(KSC_EVENT_FLAG_STATE)
	g_kscAttempted[KSC_EVENT_FLAG_STATE]++
	g_kscEnqueued[KSC_EVENT_FLAG_STATE]++
	log_message("KTP_FLAG_STATE (map ^"%s^") (flag_index ^"%d^") (flag_name ^"%s^") (owner ^"%d^") (initial ^"%d^") (game_time ^"%.2f^") (round_time_left ^"%.1f^") (matchid ^"%s^") (half ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^")",
		mapname, f, g_kscFlagName[f], owner, is_initial, get_gametime(), dodx_get_round_time(),
		matchid, half, sequence, get_systime())
	g_kscEmitted[KSC_EVENT_FLAG_STATE]++
}

stock ksc_ensure_ownership_baseline() {
	new matchid[64]
	dodx_get_match_id(matchid, charsmax(matchid))

	if (!matchid[0]) {
		// Detect a later empty -> populated transition even if the next half
		// reuses the same match id.
		g_kscOwnershipMatchId[0] = 0
		g_kscOwnershipBaselinePending = true
		return
	}

	if (!equal(matchid, g_kscOwnershipMatchId))
		g_kscOwnershipBaselinePending = true

	if (!g_kscOwnershipBaselinePending)
		return

	copy(g_kscOwnershipMatchId, charsmax(g_kscOwnershipMatchId), matchid)
	// Re-emit the static coordinates only after DODX confirms the same match
	// context. The match-start forward can precede that write by a frame, so its
	// eager attempt is useful but not sufficient for a sequenced health record.
	for (new f = 0; f < g_kscFlagCount; f++)
		ksc_emit_flag_position(f)
	// Same reason as controlpoints_init: re-read the authored defaults and drop
	// the seen-a-holder latch before the baseline reads, so a flag the restart
	// cascade just handed back to its owner is reported as owned rather than
	// carrying the previous half's latch.
	ksc_refresh_flag_defaults()
	for (new f = 0; f < g_kscFlagCount; f++) {
		// Refresh immediately before the baseline. If a round reset happened
		// between polls, emitting the cached pre-reset owner followed by a
		// same-tick correction would create a false zero-length interval.
		g_kscOwner[f] = ksc_read_owner(f)
		ksc_emit_flag_state(f, g_kscOwner[f], 1)
	}

	g_kscOwnershipBaselinePending = false
}

stock ksc_emit_break(f, breaker, victim, contester_count) {
	if (breaker < 1 || breaker > MAX_PLAYERS)
		return
	if (!is_user_connected(breaker))
		return

	new breaker_str[96], line[KSC_BUF_LINE_LEN]
	ksc_player_str(breaker, breaker_str, charsmax(breaker_str))

	// Where the breaker was standing. doEvent_PlayerAction reads a `position`
	// property into pos_x/y/z, so this needs no daemon change -- and it is what
	// later lets the query layer work out WHICH point was broken, since the
	// flag name in the line itself is discarded.
	new pos[40]
	new bool:have_pos = ksc_origin_str(breaker, pos, charsmax(pos))

	// Break-context phase: was the capping team's push big (contester_count,
	// the in-zone count just before this break), how close to completing was
	// it (time_remaining -- lower is more "clutch"), and did this break save
	// the defending team from a capout (they'd be down to 0 flags had the cap
	// finished, i.e. they own exactly 1 right now: this one).
	// Same cleared-CP-array guard as ksc_cap_progress. 0.0 is what a point with
	// no capture area reads, not a sentinel: break_context's daemon parser takes
	// non-negative only, so -1.0 would land as KTP_BAD_PROPERTY rather than NULL.
	new Float:time_remaining
	if (dodx_objectives_get_num() > 0)
		time_remaining = Float:dodx_area_get_data(f, CA_time_remaining)
	new defending_team = (g_kscBreakTeam[f] == KSC_TEAM_ALLIES) ? KSC_TEAM_AXIS : KSC_TEAM_ALLIES
	new is_capout = ksc_is_full_capout_threat(defending_team) ? 1 : 0
	new producer_matchid[64], producer_half
	new bool:untracked
	new bool:tracked = ksc_optional_event_context(
		producer_matchid, charsmax(producer_matchid), producer_half, untracked)
	if (!tracked && !untracked)
		return
	new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_BREAK) : 0
	new event_epoch = get_systime()
	new Float:game_time = get_gametime()

	// Single-player action shape. Requires an hlstats_Actions row for
	// game='dod', code='cap_break' with for_PlayerActions='1'.
	//
	// The (flag "...") property is log-only for now: doEvent_PlayerAction
	// stores playerId/actionId/reward/position and drops unrecognised
	// properties, so which point was broken is not persisted through THIS
	// line. contester_count/time_remaining/is_capout land instead via a
	// follow-up break_context marker (ksc_emit_break_context, below), same
	// buffer-then-daemon-UPDATE technique frag_context uses on Frags.
	if (have_pos)
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"cap_break^" (flag ^"%s^") (flag_index ^"%d^") (position ^"%s^") (matchid ^"%s^") (half ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^")",
			breaker_str, g_kscFlagName[f], f, pos, producer_matchid,
			producer_half, sequence, event_epoch, game_time)
	else
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"cap_break^" (flag ^"%s^") (flag_index ^"%d^") (matchid ^"%s^") (half ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^")",
			breaker_str, g_kscFlagName[f], f, producer_matchid,
			producer_half, sequence, event_epoch, game_time)

	ksc_buffer_event(line, KSC_EVENT_BREAK, tracked)
	ksc_emit_break_context(breaker, victim, f, contester_count, time_remaining, is_capout)
}

// Follow-up marker for the cap_break line just buffered above. Same
// technique as frag_context/headshot_kill: the daemon flushes PlayerActions,
// then UPDATEs the most recent matching row by (playerId, actionId) rather
// than this being a second independent event.
stock ksc_emit_break_context(breaker, victim, flag_index, contester_count, Float:time_remaining, is_capout) {
	new breaker_str[96], line[KSC_BUF_LINE_LEN]
	ksc_player_str(breaker, breaker_str, charsmax(breaker_str))
	new victim_str[96]
	if (victim >= 1 && victim <= MAX_PLAYERS && is_user_connected(victim))
		ksc_player_str(victim, victim_str, charsmax(victim_str))
	else
		copy(victim_str, charsmax(victim_str), "-")
	new producer_matchid[64], producer_half
	new bool:untracked
	new bool:tracked = ksc_optional_event_context(
		producer_matchid, charsmax(producer_matchid), producer_half, untracked)
	if (!tracked && !untracked)
		return
	new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_BREAK) : 0

	formatex(line, charsmax(line),
		"^"%s^" triggered ^"break_context^" (victim ^"%s^") (flag ^"%s^") (flag_index ^"%d^") (contester_count ^"%d^") (time_remaining ^"%.1f^") (is_capout ^"%d^") (matchid ^"%s^") (half ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^")",
		breaker_str, victim_str, g_kscFlagName[flag_index], flag_index, contester_count,
		time_remaining, is_capout, producer_matchid, producer_half, sequence,
		get_systime(), get_gametime())

	ksc_buffer_event(line, KSC_EVENT_BREAK, tracked)
}

// The area API exposes aggregate team counts, not per-player membership, so
// the flag a death belongs to has to be inferred. Ask whether the victim was
// INSIDE the zone rather than how near the flag prop they were: a prop can sit
// thousands of units from its own zone, so any prop-anchored radius is wrong on
// some map however it is tuned.
//
// Box-vs-box, not point-in-box -- GoldSrc decides zone membership by bbox
// overlap, so a point test would reject players the engine counts as in-zone.
stock ksc_break_flag_for_victim(victim, victim_team) {
	new Float:vmin[3], Float:vmax[3]
	if (!dodx_get_user_bounds(victim, vmin, vmax))
		return -1

	new best_flag = -1
	new Float:best_d2 = 0.0

	for (new f = 0; f < g_kscFlagCount; f++) {
		// A capture can begin between the 0.2-second zone poll and this death.
		// Candidate selection must use the engine's current area state; the
		// delayed poll still requires a real count drop before crediting it.
		if (!dodx_area_get_data(f, CA_is_capturing) ||
			dodx_area_get_data(f, CA_capturing_team) != victim_team)
			continue

		// Returns 0 on a missing, freed or zero-volume area -- a flag that cannot
		// answer is skipped, never silently matched.
		new Float:zmin[3], Float:zmax[3]
		if (!dodx_area_get_bounds(f, zmin, zmax))
			continue

		if (vmax[0] < zmin[0] || vmin[0] > zmax[0]) continue
		if (vmax[1] < zmin[1] || vmin[1] > zmax[1]) continue
		if (vmax[2] < zmin[2] || vmin[2] > zmax[2]) continue

		// Zones can overlap. Nearest zone centre orders the survivors; it never
		// admits or rejects one, so it is a tie-break and not a threshold.
		new Float:dx = ((vmin[0] + vmax[0]) - (zmin[0] + zmax[0])) * 0.5
		new Float:dy = ((vmin[1] + vmax[1]) - (zmin[1] + zmax[1])) * 0.5
		new Float:d2 = (dx * dx) + (dy * dy)

		if (best_flag < 0 || d2 < best_d2) {
			best_d2 = d2
			best_flag = f
		}
	}

	return best_flag
}

// DeathMsg is the no-Damage fallback for world/suicide deaths. Its DODX
// client_death dispatch has degraded TK=0 semantics, and the documented 33ms
// Damage/DeathMsg race can put a real teamkill on that path. Reconstruct the
// same-team fact while both slots are still live so neither break attribution
// nor the Frags-only context marker trusts that lossy bit alone.
stock bool:ksc_effective_teamkill(killer, victim, TK) {
	if (TK)
		return true
	if (killer < 1 || killer > MAX_PLAYERS ||
			victim < 1 || victim > MAX_PLAYERS || killer == victim)
		return false
	if (!is_user_connected(killer) || !is_user_connected(victim))
		return false

	new killer_team = get_user_team(killer)
	if (killer_team != KSC_TEAM_ALLIES && killer_team != KSC_TEAM_AXIS)
		return false

	return killer_team == get_user_team(victim)
}

// Called from ksc_on_death. A kill only becomes a break if the victim's team
// was mid-capture somewhere and their in-zone count then drops.
stock ksc_queue_break_candidate(killer, victim, bool:teamkill) {
	if (!ksc_enabled())
		return
	if (teamkill || killer == victim)
		return
	if (killer < 1 || killer > MAX_PLAYERS || !is_user_connected(killer))
		return
	if (victim < 1 || victim > MAX_PLAYERS)
		return

	new vt = get_user_team(victim)
	if (vt != KSC_TEAM_ALLIES && vt != KSC_TEAM_AXIS)
		return

	new f = ksc_break_flag_for_victim(victim, vt)
	if (f < 0)
		return

	if (g_kscBreakCount[f] > 0 && g_kscBreakTeam[f] != vt) {
		// Capping team flipped while the previous team's queue was still
		// draining. The flip means that cap already stopped, so those
		// candidates are stale -- re-latch rather than drop the fresh one.
		ksc_break_clear(f)
	}

	if (g_kscBreakCount[f] == 0) {
		// Baseline is min(live read, last poll's cache). The live read can
		// already include an earlier victim's late decrement; the cache can
		// miss a sub-poll voluntary walk-off. The lower never over-credits.
		new fresh = dodx_area_get_data(f,
			(vt == KSC_TEAM_ALLIES) ? CA_num_allies : CA_num_axis)
		new cached = (vt == KSC_TEAM_ALLIES) ? g_kscPrevAllies[f] : g_kscPrevAxis[f]

		g_kscBreakTeam[f] = vt
		g_kscBreakBase[f] = (fresh < cached) ? fresh : cached
	}

	if (g_kscBreakCount[f] < KSC_BREAK_QUEUE_MAX) {
		new q = g_kscBreakCount[f]
		g_kscBreakQ[f][q]   = killer
		g_kscBreakVictim[f][q] = victim
		g_kscBreakTtl[f][q] = KSC_BREAK_WINDOW
		g_kscBreakCount[f]++
	}
}

public ksc_zone_poll_task() {
	// Match-context transition detection must not depend on a map having flags.
	// It also deliberately precedes the capture kill switch's early return so
	// an empty context always resets the pending baseline/open-life state.
	ksc_sync_life_context()
	ksc_gun_poll()

	if (!ksc_enabled()) {
		// The runtime kill switch is also a capture-state boundary. Never let
		// a queued candidate or an old count baseline survive a disabled
		// restart and drain when capture is enabled again.
		ksc_break_clear_all()
		ksc_objective_reset_all(false)
		ksc_grenade_cache_clear_all()
		g_kscBreakBaselineSuppressed = true
		return
	}
	// Deploy edges and the grenade-ammo fallback do not depend on the map
	// having flags.
	ksc_player_state_poll()
	ksc_grenade_ammo_poll()
	if (g_kscFlagCount <= 0)
		return

	ksc_ensure_ownership_baseline()

	// This runs before any per-flag count-drop processing. During a restart the
	// loop still refreshes owner/capping/count caches, but pending killers are
	// empty and break evaluation is explicitly suppressed for this baseline.
	new bool:suppress_breaks = ksc_break_observe_round_clock()
	// The engine only restores authored flag ownership on the round-restart
	// cascade ("the gap is map load -> first restart", moduleconfig.cpp), so a
	// baseline taken before that reads neutral for every point no matter which
	// property it reads. Re-take it once, on the first poll after the restart
	// ends, so the is_initial row states real ownership instead of asserting
	// neutral -- and so the correction lands as a baseline rather than as a
	// burst of ownership "changes" that carry no capture behind them.
	if (suppress_breaks) {
		g_kscOwnershipRebaselineArmed = true
	} else if (g_kscOwnershipRebaselineArmed) {
		g_kscOwnershipRebaselineArmed = false
		g_kscOwnershipBaselinePending = true
	}
	if (suppress_breaks) {
		ksc_break_clear_all()
		// A restart/countdown invalidates the old capture-area state just as
		// authoritatively as it invalidates break candidates. Close any active
		// attempt against its cached old context, then suppress all lifecycle
		// starts/completions until the fresh-baseline poll has been consumed.
		ksc_objective_reset_all(true)
	}

	for (new f = 0; f < g_kscFlagCount; f++) {
		new ac = dodx_area_get_data(f, CA_num_allies)
		new xc = dodx_area_get_data(f, CA_num_axis)
		if (ac < 0) ac = 0
		if (xc < 0) xc = 0
		if (ac > MAX_PLAYERS) ac = MAX_PLAYERS
		if (xc > MAX_PLAYERS) xc = MAX_PLAYERS

		// A completed capture is not a break: ownership flipping means the cap
		// succeeded, so the cappers leaving afterwards must not be credited to
		// whoever last got a kill there. Also covers the round-restart cascade,
		// which flips every point back to its default owner.
		new owner = ksc_read_owner(f)
		if (owner != g_kscOwner[f]) {
			g_kscOwner[f] = owner
			ksc_break_clear(f)
			ksc_emit_flag_state(f, owner, 0)
		}

		new is_capping = dodx_area_get_data(f, CA_is_capturing)
		new capturing_team = is_capping ? dodx_area_get_data(f, CA_capturing_team) : 0
		g_kscCapTeam[f] = capturing_team
		if (!suppress_breaks)
			ksc_objective_observe(f, owner, is_capping, capturing_team, ac, xc)

		if (!suppress_breaks && g_kscBreakCount[f] > 0) {
			new bt = g_kscBreakTeam[f]
			new now_count = (bt == KSC_TEAM_ALLIES) ? ac : xc

			if (now_count > g_kscBreakBase[f]) {
				// Someone joined the point. Re-anchor: a player who arrives and
				// later leaves is not a break.
				g_kscBreakBase[f] = now_count
			} else if (now_count < g_kscBreakBase[f]) {
				new drops = g_kscBreakBase[f] - now_count
				// Captured before the loop below starts shifting g_kscBreakBase[f]
				// down -- the capping team's in-zone count just before this break,
				// i.e. how big the push being repelled was.
				new contester_count = g_kscBreakBase[f]

				while (drops > 0 && g_kscBreakCount[f] > 0) {
					ksc_emit_break(f, g_kscBreakQ[f][0], g_kscBreakVictim[f][0], contester_count)
					ksc_break_shift(f)
					drops--
				}

				g_kscBreakBase[f] = now_count
			}

			// Age out candidates whose window elapsed: their victim never
			// produced a count drop, so the kill was off the point.
			for (new q = 0; q < g_kscBreakCount[f]; q++)
				g_kscBreakTtl[f][q]--

			while (g_kscBreakCount[f] > 0 && g_kscBreakTtl[f][0] <= 0)
				ksc_break_shift(f)
		}

		g_kscPrevAllies[f] = ac
		g_kscPrevAxis[f]   = xc
	}
}

public controlpoints_init() {
	// This forward fires too early for reliable log_message output. Normal
	// plugin/match teardown already emitted context_reset where possible; clear
	// any residual state silently rather than stamping it onto the new map.
	ksc_objective_reset_all(false)
	ksc_grenade_cache_clear_all()
	g_kscFlagCount = dodx_objectives_get_num()
	g_kscOwnershipBaselinePending = true
	g_kscOwnershipMatchId[0] = 0
	g_kscLastRoundTime = -1.0
	g_kscBreakBaselineSuppressed = true

	// Permanent, low-noise: controlpoints_init's own doc contract is "called
	// AFTER map control point data is initialized", but dodx_objectives_get_num()
	// documents "0 if not yet initialized" as a real return value, not just a
	// theoretical one -- so a silent 0 here is a genuinely different failure
	// than the forward never firing at all, and this is the cheap way to tell
	// them apart if flag positions ever go missing again.
	log_amx("[KTP-STATS] controlpoints_init fired, dodx_objectives_get_num()=%d", g_kscFlagCount)

	if (g_kscFlagCount > KSC_MAX_FLAGS)
		g_kscFlagCount = KSC_MAX_FLAGS
	if (g_kscFlagCount < 0)
		g_kscFlagCount = 0

	// Authored defaults first: ksc_read_owner below falls back to them, so a
	// stale table here would make the map's very first ownership reading wrong
	// in exactly the case the fallback exists to fix.
	ksc_refresh_flag_defaults()

	for (new f = 0; f < g_kscFlagCount; f++) {
		new raw_flag_name[32]
		dodx_objective_get_data(f, CP_name, raw_flag_name, charsmax(raw_flag_name))
		ksc_wire_sanitize(raw_flag_name, g_kscFlagName[f], charsmax(g_kscFlagName[]))
		if (!g_kscFlagName[f][0])
			formatex(g_kscFlagName[f], charsmax(g_kscFlagName[]), "flag_%d", f)

		g_kscOwner[f]      = ksc_read_owner(f)
		g_kscCapTeam[f]    = 0
		g_kscPrevAllies[f] = 0
		g_kscPrevAxis[f]   = 0
		ksc_break_clear(f)
	}

	new zones_ok = 0
	new Float:zmn[3], Float:zmx[3]
	for (new f = 0; f < g_kscFlagCount; f++)
		if (dodx_area_get_bounds(f, zmn, zmx))
			zones_ok++
	// Loud at map start beats finding it as missing rows a season later: a flag
	// with no usable zone can never report a cap break.
	log_amx("[KTP-STATS] cap-break zones usable on %d of %d flag(s)", zones_ok, g_kscFlagCount)

	// Deferred, not emitted here -- found live, with a diagnostic build, not
	// guessed: controlpoints_init fires with correct data (right flag count,
	// right names, right owners, right x/y -- all confirmed by instrumenting
	// every step) and log_message() returns normally, but nothing it writes
	// ever reaches the game log at this exact point in map load. log_amx()
	// calls made in the SAME forward, at the SAME moment, land fine, so this
	// isn't a dead plugin or a dead forward -- just log_message()'s specific
	// path being unready this early under ReHLDS extension mode, the same
	// class of early-init unreliability stats_logging.sma's own plugin_cfg
	// comment already documents for set_task (~10% failure rate calling it
	// from plugin_init instead of plugin_cfg). Same fix shape: don't call
	// the unreliable-this-early thing synchronously from this forward: queue
	// a one-shot task and call it slightly later instead, by which point
	// every other early-init marker in this codebase is already reliable.
	// The data being emitted (g_kscFlagName/g_kscFlagCount) is cached above
	// already, so the delayed task has nothing left to look up.
	//
	// The map-change task clear runs before dodx fires this forward, so this arm
	// survives as ksc_cfg()'s does; the remove-before-set keeps them to one task.
	// Keep this one for dodx's post-plugin_cfg InitObj re-fire.
	g_kscFlagPosPending = true
	ksc_arm_flag_positions()
}

public ksc_flag_positions_task() {
	if (!g_kscFlagPosPending || g_kscFlagCount <= 0)
		return

	g_kscFlagPosPending = false

	for (new f = 0; f < g_kscFlagCount; f++)
		ksc_emit_flag_position(f)

	// controlpoints_init's diagnostic proved the forward fired and nothing proved
	// the emit did, so the halves sat in two log files and went uncompared.
	log_amx("[KTP-STATS] flag positions emitted for %d flag(s)", g_kscFlagCount)

	// The module resolves control-point identity ~2 s after map load and only
	// re-fires controlpoints_init if that CHANGES the order, so the rows above
	// carry identity_resolved=0 on most maps (888 of 1008 fleet rows on
	// 2026-09-18). One idempotent re-upsert after the resolve fixes the
	// snapshot; the daemon's ON DUPLICATE KEY UPDATE takes the later values.
	if (!dodx_cp_identity_resolved()) {
		remove_task(KSC_TASK_FLAG_POSITIONS_RETRY)
		set_task(KSC_FLAG_POS_RETRY_SECS, "ksc_flag_positions_retry_task", KSC_TASK_FLAG_POSITIONS_RETRY)
	}
}

public ksc_flag_positions_retry_task() {
	if (g_kscFlagCount <= 0)
		return
	for (new f = 0; f < g_kscFlagCount; f++)
		ksc_emit_flag_position(f)
	log_amx("[KTP-STATS] flag positions re-emitted after identity resolve (resolved=%d)", dodx_cp_identity_resolved())
}

// Static per-map fact, fired once per map load (this fires on every map
// load including warmup/halftime reloads, not once per server lifetime --
// harmless, since the daemon side keys on (server, map, flag_index) and
// idempotently upserts). Unbuffered/direct log_message, matching the
// KTP_MATCH_* markers' shape (a bare marker word, no player string) rather
// than ksc_buffer -- these are rare (a handful per map load), not
// per-kill-volume, so there is nothing to batch.
//
// CP_origin_x/CP_origin_y only -- dodx.inc exposes no CP_origin_z, so flag
// position is 2D. That is what last-flag-defense's proximity check (below)
// compares against too, for consistency.
stock ksc_emit_flag_position(f) {
	new x = dodx_objective_get_data(f, CP_origin_x)
	new y = dodx_objective_get_data(f, CP_origin_y)
	new mapname[32]
	get_mapname(mapname, charsmax(mapname))

	new bool:had_candidate = g_kscProducerMatchId[0] && g_kscProducerHalf != 0
	new matchid[64], half, sequence = 0
	new bool:tracked = ksc_event_context(matchid, charsmax(matchid), half)
	if (!tracked) {
		// Map-load coordinates remain useful global metadata before any candidate.
		// Once a MatchHandler candidate exists, however, no flag-position marker
		// may leak before exact DODX equality activates that half.
		if (had_candidate || !g_kscAllowUntrackedEvents)
			return
		copy(matchid, charsmax(matchid), "-")
	} else {
		// A direct metadata record must follow every older buffered sequence.
		ksc_flush()
		sequence = ksc_next_type_sequence(KSC_EVENT_FLAG_POSITION)
		g_kscAttempted[KSC_EVENT_FLAG_POSITION]++
		g_kscEnqueued[KSC_EVENT_FLAG_POSITION]++
	}

	// Wave 1 (§3.8): what the map authored for this flag, read from the module
	// rather than inferred from play. identity_resolved says whether dodx has
	// this array in the DLL's index space -- the per-server module detector.
	log_message("KTP_FLAG_POSITION (map ^"%s^") (flag_index ^"%d^") (flag_name ^"%s^") (x ^"%d^") (y ^"%d^") (default_owner ^"%d^") (points_for_cap ^"%d^") (team_points ^"%d^") (timetocap ^"%.1f^") (identity_resolved ^"%d^") (matchid ^"%s^") (half ^"%d^") (sequence ^"%d^") (event_epoch ^"%d^")",
		mapname, f, g_kscFlagName[f], x, y,
		dodx_objective_get_data(f, CP_default_owner), dodx_objective_get_data(f, CP_points_for_cap),
		dodx_objective_get_data(f, CP_team_points), float(dodx_area_get_data(f, CA_timetocap)),
		dodx_cp_identity_resolved(), matchid, half, sequence, get_systime())
	if (tracked)
		g_kscEmitted[KSC_EVENT_FLAG_POSITION]++
}

// Gametime the current move-census window opened. Global rather than per-player
// because the flush resets every player together; a player who joined or died
// mid-window covers less of it, which is why the ms histograms and not this are the
// denominator a consumer should divide by.
new Float:g_kscMoveWindowStart = 0.0

// Render one census histogram as a space-separated field. Same shape as KTP_DUEL's
// bodyhits, which the daemon already splits on whitespace.
stock ksc_move_hist_str(id, which, out[], len) {
	new hist[KSC_MOVE_MAX_BUCKETS]
	new n = dodx_get_move_hist(id, which, hist)
	new pos = 0
	out[0] = EOS
	for (new i = 0; i < n; i++) {
		pos += formatex(out[pos], len - pos, i ? " %d" : "%d", hist[i])
	}
	return n
}

// Periodic crouch-input and footstep-emission census -- raw facts only, the same
// rule the position stream states next door. Whether a tap rate or a step ratio
// means anything is a question for the query layer, and this file must not answer
// it: KTPAMXX is public, so a cut-point written here is a published one.
//
// THE TWO HALVES SHIP IN ONE ROW ON PURPOSE. A step count without the tap census
// beside it reads as an accusation against anyone who crouch-walks, which is
// ordinary play. Splitting this into two markers would make that reading the easy
// one, so it stays one line even though the line is wide.
//
// step_timer_fires is NOT a control for the footstep half, despite reading a
// different sensor: it co-moves with duck actuation, so a ratio against it
// measures its own denominator rather than the steps.
//
// Line budget, since a silent truncation here is how the life buffer lost its
// sequence field. The five histograms are the bulk, at seven characters per bucket
// each, and the module clamps its counters so that width holds -- except
// stam_tap_min, whose -1 no-tap sentinel a clamp would collide with, and which the
// daemon bounds to its column instead. At KSC_MOVE_MAX_BUCKETS the worst case
// (longest player string, full-width match id and map, every counter at its clamp)
// fits KSC_BUF_LINE_LEN with room. Re-derive before adding a field or a bucket; see
// KSC_MOVE_MAX_BUCKETS for what each bucket costs.
public ksc_move_flush_task() {
	if (!ksc_enabled())
		return

	// Resolve the context before the window, not after: this call is one of the
	// places that ACTIVATES a context, and activation closes the window itself. Do
	// it the other way round and the warmup window is attributed to the match.
	new producer_matchid[64], producer_half
	new bool:tracked = ksc_event_context(producer_matchid, charsmax(producer_matchid), producer_half)
	ksc_move_flush_window(tracked, producer_matchid, producer_half)
}

// Emit the window that just ended and re-anchor. Separate from the task so a
// capture boundary can close a window early -- trackedness flips between ticks, and
// a window straddling the flip would carry warmup movement into the match's first
// row. Trackedness is a parameter and never re-derived here: ksc_event_context() is
// what activates a context, so calling it would re-enter the boundary that called
// this.
stock ksc_move_flush_window(bool:tracked, const matchid[], half) {
	if (!ksc_enabled())
		return

	// window_ms is 0 for "boundary unknown", not for "no time passed": a window in
	// which nothing happened emits no row at all, so 0 can only mean the baseline was
	// not trustworthy. Two cases reach it -- the first flush after load, and a gametime
	// reset at map change, which extension mode does NOT follow with a plugin reload,
	// so the previous map's anchor is still sitting there. A boundary-closed window is
	// shorter than the tick interval by design; that is a real measurement, not this.
	new Float:now = get_gametime()
	new Float:elapsed = now - g_kscMoveWindowStart
	new window_ms = 0
	if (g_kscMoveWindowStart > 0.0 && elapsed >= 0.0 &&
		elapsed <= KSC_MOVE_FLUSH_SECS * 10.0) {
		window_ms = floatround(elapsed * 1000.0)
	}
	g_kscMoveWindowStart = now

	new geom[2]
	dodx_get_move_geom(geom)

	new mapname[32]
	get_mapname(mapname, charsmax(mapname))

	// Untracked play (warm-up, pubs, between halves) is emitted too, under the
	// explicit "-" / 0 sentinel the daemon stores as match_id NULL / half 0. It needs
	// a daemon that admits that sentinel; an older one refuses every such line.
	new wire_matchid[64], wire_half = 0
	if (tracked) {
		copy(wire_matchid, charsmax(wire_matchid), matchid)
		wire_half = half
	} else {
		copy(wire_matchid, charsmax(wire_matchid), "-")
	}

	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id))
			continue

		// Reset happens on every path below, including the ones that emit nothing.
		// A window that is skipped but not cleared would carry its counters into the
		// next one, and the widths this line's budget assumes come from the window
		// bounding them -- so a missed reset is a malformed line later, not just a
		// wrong number.
		new stats[8]
		if (!dodx_get_move_stats(id, stats)) {
			dodx_reset_move_stats(id)
			continue
		}

		new taps_ground[KSC_MOVE_FIELD_LEN], taps_air[KSC_MOVE_FIELD_LEN]
		new ground_standing[KSC_MOVE_FIELD_LEN], ground_ducked[KSC_MOVE_FIELD_LEN]
		new air_ducked[KSC_MOVE_FIELD_LEN]
		new steps_ducked[KSC_MOVE_FIELD_LEN], ducked_silent[KSC_MOVE_FIELD_LEN]
		new air_standing[KSC_MOVE_FIELD_LEN]
		ksc_move_hist_str(id, 0, taps_ground, charsmax(taps_ground))
		ksc_move_hist_str(id, 1, taps_air, charsmax(taps_air))
		ksc_move_hist_str(id, 2, ground_standing, charsmax(ground_standing))
		ksc_move_hist_str(id, 3, ground_ducked, charsmax(ground_ducked))
		ksc_move_hist_str(id, 4, air_ducked, charsmax(air_ducked))
		ksc_move_hist_str(id, 5, steps_ducked, charsmax(steps_ducked))
		ksc_move_hist_str(id, 6, ducked_silent, charsmax(ducked_silent))
		ksc_move_hist_str(id, 7, air_standing, charsmax(air_standing))

		// Nothing observed is not worth a row: on a quiet server every connected
		// player would otherwise produce one every window. A player who moved at all
		// trips one of these, so the absence of a row means he did not.
		if (stats[0] == 0 && stats[6] == 0 && stats[7] == 0 &&
			!ksc_move_field_nonzero(ground_standing) &&
			!ksc_move_field_nonzero(ground_ducked) &&
			!ksc_move_field_nonzero(air_ducked)) {
			dodx_reset_move_stats(id)
			continue
		}

		new pstr[96]
		ksc_player_str(id, pstr, charsmax(pstr))

		new event_epoch = get_systime()
		// An untracked window takes no sequence and is not charged to any half's
		// health, the same rule ksc_untracked_buffer() states for the other streams.
		new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_MOVE) : 0

		new line[KSC_BUF_LINE_LEN]
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"move_census^" (window_ms ^"%d^") (buckets ^"%d^") (bucket_width ^"%d^") (taps ^"%d^") (taps_ground ^"%s^") (taps_air ^"%s^") (ground_ms_standing ^"%s^") (ground_ms_ducked ^"%s^") (air_ms_ducked ^"%s^") (stam_tap_sum ^"%d^") (stam_tap_min ^"%d^") (steps_ground ^"%d^") (steps_ladder ^"%d^") (sounds_water ^"%d^") (pmove_sounds ^"%d^") (step_timer_fires ^"%d^") (steps_ducked ^"%s^") (ground_ms_ducked_silent ^"%s^") (air_ms_standing ^"%s^") (map ^"%s^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
			pstr, window_ms, geom[0], geom[1], stats[0],
			taps_ground, taps_air, ground_standing, ground_ducked, air_ducked,
			stats[1], stats[2], stats[3], stats[4], stats[5], stats[6], stats[7],
			steps_ducked, ducked_silent, air_standing,
			mapname, wire_matchid, wire_half, now, event_epoch, sequence)

		ksc_buffer_event(line, KSC_EVENT_MOVE, tracked)
		dodx_reset_move_stats(id)
	}
}

// True if a rendered histogram field holds anything but zeros. Reads the field
// rather than re-reading the module, so the skip decision is taken on exactly the
// bytes that would have been sent.
stock bool:ksc_move_field_nonzero(const field[]) {
	for (new i = 0; field[i]; i++)
		if (field[i] >= '1' && field[i] <= '9') return true
	return false
}

// Cell order of dodx_get_aim_vis_stats, named rather than indexed: the subset and
// the third state are adjacent, and swapping them is the one mistake this stream
// cannot survive.
enum {
	KSC_AIM_VIS_KNOWN = 0,
	KSC_AIM_VIS_UNPACKED,
	KSC_AIM_VIS_UNKNOWN,
	KSC_AIM_VIS_WINDOW_SUM,
	KSC_AIM_VIS_WINDOW_MAX,
	KSC_AIM_VIS_RECORDER_LIVE,
	KSC_AIM_VIS_CELLS
}

// Gametime the current aim-vis window opened. Global rather than per-player for
// the same reason the census one is: the flush resets every player together.
new Float:g_kscAimVisWindowStart = 0.0

// Periodic aim-vs-transmission census (tier 2.7) -- counts only. Each module
// sample asks whether the live enemy a player's aim trace landed on had been
// transmitted to that player at all inside a lookback derived from their own ping.
// Whether any of these numbers means anything is the query layer's question, and
// this file must not answer it: KTPAMXX is public, so a cut point written here is
// a published one.
//
// THREE STATES, NOT TWO. known is the denominator, unpacked is a SUBSET of it, and
// unknown belongs to neither -- folding it into either side fabricates a rate.
// There is no packed count on the wire and none derived by subtraction, because
// PVS is leaf-based and entities stay packed behind walls: the complement measures
// level topology, not a player.
//
// THE DENOMINATOR SHIPS IN THE SAME LINE AS THE NUMERATOR, on purpose and for the
// reason the census ships both its halves together: an unpacked count on its own
// reads as an accusation against anyone who had a busy session, and splitting the
// line would make that the easy reading.
public ksc_aim_vis_flush_task() {
	if (!ksc_enabled())
		return

	// Context before the window: this call is one of the places that ACTIVATES a
	// context, and activation closes the window itself. The other order attributes
	// the warmup window to the match.
	new producer_matchid[64], producer_half
	new bool:tracked = ksc_event_context(producer_matchid, charsmax(producer_matchid), producer_half)
	ksc_aim_vis_flush_window(tracked, producer_matchid, producer_half)
}

// Emit the window that just ended and re-anchor. Separate from the task so a
// capture boundary can close a window early. Trackedness is a parameter and never
// re-derived here, because ksc_event_context() is what activates a context.
stock ksc_aim_vis_flush_window(bool:tracked, const matchid[], half) {
	if (!ksc_enabled())
		return

	// interval_ms is 0 for "boundary unknown", never for "no time passed": a window
	// with nothing in it emits no row at all. The first flush after load reaches it,
	// and so does a map-change gametime reset -- extension mode does not reload the
	// plugin on a map change, so the previous map's anchor is still sitting here.
	new Float:now = get_gametime()
	new Float:elapsed = now - g_kscAimVisWindowStart
	new interval_ms = 0
	if (g_kscAimVisWindowStart > 0.0 && elapsed >= 0.0 &&
		elapsed <= KSC_AIM_VIS_FLUSH_SECS * 10.0) {
		interval_ms = floatround(elapsed * 1000.0)
	}
	g_kscAimVisWindowStart = now

	new mapname[32]
	get_mapname(mapname, charsmax(mapname))

	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id))
			continue

		// Reset on every path, emitting or not. The module counts whether or not
		// anything reads it, so a window that is skipped and not cleared carries
		// warmup -- or the previous half -- into the next row.
		if (!tracked) {
			dodx_reset_aim_vis_stats(id)
			continue
		}

		new stats[KSC_AIM_VIS_CELLS]
		if (!dodx_get_aim_vis_stats(id, stats)) {
			dodx_reset_aim_vis_stats(id)
			continue
		}

		// Nothing sampled is not worth a row. A recorder_live of 0 still emits:
		// "the instrument was off for this interval" is a reading the row exists to
		// carry, and the module puts every sample in unknown while it holds.
		if (stats[KSC_AIM_VIS_KNOWN] == 0 && stats[KSC_AIM_VIS_UNKNOWN] == 0) {
			dodx_reset_aim_vis_stats(id)
			continue
		}

		new pstr[96]
		ksc_player_str(id, pstr, charsmax(pstr))

		new event_epoch = get_systime()
		new sequence = ksc_next_type_sequence(KSC_EVENT_AIM_VIS)

		// Field names and order are the receiver's, not a choice made here:
		// KTPHLStatsX's selftest-aim-vis.pl parses this exact line through the
		// daemon's own getProperties and checks the worst case against
		// KSC_BUF_LINE_LEN, so a width mistake fails there instead of on the wire.
		//
		// window_ms_* is the per-sample LOOKBACK (hundreds of ms, from the player's
		// ping); interval_ms is this flush window (tens of seconds). The daemon
		// refuses a row whose lookback exceeds its interval, which a boundary-closed
		// window can legitimately produce -- and that refusal is logged against this
		// producer, which is the loud direction and the reason it is not clamped here.
		new line[KSC_BUF_LINE_LEN]
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"aim_vis^" (interval_ms ^"%d^") (samples_known ^"%d^") (samples_unpacked ^"%d^") (samples_unknown ^"%d^") (window_ms_sum ^"%d^") (window_ms_max ^"%d^") (recorder_live ^"%d^") (map ^"%s^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
			pstr, interval_ms,
			stats[KSC_AIM_VIS_KNOWN], stats[KSC_AIM_VIS_UNPACKED],
			stats[KSC_AIM_VIS_UNKNOWN], stats[KSC_AIM_VIS_WINDOW_SUM],
			stats[KSC_AIM_VIS_WINDOW_MAX], stats[KSC_AIM_VIS_RECORDER_LIVE],
			mapname, matchid, half, now, event_epoch, sequence)

		ksc_buffer(line, KSC_EVENT_AIM_VIS)
		dodx_reset_aim_vis_stats(id)
	}
}

// Periodic roster-position sample -- raw facts only, on purpose. Per the
// operator's direction on ninja-cap detection (the other consumer of this
// same data), classification ("is this player holding forward territory",
// "is this a solo cap") belongs entirely in the query layer, not here. This
// emits one marker per connected, alive player every
// KSC_POSITION_BROADCAST_SECS -- flat and unconditional, not triggered by
// any in-game event, so it can't bias toward moments something else already
// judged interesting.
//
// Dead players are skipped: they have no meaningful map position between
// death and respawn, and dodx_get_user_origin on a dead player is not
// something any other caller in this file relies on either.
public ksc_position_broadcast_task() {
	if (!ksc_enabled())
		return
	new producer_matchid[64], producer_half
	if (!ksc_event_context(producer_matchid, charsmax(producer_matchid), producer_half))
		return

	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id))
			continue
		new alive = is_user_alive(id) ? 1 : 0
		new team = get_user_team(id)
		new spectator = (team == 3) ? 1 : 0
		if (!alive || spectator)
			continue

		new pos[64]
		if (!ksc_origin_str(id, pos, charsmax(pos)))
			continue

		new pstr[96]
		ksc_player_str(id, pstr, charsmax(pstr))

		new Float:gt = get_gametime()
		new event_epoch = get_systime()
		new sequence = ksc_next_type_sequence(KSC_EVENT_POSITION)

		new line[KSC_BUF_LINE_LEN]
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"position_sample^" (team ^"%d^") (position ^"%s^") (alive ^"%d^") (spectator ^"%d^") (map_revision ^"%s^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
			pstr, team, pos, alive, spectator, g_kscMapRevision,
			producer_matchid, producer_half, gt, event_epoch, sequence)
		ksc_buffer(line, KSC_EVENT_POSITION)
	}
}

// Shot-context stream (ENGINE_STATS_EXPANSION_PLAN_20260909.md wave 0, §3.6b).
// Deliberately does NOT duplicate the per-shot ledger -- KTPMatchHandler
// already ships every actuation with aim geometry into ktp_ac_weapon_fires.
// This exists to close the one gap that ledger cannot fill: where the shooter
// was standing and facing. Join to the AC row by steam_id + weapon_id +
// nearest game_time/event_epoch, the same nearest-timestamp technique already
// proven on frag_context (~99.4% correlation in production).
//
// hitgroup and tgt_shift come from the target stash (dodx_get_shot_target4),
// stamped in the same first-wins window as the rest of the target group -- never
// from the AC ledger's geometry stash, whose destructive read has exactly one
// consumer. tgt_shift is the victim's "shot behind the wall": how far the
// shooter's rewind moved them from where they really were, in units.
stock bool:ksc_shot_buffer(const line[]) {
	g_kscAttempted[KSC_EVENT_SHOT]++
	if (g_kscShotBufferCount >= KSC_SHOT_BUF_MAX_ENTRIES) {
		g_kscShotDropped++
		g_kscDroppedByType[KSC_EVENT_SHOT]++
		return false
	}

	if (strlen(line) >= KSC_SHOT_BUF_LINE_LEN - 1)
		g_kscShotTruncated++

	copy(g_kscShotBuffer[g_kscShotBufferCount], KSC_SHOT_BUF_LINE_LEN - 1, line)
	g_kscShotBufferCount++
	g_kscEnqueued[KSC_EVENT_SHOT]++
	return true
}

public ksc_shot_flush_task() {
	ksc_shot_flush()
}

// Drain the shot ring. Split out of the task so a capture boundary can force
// it: the ring is on its own 1s timer, separate from the 5s main ring, so a
// context that closes between ticks leaves shots in it. Those shots are then
// emitted AFTER ksc_emit_health has already reported its counters and after the
// match's own end marker -- they carry the right matchid, so the daemon still
// files them under the match, but the health row cannot reconcile against them
// and anything scoping by log position never sees them at all.
//
// Measured on Lane C run 34713194070: 187 rows in ktp_shot_events against 184
// markers inside the match's log window, with the health row unreconciled. The
// rows were not duplicates -- sequences 1..187, all distinct -- they were the
// stragglers this drain now collects.
//
// This forced drain is not a new burst shape for the daemon's single-threaded
// UDP intake, and deliberately isn't throttled. KSC_SHOT_FLUSH_SECS is 1.0, so
// the ring only ever holds about one second of production; the boundary drain
// emits the same volume the 1s task already emits every second in steady
// state, just triggered early. The ring can only exceed that if it fills
// outright, and that path increments g_kscShotDropped and says so above rather
// than accumulating silently into a larger burst.
stock ksc_shot_flush() {
	for (new i = 0; i < g_kscShotBufferCount; i++) {
		ksc_log_retain(g_kscShotBuffer[i], KSC_EVENT_SHOT)
		g_kscEmitted[KSC_EVENT_SHOT]++
	}
	g_kscShotBufferCount = 0

	if (g_kscShotDropped > 0) {
		log_amx("[KTP-STATS] dropped %d shot event(s) -- KSC_SHOT_BUF_MAX_ENTRIES capacity full", g_kscShotDropped)
		g_kscShotDropped = 0
	}
	if (g_kscShotTruncated > 0) {
		log_amx("[KTP-STATS] truncated %d shot line(s) -- exceeded KSC_SHOT_BUF_LINE_LEN (%d), raise it", g_kscShotTruncated, KSC_SHOT_BUF_LINE_LEN)
		g_kscShotTruncated = 0
	}
}

// The engine keeps view angles normalized, so this clamp changes nothing real; it
// is what makes -999.00 (the no-angles sentinel) the widest literal on the wire.
stock bool:ksc_shot_miss_buffer(const line[]) {
	g_kscAttempted[KSC_EVENT_SHOT_MISS]++
	if (g_kscShotMissBufferCount >= KSC_SHOT_MISS_BUF_MAX_ENTRIES) {
		g_kscShotMissDropped++
		g_kscDroppedByType[KSC_EVENT_SHOT_MISS]++
		return false
	}
	if (strlen(line) >= KSC_SHOT_MISS_BUF_LINE_LEN - 1)
		g_kscShotMissTruncated++

	copy(g_kscShotMissBuffer[g_kscShotMissBufferCount], KSC_SHOT_MISS_BUF_LINE_LEN - 1, line)
	g_kscShotMissBufferCount++
	g_kscEnqueued[KSC_EVENT_SHOT_MISS]++
	return true
}

public ksc_shot_miss_flush_task() {
	ksc_shot_miss_flush()
}

// Drained on its own timer and again at a context boundary, for the reason the
// shot ring is: health reads these counters, so a ring still holding rows when
// health is taken under-reports the half it describes.
stock ksc_shot_miss_flush() {
	for (new i = 0; i < g_kscShotMissBufferCount; i++) {
		ksc_log_retain(g_kscShotMissBuffer[i], KSC_EVENT_SHOT_MISS)
		g_kscEmitted[KSC_EVENT_SHOT_MISS]++
	}
	g_kscShotMissBufferCount = 0

	if (g_kscShotMissDropped > 0) {
		log_amx("[KTP-STATS] dropped %d shot_miss event(s) -- KSC_SHOT_MISS_BUF_MAX_ENTRIES capacity full", g_kscShotMissDropped)
		g_kscShotMissDropped = 0
	}
	if (g_kscShotMissTruncated > 0) {
		log_amx("[KTP-STATS] truncated %d shot_miss line(s) -- exceeded KSC_SHOT_MISS_BUF_LINE_LEN (%d), raise it", g_kscShotMissTruncated, KSC_SHOT_MISS_BUF_LINE_LEN)
		g_kscShotMissTruncated = 0
	}
}

// One coordinate triple off a dodx_get_shot_miss ray, in the same integer world
// units and the same "x y z" shape ksc_origin_str already uses -- so a ray start
// is directly comparable with the shot row's own position rather than needing a
// unit conversion first. Clamped for a provable field width, not for realism.
stock ksc_ray_str(const ray[], base, out[], len) {
	out[0] = 0
	formatex(out, len, "%d %d %d",
		floatround(floatclamp(Float:ray[base],     -KSC_RAY_COORD_MAX, KSC_RAY_COORD_MAX)),
		floatround(floatclamp(Float:ray[base + 1], -KSC_RAY_COORD_MAX, KSC_RAY_COORD_MAX)),
		floatround(floatclamp(Float:ray[base + 2], -KSC_RAY_COORD_MAX, KSC_RAY_COORD_MAX)))
}

stock Float:ksc_shot_angle(Float:a) {
	return floatclamp(a, -360.0, 360.0)
}

// The weapon ids dodx_get_shot_target may be queried for, per its contract.
// Kept in step with KTPMatchHandler's is_hitscan_firearm, which gates the
// sibling geometry read for the same reason.
stock bool:ksc_is_hitscan_firearm(weapon) {
	switch (weapon) {
		case DODW_COLT, DODW_LUGER, DODW_GARAND, DODW_SCOPED_KAR, DODW_THOMPSON,
			 DODW_STG44, DODW_SPRINGFIELD, DODW_KAR, DODW_BAR, DODW_MP40,
			 DODW_MG42, DODW_30_CAL, DODW_M1_CARBINE, DODW_MG34, DODW_GREASEGUN,
			 DODW_FG42, DODW_K43, DODW_ENFIELD, DODW_STEN, DODW_BREN, DODW_WEBLEY,
			 DODW_SCOPED_FG42, DODW_FOLDING_CARBINE, DODW_SCOPED_ENFIELD:
			return true
	}
	return false
}

// Every weapon actuation, hitscan and otherwise -- CMisc.cpp's saveShot(),
// clip-decrement detection, the same source KTPMatchHandler's AC stream reads.
// CMisc.cpp:470-472 forbids a second (button/sound-based) shot detector
// running alongside it; this handler adds no detection of its own, only
// reads state off the forward's own dispatch.
public dod_client_weapon_fire(id, weapon, Float:gametime) {
	if (weapon <= 0 || id < 1 || id > MAX_PLAYERS)
		return
	if (!is_user_connected(id) || !is_user_alive(id))
		return
	// Wave 1 (§3.6a): life counters run whether or not the shot stream is on.
	g_kscLifeShots[id]++
	if (ksc_is_hitscan_firearm(weapon)) g_kscLifeShotsHitscan[id]++
	if (g_kscLifeFirstShot[id] < 0.0) g_kscLifeFirstShot[id] = gametime
	if (!ksc_shots_enabled())
		return
	if (get_user_team(id) == 0)
		return

	new producer_matchid[64], producer_half
	if (!ksc_event_context(producer_matchid, charsmax(producer_matchid), producer_half))
		return  // no tracked match -- warmup/pub noise, not wanted here either

	new pos[64]
	if (!ksc_origin_str(id, pos, charsmax(pos)))
		return  // could not read origin -- drop rather than emit a malformed position field

	new Float:angles[3]
	new has_angles = (dodx_get_user_angles(id, angles) == 1)

	new pstr[96]
	ksc_player_str(id, pstr, charsmax(pstr))

	// dod_get_pronestate is a dodx native (already this plugin's hard
	// dependency) and its own contract is 0 = upright, 1 = prone, 2 = prone
	// with the weapon deployed -- so the deploy signal for a prone MG/BAR is
	// already in this one value.
	//
	// There is deliberately no separate `deployed` field. It was written as
	// `dod_is_deployed(id)`, which is a dodFUN native -- a module this plugin
	// does not include and does not depend on -- so the shipped source did not
	// compile at all (undefined symbol, caught 2026-09-10 by running the real
	// amxxpc against merged main). The two candidate repairs were both worse
	// than dropping it: adding `#include <dodfun>` makes stats collection fail
	// to load anywhere the dodfun module isn't present, and deriving it from
	// pronestate == 2 would catch only PRONE deploys and silently miss a
	// standing or crouched one, which is a mislabelled field rather than a
	// missing one. Full deploy state wants a dodx accessor; until then this
	// row carries prone honestly and claims nothing else.
	new prone = dod_get_pronestate(id)

	new mapname[32]
	get_mapname(mapname, charsmax(mapname))

	new sequence = ksc_next_type_sequence(KSC_EVENT_SHOT)
	new event_epoch = get_systime()

	// What the trace hit, as it was at the instant it resolved. -1 everywhere is
	// "no target state belongs to this shot" -- the shot missed, or the stash was
	// not this dispatch's to read. NOT 0: every one of these is a real value
	// (health 0, team 0, dead 0), so a zero default would be indistinguishable
	// from a measurement.
	//
	// Hitscan firearms only, matching dodx_get_shot_target's documented contract
	// (grenades and rockets trace from the projectile, melee's geometry rides the
	// damage path, and custom ids above the stock enum are unknown types).
	//
	// An earlier version of this comment argued the gate was unnecessary because
	// the native refuses a weapon id that differs from what the shooter held at
	// trace time. That was wrong, and a bot match proved it: a knife hit came back
	// carrying full target state. Melee genuinely populates the stash -- its attack
	// IS a trace that hits a player -- so the weapon id matches and the read
	// succeeds. The values are not garbage, but they describe a melee swing rather
	// than a bullet, and mixing the two silently into a shot-registration
	// population is how a partition stops meaning anything.
	new tgt_userid = -1
	new tgt_health = -1, tgt_dead = -1, tgt_team = -1, shooter_team = -1
	new shot_ping = -1, shot_loss = -1, cmd_traces = -1
	new trace_frac = -1, trace_flags = -1
	new cmd_all_traces = -1
	new net_lerp = -1, net_dropped = -1, net_backup = -1, net_cmds = -1
	new shooter_flags = -1
	new shooter_speed = -1, shooter_stamina = -1
	new hitgroup = -1, tgt_shift = -1
	new target[23]
	if (ksc_shot_detail_enabled() && ksc_is_hitscan_firearm(weapon) &&
			dodx_get_shot_target4(id, weapon, target) == 1) {
		// target[0] is the ENTINDEX of the player the trace hit. Without a
		// target identity a shot can only be correlated to damage by
		// (attacker, time), which cannot tell "this shot damaged its target"
		// from "this shot registered nothing while an unrelated shot by the
		// same player landed on somebody else inside the window" -- and
		// measuring exactly that is the point of the stream.
		//
		// Sent as the engine userid, not the raw entindex. Both cost the same
		// on the wire, but an entindex is a slot number that is reused after a
		// disconnect, so it identifies a player only within a life, while a
		// userid is unique for the whole connection and is what the daemon
		// already resolves to a player id (lookupPlayer). For players the
		// entity index and the AMXX player index are the same value, so this
		// needs nothing from the native beyond what it already returns.
		if (target[0] >= 1 && target[0] <= MAX_PLAYERS && is_user_connected(target[0]))
			tgt_userid = get_user_userid(target[0])
		tgt_health = target[1]
		tgt_dead = target[2]
		tgt_team = target[3]
		shooter_team = target[4]
		shot_ping = target[5]
		shot_loss = target[6]
		cmd_traces = target[7]
		trace_frac = target[8]
		trace_flags = target[9]
		cmd_all_traces = target[11]
		net_lerp = target[12]
		net_dropped = target[13]
		net_backup = target[14]
		net_cmds = target[15]
		// bit2 (IN_ATTACK2) is masked off: never set on a human shot, and nothing reads it.
		shooter_flags = target[16] & 0x3
		shooter_speed = target[19]
		shooter_stamina = target[20]
		hitgroup = target[21]
		tgt_shift = target[22]
	}

	// The rewind belongs to the cmd, not to a weapon or a hit: no hitscan gate, so
	// misses carry it too. Analysis filters on weapon_id instead.
	// frame_gap is how late the server frame that ran this cmd was, in us: the
	// late-frame vs clean-frame split for hit share. -1 when the engine lacks it.
	new rw_flags = -1, rw_depth = -1, rw_want = -1, frame_gap = -1
	new rw[4]
	if (ksc_shot_detail_enabled() && dodx_get_shot_rewind2(id, rw) == 1) {
		rw_flags = rw[0]
		rw_depth = rw[1]
		rw_want = rw[2]
		frame_gap = rw[3]
	}

	new line[KSC_SHOT_BUF_LINE_LEN]
	formatex(line, charsmax(line),
		"^"%s^" triggered ^"shot^" (weapon_id ^"%d^") (position ^"%s^") (yaw ^"%.2f^") (pitch ^"%.2f^") (prone ^"%d^") (map ^"%s^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^") (tgt_userid ^"%d^") (tgt_health ^"%d^") (tgt_dead ^"%d^") (tgt_team ^"%d^") (shooter_team ^"%d^") (shot_ping ^"%d^") (shot_loss ^"%d^") (cmd_traces ^"%d^") (trace_frac ^"%d^") (trace_flags ^"%d^") (cmd_all_traces ^"%d^") (net_lerp ^"%d^") (net_dropped ^"%d^") (net_backup ^"%d^") (net_cmds ^"%d^") (shooter_flags ^"%d^") (shooter_speed ^"%d^") (shooter_stamina ^"%d^") (hitgroup ^"%d^") (rw_flags ^"%d^") (rw_depth ^"%d^") (rw_want ^"%d^") (tgt_shift ^"%d^") (frame_gap ^"%d^")",
		pstr, weapon, pos,
		has_angles ? ksc_shot_angle(angles[1]) : -999.0,
		has_angles ? ksc_shot_angle(angles[0]) : -999.0,
		prone, mapname,
		producer_matchid, producer_half, gametime, event_epoch, sequence, tgt_userid,
		tgt_health, tgt_dead, tgt_team, shooter_team,
		shot_ping, shot_loss, cmd_traces, trace_frac, trace_flags,
		cmd_all_traces,
		net_lerp, net_dropped, net_backup, net_cmds,
		shooter_flags, shooter_speed, shooter_stamina,
		hitgroup, rw_flags, rw_depth, rw_want, tgt_shift, frame_gap)

	ksc_shot_buffer(line)

	ksc_emit_shot_miss(id, weapon, producer_matchid, producer_half, gametime,
		event_epoch, sequence)
}

// The record a shot that hit nobody leaves behind, which the row above cannot
// hold: its whole diagnostic group is stamped from inside the player-hit
// filter, so a miss carries sentinels there and the ray is lost with them.
//
// NO HITSCAN GATE, matching dodx_get_shot_rewind's treatment on the row above:
// the ray and the count belong to the usercmd, not to a weapon, and the weapon
// a consumer wants to filter on is already on the shot row. Riding
// ksc_shot_detail_enabled() is what keeps this off in ordinary production --
// both reads are native calls on every actuation.
//
// Read order is load-bearing: dodx_get_shot_traces is non-destructive and
// dodx_get_shot_miss consumes its stash, so the count is taken first and
// cannot be disturbed by the ray read.
//
// EITHER read succeeding is enough to emit. They are separate stashes keyed on
// the same cmd, so a count can survive without a ray; the -1 sentinels say
// which half is missing, and the native's own contract makes [0] at -1 the only
// unambiguous "no sample" marker there is -- a world coordinate has no
// out-of-range value to test instead.
//
// shot_sequence is the join key back to the shot row, which is where this
// row's map, position, angles and weapon state live. Deliberately not copied
// here: one more marker carrying the same map name is wire budget spent on a
// value the join already has.
stock ksc_emit_shot_miss(id, weapon, const producer_matchid[], producer_half,
		Float:gametime, event_epoch, shot_sequence) {
	if (!ksc_shot_detail_enabled())
		return

	new traces[1]
	new bool:have_traces = (dodx_get_shot_traces(id, traces) == 1)

	new ray[13]
	new bool:have_ray = (dodx_get_shot_miss(id, ray) == 1)

	if (!have_traces && !have_ray)
		return

	new cmd_traces_any = have_traces ? traces[0] : -1
	new trace_frac = -1, trace_flags = -1, trace_ent = -1, trace_weapon_id = -1
	new ray_start[32], ray_aim[32], ray_end[32]
	if (have_ray) {
		trace_frac = ray[0]
		trace_flags = ray[1]
		trace_ent = ray[2]
		trace_weapon_id = ray[3]
		ksc_ray_str(ray, 4, ray_start, charsmax(ray_start))
		ksc_ray_str(ray, 7, ray_aim, charsmax(ray_aim))
		ksc_ray_str(ray, 10, ray_end, charsmax(ray_end))
	} else {
		// Not "0 0 0": the origin is a legal world coordinate, so a zeroed
		// triple would read as a measurement. An empty field reaches the
		// daemon as a parse refusal, which is the direction we want.
		ray_start[0] = 0
		ray_aim[0] = 0
		ray_end[0] = 0
	}

	new pstr[96]
	ksc_player_str(id, pstr, charsmax(pstr))

	new sequence = ksc_next_type_sequence(KSC_EVENT_SHOT_MISS)

	new line[KSC_SHOT_MISS_BUF_LINE_LEN]
	formatex(line, charsmax(line),
		"^"%s^" triggered ^"shot_miss^" (weapon_id ^"%d^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^") (shot_sequence ^"%d^") (cmd_traces_any ^"%d^") (trace_frac ^"%d^") (trace_flags ^"%d^") (trace_ent ^"%d^") (trace_weapon_id ^"%d^") (ray_start ^"%s^") (ray_aim ^"%s^") (ray_end ^"%s^")",
		pstr, weapon, producer_matchid, producer_half, gametime, event_epoch,
		sequence, shot_sequence, cmd_traces_any,
		trace_frac, trace_flags, trace_ent, trace_weapon_id,
		ray_start, ray_aim, ray_end)

	ksc_shot_miss_buffer(line)
}

// Reads one player's CURRENT weapon's clip/ammo via dod_get_user_weapon --
// not necessarily the weapon that scored the kill (that's wpnindex, read
// separately). A player who threw a grenade and switched back to their rifle
// before the kill line lands shows the rifle's clip here, not the grenade's;
// verified live -- a grenade kill's k_clip/k_ammo showed real rifle values,
// not a melee/grenade sentinel.
//
// Leaves both at -1 (the caller's default) only if the player is not
// in-game, which in practice means "disconnected between the kill and this
// read" -- a narrow race, not the common case. Melee weapons DO return
// through this native: clip=0, ammo=0 is a real engine reading for a knife,
// confirmed live, not this sentinel. -1 therefore means "could not read",
// never "this weapon has no clip" -- do not treat it as a weapon-type signal.
stock ksc_weapon_state(id, &clip, &ammo) {
	clip = -1
	ammo = -1

	if (id >= 1 && id <= MAX_PLAYERS && is_user_connected(id))
		dod_get_user_weapon(id, clip, ammo)
}

// Per-hit damage ledger. Fires from client_damage for every hit -- enemy,
// team, and self alike; see that forward's comment for why. Buffered like
// everything else here, NOT queued through the daemon's generic recordEvent
// machinery (that's built around hlstats_Events_* tables with a config-driven
// column set); this is a standalone table with its own direct-INSERT handler
// on the daemon side, matching how KTP_MATCH_* and frag_context are handled
// rather than the stock event tables. If per-event INSERT volume ever proves
// to be a real cost at fleet scale it can be batched later -- flagged, not
// silently assumed fine, same as the buffer sizing above.
//
// `game_time` stands in for "tick" from the original phase spec: DoD/AMXX
// exposes no raw network tick counter to Pawn, only get_gametime() (seconds
// since map start, a float). It serves the same ordering/correlation
// purpose -- which hits happened near each other in time -- so this
// substitutes it rather than claiming a tick count that was never captured.
stock ksc_emit_damage(attacker, victim, damage, wpnindex, hitplace) {
	if (!is_user_connected(attacker) || !is_user_connected(victim))
		return

	new attacker_str[96], victim_str[96], weapon[32]
	ksc_player_str(attacker, attacker_str, charsmax(attacker_str))
	ksc_player_str(victim, victim_str, charsmax(victim_str))
	xmod_get_wpnlogname(wpnindex, weapon, charsmax(weapon))

	new damage_capped = (damage > KSC_DAMAGE_CAP) ? KSC_DAMAGE_CAP : damage
	// Wave 1 (§3.4): health actually removed. client_damage fires after the
	// hit lands, so get_user_health is post-hit; "before" is the tracked value.
	new health_before = g_kscHealth[victim]
	new health_after = get_user_health(victim)
	if (health_after < 0) health_after = 0
	new applied = health_before - health_after
	if (applied < 0) applied = 0
	if (applied > damage) applied = damage
	g_kscHealth[victim] = health_after
	new Float:gt = get_gametime()
	new event_epoch = get_systime()
	new producer_matchid[64], producer_half
	new bool:untracked
	new bool:tracked = ksc_optional_event_context(
		producer_matchid, charsmax(producer_matchid), producer_half, untracked)
	if (!tracked && !untracked)
		return
	new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_DAMAGE) : 0

	new line[KSC_BUF_LINE_LEN]
	formatex(line, charsmax(line),
		"^"%s^" triggered ^"damage^" against ^"%s^" with ^"%s^" (damage ^"%d^") (damage_capped ^"%d^") (hitplace ^"%d^") (health_before ^"%d^") (health_after ^"%d^") (damage_applied ^"%d^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		attacker_str, victim_str, weapon,
		damage, damage_capped, hitplace, health_before, health_after, applied,
		producer_matchid, producer_half, gt, event_epoch, sequence)

	ksc_buffer_event(line, KSC_EVENT_DAMAGE, tracked)
}

// Radius (2D, world units) within which a kill counts as "near" a defended
// flag for last-flag-defense purposes. A starting estimate, not a measured
// one -- validate via a Lane B run with staged defense kills at known
// distances, the same way KSC_BUF_MAX_ENTRIES was sized empirically rather
// than trusted on paper.
#define KSC_LAST_FLAG_RADIUS 1000.0

// Is `team` down to exactly one flag, and was `killer` within
// KSC_LAST_FLAG_RADIUS of it when they got this kill? Per the operator's
// correction: last-flag-defense keys off KILL POSITION relative to the
// defended flag, not off the break queue -- a defender who kills a would-be
// ninja before they start capping is defending just as much, and the break
// queue structurally cannot see a kill that never touched a capture zone.
// 2D only: dodx.inc exposes no CP_origin_z, matching ksc_emit_flag_position.
stock bool:ksc_is_last_flag_defense(killer, killer_team) {
	if (!ksc_is_full_capout_threat(killer_team))
		return false

	new last_flag = -1
	for (new f = 0; f < g_kscFlagCount; f++) {
		if (g_kscOwner[f] == killer_team) {
			last_flag = f
			break
		}
	}
	if (last_flag == -1)
		return false

	new Float:origin[3]
	if (!dodx_get_user_origin(killer, origin))
		return false

	new Float:fx = float(dodx_objective_get_data(last_flag, CP_origin_x))
	new Float:fy = float(dodx_objective_get_data(last_flag, CP_origin_y))
	new Float:dx = origin[0] - fx
	new Float:dy = origin[1] - fy
	new Float:dist2 = (dx * dx) + (dy * dy)

	return dist2 <= (KSC_LAST_FLAG_RADIUS * KSC_LAST_FLAG_RADIUS)
}

// Widest causal suffix this file can append: both properties, each a positive
// Pawn cell. KTPHLStatsX's selftest-frag-context.pl pins the resulting
// worst-case marker against the ceiling where Log_Printf truncates it.
#define KSC_CAUSAL_SUFFIX_LEN 72

// The causal parent references of one death group, rendered once and appended to
// whichever line variant was formatted. Built here rather than threaded through
// each format string because the assist has four position variants and the frag
// two: every pairing would need its own format call.
//
// A sequence of 0 means the emit was untracked or was never queued, and 0 is
// also a legal producer_sequence on the wire -- so an absent parent leaves the
// property OFF the line. Emitting 0 would read downstream as a real parent.
stock ksc_causal_suffix(out[], len, parent_life, parent_frag) {
	if (parent_life > 0 && parent_frag > 0)
		formatex(out, len, " (causal_parent_life ^"%d^") (causal_parent_frag ^"%d^")",
			parent_life, parent_frag)
	else if (parent_life > 0)
		formatex(out, len, " (causal_parent_life ^"%d^")", parent_life)
	else if (parent_frag > 0)
		formatex(out, len, " (causal_parent_frag ^"%d^")", parent_frag)
	else
		out[0] = 0
}

// frag_context: fired on every non-teamkill player frag (not just headshots),
// carrying the state that makes a kill legible after the fact -- was the
// victim prone, scoped, out of ammo. Teamkills live in a different HLStatsX
// table with no context columns. Retires stats_logging.sma's old headshot-only
// marker; see the file header for why one line replaces two.
//
// Same guard shape the old headshot marker used: skip suicides, skip a
// disconnected participant. dod_get_pronestate returns 0 standing, 1 going
// prone / MG teardown, 2 setting up an MG while down -- stored raw, not
// collapsed to a bool, since the daemon column can hold the real value.
stock ksc_emit_frag_context(killer, victim, wpnindex, hitplace, parent_life = 0, &sequence_out = 0) {
	sequence_out = 0
	if (killer < 1 || killer > MAX_PLAYERS || killer == victim)
		return
	if (victim < 1 || victim > MAX_PLAYERS)
		return
	if (!is_user_connected(killer) || !is_user_connected(victim))
		return

	new killer_str[96], victim_str[96], weapon[32]
	ksc_player_str(killer, killer_str, charsmax(killer_str))
	ksc_player_str(victim, victim_str, charsmax(victim_str))
	xmod_get_wpnlogname(wpnindex, weapon, charsmax(weapon))

	new k_clip, k_ammo, v_clip, v_ammo
	ksc_weapon_state(killer, k_clip, k_ammo)
	ksc_weapon_state(victim, v_clip, v_ammo)

	new k_prone = dod_get_pronestate(killer)
	new v_prone = dod_get_pronestate(victim)
	new headshot = (hitplace == HIT_HEAD) ? 1 : 0
	// Wave 1 (§3.10): facing at the kill. -999 = unreadable, never 0 (0 is a
	// real heading). angles[0] = pitch, angles[1] = yaw (v_angle order).
	new Float:k_ang[3], Float:v_ang[3]
	new Float:k_yaw = -999.0, Float:k_pitch = -999.0, Float:v_yaw = -999.0, Float:v_pitch = -999.0
	if (dodx_get_user_angles(killer, k_ang) == 1) { k_yaw = k_ang[1]; k_pitch = k_ang[0]; }
	if (dodx_get_user_angles(victim, v_ang) == 1) { v_yaw = v_ang[1]; v_pitch = v_ang[0]; }

	new k_pos[40], v_pos[40]
	new bool:have_k_pos = ksc_origin_str(killer, k_pos, charsmax(k_pos))
	new bool:have_v_pos = ksc_origin_str(victim, v_pos, charsmax(v_pos))
	if (!have_k_pos) k_pos[0] = 0
	if (!have_v_pos) v_pos[0] = 0

	new killer_team = get_user_team(killer)
	new is_last_flag_defense = ksc_is_last_flag_defense(killer, killer_team) ? 1 : 0
	new event_epoch = get_systime()
	new Float:game_time = get_gametime()
	new producer_matchid[64], producer_half
	new bool:untracked
	new bool:tracked = ksc_optional_event_context(
		producer_matchid, charsmax(producer_matchid), producer_half, untracked)
	if (!tracked && !untracked)
		return
	new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_FRAG) : 0

	new line[KSC_BUF_LINE_LEN]
	if (have_k_pos && have_v_pos)
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"frag_context^" against ^"%s^" with ^"%s^" (headshot ^"%d^") (k_prone ^"%d^") (v_prone ^"%d^") (k_scope ^"%d^") (v_scope ^"%d^") (k_clip ^"%d^") (k_ammo ^"%d^") (v_clip ^"%d^") (v_ammo ^"%d^") (k_position ^"%s^") (v_position ^"%s^") (is_last_flag_defense ^"%d^") (k_yaw ^"%.1f^") (k_pitch ^"%.1f^") (v_yaw ^"%.1f^") (v_pitch ^"%.1f^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
			killer_str, victim_str, weapon,
			headshot, k_prone, v_prone,
			g_kscScoped[killer], g_kscScoped[victim],
			k_clip, k_ammo, v_clip, v_ammo,
			k_pos, v_pos, is_last_flag_defense, k_yaw, k_pitch, v_yaw, v_pitch,
			producer_matchid, producer_half, game_time, event_epoch, sequence)
	else
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"frag_context^" against ^"%s^" with ^"%s^" (headshot ^"%d^") (k_prone ^"%d^") (v_prone ^"%d^") (k_scope ^"%d^") (v_scope ^"%d^") (k_clip ^"%d^") (k_ammo ^"%d^") (v_clip ^"%d^") (v_ammo ^"%d^") (is_last_flag_defense ^"%d^") (k_yaw ^"%.1f^") (k_pitch ^"%.1f^") (v_yaw ^"%.1f^") (v_pitch ^"%.1f^") (matchid ^"%s^") (half ^"%d^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
			killer_str, victim_str, weapon,
			headshot, k_prone, v_prone,
			g_kscScoped[killer], g_kscScoped[victim],
			k_clip, k_ammo, v_clip, v_ammo,
			is_last_flag_defense, k_yaw, k_pitch, v_yaw, v_pitch,
			producer_matchid, producer_half, game_time, event_epoch, sequence)

	new causal[KSC_CAUSAL_SUFFIX_LEN]
	ksc_causal_suffix(causal, charsmax(causal), parent_life, 0)
	add(line, charsmax(line), causal)

	if (ksc_buffer_event(line, KSC_EVENT_FRAG, tracked))
		sequence_out = sequence
}

// Called from stats_logging.sma's client_death, ahead of its old headshot-only
// early return, so assists (and now frag context) are credited on every
// death rather than only headshot ones.
//
// The row is cleared whether or not capture is enabled: leaving a populated row
// behind while the cvar is off would let stale damage credit an assist on some
// much later death once it is switched back on.
stock ksc_on_death(killer, victim, wpnindex, hitplace, TK) {
	// Physical boundaries are intentionally independent of the stats-pause
	// gate: round-freeze deaths still happened. The plugin cannot truthfully
	// stamp their live/freeze state without a DODX getter, so this raw ledger
	// leaves that classification to later context. An empty match id (warmup)
	// still fails closed.
	//
	// Life end, then frag, then the assists: that order is what makes the parent
	// links below producer-observed rather than reconstructed from timing.
	new life_seq = 0, frag_seq = 0
	ksc_life_end(victim, "death", life_seq)
	ksc_gun_on_death(killer, victim, wpnindex)

	new bool:effectiveTeamkill = ksc_effective_teamkill(killer, victim, TK)
	ksc_queue_break_candidate(killer, victim, effectiveTeamkill)

	// frag_context is an UPDATE contract for hlstats_Events_Frags. HLStatsX
	// stores teamkills in hlstats_Events_Teamkills instead, so emitting this
	// marker for a TK can only produce a false no-row diagnostic (and has no
	// Teamkills context columns to populate).
	if (ksc_enabled() && !effectiveTeamkill)
		ksc_emit_frag_context(killer, victim, wpnindex, hitplace, life_seq, frag_seq)

	if (victim < 1 || victim > MAX_PLAYERS)
		return

	if (ksc_enabled()) {
		new victim_team = get_user_team(victim)
		new final_attacker = g_kscLastEnemyAttacker[victim]
		new victim_str[96], victim_pos[40]
		new bool:built_victim_str = false
		new bool:have_victim_pos = false
		new producer_matchid[64], producer_half
		new bool:untracked
		new bool:tracked = ksc_optional_event_context(
			producer_matchid, charsmax(producer_matchid), producer_half, untracked)
		if (!tracked && !untracked) {
			ksc_clear_damage_row(victim)
			return
		}
		new event_epoch = get_systime()
		new Float:game_time = get_gametime()
		// One render for the whole death group: every assister below shares the
		// same two parents.
		new causal[KSC_CAUSAL_SUFFIX_LEN]
		ksc_causal_suffix(causal, charsmax(causal), life_seq, frag_seq)

		for (new a = 1; a <= MAX_PLAYERS; a++) {
			if (a == killer || a == final_attacker || a == victim)
				continue
			if (g_kscDmgTaken[victim][a] < KSC_ASSIST_DAMAGE_MIN)
				continue
			if (!is_user_connected(a))
				continue
			// Belt-and-braces: the matrix only ever holds enemy damage, but a
			// mid-life team switch could strand a now-same-team row.
			if (get_user_team(a) == victim_team)
				continue

			if (!built_victim_str) {
				ksc_player_str(victim, victim_str, charsmax(victim_str))
				// Read once, before the loop can advance -- this is the victim's
				// position at the moment of death, which is the useful one.
				have_victim_pos = ksc_origin_str(victim, victim_pos, charsmax(victim_pos))
				built_victim_str = true
			}

			new assister_str[96], line[KSC_BUF_LINE_LEN], assister_pos[40]
			ksc_player_str(a, assister_str, charsmax(assister_str))
			new bool:have_assister_pos = ksc_origin_str(a, assister_pos, charsmax(assister_pos))
			new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_ASSIST) : 0

			// Player-vs-player action shape (hlstats.pl's "triggered ... against"
			// regex). Requires an hlstats_Actions row for game='dod',
			// code='assist' with for_PlayerPlayerActions='1' -- without it the
			// daemon parses the line and silently drops it.
			// assister_position / victim_position are the property names
			// doEvent_PlayerPlayerAction already looks for; they land in the
			// event row's pos_x/y/z and vpos_x/y/z with no daemon change.
			// Emitted only when actually read, so a failed lookup omits the
			// property rather than writing a bogus map-origin coordinate.
			if (have_assister_pos && have_victim_pos)
				formatex(line, charsmax(line),
					"^"%s^" triggered ^"assist^" against ^"%s^" (assister_position ^"%s^") (victim_position ^"%s^") (matchid ^"%s^") (half ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^") (sequence ^"%d^")",
					assister_str, victim_str, assister_pos, victim_pos,
					producer_matchid, producer_half, event_epoch, game_time, sequence)
			else if (have_assister_pos)
				formatex(line, charsmax(line),
					"^"%s^" triggered ^"assist^" against ^"%s^" (assister_position ^"%s^") (matchid ^"%s^") (half ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^") (sequence ^"%d^")",
					assister_str, victim_str, assister_pos,
					producer_matchid, producer_half, event_epoch, game_time, sequence)
			else if (have_victim_pos)
				formatex(line, charsmax(line),
					"^"%s^" triggered ^"assist^" against ^"%s^" (victim_position ^"%s^") (matchid ^"%s^") (half ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^") (sequence ^"%d^")",
					assister_str, victim_str, victim_pos,
					producer_matchid, producer_half, event_epoch, game_time, sequence)
			else
				formatex(line, charsmax(line),
					"^"%s^" triggered ^"assist^" against ^"%s^" (matchid ^"%s^") (half ^"%d^") (event_epoch ^"%d^") (game_time ^"%.2f^") (sequence ^"%d^")",
					assister_str, victim_str,
					producer_matchid, producer_half, event_epoch, game_time, sequence)

			// Appended once, after whichever position variant was formatted:
			// carrying the parents inside those format strings would need one
			// per pairing of position variant and parent combination.
			add(line, charsmax(line), causal)

			ksc_buffer_event(line, KSC_EVENT_ASSIST, tracked)
		}
	}

	ksc_clear_damage_row(victim)
}

// ---------------------------------------------------------------------------
// Expansion wave 2: three low-volume streams
// (ENGINE_STATS_EXPANSION_PLAN_20260909.md §3.2 score, §3.5 duel, §3.7
// player_state). Each takes its sequence from its own per-type counter and is
// declared in KSC_CAPABILITIES; the daemon ignores all three until it carries
// migration 033, and the old daemon against this build simply drops them.

// §3.2 -- the engine's own score attribution. cp_index is DLL index space; it
// is only a dodx flag index when dodx_cp_identity_resolved() says so. Fail
// closed: flag_index -1 with the raw dll_index kept, never a remap.
public dod_score_event(id, score_delta, total_score, cp_index) {
	if (!ksc_enabled() || id < 1 || id > MAX_PLAYERS || !is_user_connected(id))
		return
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return

	new resolved = dodx_cp_identity_resolved() ? 1 : 0
	new flag_index = (resolved && cp_index >= 0 && cp_index < g_kscFlagCount) ? cp_index : -1
	new flag_name[32]
	if (flag_index >= 0)
		ksc_wire_sanitize(g_kscFlagName[flag_index], flag_name, charsmax(flag_name))
	else
		copy(flag_name, charsmax(flag_name), "-")

	new player[96], mapname[32], wire_matchid[64], wire_map[32], line[KSC_BUF_LINE_LEN]
	ksc_player_str(id, player, charsmax(player))
	get_mapname(mapname, charsmax(mapname))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	new sequence = ksc_next_type_sequence(KSC_EVENT_SCORE)
	formatex(line, charsmax(line),
		"KTP_SCORE_EVENT (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (player ^"%s^") (delta ^"%d^") (total ^"%d^") (flag_index ^"%d^") (dll_index ^"%d^") (flag_name ^"%s^") (identity_resolved ^"%d^") (round_time_left ^"%.1f^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		wire_matchid, half, wire_map, player, score_delta, total_score,
		flag_index, cp_index, flag_name, resolved, dodx_get_round_time(),
		get_gametime(), get_systime(), sequence)
	ksc_buffer(line, KSC_EVENT_SCORE)
}

// §3.7 -- prone and bipod-deploy edges with where the player was.
stock bool:ksc_deployable_class(class_id) {
	return class_id == DODC_BAR || class_id == DODC_30CAL || class_id == DODC_FG42
		|| class_id == DODC_MG34 || class_id == DODC_MG42 || class_id == DODC_BREN
}

stock ksc_emit_player_state(id, const kind[]) {
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return

	new position[40]
	if (!ksc_origin_str(id, position, charsmax(position)))
		copy(position, charsmax(position), "-")
	new Float:ang[3], Float:yaw = -999.0
	if (dodx_get_user_angles(id, ang) == 1)
		yaw = ang[1]

	new player[96], mapname[32], wire_matchid[64], wire_map[32], line[KSC_BUF_LINE_LEN]
	ksc_player_str(id, player, charsmax(player))
	get_mapname(mapname, charsmax(mapname))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	new sequence = ksc_next_type_sequence(KSC_EVENT_PLAYER_STATE)
	formatex(line, charsmax(line),
		"KTP_PLAYER_STATE (kind ^"%s^") (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (player ^"%s^") (class ^"%d^") (position ^"%s^") (yaw ^"%.1f^") (game_time ^"%.2f^") (event_epoch ^"%d^") (sequence ^"%d^")",
		kind, wire_matchid, half, wire_map, player, dod_get_user_class(id),
		position, yaw, get_gametime(), get_systime(), sequence)
	ksc_buffer(line, KSC_EVENT_PLAYER_STATE)
}

public dod_client_prone(id, value) {
	if (!ksc_enabled() || id < 1 || id > MAX_PLAYERS || !is_user_connected(id))
		return
	ksc_emit_player_state(id, value ? "prone" : "unprone")
}

// dodx_is_deployed's pdata offset is inherited from dodfun and had no caller
// before this; if it reads garbage the symptom is deploy/undeploy chatter on
// non-MG players, which the class gate keeps off the wire entirely.
stock ksc_player_state_poll() {
	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id) || !is_user_alive(id))
			continue
		if (!ksc_deployable_class(dod_get_user_class(id)))
			continue
		new deployed = dodx_is_deployed(id) ? 1 : 0
		if (deployed == g_kscDeployed[id])
			continue
		g_kscDeployed[id] = deployed
		ksc_emit_player_state(id, deployed ? "deploy" : "undeploy")
	}
}

// §3.5 -- per-(attacker, victim) matrix the module already keeps, emitted as
// per-half deltas at half close. Session-scoped on the module side, so a slot
// that reconnects starts from zero and its base is cleared on disconnect.
// get_user_vstats writes NOTHING and returns 0 when the pair has no hits;
// the caller must not read the buffer then.
stock bool:ksc_duel_read(attacker, victim, cells[KSC_DUEL_CELLS]) {
	new stats[DODX_MAX_STATS], body[MAX_BODYHITS]
	if (!get_user_vstats(attacker, victim, stats, body))
		return false
	for (new i = 0; i < DODX_MAX_STATS; i++)
		cells[i] = stats[i]
	for (new i = 0; i < MAX_BODYHITS; i++)
		cells[DODX_MAX_STATS + i] = body[i]
	return true
}

stock ksc_duel_clear(id) {
	for (new other = 0; other <= MAX_PLAYERS; other++) {
		for (new c = 0; c < KSC_DUEL_CELLS; c++) {
			g_kscDuelAcc[id][other][c] = 0
			g_kscDuelAcc[other][id][c] = 0
			g_kscDuelLast[id][other][c] = 0
			g_kscDuelLast[other][id][c] = 0
		}
	}
}

// Half start: nothing accumulated; the baseline is whatever the module holds
// now, so anything a bot carried in from warmup is not counted.
stock ksc_duel_snapshot_all() {
	new now[KSC_DUEL_CELLS]
	for (new id = 0; id <= MAX_PLAYERS; id++) {
		ksc_duel_clear(id)
		g_kscDuelFlushed[id] = false
	}
	for (new a = 1; a <= MAX_PLAYERS; a++) {
		if (!is_user_connected(a))
			continue
		for (new v = 1; v <= MAX_PLAYERS; v++) {
			if (a != v && is_user_connected(v) && ksc_duel_read(a, v, now)) {
				for (new c = 0; c < KSC_DUEL_CELLS; c++)
					g_kscDuelLast[a][v][c] = now[c]
			}
		}
	}
	g_kscDuelBaseValid = true
}

// Fold the movement since the last read into the half's total. Idempotent:
// reading twice adds nothing. Called at the attacker's life end (before the
// module's per-life reset for humans) and at the flush.
stock ksc_duel_sample(a) {
	if (!g_kscDuelBaseValid || !is_user_connected(a))
		return
	new now[KSC_DUEL_CELLS]
	for (new v = 1; v <= MAX_PLAYERS; v++) {
		if (a == v || !is_user_connected(v) || !ksc_duel_read(a, v, now))
			continue
		new bool:reset = false
		for (new c = 0; c < KSC_DUEL_CELLS; c++) {
			if (now[c] < g_kscDuelLast[a][v][c]) { reset = true; break; }
		}
		for (new c = 0; c < KSC_DUEL_CELLS; c++) {
			g_kscDuelAcc[a][v][c] += reset ? now[c] : now[c] - g_kscDuelLast[a][v][c]
			g_kscDuelLast[a][v][c] = now[c]
		}
	}
}

stock ksc_emit_duels(const matchid[], half) {
	if (!g_kscDuelBaseValid)
		return
	for (new a = 1; a <= MAX_PLAYERS; a++) {
		if (!g_kscDuelFlushed[a] && is_user_connected(a))
			ksc_emit_duels_for(a, matchid, half)
	}
}

// dod_stats_flush(id) arrives once per player just before the module clears
// its counters; this is the last moment the half's delta is readable.
stock ksc_duel_flush(id) {
	new matchid[64], half
	if (!g_kscDuelBaseValid || id < 1 || id > MAX_PLAYERS || g_kscDuelFlushed[id])
		return
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return
	ksc_emit_duels_for(id, matchid, half)
	g_kscDuelFlushed[id] = true
}

stock ksc_emit_duels_for(a, const matchid[], half) {
	new mapname[32], wire_matchid[64], wire_map[32]
	get_mapname(mapname, charsmax(mapname))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	new event_epoch = get_systime()
	new delta[KSC_DUEL_CELLS]
	new attacker_str[96], victim_str[96], bodyhits[48]
	ksc_duel_sample(a)
	for (new v = 1; v <= MAX_PLAYERS; v++) {
		if (a == v || !is_user_connected(v))
			continue
		new any = 0
		for (new c = 0; c < KSC_DUEL_CELLS; c++) {
			delta[c] = g_kscDuelAcc[a][v][c]
			if (c != DODX_POINTS && c != DODX_RANK && delta[c] != 0)
				any = 1
		}
		if (!any)
			continue
		ksc_player_str(a, attacker_str, charsmax(attacker_str))
		ksc_player_str(v, victim_str, charsmax(victim_str))
		formatex(bodyhits, charsmax(bodyhits), "%d %d %d %d %d %d %d %d",
			delta[DODX_MAX_STATS], delta[DODX_MAX_STATS + 1], delta[DODX_MAX_STATS + 2],
			delta[DODX_MAX_STATS + 3], delta[DODX_MAX_STATS + 4], delta[DODX_MAX_STATS + 5],
			delta[DODX_MAX_STATS + 6], delta[DODX_MAX_STATS + 7])
		new sequence = ksc_next_type_sequence(KSC_EVENT_DUEL)
		g_kscAttempted[KSC_EVENT_DUEL]++
		g_kscEnqueued[KSC_EVENT_DUEL]++
		new line[KSC_BUF_LINE_LEN]
		formatex(line, charsmax(line),
			"KTP_DUEL (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (attacker ^"%s^") (victim ^"%s^") (kills ^"%d^") (deaths ^"%d^") (headshots ^"%d^") (teamkills ^"%d^") (shots ^"%d^") (hits ^"%d^") (damage ^"%d^") (bodyhits ^"%s^") (event_epoch ^"%d^") (sequence ^"%d^")",
			wire_matchid, half, wire_map, attacker_str, victim_str,
			// dodx victims[] semantics: its `deaths` slot is "this victim died to
			// me" -- the attacker's kills on the victim. Its kills and per-victim
			// shots slots are never written (saveShot only counts victims[0]).
			delta[DODX_DEATHS], delta[DODX_KILLS], delta[DODX_HEADSHOTS], delta[DODX_TEAMKILLS],
			delta[DODX_SHOTS], delta[DODX_HITS], delta[DODX_DAMAGE], bodyhits,
			event_epoch, sequence)
		ksc_log_retain(line, KSC_EVENT_DUEL)
		g_kscEmitted[KSC_EVENT_DUEL]++
	}
}

// ---------------------------------------------------------------------------
// Grenade throw stream
//
// The lifecycle tracker's `tracked` row already IS the detonation (it fires
// from CGrenade::Detonate's own TraceLine; tracked->removed is 0.00 s on
// 27,827 of 27,830 S10 lifecycles). What nothing records is the throw, and
// without it cook time and throw-spot geometry are unanswerable. The engine
// tells the client the grenade left the hand through AmmoX: the grenade ammo
// channel drops by one at release. That is the throw.

stock bool:ksc_grenade_in_hand(id, &weapon_id, &channel) {
	new clip, ammo
	weapon_id = get_user_weapon(id, clip, ammo)
	switch (weapon_id) {
		case DODW_HANDGRENADE, DODW_HANDGRENADE_EX, DODW_MILLS_BOMB: channel = 0
		case DODW_STICKGRENADE, DODW_STICKGRENADE_EX: channel = 1
		default: return false
	}
	return true
}

stock ksc_grenade_throw_weapon_type(weapon_id, out[], len) {
	switch (weapon_id) {
		case DODW_HANDGRENADE: copy(out, len, "handgrenade")
		case DODW_HANDGRENADE_EX: copy(out, len, "handgrenade_ex")
		case DODW_STICKGRENADE: copy(out, len, "stickgrenade")
		case DODW_STICKGRENADE_EX: copy(out, len, "stickgrenade_ex")
		case DODW_MILLS_BOMB: copy(out, len, "mills_bomb")
		default: copy(out, len, "-")
	}
}

// register_event, not register_message: in extension mode register_message
// handlers are never dispatched, so this was dead and every throw came from the poll.
public ksc_evt_ammox(id) {
	if (id < 1 || id > MAX_PLAYERS)
		return PLUGIN_CONTINUE
	new ammo_id = read_data(1)
	new channel
	if (ammo_id == KSC_AMMO_GREN_HAND) channel = 0
	else if (ammo_id == KSC_AMMO_GREN_STICK) channel = 1
	else return PLUGIN_CONTINUE

	ksc_grenade_ammo_observe(id, channel, read_data(2), true)
	return PLUGIN_CONTINUE
}

// One observer for both sources, sharing one last-seen count per channel:
// whichever source sees the one-step decrease first records it and emits, and
// the other then reads an unchanged count, so a throw cannot land twice. The
// 0.5 s poll reads the count off the module and is the fallback for any
// AmmoX that does not arrive.
// `exact` = the AmmoX path, same frame as the throw: the grenade is usually
// still in hand and its exact weapon id is readable. The poll arrives up to
// 0.5 s later, after a bot (or a fast human) has already switched back, so
// neither path may REQUIRE in-hand -- the AmmoX path records the new count
// before this check, so rejecting there would drop the throw for both. The one
// other cause of a one-step decrease on a live player is a respawn stripping the
// last grenade, and dod_client_spawn withdraws that while the throw is held.
// Without the in-hand id, weapon id comes from the channel, mills_bomb for the
// British classes.
stock ksc_grenade_ammo_observe(id, channel, amount, bool:exact) {
	new previous = g_kscGrenAmmo[id][channel]
	g_kscGrenAmmo[id][channel] = amount
	if (previous < 0 || amount != previous - 1)
		return
	if (!ksc_enabled() || !is_user_alive(id))
		return
	new weapon_id, in_hand_channel
	new bool:in_hand = exact && ksc_grenade_in_hand(id, weapon_id, in_hand_channel) && in_hand_channel == channel
	if (!in_hand) {
		if (channel == 1)
			weapon_id = DODW_STICKGRENADE
		else
			weapon_id = (dod_get_user_class(id) >= DODC_ENFIELD) ? DODW_MILLS_BOMB : DODW_HANDGRENADE
	}
	ksc_emit_grenade_throw(id, weapon_id)
}

stock ksc_grenade_ammo_poll() {
	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id) || !is_user_alive(id))
			continue
		new hand = dodx_get_grenade_ammo(id, DODW_HANDGRENADE)
		if (hand >= 0)
			ksc_grenade_ammo_observe(id, 0, hand, false)
		new stick = dodx_get_grenade_ammo(id, DODW_STICKGRENADE)
		if (stick >= 0)
			ksc_grenade_ammo_observe(id, 1, stick, false)
	}
}

// Everything but the sequence is read now; the sequence is taken at commit so a
// withdrawn throw leaves no hole for gap repair to chase.
stock ksc_emit_grenade_throw(id, weapon_id) {
	new matchid[64], half
	if (!ksc_event_context(matchid, charsmax(matchid), half))
		return
	ksc_grenade_throw_commit(id)

	new position[40]
	if (!ksc_origin_str(id, position, charsmax(position)))
		copy(position, charsmax(position), "-")
	new Float:ang[3], Float:yaw = -999.0, Float:pitch = -999.0
	if (dodx_get_user_angles(id, ang) == 1) { yaw = ang[1]; pitch = ang[0]; }

	new weapon_type[20], player[96], mapname[32], wire_matchid[64], wire_map[32]
	ksc_grenade_throw_weapon_type(weapon_id, weapon_type, charsmax(weapon_type))
	ksc_player_str(id, player, charsmax(player))
	get_mapname(mapname, charsmax(mapname))
	ksc_wire_sanitize(matchid, wire_matchid, charsmax(wire_matchid))
	ksc_wire_sanitize(mapname, wire_map, charsmax(wire_map))
	formatex(g_kscThrowLine[id], charsmax(g_kscThrowLine[]),
		"KTP_GRENADE_THROW (matchid ^"%s^") (half ^"%d^") (map ^"%s^") (player ^"%s^") (weapon_id ^"%d^") (weapon_type ^"%s^") (position ^"%s^") (yaw ^"%.1f^") (pitch ^"%.1f^") (game_time ^"%.2f^") (event_epoch ^"%d^")",
		wire_matchid, half, wire_map, player, weapon_id, weapon_type, position,
		yaw, pitch, get_gametime(), get_systime())
	g_kscThrowPending[id] = true
	set_task(KSC_THROW_HOLD_SECS, "ksc_grenade_throw_task", KSC_TASK_THROW_BASE + id)
}

public ksc_grenade_throw_task(taskid) {
	ksc_grenade_throw_commit(taskid - KSC_TASK_THROW_BASE)
}

stock ksc_grenade_throw_commit(id) {
	if (id < 1 || id > MAX_PLAYERS || !g_kscThrowPending[id])
		return
	g_kscThrowPending[id] = false
	remove_task(KSC_TASK_THROW_BASE + id)
	new line[KSC_BUF_LINE_LEN]
	formatex(line, charsmax(line), "%s (sequence ^"%d^")", g_kscThrowLine[id],
		ksc_next_type_sequence(KSC_EVENT_GRENADE_THROW))
	ksc_buffer(line, KSC_EVENT_GRENADE_THROW)
}

stock ksc_grenade_throw_cancel(id) {
	if (id < 1 || id > MAX_PLAYERS || !g_kscThrowPending[id])
		return
	g_kscThrowPending[id] = false
	remove_task(KSC_TASK_THROW_BASE + id)
}

// Held throws belong to the half they were read in, so they land before it closes.
stock ksc_grenade_throw_commit_all() {
	for (new id = 1; id <= MAX_PLAYERS; id++)
		ksc_grenade_throw_commit(id)
}

// ---------------------------------------------------------------------------
// Gap repair
//
// Every data line goes out through ksc_log_retain, which also keeps it in a
// ring keyed by (stream, producer sequence). The daemon tracks continuity per
// stream; on a hole it sends `ktp_capture_resend <stream> <seq,...>` over its
// rcon session and the line is logged again with (resent "1") appended. The
// daemon admits a resent line only while that sequence is still missing, so
// a late original followed by its resend never lands twice.

stock ksc_line_sequence(const line[]) {
	new at = strfind(line, "(sequence ^"")
	if (at < 0)
		return 0
	return str_to_num(line[at + 11])
}

stock ksc_log_retain(const line[], event_type) {
	log_message("%s", line)
	new sequence = ksc_line_sequence(line)
	if (sequence <= 0 || event_type < 0 || event_type >= KSC_EVENT_COUNT)
		return
	new slot = g_kscRetainNext
	g_kscRetainNext = (g_kscRetainNext + 1) % KSC_RETAIN_MAX
	copy(g_kscRetain[slot], KSC_BUF_LINE_LEN - 1, line)
	g_kscRetainType[slot] = event_type
	g_kscRetainSeq[slot] = sequence
}

public ksc_cmd_resend() {
	new stream[24], seqs[256]
	read_argv(1, stream, charsmax(stream))
	read_argv(2, seqs, charsmax(seqs))
	new event_type = -1
	for (new t = 0; t < KSC_EVENT_COUNT; t++) {
		if (equal(stream, g_kscEventNames[t])) { event_type = t; break; }
	}
	if (event_type < 0 || !seqs[0])
		return PLUGIN_HANDLED

	new found = 0, requested = 0, token[16], pos = 0
	while (seqs[pos]) {
		pos += strtok_seq(seqs[pos], token, charsmax(token))
		new want = str_to_num(token)
		if (want <= 0)
			continue
		requested++
		for (new i = 0; i < KSC_RETAIN_MAX; i++) {
			if (g_kscRetainSeq[i] == want && g_kscRetainType[i] == event_type) {
				log_message("%s (resent ^"1^")", g_kscRetain[i])
				found++
				break
			}
		}
	}
	g_kscResent += found
	if (found < requested)
		log_amx("[KTP-STATS] resend %s: %d of %d sequence(s) no longer retained", stream, requested - found, requested)
	return PLUGIN_HANDLED
}

// Copies the next comma-separated token; returns how far to advance.
stock strtok_seq(const src[], out[], len) {
	new i = 0
	while (src[i] && src[i] != ',' && i < len) { out[i] = src[i]; i++; }
	out[i] = 0
	return src[i] == ',' ? i + 1 : i
}

// ---------------------------------------------------------------------------
// Voice commands (voice_negative, voice_grenade, ...) and hand signals
// (signal_yes, signal_grenade, ...). DoD 1.3 sends each voice-menu pick and each
// hand signal to the server as a plain client command, so every one passes
// through this forward before the game DLL plays the sound or the animation.
// The voice commands and hand signals dod.so handles by name are seeded as
// generic actions by KTPHLStatsX migrations 045 and 048; the daemon's stock
// PlayerAction path records them, and recordEvent() injects match_id and gates
// on KTP_ROUND_LIVE, so warmup chatter carries no match. An ALLOWLIST decides
// what is emitted, not a prefix with exclusions: the daemon drops a code it
// cannot resolve, so a prefix match hands it every bind a player invents. It
// already did -- `voice_bazooka` is nobody's command and reached production as
// the one unresolved code migration 048 had to explain.
// NOT a KSC stream: no sequence, no health row, no KSC_CAPABILITIES entry.
// Its own buffer, never a direct log_message -- this forward runs inside
// SV_ClientCommand, where synchronous log I/O stalls the frame as it does in
// postthink.
// Voice-menu picks (1.33.0). Most players never send `voice_negative`: they open a
// server-drawn voice menu (`voice_menu1`..`voice_menu3`, dod.so `#Menu_*Voice1..3` via
// ShowMenu) and pick a slot, which arrives as `menuselect <slot>`. Nothing in that path
// carries the voice name, so the bound-key hook above saw a fraction of the league's
// negs (measured 2026-10-25: the daemon's only unresolved codes were voice_menu1/2/3).
// The slot table is the order dod.so lays the 27 voice commands out in, three menus of
// nine; Lane B verifies every slot against the #Voice_subtitle_* the game itself sends.
// Logged as `voicemenu_<name>` -- a separate action family (KTPHLStatsX migration 049)
// so the database keeps HOW the command was sent, bound key vs menu (drew, 2026-10-25).
new const g_kscVoiceMenuSlots[3][9][] = {
	{ "attack", "hold", "fallback", "left", "right", "sticktogether", "cover", "usegrens", "ceasefire" },
	{ "yessir", "negative", "backup", "fireinhole", "grenade", "sniper", "fireleft", "fireright", "areaclear" },
	{ "gogogo", "displace", "enemyahead", "enemybehind", "mgahead", "moveupmg", "needammo", "usebazooka", "bazookaspotted" }
}
#define KSC_VOICE_MENU_WINDOW 10.0   // seconds a voice menu stays "open" for a menuselect
new g_kscVoiceMenu[MAX_PLAYERS + 1]
new Float:g_kscVoiceMenuAt[MAX_PLAYERS + 1]

// The 16 hand signals dod.so handles by name, seeded by KTPHLStatsX migration 048.
// The 27 voice names are the slot table above -- the same set migration 045 seeds, so
// the allowlist reads it rather than restating it and the two cannot drift apart.
new const g_kscSignalNames[16][] = {
	"areaclear", "backup", "coveringfire", "enemyleft", "enemyright", "enemyspotted",
	"fallback", "flankleft", "flankright", "grenade", "holdposition", "moveout",
	"no", "sniper", "sticktogether", "yes"
}

// True only for a code hlstats_Actions carries. voice_menu<N> and voice_serverdebug
// fall out here for free: neither is a pick and migration 045 leaves both out.
stock bool:ksc_is_seeded_chatter(const cmd[]) {
	if (equal(cmd, "signal_", 7)) {
		for (new i = 0; i < sizeof(g_kscSignalNames); i++)
			if (equal(cmd[7], g_kscSignalNames[i]))
				return true
		return false
	}
	for (new m = 0; m < sizeof(g_kscVoiceMenuSlots); m++)
		for (new s = 0; s < sizeof(g_kscVoiceMenuSlots[]); s++)
			if (equal(cmd[6], g_kscVoiceMenuSlots[m][s]))
				return true
	return false
}

// Counted per flush, and not cleared when the slot changes hands: the ring is exactly
// every slot's share, so a recount would let one slot take another's.
stock ksc_log_player_action(id, const code[]) {
	if (g_kscChatterUsed[id] >= KSC_CHATTER_PER_PLAYER) {
		g_kscChatterSkipped++
		return
	}
	g_kscChatterUsed[id]++

	new safe_cmd[40], who[96]
	ksc_wire_sanitize(code, safe_cmd, charsmax(safe_cmd))
	ksc_player_str(id, who, charsmax(who))
	formatex(g_kscChatterBuffer[g_kscChatterCount], KSC_CHATTER_LINE_LEN - 1, "^"%s^" triggered ^"%s^"", who, safe_cmd)
	g_kscChatterOrder[g_kscChatterCount] = ksc_next_buffer_order()
	g_kscChatterCount++
}

public client_command(id) {
	new cmd[32]
	read_argv(0, cmd, charsmax(cmd))
	if (id < 1 || id > MAX_PLAYERS)
		return PLUGIN_CONTINUE

	// Menu open: remember which one; it is not itself a pick.
	if (equal(cmd, "voice_menu", 10)) {
		new n = str_to_num(cmd[10])
		g_kscVoiceMenu[id] = (n >= 1 && n <= 3) ? n : 0
		g_kscVoiceMenuAt[id] = get_gametime()
		return PLUGIN_CONTINUE
	}
	// Menu pick: map (menu, slot) to the voice it plays. Any menuselect consumes the
	// open voice menu; an AMXX menu on screen means the pick was for that menu instead.
	if (equal(cmd, "menuselect")) {
		new m = g_kscVoiceMenu[id]
		g_kscVoiceMenu[id] = 0
		if (!m || get_gametime() - g_kscVoiceMenuAt[id] > KSC_VOICE_MENU_WINDOW
				|| !ksc_enabled() || !is_user_connected(id))
			return PLUGIN_CONTINUE
		new amx_menu, amx_newmenu
		if (player_menu_info(id, amx_menu, amx_newmenu) && (amx_menu > 0 || amx_newmenu != -1))
			return PLUGIN_CONTINUE
		new arg[4]
		read_argv(1, arg, charsmax(arg))
		new slot = str_to_num(arg)
		if (slot < 1 || slot > 9)
			return PLUGIN_CONTINUE
		new code[40]
		formatex(code, charsmax(code), "voicemenu_%s", g_kscVoiceMenuSlots[m - 1][slot - 1])
		ksc_log_player_action(id, code)
		return PLUGIN_CONTINUE
	}

	if (!(equal(cmd, "voice_", 6) || equal(cmd, "signal_", 7)) || !ksc_enabled() || !is_user_connected(id))
		return PLUGIN_CONTINUE
	if (!ksc_is_seeded_chatter(cmd))
		return PLUGIN_CONTINUE
	ksc_log_player_action(id, cmd)
	return PLUGIN_CONTINUE
}

// ---------------------------------------------------------------------------
// Own-weapon kills
//
// A hidden fun stat: a player killed with THEIR OWN gun -- one they spawned with,
// dropped (death or the drop key), and somebody else picked up.
//
// The gun is followed as an entity. A dropped weapon_* entity is packed into its
// weaponbox and the same entity is attached to whoever picks it up; dod.so only
// moves pev->owner from the player to the box and on to the next player. So the
// first owner is stamped on the entity index once, and the stamp needs no position,
// no time limit and no guess about which gun on the ground was taken:
//   in hand, no stamp       -> the holder's own, or unknown if DODX reported a pickup
//                              of that type this life (a map gun, or one never seen)
//   death / drop / not held -> records when and how the first owner lost it
//   kill                    -> stamp == victim's userid -> own_weapon_kill
//   ED_Free                 -> the stamp goes with the entity, before the engine can
//                              hand the index to a new one
// Everything here only reads the game's entities; nothing is written to them.
// Weapon ids >= 32 (scoped FG42, folding carbine, scoped Enfield) are outside the
// 32-bit pev->weapons diff and never report a pickup; none are KTP classes.
// Untracked like the voice lines: a player-vs-player action (KTPHLStatsX migration
// 051), no schema change.

// The engine never allocates fewer edicts than this by default, and hands out the
// lowest free index first. A gun above it is not followed, which only loses a credit.
#define KSC_GUN_ENT_MAX   900
#define KSC_GUN_NO_STAMP  0
#define KSC_GUN_UNKNOWN   -1
#define KSC_GUN_SCAN_TRIES 4         // zone polls that may search for one held gun

new g_kscGunFirst[KSC_GUN_ENT_MAX]                       // first owner's userid, or one of the two above
new Float:g_kscGunLostAt[KSC_GUN_ENT_MAX]                // when the first owner last lost it, 0.0 = never seen
new bool:g_kscGunLostDeath[KSC_GUN_ENT_MAX]
new g_kscGunEnt[MAX_PLAYERS + 1][32]                     // the held entity per weapon id, 0 = not known
new g_kscGunTries[MAX_PLAYERS + 1][32]
new g_kscGunPicked[MAX_PLAYERS + 1]                      // weapon ids DODX reported as picked up this life
new bool:g_kscGunFollowing = false

stock ksc_gun_init() {
	arrayset(g_kscGunFirst, KSC_GUN_NO_STAMP, sizeof(g_kscGunFirst))
	arrayset(g_kscGunLostAt, 0.0, sizeof(g_kscGunLostAt))
	arrayset(g_kscGunLostDeath, false, sizeof(g_kscGunLostDeath))
	for (new id = 1; id <= MAX_PLAYERS; id++)
		ksc_gun_reset_player(id)
	// Without the free hook a reused index would keep the old gun's owner, so no hook, no stat.
	g_kscGunFollowing = RegisterHookChain(RH_ED_Free, "ksc_gun_ent_freed") != INVALID_HOOKCHAIN
	if (!g_kscGunFollowing)
		log_amx("[KTP-STATS] own-weapon kills off: the entity-free hook did not register")
}

public ksc_gun_ent_freed(const ent) {
	if (ent > 0 && ent < KSC_GUN_ENT_MAX) {
		g_kscGunFirst[ent] = KSC_GUN_NO_STAMP
		g_kscGunLostAt[ent] = 0.0
		g_kscGunLostDeath[ent] = false
	}
	return HC_CONTINUE
}

// Guns that drop as a pickup-able weapon. Melee variants fold onto their gun.
stock ksc_gun_base(wpn) {
	switch (wpn) {
		case DODW_GARAND_BUTT: return DODW_GARAND
		case DODW_K43_BUTT: return DODW_K43
		case DODW_KAR_BAYONET: return DODW_KAR
		case DODW_ENFIELD_BAYONET: return DODW_ENFIELD
	}
	return wpn
}

stock bool:ksc_gun_is_primary(wpn) {
	switch (wpn) {
		case DODW_GARAND, DODW_SCOPED_KAR, DODW_THOMPSON, DODW_STG44, DODW_SPRINGFIELD,
			DODW_KAR, DODW_BAR, DODW_MP40, DODW_MG42, DODW_30_CAL, DODW_M1_CARBINE,
			DODW_MG34, DODW_GREASEGUN, DODW_FG42, DODW_K43, DODW_ENFIELD, DODW_STEN,
			DODW_BREN, DODW_BAZOOKA, DODW_PANZERSCHRECK, DODW_PIAT:
			return true
	}
	return false
}

stock ksc_gun_reset_player(id) {
	for (new w = 0; w < 32; w++) {
		g_kscGunEnt[id][w] = 0
		g_kscGunTries[id][w] = 0
	}
	g_kscGunPicked[id] = 0
}

// ED_Free leaves the owner on a freed edict and sets nextthink to -1.
stock bool:ksc_gun_held_by(ent, id) {
	if (get_entvar(ent, var_owner) != id)
		return false
	new Float:next = get_entvar(ent, var_nextthink)
	return next >= 0.0
}

stock ksc_gun_scan(id, wpn) {
	new logname[32], want[40], cls[40]
	xmod_get_wpnlogname(wpn, logname, charsmax(logname))
	// dod.so's classname is DODX's log name behind "weapon_" for every gun followed here.
	formatex(want, charsmax(want), "weapon_%s", logname)
	for (new e = get_maxplayers() + 1; e < KSC_GUN_ENT_MAX; e++) {
		if (!ksc_gun_held_by(e, id))
			continue
		cls[0] = 0
		get_entvar(e, var_classname, cls, charsmax(cls))
		if (equal(cls, want))
			return e
	}
	return 0
}

// The entity `id` holds as `wpn`, stamped if this is the first time it is seen.
stock ksc_gun_find(id, wpn) {
	new ent = g_kscGunEnt[id][wpn]
	if (ent && ksc_gun_held_by(ent, id))
		return ent
	ent = ksc_gun_scan(id, wpn)
	g_kscGunEnt[id][wpn] = ent
	if (ent && g_kscGunFirst[ent] == KSC_GUN_NO_STAMP)
		g_kscGunFirst[ent] = (g_kscGunPicked[id] & (1 << wpn)) ? KSC_GUN_UNKNOWN : get_user_userid(id)
	return ent
}

// `id` no longer holds `wpn`. Only the first owner's loss is what the stat reports.
stock ksc_gun_lost(id, wpn, bool:death) {
	new ent = g_kscGunEnt[id][wpn]
	g_kscGunEnt[id][wpn] = 0
	g_kscGunTries[id][wpn] = 0
	if (!ent || g_kscGunFirst[ent] != get_user_userid(id))
		return
	g_kscGunLostAt[ent] = get_gametime()
	g_kscGunLostDeath[ent] = death
}

// Called on the zone poll: sees the spawn loadout, which no pickup reports, and a
// gun that left while DODX's forward was held for a stats pause.
stock ksc_gun_poll() {
	if (!g_kscGunFollowing)
		return
	new wpns[32], num, bits
	for (new id = 1; id <= MAX_PLAYERS; id++) {
		if (!is_user_connected(id) || !is_user_alive(id))
			continue
		num = 0
		bits = get_user_weapons(id, wpns, num)
		for (new w = 1; w < 32; w++) {
			if (g_kscGunEnt[id][w] && !ksc_gun_held_by(g_kscGunEnt[id][w], id))
				ksc_gun_lost(id, w, false)
			if (!(bits & (1 << w)) || !ksc_gun_is_primary(w) || g_kscGunEnt[id][w])
				continue
			if (g_kscGunTries[id][w] >= KSC_GUN_SCAN_TRIES)
				continue
			g_kscGunTries[id][w]++
			ksc_gun_find(id, w)
		}
	}
}

public dod_client_weaponpickup(id, weapon, value) {
	if (!g_kscGunFollowing || id < 1 || id > MAX_PLAYERS || weapon < 1 || weapon > 31 || !ksc_gun_is_primary(weapon))
		return
	if (value) {
		g_kscGunPicked[id] |= (1 << weapon)
		g_kscGunEnt[id][weapon] = 0
		g_kscGunTries[id][weapon] = 0
		ksc_gun_find(id, weapon)
	} else {
		ksc_gun_lost(id, weapon, false)
	}
}

stock ksc_gun_on_death(killer, victim, wpnindex) {
	if (!g_kscGunFollowing || victim < 1 || victim > MAX_PLAYERS)
		return
	new wpn = ksc_gun_base(wpnindex)
	if (killer >= 1 && killer <= MAX_PLAYERS && killer != victim && wpn > 0 && wpn < 32
			&& ksc_gun_is_primary(wpn) && ksc_enabled() && is_user_connected(killer) && is_user_connected(victim)) {
		new ent = ksc_gun_find(killer, wpn)
		if (ent && g_kscGunFirst[ent] == get_user_userid(victim) && g_kscGunLostAt[ent] > 0.0)
			ksc_emit_own_weapon_kill(killer, victim, wpn, ent)
	}

	for (new w = 1; w < 32; w++)
		if (g_kscGunEnt[victim][w])
			ksc_gun_lost(victim, w, true)
}

stock ksc_emit_own_weapon_kill(killer, victim, wpn, ent) {
	new killer_str[96], victim_str[96], weapon[32], k_pos[40], v_pos[40]
	ksc_player_str(killer, killer_str, charsmax(killer_str))
	ksc_player_str(victim, victim_str, charsmax(victim_str))
	xmod_get_wpnlogname(wpn, weapon, charsmax(weapon))
	new Float:since_drop = get_gametime() - g_kscGunLostAt[ent]
	new owner_drop[8]
	copy(owner_drop, charsmax(owner_drop), g_kscGunLostDeath[ent] ? "death" : "drop")

	// attacker_position / victim_position land in the event row's pos/vpos columns
	// (doEvent_PlayerPlayerAction). Omitted when unreadable, never "0 0 0".
	new line[KSC_BUF_LINE_LEN]
	if (ksc_origin_str(killer, k_pos, charsmax(k_pos)) && ksc_origin_str(victim, v_pos, charsmax(v_pos)))
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"own_weapon_kill^" against ^"%s^" with ^"%s^" (attacker_position ^"%s^") (victim_position ^"%s^") (owner_drop ^"%s^") (since_drop_s ^"%.1f^")",
			killer_str, victim_str, weapon, k_pos, v_pos, owner_drop, since_drop)
	else
		formatex(line, charsmax(line),
			"^"%s^" triggered ^"own_weapon_kill^" against ^"%s^" with ^"%s^" (owner_drop ^"%s^") (since_drop_s ^"%.1f^")",
			killer_str, victim_str, weapon, owner_drop, since_drop)
	ksc_untracked_buffer(line)
}
