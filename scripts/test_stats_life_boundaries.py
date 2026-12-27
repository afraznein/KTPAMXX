#!/usr/bin/env python3
"""Deterministic source-contract tests for DoD stats capture.

The Pawn plugin needs a running DoD server for behavioral execution. These
tests cover the failure-prone integration contract locally and in KTPAMXX CI:
wire fields, warmup/round-live semantics, event-hook placement, transition
baseline ordering, restart fail-safety, teamkill routing, flush-before-context-
clear ordering, and the narrow extension-mode game-DLL resolver used by Lane
clear ordering, objective-topology fail-safety, and the narrow extension-mode
game-DLL resolver used by Lane B's split loader. KTPInfrastructure's Lane A/B tests remain responsible for
runtime forward dispatch, ingestion, and behavioral gamerules/clock preflight.
"""

from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
STATS = (ROOT / "plugins" / "dod" / "stats_logging.sma").read_text(encoding="utf-8")
CAPTURE = (ROOT / "plugins" / "dod" / "ktp_stats_capture.inc").read_text(encoding="utf-8")
GAMECONFIGS = (ROOT / "amxmodx" / "CGameConfigs.cpp").read_text(encoding="utf-8")
DODX_MODULE = (ROOT / "modules" / "dod" / "dodx" / "moduleconfig.cpp").read_text(encoding="utf-8")
DODX_NATIVE = (ROOT / "modules" / "dod" / "dodx" / "NBase.cpp").read_text(encoding="utf-8")
DODX_INCLUDE = (ROOT / "plugins" / "include" / "dodx.inc").read_text(encoding="utf-8")


def function_body(source: str, signature: str) -> str:
    """Return a Pawn function body, retaining nested blocks."""
    start = source.find(signature)
    assert start >= 0, f"missing function: {signature}"
    brace = source.find("{", start)
    assert brace >= 0, f"missing opening brace: {signature}"

    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1 : index]
    raise AssertionError(f"missing closing brace: {signature}")


def function_body_last(source: str, signature: str) -> str:
    """Return the last definition body when C++ also has a prototype."""
    start = source.rfind(signature)
    assert start >= 0, f"missing function: {signature}"
    return function_body(source[start:], signature)


def before(body: str, earlier: str, later: str) -> None:
    first = body.find(earlier)
    second = body.find(later)
    assert first >= 0, f"missing expected statement: {earlier}"
    assert second >= 0, f"missing expected statement: {later}"
    assert first < second, f"expected {earlier!r} before {later!r}"


def test_wire_contract() -> None:
    emit = function_body(CAPTURE, "stock bool:ksc_emit_life_boundary")
    assert 'triggered ^"life_boundary^"' in emit
    for field in (
        "matchid",
        "half",
        "event_epoch",
        "game_time",
        "kind",
        "reason",
        "team",
        "class",
        "slot",
        "round_live",
    ):
        assert f'({field} ^"%' in emit, f"wire field missing: {field}"

    assert "get_systime()" in emit
    assert "get_gametime()" in emit
    assert 'get_cvar_num("dodstats_pause")' not in emit
    assert "if (!ksc_enabled() || !matchid[0])" in emit
    assert "dod_get_user_class(id)" in emit


def test_round_live_is_read_per_event_and_nulls_when_unanswerable() -> None:
    """The window the scoreboard actually uses opens at the RESTART.

    This pinned `round_live` OUT of the wire while nothing could answer it.
    What replaced that is not "the field exists" -- it is the two properties
    that make the answer worth storing.
    """
    emit = function_body(CAPTURE, "stock bool:ksc_emit_life_boundary")
    reader = function_body(CAPTURE, "stock ksc_round_live_now")

    # Read per event, not latched on the zone poll: the restart's own spawn
    # burst is the first event of the live round, and a latch refreshed every
    # 0.5 s can still be reporting the countdown when those spawns fire.
    assert "ksc_round_live_now()" in emit
    assert "dodx_get_round_time()" in reader

    # Unanswerable is NULL, never 0. An empty value is what the daemon stores
    # as NULL; a 0 would read as a paused round that never happened.
    assert "return -1" in reader, "no clock must be unobservable, not 'not live'"
    assert "if (limit <= 0.0)" in reader, "mp_timelimit 0 has no half clock to judge against"
    assert "round_live[0] = 0" in emit, "the unknown case must emit an EMPTY value"

    # The comparison carries no tolerance, for the same reason the cap-break
    # observer's does not: the projection stays above the limit until the
    # restart lands, and an epsilon calls the round live before it has.
    assert "(current > limit) ? 0 : 1" in reader


def test_schema22_team_membership_wire_and_health_order() -> None:
    emit = function_body(CAPTURE, "stock ksc_emit_team_membership")
    assert 'triggered ^"team_membership^"' in emit
    for field in ("matchid", "half", "team", "old_team", "game_time", "event_epoch", "sequence"):
        assert f'({field} ^"%' in emit, f"team membership wire field missing: {field}"
    assert "ksc_event_context(matchid" in emit
    assert "ksc_buffer(line, KSC_EVENT_TEAM_MEMBERSHIP)" in emit
    assert "g_kscAttempted[KSC_EVENT_TEAM_MEMBERSHIP]++" in emit
    assert "g_kscDroppedByType[KSC_EVENT_TEAM_MEMBERSHIP]++" in emit
    forward = function_body(CAPTURE, "public dod_client_changeteam")
    assert "ksc_emit_team_membership(id, team, oldteam)" in forward

    manifest = re.search(r'#define\s+KSC_CAPABILITIES\s+"([^"]+)"', CAPTURE)
    assert manifest and "team_membership" in manifest.group(1)
    enum = function_body(CAPTURE, "enum {")
    assert enum.index("KSC_EVENT_TEAM_MEMBERSHIP") < enum.index("KSC_EVENT_GRENADE_ENTITY")
    names = function_body(CAPTURE, "new const g_kscEventNames")
    assert names.index('"team_membership"') < names.index('"grenade_entity"')


def test_wire_line_fits_capture_buffer() -> None:
    # ksc_player_str itself caps at 95 characters and DODX caps match ids at
    # 63. Use maximum-width signed numeric values as well; truncating this line
    # would silently make the daemon regex stop matching trailing properties.
    # EVERY field, through to the trailing sequence. Measuring only as far as
    # (slot ...) compared 363 characters against the limit and passed while the
    # real line was 476 and overrunning it -- and the first thing an overrun
    # costs is the sequence the daemon places the marker by.
    line = (
        f'"{"P" * 95}" triggered "life_boundary" '
        f'(matchid "{"M" * 63}") (half "255") (event_epoch "-2147483648") '
        f'(game_time "-2147483648.00") '
        f'(kind "start") (reason "context_live") (team "-2147483648") '
        f'(class "-2147483648") (slot "32") (round_live "1") '
        f'(shots "-2147483648") (shots_hitscan "-2147483648") '
        f'(first_shot_delay "-2147483648.00") (sequence "-2147483648")'
    )
    capture_buffer = re.search(r"#define\s+KSC_LIFE_BUF_LINE_LEN\s+(\d+)", CAPTURE)
    assert capture_buffer, "missing KSC_LIFE_BUF_LINE_LEN"
    assert len(line) < int(capture_buffer.group(1)), (
        f"worst-case life marker is {len(line)} bytes, buffer is "
        f"{capture_buffer.group(1)}"
    )


def test_clocked_frag_and_assist_lines_fit_general_buffer() -> None:
    player = "P" * 95
    victim = "V" * 95
    weapon = "W" * 31
    number = "-2147483648"
    sequence = "2147483647"  # a parent link is positive or absent
    position = f"{number} {number} {number}"
    matchid = "M" * 63
    frag = (
        f'"{player}" triggered "frag_context" against "{victim}" with "{weapon}" '
        + " ".join(
            f'({field} "{number}")'
            for field in (
                "headshot", "k_prone", "v_prone", "k_scope", "v_scope",
                "k_clip", "k_ammo", "v_clip", "v_ammo",
            )
        )
        + f' (k_position "{position}") (v_position "{position}") '
        + f'(is_last_flag_defense "{number}") '
        + " ".join(
            f'({field} "{number}.0")'
            for field in ("k_yaw", "k_pitch", "v_yaw", "v_pitch")
        )
        + f' (matchid "{matchid}") '
        + f'(half "255") (game_time "{number}.00") (event_epoch "2147483647") '
        + f'(sequence "{sequence}")'
        # ksc_causal_suffix appends the life parent here; the frag has no frag
        # parent (migration 054 fixes which stream carries which).
        + f' (causal_parent_life "{sequence}")'
    )
    assist = (
        f'"{player}" triggered "assist" against "{victim}" '
        f'(assister_position "{position}") (victim_position "{position}") '
        f'(matchid "{matchid}") (half "255") (event_epoch "2147483647") '
        f'(game_time "{number}.00") (sequence "{sequence}")'
        # Both parents, which is the widest suffix the helper can append.
        f' (causal_parent_life "{sequence}") (causal_parent_frag "{sequence}")'
    )
    general = re.search(r"#define\s+KSC_BUF_LINE_LEN\s+(\d+)", CAPTURE)
    assert general
    size = int(general.group(1))
    assert len(frag) < size, (len(frag), size)
    assert len(assist) < size, (len(assist), size)


def test_allowed_boundary_pairs() -> None:
    assert 'ksc_life_start(id, "spawn")' in CAPTURE
    assert 'ksc_emit_life_boundary(id, matchid, "start", "context_live")' in CAPTURE
    assert 'ksc_life_end(victim, "death", life_seq)' in CAPTURE


def test_non_playing_team_is_normalized_for_wire_contract() -> None:
    body = function_body(CAPTURE, "ksc_emit_life_boundary")
    assert "if (team != 1 && team != 2)" in body
    assert "team = 0" in body
    assert 'ksc_emit_life_boundary(id, matchid, "end", "disconnect")' in CAPTURE


def test_spawn_and_death_ordering() -> None:
    spawn = function_body(CAPTURE, "public dod_client_spawn")
    before(spawn, "ksc_clear_damage_row(id)", 'ksc_life_start(id, "spawn")')

    death = function_body(CAPTURE, "stock ksc_on_death")
    before(death, 'ksc_life_end(victim, "death", life_seq)', "ksc_queue_break_candidate")
    before(death, 'ksc_life_end(victim, "death", life_seq)', "if (ksc_enabled())")


def test_disconnect_precedes_slot_clear_and_pause_gate() -> None:
    disconnected = function_body(STATS, "public client_disconnected")
    before(disconnected, "ksc_on_disconnect(id)", "ksc_clear_player(id)")
    before(disconnected, "ksc_on_disconnect(id)", "if ( is_user_bot(id) || !isDSMActive() )")


def test_disconnect_latency_is_read_before_the_reset() -> None:
    # Resetting first logged every player's average ping as 0.
    disconnected = function_body(STATS, "public client_disconnected")
    before(disconnected, "iPingSum = g_pingSum[id], iPingCount = g_pingCount[id]",
           "g_pingSum[ id ] = g_pingCount[ id ] = 0")
    before(disconnected, "g_pingSum[ id ] = g_pingCount[ id ] = 0", "is_user_bot(id)")
    assert "iPing = has_ping ? iPingSum / iPingCount : 0" in disconnected
    # One line per disconnect at most, and none when no sample was taken.
    assert disconnected.count('triggered ^"latency^"') == 2
    assert disconnected.count("if (has_ping)") == 2


def test_disconnect_purges_break_queue_by_zeroing() -> None:
    # A queued candidate outlives its killer by up to KSC_BREAK_WINDOW polls,
    # and slots recycle. The purge must ZERO matching killer/victim entries,
    # never remove them: the victim's delayed zone decrement still consumes a
    # queue slot in FIFO order, so removal would shift that drop onto the next
    # queued candidate. Zeroed entries are inert in both emitters (range guard
    # in ksc_emit_break; "-" victim in ksc_emit_break_context).
    purge = function_body(CAPTURE, "stock ksc_break_purge_player")
    assert "g_kscBreakQ[f][q] = 0" in purge
    assert "g_kscBreakVictim[f][q] = 0" in purge
    assert "g_kscBreakCount[f]--" not in purge  # zero, never compact
    assert "ksc_break_shift" not in purge

    clear = function_body(CAPTURE, "stock ksc_clear_player")
    assert "ksc_break_purge_player(id)" in clear

    emit = function_body(CAPTURE, "stock ksc_emit_break")
    before(emit, "if (breaker < 1 || breaker > MAX_PLAYERS)",
           "ksc_player_str(breaker")
    context = function_body(CAPTURE, "stock ksc_emit_break_context")
    assert 'copy(victim_str, charsmax(victim_str), "-")' in context


def test_context_baseline_precedes_objective_early_return() -> None:
    poll = function_body(CAPTURE, "public ksc_zone_poll_task")
    before(poll, "ksc_sync_life_context()", "if (!ksc_enabled())")
    before(poll, "ksc_sync_life_context()", "if (g_kscFlagCount <= 0)")

    sync = function_body(CAPTURE, "stock ksc_sync_life_context")
    assert "!is_user_connected(id) || !is_user_alive(id)" in sync
    before(sync, "ksc_event_context(checked_matchid", "if (!matchid[0]")
    before(sync, "if (g_kscLifeOpen[id])", '"start", "context_live"')
    assert '"start", "context_live"' in sync
    assert "g_kscLifeBaselinePending = !all_queued" in sync
    assert "else\n\t\t\tall_queued = false" in sync

    observe = function_body(CAPTURE, "stock ksc_observe_life_context")
    assert "if (!matchid[0])" in observe
    assert "g_kscLifeMatchId[0] = 0" in observe
    assert "g_kscLifeBaselinePending = true" in observe
    assert "if (equal(matchid, g_kscLifeMatchId))" in observe


def test_capture_flush_precedes_every_stats_flush_gate() -> None:
    flush = function_body(STATS, "public dod_stats_flush")
    before(flush, "ksc_flush()", "if ( !is_user_connected(id) || !isDSMActive() )")
    before(flush, "ksc_flush()", "if ( is_user_bot(id) )")


def test_life_boundaries_have_truthful_ordered_queue() -> None:
    life_queue = function_body(CAPTURE, "stock bool:ksc_life_buffer")
    assert "KSC_LIFE_BUF_MAX_ENTRIES" in life_queue
    assert "g_kscLifeDropped++" in life_queue
    assert "return false" in life_queue
    assert "return true" in life_queue

    emit = function_body(CAPTURE, "stock bool:ksc_emit_life_boundary")
    assert "new bool:queued = ksc_life_buffer(line)" in emit
    assert "return queued" in emit
    assert "ksc_buffer(line)" not in emit

    flush = function_body(CAPTURE, "stock ksc_flush")
    assert "min(min(data_at, life_at), min(untracked_at, chatter_at))" in flush
    assert "g_kscLifeBuffer[life_i]" in flush
    assert "g_kscBuffer[data_i]" in flush
    assert "dropped %d LIFE boundary" in flush


def _confirmation_activation_model(pending_facts: int, trigger: str,
                                   confirms: bool = True):
    """Executable truth table for candidate -> confirmed producer activation.

    manifest still draws from the shared g_kscSequence (metadata about the
    stream, not a stream of its own) and is always 1 right after
    ksc_reset_health(). The triggering fact draws from its OWN per-type
    counter (ksc_next_type_sequence) since the 2026-09-12 fix -- it no longer
    shares g_kscSequence with manifest, so it is 1 too, not a chained 2.
    sequence_last (a health-marker-only field, decorative -- capture_health's
    real per-type continuity comes from ktpObserveCaptureMarker's own
    first/last, not this) reflects g_kscSequence at health-emit time, which
    only manifest has touched, so it stays 1 regardless of the trigger.
    """
    wire = [
        {"kind": "pending", "matchid": "-", "half": 0, "sequence": 0}
        for _ in range(pending_facts)
    ]
    counters = {"attempted": 0, "enqueued": 0, "emitted": 0}

    if not confirms:
        # Context end drains diagnostics but emits no authorization or health.
        return wire, counters, None

    # Confirmation starts a fresh stream only after the pending ring drains.
    wire.append({"kind": "manifest", "matchid": "confirmed",
                 "half": 1, "sequence": 1})
    counters = {"attempted": 1, "enqueued": 1, "emitted": 1}
    wire.append({"kind": trigger, "matchid": "confirmed",
                 "half": 1, "sequence": 1})
    health = {**counters, "sequence_last": 1, "emitted_health": True}
    return wire, counters, health


def test_delayed_dodx_context_activates_only_on_exact_confirmation() -> None:
    start = function_body(CAPTURE, "stock ksc_on_match_start")
    assert "ksc_close_producer_context()" in start
    assert "copy(g_kscProducerMatchId" in start
    for forbidden in ("ksc_reset_health()", "ksc_emit_manifest(",
                      "ksc_flag_positions_task()"):
        assert forbidden not in start

    activate = function_body(CAPTURE, "stock bool:ksc_activate_producer_context")
    before(activate, "ksc_flush()", "ksc_reset_health()")
    before(activate, "ksc_reset_health()",
           "g_kscProducerContextConfirmed = true")
    before(activate, "g_kscProducerContextConfirmed = true",
           "ksc_emit_manifest(")
    assert "g_kscOwnershipBaselinePending = true" in activate
    assert "g_kscLifeBaselinePending = true" in activate

    context = function_body(CAPTURE, "stock bool:ksc_event_context")
    before(context, "!equal(dodx_matchid, g_kscProducerMatchId)",
           "ksc_activate_producer_context()")
    before(context, "ksc_activate_producer_context()",
           "copy(matchid, len, g_kscProducerMatchId)")

    # Confirmation by an ordinary fact: 0-3 pending facts drain first, then the
    # manifest is sequence 1 and the triggering fact is ALSO sequence 1 -- its
    # own per-type stream's first entry, independent of manifest's counter.
    for pending_facts in range(4):
        wire, counters, health = _confirmation_activation_model(
            pending_facts, "frag")
        assert [row["sequence"] for row in wire[:pending_facts]] == (
            [0] * pending_facts)
        assert [row["kind"] for row in wire[pending_facts:]] == (
            ["manifest", "frag"])
        assert [row["sequence"] for row in wire[pending_facts:]] == [1, 1]
        assert counters == {"attempted": 1, "enqueued": 1, "emitted": 1}
        assert health == {"attempted": 1, "enqueued": 1, "emitted": 1,
                          "sequence_last": 1, "emitted_health": True}

    # Confirmation by the zone path has the same contract; its first direct
    # flag-position fact is sequence 1 on its own per-type stream, not chained
    # after manifest's.
    wire, counters, health = _confirmation_activation_model(2, "flag_position")
    assert [(row["kind"], row["sequence"]) for row in wire] == [
        ("pending", 0), ("pending", 0),
        ("manifest", 1), ("flag_position", 1),
    ]
    assert counters == {"attempted": 1, "enqueued": 1, "emitted": 1}
    assert health["sequence_last"] == 1

    # A candidate that never confirms has no manifest and no health record.
    wire, counters, health = _confirmation_activation_model(
        3, "frag", confirms=False)
    assert [row["kind"] for row in wire] == ["pending"] * 3
    assert [row["sequence"] for row in wire] == [0, 0, 0]
    assert counters == {"attempted": 0, "enqueued": 0, "emitted": 0}
    assert health is None

    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    assert "if (g_kscProducerContextConfirmed" in close
    before(close, "ksc_flush()", "ksc_emit_health(")

    untracked = function_body(CAPTURE, "stock bool:ksc_untracked_buffer")
    assert "g_kscAttempted" not in untracked
    assert "g_kscEnqueued" not in untracked
    assert "g_kscDroppedByType" not in untracked
    # Its own pool; test_capture_buffers.py runs the pools rather than reading them.
    assert "g_kscBuffer[" not in untracked and "g_kscBufferCount" not in untracked

    flush = function_body(CAPTURE, "stock ksc_flush")
    assert "ksc_log_retain(g_kscUntrackedBuffer[untracked_i], KSC_EVENT_UNTRACKED)" in flush

    # Each stream's continuity now has to be measured against its OWN sequence
    # space (ksc_next_type_sequence), not the shared g_kscSequence counter that
    # numbers every stream together -- see ksc_next_type_sequence's comment.
    # ksc_on_death's sequence call belongs to the assist loop inside it.
    for signature, event_type in (
        ("stock ksc_emit_damage", "KSC_EVENT_DAMAGE"),
        ("stock ksc_emit_frag_context", "KSC_EVENT_FRAG"),
        ("stock ksc_on_death", "KSC_EVENT_ASSIST"),
        ("stock ksc_emit_break", "KSC_EVENT_BREAK"),
        ("stock ksc_emit_break_context", "KSC_EVENT_BREAK"),
    ):
        body = function_body(CAPTURE, signature)
        assert "bool:tracked = ksc_optional_event_context(" in body
        assert "if (!tracked && !untracked)" in body
        assert f"tracked ? ksc_next_type_sequence({event_type}) : 0" in body
        assert "ksc_buffer_event(" in body

    # Candidate-unconfirmed direct flag metadata must not leak a claimed half
    # (or even a sentinel per-half retry); map-load metadata without a candidate
    # keeps its historical sequence-0 form.
    flag = function_body(CAPTURE, "stock ksc_emit_flag_position")
    assert "bool:had_candidate = g_kscProducerMatchId[0]" in flag
    assert "if (had_candidate || !g_kscAllowUntrackedEvents)" in flag
    before(flag, "if (had_candidate || !g_kscAllowUntrackedEvents)",
           'log_message("KTP_FLAG_POSITION')
    before(flag, "ksc_event_context(", "ksc_next_type_sequence(KSC_EVENT_FLAG_POSITION)")

    ownership = function_body(CAPTURE, "stock ksc_ensure_ownership_baseline")
    before(ownership, "ksc_emit_flag_position(f)", "ksc_emit_flag_state(")


def test_authoritative_producer_context_and_clocks() -> None:
    assert "public ktp_match_start" in STATS
    assert "public ktp_half_end" in STATS
    assert "public ktp_match_end" in STATS
    normalize = function_body(CAPTURE, "stock ksc_normalize_match_half")
    assert "half == 1 || half == 2" in normalize
    assert "half - 98" in normalize  # MatchHandler 101=OT1 -> DB half 3.
    context = function_body(CAPTURE, "stock bool:ksc_event_context")
    assert "dodx_get_match_id" in context
    assert "!equal(dodx_matchid, g_kscProducerMatchId)" in context
    confirmed_start = context.index("if (g_kscProducerContextConfirmed)")
    confirmed_end = context.index("\t\treturn false", confirmed_start)
    confirmed_invalidation = context[confirmed_start:confirmed_end]
    assert "ksc_close_producer_context()" in confirmed_invalidation
    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    assert "ksc_break_reset_boundary()" in close
    before(close, "ksc_break_reset_boundary()", "g_kscProducerMatchId[0] = 0")
    assert "g_kscProducerMatchId[0] = 0" in close
    assert 'copy(matchid, len, "-")' in context
    assert "matchid[0] = 0" not in context

    for signature in (
        "stock ksc_emit_damage",
        "stock ksc_emit_frag_context",
        "stock ksc_on_death",
    ):
        body = function_body(CAPTURE, signature)
        for field in ("matchid", "half", "event_epoch", "game_time"):
            assert field in body, f"{signature} missing producer field {field}"


def _functions_assigning(source: str, statement: str) -> list[str]:
    names = []
    for match in re.finditer(r"^(?:stock|public) (?:\w+:)?(\w+)\(", source, re.M):
        if statement in function_body(source[match.start():], match.group(0)):
            names.append(match.group(1))
    return names


def test_untracked_gate_reopens_only_at_a_clean_match_end() -> None:
    # Closing a context shuts untracked damage/frag/assist/break rows off. Before
    # this, only the next match start reopened them, so pub play after a server's
    # first match was lost until the process restarted.
    assert _functions_assigning(CAPTURE, "g_kscAllowUntrackedEvents = true") == [
        "ksc_on_match_start", "ksc_on_match_end"]
    assert _functions_assigning(CAPTURE, "g_kscAllowUntrackedEvents = false") == [
        "ksc_close_producer_context", "ksc_activate_producer_context"]

    # Only the match-end forward can reopen; the H1 end is a match in progress.
    match_end = function_body(STATS, "public ktp_match_end")
    assert "ksc_on_match_end(matchId, map)" in match_end
    assert "ksc_on_match_context_end(" not in match_end
    half_end = function_body(STATS, "public ktp_half_end")
    assert "ksc_on_match_context_end(matchId)" in half_end
    assert "ksc_on_match_end(" not in half_end

    # Close first, then reopen only with no context held: a newer match's
    # candidate or stream must keep the gate exactly where its own start left it.
    end = function_body(CAPTURE, "stock ksc_on_match_end")
    before(end, "ksc_on_match_context_end(matchid)",
           "g_kscAllowUntrackedEvents = true")
    reopen = end[end.index("ksc_on_match_context_end(matchid)"):]
    assert ("if (!g_kscProducerMatchId[0] && ksc_match_end_is_clean(map))"
            in reopen)

    # Clean means the forward names the map being played. The abandon path
    # fires from the next map with the old map's name; an empty name fails closed.
    clean = function_body(CAPTURE, "stock bool:ksc_match_end_is_clean")
    before(clean, "if (!map[0])", "get_mapname(current")
    before(clean, "get_mapname(current", "if (!equali(map, current))")
    assert clean.count("return true") == 1
    before(clean, "if (!equali(map, current))", "return true")

    # The other closing edges still leave it shut.
    context_end = function_body(CAPTURE, "stock ksc_on_match_context_end")
    assert "g_kscAllowUntrackedEvents" not in context_end
    context = function_body(CAPTURE, "stock bool:ksc_event_context")
    assert "g_kscAllowUntrackedEvents" not in context


def test_match_start_emits_outgoing_half_health_before_reset() -> None:
    # ktp_half_end fires only with half=1 and ktp_match_end only at true match
    # end, so H2->OT and OT->OT boundaries arrive solely as the next
    # ktp_match_start. The outgoing half's health record must be emitted there
    # before the later context activation resets its counters.
    start = function_body(CAPTURE, "stock ksc_on_match_start")
    assert "ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)" in start
    activate = function_body(CAPTURE, "stock bool:ksc_activate_producer_context")
    assert "ksc_reset_health()" in activate
    before(start, "ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)",
           "ksc_close_producer_context()")
    # The emit must be flushed-behind and guarded on a still-populated context,
    # and must run before either branch overwrites that context.
    before(start, "ksc_flush()",
           "ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)")
    before(start, "ksc_emit_health(g_kscProducerMatchId, g_kscProducerHalf)",
           "copy(g_kscProducerMatchId, charsmax(g_kscProducerMatchId), matchid)")


def test_plugin_end_drains_private_capture() -> None:
    plugin_end = function_body(STATS, "public plugin_end")
    assert "ksc_shutdown()" in plugin_end
    shutdown = function_body(CAPTURE, "stock ksc_shutdown")
    before(shutdown, "ksc_objective_reset_all(true)", "ksc_flush()")
    assert "ksc_grenade_cache_clear_all()" in shutdown


def _round_clock_model(previous: float, current: float, limit: float,
                       pending: bool) -> tuple[bool, float, bool]:
    """Executable truth table for the Pawn round-clock suppression contract."""
    if current < 0.0:
        return True, -1.0, True

    countdown = limit > 0.0 and current > limit
    rebased = previous >= 0.0 and current > previous + 0.01
    pending = pending or rebased or countdown
    suppress_now = pending
    if pending and not countdown:
        pending = False
    return suppress_now, current, pending


def test_round_clock_rebase_algorithm() -> None:
    # Ordinary countdown samples only decrease and must not discard candidates.
    assert _round_clock_model(900.0, 899.5, 1800.0, False) == (
        False, 899.5, False)

    # An upward engine rebase suppresses the current baseline even when the
    # restart completes too quickly to expose an above-limit countdown sample.
    assert _round_clock_model(899.5, 1800.0, 1800.0, False) == (
        True, 1800.0, False)

    # The underlying clock is monotone between engine rebases. Keep only a
    # tiny float-noise tolerance so a short/stalled restart cannot hide a
    # real completion jump behind a 250ms threshold.
    assert _round_clock_model(100.0, 100.02, 1800.0, False) == (
        True, 100.02, False)
    assert _round_clock_model(100.0, 100.005, 1800.0, False) == (
        False, 100.005, False)

    # During a projected restart countdown the suppression stays armed and
    # clears candidates even when a new death queues one between polls. The
    # first at-limit completion sample is also suppressed as the fresh zeroed
    # baseline, then ordinary evaluation resumes.
    pending = False
    queue_count = 1
    suppress, previous, pending = _round_clock_model(
        899.5, 1801.0, 1800.0, pending)
    if suppress:
        queue_count = 0
    assert (suppress, previous, pending, queue_count) == (
        True, 1801.0, True, 0)

    queue_count = 1  # a kill arrives during the projected countdown
    suppress, previous, pending = _round_clock_model(
        previous, 1800.01, 1800.0, pending)
    if suppress:
        queue_count = 0
    assert (suppress, previous, pending, queue_count) == (
        True, 1800.01, True, 0)

    queue_count = 1  # completion must suppress this candidate as well
    suppress, previous, pending = _round_clock_model(
        previous, 1800.0, 1800.0, pending)
    if suppress:
        queue_count = 0
    assert (suppress, previous, pending, queue_count) == (
        True, 1800.0, False, 0)
    assert _round_clock_model(1800.0, 1799.5, 1800.0, False) == (
        False, 1799.5, False)

    # An unavailable authoritative clock stays fail-closed indefinitely. Every
    # poll clears candidates while refreshing live count baselines.
    assert _round_clock_model(-1.0, -1.0, -1.0, True) == (
        True, -1.0, True)
    assert _round_clock_model(-1.0, -1.0, -1.0, False) == (
        True, -1.0, True)

    pending = False
    for _ in range(3):
        queue_count = 1  # a death can queue between any two unavailable polls
        suppress, previous, pending = _round_clock_model(
            -1.0, -1.0, -1.0, pending)
        if suppress:
            queue_count = 0
        assert (suppress, previous, pending, queue_count) == (
            True, -1.0, True, 0)

    # Recovery consumes one fresh baseline before ordinary evaluation resumes.
    suppress, previous, pending = _round_clock_model(
        -1.0, 900.0, 1800.0, True)
    assert (suppress, previous, pending) == (True, 900.0, False)
    assert _round_clock_model(previous, 899.5, 1800.0, pending) == (
        False, 899.5, False)


def test_round_clock_source_and_ordering_contract() -> None:
    assert re.search(
        r"#define\s+KSC_ROUND_REBASE_EPSILON\s+0\.01(?:\s|$)", CAPTURE)
    observe = function_body(CAPTURE, "stock bool:ksc_break_observe_round_clock")
    assert "dodx_get_round_time()" in observe
    unavailable = observe[observe.index("if (current < 0.0)"):
                          observe.index("new Float:limit")]
    assert "g_kscLastRoundTime = -1.0" in unavailable
    assert "g_kscBreakBaselineSuppressed = true" in unavailable
    assert "return true" in unavailable
    assert "current > g_kscLastRoundTime + KSC_ROUND_REBASE_EPSILON" in observe
    assert "current > limit" in observe
    assert "KSC_ROUND_RESTART_MARGIN" not in CAPTURE
    before(observe, "new bool:suppress_now", "!countdown")

    poll = function_body(CAPTURE, "public ksc_zone_poll_task")
    before(poll, "if (!ksc_enabled())", "ksc_break_observe_round_clock()")
    disabled = poll[poll.index("if (!ksc_enabled())"):
                    poll.index("ksc_ensure_ownership_baseline()")]
    assert "ksc_break_clear_all()" in disabled
    assert "g_kscBreakBaselineSuppressed = true" in disabled
    before(poll, "ksc_break_observe_round_clock()", "for (new f = 0;")
    before(poll, "ksc_break_clear_all()", "for (new f = 0;")
    assert "if (!suppress_breaks && g_kscBreakCount[f] > 0)" in poll
    before(poll, "if (!suppress_breaks", "g_kscPrevAllies[f] = ac")

    clear_all = function_body(CAPTURE, "stock ksc_break_clear_all")
    assert "f < g_kscFlagCount" in clear_all
    assert "ksc_break_clear(f)" in clear_all

    reset = function_body(CAPTURE, "stock ksc_break_reset_boundary")
    assert "ksc_break_clear_all()" in reset
    assert "g_kscLastRoundTime = -1.0" in reset
    assert "g_kscBreakBaselineSuppressed = true" in reset

    start = function_body(CAPTURE, "stock ksc_on_match_start")
    before(start, "ksc_close_producer_context()", "ksc_normalize_match_half")
    end = function_body(CAPTURE, "stock ksc_on_match_context_end")
    assert "ksc_close_producer_context()" in end
    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    before(close, "ksc_break_reset_boundary()", "ksc_flush()")

    controlpoints = function_body(CAPTURE, "public controlpoints_init")
    assert "g_kscLastRoundTime = -1.0" in controlpoints
    assert "g_kscBreakBaselineSuppressed = true" in controlpoints


def _effective_teamkill_model(*, tk: bool, killer: int, victim: int,
                              connected: set[int], killer_team: int,
                              victim_team: int) -> bool:
    """Executable truth table for the producer's degraded-TK repair."""
    if tk:
        return True
    if not (1 <= killer <= 32 and 1 <= victim <= 32) or killer == victim:
        return False
    if killer not in connected or victim not in connected:
        return False
    return killer_team in (1, 2) and killer_team == victim_team


def test_sustained_round_clock_unavailability_is_announced_once() -> None:
    # mp_timelimit 0 keeps dodx_get_round_time() at -1.0 forever, which keeps
    # break suppression fail-closed on every poll. That stays deliberate, but
    # it must announce itself: one log_amx per unavailable episode, re-armed
    # only by a valid clock reading.
    assert re.search(
        r"#define\s+KSC_ROUND_CLOCK_WARN_POLLS\s+\d+", CAPTURE)
    observe = function_body(CAPTURE, "stock bool:ksc_break_observe_round_clock")
    unavailable = observe[observe.index("if (current < 0.0)"):
                          observe.index("new Float:limit")]
    assert "KSC_ROUND_CLOCK_WARN_POLLS" in unavailable
    assert "log_amx(" in unavailable
    # One-shot: the counter parks at -1 after warning...
    before(unavailable, "log_amx(", "g_kscRoundClockUnavailPolls = -1")
    # ...and only a valid reading re-arms it, after the unavailable branch.
    before(observe, "return true", "g_kscRoundClockUnavailPolls = 0")
    assert "g_kscRoundClockUnavailPolls = 0" in observe


def test_effective_teamkill_covers_degraded_deathmsg_path() -> None:
    both = {1, 2}
    # The regression case: DeathMsg reports TK=0, but two live Allies are still
    # authoritatively a teamkill and must target neither Frags nor cap_break.
    assert _effective_teamkill_model(
        tk=False, killer=1, victim=2, connected=both,
        killer_team=1, victim_team=1)
    assert _effective_teamkill_model(
        tk=False, killer=1, victim=2, connected=both,
        killer_team=2, victim_team=2)
    assert _effective_teamkill_model(
        tk=True, killer=1, victim=2, connected=both,
        killer_team=1, victim_team=2)
    assert not _effective_teamkill_model(
        tk=False, killer=1, victim=2, connected=both,
        killer_team=1, victim_team=2)
    assert not _effective_teamkill_model(
        tk=False, killer=1, victim=1, connected={1},
        killer_team=1, victim_team=1)
    assert not _effective_teamkill_model(
        tk=False, killer=1, victim=2, connected=both,
        killer_team=3, victim_team=3)
    assert not _effective_teamkill_model(
        tk=False, killer=1, victim=2, connected={1},
        killer_team=1, victim_team=1)


def test_effective_teamkill_controls_both_producer_consumers() -> None:
    helper = function_body(CAPTURE, "stock bool:ksc_effective_teamkill")
    assert "if (TK)" in helper
    assert "killer == victim" in helper
    assert "is_user_connected(killer)" in helper
    assert "is_user_connected(victim)" in helper
    assert "killer_team != KSC_TEAM_ALLIES" in helper
    assert "killer_team != KSC_TEAM_AXIS" in helper
    assert "killer_team == get_user_team(victim)" in helper

    death = function_body(CAPTURE, "stock ksc_on_death")
    assert "new bool:effectiveTeamkill = ksc_effective_teamkill(" in death
    assert "ksc_queue_break_candidate(killer, victim, effectiveTeamkill)" in death
    assert "if (ksc_enabled() && !effectiveTeamkill)" in death
    before(death, "ksc_effective_teamkill(", "ksc_queue_break_candidate(")
    before(death, "ksc_effective_teamkill(", "ksc_emit_frag_context(")

    queue = function_body(CAPTURE, "stock ksc_queue_break_candidate")
    assert "if (teamkill || killer == victim)" in queue


def test_split_loader_resolver_uses_only_declared_loaded_game_dll() -> None:
    helper = function_body(
        GAMECONFIGS, "static bool ResolveLoadedMetamodGameDll")
    assert "GET_GAME_DIR(gameDir)" in helper
    assert "realpath(candidates[i], nullptr)" in helper
    assert "dlopen(resolvedPath, RTLD_LAZY | RTLD_NOLOAD)" in helper
    assert 'dlsym(handle, "GiveFnptrsToDll")' in helper
    assert "GetEntityInit" not in helper
    assert "worldspawn" not in helper
    before(helper, "realpath(candidates[i], nullptr)",
           "dlopen(resolvedPath, RTLD_LAZY | RTLD_NOLOAD)")
    relative = helper[helper.index("GET_GAME_DIR(gameDir)"):]
    before(relative, "candidates[candidateCount++] = modRelative",
           "candidates[candidateCount++] = gameDll")


def test_split_loader_resolver_verifies_anchor_file_identity() -> None:
    helper = function_body(
        GAMECONFIGS, "static bool ResolveLoadedMetamodGameDll")
    for fragment in (
        "dladdr(anchor, &info)",
        "stat(resolvedPath, &requestedStat)",
        "stat(info.dli_fname, &resolvedStat)",
        "requestedStat.st_dev == resolvedStat.st_dev",
        "requestedStat.st_ino == resolvedStat.st_ino",
    ):
        assert fragment in helper
    before(helper, "requestedStat.st_ino == resolvedStat.st_ino",
           "*baseAddress = info.dli_fbase")
    before(helper, "dlclose(handle)", "return true")
    # The mismatch out-param may only be raised for a candidate that was
    # actually mapped (a NOLOAD handle existed) and then failed the identity
    # check -- a merely-absent candidate must not read as a mismatch.
    assert "*identityMismatch = true;" in helper
    before(helper, "dlopen(resolvedPath, RTLD_LAZY | RTLD_NOLOAD)",
           "*identityMismatch = true;")
    before(helper, "if (!valid && identityMismatch)", "if (valid)")


def test_split_loader_resolver_preserves_direct_paths() -> None:
    resolver = function_body(
        GAMECONFIGS, "bool CGameConfigManager::ResolveLibraryInfo")
    assert "g_bRunningWithMetamod" in resolver
    assert 'get_localinfo("mm_gamedll", "")' in resolver
    assert "reinterpret_cast<void*>(MDLL_Spawn)" in resolver
    assert "g_pGameEntityInterface->pfnSpawn" in resolver
    assert resolver.count("ResolveLoadedMetamodGameDll(") == 1
    assert resolver.count("!g_bRunningWithMetamod") == 1
    assert "Unable to prove declared mm_gamedll" in resolver
    assert 'strcmp(library, "server")' in resolver
    assert "if (!dladdr(symbol, &info))" in resolver
    before(resolver, 'get_localinfo("mm_gamedll", "")',
           "g_pGameEntityInterface->pfnSpawn")
    # A declared-but-not-loaded mm_gamedll is a stale localinfo (settable from
    # any cfg/rcon), not a split-loader topology: it must fall through to the
    # engine entity interface rather than permanently null-caching "server"
    # resolution. Only a genuine identity-check mismatch stays failed closed.
    assert "bool identityMismatch = false;" in resolver
    assert "if (identityMismatch)" in resolver
    assert "ignoring stale localinfo" in resolver
    before(resolver, "if (identityMismatch)", "ignoring stale localinfo")
    mismatch_start = resolver.index("if (identityMismatch)")
    mismatch_block = resolver[mismatch_start:resolver.index("ignoring stale localinfo")]
    assert "Unable to prove declared mm_gamedll" in mismatch_block
    assert "return false;" in mismatch_block


def test_split_loader_resolver_is_linux_and_no_load_only() -> None:
    assert "#define _GNU_SOURCE" in GAMECONFIGS
    assert GAMECONFIGS.count(
        "defined PLATFORM_LINUX && defined RTLD_NOLOAD") >= 2
    assert "dlopen(resolvedPath, RTLD_NOW)" not in GAMECONFIGS
    assert "dlopen(resolvedPath, RTLD_LAZY)" not in GAMECONFIGS
    # RTLD_NOW would promote a lazily bound game DLL to eager relocation and
    # can hard-fail resolution; the helper only dlsyms one exported symbol.
    assert "dlopen(resolvedPath, RTLD_NOW | RTLD_NOLOAD)" not in GAMECONFIGS


def test_physical_boundaries_do_not_use_stats_pause_gate() -> None:
    for signature in (
        "stock ksc_life_start",
        "stock ksc_life_end",
        "stock ksc_on_disconnect",
    ):
        body = function_body(CAPTURE, signature)
        assert "isDSMActive" not in body
        assert "dodstats_pause" not in body


def test_plugin_version() -> None:
    # Pattern match, not a frozen literal: a hardcoded version string here
    # breaks on every single version bump for no safety this test actually
    # buys (it happened to this exact assertion the last time PLUGIN_VERSION
    # moved). The real thing worth guarding is that the macro is defined and
    # well-formed, not which specific release it currently says.
    assert re.search(r'#define\s+PLUGIN_VERSION\s+"\d+\.\d+\.\d+"', STATS)


def test_schema23_manifest_and_two_second_position_contract() -> None:
    # A FLOOR, not a frozen literal -- for the reason test_plugin_version states two
    # functions up. What this test actually describes is the schema-23/24 contract, and
    # every later schema is a superset of it (the daemon authorizes on >= 23 plus a
    # per-capability bit, not on equality). Pinning == would break on every deliberate
    # bump while catching nothing a regression below the floor does not.
    contract = re.search(r"#define\s+KSC_SCHEMA_CONTRACT\s+(\d+)(?:\s|$)", CAPTURE)
    assert contract, "KSC_SCHEMA_CONTRACT is missing or malformed"
    assert int(contract.group(1)) >= 24, (
        f"schema contract went backwards to {contract.group(1)}; the daemon gates on it")
    assert re.search(r"#define\s+KSC_POSITION_BROADCAST_SECS\s+2\.0(?:\s|$)", CAPTURE)
    for capability in ("objective_attempt", "grenade_entity", "position_state", "map_revision", "move"):
        assert capability in re.search(
            r'#define\s+KSC_CAPABILITIES\s+"([^"]+)"', CAPTURE).group(1)
    for capability in ("objective_attempt", "grenade_entity"):
        assert f'"{capability}"' in CAPTURE
    assert re.search(r"#define\s+KSC_BUF_FLUSH_SECS\s+5\.0", CAPTURE)
    assert re.search(r"#define\s+KSC_BUF_MAX_ENTRIES\s+128", CAPTURE)
    positions = function_body(CAPTURE, "public ksc_position_broadcast_task")
    before(positions, "if (!is_user_connected(id))", "new alive = is_user_alive(id)")
    assert 'new spectator = (team == 3) ? 1 : 0' in positions
    assert "if (!alive || spectator)" in positions
    for field in ("alive", "spectator", "map_revision"):
        assert f'({field} ^"%' in positions
    assert "g_kscMapRevision" in positions

    revision = function_body(CAPTURE, "stock bool:ksc_capture_map_revision")
    assert 'formatex(map_path, charsmax(map_path), "maps/%s.bsp", mapname)' in revision
    assert "hash_file(map_path, Hash_Sha256" in revision
    assert "!= 64" in revision
    activation = function_body(CAPTURE, "stock bool:ksc_activate_producer_context")
    before(activation, "if (!g_kscMapRevisionReady)", "g_kscProducerContextConfirmed = true")


def _objective_model(active, owner: int, is_capping: bool, team: int,
                     allies: int, axis: int):
    """Executable truth table matching ksc_objective_observe."""
    occupancy = allies if team == 1 else axis
    valid = is_capping and team in (1, 2) and team != owner and occupancy > 0
    events = []
    if active is None:
        return (["start"], (team, owner)) if valid else (events, None)
    old_team, owner_before = active
    if owner == old_team and owner != owner_before:
        return ["complete"], None
    if not valid:
        return ["stop"], None
    if team != old_team:
        return ["stop", "start"], (team, owner)
    return events, active


def test_objective_attempt_transition_contract() -> None:
    events, active = _objective_model(None, 2, True, 1, 2, 0)
    assert events == ["start"] and active == (1, 2)
    assert _objective_model(active, 2, True, 1, 2, 0) == ([], active)
    assert _objective_model(active, 1, False, 0, 0, 0) == (["complete"], None)
    assert _objective_model(active, 2, False, 0, 0, 0) == (["stop"], None)
    assert _objective_model(active, 0, True, 2, 1, 1) == (
        ["stop", "start"], (2, 0))
    assert _objective_model(None, 0, True, 1, 0, 0) == ([], None)

    observe = function_body(CAPTURE, "stock ksc_objective_observe")
    assert "active_occupancy > 0" in observe
    assert "owner == g_kscAttemptTeam[f]" in observe
    assert "owner != g_kscAttemptOwnerBefore[f]" in observe
    team_flip = observe[observe.index("if (capturing_team != g_kscAttemptTeam[f])"):]
    before(team_flip, 'ksc_objective_finish(f, "stop", "capture_stopped"',
           "ksc_objective_start(f, capturing_team")
    for forbidden in ("participant", "walked_off", "killed", "cap_break"):
        assert forbidden not in observe


def test_objective_attempt_restart_state_machine() -> None:
    # Restart suppression is a hard context edge: an open attempt closes once,
    # no start/complete is admitted during countdown, and ordinary observation
    # resumes only after the fresh-baseline poll has been consumed.
    active = (1, 2)
    events = [("stop", "context_reset")] if active else []
    active = None
    assert events == [("stop", "context_reset")] and active is None
    assert ([] if active is None else ["complete"]) == []
    assert ([] if True else _objective_model(None, 2, True, 1, 2, 0)[0]) == []
    assert _objective_model(None, 2, True, 1, 2, 0)[0] == ["start"]

    poll = function_body(CAPTURE, "public ksc_zone_poll_task")
    suppression = poll[poll.index("if (suppress_breaks)"):
                       poll.index("for (new f = 0;")]
    assert "ksc_objective_reset_all(true)" in suppression
    observe_call = poll.index("ksc_objective_observe(f")
    guard = poll.rfind("if (!suppress_breaks)", 0, observe_call)
    assert guard >= 0
    before(poll, "ksc_objective_reset_all(true)", "for (new f = 0;")


def test_objective_attempt_wire_identity_and_enum_contract() -> None:
    emit = function_body(CAPTURE, "stock bool:ksc_emit_objective_attempt")
    expected = (
        "kind", "matchid", "half", "map", "attempt_id", "flag_index",
        "flag_name", "capturing_team", "owner_before", "allies_in_zone",
        "axis_in_zone", "stop_reason", "game_time", "event_epoch", "sequence",
    )
    cursor = -1
    for field in expected:
        cursor = emit.index(f'({field} ^"%', cursor + 1)
    assert "wire_attempt_id = attempt_id ? attempt_id : event_sequence" in emit
    start = function_body(CAPTURE, "stock ksc_objective_start")
    assert "g_kscAttemptId[f] = sequence" in start
    finish = function_body(CAPTURE, "stock bool:ksc_objective_finish")
    assert "g_kscAttemptId[f]" in finish
    assert '"capture_stopped"' in CAPTURE
    assert '"context_reset"' in CAPTURE
    assert "walked_off" not in emit and "killed" not in emit


def _wire_sanitize(value: str) -> str:
    return "".join(
        "_" if ord(ch) < 32 or ord(ch) in (34, 40, 41, 92, 127) else ch
        for ch in value
    )


def _player_name_sanitize(value: str) -> str:
    return "".join(
        "_" if ord(ch) < 32 or ord(ch) in (34, 40, 41, 60, 62, 92, 127)
        else ch
        for ch in value
    )


def _parse_player_identity(value: str):
    # Exact field boundaries used by KTPHLStatsX ktpParsePlayerIdentity.
    return re.match(
        r'^(.*?)<(\d+)><([^<>]*)><([^<>]*)>(?:<([^<>]*)>)?.*$', value
    )


def _parse_marker_properties(line: str) -> dict[str, str]:
    # Same flat `(field "value")` convention consumed by the stats daemon.
    return dict(re.findall(r'\(([a-z_]+) "([^"]*)"\)', line))


def test_new_marker_strings_are_protocol_safe() -> None:
    sanitize = function_body(CAPTURE, "stock ksc_wire_sanitize")
    for unsafe in ("ch < 32", "ch == 34", "ch == 40", "ch == 41",
                   "ch == 92", "ch == 127"):
        assert unsafe in sanitize

    hostile_flag = 'Middle ") (sequence "999")\\\r\n'
    hostile_name = 'Bad\\Name") (kind "removed")<42><STEAM_0:1:9><Allies>'
    safe_flag = _wire_sanitize(hostile_flag)
    safe_owner = (
        _player_name_sanitize(hostile_name) +
        '<7><STEAM_0:1:123><Axis>'
    )
    line = (
        'KTP_TEST (flag_name "' + safe_flag + '") '
        '(owner "' + safe_owner + '") (sequence "7")'
    )
    parsed = _parse_marker_properties(line)
    assert parsed == {
        "flag_name": safe_flag,
        "owner": safe_owner,
        "sequence": "7",
    }
    assert parsed["sequence"] == "7"  # hostile text did not inject 999
    assert "<7><STEAM_0:1:123><Axis>" in parsed["owner"]
    for value in parsed.values():
        assert not any(ord(ch) < 32 or ord(ch) in (34, 40, 41, 92, 127)
                       for ch in value)

    objective = function_body(CAPTURE, "stock bool:ksc_emit_objective_attempt")
    for wire in ("wire_kind", "wire_matchid", "wire_map",
                 "wire_flag_name", "wire_stop_reason"):
        assert f"ksc_wire_sanitize(" in objective and wire in objective
    grenade = function_body(CAPTURE, "stock bool:ksc_emit_grenade_entity")
    for wire in ("wire_kind", "wire_matchid", "wire_map",
                 "wire_weapon_type", "wire_owner"):
        assert wire in grenade
    player = function_body(CAPTURE, "stock ksc_player_str")
    before(player, "ksc_player_name_sanitize(name", "formatex(raw")
    assert "safe_name, get_user_userid(id), safe_authid, safe_team" in player
    assert "ksc_wire_sanitize(raw, out, len)" in player


def test_hostile_player_name_cannot_spoof_identity_fields() -> None:
    hostile_name = 'Mallory<42><STEAM_0:1:999><Allies>'
    unsafe = hostile_name + '<7><STEAM_0:1:123><Axis>'
    unsafe_match = _parse_player_identity(unsafe)
    assert unsafe_match and unsafe_match.groups()[:4] == (
        "Mallory", "42", "STEAM_0:1:999", "Allies")

    safe = _player_name_sanitize(hostile_name) + '<7><STEAM_0:1:123><Axis>'
    safe_match = _parse_player_identity(safe)
    assert safe_match and safe_match.groups()[:4] == (
        "Mallory_42__STEAM_0:1:999__Allies_",
        "7", "STEAM_0:1:123", "Axis")

    sanitizer = function_body(CAPTURE, "stock ksc_player_name_sanitize")
    assert "ch == 60" in sanitizer and "ch == 62" in sanitizer


def test_grenade_entity_producer_contract() -> None:
    tracked = function_body(CAPTURE, "public dod_grenade_entity_tracked")
    removed = function_body(CAPTURE, "public dod_grenade_entity_removed")
    emit = function_body(CAPTURE, "stock bool:ksc_emit_grenade_entity")
    assert "ksc_grenade_cache_find(entindex, serial)" in tracked
    assert "ksc_player_str(owner" in tracked
    assert "g_kscGrenadeCacheOwner[slot]" in removed
    assert "ksc_grenade_cache_clear(slot)" in removed
    assert "public dod_grenade_explosion" not in CAPTURE
    for weapon in (13, 14, 36):
        assert f"wpnid == {weapon}" in function_body(
            CAPTURE, "stock bool:ksc_grenade_weapon_valid")
    for field in (
        "kind", "matchid", "half", "map", "entindex", "serial", "weapon_id",
        "weapon_type", "owner", "position", "game_time", "event_epoch", "sequence",
    ):
        assert f'({field} ^"%' in emit
    assert 'ksc_emit_grenade_entity("removed"' in removed
    assert "detonation" not in emit.lower()
    drop = function_body(CAPTURE, "public dod_grenade_entity_tracker_drop")
    assert "ksc_event_context" in drop
    assert "ksc_grenade_record_drop()" in drop
    record_drop = function_body(CAPTURE, "stock ksc_grenade_record_drop")
    assert "g_kscAttempted[KSC_EVENT_GRENADE_ENTITY]++" in record_drop
    assert "g_kscDroppedByType[KSC_EVENT_GRENADE_ENTITY]++" in record_drop


def _grenade_tracker_model(events, capacity=2, max_edicts=128):
    active: dict[tuple[int, int], int] = {}
    overflow_serial = [0] * max_edicts
    emitted = []
    for action, entindex, serial, weapon in events:
        key = (entindex, serial)
        if action == "clear":
            active.clear()
            overflow_serial = [0] * max_edicts
        elif action == "track":
            if (entindex <= 0 or entindex >= max_edicts or serial <= 0 or
                    weapon not in (13, 14, 36)):
                continue
            if key in active or overflow_serial[entindex] == serial:
                continue
            if len(active) < capacity:
                active[key] = weapon
                emitted.append(("tracked", key))
            else:
                overflow_serial[entindex] = serial
                emitted.append(("drop", key))
        elif action == "remove":
            if key in active:
                active.pop(key)
                emitted.append(("removed", key))
            elif 0 < entindex < max_edicts and overflow_serial[entindex] == serial:
                overflow_serial[entindex] = 0
    return emitted, active, overflow_serial


def test_grenade_tracker_saturation_reuse_and_recovery_model() -> None:
    emitted, active, overflow = _grenade_tracker_model([
        ("track", 40, 1, 13), ("track", 40, 1, 13),
        ("track", 41, 1, 14), ("track", 42, 1, 36),
        ("track", 42, 1, 36), ("track", 43, 0, 13),
        ("track", 44, 1, 29), ("track", 45, 1, 40),
        ("remove", 40, 1, 13), ("remove", 40, 1, 13),
        ("track", 40, 2, 13),  # same index, new serial is a new entity
        ("track", 42, 1, 36),  # dropped key stays dropped after recovery
        ("remove", 42, 1, 36),
        ("track", 42, 2, 36),
    ])
    assert emitted.count(("tracked", (40, 1))) == 1
    assert emitted.count(("removed", (40, 1))) == 1
    assert emitted.count(("drop", (42, 1))) == 1
    assert ("tracked", (40, 2)) in emitted
    assert ("tracked", (42, 2)) not in emitted  # capacity still truthfully full

    emitted, active, overflow = _grenade_tracker_model([
        ("track", 40, 1, 13), ("track", 41, 1, 14),
        ("track", 42, 1, 13), ("track", 43, 1, 14),
        ("track", 44, 1, 36), ("track", 42, 1, 13),
        ("track", 43, 1, 14), ("track", 44, 1, 36),
        ("remove", 40, 1, 13), ("track", 45, 1, 13),
        ("track", 42, 1, 13),  # old dropped key stays deduped
        ("remove", 42, 1, 13), ("remove", 41, 1, 14),
        ("track", 42, 2, 13),  # index reuse with new serial recovers
    ])
    for key in ((42, 1), (43, 1), (44, 1)):
        assert emitted.count(("drop", key)) == 1
    assert ("tracked", (45, 1)) in emitted
    assert ("tracked", (42, 2)) in emitted


def test_dodx_grenade_entity_tracking_and_removal_contract() -> None:
    track = function_body(DODX_MODULE, "static void DODX_TrackGrenadeEntity")
    remove = function_body(DODX_MODULE, "static void DODX_RemoveTrackedGrenadeEntity")
    hook = function_body_last(DODX_MODULE, "static void DODX_OnEdictFree")
    valid = function_body(DODX_MODULE, "static bool DODX_IsTelemetryGrenadeWeapon")
    assert 'strcmp(classname, "grenade")' in track
    assert 'strcmp(classname, "grenade2")' in track
    assert "entindex" in track and "serial" in track
    assert "serial <= 0" in track
    assert "return; // same entity, later TraceLine: tracked exactly once" in track
    assert "weapon == 13 || weapon == 14 || weapon == 36" in valid
    assert "monster_mortar" not in track
    assert "record.entindex != entindex || record.serial != serial" in remove
    before(remove, "record.active = false", "DODX_EmitGrenadeEntityForward")
    before(hook, "DODX_RemoveTrackedGrenadeEntity(entity)", "chain->callNext(entity)")
    assert "ED_Free()->registerHook(DODX_OnEdictFree" in DODX_MODULE
    assert "ED_Free()->unregisterHook(DODX_OnEdictFree" in DODX_MODULE
    assert "PF_Remove_I()->registerHook" not in DODX_MODULE
    assert "g_grenades" not in track and "g_grenades" not in remove

    overflow = function_body(DODX_MODULE, "static bool DODX_RecordGrenadeOverflow")
    assert "g_ktpGrenadeOverflowSerial[entindex] == serial" in overflow
    assert "g_ktpGrenadeOverflowSerial[entindex] = serial" in overflow
    assert "return false" in overflow  # exact index+serial duplicate suppression
    assert "g_ktpGrenadeOverflowSerial[MAX_EDICTS]" in DODX_MODULE
    assert "g_ktpGrenadeOverflowFailClosed" not in DODX_MODULE
    assert "DODX_HasGrenadeOverflow(entindex, serial)" in track
    assert "DODX_EmitGrenadeTrackerDrop" in track
    assert "DODX_ClearGrenadeOverflow(entindex, serial)" in remove
    clear = function_body(DODX_MODULE, "static void DODX_ClearGrenadeEntityTracker")
    assert "g_ktpGrenadeEntities[i].active = false" in clear
    assert "i < MAX_EDICTS" in clear
    assert "g_ktpGrenadeOverflowSerial[i] = 0" in clear


def test_dodx_grenade_entity_forward_and_direct_dispatch_contract() -> None:
    for name in ("dod_grenade_entity_tracked", "dod_grenade_entity_removed"):
        assert f'forward {name}(owner, entindex, serial, Float:pos[3], wpnid, Float:gametime);' in DODX_INCLUDE
        assert f'MF_RegisterForward("{name}"' in DODX_MODULE
        assert f'"dodx_test_dispatch_grenade_entity_{name.rsplit("_", 1)[-1]}"' in DODX_NATIVE
    dispatch = function_body(DODX_NATIVE, "static cell DODX_TestDispatchGrenadeEntity")
    assert "wpnid != 13 && wpnid != 14 && wpnid != 36" in dispatch
    assert "MF_ExecuteForward(forward, owner, entindex, serial, pos, wpnid, gametime)" in dispatch
    assert "serial <= 0" in dispatch
    drop_name = "dod_grenade_entity_tracker_drop"
    assert f"forward {drop_name}(owner, entindex, serial, wpnid, Float:gametime);" in DODX_INCLUDE
    assert f'MF_RegisterForward("{drop_name}"' in DODX_MODULE
    assert '"dodx_test_dispatch_grenade_entity_tracker_drop"' in DODX_NATIVE
    drop_dispatch = function_body(
        DODX_NATIVE,
        "static cell AMX_NATIVE_CALL dodx_test_dispatch_grenade_entity_tracker_drop",
    )
    assert "serial <= 0" in drop_dispatch
    assert "wpnid != 13 && wpnid != 14 && wpnid != 36" in drop_dispatch
    # Same pattern-match reasoning as test_plugin_version above -- this
    # duplicate assertion is unrelated to grenade entities but broke the
    # same way on the same version bump, for the same avoidable reason.
    assert re.search(r'#define\s+PLUGIN_VERSION\s+"\d+\.\d+\.\d+"', STATS)


def test_ksc_buffer_detects_and_counts_line_truncation() -> None:
    # ksc_buffer's copy() truncates anything past KSC_BUF_LINE_LEN - 1 with no
    # signal -- a truncated line just stops matching the daemon's regex,
    # which reads identically to the event never having fired. The length
    # check must run, and must run BEFORE the truncating copy(), or counting
    # it is cosmetic.
    body = function_body(CAPTURE, "stock bool:ksc_buffer(const line[], event_type)")
    before(body, "strlen(line) >= KSC_BUF_LINE_LEN - 1", "copy(g_kscBuffer")
    assert "g_kscTruncated++" in body

    # Declared and reset on the same lifecycle as the existing buffer-full
    # counter (g_kscDropped): a plain global, reported and zeroed every flush.
    assert re.search(r"new\s+g_kscTruncated\s*=\s*0", CAPTURE)

    flush_body = function_body(CAPTURE, "stock ksc_flush()")
    before(flush_body, "g_kscTruncated > 0", 'log_amx("[KTP-STATS] truncated')
    assert "KSC_BUF_LINE_LEN" in flush_body
    assert "g_kscTruncated = 0" in flush_body


def test_capout_requires_a_complete_two_team_partition() -> None:
    predicate = function_body(CAPTURE, "stock bool:ksc_is_full_capout_threat")
    assert "g_kscFlagCount < 2" in predicate
    assert "ksc_team_flag_count(defending_team) != 1" in predicate
    assert "ksc_team_flag_count(attacking_team) != g_kscFlagCount - 1" in predicate

    break_body = function_body(CAPTURE, "stock ksc_emit_break")
    defense_body = function_body(CAPTURE, "stock bool:ksc_is_last_flag_defense")
    assert "ksc_is_full_capout_threat(defending_team)" in break_body
    assert "ksc_is_full_capout_threat(killer_team)" in defense_body


def test_flag_owner_resolves_against_the_authored_default() -> None:
    # 2026-09-10: CP_owner carries the CURRENT holder (engine m_iTeam), which is
    # 0 for a control point no team has taken since the last reset. The map's
    # authored owner lives in CP_default_owner. dod_armory_b6's two home flags
    # read neutral for a whole match in production because of this, and were
    # never captured, so nothing ever corrected them.
    body = function_body(CAPTURE, "stock ksc_read_owner(f)")
    assert "CP_owner" in body and "g_kscFlagDefaultOwner[f]" in body

    # CP_owner wins whenever it names a real team, and latches so it keeps
    # winning -- a contested flag legitimately returns to neutral and must not
    # be re-promoted to its default (dod_armory_b6's Warehouse does exactly
    # that mid-match).
    before(body, "if (raw != 0)", "g_kscFlagDefaultOwner[f] != 0")
    assert "g_kscFlagOwnerSeen[f] = true" in body
    assert "!g_kscFlagOwnerSeen[f]" in body

    # The fallback must be gated on BOTH the latch and a non-zero default, so a
    # genuinely neutral map and an older module (which reports 0 defaults for
    # every flag) both degrade to the previous behaviour rather than a guess.
    assert "g_kscFlagDefaultOwner[f] != 0" in body

    refresh = function_body(CAPTURE, "stock ksc_refresh_flag_defaults()")
    assert "ksc_read_default_owner(f)" in refresh
    assert "g_kscFlagOwnerSeen[f] = false" in refresh

    default_read = function_body(CAPTURE, "stock ksc_read_default_owner(f)")
    assert "CP_default_owner" in default_read
    assert "ksc_normalize_owner" in default_read

    # Both places an ownership baseline is armed must refresh first, and must do
    # it BEFORE any ksc_read_owner call, or the first reading of a new map/half
    # is taken against a stale table -- the exact case the fallback exists for.
    init = function_body(CAPTURE, "public controlpoints_init()")
    before(init, "ksc_refresh_flag_defaults()", "g_kscOwner[f]      = ksc_read_owner(f)")

    baseline = function_body(CAPTURE, "stock ksc_ensure_ownership_baseline()")
    before(baseline, "ksc_refresh_flag_defaults()", "g_kscOwner[f] = ksc_read_owner(f)")


def test_shot_wire_line_fits_shot_buffer() -> None:
    # Derived from the live format string rather than transcribed from it, so
    # adding a field re-measures the bound instead of leaving a stale literal
    # behind. This line has overflowed from reasoning about the length
    # instead of measuring it, been raised against an overflow re-measurement
    # showed had never happened, and this exact function once dropped the
    # leading %s from its own measurement (anchoring on the FIRST quote
    # before "triggered", which lands on the closing quote of `^"%s^"`, not
    # the format string's true start) -- silently under-counting every
    # measurement it ever produced by the width of the player-name field
    # minus a few literal characters. Anchored on the literal `"^"%s^"` this
    # time, which cannot land anywhere else.
    start = CAPTURE.index('triggered ^"shot^"')
    fmt_start = CAPTURE.rindex('"^"%s^"', 0, start)
    fmt_end = CAPTURE.index('",', fmt_start)
    fmt = CAPTURE[fmt_start:fmt_end].replace('^"', '"')

    # Widest realistic value for each %s substitution, keyed by the property
    # name that precedes it. The leading one is always the player string,
    # which ksc_player_str caps at 95.
    str_width = {"position": 29, "map": 31, "matchid": 63}

    # Worst-case literal for each %d field that has a PROVABLE bound tighter
    # than a raw int32 -- an explicit clamp at the capture site in
    # moduleconfig.cpp, or a value built by a ternary/bitmask that cannot
    # exceed the stated range by construction. Assuming every %d could be
    # -2147483648 is safe but wrong: it manufactures an alarming worst case
    # for fields that structurally cannot reach it (tgt_dead is a 0/1
    # ternary; shooter_flags is masked to bits 0-1 and tops out at 3),
    # which is exactly the kind of unproven-but-plausible-sounding number
    # this whole approach exists to replace with a measurement. Anything NOT
    # in this table keeps the conservative full-int32 literal -- unproven
    # means worst case, not "probably fine".
    int_literal = {
        "tgt_health": "-9999",          # moduleconfig.cpp clamp, +/-9999
        "tgt_dead": "1",                 # ternary: 0 or 1
        "shot_ping": "9999",             # non-negative at capture + 0-9999 clamp
        "shot_loss": "999",              # non-negative at capture + 0-999 clamp
        "cmd_traces": "999",             # traceCount clamped <999 before increment
        "trace_frac": "10000",           # flFraction clamped 0..1, x10000
        "trace_flags": "15",             # 4-bit field
        "cmd_all_traces": "999",         # allTraceCount, same <999 clamp style
        "net_lerp": "9999",              # -999..9999 clamp
        "net_dropped": "999",            # 0-999 clamp
        "net_backup": "999",             # 0-999 clamp
        "net_cmds": "999",               # 0-999 clamp
        "shooter_flags": "3",            # target[16] & 0x3 at the capture site
        "shooter_speed": "9999",         # 0-9999 clamp (both bounds)
        "shooter_stamina": "-9999",      # +/-9999 clamp
        "hitgroup": "99",                # KTPShotGeom::clampHitgroup, -1 or 0-99
        "rw_flags": "255",               # stampRewind masks to 8 bits; -1 when none
        "rw_depth": "9999",              # KTPShotGeom::clampMs, 0-9999; -1 when none
        "rw_want": "9999",               # same clamp
        "tgt_shift": "9999",             # clampMs on units, 0-9999; -1 when none
        "frame_gap": "999999",           # KTPShotGeom::clampUs, 0-999999; -1 when none
    }
    # %.2f fields with a provable bound: ksc_shot_angle clamps to +/-360 and the
    # no-angles sentinel is -999.0, so -999.00 is the widest either can print.
    float_literal = {"yaw": "-999.00", "pitch": "-999.00"}

    out, cursor, seen_player = [], 0, False
    for token in re.finditer(r"%(?:\.2f|[ds])", fmt):
        out.append(fmt[cursor:token.start()])
        spec = token.group(0)
        name_match = re.findall(r'\((\w+) "$', fmt[:token.start()])
        name = name_match[0] if name_match else None
        if spec == "%.2f":
            out.append(float_literal.get(name, "-2147483648.00"))
        elif spec == "%d":
            out.append(int_literal.get(name, "-2147483648"))
        elif not seen_player:
            out.append("P" * 95)
            seen_player = True
        else:
            out.append("X" * str_width.get(name or "", 63))
        cursor = token.end()
    out.append(fmt[cursor:])
    line = "".join(out)

    cap = re.search(r"#define\s+KSC_SHOT_BUF_LINE_LEN\s+(\d+)", CAPTURE)
    assert cap, "missing KSC_SHOT_BUF_LINE_LEN"
    assert len(line) < int(cap.group(1)), (
        f"worst-case shot line is {len(line)} bytes, buffer is {cap.group(1)}; "
        f"raise KSC_SHOT_BUF_LINE_LEN (the ring costs ENTRIES * LINE_LEN * 4)"
    )

    # The plugin's own buffer is NOT the binding constraint -- log_message()
    # -> ALERT(at_logged) -> ReHLDS's AlertMessage_internal -> Log_Printf,
    # whose OWN buffer (rehlds/engine/sv_log.cpp) is a hardcoded 1024 bytes,
    # ~25 of which are consumed by the "L MM/DD/YYYY - HH:MM:SS: " prefix it
    # always prepends. A line under KSC_SHOT_BUF_LINE_LEN can still get
    # silently truncated one layer further down if it exceeds that ceiling --
    # raising the plugin buffer alone does not protect against this. 970
    # leaves real margin below the ~999-byte usable payload.
    ENGINE_LOG_LINE_CEILING = 970
    assert len(line) < ENGINE_LOG_LINE_CEILING, (
        f"worst-case shot line is {len(line)} bytes, which risks silent "
        f"truncation inside ReHLDS's Log_Printf (hardcoded 1024-byte buffer "
        f"minus a ~25-byte timestamp prefix, independent of "
        f"KSC_SHOT_BUF_LINE_LEN) -- shorten the wire format or tighten a "
        f"field's clamp rather than raising the plugin-side buffer further"
    )


def _wire_worst_case(marker: str, int_literal: dict, str_width: dict,
                     float_literal: dict) -> str:
    """Build the widest line a marker's live format string can print.

    Derived from the format string rather than transcribed from it, so adding a
    field re-measures the bound instead of leaving a stale literal behind.
    Anything absent from int_literal keeps the full int32 worst case: unproven
    means worst case, not "probably fine".
    """
    start = CAPTURE.index('triggered ^"' + marker + '^"')
    fmt_start = CAPTURE.rindex('"^"%s^"', 0, start)
    fmt_end = CAPTURE.index('",', fmt_start)
    fmt = CAPTURE[fmt_start:fmt_end].replace('^"', '"')

    out, cursor, seen_player = [], 0, False
    for token in re.finditer(r"%(?:\.2f|[ds])", fmt):
        out.append(fmt[cursor:token.start()])
        spec = token.group(0)
        name_match = re.findall(r'\((\w+) "$', fmt[:token.start()])
        name = name_match[0] if name_match else None
        if spec == "%.2f":
            out.append(float_literal.get(name, "-2147483648.00"))
        elif spec == "%d":
            out.append(int_literal.get(name, "-2147483648"))
        elif not seen_player:
            out.append("P" * 95)
            seen_player = True
        else:
            out.append("X" * str_width.get(name or "", 63))
        cursor = token.end()
    out.append(fmt[cursor:])
    return "".join(out)


def test_shot_miss_wire_line_fits_buffer() -> None:
    # The shot line could not take these fields -- its own worst case leaves
    # under fifty characters below the engine ceiling and the ray is three
    # coordinate triples -- so this is a second marker with its own ring and its
    # own measured bound. Same derivation as the shot line's, and the same
    # refusal to trust a figure written in a comment.
    line = _wire_worst_case(
        "shot_miss",
        int_literal={
            # The module's own counter, clamped <999 before increment -- the
            # same bound the shot line's cmd_all_traces entry rests on, because
            # dodx_get_shot_traces reads that same counter.
            "cmd_traces_any": "999",
            "trace_frac": "10000",   # flFraction clamped 0..1, x10000
            "trace_flags": "15",     # 4-bit field
        },
        # Three integers at the clamped world bound plus two separators.
        str_width={"matchid": 63, "ray_start": 20, "ray_aim": 20, "ray_end": 20},
        float_literal={},
    )

    cap = re.search(r"#define\s+KSC_SHOT_MISS_BUF_LINE_LEN\s+(\d+)", CAPTURE)
    assert cap, "missing KSC_SHOT_MISS_BUF_LINE_LEN"
    assert len(line) < int(cap.group(1)), (
        f"worst-case shot_miss line is {len(line)} bytes, buffer is "
        f"{cap.group(1)}; raise KSC_SHOT_MISS_BUF_LINE_LEN (the ring costs "
        f"ENTRIES * LINE_LEN * 4)"
    )

    # The plugin ring is not the binding ceiling -- log_message() reaches
    # ReHLDS's Log_Printf, a hardcoded 1024-byte buffer that always prepends a
    # ~25-byte timestamp. Same number the shot line is held to.
    assert len(line) < 970, (
        f"worst-case shot_miss line is {len(line)} bytes, which risks silent "
        f"truncation inside ReHLDS's Log_Printf"
    )


def test_shot_miss_stream_wiring() -> None:
    # A stream is only as present as its weakest link: an enum entry with no
    # capability bit is refused by the daemon, and a capability bit with no
    # boundary flush leaves rows in the ring when health is taken.
    manifest = re.search(r'#define\s+KSC_CAPABILITIES\s+"([^"]+)"', CAPTURE)
    assert manifest and "shot_miss" in manifest.group(1).split(",")

    enum = function_body(CAPTURE, "enum {")
    assert "KSC_EVENT_SHOT_MISS" in enum
    # Appended, so no existing index shifts.
    assert enum.index("KSC_EVENT_AIM_VIS") < enum.index("KSC_EVENT_SHOT_MISS")
    names = function_body(CAPTURE, "new const g_kscEventNames")
    assert '"shot_miss"' in names

    # Own ring, never a share of the shot ring's measured capacity.
    assert re.search(r"new\s+g_kscShotMissBuffer\[KSC_SHOT_MISS_BUF_MAX_ENTRIES\]"
                     r"\[KSC_SHOT_MISS_BUF_LINE_LEN\]", CAPTURE)
    assert re.search(r"#define\s+KSC_SHOT_MISS_BUF_MAX_ENTRIES\s+512", CAPTURE)

    enqueue = function_body(CAPTURE, "stock bool:ksc_shot_miss_buffer(const line[])")
    assert "g_kscShotMissBufferCount >= KSC_SHOT_MISS_BUF_MAX_ENTRIES" in enqueue
    assert "g_kscShotMissDropped++" in enqueue
    assert "g_kscDroppedByType[KSC_EVENT_SHOT_MISS]++" in enqueue

    # Own repeating flush task on an id nothing else holds -- a shared id makes
    # one remove_task() cancel both, which has happened in this file before.
    cfg = function_body(CAPTURE, "stock ksc_cfg()")
    assert ('set_task(KSC_SHOT_MISS_FLUSH_SECS, "ksc_shot_miss_flush_task", '
            'KSC_TASK_SHOT_MISS_FLUSH') in cfg
    ids = re.findall(r"#define\s+KSC_TASK_\w+\s+(\d+)", CAPTURE)
    assert len(ids) == len(set(ids)), f"duplicate KSC_TASK_* id: {ids}"

    # Drained at a context boundary as well as on the timer, and BEFORE health
    # is emitted -- otherwise the half's counters are read while rows are still
    # sitting in the ring.
    close = function_body(CAPTURE, "stock ksc_close_producer_context()")
    assert "ksc_shot_miss_flush()" in close
    assert close.index("ksc_shot_miss_flush()") < close.index("ksc_emit_health(")


def test_shot_miss_reads_both_natives_in_the_safe_order() -> None:
    body = function_body(
        CAPTURE,
        "stock ksc_emit_shot_miss(id, weapon, const producer_matchid[], producer_half,")

    # dodx_get_shot_traces is non-destructive; dodx_get_shot_miss consumes its
    # stash. Taking the count first is what keeps the ray read from being able
    # to disturb it.
    assert body.index("dodx_get_shot_traces(") < body.index("dodx_get_shot_miss(")

    # Either stash succeeding is enough. Gating on the ray alone would discard a
    # count that survived without one.
    assert "if (!have_traces && !have_ray)" in body

    # Sampled with the rest of the shot diagnostics or not at all -- both reads
    # are native calls on every weapon actuation.
    assert "if (!ksc_shot_detail_enabled())" in body

    # No hitscan gate: the ray belongs to the cmd, not to a weapon, the same
    # reasoning dodx_get_shot_rewind is read under on the shot row.
    assert "ksc_is_hitscan_firearm" not in body

    # An absent ray must reach the daemon as an empty field, never as a zeroed
    # triple -- the origin is a legal world coordinate.
    assert "ray_start[0] = 0" in body

    # The join key back to the shot row, which holds this row's map and position.
    assert "shot_sequence" in body

    fire = function_body(CAPTURE, "public dod_client_weapon_fire(id, weapon, Float:gametime)")
    # Emitted after the shot row is queued, so the shot row's own sequence is
    # already allocated and is what travels as the join key.
    assert fire.index("ksc_shot_buffer(line)") < fire.index("ksc_emit_shot_miss(")


def test_shot_context_stream() -> None:
    # ENGINE_STATS_EXPANSION_PLAN_20260909.md wave 0 (§3.6b): own buffer, own
    # cvar, own flush task -- must never share capacity with the damage/break
    # buffer a burst of shots would evict.
    manifest = re.search(r'#define\s+KSC_CAPABILITIES\s+"([^"]+)"', CAPTURE)
    assert manifest and "shot" in manifest.group(1).split(",")

    enum = function_body(CAPTURE, "enum {")
    assert "KSC_EVENT_SHOT" in enum
    assert enum.index("KSC_EVENT_GRENADE_ENTITY") < enum.index("KSC_EVENT_SHOT")
    names = function_body(CAPTURE, "new const g_kscEventNames")
    assert '"shot"' in names

    assert re.search(r"#define\s+KSC_SHOT_BUF_MAX_ENTRIES\s+512", CAPTURE)
    assert re.search(r"new\s+g_kscShotBuffer\[KSC_SHOT_BUF_MAX_ENTRIES\]\[KSC_SHOT_BUF_LINE_LEN\]", CAPTURE)

    enqueue = function_body(CAPTURE, "stock bool:ksc_shot_buffer(const line[])")
    assert "g_kscShotBufferCount >= KSC_SHOT_BUF_MAX_ENTRIES" in enqueue
    assert "g_kscShotDropped++" in enqueue
    assert "g_kscDroppedByType[KSC_EVENT_SHOT]++" in enqueue
    before(enqueue, "strlen(line) >= KSC_SHOT_BUF_LINE_LEN - 1", "copy(g_kscShotBuffer")

    # The draining lives in ksc_shot_flush, not the task, so a capture boundary
    # can force it; the task is now just the 1s timer's entry point.
    flush = function_body(CAPTURE, "stock ksc_shot_flush()")
    assert 'ksc_log_retain(g_kscShotBuffer[i], KSC_EVENT_SHOT)' in flush
    assert "g_kscShotBufferCount = 0" in flush
    assert "g_kscShotDropped = 0" in flush
    assert "ksc_shot_flush()" in function_body(
        CAPTURE, "public ksc_shot_flush_task()")

    # The shot ring is on its own 1s timer and ksc_flush() does not touch it, so
    # closing a context without draining it leaves shots to be emitted after
    # ksc_emit_health has taken its counters and after the match's end marker.
    # That produced rows the health row could not reconcile against and that
    # log-scoped counting could not see (Lane C 34713194070: 187 rows vs 184
    # in-window markers). Order matters as much as presence.
    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    assert "ksc_shot_flush()" in close
    before(close, "ksc_shot_flush()", "ksc_emit_health(")

    forward = function_body(CAPTURE, "public dod_client_weapon_fire(id, weapon, Float:gametime)")
    assert "ksc_shots_enabled()" in forward
    assert "is_user_alive(id)" in forward
    assert "get_user_team(id) == 0" in forward
    assert "ksc_event_context(" in forward  # no match context -> no shot rows
    assert '"^"%s^" triggered ^"shot^"' in forward
    assert "ksc_shot_buffer(line)" in forward

    # One handler owns shot detection (CMisc.cpp:470-472 forbids a second);
    # this forward must read state, never invent a button/sound-based check.
    assert "GetButton" not in forward and "StartSound" not in forward

    cvar = function_body(CAPTURE, "stock ksc_init()")
    assert 'register_cvar("ktp_stats_shots", "1")' in cvar

    cfg = function_body(CAPTURE, "stock ksc_cfg()")
    assert 'set_task(KSC_SHOT_FLUSH_SECS, "ksc_shot_flush_task", KSC_TASK_SHOT_FLUSH' in cfg


def test_wave1_additive_fields() -> None:
    # ENGINE_STATS_EXPANSION_PLAN_20260909.md wave 1: additive fields on
    # existing streams, no new stream, no schema bump (precedent: migrations
    # 029-031 widened the shot row at schema 24).
    attempt = function_body(CAPTURE, "stock bool:ksc_emit_objective_attempt")
    for f in ("progress", "peak_progress", "timetocap", "round_time_left"):
        assert f'({f} ^"%' in attempt, f
    helper = function_body(CAPTURE, "stock ksc_cap_progress")
    assert "progress = -1" in helper  # no capture area != 0 %
    assert "CA_timetocap" in helper and "CA_time_remaining" in helper
    observe = function_body(CAPTURE, "stock ksc_objective_observe")
    assert "g_kscAttemptPeak[f]" in observe

    damage = function_body(CAPTURE, "stock ksc_emit_damage")
    for f in ("health_before", "health_after", "damage_applied"):
        assert f'({f} ^"%' in damage, f
    assert "if (applied > damage) applied = damage" in damage

    life = function_body(CAPTURE, "stock bool:ksc_emit_life_boundary")
    for f in ("shots", "shots_hitscan", "first_shot_delay"):
        assert f'({f} ^"%' in life, f
    start = function_body(CAPTURE, "stock ksc_life_start")
    assert "g_kscLifeShots[id] = 0" in start and "g_kscHealth[id] = get_user_health(id)" in start
    fire = function_body(CAPTURE, "public dod_client_weapon_fire")
    # counters increment BEFORE the shot-stream cvar gate: they are life stats
    before(fire, "g_kscLifeShots[id]++", "if (!ksc_shots_enabled())")

    frag = function_body(CAPTURE, "stock ksc_emit_frag_context")
    for f in ("k_yaw", "k_pitch", "v_yaw", "v_pitch"):
        assert frag.count(f'({f} ^"%') == 2, f  # both position variants
    assert re.search(r"#define\s+KSC_BUF_LINE_LEN\s+1024", CAPTURE)

    assert '(round_time_left ^"%' in function_body(CAPTURE, "stock ksc_emit_flag_state")
    pos = CAPTURE[CAPTURE.index('"KTP_FLAG_POSITION (map'):][:900]
    for f in ("default_owner", "points_for_cap", "team_points", "timetocap", "identity_resolved"):
        assert f'({f} ^"%' in pos, f


def test_schema25_shooter_flags_drops_attack2_bit() -> None:
    # Schema 25: bit2 (IN_ATTACK2) leaves the wire; the module still sets it, so
    # the mask is the only thing that keeps it off. -1 (no target state) stays -1.
    fire = function_body(CAPTURE, "public dod_client_weapon_fire")
    assert "shooter_flags = target[16] & 0x3" in fire
    assert re.search(r"shooter_flags\s*=\s*target\[16\]\s*$", fire, re.M) is None
    assert "new shooter_flags = -1" in fire
    contract = re.search(r"#define\s+KSC_SCHEMA_CONTRACT\s+(\d+)(?:\s|$)", CAPTURE)
    assert contract and int(contract.group(1)) >= 25


def test_schema26_shot_hitgroup_rewind_and_manifest_ceiling() -> None:
    # Schema 26 (ruled 2026-09-29): hitgroup from target3, the per-cmd rewind,
    # trace_start_off retired, the sv_maxunlag in force on the manifest.
    assert re.search(r"#define\s+KSC_SCHEMA_CONTRACT\s+26(?:\s|$)", CAPTURE)
    fire = function_body(CAPTURE, "public dod_client_weapon_fire")
    # target4 is target3 plus one cell (the rewind shift); a widened target3 call
    # would be the skewed-pair corruption the new name exists to prevent.
    assert "new target[23]" in fire and "dodx_get_shot_target4(id, weapon, target) == 1" in fire
    assert "dodx_get_shot_target2" not in CAPTURE and "dodx_get_shot_target(" not in CAPTURE
    assert "dodx_get_shot_target3" not in CAPTURE
    assert "hitgroup = target[21]" in fire and "tgt_shift = target[22]" in fire
    # The rewind belongs to the cmd: read under the detail gate only, never inside
    # the hitscan-firearm block that guards target state, so misses carry it.
    target_block = fire[fire.index("dodx_get_shot_target4("):fire.index("hitgroup = target[21]")]
    assert "dodx_get_shot_rewind" not in target_block
    assert "new rw[4]" in fire
    assert "if (ksc_shot_detail_enabled() && dodx_get_shot_rewind2(id, rw) == 1)" in fire
    assert "dodx_get_shot_rewind(" not in CAPTURE
    assert "frame_gap = rw[3]" in fire
    before(fire, "hitgroup = target[21]", "dodx_get_shot_rewind2(id, rw)")
    fmt = fire[fire.index('triggered ^"shot^"'):]
    fmt = fmt[:fmt.index('",')]
    assert "trace_start_off" not in fmt and "trace_start_off" not in fire
    # tgt_shift is appended after the schema-26 group: the daemon reads it by name and
    # stores NULL when absent, so it needs no contract bump.
    # frame_gap is appended after it on the same terms.
    assert fmt.endswith('(hitgroup ^"%d^") (rw_flags ^"%d^") (rw_depth ^"%d^") (rw_want ^"%d^") (tgt_shift ^"%d^") (frame_gap ^"%d^")')
    assert "hitgroup, rw_flags, rw_depth, rw_want, tgt_shift, frame_gap)" in fire
    assert "has_angles ? ksc_shot_angle(angles[1]) : -999.0" in fire
    assert "has_angles ? ksc_shot_angle(angles[0]) : -999.0" in fire
    assert "floatclamp(a, -360.0, 360.0)" in function_body(CAPTURE, "stock Float:ksc_shot_angle")

    emit = function_body(CAPTURE, "stock ksc_emit_manifest")
    # The daemon's envelope grammar is exact: sv_maxunlag sits after the revision
    # pair and before sequence, or the whole manifest -- and the half -- is refused.
    keys = re.findall(r"\((\w+) \^\"", emit)
    assert keys[-4:] == ["map_revision", "sv_maxunlag", "sequence", "event_epoch"], keys
    assert '(sv_maxunlag ^"%.3f^")' in emit
    assert 'g_kscCvarMaxunlag = get_cvar_pointer("sv_maxunlag")' in CAPTURE


def test_wave2_streams_wire_and_lifecycle() -> None:
    # §3.2 score: fail-closed index space -- flag_index only when dodx says the
    # DLL order is resolved, and never from a remap table.
    score = function_body(CAPTURE, "public dod_score_event")
    assert "dodx_cp_identity_resolved()" in score
    assert "(resolved && cp_index >= 0 && cp_index < g_kscFlagCount) ? cp_index : -1" in score
    for f in ("matchid", "half", "map", "player", "delta", "total", "flag_index",
              "dll_index", "flag_name", "identity_resolved", "round_time_left",
              "game_time", "event_epoch", "sequence"):
        assert f'({f} ^"%' in score, f
    assert "ksc_buffer(line, KSC_EVENT_SCORE)" in score
    # Schema 25: the half clock on score rows, from the same source and in the
    # same %.1f seconds as objective_attempt and flag_state.
    assert '(round_time_left ^"%.1f^")' in score
    assert "dodx_get_round_time()" in score

    # §3.7 player_state: prone edges from the forward, deploy edges from the
    # 0.5 s poll, MG/bipod classes only, and the poll runs even on flagless maps.
    state = function_body(CAPTURE, "stock ksc_emit_player_state")
    for f in ("kind", "matchid", "half", "map", "player", "class", "position", "yaw",
              "game_time", "event_epoch", "sequence"):
        assert f'({f} ^"%' in state, f
    assert 'value ? "prone" : "unprone"' in function_body(CAPTURE, "public dod_client_prone")
    poll = function_body(CAPTURE, "stock ksc_player_state_poll")
    assert "ksc_deployable_class(dod_get_user_class(id))" in poll
    assert "dodx_is_deployed(id)" in poll
    zone = function_body(CAPTURE, "public ksc_zone_poll_task")
    assert zone.index("ksc_player_state_poll()") < zone.index("if (g_kscFlagCount <= 0)")

    # §3.5 duel: snapshot at activation, delta emit inside the half close before
    # flush/health, base invalidated so an OT double-close cannot re-emit,
    # and health accounting done by hand because it bypasses the ring.
    activate = function_body(CAPTURE, "stock bool:ksc_activate_producer_context")
    assert activate.index("ksc_emit_manifest(") < activate.index("ksc_duel_snapshot_all()")
    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    assert close.index("ksc_emit_duels(") < close.index("g_kscDuelBaseValid = false") < close.index("ksc_flush()")
    assert close.index("ksc_emit_duels(") < close.index("ksc_emit_health(")
    duels = function_body(CAPTURE, "stock ksc_emit_duels(")
    assert "if (!g_kscDuelBaseValid)" in duels
    assert "!g_kscDuelFlushed[a]" in duels  # close covers only the unflushed
    per_attacker = function_body(CAPTURE, "stock ksc_emit_duels_for")
    for counter in ("g_kscAttempted[KSC_EVENT_DUEL]++", "g_kscEnqueued[KSC_EVENT_DUEL]++",
                    "g_kscEmitted[KSC_EVENT_DUEL]++"):
        assert counter in per_attacker, counter
    for f in ("matchid", "half", "map", "attacker", "victim", "kills", "deaths", "headshots",
              "teamkills", "shots", "hits", "damage", "bodyhits", "event_epoch", "sequence"):
        assert f'({f} ^"%' in per_attacker, f
    # KTPMatchHandler flushes then CLEARS the module counters before
    # KTP_MATCH_END (Lane B run 35213729357: duel attempted 0), so each
    # attacker's delta is emitted from its own dod_stats_flush, once.
    flush = function_body(STATS, "public dod_stats_flush")
    assert flush.index("ksc_flush()") < flush.index("ksc_duel_flush(id)") < flush.index("is_user_bot(id)")
    duel_flush = function_body(CAPTURE, "stock ksc_duel_flush")
    assert "g_kscDuelFlushed[id]" in duel_flush and "g_kscDuelFlushed[id] = true" in duel_flush
    assert "ksc_duel_clear(id)" in function_body(CAPTURE, "stock ksc_clear_player")


def test_grenade_throw_stream_from_ammox_edge() -> None:
    # The burst is already the `tracked` lifecycle row (Detonate's TraceLine);
    # the throw is an AmmoX one-step decrease on a grenade channel of a live
    # player. Neither dod_client_weapon_fire nor CurWeapon sees it.
    init = function_body(CAPTURE, "stock ksc_init")
    # register_message handlers are never dispatched in extension mode, so the
    # AmmoX path has to be an event or it is dead (it was, through 1.26.1).
    assert 'register_event("AmmoX", "ksc_evt_ammox", "b")' in init
    assert "register_message(" not in CAPTURE
    assert "set_msg_block(" not in CAPTURE
    handler = function_body(CAPTURE, "public ksc_evt_ammox(id)")
    assert "read_data(1)" in handler
    assert "ksc_grenade_ammo_observe(id, channel, read_data(2), true)" in handler
    assert "get_msg_arg_int" not in handler
    observe = function_body(CAPTURE, "stock ksc_grenade_ammo_observe")
    # One shared last-seen count per channel is the dedupe: it is written
    # before any early return, so the second source to see a throw reads an
    # unchanged count.
    before(observe, "g_kscGrenAmmo[id][channel] = amount", "if (previous < 0 || amount != previous - 1)")
    before(observe, "if (previous < 0 || amount != previous - 1)", "ksc_emit_grenade_throw(id, weapon_id)")
    assert "is_user_alive(id)" in observe
    # In-hand only refines the weapon id; it must never reject. The AmmoX path
    # has already recorded the new count, so a rejection there would drop the
    # throw for the poll too.
    assert "in_hand_channel == channel" in observe
    assert "if (!in_hand) {" in observe
    assert observe.count("return") == 2, "only the edge and liveness checks may return"
    # Bots do get AmmoX, just not on the throw itself, so the 0.5 s poll feeds the same observer.
    poll = function_body(CAPTURE, "stock ksc_grenade_ammo_poll")
    assert "dodx_get_grenade_ammo(id, DODW_HANDGRENADE)" in poll
    assert "dodx_get_grenade_ammo(id, DODW_STICKGRENADE)" in poll
    assert "ksc_grenade_ammo_poll()" in function_body(CAPTURE, "public ksc_zone_poll_task")
    # Spawn and disconnect forget the counts so a reset cannot read as a throw.
    assert "g_kscGrenAmmo[id][0] = -1" in function_body(CAPTURE, "public dod_client_spawn")
    assert "g_kscGrenAmmo[id][0] = -1" in function_body(CAPTURE, "stock ksc_clear_player")
    emit = function_body(CAPTURE, "stock ksc_emit_grenade_throw")
    for f in ("matchid", "half", "map", "player", "weapon_id", "weapon_type", "position",
              "yaw", "pitch", "game_time", "event_epoch"):
        assert f'({f} ^"%' in emit, f
    commit = function_body(CAPTURE, "stock ksc_grenade_throw_commit")
    assert '(sequence ^"%d^")' in commit
    assert "ksc_buffer(line, KSC_EVENT_GRENADE_THROW)" in commit


def _check_throw_hold(capture: str) -> None:
    emit = function_body(capture, "stock ksc_emit_grenade_throw")
    commit = function_body(capture, "stock ksc_grenade_throw_commit")
    cancel = function_body(capture, "stock ksc_grenade_throw_cancel")
    # Nothing reaches the wire, and no sequence is spent, until the hold ends:
    # a withdrawn throw must leave neither a row nor a gap-repair hole.
    assert "ksc_buffer(" not in emit and "ksc_next_type_sequence(" not in emit
    assert "ksc_buffer(" not in cancel and "ksc_next_type_sequence(" not in cancel
    assert "g_kscThrowPending[id] = true" in emit
    assert 'set_task(KSC_THROW_HOLD_SECS, "ksc_grenade_throw_task", KSC_TASK_THROW_BASE + id)' in emit
    # An older held throw is committed before its slot is overwritten.
    before(emit, "ksc_grenade_throw_commit(id)", "formatex(g_kscThrowLine[id]")
    before(commit, "g_kscThrowPending[id] = false", "ksc_buffer(line, KSC_EVENT_GRENADE_THROW)")
    assert "ksc_grenade_throw_commit(taskid - KSC_TASK_THROW_BASE)" in function_body(
        capture, "public ksc_grenade_throw_task(taskid)")
    # The respawn strip is withdrawn before the counts are forgotten.
    before(function_body(capture, "public dod_client_spawn"),
           "ksc_grenade_throw_cancel(id)", "g_kscGrenAmmo[id][0] = -1")
    # A real throw just before a disconnect lands, and cannot pass to the next owner.
    before(function_body(capture, "stock ksc_clear_player"),
           "ksc_grenade_throw_commit(id)", "g_kscGrenAmmo[id][0] = -1")
    # Held throws land in their own half, ahead of the drain and the health record.
    before(function_body(capture, "stock ksc_close_producer_context"),
           "ksc_grenade_throw_commit_all()", "ksc_flush()")
    before(function_body(capture, "stock ksc_on_match_start"),
           "ksc_grenade_throw_commit_all()", "ksc_emit_health(")
    before(function_body(capture, "stock ksc_shutdown"),
           "ksc_grenade_throw_commit_all()", "ksc_flush()")
    # The per-player task range must not overlap any other task id.
    base = int(re.search(r"#define KSC_TASK_THROW_BASE\s+(\d+)", capture).group(1))
    others = {int(v) for k, v in re.findall(r"#define (KSC_TASK_\w+)\s+(\d+)", capture)
              if k != "KSC_TASK_THROW_BASE"}
    assert base > 32, "stats_logging.sma's ping task uses the player id as its task id"
    assert not any(base < v <= base + 32 for v in others), others


def test_grenade_throw_withdrawn_by_same_frame_respawn() -> None:
    # A respawn strips a held grenade through AmmoX before dod_client_spawn runs,
    # and that one-step decrease reads as a throw; the hold lets spawn withdraw it.
    _check_throw_hold(CAPTURE)
    # Negative controls: each removes one guarantee and must be caught.
    capture = CAPTURE.replace("\r\n", "\n")
    mutations = {
        "no spawn withdrawal": ("\tksc_grenade_throw_cancel(id)\n", ""),
        "buffered at read time": (
            "\tg_kscThrowPending[id] = true\n",
            "\tg_kscThrowPending[id] = true\n\tksc_buffer(g_kscThrowLine[id], KSC_EVENT_GRENADE_THROW)\n"),
        "not committed before close": (
            "\tksc_grenade_throw_commit_all()\n\tksc_objective_reset_all(true)\n"
            "\tksc_grenade_cache_clear_all()\n\tksc_break_reset_boundary()",
            "\tksc_objective_reset_all(true)\n"
            "\tksc_grenade_cache_clear_all()\n\tksc_break_reset_boundary()"),
        "colliding task range": ("#define KSC_TASK_THROW_BASE  88100", "#define KSC_TASK_THROW_BASE  88000"),
    }
    for label, (old, new) in mutations.items():
        assert capture.count(old) == 1, f"control {label!r} no longer matches the source"
        try:
            _check_throw_hold(capture.replace(old, new))
        except AssertionError:
            continue
        raise AssertionError(f"negative control {label!r} was not caught")


def test_gap_repair_retains_every_data_line_and_resends_on_rcon() -> None:
    # Every data emit goes through ksc_log_retain, so the daemon can ask for
    # any (stream, sequence) it saw a hole around. Direct log_message of a
    # data line would be un-repairable.
    for fn in ("stock ksc_flush()", "stock ksc_shot_flush()", "stock ksc_emit_duels_for"):
        body = function_body(CAPTURE, fn)
        assert 'log_message("%s"' not in body, fn
        assert "ksc_log_retain(" in body, fn
    retain = function_body(CAPTURE, "stock ksc_log_retain")
    assert retain.index('log_message("%s", line)') < retain.index("g_kscRetainNext")
    assert "if (sequence <= 0" in retain  # untracked sentinels are not retained
    assert 'register_srvcmd("ktp_capture_resend", "ksc_cmd_resend")' in function_body(CAPTURE, "stock ksc_init")
    resend = function_body(CAPTURE, "public ksc_cmd_resend")
    assert 'log_message("%s (resent ^"1^")", g_kscRetain[i])' in resend
    assert "g_kscRetainType[i] == event_type" in resend  # same sequence in another stream is not a match
    assert "return PLUGIN_HANDLED" in resend


def test_first_human_half_fixes() -> None:
    # 1.3-6845-NY1 h1 (2026-09-18): duel rows were one life each, attempt
    # progress/timetocap were 0.0, flag identity_resolved was a pre-resolve
    # snapshot. All three were module-semantics misreads, fixed on this side.
    # (a) dodx victims[] resets per life for humans (ResetHUD) and never for
    #     bots (no user messages), so the only safe read is a delta against
    #     the last read, with a decrease meaning "reset between reads".
    #     Lane B 35393677016 summed 305 kills from 53 frags before this.
    assert "ksc_duel_sample(id)" in function_body(CAPTURE, "stock ksc_life_end")
    # Round-restart survivors respawn with no life end; the module clears
    # victims[] 0.25 s after spawn, so the spawn is the last read point.
    start = function_body(CAPTURE, "stock ksc_life_start")
    assert "ksc_duel_sample(id)" in start
    clear = function_body(CAPTURE, "stock ksc_clear_player")
    assert clear.index("ksc_duel_sample(id)") < clear.index("ksc_duel_clear(id)")
    sample = function_body(CAPTURE, "stock ksc_duel_sample")
    assert "if (now[c] < g_kscDuelLast[a][v][c]) { reset = true; break; }" in sample
    assert "reset ? now[c] : now[c] - g_kscDuelLast[a][v][c]" in sample
    assert "!ksc_duel_read(a, v, now)" in sample  # native writes nothing on 0
    read = function_body(CAPTURE, "stock bool:ksc_duel_read")
    assert "if (!get_user_vstats(attacker, victim, stats, body))" in read
    emit = function_body(CAPTURE, "stock ksc_emit_duels_for")
    assert "ksc_duel_sample(a)" in emit and "g_kscDuelBase" not in emit
    assert "g_kscDuelLifeTaken" not in CAPTURE
    # dodx's `deaths` slot is the attacker's kills on the victim; its kills slot is never written.
    assert "delta[DODX_DEATHS], delta[DODX_KILLS], delta[DODX_HEADSHOTS]" in emit
    # (b) CA_timetocap is an int cell; a Float: cast reads its bits.
    assert "Float:dodx_area_get_data(f, CA_timetocap)" not in CAPTURE
    assert CAPTURE.count("float(dodx_area_get_data(f, CA_timetocap))") == 2
    # (c) one re-upsert after the module's identity resolve, only when unresolved.
    task = function_body(CAPTURE, "public ksc_flag_positions_task")
    assert "if (!dodx_cp_identity_resolved())" in task
    assert 'set_task(KSC_FLAG_POS_RETRY_SECS, "ksc_flag_positions_retry_task"' in task


def test_task_ids_are_unique() -> None:
    # 1.24.1 gave the flag-position retry task the shot-flush id (88014);
    # remove_task on it killed the 1 s shot flush and Lane B run 35391598159
    # drained a 553-shot ring at match close, 41 dropped.
    ids = re.findall(r"^#define\s+(KSC_TASK_\w+)\s+(\d+)", CAPTURE, re.M)
    values = [v for _, v in ids]
    assert len(values) == len(set(values)), ids


def test_manifest_is_replayed_verbatim_while_live() -> None:
    # One lost manifest packet orphaned two S10 halves (daemon_received 0 on
    # every stream). The exact line is kept and re-logged every other flush,
    # only while confirmed, and forgotten at close.
    emit = function_body(CAPTURE, "stock ksc_emit_manifest")
    assert "formatex(g_kscManifestLine" in emit and 'log_message("%s", g_kscManifestLine)' in emit
    repeat = function_body(CAPTURE, "stock ksc_manifest_repeat")
    assert "if (!g_kscProducerContextConfirmed || !g_kscManifestLine[0])" in repeat
    assert 'log_message("%s", g_kscManifestLine)' in repeat
    assert "ksc_manifest_repeat()" in function_body(CAPTURE, "public ksc_flush_task")
    assert "g_kscManifestLine[0] = 0" in function_body(CAPTURE, "stock ksc_close_producer_context")


def _enclosing_function(source: str, index: int) -> str:
    """Name of the stock/public Pawn function whose body contains index."""
    match = None
    for match in re.finditer(r"^(?:stock|public)\s+(?:\w+:)?(\w+)\s*\(", source[:index], re.M):
        pass
    assert match is not None, "reference outside any function"
    return match.group(1)


def _event_names() -> list:
    names_src = re.search(r"g_kscEventNames\[KSC_EVENT_COUNT\]\[\] = \{(.*?)\}", CAPTURE, re.S)
    assert names_src
    return re.findall(r'"(\w+)"', names_src.group(1))


def test_every_stream_is_declared_and_health_tracked() -> None:
    # Contract (2026-09-10, declaration trap): a build must not emit a stream, or
    # its health row, that KSC_CAPABILITIES does not declare. 1.19.3 emitted
    # `shot` undeclared and silently broke every match report. The health loop
    # walks g_kscEventNames by enum index, so the two lists must also line up.
    enum = re.search(r"enum\s*\{\s*KSC_EVENT_LIFE = 0,(.*?)KSC_EVENT_COUNT", CAPTURE, re.S)
    assert enum
    ids = ["KSC_EVENT_LIFE"] + re.findall(r"^\s*(KSC_EVENT_\w+),", enum.group(1), re.M)
    names = _event_names()
    assert len(names) == len(ids), (names, ids)
    for event_id, name in zip(ids, names):
        assert event_id == f"KSC_EVENT_{name.upper()}", (event_id, name)
    caps = re.search(r'#define\s+KSC_CAPABILITIES\s+"([^"]+)"', CAPTURE).group(1).split(",")
    # The daemon's health-type set says `frag`; its capability list says
    # `frag_context` (hlstats.pl ktpValidateCaptureManifestPayload vs the
    # capture-health %allowed set). One alias, fixed on both sides.
    capability_for = {"frag": "frag_context"}
    undeclared = [n for n in names if capability_for.get(n, n) not in caps]
    assert not undeclared, f"streams emitted but not declared in KSC_CAPABILITIES: {undeclared}"


def test_data_streams_never_take_the_shared_sequence() -> None:
    # Contract (2026-09-12, shared-counter interleave): every data stream takes
    # its sequence from ksc_next_type_sequence(own type). The shared
    # g_kscSequence is for manifest/health only -- two independently designed
    # streams (position, shot) each fed it and broke per-type gap accounting.
    shared_users = {_enclosing_function(CAPTURE, m.start())
                    for m in re.finditer(r"(?<!stock )ksc_next_sequence\(\)", CAPTURE)}
    assert shared_users == {"ksc_emit_manifest", "ksc_emit_health"}, shared_users
    counter_users = set()
    for m in re.finditer(r"\bg_kscSequence\b", CAPTURE):
        line_start = CAPTURE.rfind("\n", 0, m.start()) + 1
        prefix = CAPTURE[line_start:m.start()].lstrip()
        if prefix.startswith("//") or prefix == "new ":  # comment or the declaration
            continue
        counter_users.add(_enclosing_function(CAPTURE, m.start()))
    assert counter_users == {"ksc_next_sequence", "ksc_reset_health", "ksc_emit_health"}, counter_users
    for name in _event_names():
        assert f"ksc_next_type_sequence(KSC_EVENT_{name.upper()})" in CAPTURE, \
            f"stream {name} has no per-type sequence call"


def _native_out_cells(signature: str) -> list:
    body = function_body(DODX_NATIVE, signature)
    return re.findall(r"^\s*out\[(\d+)\] = (.+);", body, re.M)


def test_dodx_shot_target3_is_target2_plus_hitgroup() -> None:
    # Schema 26: a new name with one more cell, never a widened target2. A
    # skewed module/plugin pair must fail to load rather than corrupt or invent.
    two = _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_target2(")
    three = _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_target3(")
    assert len(two) == 21, f"target2 writes {len(two)} cells; it must stay at 21"
    assert three[:21] == two, "target3 must return target2's 21 cells in the same order"
    assert three[21:] == [("21", "sg.tgtHitgroup")], three[21:]
    assert re.search(r"^native dodx_get_shot_target2\(id, weapon, target\[21\]\);", DODX_INCLUDE, re.M)
    assert re.search(r"^native dodx_get_shot_target3\(id, weapon, target\[22\]\);", DODX_INCLUDE, re.M)
    for name in ("dodx_get_shot_target2", "dodx_get_shot_target3", "dodx_get_shot_rewind",
                 "dodx_get_shot_rewind2"):
        assert re.search(r'\{"' + name + r'",\s+' + name + r"\}", DODX_NATIVE), f"{name} not registered"
    capture = function_body(DODX_MODULE, "static void KTPCaptureShotGeom(")
    before(capture, "sg.tgtEntIndex = tgtIdx;", "sg.tgtHitgroup = KTPShotGeom::clampHitgroup(ptr->iHitgroup);")


def test_dodx_shot_target4_is_target3_plus_rewind_shift() -> None:
    # Same rule one cell further: target4 = target3 + the engine's rewind shift.
    three = _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_target3(")
    four = _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_target4(")
    assert four[:22] == three, "target4 must return target3's 22 cells in the same order"
    assert four[22:] == [("22", "sg.tgtShiftUnits")], four[22:]
    assert re.search(r"^native dodx_get_shot_target4\(id, weapon, target\[23\]\);", DODX_INCLUDE, re.M)
    assert re.search(r'\{"dodx_get_shot_target4",\s+dodx_get_shot_target4\}', DODX_NATIVE)
    # Stamped at trace time, inside the shooter's rewind window, keyed shooter then target
    # (0-based slots); the engine refuses a read outside the window and dodx stores -1.
    capture = function_body(DODX_MODULE, "static void KTPCaptureShotGeom(")
    before(capture, "sg.tgtEntIndex = tgtIdx;", "GetTargetShift(pPlayer->index - 1, tgtIdx - 1, &shift)")
    assert "? KTPShotGeom::clampMs(shift) : -1;" in capture
    assert "g_ktpRewindShiftApi = shift;" in function_body(DODX_MODULE, "static void DODX_ResolveRewindApi(")


def test_dodx_rewind_is_stamped_per_cmd_inside_the_rewind_window() -> None:
    # The record must be read in the cmd's PreThink hook body, right after the cmd
    # ordinal advances: that runs inside its packet's SV_SetupMove/RestoreMove, and
    # it runs for every cmd, so a miss carries a rewind as well as a hit.
    prethink = function_body(DODX_MODULE, "static void DODX_OnPlayerPreThink(")
    before(prethink, "pPlayer->ktpShot.cmdSeq++;", "g_ktpRewindApi->GetCurrent(index - 1, &rw)")
    before(prethink, "pPlayer->ktpShot.stampRewind(", "KTPSampleAim(pPlayer, pEntity);")
    assert "stampRewind" not in function_body(DODX_MODULE, "static void KTPCaptureShotGeom("),         "a trace-time stamp would leave every miss without a rewind"
    setup = function_body_last(DODX_MODULE, "static bool DODX_SetupExtensionHooks(")
    activate = function_body_last(DODX_MODULE, "static void DODX_OnSV_ActivateServer(")
    assert "DODX_ResolveRewindApi();" in setup and "DODX_ResolveRewindApi();" in activate
    rewind = function_body(DODX_NATIVE, "static cell AMX_NATIVE_CALL dodx_get_shot_rewind(")
    before(rewind, "out[0] = out[1] = out[2] = -1;", "CHECK_PLAYER(index);")
    assert "readRewind(rw)" in rewind
    assert re.search(r"^native dodx_get_shot_rewind\(id, rw\[3\]\);", DODX_INCLUDE, re.M)


def test_dodx_shot_rewind2_is_rewind_plus_frame_gap() -> None:
    # rewind2 = rewind + the engine's frame gap, under a new name: rewind keeps writing
    # exactly three cells, so a plugin built against rw[3] is never overrun.
    # The sentinel fill line (out[0] = out[1] = ... = -1) is not a copied cell.
    one = [c for c in _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_rewind(") if c[1] != "out[1] = out[2] = -1"]
    two = [c for c in _native_out_cells("static cell AMX_NATIVE_CALL dodx_get_shot_rewind2(") if c[1] != "out[1] = out[2] = out[3] = -1"]
    assert one == [("0", "rw[0]"), ("1", "rw[1]"), ("2", "rw[2]")], one
    assert two[:3] == one and two[3:] == [("3", "rw[3]")], two
    rewind2 = function_body(DODX_NATIVE, "static cell AMX_NATIVE_CALL dodx_get_shot_rewind2(")
    before(rewind2, "out[0] = out[1] = out[2] = out[3] = -1;", "CHECK_PLAYER(index);")
    assert "readRewind(rw)" in rewind2
    assert re.search(r"^native dodx_get_shot_rewind2\(id, rw\[4\]\);", DODX_INCLUDE, re.M)
    geom = (ROOT / "modules" / "dod" / "dodx" / "KTPShotGeom.h").read_text(encoding="utf-8")
    assert "out[3] = rwFrameGapUs;" in geom
    assert "rwFrameGapUs = (frameGapUs < 0.0f) ? -1 : clampUs(frameGapUs);" in geom
    # Read in the same PreThink stamp as the record, from the same open window.
    prethink = function_body(DODX_MODULE, "static void DODX_OnPlayerPreThink(")
    before(prethink, "g_ktpRewindApi->GetCurrent(index - 1, &rw)", "GetFrameGap(index - 1, &gapUs)")
    before(prethink, "GetFrameGap(index - 1, &gapUs)", "pPlayer->ktpShot.stampRewind(")
    assert "g_ktpRewindFrameApi = frame;" in function_body(DODX_MODULE, "static void DODX_ResolveRewindApi(")


def test_causal_parent_links_are_appended_once_and_omit_an_untracked_zero() -> None:
    """The producer-observed parent links of one death group (migration 054).

    Two traps, both silent. A parent is a producer_sequence and 0 is a legal
    one, so an untracked or dropped emit has to leave the property OFF the
    line -- a literal 0 reads downstream as a real parent. And the suffix is
    appended once: the assist has four position variants and the frag two, so
    carrying the parents inside those format strings multiplies them out.
    """
    suffix = function_body(CAPTURE, "stock ksc_causal_suffix")
    # Every render is behind a positive test, and the else writes nothing.
    assert suffix.count("parent_life > 0") == 2
    assert suffix.count("parent_frag > 0") == 2
    assert suffix.count('(causal_parent_life ^\"%d^\")') == 2
    assert suffix.count('(causal_parent_frag ^\"%d^\")') == 2
    assert "out[0] = 0" in suffix

    # Neither emitter renders a parent property itself: one appended suffix.
    for signature in ("stock ksc_emit_frag_context", "stock ksc_on_death"):
        body = function_body(CAPTURE, signature)
        assert "causal_parent" not in body, signature
        assert body.count("ksc_causal_suffix(") == 1, signature
        assert body.count("add(line, charsmax(line), causal)") == 1, signature

    # frag_context carries the life parent only -- migration 054 fixes the two
    # wire names, and frag has no frag parent.
    frag = function_body(CAPTURE, "stock ksc_emit_frag_context")
    assert "ksc_causal_suffix(causal, charsmax(causal), parent_life, 0)" in frag
    # Published only once the emit was actually queued.
    assert "if (ksc_buffer_event(line, KSC_EVENT_FRAG, tracked))" in frag
    before(frag, "sequence_out = 0", "if (killer < 1 || killer > MAX_PLAYERS")

    life = function_body(CAPTURE, "stock bool:ksc_emit_life_boundary")
    before(life, "sequence_out = 0", "if (!ksc_enabled() || !matchid[0])")
    assert "if (queued)" in life
    assert "sequence_out = sequence" in life

    end = function_body(CAPTURE, "stock ksc_life_end")
    assert 'ksc_emit_life_boundary(id, matchid, "end", reason, sequence_out)' in end

    # Life end, then frag, then the assists. That order is what the links
    # assert; reconstructing them from timing is what the spec forbids.
    death = function_body(CAPTURE, "stock ksc_on_death")
    emit_frag = "ksc_emit_frag_context(killer, victim, wpnindex, hitplace, life_seq, frag_seq)"
    before(death, 'ksc_life_end(victim, "death", life_seq)', emit_frag)
    before(death, emit_frag, "ksc_causal_suffix(")
    # A teamkill or a disabled capture skips the frag emit entirely, so the
    # assists' frag parent has to start at 0 rather than inherit a stale cell.
    assert "new life_seq = 0, frag_seq = 0" in death



def test_move_census_emits_untracked_play_under_the_sentinel() -> None:
    # Ruled 2026-11-02: untracked windows are kept, labelled, never mixed into a
    # tracked figure. The daemon stores exactly matchid "-" / half 0 / sequence 0
    # as match_id NULL / half 0, so the line has to carry exactly that.
    flush = function_body(CAPTURE, "stock ksc_move_flush_window")
    assert "if (!tracked) {" not in flush, "the untracked early-out is back: untracked play is dropped again"
    assert 'copy(wire_matchid, charsmax(wire_matchid), "-")' in flush
    assert "new wire_matchid[64], wire_half = 0" in flush
    assert "copy(wire_matchid, charsmax(wire_matchid), matchid)" in flush
    # No tracked sequence for an untracked line, and it goes on the untracked ring
    # path, which charges no half's health and is never retained for resend.
    assert "new sequence = tracked ? ksc_next_type_sequence(KSC_EVENT_MOVE) : 0" in flush
    assert "ksc_buffer_event(line, KSC_EVENT_MOVE, tracked)" in flush
    assert "ksc_buffer(line, KSC_EVENT_MOVE)" not in flush
    assert flush.count("ksc_next_type_sequence(") == 1
    # Every per-player path still resets the module counters.
    assert flush.count("dodx_reset_move_stats(id)") == 3
    before(flush, "copy(wire_matchid, charsmax(wire_matchid), \"-\")", "for (new id = 1; id <= MAX_PLAYERS; id++)")

    # The wire line carries the sentinel fields, not the caller's arguments.
    fmt = re.search(r'triggered \^"move_census\^".*?",\s*\n(.*?)\)\n', flush, re.S)
    assert fmt, "move_census formatex not found"
    args = [a.strip() for a in fmt.group(1).replace("\n", " ").split(",")]
    assert "wire_matchid" in args and "wire_half" in args, args
    assert "matchid" not in args and "half" not in args, args

    # Render the real format string with untracked values and parse it the way the
    # daemon's property parser does: matchid "-", half "0", sequence "0".
    raw = re.search(r'formatex\(line, charsmax\(line\),\s*\n\s*"(\^"%s\^" triggered \^"move_census\^".*?)",', flush, re.S)
    assert raw
    template = raw.group(1).replace('^"', '"')
    names = re.findall(r'\((\w+) "%', template)
    assert names[-5:] == ["matchid", "half", "game_time", "event_epoch", "sequence"], names[-5:]
    untracked = {"matchid": "-", "half": 0, "sequence": 0, "map": "dod_x", "event_epoch": 1762900000}
    specs = re.findall(r"%(?:\.\d+)?[dsf]", template)
    assert len(specs) == len(names) + 1, "one spec per property plus the player string"
    values = ["P<1><BOT><Allies>"] + [untracked.get(n, "0 0" if s == "%s" else 0)
                                    for n, s in zip(names, specs[1:])]
    props = _parse_marker_properties(template % tuple(values))
    assert (props["matchid"], props["half"], props["sequence"]) == ("-", "0", "0"), props
    # And the sentinel variables sit in the matchid / half slots of that template.
    assert args.index("wire_matchid") == names.index("matchid") + 1, (args, names)
    assert args.index("wire_half") == names.index("half") + 1, (args, names)
    assert args[-1] == "sequence" and len(args) == len(specs), (args, specs)


def test_move_census_boundaries_split_tracked_from_untracked() -> None:
    # Activation closes the warm-up window as UNTRACKED before the manifest, and
    # the half's close emits its last partial window as TRACKED before the context
    # is cleared. Either order reversed labels one population as the other.
    activate = function_body(CAPTURE, "stock bool:ksc_activate_producer_context")
    before(activate, 'ksc_move_flush_window(false, "-", 0)', "ksc_emit_manifest(")
    before(activate, 'ksc_move_flush_window(false, "-", 0)', "g_kscProducerContextConfirmed = true")
    close = function_body(CAPTURE, "stock ksc_close_producer_context")
    before(close, "ksc_move_flush_window(true, g_kscProducerMatchId, g_kscProducerHalf)",
           "g_kscProducerMatchId[0] = 0")
    task = function_body(CAPTURE, "public ksc_move_flush_task")
    before(task, "ksc_event_context(", "ksc_move_flush_window(")


def main() -> None:
    tests = [value for name, value in sorted(globals().items()) if name.startswith("test_")]
    for test in tests:
        test()
        print(f"PASS {test.__name__}")
    print(f"PASS {len(tests)} stats-capture contract tests")


if __name__ == "__main__":
    main()
